
#ifndef MMBKPP_STRG_SQLITE3_SEQUENCE_HPP_INCLUDED
#define MMBKPP_STRG_SQLITE3_SEQUENCE_HPP_INCLUDED

#include <mego/util/std/time.h>
#include <mego/util/get_temp_path.h>
#include <mego/fs/dir.h>
#include <mego/hardware/disk/disk.h>
#include <mego/predef/os/linux.h>

#if defined(_WIN32)
#   include <windows.h>
#else
#   include <fcntl.h>
#   include <sys/file.h>
#   include <unistd.h>
#endif

#include "sqlite3_hdl.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <deque>
#include <limits>
#include <string>
#include <string_view>
#include <cerrno>
#include <vector>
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
#include <memepp/native.hpp>
#include <mmutilspp/fs/program_path.hpp>
#include <ghc/filesystem.hpp>

namespace outcome = OUTCOME_V2_NAMESPACE;

namespace mmbkpp {
namespace strg { 

// Keep a dedicated directory. Scans accept only the exact index and node
// names emitted by make_filepath(), including the configured prefix/suffix.
// Any file matching that layout is managed by this sequence.
// Independent sequences share live nodes. SQLite coordinates transactions.
// Raw operations require exclusive use, including while waiting for the
// caller's handles to close. Keep the persistent .seq-lock (and POSIX
// .seq-gate) files in place. First use needs permission to create them.
// After an interrupted transfer, replay from the same source and destination
// if the destination is empty. Preserve ambiguous partial sets for recovery.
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

    // Success can include moves queued for the last handle close. If a
    // delayed move fails, resolve the conflict and retry the same path.
    // Other transfers report BUSY while a move is pending.
    mgpp::err set_dir_path_and_move(const memepp::string& _path);
    mgpp::err set_dir_path_and_nothing(const memepp::string& _path);

    // Open nodes are copied on their last close. Each destination must be
    // unused, including its WAL and SHM companions.
    mgpp::err copy_all_to_path(const memepp::string& _path);

    void set_file_prefix(const memepp::string& _prefix);
    void set_file_suffix(const memepp::string& _suffix);
    void set_table_name (const memepp::string& _name);
    void set_open_after_create_table_cb(const open_after_create_table_cb_t& _cb);
    // A zero limit requests cleanup of all nonempty nodes. Negative limits
    // cause try_clean_dir_to_limit() to fail without modifying any files.
    void set_max_kb(mmint_t _max_kb);
    void set_max_hdl_count(mmint_t _count);
    void set_log_cb(const log_cb_t& _cb);

    void set_should_checkpoint_truncate_on_close(bool _should) noexcept
    {
        std::lock_guard<std::mutex> lock(mtx_);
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

    enum class lock_mode { shared, exclusive };

    // Both locks live outside SQLite's own lock ranges. Admission is held
    // briefly during a normal open, and exclusively during a conversion.
    // On Windows the two ranges are in the same file. flock is whole-file,
    // so POSIX uses a second inode. Never unlink an in-use lock file.
    struct node_lock
    {
        node_lock() = default;
        node_lock(const node_lock&) = delete;
        node_lock& operator=(const node_lock&) = delete;
#ifdef _WIN32
        HANDLE handle = INVALID_HANDLE_VALUE;
        OVERLAPPED range{};
        ~node_lock()
        {
            if (handle != INVALID_HANDLE_VALUE)
                CloseHandle(handle);
        }
#else
        int fd = -1;
        ~node_lock() { if (fd >= 0) ::close(fd); }
#endif
        std::error_code acquire(ghc::filesystem::path path, lock_mode mode, bool admission = false)
        {
#ifdef _WIN32
            path += MMN_TEXT(".seq-lock");
            range.Offset = admission ? 1 : 0;
            handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (handle == INVALID_HANDLE_VALUE)
                return {static_cast<int>(GetLastError()), std::system_category()};
#else
            path += admission ? ".seq-gate" : ".seq-lock";
            fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (fd < 0)
                return {errno, std::generic_category()};
#endif
            return lock(mode);
        }

        std::error_code lock(lock_mode mode)
        {
#ifdef _WIN32
            const DWORD flags = LOCKFILE_FAIL_IMMEDIATELY |
                (mode == lock_mode::exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0);
            if (LockFileEx(handle, flags, 0, 1, 0, &range))
                return {};
            auto error = GetLastError();
            if (error != ERROR_LOCK_VIOLATION)
                return {static_cast<int>(error), std::system_category()};
            return std::make_error_code(std::errc::device_or_resource_busy);
#else
            int flags = mode == lock_mode::exclusive ? LOCK_EX : LOCK_SH;
            while (::flock(fd, flags | LOCK_NB) != 0) {
                if (errno == EINTR)
                    continue;
                if (errno != EWOULDBLOCK)
                    return {errno, std::generic_category()};
                return std::make_error_code(std::errc::device_or_resource_busy);
            }
            return {};
#endif
        }

        std::error_code unlock()
        {
#ifdef _WIN32
            if (!UnlockFileEx(handle, 0, 1, 0, &range))
                return {static_cast<int>(GetLastError()), std::system_category()};
#else
            while (::flock(fd, LOCK_UN) != 0) {
                if (errno != EINTR)
                    return {errno, std::generic_category()};
            }
#endif
            return {};
        }
    };

    struct file_lease
    {
        node_lock data;
        std::unique_ptr<node_lock> admission;

        std::error_code acquire(const ghc::filesystem::path& path, lock_mode mode = lock_mode::exclusive)
        {
            node_lock entry;
            auto ec = entry.acquire(path, lock_mode::shared, true);
            if (ec)
                return ec;
            return data.acquire(path, mode);
        }

        // flock upgrades are not atomic, and LockFileEx requires a separate
        // unlock. Keep new opens and file operations out until the original
        // shared lock is restored, including on failed preflight.
        std::error_code promote(const ghc::filesystem::path& path)
        {
            if (admission)
                return std::make_error_code(std::errc::device_or_resource_busy);
            auto entry = std::make_unique<node_lock>();
            auto ec = entry->acquire(path, lock_mode::exclusive, true);
            if (ec)
                return ec;
            ec = data.unlock();
            if (ec)
                return ec;
            admission = std::move(entry);
            ec = data.lock(lock_mode::exclusive);
            if (ec)
                restore_shared();
            return ec;
        }

        void restore_shared() noexcept
        {
            // If the OS cannot restore the lock, keep admission closed for
            // the remaining lifetime of the connection.
            if (!data.lock(lock_mode::shared))
                admission.reset();
        }
    };
    using lease_ptr = std::shared_ptr<file_lease>;

    // Own an exclusive source reservation through rollback or last close.
    // An existing live lease must not be treated as permission for raw I/O.
    struct exclusive_source
    {
        file_lease cold;
        lease_ptr promoted;

        std::error_code acquire(const ghc::filesystem::path& path, const lease_ptr& live)
        {
            if (!live)
                return cold.acquire(path);
            auto ec = live->promote(path);
            if (!ec)
                promoted = live;
            return ec;
        }

        ~exclusive_source()
        {
            if (promoted && !promoted->data.unlock())
                promoted->restore_shared();
        }
    };
    using source_ptr = std::shared_ptr<exclusive_source>;

    // The OS releases a lease on process exit, but a queued destination
    // must still reject an accidental CREATE after restart.
    struct transfer_target
    {
        file_lease lease;
        ghc::filesystem::path path;
        ghc::filesystem::path marker;
        bool remove_marker = false;

        std::error_code reserve(const ghc::filesystem::path& src,
            const ghc::filesystem::path& dst, bool move, bool replace = false);
        ~transfer_target()
        {
            if (remove_marker) {
                std::error_code ignored;
                ghc::filesystem::remove(marker, ignored);
            }
        }
    };
    using target_ptr = std::shared_ptr<transfer_target>;

    inline static constexpr const char* recovery_suffixes[] = {
        ".seq-pending", "-wal.removing", ".bak", "-wal.bak", "-shm.bak"
    };
    static std::error_code check_interrupted(const ghc::filesystem::path& path);
    static void copy_locked(const ghc::filesystem::path&, const ghc::filesystem::path&, std::error_code&);
    static void rename_locked(const ghc::filesystem::path&, const ghc::filesystem::path&,
        overwrite_policy_t, std::error_code&);
    static bool remove_locked(const ghc::filesystem::path&, std::error_code&);

    struct __node_close_state
    {
        mutable std::mutex mtx_;
        int live_hdl_count_ = 0;
        dbfile_status_t pending_status_ = dbfile_status_t::ok;
        memepp::string pending_filepath_;
        target_ptr move_to_;
        std::vector<target_ptr> copies_;
        source_ptr pending_source_;
        bool running_ = false;
        bool has_live_handles() const
        {
            std::lock_guard<std::mutex> lock(mtx_);
            return live_hdl_count_ != 0;
        }
    };

    struct __node_info;
    struct __index_info;
    struct __hdl_onclose_data
    {
        std::weak_ptr<sqlite3_sequence> seq_;
        std::weak_ptr<__node_info> node_info_;
        lease_ptr lease_;
        // The last handle must finish pending work even after cache detachment.
        std::shared_ptr<__node_close_state> close_state_;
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

        // Run close callbacks outside the mutex. Outstanding native SQLite
        // statements can keep a connection alive beyond the wrapper.
        bool close_cached_handles()
        {
            {
                std::unique_lock<std::mutex> lock(mtx_);
                auto handles = release_hdl__st();
                lock.unlock();
            }
            return !close_state_->has_live_handles();
        }

        // A weak pointer expires before sqlite3_close returns. Include handles
        // still in that window when deciding whether a file can be touched.
        bool needs_defer__st() const
        {
            std::lock_guard<std::mutex> lock(close_state_->mtx_);
            return has_hdl_ref__st() || close_state_->live_hdl_count_ >
                static_cast<int>(!!s_ro_hdl_) + static_cast<int>(!!s_rw_hdl_);
        }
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
        std::weak_ptr<sqlite3_hdl> failed_init_;
        std::weak_ptr<file_lease> lease_;
        std::weak_ptr<__index_info> index_;
        
        memepp::string dir_path_;
        memepp::string file_prefix_;
        memepp::string file_suffix_;
        
        std::shared_ptr<__node_close_state> close_state_;
    };
    using __node_info_sptr = std::shared_ptr<__node_info>;

    struct __index_info
    {
        mutable std::mutex mtx_;
        std::map<node_id_t, __node_info_sptr> nodes_;
    };
    using __index_info_sptr = std::shared_ptr<__index_info>;

    // A bulk operation must see a stable directory and handle registry.
    // Never block reentrant calls from the user-supplied open or log callbacks.
    int active_opens_ = 0;
    bool bulk_active_ = false;
    struct operation_guard
    {
        sqlite3_sequence& seq;
        bool bulk;
        bool acquired = false;

        operation_guard(sqlite3_sequence& s, bool exclusive) : seq(s), bulk(exclusive)
        {
            std::lock_guard<std::mutex> lock(seq.mtx_);
            if (seq.bulk_active_ || (bulk && seq.active_opens_))
                return;
            if (bulk)
                seq.bulk_active_ = true;
            else
                ++seq.active_opens_;
            acquired = true;
        }
        ~operation_guard()
        {
            if (!acquired)
                return;
            std::lock_guard<std::mutex> lock(seq.mtx_);
            if (bulk)
                seq.bulk_active_ = false;
            else
                --seq.active_opens_;
        }
        operation_guard(const operation_guard&) = delete;
        operation_guard& operator=(const operation_guard&) = delete;
    };

    struct node_file
    {
        index_id_t index;
        node_id_t node;
        ghc::filesystem::path path;
        std::uintmax_t bytes = 0;
    };

    static bool parse_id(const std::string& name, mmint_t& id);
    std::error_code scan_files(std::vector<node_file>& files, bool wal = false) const;
    static std::error_code check_source(const ghc::filesystem::path& src);
    static std::error_code check_destination(const ghc::filesystem::path& dst);
    __node_info_sptr find_node(index_id_t index, node_id_t node) const;
    static void forget_node(const __node_info_sptr& node);
    outcome::checked<count_t, mgpp::err> remove_nodes(const std::vector<node_file>& files);
    mgpp::err transfer_files(const memepp::string& path, bool move);
    mgpp::err check_pending_moves(bool retry);
    static std::error_code finish_pending(sqlite3_sequence* seq,
        const __node_info_sptr& node, const std::shared_ptr<__node_close_state>& state);

    // Create or check the directories of _path. Avoids
    // mgfs__check_and_create_dirs_if_needed(), which on Windows calls
    // _wmkdir("C:") while walking the prefixes of an absolute path on the
    // system drive; that call fails with EACCES on some Windows versions
    // instead of EEXIST.
    static mgec_t check_and_create_dirs(
        const char* _path, size_t _len, bool _create_if_needed);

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
    // Accessed only by operations holding an exclusive operation_guard.
    std::vector<std::weak_ptr<__node_info>> pending_moves_;
    
    std::deque<std::tuple<index_id_t, node_id_t>> opened_id_tuples_;
};

inline bool sqlite3_sequence::parse_id(const std::string& name, mmint_t& id)
{
    if (name.size() < 16 || name.size() > 20)
        return false;
    // The existing 0>16 format pads *before* a possible minus sign.
    auto first = name.find_first_not_of('0');
    const auto* begin = name.data() + (first == std::string::npos ? 0 : first);
    const auto* end = name.data() + name.size();
    auto result = std::from_chars(begin, end, id);
    return result.ec == std::errc{} && result.ptr == end && name == fmt::format("{:0>16}", id);
}

inline std::error_code sqlite3_sequence::scan_files(std::vector<node_file>& files, bool wal) const
{
    namespace fs = ghc::filesystem;
    std::unique_lock<std::mutex> lock(mtx_);
    auto root = mm_to<memepp::native_string>(dir_path_);
    auto prefix = fmt::format("{}.", file_prefix_);
    auto suffix = fmt::format(".{}{}", file_suffix_, wal ? "-wal" : "");
    lock.unlock();

    std::error_code ec;
    fs::directory_iterator dir(root, ec), end;
    for (; !ec && dir != end; dir.increment(ec)) {
        index_id_t index;
        if (!parse_id(dir->path().filename().string(), index))
            continue;
        auto status = dir->symlink_status(ec);
        if (ec)
            return ec;
        if (!fs::is_directory(status))
            continue;

        fs::directory_iterator entry(dir->path(), ec);
        for (; !ec && entry != end; entry.increment(ec)) {
            auto name = entry->path().filename().string();
            if (name.compare(0, prefix.size(), prefix))
                continue;
            auto dot = name.find('.', prefix.size());
            if (dot == std::string::npos || name.compare(dot, suffix.size(), suffix))
                continue;
            node_id_t node;
            if (!parse_id(name.substr(prefix.size(), dot - prefix.size()), node))
                continue;
            auto tail = std::string_view(name).substr(dot + suffix.size());
            if (!tail.empty()) {
                // The main file may not have arrived yet. Never export a
                // partially migrated directory as an apparently empty one.
                if (!wal) {
                    for (auto ending : recovery_suffixes)
                        if (tail == ending)
                            return std::make_error_code(std::errc::device_or_resource_busy);
                }
                continue;
            }
            auto st = entry->symlink_status(ec);
            if (ec)
                return ec;
            if (fs::is_regular_file(st))
                files.push_back({index, node, entry->path()});
        }
        if (ec)
            return ec;
    }
    return ec;
}

inline sqlite3_sequence::__node_info_sptr
sqlite3_sequence::find_node(index_id_t index, node_id_t node) const
{
    std::unique_lock<std::mutex> lock(mtx_);
    auto it = index_infos_.find(index);
    if (it == index_infos_.end())
        return {};
    auto info = it->second;
    lock.unlock();
    std::lock_guard<std::mutex> index_lock(info->mtx_);
    auto n = info->nodes_.find(node);
    return n == info->nodes_.end() ? nullptr : n->second;
}

inline void sqlite3_sequence::forget_node(const __node_info_sptr& node)
{
    // A close callback can run after a root switch or without a shared
    // sequence owner. Erase only from this node's own index generation.
    auto info = node->index_.lock();
    if (!info)
        return;
    std::lock_guard<std::mutex> index_lock(info->mtx_);
    auto n = info->nodes_.find(node->node_id_);
    if (n != info->nodes_.end() && n->second == node)
        info->nodes_.erase(n);
}

inline std::error_code sqlite3_sequence::check_interrupted(const ghc::filesystem::path& path)
{
    namespace fs = ghc::filesystem;
    std::error_code ec;
    const bool main_exists = fs::exists(path, ec);
    if (ec)
        return ec;
    if (!main_exists) {
        ec = check_destination(path);
        if (ec == std::errc::file_exists) {
            // A concurrent SQLITE_OPEN_CREATE may have won since exists().
            // Only join a regular main file. An orphan WAL or journal alone
            // still blocks creation, as do all recovery markers below.
            std::error_code status_ec;
            auto current = fs::symlink_status(path, status_ec);
            if (status_ec || !fs::is_regular_file(current))
                return ec;
        }
        else if (ec)
            return ec;
    }
    for (auto suffix : recovery_suffixes) {
        auto part = path;
        part += fs::path(suffix);
        auto st = fs::symlink_status(part, ec);
        if (ec == std::errc::no_such_file_or_directory)
            continue;
        if (ec)
            return ec;
        if (fs::exists(st))
            return std::make_error_code(std::errc::file_exists);
    }
    return {};
}

inline std::error_code sqlite3_sequence::transfer_target::reserve(
    const ghc::filesystem::path& src, const ghc::filesystem::path& dst, bool move, bool replace)
{
    namespace fs = ghc::filesystem;
    auto ec = lease.acquire(dst);
    if (ec)
        return ec;
    ec = replace ? check_interrupted(dst) : check_destination(dst);
    if (ec)
        return ec;
    path = dst;
    marker = dst;
    marker += MMN_TEXT(".seq-pending");
    auto absolute = fs::absolute(src, ec);
    if (ec)
        return ec;
    auto identity = std::string(replace ? "replace\n" : move ? "move\n" : "copy\n") +
        absolute.lexically_normal().string();
    auto st = fs::symlink_status(marker, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
        return ec;
    if (fs::exists(st)) {
        // Only retry an empty destination from exactly the original source.
        // Never follow a path read from disk or guess which database won.
        if (!fs::is_regular_file(st) || fs::file_size(marker, ec) != identity.size())
            return std::make_error_code(std::errc::file_exists);
        fs::ifstream input(marker, std::ios::binary);
        std::string saved(identity.size(), '\0');
        if (!input.read(saved.data(), saved.size()) || saved != identity)
            return std::make_error_code(std::errc::file_exists);
    }
    else {
        fs::ofstream output(marker, std::ios::binary);
        output.write(identity.data(), identity.size());
        output.close();
        if (!output)
            return std::make_error_code(std::errc::io_error);
        remove_marker = true;
    }
    return {};
}

inline std::error_code sqlite3_sequence::check_source(const ghc::filesystem::path& src)
{
    namespace fs = ghc::filesystem;
    // Only SQLite can decide whether a rollback journal must be replayed.
    // Require recovery by opening the original before any raw transfer.
    std::error_code journal_ec;
    if (fs::exists(src.native() + MMN_TEXT("-journal"), journal_ec))
        return std::make_error_code(std::errc::device_or_resource_busy);
    if (journal_ec)
        return journal_ec;
    for (auto suffix : {MMN_TEXT(""), MMN_TEXT("-wal"), MMN_TEXT("-shm")}) {
        auto path = src;
        path += suffix;
        std::error_code ec;
        auto status = fs::symlink_status(path, ec);
        if (ec == std::errc::no_such_file_or_directory || (!ec && !fs::exists(status)))
            continue;
        if (ec)
            return ec;
        if (!fs::is_regular_file(status))
            return std::make_error_code(std::errc::invalid_argument);
    }
    return {};
}

inline std::error_code sqlite3_sequence::check_destination(const ghc::filesystem::path& dst)
{
    for (auto suffix : {MMN_TEXT(""), MMN_TEXT("-wal"), MMN_TEXT("-shm"),
            MMN_TEXT("-journal"), MMN_TEXT("-wal.removing"), MMN_TEXT(".bak"),
            MMN_TEXT("-wal.bak"), MMN_TEXT("-shm.bak")}) {
        auto path = dst;
        path += suffix;
        std::error_code ec;
        auto status = ghc::filesystem::symlink_status(path, ec);
        if (ec == std::errc::no_such_file_or_directory)
            continue;
        if (ghc::filesystem::exists(status))
            return std::make_error_code(std::errc::file_exists);
        if (ec)
            return ec;
    }
    return {};
}

inline mgec_t sqlite3_sequence::check_and_create_dirs(
    const char* _path, size_t _len, bool _create_if_needed)
{
    if (_path == nullptr || _len == 0)
        return MGEC__INVAL;

    std::error_code ec;
    auto path = ghc::filesystem::u8path(_path, _path + _len);
    if (_create_if_needed) {
        ghc::filesystem::create_directories(path, ec);
        if (ec)
            return mgpp::into_err(ec).code();
        return MGEC__OK;
    }

    auto st = ghc::filesystem::status(path, ec);
    if (ec)
        return mgpp::into_err(ec).code();
    if (!ghc::filesystem::exists(st))
        return MGEC__NOENT;
    if (!ghc::filesystem::is_directory(st))
        return MGEC__NOTDIR;
    return MGEC__OK;
}

inline sqlite3_sequence::sqlite3_sequence()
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
    return transfer_files(_path, true);
}

inline mgpp::err sqlite3_sequence::check_pending_moves(bool retry)
{
    for (auto it = pending_moves_.begin(); it != pending_moves_.end();) {
        auto node = it->lock();
        if (node) {
            auto state = node->close_state_;
            std::unique_lock<std::mutex> lock(state->mtx_);
            if (state->pending_status_ == dbfile_status_t::wait_for_move) {
                if (!retry || state->live_hdl_count_ || state->running_)
                    return mgpp::err{ MGEC__BUSY, "migration is pending" };
                lock.unlock();
                auto ec = finish_pending(this, node, state);
                if (ec)
                    return mgpp::into_err(ec);
            }
        }
        it = pending_moves_.erase(it);
    }
    return mgpp::err::make_ok();
}

inline mgpp::err sqlite3_sequence::transfer_files(const memepp::string& path, bool move)
{
    namespace fs = ghc::filesystem;
    operation_guard guard(*this, true);
    if (!guard.acquired)
        return mgpp::err{ MGEC__BUSY, "sequence is busy" };

    fs::path src_root(mm_to<memepp::native_string>(dir_path()));
    fs::path dst_root(mm_to<memepp::native_string>(path));
    auto pending = check_pending_moves(move && src_root == dst_root);
    if (pending || src_root == dst_root)
        return pending;

    std::error_code ec;
    const bool exists = fs::exists(src_root, ec);
    if (ec)
        return mgpp::into_err(ec);
    std::vector<node_file> files;
    if (exists) {
        ec = scan_files(files);
        if (ec)
            return mgpp::into_err(ec);
    }
    fs::create_directories(dst_root, ec);
    if (ec)
        return mgpp::into_err(ec);

    struct transfer
    {
        fs::path src;
        fs::path dst;
        __node_info_sptr node;
        // Keep externally owned handles alive through preflight and commit.
        __hdl_tuple pins;
        lease_ptr live;
        source_ptr source;
        target_ptr target;
    };
    std::vector<transfer> plan;
    plan.reserve(files.size());
    for (const auto& f : files) {
        auto dir = dst_root / f.path.parent_path().filename();
        fs::create_directories(dir, ec);
        if (ec)
            return mgpp::into_err(ec);
        auto dst = dir / f.path.filename();
        ec = check_destination(dst);
        if (ec)
            return mgpp::into_err(ec);

        plan.push_back({f.path, dst, find_node(f.index, f.node), {}, {}, {}, {}});
        auto& item = plan.back();
        if (!item.node)
            continue;
        auto& n = *item.node;
        std::lock_guard<std::mutex> lock(n.mtx_);
        item.live = n.lease_.lock();
        if (!n.failed_init_.expired() || n.dbfile_status_ != dbfile_status_t::ok ||
            n.hdl_status_ == hdl_status_t::opening ||
            (move && n.hdl_status_ == hdl_status_t::busy))
            return mgpp::err{ MGEC__BUSY, "node is busy" };
        if (n.needs_defer__st()) {
            item.pins.ro = n.w_ro_hdl_.lock();
            item.pins.rw = n.w_rw_hdl_.lock();
            if (!item.pins.ro && !item.pins.rw)
                return mgpp::err{ MGEC__BUSY, "node is closing" };
            if (!move) {
                auto state = n.close_state_;
                std::lock_guard<std::mutex> state_lock(state->mtx_);
                item.source = state->pending_source_;
                for (const auto& copy : state->copies_)
                    if (copy->path == dst)
                        item.target = copy;
            }
        }
        else if (n.hdl_status_ == hdl_status_t::busy) {
            return mgpp::err{ MGEC__BUSY, "node is busy" };
        }
    }

    for (auto& item : plan) {
        if (!item.source) {
            item.source = std::make_shared<exclusive_source>();
            ec = item.source->acquire(item.src, item.live);
            if (ec)
                return mgpp::into_err(ec);
        }
        ec = check_interrupted(item.src);
        if (ec)
            return mgpp::into_err(ec);
        if (!item.target) {
            item.target = std::make_shared<transfer_target>();
            ec = item.target->reserve(item.src, item.dst, move);
            if (ec)
                return mgpp::into_err(ec);
        }
    }

    // Only pending nodes must stay visible under the new root. Cached empty
    // indexes would otherwise suppress directory creation on the next open.
    std::map<index_id_t, __index_info_sptr> next_indexes;
    if (move) {
        for (auto& item : plan) {
            if (!item.pins.ro && !item.pins.rw)
                continue;
            auto& index = next_indexes[item.node->index_id_];
            if (!index)
                index = std::make_shared<__index_info>();
            index->nodes_.emplace(item.node->node_id_, item.node);
        }
        pending_moves_.reserve(plan.size());
    }

    // Evict cached handles before the first raw file operation. If SQLite
    // still owns a native statement, even an expired weak handle is busy.
    for (auto& item : plan) {
        if (item.pins.ro || item.pins.rw || !item.node)
            continue;
        if (!item.node->close_cached_handles())
            return mgpp::err{ MGEC__BUSY, "native statement is still active" };
    }

    // Finish synchronous transfers first. A failure must not queue a later
    // move or publish the new root. Roll back completed moves in reverse.
    std::vector<transfer*> moved;
    moved.reserve(plan.size());
    for (auto& item : plan) {
        if (item.pins.ro || item.pins.rw)
            continue;
        if (move)
            rename_locked(item.src, item.dst, overwrite_policy_t::reject_existing, ec);
        else
            copy_locked(item.src, item.dst, ec);
        if (ec) {
            for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
                std::error_code rollback;
                rename_locked((*it)->dst, (*it)->src, overwrite_policy_t::reject_existing, rollback);
                if (rollback)
                    log(level_t::error, mm_view(fmt::format("rollback failed for '{}': {}",
                        (*it)->dst.string(), rollback.message())));
            }
            return mgpp::into_err(ec);
        }
        if (move)
            moved.push_back(&item);
        else
            item.target->remove_marker = true;
    }

    if (move) {
        for (auto* item : moved)
            item->target->remove_marker = true;
        std::lock_guard<std::mutex> lock(mtx_);
        dir_path_ = path;
        index_infos_.swap(next_indexes);
        opened_id_tuples_.clear();
    }
    for (auto& item : plan) {
        auto& node = item.node;
        if (!item.pins.ro && !item.pins.rw)
            continue;
        std::lock_guard<std::mutex> lock(node->mtx_);
        auto state = node->close_state_;
        std::lock_guard<std::mutex> state_lock(state->mtx_);
        state->pending_filepath_ = node->filepath__st();
        state->pending_source_ = item.source;
        auto& target = item.target;
        if (move) {
            node->index_ = index_infos_.at(node->index_id_);
            node->dbfile_status_ = state->pending_status_ = dbfile_status_t::wait_for_move;
            state->move_to_ = target;
            target->remove_marker = false;
            pending_moves_.push_back(node);
        }
        else if (std::find(state->copies_.begin(), state->copies_.end(), target) == state->copies_.end()) {
            state->copies_.push_back(target);
        }
        node->hdl_status_ = hdl_status_t::busy;
        // Pins protect the last close until both mutexes are released.
        node->release_hdl__st();
    }
    return mgpp::err::make_ok();
}

inline mgpp::err sqlite3_sequence::set_dir_path_and_nothing(const memepp::string& _path)
{
    operation_guard guard(*this, true);
    if (!guard.acquired)
        return mgpp::err{ MGEC__BUSY, "sequence is busy" };
    if (dir_path() == _path)
        return mgpp::err::make_ok();
    auto pending = check_pending_moves(false);
    if (pending)
        return pending;

    std::error_code ecode;
    if (ghc::filesystem::is_regular_file(mm_to<memepp::native_string>(_path), ecode))
        return mgpp::err{ MGEC__ERR, "path is a file" };
    if (ecode && ecode != std::make_error_condition(std::errc::no_such_file_or_directory))
        return mgpp::into_err(ecode);

    // Detach the whole index cache. Nodes cached for the old directory must
    // not stay visible under the new one: a first access to the same index id
    // has to go through the normal new-index path and create the index
    // subdirectory under _path. Handles that still own an old node finish
    // closing on their own (see on_close_hdl); nothing is moved or removed.
    std::map<index_id_t, __index_info_sptr> detached;
    {
        std::unique_lock<std::mutex> locker(mtx_);
        dir_path_ = _path;
        detached.swap(index_infos_);
        opened_id_tuples_.clear();
    }

    return mgpp::err::make_ok();
}

inline mgpp::err sqlite3_sequence::copy_all_to_path(const memepp::string& _path)
{
    return transfer_files(_path, false);
}

inline void sqlite3_sequence::set_file_prefix(const memepp::string& _prefix)
{
    std::lock_guard<std::mutex> locker(mtx_);
    if (index_infos_.empty() && !bulk_active_ && !active_opens_) {
        file_prefix_ = _prefix;
    }
}

inline void sqlite3_sequence::set_file_suffix(const memepp::string& _suffix)
{
    std::lock_guard<std::mutex> locker(mtx_);
    if (index_infos_.empty() && !bulk_active_ && !active_opens_) {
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
    max_hdl_count_ = _count < 0 ? 0 : _count;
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

inline outcome::checked<sqlite3_hdl_sptr, mgpp::err>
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

inline outcome::checked<sqlite3_hdl_sptr, mgpp::err>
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

inline outcome::checked<sqlite3_hdl_sptr, mgpp::err>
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

inline outcome::checked<sqlite3_hdl_sptr, mgpp::err>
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
    operation_guard guard(*this, false);
    if (!guard.acquired)
        return outcome::failure(mgpp::err{ MGEC__BUSY, "sequence is busy" });
    std::error_code ecode;
    std::unique_lock<std::mutex> locker(mtx_);
    __index_info_sptr index_info;
    auto iit = index_infos_.find(_index);
    if (iit == index_infos_.end()) {
        
        auto ec = check_and_create_dirs(dir_path_.c_str(), dir_path_.size(), _create_if_not_exist);
        if (ec != 0) {
            return outcome::failure(mgpp::err{ 
                ec, _create_if_not_exist ? "failed to create directory": "directory not exists" });
        }
        
        auto index_path = fmt::format("{}/{:0>16}", dir_path_, _index);
        
        ec = check_and_create_dirs(
            index_path.c_str(), index_path.size(), _create_if_not_exist);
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
        ninfo->index_ = index_info;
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
    if (node_info->db_file_status__st() == dbfile_status_t::wait_for_remove)
        return outcome::failure(mgpp::err{ MGEC__BUSY, "deletion is pending" });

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
    
    // The cache may have evicted its strong reference while a caller kept
    // the connection open. Reuse it instead of creating a second connection.
    if (!node_info->failed_init_.expired())
        return outcome::failure(mgpp::err{ MGEC__BUSY, "failed initializer still owns the handle" });
    auto existing = (_is_readonly ? node_info->w_ro_hdl_ : node_info->w_rw_hdl_).lock();
    if (existing) {
        node_info->last_access_ts_ = mgu_timestamp_get();
        return outcome::success(existing);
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
    
    auto lease = node_info->lease_.lock();
    if (lease && node_info->w_ro_hdl_.expired() && node_info->w_rw_hdl_.expired() &&
        node_info->close_state_->has_live_handles())
        return outcome::failure(mgpp::err{ MGEC__BUSY, "native statement is still active" });
    if (!lease) {
        lease = std::make_shared<file_lease>();
        auto path = mm_to<memepp::native_string>(node_info->filepath__st());
        ecode = lease->acquire(path, lock_mode::shared);
        if (ecode)
            return outcome::failure(mgpp::into_err(ecode));
        ecode = check_interrupted(path);
        if (ecode)
            return outcome::failure(mgpp::into_err(ecode));
        node_info->lease_ = lease;
    }
    node_info->hdl_status_ = hdl_status_t::opening;
    node_locker.unlock();

    auto restore_on_error = mgpp::util::scope_cleanup__create([&] {
        std::unique_lock<std::mutex> lock(node_info->mtx_);
        if (!has_create_node || !node_info->failed_init_.expired()) {
            node_info->hdl_status_ = hdl_status_t::ok;
            return;
        }
        node_info->hdl_status_ = hdl_status_t::unavailabled;
        lock.unlock();
        forget_node(node_info);
    });
    auto cleaned = check_hdl_limit_and_clean();
    if (!cleaned)
        return outcome::failure(cleaned.error());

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
    if (!hdl_ret)
        return outcome::failure(hdl_ret.error());

    if (!_is_readonly) {
        hdl_ret.value()->do_write("PRAGMA journal_mode = WAL;");
    }

    locker.lock();
    auto open_after_create_table_cb = open_after_create_table_cb_;
    auto table_name = table_name_;
    locker.unlock();

    // Attach lifetime tracking before the callback can pass the handle to
    // another thread, even when initialization subsequently throws.
    auto data = std::make_shared<__hdl_onclose_data>();
    data->seq_ = weak_from_this();
    data->node_info_ = node_info;
    data->lease_ = lease;
    data->close_state_ = node_info->close_state_;
    {
        std::lock_guard<std::mutex> state_locker(data->close_state_->mtx_);
        ++data->close_state_->live_hdl_count_;
    }
    hdl_ret.value()->owner_close_ = [data] { on_close_hdl(data); };
    try {
        if (!_is_readonly && open_after_create_table_cb) {
            {
                std::lock_guard<std::mutex> lock(node_info->mtx_);
                node_info->failed_init_ = hdl_ret.value();
            }
            (*open_after_create_table_cb)(hdl_ret.value(), table_name, _index, _node);
        }
    }
    catch (std::exception& ex) {
        return outcome::failure(mgpp::err{ MGEC__ERR, ex.what() });
    }
    catch (...) {
        return outcome::failure(mgpp::err{ MGEC__ERR, "unknown exception" });
    }
    restore_on_error.cancel();

    node_locker.lock();
    node_info->set_hdl__st(_is_readonly, hdl_ret.value());
    node_info->hdl_status_ = hdl_status_t::ok;
    node_info->last_access_ts_ = mgu_timestamp_get();

    node_info->failed_init_.reset();
    node_locker.unlock();
    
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
    operation_guard guard(*this, false);
    if (!guard.acquired)
        return outcome::failure(mgpp::err{ MGEC__BUSY, "sequence is busy" });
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
        auto node_it = index_info->nodes_.find(node_id);
        if (node_it == index_info->nodes_.end())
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

inline outcome::checked<sqlite3_sequence::count_t, mgpp::err> 
    sqlite3_sequence::try_clean_dir_to_limit(sort_t _sort)
{
    operation_guard guard(*this, true);
    if (!guard.acquired)
        return outcome::failure(mgpp::err{ MGEC__BUSY, "sequence is busy" });
    log(level_t::trace, mm_view(fmt::format("try_clean_dir_to_limit dir='{}'", dir_path())));
    std::unique_lock<std::mutex> lock(mtx_);
    if (max_kb_ < 0)
        return outcome::failure(mgpp::err{ MGEC__INVAL, "negative database size limit" });
    auto kb = static_cast<std::uintmax_t>(max_kb_);
    lock.unlock();

    std::vector<node_file> files;
    auto ec = scan_files(files);
    if (ec)
        return outcome::failure(mgpp::into_err(ec));

    constexpr auto max_bytes = (std::numeric_limits<std::uintmax_t>::max)();
    auto limit = kb > max_bytes / 1024 ? max_bytes : kb * 1024;
    std::uintmax_t total = 0;
    for (auto& file : files) {
        for (auto suffix : {MMN_TEXT(""), MMN_TEXT("-wal"), MMN_TEXT("-shm")}) {
            auto part = file.path;
            part += suffix;
            auto bytes = ghc::filesystem::file_size(part, ec);
            // WAL and shared memory may disappear on the last close.
            if (*suffix && ec == std::errc::no_such_file_or_directory)
                continue;
            if (ec)
                return outcome::failure(mgpp::into_err(ec));
            if (bytes > max_bytes - total)
                return outcome::failure(mgpp::err{ MGEC__ERR, "database size overflow" });
            file.bytes += bytes;
            total += bytes;
        }
    }
    if (total <= limit)
        return outcome::success(0);
    std::sort(files.begin(), files.end(), [_sort](const node_file& a, const node_file& b) {
        if (a.node != b.node)
            return _sort == sort_t::node_asc ? a.node < b.node : a.node > b.node;
        return a.index < b.index;
    });
    size_t count = 0;
    while (total > limit && count < files.size())
        total -= files[count++].bytes;
    files.resize(count);
    return remove_nodes(files);
}

inline outcome::checked<sqlite3_sequence::count_t, mgpp::err>
sqlite3_sequence::try_clean_dir_by_removing_out_of_range(
    node_id_t _less_than_node, node_id_t _more_than_node)
{
    operation_guard guard(*this, true);
    if (!guard.acquired)
        return outcome::failure(mgpp::err{ MGEC__BUSY, "sequence is busy" });
    log(level_t::trace, mm_view(fmt::format("try_clean_dir_by_removing_out_of_range dir='{}'", dir_path())));
    std::vector<node_file> files;
    auto ec = scan_files(files);
    if (ec)
        return outcome::failure(mgpp::into_err(ec));
    files.erase(std::remove_if(files.begin(), files.end(), [&](const node_file& file) {
        return file.node > _less_than_node && file.node < _more_than_node;
    }), files.end());
    return remove_nodes(files);
}

inline outcome::checked<sqlite3_sequence::count_t, mgpp::err>
sqlite3_sequence::remove_nodes(const std::vector<node_file>& files)
{
    struct removal
    {
        const node_file* file;
        __node_info_sptr node;
        source_ptr source;
        __hdl_tuple pins;
    };

    // Lock every selected source before deleting or queueing anything.
    // A conflict on a later node must not leave earlier deletions pending.
    std::vector<removal> plan;
    plan.reserve(files.size());
    for (const auto& file : files) {
        auto node = find_node(file.index, file.node);
        lease_ptr live;
        __hdl_tuple pins;
        if (node) {
            std::lock_guard<std::mutex> lock(node->mtx_);
            if (node->dbfile_status_ == dbfile_status_t::wait_for_remove)
                continue;
            if (!node->failed_init_.expired() || node->dbfile_status_ != dbfile_status_t::ok ||
                node->hdl_status_ != hdl_status_t::ok)
                return outcome::failure(mgpp::err{ MGEC__BUSY, "node is busy" });
            live = node->lease_.lock();
            if (node->needs_defer__st()) {
                pins.ro = node->w_ro_hdl_.lock();
                pins.rw = node->w_rw_hdl_.lock();
                if (!pins.ro && !pins.rw)
                    return outcome::failure(mgpp::err{ MGEC__BUSY, "node is closing" });
            }
        }
        auto source = std::make_shared<exclusive_source>();
        auto ec = source->acquire(file.path, live);
        if (!ec)
            ec = check_interrupted(file.path);
        if (ec)
            return outcome::failure(mgpp::into_err(ec));
        plan.push_back({&file, node, std::move(source), std::move(pins)});
    }

    for (auto& item : plan) {
        if (!item.node || item.pins.ro || item.pins.rw)
            continue;
        if (!item.node->close_cached_handles())
            return outcome::failure(mgpp::err{ MGEC__BUSY, "native statement is still active" });
    }

    count_t count = 0;
    for (auto& item : plan) {
        auto& node = item.node;
        if (item.pins.ro || item.pins.rw) {
            std::lock_guard<std::mutex> lock(node->mtx_);
            auto state = node->close_state_;
            std::lock_guard<std::mutex> state_lock(state->mtx_);
            state->pending_filepath_ = node->filepath__st();
            state->pending_source_ = item.source;
            node->dbfile_status_ = state->pending_status_ = dbfile_status_t::wait_for_remove;
            node->hdl_status_ = hdl_status_t::unavailabled;
            node->release_hdl__st(); // pins keep callbacks outside both locks
            ++count;
            continue;
        }

        std::error_code ec;
        bool removed = remove_locked(item.file->path, ec);
        if (ec)
            return outcome::failure(mgpp::into_err(ec));
        if (node)
            forget_node(node);
        if (removed)
            ++count;
    }
    log(level_t::info, mm_view(fmt::format("removed or scheduled {} nodes", count)));
    return outcome::success(count);
}

inline outcome::checked<sqlite3_sequence::count_t, mgpp::err> sqlite3_sequence::try_close_idle_hdl()
{
    operation_guard guard(*this, false);
    if (!guard.acquired)
        return outcome::failure(mgpp::err{ MGEC__BUSY, "sequence is busy" });

    std::unique_lock<std::mutex> lock(mtx_);
    auto indexes = index_infos_;
    auto idle_ms = max_idle_seconds_ * 1000;
    lock.unlock();
    count_t count = 0;
    for (auto& index : indexes) {
        std::unique_lock<std::mutex> index_lock(index.second->mtx_);
        auto nodes = index.second->nodes_;
        index_lock.unlock();
        for (auto& pair : nodes) {
            auto& node = pair.second;
            std::unique_lock<std::mutex> node_lock(node->mtx_);
            if (!node->has_internal_hdl__st() || node->has_hdl_ref__st() ||
                mgu_timestamp_get() - node->last_access_ts__st() < idle_ms)
                continue;
            auto handles = node->release_hdl__st();
            node_lock.unlock();
            ++count;
        }
    }

    return outcome::success(count);
}


inline outcome::checked<sqlite3_sequence::count_t, mgpp::err>
    sqlite3_sequence::try_checkpoint_idle_files(mmint_t _idle_seconds)
{
    log(level_t::trace, mm_view(fmt::format("try_checkpoint_idle_files dir='{}'", dir_path())));
    if (_idle_seconds < 0) {
        _idle_seconds = max_idle_seconds_;
    }

    operation_guard guard(*this, false);
    if (!guard.acquired)
        return outcome::failure(mgpp::err{ MGEC__BUSY, "sequence is busy" });
    std::vector<node_file> files;
    auto ec = scan_files(files, true);
    if (ec)
        return outcome::failure(mgpp::into_err(ec));

    count_t count = 0;
    for (const auto& file : files) {
        auto last_write = ghc::filesystem::last_write_time(file.path, ec);
        if (ec)
            continue;
        auto age = std::chrono::system_clock::now() - last_write;
        if (std::chrono::duration_cast<std::chrono::seconds>(age).count() < _idle_seconds)
            continue;

        auto node = find_node(file.index, file.node);
        if (!node)
            continue;
        std::unique_lock<std::mutex> node_lock(node->mtx_);
        if (node->has_hdl_ref__st())
            continue;
        node_lock.unlock();

        auto result = get_rw_hdl(file.index, file.node, false);
        if (!result || !result.value())
            continue;
        auto rc = sqlite3_wal_checkpoint_v2(result.value()->native(), "main",
            SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
        if (rc == SQLITE_OK)
            ++count;
        else if (rc != SQLITE_BUSY && rc != SQLITE_LOCKED)
            return outcome::failure(mgpp::err{ MGEC__ERR, sqlite3_errstr(rc) });
    }
    return outcome::success(count);
}

inline mgpp::err sqlite3_sequence::global_init()
{
    if (sqlite3_threadsafe() == 0) {
        return mgpp::err{ MGEC__ERR, "sqlite3 is not threadsafe" };
    }

#if MG_OS__WIN_AVAIL
    std::error_code ecode;
    const auto temp = ghc::filesystem::temp_directory_path(ecode);
    if (!ecode)
        ghc::filesystem::create_directories(temp / "sqlite3_sequence_temp", ecode);
    if (ecode)
        return mgpp::into_err(ecode);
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
    if (!data)
        return;
    auto node = data->node_info_.lock();
    auto state = data->close_state_;
    {
        // Serialize the last close with registering a pending action.
        std::unique_lock<std::mutex> node_lock;
        if (node)
            node_lock = std::unique_lock<std::mutex>(node->mtx_);
        std::lock_guard<std::mutex> lock(state->mtx_);
        if (--state->live_hdl_count_ != 0 ||
            (state->pending_status_ == dbfile_status_t::ok && state->copies_.empty()))
            return;
    }
    auto seq = data->seq_.lock();
    finish_pending(seq.get(), node, state);
}

inline std::error_code sqlite3_sequence::finish_pending(sqlite3_sequence* seq,
    const __node_info_sptr& node, const std::shared_ptr<__node_close_state>& state)
{
    std::unique_lock<std::mutex> lock(state->mtx_);
    if (state->running_ || state->live_hdl_count_)
        return std::make_error_code(std::errc::device_or_resource_busy);
    auto action = state->pending_status_;
    if (action == dbfile_status_t::ok && state->copies_.empty())
        return {};
    state->running_ = true;
    auto source = state->pending_filepath_;
    auto src = mm_to<memepp::native_string>(source);
    auto target = state->move_to_;
    std::vector<target_ptr> copies;
    copies.swap(state->copies_);
    lock.unlock();

    auto ec = check_interrupted(src);
    if (!ec && action == dbfile_status_t::wait_for_move) {
        rename_locked(src, target->path, overwrite_policy_t::reject_existing, ec);
        if (!ec)
            target->remove_marker = true;
    }
    else if (!ec && action == dbfile_status_t::wait_for_remove)
        remove_locked(src, ec);
    else if (!ec) {
        for (const auto& dst : copies) {
            std::error_code copy_ec;
            copy_locked(src, dst->path, copy_ec);
            if (!copy_ec)
                dst->remove_marker = true;
            if (copy_ec && seq)
                seq->log(level_t::error, mm_view(fmt::format(
                    "deferred copy failed from '{}' to '{}': {}", source, dst->path.string(), copy_ec.message())));
            if (!ec)
                ec = copy_ec;
        }
    }

    // A failed move still owns the source. Keep the node busy until the
    // caller retries the same destination. Never open a new, empty database.
    bool retry = ec && action == dbfile_status_t::wait_for_move;
    bool retire = !ec && action != dbfile_status_t::ok;
    if (ec && seq && action != dbfile_status_t::ok)
        seq->log(level_t::error, mm_view(fmt::format("deferred {} failed for '{}': {}",
            retry ? "move" : "removal", source, ec.message())));
    if (retire && node)
        forget_node(node);
    std::unique_lock<std::mutex> node_lock;
    if (node)
        node_lock = std::unique_lock<std::mutex>(node->mtx_);
    lock.lock();
    state->running_ = false;
    if (!retry) {
        state->pending_status_ = dbfile_status_t::ok;
        state->pending_filepath_ = memepp::string{};
        state->move_to_.reset();
        state->pending_source_.reset();
        if (node && !retire) {
            node->dbfile_status_ = dbfile_status_t::ok;
            node->hdl_status_ = hdl_status_t::ok;
        }
    }
    return ec;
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
    file_lease source;
    transfer_target destination;
    _ec = source.acquire(_from);
    if (!_ec)
        _ec = check_interrupted(_from);
    if (!_ec)
        _ec = destination.reserve(_from, _to, false);
    if (!_ec)
        copy_locked(_from, _to, _ec);
    if (!_ec)
        destination.remove_marker = true;
}

inline void sqlite3_sequence::copy_locked(
    const ghc::filesystem::path& _from, const ghc::filesystem::path& _to, std::error_code& _ec)
{
    _ec = check_source(_from);
    if (!_ec)
        _ec = check_destination(_to);
    if (_ec)
        return;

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
    file_lease source;
    _ec = source.acquire(_from);
    if (!_ec)
        _ec = check_interrupted(_from);
    if (_ec)
        return;
    transfer_target destination;
    _ec = destination.reserve(_from, _to, true, _policy == overwrite_policy_t::backup_and_replace);
    if (!_ec)
        rename_locked(_from, _to, _policy, _ec);
    if (!_ec)
        destination.remove_marker = true;
}

inline void sqlite3_sequence::rename_locked(
    const ghc::filesystem::path& _from, const ghc::filesystem::path& _to,
    overwrite_policy_t _policy, std::error_code& _ec)
{
    _ec = check_source(_from);
    if (!_ec && _policy == overwrite_policy_t::reject_existing)
        _ec = check_destination(_to);
    if (!_ec && _policy == overwrite_policy_t::backup_and_replace)
        _ec = check_source(_to);
    if (_ec)
        return;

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
        if (_policy != overwrite_policy_t::backup_and_replace ||
            !ghc::filesystem::is_regular_file(ghc::filesystem::symlink_status(*dst, _ec)))
        {
            if (!_ec)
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
            if (ghc::filesystem::exists(backup, backup_exists_ec) || backup_exists_ec)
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
    file_lease source;
    _ec = source.acquire(_path);
    if (!_ec)
        _ec = check_interrupted(_path);
    return !_ec && remove_locked(_path, _ec);
}

inline bool sqlite3_sequence::remove_locked(const ghc::filesystem::path& _path, std::error_code& _ec)
{
    _ec = check_source(_path);
    if (_ec)
        return false;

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
        if (ghc::filesystem::exists(quarantined_path, _ec) || _ec) {
            if (!_ec)
                _ec = std::make_error_code(std::errc::file_exists);
            return false;
        }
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
