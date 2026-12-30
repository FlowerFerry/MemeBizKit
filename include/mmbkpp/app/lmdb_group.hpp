
#ifndef MMBKPP_APP_LMDB_GROUP_HPP_INCLUDED
#define MMBKPP_APP_LMDB_GROUP_HPP_INCLUDED

#include <memepp/string.hpp>
#include <memepp/buffer_view.hpp>
#include <memepp/hash/std/hash.hpp>
#include <megopp/util/scope_cleanup.h>
#include <mmutilspp/fs/program_path.hpp>
#include "lmdb_env.hpp"

#include <liblmdb/lmdb.h>
#include <ghc/filesystem.hpp>

#include <limits>
#include <mutex>
#include <tuple>
#include <unordered_map>
#include <map>
#include <memory>
#include <utility>

namespace mmbkpp::app {
    
    struct lmdb_group
    {
        lmdb_group();
        ~lmdb_group();

        //! Configuration setters are initialization-only: once any shard
        //! environment has been opened, they are ignored. Configure the path
        //! and mapsize before the first read/write.
        void set_dir_path(const memepp::string_view& _path);
        void set_db_mapsize(size_t _size);

        inline memepp::string dir_path() const { 
            std::lock_guard<std::mutex> lock(mtx_);
            return dir_path_; 
        }
        
        inline size_t db_mapsize() const { 
            std::lock_guard<std::mutex> lock(mtx_);
            return db_mapsize_ * db_count_; 
        }

        std::tuple<int, memepp::string> get_value(
            const memepp::buffer_view& _key,
            memepp::buffer& _value) const;

        //! Writes the batch, shard by shard.
        //! NOT atomic across shards: every shard is its own LMDB environment and
        //! LMDB cannot commit across environments. Shards are committed in
        //! ascending index order, so when shard N fails, the shards below N are
        //! already on disk and stay there. The returned message names the shard
        //! that failed.
        std::tuple<int, memepp::string> set_values(
            std::unordered_map<memepp::buffer_view, memepp::buffer_view>& _kvs) const;
        
        //! Results own their bytes after the read transaction. Equal keys
        //! may share immutable storage. On failure, completed keys stay filled.
        std::tuple<int, memepp::string> get_values(
            const std::vector<memepp::buffer_view>& _keys,
            std::vector<memepp::buffer>& _values) const;

        std::tuple<int, lmdb_env_ptr> __get_env(int _index) const;

        inline static uint32_t __fnv1a_hash(const memepp::buffer_view& input)
        {
            const uint32_t prime = 0x01000193;
            uint32_t hash = 0x811C9DC5;

            for (auto c : input) {
                hash ^= c;
                hash *= prime;
            }

            return hash;
        }

        mutable std::mutex mtx_;
        memepp::string dir_path_;
        memepp::string file_prefix_;
        memepp::string file_suffix_;
        int db_count_;
        size_t db_mapsize_;
        mutable std::map<int, lmdb_env_ptr> envs_;
    };

    inline lmdb_group::lmdb_group(): 
        dir_path_(mmupp::fs::relative_with_program_path("dbs")),
        file_prefix_("lt"),
        file_suffix_("db"),
        db_count_(10),
        db_mapsize_(5242880)
    {
    }

    inline lmdb_group::~lmdb_group()
    {}

    inline void lmdb_group::set_dir_path(const memepp::string_view& _path)
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!envs_.empty())
            return;
        dir_path_ = _path.to_string();
    }

    inline void lmdb_group::set_db_mapsize(size_t _size)
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (!envs_.empty())
            return;
        db_mapsize_ = _size;
    }

    inline std::tuple<int, memepp::string> lmdb_group::get_value(
        const memepp::buffer_view& _key,
        memepp::buffer& _value) const
    {
        auto hash = __fnv1a_hash(_key);
        auto db_index = hash % db_count_;

        int ec = 0;
        lmdb_env_ptr env = nullptr;
        std::tie(ec, env) = __get_env(db_index);
        if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
            return std::make_tuple(ec, "get env failed");
        }

        ::MDB_txn* txn = nullptr;
        ec = ::mdb_txn_begin(env->native_handle(), nullptr, MDB_RDONLY, &txn);
        if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
            return std::make_tuple(ec, "mdb_txn_begin failed");
        }
        auto txn_cleanup = megopp::util::scope_cleanup__create([&] {
            ::mdb_txn_abort(txn);
        });

        ::MDB_dbi dbi = 0;
        ec = ::mdb_dbi_open(txn, nullptr, 0, &dbi);
        if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
            return std::make_tuple(ec, "mdb_dbi_open failed");
        }
        auto dbi_cleanup = megopp::util::scope_cleanup__create([&] {
            ::mdb_dbi_close(env->native_handle(), dbi);
        });

        ::MDB_val key = { static_cast<size_t>(_key.size()), const_cast<uint8_t*>(_key.data()) };
        ::MDB_val value = { 0, nullptr };
        ec = ::mdb_get(txn, dbi, &key, &value);
        if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
            return std::make_tuple(ec, "mdb_get failed");
        }

        _value = memepp::buffer{ 
            static_cast<uint8_t*>(value.mv_data), 
            static_cast<MemeInteger_t>(value.mv_size) };
        return std::make_tuple(0, "");
    }

    inline std::tuple<int, memepp::string> lmdb_group::set_values(
        std::unordered_map<memepp::buffer_view, memepp::buffer_view>& _kvs) const
    {
        std::vector< std::unordered_map<memepp::buffer_view, memepp::buffer_view> > 
            diversion_kvs{ size_t(db_count_) };
        
        for (auto& it : _kvs) {
            auto hash = __fnv1a_hash(it.first);
            auto db_index = hash % db_count_;
            diversion_kvs[db_index].insert(it);
        }

        // Open (and create) every environment this batch needs before the first
        // commit, so a shard that cannot be opened cannot be found after half of
        // the batch is already on disk.
        std::vector<lmdb_env_ptr> shard_envs(size_t(db_count_), nullptr);
        for (auto index = 0; index < db_count_; ++index) {
            if (diversion_kvs[index].empty()) {
                continue;
            }

            int ec = 0;
            std::tie(ec, shard_envs[index]) = __get_env(index);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return std::make_tuple(ec, memepp::c_format(256,
                    "get env failed on shard %d", index));
            }
        }

        for (auto index = 0; index < db_count_; ++index) {
            auto& kvs = diversion_kvs[index];
            if (kvs.empty()) {
                continue;
            }

            int ec = 0;
            lmdb_env_ptr env = shard_envs[index];

            ::MDB_txn* txn = nullptr;
            ec = ::mdb_txn_begin(env->native_handle(), nullptr, 0, &txn);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return std::make_tuple(ec, memepp::c_format(256,
                    "mdb_txn_begin failed on shard %d (shards below it are already committed)",
                    index));
            }
            auto txn_cleanup = megopp::util::scope_cleanup__create([&] {
                ::mdb_txn_abort(txn);
            });

            ::MDB_dbi dbi = 0;
            ec = ::mdb_dbi_open(txn, nullptr, 0, &dbi);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return std::make_tuple(ec, memepp::c_format(256,
                    "mdb_dbi_open failed on shard %d (shards below it are already committed)",
                    index));
            }
            MEGOPP_UTIL__ON_SCOPE_CLEANUP([&] {
                ::mdb_dbi_close(env->native_handle(), dbi);
            });

            for (auto& it : kvs) {
                ::MDB_val key = { static_cast<size_t>(it.first.size()) , const_cast<uint8_t*>(it.first.data()) };
                ::MDB_val val = { static_cast<size_t>(it.second.size()), const_cast<uint8_t*>(it.second.data()) };
                ec = ::mdb_put(txn, dbi, &key, &val, 0);
                if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                    return std::make_tuple(ec, memepp::c_format(256,
                        "mdb_put failed on shard %d (shards below it are already committed)",
                        index));
                }
            }

            ec = ::mdb_txn_commit(txn);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return std::make_tuple(ec, memepp::c_format(256,
                    "mdb_txn_commit failed on shard %d (shards below it are already committed)",
                    index));
            }

            txn_cleanup.cancel();
            // No post-commit sleep here: mdb_txn_commit is synchronous, and
            // Sleep(1) costs ~15.6 ms per shard on Windows because of the
            // default timer granularity.
        }

        return std::make_tuple(0, "");
    }

    inline std::tuple<int, memepp::string> lmdb_group::get_values(
        const std::vector<memepp::buffer_view>& _keys,
        std::vector<memepp::buffer>& _values) const
    {
        if (_keys.size() > size_t((std::numeric_limits<int>::max)()))
            return { MGEC__2BIG, "key count" };
        _values.resize(_keys.size());
        if (_keys.empty())
            return { 0, "" };

        // Link each key's output positions in input order. One index per
        // slot replaces a growable vector per key. The last link is unused.
        struct positions { int first = -1, last = -1; };
        std::vector<std::unordered_map<memepp::buffer_view, positions>>
            diversion_keys{size_t(db_count_)};
        auto next = std::make_unique<int[]>(_keys.size());
        const int count = static_cast<int>(_keys.size());
        for (int i = 0; i < count; ) {
            const auto& key = _keys[i];
            auto& list = diversion_keys[__fnv1a_hash(key) % db_count_][key];
            do {
                if (list.first < 0)
                    list.first = i;
                else
                    next[list.last] = i;
                list.last = i++;
            } while (i < count && _keys[i] == key);
        }

        for (auto index = 0; index < db_count_; ++index) {
            auto& keys = diversion_keys[index];
            if (keys.empty()) {
                continue;
            }

            auto result = __get_env(index);
            int ec = std::get<0>(result);
            const auto& env = std::get<1>(result);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return { ec, "get env failed" };
            }

            ::MDB_txn* txn = nullptr;
            ec = ::mdb_txn_begin(env->native_handle(), nullptr, MDB_RDONLY, &txn);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return { ec, "mdb_txn_begin failed" };
            }
            auto txn_cleanup = megopp::util::scope_cleanup__create([&] {
                ::mdb_txn_abort(txn);
            });

            ::MDB_dbi dbi = 0;
            ec = ::mdb_dbi_open(txn, nullptr, 0, &dbi);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return { ec, "mdb_dbi_open failed" };
            }
            MEGOPP_UTIL__ON_SCOPE_CLEANUP([&] {
                ::mdb_dbi_close(env->native_handle(), dbi);
            });

            for (auto& it : keys) {
                ::MDB_val key = { static_cast<size_t>(it.first.size()) , const_cast<uint8_t*>(it.first.data()) };
                ::MDB_val val = { 0, nullptr };
                ec = ::mdb_get(txn, dbi, &key, &val);
                if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                    return { ec, "mdb_get failed" };
                }

                // LMDB owns val until the transaction ends. Check the one
                // owning copy before publishing it to any of this key's slots.
                memepp::buffer::native_handle_type owned;
                ec = val.mv_size > size_t((std::numeric_limits<MemeInteger_t>::max)())
                    ? MGEC__2BIG
                    : MemeBufferStack_initByBytes(&owned, sizeof(owned),
                        static_cast<const uint8_t*>(val.mv_data),
                        static_cast<MemeInteger_t>(val.mv_size));
                // Keep the diagnostic inline even when the allocation failed.
                if (MEGO_SYMBOL__UNLIKELY(ec != 0))
                    return { ec, "copy data" };

                // A buffer copy shares immutable storage. Keep the owner local
                // while replacing old slots, then move it into the last one.
                const auto& list = it.second;
                memepp::buffer value{std::move(owned)};
                for (int i = list.first; i != list.last; i = next[i])
                    _values[i] = memepp::buffer{value};
                _values[list.last] = std::move(value);
            }

        }
        
        return { 0, "" };
    }

    inline std::tuple<int, lmdb_env_ptr> lmdb_group::__get_env(int _index) const
    {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = envs_.find(_index);
        if (it != envs_.end()) 
        {
            return std::make_tuple(0, it->second);
        }
        
        char str[2048];
        snprintf(str, 2048, "%s/%s.%d.%s",
            dir_path_.c_str(), file_prefix_.c_str(), _index, file_suffix_.c_str());

        std::error_code errc;
        ghc::filesystem::create_directories(str, errc);
        if (errc) {
            return std::make_tuple(-(errc.value()), nullptr);
        }

        ::MDB_env* env = nullptr;
        auto ec = ::mdb_env_create(&env);
        if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
            return std::make_tuple(ec, nullptr);
        }
        
        auto env_cleanup = megopp::util::scope_cleanup__create([&] {
            ::mdb_env_close(env);
        });

        ec = ::mdb_env_set_mapsize(env, db_mapsize_);
        if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
            return std::make_tuple(ec, nullptr);
        }

#if defined(MDBX_LIFORECLAIM)
        ec = ::mdb_env_open(env, str, MDB_CREATE | MDB_WRITEMAP | MDBX_LIFORECLAIM, 0664);
#else
        ec = ::mdb_env_open(env, str, MDB_CREATE | MDB_WRITEMAP, 0664);
#endif
        
        if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
            return std::make_tuple(ec, nullptr);
        }

        auto env_ptr = std::make_shared<lmdb_env>(env);
        env_cleanup.cancel();
        
        envs_.insert(std::make_pair(_index, env_ptr));
        return std::make_tuple(0, env_ptr);
    }
    
};

#endif // !MMBKPP_APP_LMDB_GROUP_HPP_INCLUDED

