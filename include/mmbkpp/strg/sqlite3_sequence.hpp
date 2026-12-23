
#ifndef MMBKPP_STRG_SQLITE3_SEQUENCE_HPP_INCLUDED
#define MMBKPP_STRG_SQLITE3_SEQUENCE_HPP_INCLUDED

#include <mego/util/std/time.h>
#include <mego/util/get_temp_path.h>
#include <mego/fs/dir.h>
#include <mego/hardware/disk/disk.h>
#include <mego/predef/os/linux.h>

#if MEGO_OS__LINUX__AVAILABLE
#   include <unistd.h>
#   include <fcntl.h>
#endif

#include "sqlite3_hdl.hpp"

#include <set>
#include <map>
#include <mutex>
#include <functional>
#include <utility>

#include <fmt/format.h>
#include <memepp/convert/std/wstring.hpp>
#include <memepp/convert/std/string.hpp>
#include <memepp/convert/fmt.hpp>
#include <memepp/convert/common.hpp>
#include <memepp/string_builder.hpp>
#include <memepp/string_view.hpp>
#include <memepp/split/self.hpp>
#include <memepp/native.hpp>
#include <mmutilspp/fs/program_path.hpp>
#include <ghc/filesystem.hpp>

namespace outcome = OUTCOME_V2_NAMESPACE;

namespace mmbkpp {
namespace strg { 

// The directory managed by this type (dir_path()) is dedicated to
// sqlite3_sequence only. Valid entries follow the layout produced by
// make_filename() / make_filepath(): every subdirectory is a zero-padded
// 16-digit index id and every database file is
// "<prefix>.<zero-padded 16-digit node id>.<suffix>".
//
// The scanning, cleanup, copy and move paths do not reverse-validate that
// layout: they accept any file with the configured suffix whose name splits
// on '.' into exactly three parts, take atoll() of the middle part as the
// node id, and take atoll() of the directory name as the index id. Do not put
// unrelated files or directories here: a file such as "report.2024.db" would
// be treated as node 2024 and may be removed, moved or copied, and
// try_clean_dir_to_limit() counts every regular file in this directory
// toward max_kb.
struct sqlite3_sequence : public std::enable_shared_from_this<sqlite3_sequence>
{
    using count_t = mmint_t;
    using node_id_t  = mmint_t;
    using index_id_t = mmint_t;

    using open_after_create_table_cb_t = 
        std::function<void(const sqlite3_hdl_sptr&, const memepp::string&, index_id_t, node_id_t)>;

    enum class level_t
    {
        trace      = 0,
        debug      = 1,
        info       = 2,
        warn       = 3,
        error      = 4,
        critical   = 5,
        off        = 6,
    };

    using log_cb_t = std::function<void(level_t, const memepp::string_view&)>;

    enum class hdl_status_t 
    {
        ok,
        opening,
        busy,
        unavailabled,
        wait_for_close
    };

    enum class dbfile_status_t 
    {
        ok,
        wait_for_move,
        wait_for_remove,
    };

    enum class sort_t 
    {    
        node_asc,
        node_desc,
    };

    enum class old_action_t
    {
        none,
        remove_old,
        move_old,
    };

    //! How rename_sqlite_file() treats a destination file set that already exists.
    enum class overwrite_policy_t
    {
        reject_existing,      //!< fail with std::errc::file_exists, touch nothing
        backup_and_replace,   //!< move the existing set to "<name>.bak", restore on failure
    };

    sqlite3_sequence();

    memepp::string filename(node_id_t _node) const;
    memepp::string filepath(index_id_t _index, node_id_t _node) const;

    memepp::string dir_path() const;
    memepp::string file_prefix() const;
    memepp::string file_suffix() const;
    memepp::string table_name() const;

    // online mode
    mgpp::err set_dir_path(const memepp::string& _path);
    mgpp::err set_dir_path(const memepp::string& _path, old_action_t _action);

    mgpp::err set_dir_path_and_move(const memepp::string& _path);
    mgpp::err set_dir_path_and_nothing(const memepp::string& _path);

    mgpp::err copy_all_to_path(const memepp::string& _path);

    void set_file_prefix(const memepp::string& _prefix);
    void set_file_suffix(const memepp::string& _suffix);
    void set_table_name (const memepp::string& _name);
    void set_open_after_create_table_cb(const open_after_create_table_cb_t& _cb);
    void set_max_kb(mmint_t _max_kb);
    void set_max_hdl_count(mmint_t _count);
    void set_log_cb(const log_cb_t& _cb);

    void set_should_checkpoint_truncate_on_close(bool _should) noexcept
    {
        should_checkpoint_truncate_on_close_ = _should;
    }

    outcome::checked<sqlite3_hdl_sptr, mgpp::err>
        get_rw_hdl(index_id_t _index, node_id_t _node, bool _create_if_not_exist = true);
    outcome::checked<sqlite3_hdl_sptr, mgpp::err>
        get_rw_hdl_wait_for(
            index_id_t _index, node_id_t _node, 
            std::chrono::milliseconds _ms, bool _create_if_not_exist = true);
    outcome::checked<sqlite3_hdl_sptr, mgpp::err>
        get_rw_hdl_and_retry(
            index_id_t _index, node_id_t _node, 
            mmint_t _try_count, bool _create_if_not_exist = true);
    outcome::checked<sqlite3_hdl_sptr, mgpp::err>
        get_ro_hdl(index_id_t _index, node_id_t _node);
    outcome::checked<sqlite3_hdl_sptr, mgpp::err>
        get_ro_hdl_wait_for(index_id_t _index, node_id_t _node, std::chrono::milliseconds _ms);
    outcome::checked<sqlite3_hdl_sptr, mgpp::err>
        get_ro_hdl_and_retry(index_id_t _index, node_id_t _node, mmint_t _try_count);

    outcome::checked<count_t, mgpp::err>
        check_hdl_limit_and_clean();

    outcome::checked<count_t, mgpp::err> 
        try_clean_dir_to_limit(sort_t _sort = sort_t::node_asc);

    outcome::checked<count_t, mgpp::err> 
        try_clean_dir_by_removing_out_of_range(
            node_id_t _less_than_node, node_id_t _more_than_node = MMINT_MAX);

    outcome::checked<count_t, mgpp::err> try_close_idle_hdl();

    outcome::checked<count_t, mgpp::err>
        try_checkpoint_idle_files(mmint_t _idle_seconds);

    static mgpp::err global_init();

    static memepp::string make_filename(
        const memepp::string& _file_prefix,
        const memepp::string& _file_suffix,
        node_id_t _node);
    static memepp::string make_filepath(
        const memepp::string& _dir_path,
        const memepp::string& _file_prefix,
        const memepp::string& _file_suffix,
        index_id_t _index, node_id_t _node);

    static void on_close_hdl(const std::shared_ptr<void>& _userdata);
    static void on_preclose_hdl(sqlite3_hdl* _hdl, const std::shared_ptr<void>& _userdata);

    //! Flushes the file data to the disk. No-op outside Linux.
    static void sync_file(const ghc::filesystem::path& _path);
    //! Flushes the directory entries to the disk. No-op outside Linux.
    static void sync_dir(const ghc::filesystem::path& _dir);

    static void copy_sqlite_file  (const ghc::filesystem::path& _from, const ghc::filesystem::path& _to, std::error_code& _ec);
    //! Moves the database file set (main, -wal, -shm); rejects an existing destination set.
    static void rename_sqlite_file(const ghc::filesystem::path& _from, const ghc::filesystem::path& _to, std::error_code& _ec);
    static void rename_sqlite_file(
        const ghc::filesystem::path& _from, const ghc::filesystem::path& _to,
        overwrite_policy_t _policy, std::error_code& _ec);
    static bool remove_sqlite_file(const ghc::filesystem::path& _path, std::error_code& _ec);
private:

    outcome::checked<sqlite3_hdl_sptr, mgpp::err>
        get_hdl(index_id_t _index, node_id_t _node, bool _is_readonly, bool _create_if_not_exist);

    void log(level_t _level, const memepp::string_view& _msg);


    struct __hdl_tuple
    {

        inline void reset()
        {
            ro.reset();
            rw.reset();
        }

        sqlite3_hdl_sptr ro;
        sqlite3_hdl_sptr rw;
    };

    struct __node_close_state
    {
        mutable std::mutex mtx_;
        int live_hdl_count_ = 0;
        dbfile_status_t pending_status_ = dbfile_status_t::ok;
        memepp::string pending_filepath_;
        bool removal_claimed_ = false;

        // Ensures that only one thread performs the physical file removal for
        // this node (cleanup, try_remove and handle-close paths can race).
        bool claim_removal()
        {
            std::lock_guard<std::mutex> locker(mtx_);
            if (removal_claimed_)
                return false;
            removal_claimed_ = true;
            return true;
        }

        void release_removal_claim()
        {
            std::lock_guard<std::mutex> locker(mtx_);
            removal_claimed_ = false;
        }

        // True while at least one handle object has not finished its close
        // callback yet (including a handle whose destructor is still inside
        // sqlite3_close()). Such a file must not be removed yet.
        bool has_live_hdls() const
        {
            std::lock_guard<std::mutex> locker(mtx_);
            return live_hdl_count_ > 0;
        }
    };

    struct __hdl_onclose_data
    {
        __hdl_onclose_data()
            : index_id_(-1)
            , node_id_(-1)
            , is_readonly_(false)
            , dbfile_status_(dbfile_status_t::ok)
        {}

        index_id_t index_id_;
        node_id_t  node_id_;
        bool is_readonly_;
        std::weak_ptr<sqlite3_sequence> seq_;
        // The concrete node instance this handle was opened for; keeps the
        // close callback bound to that instance instead of looking it up by ids.
        std::weak_ptr<void> node_info_;
        // Shared pending-operation state for all handles of this node; survives
        // destruction of the sequence so the close callback can still tell
        // whether the file has to be removed and whether this is the last close.
        std::shared_ptr<__node_close_state> close_state_;
        
        // mutex to protect concurrent access
        mutable std::mutex mtx_;
        // persistent state for file operations when seq_ is expired
        dbfile_status_t dbfile_status_;
        memepp::string old_filepath_;
        memepp::string new_filepath_;
        // Deferred copies requested while the handle was open. Kept here as
        // well so they can still run if the sequence is gone before the handle
        // is closed. Each entry is (source, destination).
        std::vector<std::pair<memepp::string, memepp::string>> copy_to_list_;
    };

    struct __node_info 
    {
        __node_info()
            : index_id_(-1)
            , node_id_(-1)
            , last_access_ts_(mgu_timestamp_get())
            , dbfile_status_(dbfile_status_t::ok)
            , hdl_status_(hdl_status_t::ok)
            //, old_action_(old_action_t::none)
        {
            close_state_ = std::make_shared<__node_close_state>();
        }

        inline constexpr index_id_t index_id__st() const noexcept { return index_id_; }
        inline constexpr node_id_t node_id__st() const noexcept { return node_id_; }

        inline constexpr mgu_timestamp_t last_access_ts__st() const noexcept { return last_access_ts_; }
        
        inline constexpr dbfile_status_t  db_file_status__st() const noexcept { return dbfile_status_; }
        inline constexpr hdl_status_t hdl_status__st() const noexcept { return hdl_status_; }

        inline bool has_ro_hdl_ref__st() const 
        {
            auto count = s_ro_hdl_.use_count();
            if (count)
                return count > 1;
            else
                return !w_ro_hdl_.expired();
        }
        
        inline bool has_rw_hdl_ref__st() const
        {
            auto count = s_rw_hdl_.use_count();
            if (count)
                return count > 1;
            else
                return !w_rw_hdl_.expired();
        }
        
        inline bool has_hdl_ref__st() const
        {
            return has_ro_hdl_ref__st() || has_rw_hdl_ref__st();
        }
        
        inline bool has_internal_hdl__st() const
        {
            return s_ro_hdl_ || s_rw_hdl_;
        }

        inline memepp::string filename__st() const
        {
            return sqlite3_sequence::make_filename(file_prefix_, file_suffix_, node_id_);
        }

        inline memepp::string filepath__st() const
        {
            return sqlite3_sequence::make_filepath(dir_path_, file_prefix_, file_suffix_, index_id_, node_id_);
        }

        inline __hdl_tuple release_hdl__st()
        {
            __hdl_tuple hdls;
            hdls.ro.swap(s_ro_hdl_);
            hdls.rw.swap(s_rw_hdl_);
            return hdls;
        }

        mgpp::err try_remove();
        mgpp::err try_move_to(const memepp::string& _filepath);
        mgpp::err try_copy_to(const memepp::string& _filepath);
        

        inline void set_hdl__st(bool _readonly, const sqlite3_hdl_sptr& _hdl)
        {
            if (_readonly) {
                s_ro_hdl_ = _hdl;
                w_ro_hdl_ = _hdl;
            }
            else {
                s_rw_hdl_ = _hdl;
                w_rw_hdl_ = _hdl;
            }
        }

        mutable std::mutex mtx_;
        index_id_t index_id_;
        node_id_t  node_id_;
        mgu_timestamp_t last_access_ts_;
        dbfile_status_t dbfile_status_;
        hdl_status_t hdl_status_;
        //old_action_t old_action_;

        sqlite3_hdl_sptr s_rw_hdl_;
        sqlite3_hdl_sptr s_ro_hdl_;
        std::weak_ptr<sqlite3_hdl> w_rw_hdl_;
        std::weak_ptr<sqlite3_hdl> w_ro_hdl_;
        
        memepp::string dir_path_;
        memepp::string file_prefix_;
        memepp::string file_suffix_;
        
        std::vector<std::tuple<mgu_timestamp_t, memepp::string>> copy_to_list_;
        std::shared_ptr<__node_close_state> close_state_;
        bool removing_ = false;
    };
    using __node_info_sptr = std::shared_ptr<__node_info>;

    struct __index_info
    {
        mutable std::mutex mtx_;
        std::map<node_id_t, __node_info_sptr> nodes_;
    };
    using __index_info_sptr = std::shared_ptr<__index_info>;

    // Mark the node for deferred removal, register the pending state in the
    // close data of every live handle and release the internal handle
    // references. Caller must hold _node_info->mtx_ and keep the returned
    // tuple alive until after that mutex is unlocked.
    __hdl_tuple defer_remove_file(const __node_info_sptr& _node_info);

    mutable std::mutex mtx_;
    mmint_t max_kb_;
    mmint_t max_idle_seconds_;
    mmint_t max_hdl_count_;
    bool should_checkpoint_truncate_on_close_ = false;
    //hdl_status_t all_hdl_status_;

    memepp::string dir_path_;
    memepp::string file_prefix_;
    memepp::string file_suffix_;
    memepp::string table_name_;
    
    std::shared_ptr<open_after_create_table_cb_t> open_after_create_table_cb_;
    std::shared_ptr<log_cb_t> log_cb_;

    std::map<index_id_t, __index_info_sptr> index_infos_;
    std::vector<__node_info_sptr> old_nodes_;
    
    std::deque<std::tuple<index_id_t, node_id_t>> opened_id_tuples_;
};

inline mgpp::err sqlite3_sequence::__node_info::try_remove()
{
    std::unique_lock<std::mutex> locker{ mtx_ };
    if (has_hdl_ref__st())
        return mgpp::err{ MGEC__BUSY };
    if (close_state_ && close_state_->has_live_hdls())
        return mgpp::err{ MGEC__BUSY };

    memepp::string src_path;
    do {
        sqlite3_hdl_sptr ro_hdl;
        sqlite3_hdl_sptr rw_hdl;
        ro_hdl.swap(s_ro_hdl_);
        rw_hdl.swap(s_rw_hdl_);
        src_path = filepath__st();
        locker.unlock();
    } while (0);
    
    auto native_src_path = mm_to<memepp::native_string>(src_path);
    std::error_code ecode;
    if (close_state_ && !close_state_->claim_removal())
        return mgpp::err{ MGEC__OK };

    if (ghc::filesystem::exists(native_src_path, ecode) && !ecode)
    {
        // log(level_t::trace, mm_view(
        //     fmt::format("try_remove; remove file operations: file_path='{}'", src_path)));
        remove_sqlite_file(native_src_path, ecode);
    }
    if (ecode && close_state_)
        close_state_->release_removal_claim();
    
    return mgpp::into_err(ecode);
}

inline mgpp::err sqlite3_sequence::__node_info::try_move_to(const memepp::string& _filepath)
{
    memepp::string src_path;
    do {
        sqlite3_hdl_sptr ro_hdl;
        sqlite3_hdl_sptr rw_hdl;
        std::unique_lock<std::mutex> locker(mtx_);
        if (has_hdl_ref__st())
            return mgpp::err{ MGEC__BUSY };
        ro_hdl.swap(s_ro_hdl_);
        rw_hdl.swap(s_rw_hdl_);
        src_path = filepath__st();
        locker.unlock();
    } while (0);

    auto native_src_path = mm_to<memepp::native_string>(src_path);
    std::error_code ecode;
    if (ghc::filesystem::exists(native_src_path) && !ecode)
    {
        rename_sqlite_file(native_src_path, mm_to<memepp::native_string>(_filepath), ecode);
    }
    return mgpp::into_err(ecode);
}

inline mgpp::err sqlite3_sequence::__node_info::try_copy_to(const memepp::string& _filepath)
{
    memepp::string src_path;
    do {
        sqlite3_hdl_sptr ro_hdl;
        sqlite3_hdl_sptr rw_hdl;
        std::lock_guard<std::mutex> locker(mtx_);
        if (has_hdl_ref__st())
            return mgpp::err{ MGEC__BUSY };
        ro_hdl.swap(s_ro_hdl_);
        rw_hdl.swap(s_rw_hdl_);
        src_path = filepath__st();
    } while (0);

    std::error_code ecode;
    copy_sqlite_file(mm_to<memepp::native_string>(src_path), mm_to<memepp::native_string>(_filepath), ecode);
    if (ecode)
        return mgpp::into_err(ecode);

    return mgpp::err{ MGEC__OK };
}

inline sqlite3_sequence::__hdl_tuple
    sqlite3_sequence::defer_remove_file(const __node_info_sptr& _node_info)
{
    auto fpath = _node_info->filepath__st();
    _node_info->dbfile_status_ = dbfile_status_t::wait_for_remove;
    _node_info->hdl_status_ = hdl_status_t::unavailabled;

    auto state = _node_info->close_state_;
    if (state) {
        std::lock_guard<std::mutex> locker(state->mtx_);
        state->pending_status_ = dbfile_status_t::wait_for_remove;
        state->pending_filepath_ = fpath;
    }

    auto register_close_data = [&](const sqlite3_hdl_sptr& _hdl)
    {
        if (!_hdl)
            return;
        auto userdata = _hdl->userdata();
        if (!userdata)
            return;
        auto data = std::static_pointer_cast<__hdl_onclose_data>(userdata);
        std::lock_guard<std::mutex> locker(data->mtx_);
        data->dbfile_status_ = dbfile_status_t::wait_for_remove;
        data->old_filepath_ = fpath;
    };

    register_close_data(_node_info->s_ro_hdl_);
    register_close_data(_node_info->s_rw_hdl_);
    if (!_node_info->s_ro_hdl_)
        register_close_data(_node_info->w_ro_hdl_.lock());
    if (!_node_info->s_rw_hdl_)
        register_close_data(_node_info->w_rw_hdl_.lock());

    return _node_info->release_hdl__st();
}

sqlite3_sequence::sqlite3_sequence()
    : max_kb_(3 * 1024 * 1024)
    , max_idle_seconds_(600)
    , max_hdl_count_(128)
    //, all_hdl_status_(hdl_status_t::ok)
    , dir_path_(mmupp::fs::relative_with_program_path("db_seqs"))
    , file_prefix_("node")
    , file_suffix_("db")
    , table_name_ ("data")
{}

inline memepp::string sqlite3_sequence::filename(node_id_t _node) const
{
    std::lock_guard<std::mutex> locker(mtx_);
    return make_filename(file_prefix_, file_suffix_, _node);
}

inline memepp::string sqlite3_sequence::filepath(index_id_t _index, node_id_t _node) const
{
    std::lock_guard<std::mutex> locker(mtx_);
    return make_filepath(dir_path_, file_prefix_, file_suffix_, _index, _node);
}

inline memepp::string sqlite3_sequence::dir_path() const
{
    std::lock_guard<std::mutex> locker(mtx_);
    return dir_path_;
}

inline memepp::string sqlite3_sequence::file_prefix() const
{
    std::lock_guard<std::mutex> locker(mtx_);
    return file_prefix_;
}

inline memepp::string sqlite3_sequence::file_suffix() const
{
    std::lock_guard<std::mutex> locker(mtx_);
    return file_suffix_;
}

inline memepp::string sqlite3_sequence::table_name() const
{
    std::lock_guard<std::mutex> locker(mtx_);
    return table_name_;
}

inline mgpp::err sqlite3_sequence::set_dir_path(const memepp::string& _path)
{
    return set_dir_path_and_nothing(_path);
}

inline mgpp::err sqlite3_sequence::set_dir_path(const memepp::string& _path, old_action_t _action)
{
    std::error_code ecode;
    if (ghc::filesystem::is_regular_file(mm_to<memepp::native_string>(_path), ecode))
        return mgpp::err{ MGEC__ERR, "path is a file" };
    if (ecode && ecode != std::make_error_condition(std::errc::no_such_file_or_directory))
        return mgpp::into_err(ecode);

    switch (_action) {
    case old_action_t::move_old: {
        return set_dir_path_and_move(_path);
    }
    default:
    {
        return set_dir_path_and_nothing(_path); 
    }
    }
    //if (!_move_olds) {
    //    if (index_infos_.empty()) {
    //        dir_path_ = _path;
    //        return mgpp::err::make_ok();
    //    }
    //}

    return mgpp::err::make_ok();
}


inline mgpp::err sqlite3_sequence::set_dir_path_and_move(const memepp::string& _path)
{
    auto dst_dirpath = ghc::filesystem::path{ mm_to<memepp::native_string>(_path) };
    auto src_dirpath = mm_to<memepp::native_string>(dir_path());
    if (src_dirpath == dst_dirpath)
        return mgpp::err::make_ok();

    std::error_code ecode;
    if (ghc::filesystem::is_regular_file(dst_dirpath, ecode))
        return mgpp::err{ MGEC__ERR, "path is a file" };
    if (ecode && ecode != std::make_error_condition(std::errc::no_such_file_or_directory))
        return mgpp::into_err(ecode);

    auto ec = mgfs__check_and_create_dirs_if_needed(
        _path.data(), _path.size(), 1, 0);
    if (ec) {
        return mgpp::err{ ec, "create dirs failed" };
    }

    if (!ghc::filesystem::is_directory(src_dirpath, ecode))
    {
        std::unique_lock<std::mutex> locker(mtx_);
        dir_path_ = _path;
        return mgpp::err::make_ok();
    }
    if (ecode)
        return mgpp::into_err(ecode);

    struct move_item_t
    {
        ghc::filesystem::path src;
        ghc::filesystem::path dst;
        __index_info_sptr index_info;
        __node_info_sptr  node_info;
        bool deferred = false;   // node still has an external handle
    };
    std::vector<move_item_t> plan;

    auto dir_iter = ghc::filesystem::directory_iterator(src_dirpath, ecode);
    auto dir_end  = ghc::filesystem::directory_iterator();
    if (ecode)
        return mgpp::into_err(ecode);

    for (; dir_iter != dir_end; ++dir_iter)
    {
        if (!ghc::filesystem::is_directory(dir_iter->status(ecode)))
            continue;
        if (ecode) {
            continue;
        }

        auto index_name = dir_iter->path().filename().string();
        auto index_iter = ghc::filesystem::directory_iterator(dir_iter->path(), ecode);
        auto index_end  = ghc::filesystem::directory_iterator();
        auto index_id   = static_cast<index_id_t>(atoll(index_name.data()));
        if (ecode)
            continue;

        auto dst_index_path = fmt::format("{}/{}", _path, index_name);
        ec = mgfs__check_and_create_dirs_if_needed(
            dst_index_path.data(), dst_index_path.size(), 1, 0);
        if (ec) {
            return mgpp::err{ ec, "create dirs failed" };
        }

        __index_info_sptr index_info;
        {
            std::unique_lock<std::mutex> locker(mtx_);
            auto iit = index_infos_.find(index_id);
            if (iit != index_infos_.end())
                index_info = iit->second;
        }

        auto add_item = [&](const ghc::filesystem::path& _src,
                            const std::string& _dst_name,
                            const __index_info_sptr& _index_info,
                            const __node_info_sptr& _node_info,
                            bool _deferred) -> mgpp::err
        {
            ghc::filesystem::path dst = fmt::format("{}/{}", dst_index_path, _dst_name);
            ghc::filesystem::path dst_wal = dst;
            ghc::filesystem::path dst_shm = dst;
            dst_wal += MMN_TEXT("-wal");
            dst_shm += MMN_TEXT("-shm");

            const ghc::filesystem::path* dst_paths[3] = { &dst, &dst_wal, &dst_shm };
            for (auto* p : dst_paths)
            {
                std::error_code exists_ec;
                bool exists = ghc::filesystem::exists(*p, exists_ec);
                if (exists_ec)
                    return mgpp::into_err(exists_ec);
                if (exists)
                    return mgpp::err{ MGEC__EXIST, "destination file exists" };
            }

            move_item_t item;
            item.src = _src;
            item.dst = std::move(dst);
            item.index_info = _index_info;
            item.node_info = _node_info;
            item.deferred = _deferred;
            plan.push_back(std::move(item));
            return mgpp::err::make_ok();
        };

        if (!index_info) {
            auto file_suffix = mm_into<memepp::native_string>(memepp::string{ "." + file_suffix_ });

            for (; index_iter != index_end; ++index_iter)
            {
                if (index_iter->path().extension().native() != file_suffix)
                    continue;

                if (!ghc::filesystem::exists(index_iter->path()))
                    continue;

                auto err = add_item(index_iter->path(),
                    index_iter->path().filename().string(), nullptr, nullptr, false);
                if (err)
                    return err;
            }
            continue;
        }

        for (; index_iter != index_end; ++index_iter)
        {
            if (!ghc::filesystem::is_regular_file(index_iter->status(ecode)))
                continue;

            if (ecode) {
                continue;
            }

            auto node_name = index_iter->path().filename().string();

            std::vector<memepp::string_view> node_name_parts;
            memepp::split(memepp::view(node_name), ".",
                memepp::split_behavior_t::skip_empty_parts, std::back_inserter(node_name_parts));

            if (node_name_parts.size() != 3)
                continue;

            auto node_id = static_cast<node_id_t>(atoll(node_name_parts[1].to_string().data()));

            __node_info_sptr node_info;
            std::unique_lock<std::mutex> index_locker(index_info->mtx_);
            auto nit = index_info->nodes_.find(node_id);
            if (nit != index_info->nodes_.end())
                node_info = nit->second;
            index_locker.unlock();
            
            if (!node_info) {
                auto err = add_item(index_iter->path(), node_name, nullptr, nullptr, false);
                if (err)
                    return err;
                continue;
            }

            std::unique_lock<std::mutex> node_locker(node_info->mtx_);
            auto node_filepath = node_info->filepath__st();
            if (index_iter->path() != ghc::filesystem::path{ mm_into<memepp::native_string>(node_filepath) })
            {
                node_locker.unlock();
                continue;
            }
            bool deferred = node_info->has_hdl_ref__st();
            node_locker.unlock();

            auto err = add_item(index_iter->path(), node_name, index_info, node_info, deferred);
            if (err)
                return err;
        }
    }

    // ---- Phase 2: move files; on failure move back what was moved ----
    std::vector<size_t> moved;
    for (size_t i = 0; i < plan.size(); ++i)
    {
        if (plan[i].deferred)
            continue;

        auto& item = plan[i];
        if (item.node_info)
        {
            // Release the cached handle so the file can be renamed on Windows.
            std::unique_lock<std::mutex> node_locker(item.node_info->mtx_);
            sqlite3_hdl_sptr ro_hdl;
            sqlite3_hdl_sptr rw_hdl;
            ro_hdl.swap(item.node_info->s_ro_hdl_);
            rw_hdl.swap(item.node_info->s_rw_hdl_);
            node_locker.unlock();
        }

        std::error_code move_ec;
        rename_sqlite_file(item.src, item.dst, move_ec);
        if (move_ec)
        {
            for (auto it = moved.rbegin(); it != moved.rend(); ++it)
            {
                auto& done_item = plan[*it];
                std::error_code rollback_ec;
                rename_sqlite_file(done_item.dst, done_item.src, rollback_ec);
                if (rollback_ec)
                {
                    log(level_t::error, mm_view(fmt::format(
                        "set_dir_path_and_move; rollback failed; file='{}', error='{}'",
                        done_item.dst.string(), rollback_ec.message())));
                }
            }
            return mgpp::into_err(move_ec);
        }
        moved.push_back(i);
    }

    // ---- Phase 3: commit - every synchronous move succeeded ----
    {
        std::unique_lock<std::mutex> locker(mtx_);
        dir_path_ = _path;
    }

    for (auto& item : plan)
    {
        if (!item.node_info)
            continue;

        auto node_info = item.node_info;
        auto index_info = item.index_info;
        auto node_id = node_info->node_id__st();

        if (!item.deferred)
        {
            // File is under the new directory; drop the stale entry so the
            // next access recreates it against the new dir_path_.
            std::unique_lock<std::mutex> index_locker(index_info->mtx_);
            auto nit = index_info->nodes_.find(node_id);
            if (nit != index_info->nodes_.end() && nit->second == node_info)
                index_info->nodes_.erase(nit);
            continue;
        }

        // Node holds an external handle: the file travels on handle close
        // (on_close_hdl). Record the pending move there.
        std::unique_lock<std::mutex> node_locker(node_info->mtx_);
        sqlite3_hdl_sptr ro_hdl;
        sqlite3_hdl_sptr rw_hdl;
        ro_hdl.swap(node_info->s_ro_hdl_);
        rw_hdl.swap(node_info->s_rw_hdl_);
        node_info->dbfile_status_ = dbfile_status_t::wait_for_move;
        node_info->hdl_status_ = hdl_status_t::busy;

        auto new_filepath = make_filepath(
            _path, file_prefix_, file_suffix_,
            node_info->index_id__st(), node_info->node_id__st());
        auto old_filepath = node_info->filepath__st();

        if (ro_hdl) {
            auto hdl_data = std::static_pointer_cast<__hdl_onclose_data>(ro_hdl->userdata());
            if (hdl_data) {
                std::lock_guard<std::mutex> data_lock(hdl_data->mtx_);
                hdl_data->dbfile_status_ = dbfile_status_t::wait_for_move;
                hdl_data->old_filepath_ = old_filepath;
                hdl_data->new_filepath_ = new_filepath;
            }
        }
        if (rw_hdl) {
            auto hdl_data = std::static_pointer_cast<__hdl_onclose_data>(rw_hdl->userdata());
            if (hdl_data) {
                std::lock_guard<std::mutex> data_lock(hdl_data->mtx_);
                hdl_data->dbfile_status_ = dbfile_status_t::wait_for_move;
                hdl_data->old_filepath_ = old_filepath;
                hdl_data->new_filepath_ = new_filepath;
            }
        }
        node_locker.unlock();
    }

    return mgpp::err::make_ok();
}

inline mgpp::err sqlite3_sequence::set_dir_path_and_nothing(const memepp::string& _path)
{
    if (dir_path() == _path)
        return mgpp::err::make_ok();

    std::error_code ecode;
    if (ghc::filesystem::is_regular_file(mm_to<memepp::native_string>(_path), ecode))
        return mgpp::err{ MGEC__ERR, "path is a file" };
    if (ecode && ecode != std::make_error_condition(std::errc::no_such_file_or_directory))
        return mgpp::into_err(ecode);

    std::unique_lock<std::mutex> locker(mtx_);
    if (index_infos_.empty()) {
        dir_path_ = _path;
        return mgpp::err::make_ok();
    }

    index_id_t curr_index_id = index_infos_.begin()->first;
    dir_path_ = _path;
    locker.unlock();

    for (bool is_iloop = true; is_iloop; ) 
    {
        index_id_t next_index_id;
        MEGOPP_UTIL__ON_SCOPE_CLEANUP([&]
        {
            curr_index_id = next_index_id;
        });

        locker.lock();
        auto iit = index_infos_.find(curr_index_id);
        if (iit == index_infos_.end())
        {
            locker.unlock();
            break;
        }
        auto index_info = iit->second;
        iit = std::next(iit);
        if (iit == index_infos_.end()) {
            is_iloop = false;
            next_index_id = -1;
        }
        else {
            next_index_id = iit->first;
        }
        locker.unlock();

        std::unique_lock<std::mutex> index_locker(index_info->mtx_);
        if (index_info->nodes_.empty())
        {
            index_locker.unlock();
            locker.lock();
            index_infos_.erase(curr_index_id);
            locker.unlock();
            continue;
        }

        auto curr_node_id = index_info->nodes_.begin()->first;
        index_locker.unlock();

        for (bool is_nloop = true; is_nloop;)
        {
            node_id_t next_node_id;
            MEGOPP_UTIL__ON_SCOPE_CLEANUP([&]
            {
                curr_node_id = next_node_id;
            });

            index_locker.lock();
            auto nit = index_info->nodes_.find(curr_node_id);
            if (nit == index_info->nodes_.end())
            {
                index_locker.unlock();
                break;
            }
            auto node_info = nit->second;
            nit = std::next(nit);
            if (nit == index_info->nodes_.end()) 
            {
                is_nloop = false;
                next_node_id = -1;
            }
            else {
                next_node_id = nit->first;
            }
            
            index_info->nodes_.erase(curr_node_id);
            index_locker.unlock();
            
        }
    }
    
    return mgpp::err::make_ok();
}

inline mgpp::err sqlite3_sequence::copy_all_to_path(const memepp::string& _path)
{
    auto dst_dirpath = ghc::filesystem::path{ mm_to<memepp::native_string>(_path) };
    auto src_dirpath = mm_to<memepp::native_string>(dir_path());
    if (src_dirpath == dst_dirpath)
        return mgpp::err::make_ok();

    std::error_code ecode;
    if (ghc::filesystem::is_regular_file(dst_dirpath, ecode))
        return mgpp::err{ MGEC__ERR, "path is a file" };
    if (ecode && ecode != std::make_error_condition(std::errc::no_such_file_or_directory))
        return mgpp::into_err(ecode);

    auto ec = mgfs__check_and_create_dirs_if_needed(
        _path.data(), _path.size(), 1, 0);
    if (ec) {
        return mgpp::err{ ec, "create dirs failed" };
    }

    std::unique_lock<std::mutex> locker(mtx_);
    //dir_path_ = _path;
    locker.unlock();

    if (!ghc::filesystem::is_directory(src_dirpath, ecode))
        return mgpp::err::make_ok();
    if (ecode)
        return mgpp::into_err(ecode);

    auto dir_iter = ghc::filesystem::directory_iterator(src_dirpath, ecode);
    auto dir_end  = ghc::filesystem::directory_iterator();
    if (ecode)
        return mgpp::into_err(ecode);

    mgpp::err first_err = mgpp::err::make_ok();

    for (; dir_iter != dir_end; ++dir_iter)
    {
        if (!ghc::filesystem::is_directory(dir_iter->status(ecode)))
            continue;
        if (ecode) {
            continue;
        }

        auto index_name = dir_iter->path().filename().string();
        auto index_iter = ghc::filesystem::directory_iterator(dir_iter->path(), ecode);
        auto index_end  = ghc::filesystem::directory_iterator();
        auto index_id   = static_cast<index_id_t>(atoll(index_name.data()));
        if (ecode)
            return mgpp::into_err(ecode);

        auto dst_index_path = fmt::format("{}/{}", _path, index_name);
        ec = mgfs__check_and_create_dirs_if_needed(
            dst_index_path.data(), dst_index_path.size(), 1, 0);
        if (ec) {
            return mgpp::err{ ec, "create dirs failed" };
        }

        __index_info_sptr index_info;
        locker.lock();
        auto iit = index_infos_.find(index_id);
        if (iit != index_infos_.end())
            index_info = iit->second;
        locker.unlock();
        if (!index_info) {
            auto file_suffix = mm_into<memepp::native_string>(memepp::string{ "." + file_suffix_ });
            
            for (; index_iter != index_end; ++index_iter)
            {
                if (index_iter->path().extension().native() != file_suffix)
                    continue;
                
                if (!ghc::filesystem::exists(index_iter->path(), ecode))
                    continue;
                if (ecode) {
                    continue;
                }

                copy_sqlite_file(
                    index_iter->path(),
                    fmt::format("{}/{}", dst_index_path, index_iter->path().filename().string()), 
                    ecode
                );
                if (ecode && first_err.ok())
                    first_err = mgpp::into_err(ecode);
            }
            continue;
        }

        for (; index_iter != index_end; ++index_iter)
        {
            if (!ghc::filesystem::is_regular_file(index_iter->status(ecode)))
                continue;
            if (ecode) {
                continue;
            }

            auto node_name = index_iter->path().filename().string();

            std::vector<memepp::string_view> node_name_parts;
            memepp::split(memepp::view(node_name), ".",
                memepp::split_behavior_t::skip_empty_parts, std::back_inserter(node_name_parts));

            if (node_name_parts.size() != 3)
                continue;

            auto node_id = static_cast<node_id_t>(atoll(node_name_parts[1].to_string().data()));

            __node_info_sptr node_info;
            std::unique_lock<std::mutex> index_locker(index_info->mtx_);
            auto nit = index_info->nodes_.find(node_id);
            if (nit != index_info->nodes_.end())
                node_info = nit->second;
            index_locker.unlock();

            if (!node_info) {
                //std::error_code ecode;
                copy_sqlite_file(
                    index_iter->path(),
                    fmt::format("{}/{}", dst_index_path, index_iter->path().filename().string()), 
                    ecode
                );
                if (ecode && first_err.ok())
                    first_err = mgpp::into_err(ecode);
                continue;
            }

            std::unique_lock<std::mutex> node_locker(node_info->mtx_);
            auto node_filepath = node_info->filepath__st();
            if (index_iter->path() != ghc::filesystem::path{ mm_into<memepp::native_string>(node_filepath) })
            {
                node_locker.unlock();
                continue;
            }

            if (node_info->has_hdl_ref__st())
            {
                // The file cannot be copied while a caller still holds a
                // handle to this node. Mark the node busy so new handle
                // requests fail fast, release the sequence's own handle
                // reference so the handle closes as soon as the caller lets
                // go, and let on_close_hdl copy the file and reset the status.
                node_info->hdl_status_ = hdl_status_t::busy;

                auto dst_filepath = fmt::format("{}/{}", dst_index_path, node_name);
                auto dst_path = memepp::string{
                    dst_filepath.c_str(), static_cast<mmint_t>(dst_filepath.size()) };
                bool already_requested = false;
                for (const auto& copy_to : node_info->copy_to_list_)
                {
                    if (std::get<1>(copy_to) == dst_path)
                    {
                        already_requested = true;
                        break;
                    }
                }
                if (!already_requested)
                {
                    node_info->copy_to_list_.emplace_back(mgu_timestamp_get(), dst_path);

                    // Also keep the request on the handles themselves so it is
                    // still honoured when the sequence is destroyed before the
                    // handle is closed.
                    auto attach_copy = [&](const sqlite3_hdl_sptr& _hdl)
                    {
                        if (!_hdl)
                            return;
                        auto hdl_data = std::static_pointer_cast<__hdl_onclose_data>(_hdl->userdata());
                        if (!hdl_data)
                            return;
                        std::lock_guard<std::mutex> data_lock(hdl_data->mtx_);
                        hdl_data->copy_to_list_.emplace_back(node_filepath, dst_path);
                    };
                    attach_copy(node_info->s_rw_hdl_);
                    attach_copy(node_info->s_ro_hdl_);
                }

                sqlite3_hdl_sptr ro_hdl;
                sqlite3_hdl_sptr rw_hdl;
                ro_hdl.swap(node_info->s_ro_hdl_);
                rw_hdl.swap(node_info->s_rw_hdl_);
                node_locker.unlock();
                continue;
            }

            do {
                sqlite3_hdl_sptr ro_hdl;
                sqlite3_hdl_sptr rw_hdl;
                ro_hdl.swap(node_info->s_ro_hdl_);
                rw_hdl.swap(node_info->s_rw_hdl_);
                node_locker.unlock();
            } while (0);

            copy_sqlite_file(
                index_iter->path(),
                fmt::format("{}/{}", dst_index_path, node_name),
                ecode);
            if (ecode && first_err.ok())
                first_err = mgpp::into_err(ecode);

        }
    }

    return first_err;
}

inline void sqlite3_sequence::set_file_prefix(const memepp::string& _prefix)
{
    std::lock_guard<std::mutex> locker(mtx_);
    if (index_infos_.empty()) {
        file_prefix_ = _prefix;
    }
}

inline void sqlite3_sequence::set_file_suffix(const memepp::string& _suffix)
{
    std::lock_guard<std::mutex> locker(mtx_);
    if (index_infos_.empty()) {
        file_suffix_ = _suffix;
    }
}

inline void sqlite3_sequence::set_open_after_create_table_cb(
    const open_after_create_table_cb_t& _cb)
{
    std::lock_guard<std::mutex> locker(mtx_);
    if (_cb)
        open_after_create_table_cb_ = std::make_shared<open_after_create_table_cb_t>(_cb);
    else
        open_after_create_table_cb_.reset();
}

inline void sqlite3_sequence::set_max_kb(mmint_t _max_kb)
{
    std::lock_guard<std::mutex> locker(mtx_);
    max_kb_ = _max_kb;
}

inline void sqlite3_sequence::set_max_hdl_count(mmint_t _count)
{
    std::lock_guard<std::mutex> locker(mtx_);
    max_hdl_count_ = _count;
}

inline void sqlite3_sequence::set_log_cb(const log_cb_t& _cb)
{
    std::lock_guard<std::mutex> locker(mtx_);
    if (_cb)
        log_cb_ = std::make_shared<log_cb_t>(_cb);
    else
        log_cb_.reset();
}

inline void sqlite3_sequence::set_table_name(const memepp::string& _name)
{
    std::lock_guard<std::mutex> locker(mtx_);
    if (index_infos_.empty()) {
        table_name_ = _name;
    }
}

inline outcome::checked<sqlite3_hdl_sptr, mgpp::err>
    sqlite3_sequence::get_rw_hdl(index_id_t _index, node_id_t _node, bool _create_if_not_exist)
{
    return get_hdl(_index, _node, false, _create_if_not_exist);
}

outcome::checked<sqlite3_hdl_sptr, mgpp::err>
    sqlite3_sequence::get_rw_hdl_wait_for(
        index_id_t _index, node_id_t _node,
        std::chrono::milliseconds _ms, bool _create_if_not_exist)
{
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    mgpp::err err;
    do {
        auto result = get_rw_hdl(_index, _node, _create_if_not_exist);
        if (result) {
            return result;
        }
        
        err = result.error();
        if (result.error() == mgpp::make_err_cond(MGEC__NOENT, mgpp::get_genrc_err_cat()))
            break;
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() - start < _ms);
    
    return outcome::failure(err);
}

outcome::checked<sqlite3_hdl_sptr, mgpp::err>
    sqlite3_sequence::get_rw_hdl_and_retry(
        index_id_t _index, node_id_t _node,
        mmint_t _try_count, bool _create_if_not_exist)
{
    mgpp::err err;
    do {
        auto result = get_rw_hdl(_index, _node, _create_if_not_exist);
        if (result) {
            return result;
        }
        std::this_thread::yield();
        err = result.error();
    } while (_try_count-- > 0);
    return outcome::failure(err);
}

inline outcome::checked<sqlite3_hdl_sptr, mgpp::err>
    sqlite3_sequence::get_ro_hdl(index_id_t _index, node_id_t _node)
{
    return get_hdl(_index, _node, true, false);
}

outcome::checked<sqlite3_hdl_sptr, mgpp::err>
    sqlite3_sequence::get_ro_hdl_wait_for(
        index_id_t _index, node_id_t _node, std::chrono::milliseconds _ms)
{
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    mgpp::err err;
    do {
        auto result = get_ro_hdl(_index, _node);
        if (result) {
            return result;
        }
            
        err = result.error();
        if (result.error() == mgpp::make_err_cond(MGEC__NOENT, mgpp::get_genrc_err_cat()))
            break;
        std::this_thread::yield();
    } while (std::chrono::steady_clock::now() - start < _ms);
    return outcome::failure(err);
}

outcome::checked<sqlite3_hdl_sptr, mgpp::err>
    sqlite3_sequence::get_ro_hdl_and_retry(
        index_id_t _index, node_id_t _node, mmint_t _try_count)
{
    mgpp::err err;
    do {
        auto result = get_ro_hdl(_index, _node);
        if (result) {
            return result;
        }
        std::this_thread::yield();
        err = result.error();
    } while (_try_count-- > 0);
    return outcome::failure(err);
}

inline outcome::checked<sqlite3_hdl_sptr, mgpp::err>
    sqlite3_sequence::get_hdl(index_id_t _index, node_id_t _node, bool _is_readonly, bool _create_if_not_exist)
{

    std::error_code ecode;
    std::unique_lock<std::mutex> locker(mtx_);
    __index_info_sptr index_info;
    auto iit = index_infos_.find(_index);
    if (iit == index_infos_.end()) {
        
        auto ec = mgfs__check_and_create_dirs_if_needed(dir_path_.c_str(), dir_path_.size(), 1, 0);
        if (ec != 0) {
            return outcome::failure(mgpp::err{ 
                ec, _create_if_not_exist ? "failed to create directory": "directory not exists" });
        }
        
        auto index_path = fmt::format("{}/{:0>16}", dir_path_, _index);
        
        ec = mgfs__check_and_create_dirs_if_needed(
            index_path.c_str(), index_path.size(), _create_if_not_exist, 1);
        if (ec != 0) {
            return outcome::failure(mgpp::err{ 
                ec, _create_if_not_exist ? "failed to create directory": "directory not exists" });
        }

        if (!_create_if_not_exist) {
            auto node_u8path = make_filepath(dir_path_, file_prefix_, file_suffix_, _index, _node);
            if (!ghc::filesystem::exists(mm_to<memepp::native_string>(node_u8path), ecode))
                return outcome::failure(mgpp::err{ MGEC__NOENT, "index not exists" });
            if (ecode) {
                return outcome::failure(mgpp::into_err(ecode));
            }

        }
        iit = index_infos_.emplace(_index, std::make_shared<__index_info>()).first;
    }
    index_info = iit->second;
    locker.unlock();

    std::unique_lock<std::mutex> index_locker(index_info->mtx_);
    __node_info_sptr node_info;
    bool has_create_node = false;
    auto nit = index_info->nodes_.find(_node);
    if (nit == index_info->nodes_.end()) {

        auto node_u8path = filepath(_index, _node);
        if (!ghc::filesystem::exists(mm_to<memepp::native_string>(node_u8path), ecode) && !_create_if_not_exist)
        {
            return outcome::failure(mgpp::err{ MGEC__NOENT, "node not exists" });
        }
        if (ecode) {
            return outcome::failure(mgpp::into_err(ecode));
        }

        auto ninfo = std::make_shared<__node_info>();
        ninfo->index_id_ = _index;
        ninfo->node_id_  = _node;
        
        ninfo->dir_path_    = dir_path();
        ninfo->file_prefix_ = file_prefix();
        ninfo->file_suffix_ = file_suffix();
        
        nit = index_info->nodes_.emplace(_node, ninfo).first;
        has_create_node = true;
    }
    node_info = nit->second;
    index_locker.unlock();

    std::unique_lock<std::mutex> node_locker(node_info->mtx_);
    //if (node_info->db_file_status_ == dbfile_status_t::wait_for_move)
    //{
    //    if (has_create_node) {
    //        index_locker.lock();
    //        index_info->nodes_.erase(_node);
    //        index_locker.unlock();
    //    }
    //    
    //}

    if (node_info->db_file_status__st() == dbfile_status_t::wait_for_remove)
    {
        node_locker.unlock();
        
        if (has_create_node) {
            index_locker.lock();
            index_info->nodes_.erase(_node);
            index_locker.unlock();
        }

        auto err = node_info->try_remove();
        if (err) {
            return outcome::failure(err);
        }

        return outcome::failure(mgpp::err{ MGEC__BUSY, "database is wait for delete" });
    }

    if (node_info->hdl_status__st() == hdl_status_t::unavailabled)
    {
        return outcome::failure(mgpp::err{ MGEC__AGAIN, "handle is unavailabled" });
    }

    if (node_info->hdl_status__st() == hdl_status_t::busy)
    {
        return outcome::failure(mgpp::err{ MGEC__BUSY, "handle is busy" });
    }

    if (node_info->hdl_status__st() == hdl_status_t::opening)
    {
        return outcome::failure(mgpp::err{ MGEC__AGAIN, "handle is opening" });
    }

    if (node_info->hdl_status__st() == hdl_status_t::wait_for_close)
    {
        if (node_info->has_hdl_ref__st())
        {
            return outcome::failure(mgpp::err{ MGEC__AGAIN, "handle is wait for close" });
        }

        do {
            sqlite3_hdl_sptr ro_hdl;
            sqlite3_hdl_sptr rw_hdl;
            ro_hdl.swap(node_info->s_ro_hdl_);
            rw_hdl.swap(node_info->s_rw_hdl_);
            node_locker.unlock();
        } while (0);

        if (has_create_node) {
            index_locker.lock();
            index_info->nodes_.erase(_node);
            index_locker.unlock();
        }
        return outcome::failure(mgpp::err{ MGEC__AGAIN, "handle is wait for close" });
    }
    
    if (_is_readonly) {
        if (node_info->s_ro_hdl_) {
            node_info->last_access_ts_ = mgu_timestamp_get();
            return outcome::success(node_info->s_ro_hdl_);
        }
    }
    else {
        if (node_info->s_rw_hdl_) {
            node_info->last_access_ts_ = mgu_timestamp_get();
            return outcome::success(node_info->s_rw_hdl_);
        }
    }

    // A cached node info can outlive its database file (cleanup, external
    // removal). Re-check the file when creation is forbidden instead of
    // relying on SQLITE_OPEN_CREATE to silently recreate it.
    if (!_create_if_not_exist) {
        auto node_u8path = mm_to<memepp::native_string>(node_info->filepath__st());
        std::error_code exists_ec;
        bool file_exists = ghc::filesystem::exists(node_u8path, exists_ec);
        if (exists_ec)
            return outcome::failure(mgpp::into_err(exists_ec));
        if (!file_exists)
            return outcome::failure(mgpp::err{ MGEC__NOENT, "node not exists" });
    }
    
    node_info->hdl_status_ = hdl_status_t::opening;
    node_locker.unlock();

    check_hdl_limit_and_clean();

    int create_flags;
    if (_is_readonly) {
        create_flags = SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX;
    }
    else {
        create_flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX;
        if (_create_if_not_exist)
            create_flags |= SQLITE_OPEN_CREATE;
    }
    auto node_u8path = filepath(_index, _node);
    auto hdl_ret = sqlite3_hdl::open_to_shared(node_u8path.data(), create_flags);
    if (!hdl_ret) {
        std::error_code exists_ec;
        bool file_missing = !ghc::filesystem::exists(
            mm_to<memepp::native_string>(node_u8path), exists_ec) && !exists_ec;
        node_locker.lock();
        bool has_ex_hdl = (node_info->has_hdl_ref__st());
        node_info->hdl_status_ = hdl_status_t::unavailabled;
        node_locker.unlock();
        if ((has_create_node || file_missing) && !has_ex_hdl)
        {
            index_locker.lock();
            index_info->nodes_.erase(_node);
            index_locker.unlock();
        }
        
        return outcome::failure(hdl_ret.error());
    }

    if (!_is_readonly) {
        hdl_ret.value()->do_write("PRAGMA journal_mode = WAL;");
    }

    locker.lock();
    auto open_after_create_table_cb = open_after_create_table_cb_;
    auto table_name = table_name_;
    locker.unlock();

    auto cb_cleanup = mgpp::util::scope_cleanup__create([&]
    {
        node_locker.lock();
        node_info->hdl_status_ = hdl_status_t::unavailabled;
        bool has_ex_hdl = node_info->has_hdl_ref__st();
        node_locker.unlock();

        if (has_create_node && !has_ex_hdl) {
            index_locker.lock();
            index_info->nodes_.erase(_node);
            index_locker.unlock();
        }
    });
    try {
        if (!_is_readonly && open_after_create_table_cb)
            (*open_after_create_table_cb)(hdl_ret.value(), table_name, _index, _node);
    }
    catch (std::exception& ex) {
        return outcome::failure(mgpp::err{ MGEC__ERR, ex.what() });
    }
    catch (...) {
        return outcome::failure(mgpp::err{ MGEC__ERR, "unknown exception" });
    }
    cb_cleanup.cancel();

    node_locker.lock();
    node_info->set_hdl__st(_is_readonly, hdl_ret.value());
    node_info->hdl_status_ = hdl_status_t::ok;
    node_info->last_access_ts_ = mgu_timestamp_get();

    auto data  = std::make_shared<__hdl_onclose_data>();
    data->seq_ = shared_from_this();
    data->index_id_ = _index;
    data->node_id_  = _node;
    data->is_readonly_ = _is_readonly;
    data->node_info_ = node_info;
    data->close_state_ = node_info->close_state_;
    if (data->close_state_) {
        std::lock_guard<std::mutex> state_locker(data->close_state_->mtx_);
        ++data->close_state_->live_hdl_count_;
    }
    {
        std::lock_guard<std::mutex> data_lock(data->mtx_);
        data->dbfile_status_ = node_info->db_file_status__st();
        data->old_filepath_ = node_info->filepath__st();
    }
    node_locker.unlock();

    hdl_ret.value()->set_userdata(data);
    hdl_ret.value()->set_close_cb(on_close_hdl);
    
    locker.lock();
    opened_id_tuples_.push_back(std::make_tuple(_index, _node));
    locker.unlock();

    return outcome::success(hdl_ret.value());
}

inline void sqlite3_sequence::log(level_t _level, const memepp::string_view& _msg)
{
    std::unique_lock locker{ mtx_ };
    if (!log_cb_)
        return;
    auto log_cb = log_cb_;
    locker.unlock();

    try {
        (*log_cb)(_level, _msg);
    }
    catch (...) {
    }
}

inline outcome::checked<sqlite3_sequence::count_t, mgpp::err>
    sqlite3_sequence::check_hdl_limit_and_clean()
{
    std::deque<std::tuple<index_id_t, node_id_t>> id_tuples;
    std::unique_lock self_locker(mtx_);
    if (max_hdl_count_ >= static_cast<mmint_t>(opened_id_tuples_.size()))
        return outcome::success(0);
    
    auto count = opened_id_tuples_.size() - max_hdl_count_;
    auto begit = opened_id_tuples_.begin();
    auto endit = std::next(begit, count);
    id_tuples.insert(id_tuples.end(), begit, endit);
    opened_id_tuples_.erase(begit, endit);
    self_locker.unlock();

    count = 0;
    for (auto& id_tuple : id_tuples) {
        auto index_id = std::get<0>(id_tuple);
        auto node_id  = std::get<1>(id_tuple);
        
        self_locker.lock();
        auto index_it = index_infos_.find(index_id);
        if (index_it == index_infos_.end()) {
            self_locker.unlock();
            continue;
        }
        auto index_info = index_it->second;
        self_locker.unlock();

        std::unique_lock index_locker(index_info->mtx_);
        auto node_it = index_it->second->nodes_.find(node_id);
        if (node_it == index_it->second->nodes_.end()) 
            continue;
        
        auto node_info = node_it->second;
        index_locker.unlock();
        
        std::unique_lock node_locker(node_info->mtx_);

        do {
            sqlite3_hdl_sptr ro_hdl;
            sqlite3_hdl_sptr rw_hdl;
            ro_hdl.swap(node_info->s_ro_hdl_);
            rw_hdl.swap(node_info->s_rw_hdl_);
            node_locker.unlock();
            
        } while (0);

        ++count;
    }

    return outcome::success(count);
}

outcome::checked<sqlite3_sequence::count_t, mgpp::err> 
    sqlite3_sequence::try_clean_dir_to_limit(sort_t _sort)
{
    auto dir_u8path = dir_path();
    log(level_t::trace, mm_view(
        fmt::format("try_clean_dir_to_limit; sort='{}', dir_path='{}'", 
        (_sort == sort_t::node_asc ? "node_asc" : "node_desc"), dir_u8path)));

    if (mgfs__is_exist_dir(dir_u8path.c_str(), dir_u8path.size()) != 1) 
    {
        return outcome::failure(mgpp::err{ MGEC__NOENT, "dir not exists" });
    }

    std::error_code remove_err;
    mmint_t total_kb = 0;
    size_t total_count = 0;
    std::map<node_id_t, std::set<index_id_t>> all_nodes;
    auto file_suffix = mm_into<memepp::native_string>(memepp::string{ "." + file_suffix_ });
    
    std::error_code ecode;
    auto dir_path = mm_to<memepp::native_string>(dir_u8path);
    auto dir_iter = ghc::filesystem::directory_iterator(dir_path, ecode);
    auto dir_end  = ghc::filesystem::directory_iterator();
    if (ecode) {
        return outcome::failure(mgpp::into_err(ecode));
    }

    for (; dir_iter != dir_end; ++dir_iter) 
    {
        if (!ghc::filesystem::is_directory(dir_iter->status(ecode)))
            continue;
        if (ecode) {
            continue;
        }

        auto index_name = dir_iter->path().filename().string();
        auto index_iter = ghc::filesystem::directory_iterator(dir_iter->path(), ecode);
        auto index_end  = ghc::filesystem::directory_iterator();
        if (ecode) {
            continue;
        }
        
        auto index_id = atoll(index_name.data());
        for (; index_iter != index_end; ++index_iter)
        {
            if (!ghc::filesystem::is_regular_file(index_iter->status(ecode)))
                continue;
            if (ecode) {
                continue;
            }

            auto  node_name = index_iter->path().filename().string();
            auto& node_path = index_iter->path();

            auto fsize = ghc::filesystem::file_size(node_path, ecode);
            if (!ecode) {
                total_kb += (fsize / 1024);
            }
            
            if (node_path.extension().native() != file_suffix)
                continue;

            if (!ghc::filesystem::exists(node_path, ecode))
                continue;
            if (ecode) {
                continue;
            }
            
            std::vector<memepp::string_view> node_name_parts;
            memepp::split(memepp::view(node_name), ".", 
                memepp::split_behavior_t::skip_empty_parts, std::back_inserter(node_name_parts));

            if (node_name_parts.size() != 3)
                continue;
            
            auto node_id = static_cast<node_id_t>(atoll(node_name_parts[1].to_string().data()));

            all_nodes[node_id].emplace(index_id);
            ++total_count;
        }
    }

    count_t count = 0;

    if (total_kb <= max_kb_) {
        log(level_t::info, mm_view(
            fmt::format("try_clean_dir_to_limit; total_kb={}, max_kb_limit={}, no need to clean", 
            total_kb, max_kb_)));
        return outcome::success(count);
    }

    auto avg_kb = total_count > 0 ? double(total_kb) / total_count : double(total_kb);
    if (MG_SYM__LIKELY(avg_kb == 0))
    {
        log(level_t::info, mm_view(
            fmt::format("try_clean_dir_to_limit; total_kb={}, max_kb_limit={}, no need to clean", 
            total_kb, max_kb_)));
        return outcome::success(count);
    }

    auto del_count = (total_kb - max_kb_) / avg_kb;
    if (MG_SYM__LIKELY(del_count <= 0))
    {
        log(level_t::info, mm_view(
            fmt::format("try_clean_dir_to_limit; total_kb={}, max_kb_limit={}, no need to clean", 
            total_kb, max_kb_)));
        return outcome::success(count);
    }

    std::map<index_id_t, std::set<node_id_t>> dels;
    if (_sort == sort_t::node_asc) 
    {
        for (auto nit = all_nodes.begin(); nit != all_nodes.end(); ++nit) 
        {
            auto& indexs = nit->second;
            for (auto iit = indexs.begin(); iit != indexs.end(); ++iit)
            {
                if (count >= del_count) 
                    break;
                ++count;
                
                dels[*iit].emplace(nit->first);
            }
        }
    }
    else {
        for (auto nit = all_nodes.rbegin(); nit != all_nodes.rend(); ++nit) 
        {
            auto& indexs = nit->second;
            for (auto iit = indexs.rbegin(); iit != indexs.rend(); ++iit)
            {
                if (count >= del_count) 
                    break;
                
                dels[*iit].emplace(nit->first);
                ++count;
            }
        }
    }

    count = 0;
    for (auto& delIt : dels) 
    {
        auto index_id = delIt.first;
        auto& nodes = delIt.second;

        std::unique_lock<std::mutex> locker(mtx_);
        auto iit = index_infos_.find(index_id);
        if (iit == index_infos_.end()) {
            locker.unlock();
            for (auto node_id : nodes) {
                auto fpath = filepath(index_id, node_id);
                log(level_t::trace, mm_view(
                    fmt::format("try_clean_dir_to_limit; remove file operations; the file has been idle; file_path='{}'", fpath)));
                remove_sqlite_file(mm_to<memepp::native_string>(fpath), ecode);
                if (ecode && !remove_err)
                    remove_err = ecode;
                ++count;
            }
            continue;
        }
        auto index_info = iit->second;
        locker.unlock();

        for (auto node_id : nodes) 
        {
            std::unique_lock<std::mutex> index_locker(index_info->mtx_);
            auto nit = index_info->nodes_.find(node_id);
            if (nit == index_info->nodes_.end()) {
                index_locker.unlock();

                auto fpath = filepath(index_id, node_id);
                log(level_t::trace, mm_view(
                    fmt::format("try_clean_dir_to_limit; remove file operations; the file has been idle; file_path='{}'", fpath)));
                remove_sqlite_file(mm_to<memepp::native_string>(fpath), ecode);
                if (ecode && !remove_err)
                    remove_err = ecode;
                ++count;
                continue;
            }

            auto node_info = nit->second;
            index_locker.unlock();

            std::unique_lock<std::mutex> node_locker(node_info->mtx_);
            if (node_info->db_file_status__st() == dbfile_status_t::wait_for_remove
                || node_info->removing_
                || node_info->hdl_status__st() == hdl_status_t::opening
                || node_info->hdl_status__st() == hdl_status_t::busy)
            {
                // Another cleanup, open or close path is already handling this
                // node; it is serialized through the node mutex below.
                node_locker.unlock();
                continue;
            }

            if (node_info->has_hdl_ref__st())
            {
                auto fpath = node_info->filepath__st();
                auto hdls = defer_remove_file(node_info);
                (void)hdls;
                ++count;
                node_locker.unlock();
                log(level_t::trace, mm_view(
                    fmt::format("try_clean_dir_to_limit; remove file operations; wait for remove; file_path='{}'", fpath)));
                continue;
            }

            // No external business handle: remove immediately. Mark the node
            // unavailable before unlocking so a concurrent get_hdl cannot open
            // the database while the file is being deleted.
            auto fpath = node_info->filepath__st();
            node_info->removing_ = true;
            node_info->hdl_status_ = hdl_status_t::unavailabled;
            {
                auto hdls = node_info->release_hdl__st();
                (void)hdls;
                node_locker.unlock();
            }

            auto native_fpath = mm_to<memepp::native_string>(fpath);
            if (ghc::filesystem::exists(native_fpath, ecode) && !ecode)
            {
                log(level_t::trace, mm_view(
                    fmt::format("try_clean_dir_to_limit; remove file operations; file_path='{}'", fpath)));
                remove_sqlite_file(native_fpath, ecode);
                if (ecode && !remove_err)
                    remove_err = ecode;
            }
            if (!ecode)
            {
                index_locker.lock();
                auto erase_it = index_info->nodes_.find(node_id);
                if (erase_it != index_info->nodes_.end() && erase_it->second == node_info)
                    index_info->nodes_.erase(erase_it);
                index_locker.unlock();
            }
            else
            {
                node_locker.lock();
                node_info->removing_ = false;
                node_info->hdl_status_ = hdl_status_t::ok;
                node_locker.unlock();
            }
            ++count;
        }
    }

    log(level_t::info, mm_view(
        fmt::format("try_clean_dir_to_limit; total_kb={}, removed avg_kb={}, removed count={}", 
        total_kb, avg_kb, count)));
    if (remove_err)
        return outcome::failure(mgpp::into_err(remove_err));
    return outcome::success(count);
}

outcome::checked<sqlite3_sequence::count_t, mgpp::err> 
    sqlite3_sequence::try_clean_dir_by_removing_out_of_range(
        node_id_t _less_than_node, node_id_t _more_than_node)
{
    auto dir_u8path = dir_path();
    log(level_t::trace, mm_view(
        fmt::format("try_clean_dir_by_removing_out_of_range; dir_path='{}'", dir_u8path)));

    if (mgfs__is_exist_dir(dir_u8path.c_str(), dir_u8path.size()) != 1) 
    {
        return outcome::failure(mgpp::err{ MGEC__NOENT, "dir not exists" });
    }

    std::error_code ecode;
    auto dir_path = mm_to<memepp::native_string>(dir_u8path);
    auto dir_iter = ghc::filesystem::directory_iterator(dir_path, ecode);
    auto dir_end  = ghc::filesystem::directory_iterator();
    if (ecode) {
        return outcome::failure(mgpp::into_err(ecode));
    }

    auto file_suffix = mm_into<memepp::native_string>(memepp::string{ "." + file_suffix_ });

    count_t count = 0;
    std::error_code remove_err;
    for (; dir_iter != dir_end; ++dir_iter) 
    {
        if (!ghc::filesystem::is_directory(dir_iter->status(ecode))) 
            continue;
        if (ecode) {
            continue;
        }

        auto index_name = dir_iter->path().filename().string();
        auto index_iter = ghc::filesystem::directory_iterator(dir_iter->path(), ecode);
        auto index_end  = ghc::filesystem::directory_iterator();
        if (ecode) {
            continue;
        }
        
        std::map<node_id_t, ghc::filesystem::path> node_paths;
        for (; index_iter != index_end; ++index_iter)
        {
            if (index_iter->path().extension().native() != file_suffix)
                continue;

            if (!ghc::filesystem::exists(index_iter->path(), ecode))
                continue;
            if (ecode) {
                continue;
            }

            if (!ghc::filesystem::is_regular_file(index_iter->status(ecode))) 
                continue;
            if (ecode) {
                continue;
            }

            auto node_name = index_iter->path().filename().string();

            std::vector<memepp::string_view> node_name_parts;
            memepp::split(memepp::view(node_name), ".",
                memepp::split_behavior_t::skip_empty_parts, std::back_inserter(node_name_parts));

            if (node_name_parts.size() != 3)
                continue;
            
            auto node_id = static_cast<node_id_t>(atoll(node_name_parts[1].to_string().data()));

            if (node_id <= _less_than_node || node_id >= _more_than_node) 
            {
                node_paths.emplace(node_id, index_iter->path());
            }
        }

        if (node_paths.empty())
            continue;
        
        auto index_id = atoll(index_name.data());
        
        std::unique_lock<std::mutex> locker(mtx_);

        auto iit = index_infos_.find(index_id);
        if (iit == index_infos_.end()) {
            locker.unlock();
            for (auto path : node_paths) {
                log(level_t::trace, mm_view(
                    fmt::format("try_clean_dir_by_removing_out_of_range; "
                        "remove file operations; the file has been idle; file_path='{}'", path.second.string())));
                remove_sqlite_file(path.second, ecode);
                if (ecode && !remove_err)
                    remove_err = ecode;
                ++count;
            }
            continue;
        }

        auto index_info = iit->second;
        locker.unlock();

        for (auto path : node_paths)
        {
            std::unique_lock<std::mutex> index_locker(index_info->mtx_);
            auto nit = index_info->nodes_.find(path.first);
            if (nit == index_info->nodes_.end()) {
                index_locker.unlock();
                log(level_t::trace, mm_view(
                    fmt::format("try_clean_dir_by_removing_out_of_range; "
                        "remove file operations; the file has been idle; file_path='{}'", path.second.string())));
                remove_sqlite_file(path.second, ecode);
                if (ecode && !remove_err)
                    remove_err = ecode;
                ++count;
                continue;
            }

            auto node_info = nit->second;
            index_locker.unlock();

            std::unique_lock<std::mutex> node_locker(node_info->mtx_);
            if (node_info->db_file_status__st() == dbfile_status_t::wait_for_remove
                || node_info->removing_
                || node_info->hdl_status__st() == hdl_status_t::opening
                || node_info->hdl_status__st() == hdl_status_t::busy)
            {
                // Another cleanup, open or close path is already handling this
                // node; it is serialized through the node mutex below.
                node_locker.unlock();
                continue;
            }

            if (node_info->has_hdl_ref__st())
            {
                auto fpath = node_info->filepath__st();
                auto hdls = defer_remove_file(node_info);
                (void)hdls;
                ++count;
                node_locker.unlock();
                log(level_t::trace, mm_view(
                    fmt::format("try_clean_dir_by_removing_out_of_range; "
                        "remove file operations; wait for remove; file_path='{}'", fpath)));
                continue;
            }

            // No external business handle: remove immediately. Mark the node
            // unavailable before unlocking so a concurrent get_hdl cannot open
            // the database while the file is being deleted.
            auto fpath = node_info->filepath__st();
            node_info->removing_ = true;
            node_info->hdl_status_ = hdl_status_t::unavailabled;
            {
                auto hdls = node_info->release_hdl__st();
                (void)hdls;
                node_locker.unlock();
            }
            
            if (ghc::filesystem::exists(path.second, ecode) && !ecode)
            {
                log(level_t::trace, mm_view(
                    fmt::format("try_clean_dir_by_removing_out_of_range; "
                        "remove file operations; file_path='{}'", path.second.string())));
                remove_sqlite_file(path.second, ecode);
                if (ecode && !remove_err)
                    remove_err = ecode;
            }
            if (!ecode)
            {
                index_locker.lock();
                auto erase_it = index_info->nodes_.find(path.first);
                if (erase_it != index_info->nodes_.end() && erase_it->second == node_info)
                    index_info->nodes_.erase(erase_it);
                index_locker.unlock();
            }
            else
            {
                node_locker.lock();
                node_info->removing_ = false;
                node_info->hdl_status_ = hdl_status_t::ok;
                node_locker.unlock();
            }
            ++count;
        }
    }

    log(level_t::trace, mm_view(
        fmt::format("try_clean_dir_by_removing_out_of_range; removed count={}", count)));
    if (remove_err)
        return outcome::failure(mgpp::into_err(remove_err));
    return outcome::success(count);
}

outcome::checked<sqlite3_sequence::count_t, mgpp::err> sqlite3_sequence::try_close_idle_hdl()
{
    std::unique_lock<std::mutex> locker(mtx_);

    if (index_infos_.empty()) {
        return outcome::success(0);
    }

    auto curr_index_id = index_infos_.begin()->first;
    locker.unlock();

    count_t count = 0;

    for (bool is_iloop = true; is_iloop;) 
    {
        index_id_t next_index_id;
        MEGOPP_UTIL__ON_SCOPE_CLEANUP([&]
        {
            curr_index_id = next_index_id;
        });

        locker.lock();
        auto iit = index_infos_.find(curr_index_id);
        if (iit == index_infos_.end()) 
        {
            //all_hdl_status_ = hdl_status_t::ok;
            locker.unlock();
            break;
        }
        auto index_info = iit->second;
        iit = std::next(iit);
        if (iit == index_infos_.end()) {
            is_iloop = false;
            next_index_id = -1;
        }
        else {
            next_index_id = iit->first;
        }
        locker.unlock();

        std::unique_lock<std::mutex> index_locker(index_info->mtx_);
        if (index_info->nodes_.empty()) 
        {
            index_locker.unlock();
            locker.lock();
            index_infos_.erase(curr_index_id);
            locker.unlock();
            continue;
        }
        
        auto curr_node_id = index_info->nodes_.begin()->first;
        index_locker.unlock();

        for (bool is_nloop = true; is_nloop;) 
        {
            node_id_t next_node_id;
            MEGOPP_UTIL__ON_SCOPE_CLEANUP([&]
            {
                curr_node_id = next_node_id;
            });

            index_locker.lock();
            auto nit = index_info->nodes_.find(curr_node_id);
            if (nit == index_info->nodes_.end()) 
            {
                index_locker.unlock();
                break;
            }
            auto node_info = nit->second;
            nit = std::next(nit);
            if (nit == index_info->nodes_.end()) {
                is_nloop = false;
                next_node_id = -1;
            }
            else {
                next_node_id = nit->first;
            }
            index_locker.unlock();

            std::unique_lock<std::mutex> node_locker(node_info->mtx_);
            if (node_info->s_ro_hdl_.use_count() > 1 || node_info->s_rw_hdl_.use_count() > 1) 
            {
                continue;
            }
            
            if (mgu_timestamp_get() - node_info->last_access_ts__st() < max_idle_seconds_ * 1000)
            {
                continue;
            }

            sqlite3_hdl_sptr ro_hdl;
            sqlite3_hdl_sptr rw_hdl;
            ro_hdl.swap(node_info->s_ro_hdl_);
            rw_hdl.swap(node_info->s_rw_hdl_);
            node_locker.unlock();
            
            ++count;
        }
    }

    return outcome::success(count);
}


outcome::checked<sqlite3_sequence::count_t, mgpp::err>
    sqlite3_sequence::try_checkpoint_idle_files(mmint_t _idle_seconds)
{
    if (_idle_seconds < 0) {
        _idle_seconds = max_idle_seconds_;
    }

    auto dir_u8path = dir_path();
    log(level_t::trace, mm_view(
        fmt::format("try_checkpoint_idle_files; idle_seconds='{}', dir_path='{}'", 
            _idle_seconds, dir_u8path)));

    std::error_code ecode;
    auto dir_path = mm_to<memepp::native_string>(dir_u8path);
    auto dir_iter = ghc::filesystem::directory_iterator(dir_path, ecode);
    auto dir_end  = ghc::filesystem::directory_iterator();
    if (ecode) {
        return outcome::failure(mgpp::into_err(ecode));
    }

    auto file_suffix = mm_into<memepp::native_string>(memepp::string{ "." + file_suffix_ + "-wal" });

    std::map<index_id_t, std::set<node_id_t>> nodes;
    count_t count = 0;
    for (; dir_iter != dir_end; ++dir_iter) 
    {
        if (!ghc::filesystem::is_directory(dir_iter->status(ecode)))
            continue;
        if (ecode) {
            continue;
        }

        auto index_name = dir_iter->path().filename().string();
        auto index_iter = ghc::filesystem::directory_iterator(dir_iter->path(), ecode);
        auto index_end  = ghc::filesystem::directory_iterator();
        if (ecode) {
            continue;
        }
        
        auto index_id = atoll(index_name.data());
        for (; index_iter != index_end; ++index_iter)
        {
            if (!ghc::filesystem::is_regular_file(index_iter->status(ecode)))
                continue;
            if (ecode) {
                continue;
            }

            auto& node_path = index_iter->path();
            if (node_path.extension().native() != file_suffix)
                continue;

            auto last_write = ghc::filesystem::last_write_time(node_path, ecode);
            if (ecode) {
                continue;
            }

            auto now_time = std::chrono::system_clock::now();
            auto last_mod_time = std::chrono::time_point_cast<std::chrono::system_clock::duration>(last_write);
            auto duration_since_mod = std::chrono::duration_cast<std::chrono::milliseconds>(now_time - last_mod_time).count();

            if (duration_since_mod < _idle_seconds * 1000) {
                continue;
            }

            auto node_name = node_path.filename().string();
            std::vector<memepp::string_view> node_name_parts;
            memepp::split(memepp::view(node_name), ".", 
                memepp::split_behavior_t::skip_empty_parts, std::back_inserter(node_name_parts));
            
            if (node_name_parts.size() != 3)
                continue;
            
            auto node_id = static_cast<node_id_t>(atoll(node_name_parts[1].to_string().data()));
            nodes[index_id].insert(node_id);
        }
    }
    
    for (auto& it : nodes) {
        auto index_id  = it.first;
        auto& node_ids = it.second;

        __index_info_sptr index_info;
        std::unique_lock<std::mutex> locker(mtx_);
        auto iit = index_infos_.find(index_id);
        if (iit == index_infos_.end())
            continue;

        index_info = iit->second;
        locker.unlock();

        for (auto& node_id : node_ids) {
            std::unique_lock index_locker(index_info->mtx_);
            auto node_it = iit->second->nodes_.find(node_id);
            if (node_it == iit->second->nodes_.end())
                continue;
            
            auto node_info = node_it->second;
            index_locker.unlock();
            
            std::unique_lock node_locker(node_info->mtx_);
            if (node_info->has_hdl_ref__st())
                continue;
            node_locker.unlock();

            auto result = get_rw_hdl(index_id, node_id, false);
            if (!result) {
                continue;
            }
            if (!result.value()) {
                continue;
            }

            result.value()->do_write("PRAGMA wal_checkpoint(TRUNCATE);");
            ++count;
        }
    }

    return outcome::success(count);
}

inline mgpp::err sqlite3_sequence::global_init()
{
    if (sqlite3_threadsafe() == 0) {
        return mgpp::err{ MGEC__ERR, "sqlite3 is not threadsafe" };
    }

#if MG_OS__WIN_AVAIL    
    static char __temp_directory[MAX_PATH] = { 0 };
    if (__temp_directory[0] == 0) {
        mgu_get_temp_path(__temp_directory, MAX_PATH);
        strncat(__temp_directory, "/sqlite3_sequence_temp",
            MAX_PATH - strlen(__temp_directory) - 1);
    }

    std::error_code ecode;
    if (!ghc::filesystem::exists(__temp_directory, ecode) && !ecode)
    {
        ghc::filesystem::create_directories(__temp_directory, ecode);
        if (ecode) {
            return mgpp::err{ MGEC__ERR, "failed to create temp directory" };
        }
    }

    //sqlite3_temp_directory = __temp_directory;
#endif
    return mgpp::err::make_ok();
}

inline memepp::string sqlite3_sequence::make_filename(
    const memepp::string& _file_prefix,
    const memepp::string& _file_suffix,
    node_id_t _node)
{
    return mm_from(fmt::format("{}.{:0>16}.{}", _file_prefix, _node, _file_suffix));
}

inline memepp::string sqlite3_sequence::make_filepath(
    const memepp::string& _dir_path,
    const memepp::string& _file_prefix,
    const memepp::string& _file_suffix,
    index_id_t _index, node_id_t _node)
{
    return mm_from(fmt::format("{}/{:0>16}/{}.{:0>16}.{}",
        _dir_path,
        _index,
        _file_prefix,
        _node,
        _file_suffix));
}

inline void sqlite3_sequence::on_close_hdl(const std::shared_ptr<void>& _userdata)
{
    auto data = std::static_pointer_cast<__hdl_onclose_data>(_userdata);
    if (!data) {
        return;
    }

    int remaining_hdls = 0;
    dbfile_status_t pending_status = dbfile_status_t::ok;
    memepp::string pending_filepath;
    if (data->close_state_) {
        std::lock_guard<std::mutex> state_locker(data->close_state_->mtx_);
        if (data->close_state_->live_hdl_count_ > 0)
            --data->close_state_->live_hdl_count_;
        remaining_hdls = data->close_state_->live_hdl_count_;
        pending_status = data->close_state_->pending_status_;
        pending_filepath = data->close_state_->pending_filepath_;
    }

    auto seq = data->seq_.lock();
    if (!seq) {
        // process file operations using persistent data when seq_ is expired
        std::error_code ec;
        dbfile_status_t db_status;
        memepp::string old_filepath;
        memepp::string new_filepath;
        std::vector<std::pair<memepp::string, memepp::string>> copy_to_list;
        {
            std::lock_guard<std::mutex> data_lock(data->mtx_);
            db_status = data->dbfile_status_;
            old_filepath = data->old_filepath_;
            new_filepath = data->new_filepath_;
            copy_to_list.swap(data->copy_to_list_);
        }

        if (pending_status == dbfile_status_t::wait_for_remove) {
            db_status = pending_status;
            old_filepath = pending_filepath;
        }

        // Honour deferred copies before any pending remove/move touches the
        // source file.
        for (auto& copy_to : copy_to_list)
        {
            std::error_code copy_ec;
            copy_sqlite_file(
                mm_to<memepp::native_string>(copy_to.first),
                mm_to<memepp::native_string>(copy_to.second),
                copy_ec);
        }

        if (db_status == dbfile_status_t::wait_for_remove) {
            // Only the last handle of the node performs the deferred removal,
            // and only one removal path may run for this node.
            if (remaining_hdls == 0
                && (!data->close_state_ || data->close_state_->claim_removal()))
            {
                remove_sqlite_file(mm_to<memepp::native_string>(old_filepath), ec);
                if (ec && data->close_state_)
                    data->close_state_->release_removal_claim();
            }
        }
        else if (db_status == dbfile_status_t::wait_for_move) {
            rename_sqlite_file(
                mm_to<memepp::native_string>(old_filepath),
                mm_to<memepp::native_string>(new_filepath), ec);
        }
        return;
    }
    
    auto new_filepath = seq->filepath(data->index_id_, data->node_id_);

    // A handle remembers the concrete node instance it was opened for. If that
    // instance is waiting for its open handles to close, the last handle to
    // close performs the deferred move here.
    auto closing_node = std::static_pointer_cast<__node_info>(data->node_info_.lock());
    if (closing_node
        && closing_node->db_file_status__st() == dbfile_status_t::wait_for_move)
    {
        {
            std::lock_guard<std::mutex> node_lock(closing_node->mtx_);
            if (closing_node->has_hdl_ref__st())
                return;   // another handle for this node is still open
        }

        auto new_dir = seq->dir_path();
        memepp::string old_filepath;
        std::vector<std::tuple<mgu_timestamp_t, memepp::string>> copy_to_list;
        {
            std::lock_guard<std::mutex> node_lock(closing_node->mtx_);
            old_filepath = closing_node->filepath__st();
            copy_to_list.swap(closing_node->copy_to_list_);
        }

        std::error_code ec;
        for (auto& copy_to : copy_to_list)
        {
            copy_sqlite_file(
                mm_to<memepp::native_string>(old_filepath),
                mm_to<memepp::native_string>(std::get<1>(copy_to)),
                ec);
            if (ec)
            {
                seq->log(level_t::error, mm_view(fmt::format(
                    "on_close_hdl; copy failed; from='{}', to='{}', error='{}'",
                    old_filepath, std::get<1>(copy_to), ec.message())));
            }
        }

        ec.clear();
        rename_sqlite_file(
            mm_to<memepp::native_string>(old_filepath),
            mm_to<memepp::native_string>(new_filepath), ec);
        if (ec)
        {
            seq->log(level_t::error, mm_view(fmt::format(
                "on_close_hdl; deferred move failed; from='{}', to='{}', error='{}'",
                old_filepath, new_filepath, ec.message())));
            return;   // stay busy: do not let a reopen create a new database
        }

        {
            std::lock_guard<std::mutex> node_lock(closing_node->mtx_);
            closing_node->dir_path_ = new_dir;
            closing_node->dbfile_status_ = dbfile_status_t::ok;
            closing_node->hdl_status_ = hdl_status_t::ok;
            closing_node->last_access_ts_ = mgu_timestamp_get();
        }
        return;
    }

    std::unique_lock<std::mutex> locker(seq->mtx_);
    auto iit = seq->index_infos_.find(data->index_id_);
    if (iit == seq->index_infos_.end()) {
        return;
    }

    auto index_info = iit->second;
    locker.unlock();

    std::unique_lock<std::mutex> index_locker(index_info->mtx_);

    __node_info_sptr node_info;
    auto nit = index_info->nodes_.find(data->node_id_);
    if (nit != index_info->nodes_.end()) {
        node_info = nit->second;
    }

    index_locker.unlock();

    std::error_code ecode;
    // move operation
    if (!node_info) {
        
        std::vector<__node_info_sptr> old_nodes;
        locker.lock();
        for (auto it = seq->old_nodes_.begin(); it != seq->old_nodes_.end(); )
        {
            // correct logic - find node where BOTH index_id AND node_id match
            if ((*it)->index_id__st() == data->index_id_ && (*it)->node_id__st() == data->node_id_)
            {
                // Found matching node
                old_nodes.push_back(*it);
                it = seq->old_nodes_.erase(it);
                continue;
            }
            ++it;  // Only increment if not found
        }
        locker.unlock();

        if (old_nodes.empty()) {
            return;
        }

        std::sort(old_nodes.begin(), old_nodes.end(), [](const __node_info_sptr& _lhs, const __node_info_sptr& _rhs) 
        {
            return _lhs->last_access_ts__st() < _rhs->last_access_ts__st();
        });
        
        for (auto& node : old_nodes) 
        {
            std::unique_lock<std::mutex> oldnode_locker(node->mtx_);
            auto filepath = node->filepath__st();
            auto copy_to_list = node->copy_to_list_;
            oldnode_locker.unlock();
            auto old_filepath = mm_to<memepp::native_string>(filepath);
            if (!ghc::filesystem::is_regular_file(old_filepath, ecode))
            {
                continue;
            }
            if (ecode) {
                continue;
            }

            for (auto& copy_to : copy_to_list)
            {
                copy_sqlite_file(
                    old_filepath,
                    mm_to<memepp::native_string>(std::get<1>(copy_to)),
                    ecode);
                if (ecode) {
                    seq->log(level_t::error, mm_view(fmt::format(
                        "on_close_hdl; copy failed; to='{}', error='{}'",
                        std::get<1>(copy_to), ecode.message())));
                    continue;
                }
            }
            
            rename_sqlite_file(old_filepath, mm_to<memepp::native_string>(new_filepath), ecode);
            if (ecode) {
                seq->log(level_t::error, mm_view(fmt::format(
                    "on_close_hdl; rename failed; to='{}', error='{}'",
                    new_filepath, ecode.message())));
            }
            // Just copy it once
            return;
        }
        return;
    }

    std::unique_lock<std::mutex> node_locker(node_info->mtx_);
    auto old_filepath = node_info->filepath__st();
    bool has_hdl = node_info->has_hdl_ref__st();
    if (data->is_readonly_) {
        node_info->s_ro_hdl_.reset();
    }
    else {
        node_info->s_rw_hdl_.reset();
    }
    bool db_remove = (node_info->db_file_status__st() == dbfile_status_t::wait_for_remove);
    std::vector<std::tuple<mgu_timestamp_t, memepp::string>> copy_to_list;
    if (!has_hdl)
        copy_to_list.swap(node_info->copy_to_list_);
    node_locker.unlock();

    // copy operation
    if (!has_hdl && copy_to_list.size())
    {
        for (auto& copy_to : copy_to_list)
        {
            copy_sqlite_file(
                mm_to<memepp::native_string>(old_filepath),
                mm_to<memepp::native_string>(std::get<1>(copy_to)),
                ecode);
            if (ecode) {
                seq->log(level_t::error, mm_view(fmt::format(
                    "on_close_hdl; copy failed; from='{}', to='{}', error='{}'",
                    old_filepath, std::get<1>(copy_to), ecode.message())));
                continue;
            }
        }
        
        if (!db_remove) {
            node_locker.lock();
            node_info->hdl_status_ = hdl_status_t::ok;
            node_locker.unlock();
        }
    }

    // remove operation
    if (!has_hdl && db_remove)
    {
        if (!data->close_state_ || data->close_state_->claim_removal())
        {
            seq->log(level_t::trace, mm_view(
                fmt::format("on_close_hdl; remove file operations; file_path='{}'", old_filepath)));
            remove_sqlite_file(mm_to<memepp::native_string>(old_filepath), ecode);
            if (ecode) {
                seq->log(level_t::error, mm_view(fmt::format(
                    "on_close_hdl; remove failed; path='{}', error='{}'",
                    old_filepath, ecode.message())));
                if (data->close_state_)
                    data->close_state_->release_removal_claim();
            }
        }
    }

    if (has_hdl) {
        return;
    }

    if (db_remove) {
        index_locker.lock();
        index_info->nodes_.erase(data->node_id_);
        index_locker.unlock();
    }

}

inline void sqlite3_sequence::on_preclose_hdl(sqlite3_hdl* _hdl, const std::shared_ptr<void>& _userdata)
{
    //_hdl->do_write("PRAGMA wal_checkpoint(TRUNCATE);");
}

inline void sqlite3_sequence::sync_file(const ghc::filesystem::path& _path)
{
#if MEGO_OS__LINUX__AVAILABLE
    auto native = _path.native();
    if (native.empty()) {
        return;
    }

    auto fd = open(native.data(), O_RDONLY);
    if (fd == -1) {
        return;
    }
    fsync(fd);
    close(fd);
#else
    (void)_path;
#endif
}

inline void sqlite3_sequence::sync_dir(const ghc::filesystem::path& _dir)
{
#if MEGO_OS__LINUX__AVAILABLE
    auto native = _dir.native();
    if (native.empty()) {
        native = ".";
    }

    auto fd = open(native.data(), O_RDONLY | O_DIRECTORY);
    if (fd == -1) {
        return;
    }
    fsync(fd);
    close(fd);
#else
    (void)_dir;
#endif
}

inline void sqlite3_sequence::copy_sqlite_file(
    const ghc::filesystem::path& _from, const ghc::filesystem::path& _to, std::error_code& _ec)
{
    _ec.clear();

    auto wal_from = _from;
    auto wal_to   = _to;
    auto shm_from = _from;
    auto shm_to   = _to;
    wal_from += MMN_TEXT("-wal");
    wal_to   += MMN_TEXT("-wal");
    shm_from += MMN_TEXT("-shm");
    shm_to   += MMN_TEXT("-shm");

    mghw_harddisk_freespace_t free_space = { sizeof(mghw_harddisk_freespace_t) };
    do {
        auto to = _to.string();
        if (mghw_get_harddisk_freespace_by_path(to.c_str(), to.size(), &free_space))
            break;
        std::error_code size_ec;
        size_t total_size = 0;
        size_t file_size = ghc::filesystem::file_size(_from, size_ec);
        if (size_ec) {
            _ec = size_ec;
            return;
        }
        total_size += file_size;
        file_size = ghc::filesystem::file_size(wal_from, size_ec);
        if (!size_ec)
            total_size += file_size;
        size_ec.clear();
        file_size = ghc::filesystem::file_size(shm_from, size_ec);
        if (!size_ec)
            total_size += file_size;

        if (total_size > free_space.avail)
        {
            _ec = std::make_error_code(std::errc::no_space_on_device);
            return;
        }
    } while(0);

    // The -wal file carries commits that are not checkpointed into the main
    // file yet. Copy it first and abort on failure, so the main file is never
    // copied without its WAL.
    bool wal_copied = false;
    std::error_code exists_ec;
    if (ghc::filesystem::exists(wal_from, exists_ec) && !exists_ec) {
        ghc::filesystem::copy(wal_from, wal_to, _ec);
        if (_ec)
            return;
        wal_copied = true;
    }
    else if (exists_ec) {
        _ec = exists_ec;
        return;
    }

    ghc::filesystem::copy(_from, _to, _ec);
    if (_ec) {
        if (wal_copied) {
            std::error_code ign;
            ghc::filesystem::remove(wal_to, ign);
        }
        return;
    }

    // The -shm file is a rebuildable shared-memory index; its failure is not
    // fatal.
    std::error_code ign;
    ghc::filesystem::copy(shm_from, shm_to, ign);

    // The copy is only durable once the data and the new directory entry are on
    // disk. The -shm file is rebuildable, so it is not synced.
    sync_file(_to);
    if (wal_copied) {
        sync_file(wal_to);
    }
    sync_dir(_to.parent_path());
}

inline void sqlite3_sequence::rename_sqlite_file(
    const ghc::filesystem::path& _from, const ghc::filesystem::path& _to, std::error_code& _ec)
{
    rename_sqlite_file(_from, _to, overwrite_policy_t::reject_existing, _ec);
}

inline void sqlite3_sequence::rename_sqlite_file(
    const ghc::filesystem::path& _from, const ghc::filesystem::path& _to,
    overwrite_policy_t _policy, std::error_code& _ec)
{
    _ec.clear();

    auto wal_from = _from;
    auto wal_to   = _to;
    auto shm_from = _from;
    auto shm_to   = _to;
    wal_from += MMN_TEXT("-wal");
    wal_to   += MMN_TEXT("-wal");
    shm_from += MMN_TEXT("-shm");
    shm_to   += MMN_TEXT("-shm");

    mghw_harddisk_freespace_t free_space = { sizeof(mghw_harddisk_freespace_t) };
    do {
        auto to = _to.string();
        if (mghw_get_harddisk_freespace_by_path(to.c_str(), to.size(), &free_space))
            break;
        std::error_code size_ec;
        size_t total_size = 0;
        size_t file_size = ghc::filesystem::file_size(_from, size_ec);
        if (size_ec) {
            _ec = size_ec;
            return;
        }
        total_size += file_size;
        file_size = ghc::filesystem::file_size(wal_from, size_ec);
        if (!size_ec)
            total_size += file_size;
        size_ec.clear();
        file_size = ghc::filesystem::file_size(shm_from, size_ec);
        if (!size_ec)
            total_size += file_size;

        if (total_size > free_space.avail)
        {
            _ec = std::make_error_code(std::errc::no_space_on_device);
            return;
        }
    } while(0);

    // Protect an existing destination file set: refuse it, or move it to
    // "<name>.bak" so it can be restored if the migration fails.
    struct backup_entry_t
    {
        ghc::filesystem::path path;
        ghc::filesystem::path backup;
    };
    std::vector<backup_entry_t> backups;
    const ghc::filesystem::path* dst_paths[3] = { &_to, &wal_to, &shm_to };
    for (auto* dst : dst_paths)
    {
        std::error_code exists_ec;
        if (!ghc::filesystem::exists(*dst, exists_ec))
        {
            if (exists_ec)
            {
                _ec = exists_ec;
                return;
            }
            continue;
        }
        if (_policy != overwrite_policy_t::backup_and_replace)
        {
            _ec = std::make_error_code(std::errc::file_exists);
            return;
        }
        auto backup = *dst;
        backup += MMN_TEXT(".bak");
        backups.push_back({ *dst, backup });
    }

    if (_policy == overwrite_policy_t::backup_and_replace)
    {
        // A leftover backup means an earlier replace did not finish; refuse
        // instead of deleting or overwriting what may be the only copy.
        for (auto* dst : dst_paths)
        {
            auto backup = *dst;
            backup += MMN_TEXT(".bak");
            std::error_code backup_exists_ec;
            if (ghc::filesystem::exists(backup, backup_exists_ec))
            {
                _ec = backup_exists_ec ? backup_exists_ec
                                       : std::make_error_code(std::errc::file_exists);
                return;
            }
        }
    }

    size_t backed_up = 0;
    auto restore_backups = [&]()
    {
        for (size_t i = backed_up; i > 0; --i)
        {
            auto& b = backups[i - 1];
            std::error_code restore_exists_ec;
            if (ghc::filesystem::exists(b.path, restore_exists_ec))
                continue; // never overwrite a file left behind by a failed rollback
            std::error_code restore_ec;
            ghc::filesystem::rename(b.backup, b.path, restore_ec);
        }
    };
    for (; backed_up < backups.size(); ++backed_up)
    {
        std::error_code backup_ec;
        ghc::filesystem::rename(backups[backed_up].path, backups[backed_up].backup, backup_ec);
        if (backup_ec)
        {
            _ec = backup_ec;
            restore_backups();
            return;
        }
    }

    ghc::filesystem::rename(_from, _to, _ec);
    if (_ec)
    {
        restore_backups();
        return;
    }

    // The -wal file must move together with the main file. If it cannot be
    // moved, roll the main rename back so the operation fails as a whole.
    std::error_code exists_ec;
    if (ghc::filesystem::exists(wal_from, exists_ec) && !exists_ec) {
        std::error_code wal_ec;
        ghc::filesystem::rename(wal_from, wal_to, wal_ec);
        if (wal_ec) {
            std::error_code rollback_ec;
            ghc::filesystem::rename(_to, _from, rollback_ec);
            restore_backups();
            _ec = rollback_ec ? rollback_ec : wal_ec;
            return;
        }
    }
    else if (exists_ec) {
        std::error_code rollback_ec;
        ghc::filesystem::rename(_to, _from, rollback_ec);
        restore_backups();
        _ec = rollback_ec ? rollback_ec : exists_ec;
        return;
    }

    // The -shm file is a rebuildable index; move it best effort.
    std::error_code ign;
    if (ghc::filesystem::exists(shm_from, ign) && !ign) {
        ign.clear();
        ghc::filesystem::rename(shm_from, shm_to, ign);
    }

    // The move completed as a whole; the saved destination set can go.
    for (auto& b : backups)
    {
        std::error_code remove_ec;
        ghc::filesystem::remove(b.backup, remove_ec);
    }

    auto from_dir = _from.parent_path();
    auto to_dir   = _to.parent_path();

    // The rename is only durable once the directories holding the names are
    // synced; a cross-directory move touches both of them.
    sync_dir(to_dir);
    if (from_dir != to_dir) {
        sync_dir(from_dir);
    }
}

inline bool sqlite3_sequence::remove_sqlite_file(const ghc::filesystem::path& _path, std::error_code& _ec)
{
    _ec.clear();

    auto wal_path = _path;
    wal_path += MMN_TEXT("-wal");
    auto quarantined_path = _path;
    quarantined_path += MMN_TEXT("-wal.removing");

    // The -wal file carries commits that are not checkpointed yet. Move it
    // aside first so it cannot be replayed after the main file is removed, and
    // abort before touching the main file if that is not possible.
    bool quarantined = false;
    std::error_code exists_ec;
    if (ghc::filesystem::exists(wal_path, exists_ec) && !exists_ec) {
        std::error_code ign;
        ghc::filesystem::remove(quarantined_path, ign);
        std::error_code rename_ec;
        ghc::filesystem::rename(wal_path, quarantined_path, rename_ec);
        if (rename_ec) {
            _ec = rename_ec;
            return false;
        }
        quarantined = true;
    }
    else if (exists_ec) {
        _ec = exists_ec;
        return false;
    }

    bool result = ghc::filesystem::remove(_path, _ec);
    if (_ec) {
        if (quarantined) {
            std::error_code rollback_ec;
            ghc::filesystem::rename(quarantined_path, wal_path, rollback_ec);
            if (rollback_ec)
                _ec = rollback_ec;
        }
        return result;
    }

    if (quarantined) {
        std::error_code remove_ec;
        ghc::filesystem::remove(quarantined_path, remove_ec);
        if (remove_ec) {
            _ec = remove_ec;
            return result;
        }
    }

    // The -shm file is a rebuildable index; its failure is not fatal.
    std::error_code ign;
    ghc::filesystem::remove(_path.native() + MMN_TEXT("-shm"), ign);

    // The removal is only durable once the directory entry is gone from disk.
    sync_dir(_path.parent_path());

    return result;
}

}
} // namespace mmbkpp

#endif // !MMBKPP_STRG_SQLITE3_SEQUENCE_HPP_INCLUDED
