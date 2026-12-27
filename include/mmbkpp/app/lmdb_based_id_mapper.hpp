
#ifndef MMBKPP_APP_LMDB_BASED_ID_MAPPER_HPP_INCLUDED
#define MMBKPP_APP_LMDB_BASED_ID_MAPPER_HPP_INCLUDED

#include <memepp/string.hpp>
#include <memepp/buffer_view.hpp>
#include <memepp/convert/std/string.hpp>
#include <megopp/util/scope_cleanup.h>
#include <megopp/err/err.hpp>
#include <mmutilspp/fs/program_path.hpp>
#include "lmdb_env.hpp"

#include <mego/err/ec_impl.h>
#include <liblmdb/lmdb.h>
#include <ghc/filesystem.hpp>

#include <tuple>
#include <mutex>
#include <memory>
#include <functional>
#include <atomic>
#include <cstring>

namespace mmbkpp { namespace app {

template <typename _NumTy>
class lmdb_based_id_mapper
{
public:
    using num_t = _NumTy;
    using num_generator_t = std::function<num_t(
        const memepp::buffer_view& _str_id, size_t _item_size)>;

    lmdb_based_id_mapper();
    ~lmdb_based_id_mapper();

    //! Configuration setters are initialization-only: once the environments
    //! have been opened, set_dir_path/set_db_mapsize are ignored. Configure
    //! them before the first operation.
    void set_dir_path(const memepp::string_view& _dir_path);
    void set_db_mapsize(size_t _db_mapsize);
    void set_num_generator(const num_generator_t& _num_generator);

    inline memepp::string dir_path() const { 
        std::lock_guard<std::mutex> lock(mtx_);
        return dir_path_; 
    }
    inline size_t db_mapsize() const { 
        std::lock_guard<std::mutex> lock(mtx_);
        return db_mapsize_; 
    }

    std::tuple<memepp::string, mgpp::err> get_id(const num_t& _id) const;
    std::tuple<num_t, mgpp::err> get_id(const memepp::buffer_view& _id) const;

    //! Registers `_str_id` -> `_num_id`.
    //! Re-registering the same pair is a no-op. If the string is already mapped
    //! to another num, or `_num_id` already belongs to another string, nothing
    //! is written and MGEC__EXIST is returned: remove the old mapping first.
    mgpp::err insert_id(const memepp::buffer_view& _str_id, const num_t& _num_id);

    //! Returns the num of `_id`, allocating one on first use.
    //! The stored mapping is the single source of truth: registering the same
    //! string again returns the num that is already there instead of allocating
    //! a second one.
    std::tuple<num_t, mgpp::err> insert_id(const memepp::buffer_view& _id);

    mgpp::err remove_id(const memepp::buffer_view& _str_id, const num_t& _num_id);
    mgpp::err remove_id(const memepp::buffer_view& _str_id);
    mgpp::err remove_id(const num_t& _num_id);

#ifdef MMBKPP_LMDB_TEST_FAULTS
    // Test-only hook: when non-zero, the numstr commit is aborted and this
    // error is returned instead, so the rollback path can be exercised.
    inline static int s_numstr_commit_fail = 0;
#endif

private:

    std::tuple<lmdb_env_ptr, mgpp::err> __get_strnum_env() const;
    std::tuple<lmdb_env_ptr, mgpp::err> __get_numstr_env() const;
    mgpp::err __open_envs() const;

    static int commit_numstr(::MDB_txn* txn)
    {
#ifdef MMBKPP_LMDB_TEST_FAULTS
        if (s_numstr_commit_fail != 0) {
            ::mdb_txn_abort(txn);
            return s_numstr_commit_fail;
        }
#endif
        return ::mdb_txn_commit(txn);
    }

    //! Decodes the little-endian num stored on the num side of both tables.
    //! Shorter values are zero extended, longer ones keep their low bytes.
    static num_t __decode_num(const void* _data, size_t _size) noexcept
    {
        num_t value = 0;
        const auto* bytes = static_cast<const uint8_t*>(_data);
        const size_t n = (_size < sizeof(num_t)) ? _size : sizeof(num_t);
        for (size_t i = 0; i < n; ++i) {
            value |= static_cast<num_t>(bytes[i]) << (i * 8);
        }
        return value;
    }

    mutable std::mutex mtx_;
    memepp::string dir_path_;
    memepp::string subdir_;
    size_t db_mapsize_;
    std::shared_ptr<num_generator_t> num_generator_;
    mutable lmdb_env_ptr strnum_env_;
    mutable lmdb_env_ptr numstr_env_;
    std::atomic<num_t> self_incr_index_;
};

template <typename _NumTy>
inline lmdb_based_id_mapper<_NumTy>::lmdb_based_id_mapper():
    dir_path_(mmupp::fs::relative_with_program_path("id_mapps")),
    subdir_("id_mapp"),
    db_mapsize_(10485760),
    self_incr_index_(std::numeric_limits<typename std::make_unsigned<num_t>::type>::max())
{
}

template <typename _NumTy>
inline lmdb_based_id_mapper<_NumTy>::~lmdb_based_id_mapper()
{
}

template <typename _NumTy>
inline void lmdb_based_id_mapper<_NumTy>::set_dir_path(const memepp::string_view& _dir_path)
{
    std::lock_guard<std::mutex> lock(mtx_);
    if (strnum_env_ || numstr_env_)
        return;
    dir_path_ = _dir_path.to_string();
}

template <typename _NumTy>
inline void lmdb_based_id_mapper<_NumTy>::set_db_mapsize(size_t _db_mapsize)
{
    std::lock_guard<std::mutex> lock(mtx_);
    if (strnum_env_ || numstr_env_)
        return;
    db_mapsize_ = _db_mapsize;
}

template <typename _NumTy>
inline void lmdb_based_id_mapper<_NumTy>::set_num_generator(const num_generator_t& _num_generator)
{
    std::lock_guard<std::mutex> lock(mtx_);
    num_generator_ = std::make_shared<num_generator_t>(_num_generator);
}

template <typename _NumTy>
inline std::tuple<memepp::string, mgpp::err> lmdb_based_id_mapper<_NumTy>::get_id(const num_t& _id) const
{
    auto env_pack = __get_numstr_env();
    auto& env = std::get<0>(env_pack);
    auto& err = std::get<1>(env_pack);
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return std::make_tuple(memepp::string{}, err);
    }

    uint8_t key_buf[sizeof(_id)] = { 0 };
    for (size_t i = 0; i < sizeof(_id); ++i) {
        key_buf[i] = (_id >> (i * 8)) & 0xff;
    }
    ::MDB_val key = { sizeof(_id), key_buf };
    memepp::string str_id;

    err = env->do_read(
        [&key, &str_id](::MDB_env* _env, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err 
        {
            ::MDB_val val = { 0, nullptr };
            int ec = ::mdb_get(_txn, _dbi, &key, &val);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to get lmdb value for lmdb_based_id_mapper" };
            }
            str_id = memepp::string{ static_cast<const char*>(val.mv_data), mmint_t(val.mv_size) };
            return mgpp::err::make_ok();
        });
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return std::make_tuple(memepp::string{}, err);
    }

    return std::make_tuple(std::move(str_id), mgpp::err::make_ok());
}

template <typename _NumTy>
inline std::tuple<typename lmdb_based_id_mapper<_NumTy>::num_t, mgpp::err> 
    lmdb_based_id_mapper<_NumTy>::get_id(const memepp::buffer_view& _id) const
{
    auto env_pack = __get_strnum_env();
    auto& env = std::get<0>(env_pack);
    auto& err = std::get<1>(env_pack);
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return std::make_tuple(num_t(-1), err);
    }

    ::MDB_val key = { static_cast<size_t>(_id.size()), (void*)_id.data()};

    num_t num_id = 0;
    err = env->do_read(
        [&key, &num_id](::MDB_env* _env, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err 
        {
            ::MDB_val val = { 0, nullptr };
            int ec = ::mdb_get(_txn, _dbi, &key, &val);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to get lmdb value for lmdb_based_id_mapper" };
            }
            num_id = lmdb_based_id_mapper<_NumTy>::__decode_num(val.mv_data, val.mv_size);
            return mgpp::err::make_ok();
        });
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return std::make_tuple(num_t(-1), err);
    }

    return std::make_tuple(num_id, mgpp::err::make_ok());
}

template <typename _NumTy>
inline mgpp::err lmdb_based_id_mapper<_NumTy>::insert_id(const memepp::buffer_view& _str_id, const num_t& _num_id)
{
    auto strnum_pack = __get_strnum_env();
    auto& strnum_env = std::get<0>(strnum_pack);
    auto& strnum_err = std::get<1>(strnum_pack);
    if (MEGO_SYMBOL__UNLIKELY(!!strnum_err)) {
        return strnum_err;
    }

    auto numstr_pack = __get_numstr_env();
    auto& numstr_env = std::get<0>(numstr_pack);
    auto& numstr_err = std::get<1>(numstr_pack);
    if (MEGO_SYMBOL__UNLIKELY(!!numstr_err)) {
        return numstr_err;
    }

    int ec = 0;
    mgpp::err err = mgpp::err::make_ok();

    uint8_t key_buf[sizeof(_num_id)] = { 0 };
    for (size_t i = 0; i < sizeof(_num_id); ++i) {
        key_buf[i] = (_num_id >> (i * 8)) & 0xff;
    }

    ::MDB_val strnum_key = { static_cast<size_t>(_str_id.size()), (void*)_str_id.data() };
    ::MDB_val strnum_val = { sizeof(_num_id), key_buf };

    bool strnum_inserted = false;
    ::MDB_txn* strnum_txn = nullptr;
    ::MDB_dbi  strnum_dbi = 0;
    err = strnum_env->do_write_begin(strnum_txn, strnum_dbi,
        [&strnum_key, &strnum_val, &_num_id, &strnum_inserted](::MDB_env* _env, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err
        {
            // The string may already be mapped. Storing the same pair again is a
            // no-op; storing a different num would leave numstr[old] behind, so
            // it is refused instead of silently rebinding the string.
            ::MDB_val old_val = { 0, nullptr };
            int ec = ::mdb_get(_txn, _dbi, &strnum_key, &old_val);
            if (ec == 0) {
                if (__decode_num(old_val.mv_data, old_val.mv_size) == _num_id) {
                    return mgpp::err::make_ok();
                }
                return mgpp::err{ MGEC__EXIST, 
                    "lmdb_based_id_mapper string already mapped to another num" };
            }
            if (MEGO_SYMBOL__UNLIKELY(ec != MDB_NOTFOUND)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to get lmdb value for lmdb_based_id_mapper" };
            }

            ec = ::mdb_put(_txn, _dbi, &strnum_key, &strnum_val, 0);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to put lmdb value for lmdb_based_id_mapper" };
            }
            strnum_inserted = true;
            return mgpp::err::make_ok();
        });
    auto strnum_dbi_cleanup = megopp::util::scope_cleanup__create([&]() {
        if (strnum_dbi != 0) {
            ::mdb_dbi_close(strnum_env->native_handle(), strnum_dbi);
        }
    });
    auto strnum_txn_cleanup = megopp::util::scope_cleanup__create([&]() {
        if (strnum_txn != nullptr) {
            ::mdb_txn_abort(strnum_txn);
        }
    });
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return err;
    }

    ::MDB_val numstr_key = { sizeof(_num_id), key_buf };
    ::MDB_val numstr_val = { static_cast<size_t>(_str_id.size()), (void*)_str_id.data() };

    ::MDB_txn* numstr_txn = nullptr;
    ::MDB_dbi  numstr_dbi = 0;
    err = numstr_env->do_write_begin(numstr_txn, numstr_dbi,
        [&numstr_key, &numstr_val](::MDB_env* _env, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err 
        {
            // A num that already belongs to another string must not be taken
            // over: the strnum record of that string would point at this num.
            ::MDB_val old_val = { 0, nullptr };
            int ec = ::mdb_get(_txn, _dbi, &numstr_key, &old_val);
            if (ec == 0) {
                // Even a same-value put dirties LMDB pages. Only fill a
                // missing reverse mapping, keeping both write locks as usual.
                if (old_val.mv_size == numstr_val.mv_size
                    && ::memcmp(old_val.mv_data, numstr_val.mv_data, numstr_val.mv_size) == 0) {
                    return mgpp::err::make_ok();
                }
                return mgpp::err{ MGEC__EXIST,
                    "lmdb_based_id_mapper num already mapped to another string" };
            }
            if (MEGO_SYMBOL__UNLIKELY(ec != MDB_NOTFOUND)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to get lmdb value for lmdb_based_id_mapper" };
            }

            ec = ::mdb_put(_txn, _dbi, &numstr_key, &numstr_val, 0);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to put lmdb value for lmdb_based_id_mapper" };
            }
            return mgpp::err::make_ok();
        });
    auto numstr_dbi_cleanup = megopp::util::scope_cleanup__create([&]() {
        if (numstr_dbi != 0) {
            ::mdb_dbi_close(numstr_env->native_handle(), numstr_dbi);
        }
    });
    auto numstr_txn_cleanup = megopp::util::scope_cleanup__create([&]() {
        if (numstr_txn != nullptr) {
            ::mdb_txn_abort(numstr_txn);
        }
    });
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return err;
    }

    ec = ::mdb_txn_commit(strnum_txn);
    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        strnum_txn = nullptr; // commit failure already aborted/finished the txn
        return mgpp::err{ MGEC__ERR, 
            "failed to commit lmdb txn for lmdb_based_id_mapper" };
    }

    strnum_txn_cleanup.cancel();
    strnum_dbi_cleanup.early_exec();

    ec = commit_numstr(numstr_txn);
    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        numstr_txn = nullptr; // commit failure already aborted/finished the txn
        // A failed repair of numstr must not erase a pre-existing strnum.
        if (strnum_inserted) {
            auto rollback_err = strnum_env->do_write(
                [&strnum_key](::MDB_env*, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err
                {
                    if (::mdb_del(_txn, _dbi, &strnum_key, nullptr) != 0) {
                        return mgpp::err{ MGEC__ERR,
                            "failed to del lmdb value for lmdb_based_id_mapper" };
                    }
                    return mgpp::err::make_ok();
                });
            if (MEGO_SYMBOL__UNLIKELY(!!rollback_err)) {
                return mgpp::err{ MGEC__ERR,
                    "failed to commit numstr txn and roll back strnum for lmdb_based_id_mapper" };
            }
        }

        return mgpp::err{ MGEC__ERR, 
            "failed to commit lmdb txn for lmdb_based_id_mapper" };
    }

    numstr_txn_cleanup.cancel();
    return mgpp::err::make_ok();
}

template <typename _NumTy>
inline std::tuple<typename lmdb_based_id_mapper<_NumTy>::num_t, mgpp::err>
    lmdb_based_id_mapper<_NumTy>::insert_id(const memepp::buffer_view& _str_id)
{   
    int ec = 0;
    mgpp::err err = mgpp::err::make_ok();
    auto strnum_pack = __get_strnum_env();
    auto& strnum_env = std::get<0>(strnum_pack);
    auto& strnum_err = std::get<1>(strnum_pack);
    err = strnum_err;
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return std::make_tuple(num_t(-1), err);
    }

    auto numstr_pack = __get_numstr_env();
    auto& numstr_env = std::get<0>(numstr_pack);
    auto& numstr_err = std::get<1>(numstr_pack);
    err = numstr_err;
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return std::make_tuple(num_t(-1), err);
    }

    num_t num_id = -1;
    bool found_existing = false;
    num_t existing_num = num_t(-1);
    uint8_t strnum_buf[sizeof(num_id)] = { 0 };
    ::MDB_val strnum_key = { 0 };
    ::MDB_val strnum_val = { 0 };

    ::MDB_txn* strnum_txn = nullptr;
    ::MDB_dbi  strnum_dbi = 0;
    err = strnum_env->do_write_begin(strnum_txn, strnum_dbi,
        [&](::MDB_env* _env, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err 
        {
            // Look the string up first: a repeat registration has to hand back
            // the num that is already stored instead of burning a new one.
            strnum_key = ::MDB_val{ static_cast<size_t>(_str_id.size()), (void*)_str_id.data() };
            ::MDB_val old_val = { 0, nullptr };
            ec = ::mdb_get(_txn, _dbi, &strnum_key, &old_val);
            if (ec == 0) {
                existing_num = __decode_num(old_val.mv_data, old_val.mv_size);
                found_existing = true;
                return mgpp::err::make_ok();
            }
            if (MEGO_SYMBOL__UNLIKELY(ec != MDB_NOTFOUND)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to get lmdb value for lmdb_based_id_mapper" };
            }

            ::MDB_stat stat;
            ec = ::mdb_stat(_txn, _dbi, &stat);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to stat lmdb for lmdb_based_id_mapper" };
            }

            if (num_generator_) {
                num_id = (*num_generator_)(_str_id, stat.ms_entries);
            }
            else {
                const char* name = "__INTERVAL__.SELF_INCR_INDEX";
                ::MDB_val key = { strlen(name), (void*)name };
                ::MDB_val val = { 0, nullptr };

                if (self_incr_index_ == num_t(-1))
                {
                    num_t stored = 0;
                    ec = ::mdb_get(_txn, _dbi, &key, &val);
                    if (ec == 0) {
                        if (val.mv_size == sizeof(stored)) {
                            for (size_t i = 0; i < sizeof(stored); ++i)
                                stored |= (num_t)((uint8_t*)val.mv_data)[i] << (i * 8);
                        }
                    }
                    else if (ec != MDB_NOTFOUND) {
                        return mgpp::err{ MGEC__ERR, 
                            "failed to get lmdb value for lmdb_based_id_mapper" };
                    }
                    self_incr_index_ = stored;
                }

                if (self_incr_index_ == std::numeric_limits<num_t>::max()) {
                    return mgpp::err{ MGEC__ERR, 
                        "lmdb_based_id_mapper self increment index exhausted" };
                }

                num_t next_index = num_t(self_incr_index_ + 1);
                self_incr_index_ = next_index;
                num_id = next_index;

                uint8_t data_buf[sizeof(num_id)] = { 0 };
                for (size_t i = 0; i < sizeof(num_id); ++i)
                    data_buf[i] = (num_id >> (i * 8)) & 0xff;
                val = { sizeof(num_id), data_buf };

                ec = ::mdb_put(_txn, _dbi, &key, &val, 0);
                if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                    return mgpp::err{ MGEC__ERR, 
                        "failed to put lmdb value for lmdb_based_id_mapper" };
                }
            }
            if (num_id == num_t(-1)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to generate num_id for lmdb_based_id_mapper" };
            }

            for (size_t i = 0; i < sizeof(num_id); ++i)
                strnum_buf[i] = (num_id >> (i * 8)) & 0xff;

            // strnum_key was built at the top of this lambda for the lookup.
            strnum_val = ::MDB_val{ sizeof(num_id), strnum_buf };

            ec = ::mdb_put(_txn, _dbi, &strnum_key, &strnum_val, 0);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to put lmdb value for lmdb_based_id_mapper" };
            }
            return mgpp::err::make_ok();
        });
    auto strnum_dbi_cleanup = megopp::util::scope_cleanup__create([&]() {
        if (strnum_dbi != 0) {
            ::mdb_dbi_close(strnum_env->native_handle(), strnum_dbi);
        }
    });
    auto strnum_txn_cleanup = megopp::util::scope_cleanup__create([&]() {
        if (strnum_txn != nullptr) {
            ::mdb_txn_abort(strnum_txn);
        }
    });
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return std::make_tuple(num_t(-1), err);
    }

    if (found_existing) {
        // Nothing was written, so drop the open transaction instead of
        // committing an empty one, and hand back the num that is already stored.
        ::mdb_txn_abort(strnum_txn);
        strnum_txn = nullptr;
        strnum_txn_cleanup.cancel();
        strnum_dbi_cleanup.early_exec();
        return std::make_tuple(existing_num, mgpp::err::make_ok());
    }

    ::MDB_val numstr_key = { sizeof(num_id), strnum_buf };
    ::MDB_val numstr_val = { static_cast<size_t>(_str_id.size()), (void*)_str_id.data()};

    ::MDB_txn* numstr_txn = nullptr;
    ::MDB_dbi  numstr_dbi = 0;
    err = numstr_env->do_write_begin(numstr_txn, numstr_dbi,
        [this, &numstr_key, &numstr_val](::MDB_env* _env, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err 
        {
            // A num that already belongs to another string must not be taken
            // over: the strnum record of that string would point at this num.
            ::MDB_val old_val = { 0, nullptr };
            int ec = ::mdb_get(_txn, _dbi, &numstr_key, &old_val);
            if (ec == 0
                && (old_val.mv_size != numstr_val.mv_size
                    || ::memcmp(old_val.mv_data, numstr_val.mv_data, numstr_val.mv_size) != 0)) {
                return mgpp::err{ MGEC__EXIST, 
                    "lmdb_based_id_mapper num already mapped to another string" };
            }
            if (MEGO_SYMBOL__UNLIKELY(ec != 0 && ec != MDB_NOTFOUND)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to get lmdb value for lmdb_based_id_mapper" };
            }

            ec = ::mdb_put(_txn, _dbi, &numstr_key, &numstr_val, 0);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to put lmdb value for lmdb_based_id_mapper" };
            }
            return mgpp::err::make_ok();
        });
    auto numstr_dbi_cleanup = megopp::util::scope_cleanup__create(
        [&]() {
        if (numstr_dbi != 0)
            ::mdb_dbi_close(numstr_env->native_handle(), numstr_dbi);
        });
    auto numstr_txn_cleanup = megopp::util::scope_cleanup__create(
        [&]() {
        if (numstr_txn != nullptr)
            ::mdb_txn_abort(numstr_txn);
        });
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return std::make_tuple(num_t(-1), err);
    }

    ec = ::mdb_txn_commit(strnum_txn);
    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        strnum_txn = nullptr; // commit failure already aborted/finished the txn
        return std::make_tuple(num_t(-1), mgpp::err{ MGEC__ERR, 
            "failed to commit lmdb txn for lmdb_based_id_mapper" });
    }
    
    strnum_dbi_cleanup.early_exec();
    strnum_txn_cleanup.cancel();

    ec = commit_numstr(numstr_txn);
    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        numstr_txn = nullptr; // commit failure already aborted/finished the txn
        // remove strnum record
        auto rollback_err = strnum_env->do_write(
            [&strnum_key](::MDB_env* _env, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err 
            {
                int ec = ::mdb_del(_txn, _dbi, &strnum_key, nullptr);
                if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                    return mgpp::err{ MGEC__ERR, 
                        "failed to del lmdb value for lmdb_based_id_mapper" };
                }
                return mgpp::err::make_ok();
            });
        if (MEGO_SYMBOL__UNLIKELY(!!rollback_err)) {
            return std::make_tuple(num_t(-1), mgpp::err{ MGEC__ERR, 
                "failed to commit numstr txn and roll back strnum for lmdb_based_id_mapper" });
        }

        return std::make_tuple(num_t(-1), mgpp::err{ MGEC__ERR, 
            "failed to commit lmdb txn for lmdb_based_id_mapper" });
    }

    numstr_txn_cleanup.cancel();
    return std::make_tuple(num_id, mgpp::err::make_ok());
}

template <typename _NumTy>
inline mgpp::err lmdb_based_id_mapper<_NumTy>::remove_id(const memepp::buffer_view& _str_id, const num_t& _num_id)
{
    int ec = 0;
    mgpp::err err = mgpp::err::make_ok();
    auto strnum_pack = __get_strnum_env();
    auto& strnum_env = std::get<0>(strnum_pack);
    auto& strnum_err = std::get<1>(strnum_pack);
    err = strnum_err;
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return err;
    }

    auto numstr_pack = __get_numstr_env();
    auto& numstr_env = std::get<0>(numstr_pack);
    auto& numstr_err = std::get<1>(numstr_pack);
    err = numstr_err;
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return err;
    }

    uint8_t key_buf[sizeof(_num_id)] = { 0 };
    for (size_t i = 0; i < sizeof(_num_id); ++i) {
        key_buf[i] = (_num_id >> (i * 8)) & 0xff;
    }

    ::MDB_val strnum_key = { static_cast<size_t>(_str_id.size()), (void*)_str_id.data() };
    ::MDB_val strnum_val = { sizeof(_num_id), key_buf };

    ::MDB_txn* strnum_txn = nullptr;
    ::MDB_dbi  strnum_dbi = 0;
    err = strnum_env->do_write_begin(strnum_txn, strnum_dbi,
        [&](::MDB_env* _env, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err 
        {
            ::MDB_val old_val = { 0, nullptr };
            ec = ::mdb_get(_txn, _dbi, &strnum_key, &old_val);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to get lmdb value for lmdb_based_id_mapper" };
            }
            if (lmdb_based_id_mapper<_NumTy>::__decode_num(old_val.mv_data, old_val.mv_size) != _num_id) {
                return mgpp::err{ MGEC__EXIST, 
                    "lmdb_based_id_mapper string and num mappings do not match" };
            }

            ec = ::mdb_del(_txn, _dbi, &strnum_key, nullptr);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to del lmdb value for lmdb_based_id_mapper" };
            }

            return mgpp::err::make_ok();
        });
    auto strnum_dbi_cleanup = megopp::util::scope_cleanup__create([&]() {
        if (strnum_dbi != 0)
            ::mdb_dbi_close(strnum_env->native_handle(), strnum_dbi);
        });
    auto strnum_txn_cleanup = megopp::util::scope_cleanup__create([&]() {
        if (strnum_txn != nullptr)
            ::mdb_txn_abort(strnum_txn);
        });
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return err;
    }

    ::MDB_val numstr_key = { sizeof(_num_id), key_buf };
    // ::MDB_val numstr_val = { 0, nullptr };

    ::MDB_txn* numstr_txn = nullptr;
    ::MDB_dbi  numstr_dbi = 0;
    err = numstr_env->do_write_begin(numstr_txn, numstr_dbi,
        [&](::MDB_env* _env, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err 
        {
            ::MDB_val old_val = { 0, nullptr };
            ec = ::mdb_get(_txn, _dbi, &numstr_key, &old_val);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to get lmdb value for lmdb_based_id_mapper" };
            }
            if (old_val.mv_size != static_cast<size_t>(_str_id.size())
                || (old_val.mv_size != 0
                    && ::memcmp(old_val.mv_data, _str_id.data(), old_val.mv_size) != 0)) {
                return mgpp::err{ MGEC__EXIST, 
                    "lmdb_based_id_mapper string and num mappings do not match" };
            }

            ec = ::mdb_del(_txn, _dbi, &numstr_key, nullptr);
            if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                return mgpp::err{ MGEC__ERR, 
                    "failed to del lmdb value for lmdb_based_id_mapper" };
            }

            return mgpp::err::make_ok();
        });
    auto numstr_dbi_cleanup = megopp::util::scope_cleanup__create([&]() {
        if (numstr_dbi != 0)
            ::mdb_dbi_close(numstr_env->native_handle(), numstr_dbi);
        });
    auto numstr_txn_cleanup = megopp::util::scope_cleanup__create([&]() {
        if (numstr_txn != nullptr)
            ::mdb_txn_abort(numstr_txn);
        });
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return err;
    }

    ec = ::mdb_txn_commit(strnum_txn);
    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        strnum_txn = nullptr; // commit failure already aborted/finished the txn
        return mgpp::err{ MGEC__ERR, 
            "failed to commit lmdb txn for lmdb_based_id_mapper" };
    }

    strnum_txn_cleanup.cancel();
    strnum_dbi_cleanup.early_exec();

    ec = ::mdb_txn_commit(numstr_txn);
    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        numstr_txn = nullptr; // commit failure already aborted/finished the txn
        // rollback strnum record
        strnum_env->do_write(
            [&](::MDB_env* _env, ::MDB_txn* _txn, ::MDB_dbi _dbi) -> mgpp::err 
            {
                int ec = ::mdb_put(_txn, _dbi, &strnum_key, &strnum_val, 0);
                if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
                    return mgpp::err{ MGEC__ERR, 
                        "failed to put lmdb value for lmdb_based_id_mapper" };
                }
                return mgpp::err::make_ok();
            });

        return mgpp::err{ MGEC__ERR, 
            "failed to commit lmdb txn for lmdb_based_id_mapper" };
    }

    numstr_txn_cleanup.cancel();
    return mgpp::err::make_ok();
}

template <typename _NumTy>
inline mgpp::err lmdb_based_id_mapper<_NumTy>::remove_id(const memepp::buffer_view& _str_id)
{
    auto [num, err] = get_id(_str_id);
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return err;
    }
    return remove_id(_str_id, num);
}

template <typename _NumTy>
inline mgpp::err lmdb_based_id_mapper<_NumTy>::remove_id(const num_t& _num_id)
{
    auto [str, err] = get_id(_num_id);
    if (MEGO_SYMBOL__UNLIKELY(!!err)) {
        return err;
    }
    return remove_id(str, _num_id);
}

template <typename _NumTy>
inline std::tuple<lmdb_env_ptr, mgpp::err> lmdb_based_id_mapper<_NumTy>::__get_strnum_env() const
{
    std::unique_lock<std::mutex> locker(mtx_);
    if (!strnum_env_) {
        locker.unlock();
        auto err = __open_envs();
        if (MEGO_SYMBOL__UNLIKELY(!!err)) {
            return std::make_tuple(nullptr, err);
        }
        locker.lock();
    }
    return std::make_tuple(strnum_env_, mgpp::err::make_ok());
}

template <typename _NumTy>
inline std::tuple<lmdb_env_ptr, mgpp::err> lmdb_based_id_mapper<_NumTy>::__get_numstr_env() const
{
    std::unique_lock<std::mutex> locker(mtx_);
    if (!numstr_env_) {
        locker.unlock();
        auto err = __open_envs();
        if (MEGO_SYMBOL__UNLIKELY(!!err)) {
            return std::make_tuple(nullptr, err);
        }
        locker.lock();
    }
    return std::make_tuple(numstr_env_, mgpp::err::make_ok());
}

template <typename _NumTy>
inline mgpp::err lmdb_based_id_mapper<_NumTy>::__open_envs() const
{
    std::unique_lock<std::mutex> locker(mtx_);
    if (strnum_env_ && numstr_env_)
        return mgpp::err::make_ok();
    
    auto strnum_db_path = memepp::c_format(2048, "%s/%s/strnum.%s",
        dir_path_.c_str(), subdir_.c_str(), "db");

    auto numstr_db_path = memepp::c_format(2048, "%s/%s/numstr.%s",
        dir_path_.c_str(), subdir_.c_str(), "db");

    std::error_code errc;
    ghc::filesystem::create_directories(mm_to<std::string>(dir_path_), errc);
    if (!errc)
        ghc::filesystem::create_directories(mm_to<std::string>(strnum_db_path), errc);
    if (!errc)
        ghc::filesystem::create_directories(mm_to<std::string>(numstr_db_path), errc);
    if (errc) {
        return mgpp::err{ mgec__from_posix_err(int(errc.value())), 
            "failed to create directory for lmdb_based_id_mapper" };
    }

    ::MDB_env* strnum_env = nullptr;
    auto ec = ::mdb_env_create(&strnum_env);
    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        return mgpp::err{ MGEC__ERR, 
            "failed to create lmdb env for lmdb_based_id_mapper" };
    }

    auto strnum_env_cleanup = megopp::util::scope_cleanup__create(
        [&] { 
            ::mdb_env_close(strnum_env); 
            ghc::filesystem::remove(mm_to<std::string>(strnum_db_path));
        });

    ec = ::mdb_env_set_mapsize(strnum_env, db_mapsize_);
    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        return mgpp::err{ MGEC__ERR, 
            "failed to set mapsize for lmdb env for lmdb_based_id_mapper" };
    }

#if defined(MDBX_LIFORECLAIM)
        ec = ::mdb_env_open(strnum_env, strnum_db_path.c_str(), MDB_CREATE | MDB_WRITEMAP | MDBX_LIFORECLAIM, 0664);
#else
        ec = ::mdb_env_open(strnum_env, strnum_db_path.c_str(), MDB_CREATE | MDB_WRITEMAP, 0664);
#endif

    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        return mgpp::err{ MGEC__ERR, 
            "failed to open lmdb env for lmdb_based_id_mapper" };
    }

    ::MDB_env* numstr_env = nullptr;
    ec = ::mdb_env_create(&numstr_env);
    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        return mgpp::err{ MGEC__ERR, 
            "failed to create lmdb env for lmdb_based_id_mapper" };
    }

    auto numstr_env_cleanup = megopp::util::scope_cleanup__create(
        [&]() { 
            ::mdb_env_close(numstr_env); 
            ghc::filesystem::remove(mm_to<std::string>(numstr_db_path));
        });
    
    ec = ::mdb_env_set_mapsize(numstr_env, db_mapsize_);
    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        return mgpp::err{ MGEC__ERR, 
            "failed to set mapsize for lmdb env for lmdb_based_id_mapper" };
    }

#if defined(MDBX_LIFORECLAIM)
        ec = ::mdb_env_open(numstr_env, numstr_db_path.c_str(), MDB_CREATE | MDB_WRITEMAP | MDBX_LIFORECLAIM, 0664);
#else
        ec = ::mdb_env_open(numstr_env, numstr_db_path.c_str(), MDB_CREATE | MDB_WRITEMAP, 0664);
#endif

    if (MEGO_SYMBOL__UNLIKELY(ec != 0)) {
        return mgpp::err{ MGEC__ERR, 
            "failed to open lmdb env for lmdb_based_id_mapper" };
    }

    auto strnum_env_ptr = std::make_shared<lmdb_env>(strnum_env);
    auto numstr_env_ptr = std::make_shared<lmdb_env>(numstr_env);

    strnum_env_cleanup.cancel();
    numstr_env_cleanup.cancel();

    strnum_env_ = std::move(strnum_env_ptr);
    numstr_env_ = std::move(numstr_env_ptr);

    return mgpp::err::make_ok();
}

}} // namespace mmbkpp::app

#endif // !MMBKPP_APP_LMDB_BASED_ID_MAPPER_HPP_INCLUDED
