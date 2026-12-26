
#ifndef MMBKPP_STRG_SQLITE3_HDL_HPP_INCLUDED
#define MMBKPP_STRG_SQLITE3_HDL_HPP_INCLUDED

#include <sqlite3.h>
#include <mego/predef/symbol/likely.h>
#include <mego/err/sqlite3_convert.h>

#include <megopp/err/err.hpp>
#include <megopp/err/convert/std/error_code.h>
#include <megopp/util/scope_cleanup.h>
#include <outcome/result.hpp>

#include <thread>
#include <chrono>
#include <type_traits>
#include <functional>
#include <utility>

namespace outcome = OUTCOME_V2_NAMESPACE;

#include <memory>
#include <new>
#include <cstring>

namespace mmbkpp { namespace strg {

struct sqlite3_hdl
{
    typedef void(*close_cb_t)(const std::shared_ptr<void>&);
    typedef void(*preclose_cb_t)(sqlite3_hdl*, const std::shared_ptr<void>&);

    sqlite3_hdl() = delete;
    sqlite3_hdl(const sqlite3_hdl&) = delete;
    sqlite3_hdl(sqlite3_hdl&& _other) noexcept
        : hdl_(_other.hdl_)
        , on_close_(_other.on_close_)
        , on_preclose_(_other.on_preclose_)
        , userdata_(std::move(_other.userdata_))
        , owner_close_(std::move(_other.owner_close_))
    {
        _other.hdl_ = nullptr;
        _other.on_close_ = nullptr;
        _other.owner_close_ = nullptr;
        _other.on_preclose_ = nullptr;
        _other.userdata_.reset();
    }
    sqlite3_hdl& operator=(const sqlite3_hdl&) = delete;
    // Move assignment swaps the two objects' state: the destination takes the
    // source's handle, and the source ends up owning whatever the destination
    // used to hold, which the source's destructor then releases. A handle keeps
    // exactly one owner either way, but a moved-from object is NOT an empty
    // shell: its native() stays non-null until that object is destroyed.
    sqlite3_hdl& operator=(sqlite3_hdl&& _other) noexcept
    {
        std::swap(hdl_, _other.hdl_);
        std::swap(on_close_, _other.on_close_);
        std::swap(on_preclose_, _other.on_preclose_);
        userdata_.swap(_other.userdata_);
        owner_close_.swap(_other.owner_close_);
        return *this;
    }

    ~sqlite3_hdl() noexcept
    {
        if (on_preclose_)
        {
            try {
                on_preclose_(this, userdata_);
            }
            catch (...) {
            }
        }

        close_events events{std::move(owner_close_), on_close_, std::move(userdata_)};
        if (hdl_ && ::sqlite3_close(hdl_) == SQLITE_BUSY) {
            // The native files can outlive the wrapper. Hand callbacks to
            // SQLite until its last statement, BLOB or backup finishes.
            if (events.owner || events.user)
                defer_close(hdl_, std::move(events));
            ::sqlite3_close_v2(hdl_);
            return;
        }
        events.notify();
    }

    inline std::shared_ptr<void> userdata() const noexcept
    {
        return userdata_;
    }

    inline void set_userdata(const std::shared_ptr<void>& userdata) noexcept
    {
        userdata_ = userdata;
    }

    inline void set_close_cb(close_cb_t cb) noexcept
    {
        on_close_ = cb;
    }

    inline void set_preclose_cb(preclose_cb_t cb) noexcept
    {
        on_preclose_ = cb;
    }

    template<typename _Fn>
    mgpp::err do_read(const char* _sql, _Fn&& _fn);
    template<typename _Fn>
    mgpp::err do_read_wait_for(const char* _sql, const std::chrono::milliseconds& _ms, _Fn&& _fn);

    mgpp::err do_write(const char* _sql);
    mgpp::err do_write_wait_for(
        const char* _sql, const std::chrono::milliseconds& _ms);

    template<typename _Fn>
    mgpp::err do_writes(_Fn&& _fn);
    template<typename _Fn>
    mgpp::err do_writes_wait_for(const std::chrono::milliseconds& _ms, _Fn&& _fn);
    
    inline constexpr ::sqlite3* native() const noexcept { return hdl_; }

    inline static std::unique_ptr<sqlite3_hdl> take(::sqlite3* hdl) noexcept
    {
        return std::unique_ptr<sqlite3_hdl>(new sqlite3_hdl(hdl));
    }

    inline static std::shared_ptr<sqlite3_hdl> take_to_shared(::sqlite3* hdl) noexcept
    {
        return std::shared_ptr<sqlite3_hdl>(new sqlite3_hdl(hdl));
    }

    static outcome::checked<std::unique_ptr<sqlite3_hdl>, mgpp::err> 
        open(const char* filename, int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, int busy_timeout = 5000);
    static outcome::checked<std::shared_ptr<sqlite3_hdl>, mgpp::err> 
        open_to_shared(const char* filename, int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, int busy_timeout = 5000);

private:
    friend struct sqlite3_sequence;
    // Keep sequence bookkeeping independent of the public callback/userdata.
    struct close_events
    {
        std::function<void()> owner;
        close_cb_t user;
        std::shared_ptr<void> data;
        void notify() noexcept
        {
            try { if (owner) owner(); } catch (...) {}
            try { if (user) user(data); } catch (...) {}
        }
    };

    static void defer_close(::sqlite3* db, close_events events) noexcept
    {
        // The bundled SQLite releases collations after closing the B-trees,
        // even on a zombie connection. Only register this private collation
        // on SQLITE_BUSY, just before close_v2, never during normal queries.
        auto* pending = new (std::nothrow) close_events(std::move(events));
        if (!pending)
            return;
        char name[64];
        sqlite3_snprintf(sizeof(name), name, "mmbk_close_%p", static_cast<void*>(pending));
        int rc = sqlite3_create_collation_v2(db, name, SQLITE_UTF8, pending,
            [](void*, int n, const void* a, int m, const void* b) {
                int cmp = std::memcmp(a, b, n < m ? n : m);
                return cmp ? cmp : n - m;
            },
            [](void* p) {
                std::unique_ptr<close_events> callbacks(static_cast<close_events*>(p));
                callbacks->notify();
            });
        // SQLite does not own the argument on registration failure. Never
        // run a file operation before the native connection is closed.
        if (rc != SQLITE_OK)
            delete pending;
    }

    sqlite3_hdl(::sqlite3* _hdl) noexcept 
        : hdl_(_hdl) 
        , on_close_(nullptr)
        , on_preclose_(nullptr)
        , userdata_(nullptr)
    {}

    template<typename _Op>
    static mgpp::err __retry_loop(_Op&& _op, std::chrono::milliseconds _ms)
    {
        auto start = std::chrono::steady_clock::now();
        do {
            auto err = _op();
            if (err != mgpp::make_err_cond(MGEC__DATABASE_BUSY, mgpp::get_genrc_err_cat())) 
                return err;
            std::this_thread::yield();
        } while (std::chrono::steady_clock::now() - start < _ms);
        return mgpp::err{ MGEC__DATABASE_BUSY, "sqlite handle is busy" };
    }

    template <typename _Fn>
    struct __exec_ctx
    {
        __exec_ctx(_Fn&& _fn) noexcept
            : fn_(std::forward<_Fn>(_fn))
        {}

        static int exec_cb(void* ctx, int col_count, char** col_values, char** col_names)
        {
            auto p = static_cast<__exec_ctx*>(ctx);
            return p->fn_(col_count, col_values, col_names);
        }

        _Fn fn_;
    };

    ::sqlite3* hdl_;
    close_cb_t on_close_;
    preclose_cb_t on_preclose_;
    std::shared_ptr<void> userdata_;
    std::function<void()> owner_close_;
};
using sqlite3_hdl_uptr = std::unique_ptr<sqlite3_hdl>;
using sqlite3_hdl_sptr = std::shared_ptr<sqlite3_hdl>;
using sqlite3_hdl_wptr = std::weak_ptr<sqlite3_hdl>;

template <typename _Fn>
inline mgpp::err sqlite3_hdl::do_read(const char* _sql, _Fn && _fn)
{
    if (MEGO_SYMBOL__UNLIKELY(hdl_ == nullptr)) {
        return mgpp::err{ MGEC__ERR, "invalid sqlite handle" };
    }

    char* errmsg = nullptr;
    MEGOPP_UTIL__ON_SCOPE_CLEANUP([&] { ::sqlite3_free(errmsg); });
    __exec_ctx<_Fn> ctx(std::forward<_Fn>(_fn));
    int rc = ::sqlite3_exec(hdl_, _sql, &__exec_ctx<_Fn>::exec_cb, &ctx, &errmsg);
    if (MEGO_SYMBOL__UNLIKELY(rc != SQLITE_OK)) {
        return mgpp::err{ mgec__from_sqlite3_err(rc), errmsg ? errmsg : "unknown error" };
    }

    return mgpp::err::make_ok();
}

template<typename _Fn>
mgpp::err sqlite3_hdl::do_read_wait_for(
    const char* _sql, const std::chrono::milliseconds& _ms, _Fn&& _fn)
{
    return __retry_loop([&] { return do_read(_sql, std::forward<_Fn>(_fn)); }, _ms);
}

inline mgpp::err sqlite3_hdl::do_write(const char* _sql)
{
    if (MEGO_SYMBOL__UNLIKELY(hdl_ == nullptr)) {
        return mgpp::err{ MGEC__ERR, "invalid sqlite handle" };
    }

    if (sqlite3_db_readonly(hdl_, nullptr) == 1) {
        return mgpp::err{ MGEC__ERR, "sqlite handle is readonly" };
    }

    char* errmsg = nullptr;
    MEGOPP_UTIL__ON_SCOPE_CLEANUP([&] { ::sqlite3_free(errmsg); });
    int rc = ::sqlite3_exec(hdl_, _sql, nullptr, nullptr, &errmsg);
    if (MEGO_SYMBOL__UNLIKELY(rc != SQLITE_OK)) {
        return mgpp::err{ mgec__from_sqlite3_err(rc), errmsg ? errmsg : "unknown error" };
    }

    return mgpp::err::make_ok();
}

inline mgpp::err sqlite3_hdl::do_write_wait_for(
    const char* _sql, const std::chrono::milliseconds& _ms)
{
    return __retry_loop([&] { return do_write(_sql); }, _ms);
}

template <typename _Fn>
inline mgpp::err sqlite3_hdl::do_writes(_Fn && _fn)
{
    if (MEGO_SYMBOL__UNLIKELY(hdl_ == nullptr)) {
        return mgpp::err{ MGEC__ERR, "invalid sqlite handle" };
    }

    if (sqlite3_db_readonly(hdl_, nullptr) == 1) {
        return mgpp::err{ MGEC__ERR, "sqlite handle is readonly" };
    }

    char* errmsg = nullptr;
    MEGOPP_UTIL__ON_SCOPE_CLEANUP([&] { ::sqlite3_free(errmsg); });
    int rc = ::sqlite3_exec(hdl_, "BEGIN TRANSACTION", nullptr, nullptr, &errmsg);
    if (MEGO_SYMBOL__UNLIKELY(rc != SQLITE_OK)) {
        return mgpp::err{ mgec__from_sqlite3_err(rc), errmsg ? errmsg : "unknown error" };
    }
    auto cleanup = megopp::util::scope_cleanup__create(
        [&] { ::sqlite3_exec(hdl_, "ROLLBACK TRANSACTION", nullptr, nullptr, nullptr); });

    auto e = _fn(hdl_);
    if (MEGO_SYMBOL__UNLIKELY(e.ok() == false)) {
        return e;
    }

    rc = ::sqlite3_exec(hdl_, "COMMIT TRANSACTION", nullptr, nullptr, &errmsg);
    if (MEGO_SYMBOL__UNLIKELY(rc != SQLITE_OK)) {
        return mgpp::err{ mgec__from_sqlite3_err(rc), errmsg ? errmsg : "unknown error" };
    }

    cleanup.cancel();
    return mgpp::err::make_ok();
}

template<typename _Fn>
inline mgpp::err sqlite3_hdl::do_writes_wait_for(
    const std::chrono::milliseconds& _ms, _Fn&& _fn)
{
    return __retry_loop([&] { return do_writes(std::forward<_Fn>(_fn)); }, _ms);
}

inline outcome::checked<std::unique_ptr<sqlite3_hdl>, mgpp::err> 
    sqlite3_hdl::open(const char* _filename, int _flags, int _busy_timeout)
{
    ::sqlite3* hdl = nullptr;
    int rc = ::sqlite3_open_v2(_filename, &hdl, _flags, nullptr);
    if (MEGO_SYMBOL__LIKELY(rc == SQLITE_OK))
    {
        if (_busy_timeout > 0)
            ::sqlite3_busy_timeout(hdl, _busy_timeout);
        return outcome::success(take(hdl));
    }

    ::sqlite3_close(hdl);
    return outcome::failure(mgpp::err{ mgec__from_sqlite3_err(rc) });
}

inline outcome::checked<std::shared_ptr<sqlite3_hdl>, mgpp::err>
    sqlite3_hdl::open_to_shared(const char* _filename, int _flags, int _busy_timeout)
{    
    auto res = open(_filename, _flags, _busy_timeout);
    if (res) 
        return outcome::success(std::shared_ptr<sqlite3_hdl>(res.value().release()));
    return outcome::failure(res.error());
}

} } // namespace mmbkpp

#endif // !MMBKPP_STRG_SQLITE3_HDL_HPP_INCLUDED

