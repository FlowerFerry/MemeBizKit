
#ifndef MMBKPP_APP_TEXT_FILE_MONITOR_HPP_INCLUDED
#define MMBKPP_APP_TEXT_FILE_MONITOR_HPP_INCLUDED

#include <memory>
#include <functional>
#include <mutex>
#include <thread>

#include <memepp/string.hpp>
#include <memepp/string_view.hpp>
#include <memepp/hash/std_hash.hpp>
#include <memepp/convert/std/string.hpp>
#include <memepp/convert/common.hpp>
#include <mmbkpp/wrap/uvw/loop.h>
#include <mmbkpp/wrap/uvw/async.h>
#include <mmbkpp/wrap/uvw/fs.h>
#include <mmbkpp/wrap/uvw/fs_event.h>
#include <mmbkpp/wrap/uvw/uv_type.h>
#include <ghc/filesystem.hpp>

namespace mmbkpp::app {

    //! @brief Watches a text file and parses it again whenever it changes.
    //!
    //! Lifecycle / threading contract:
    //!
    //! start() / stop():
    //! - The monitor must be stopped before it is destroyed; the destructor does
    //!   not stop it.
    //! - Internal loop (start() with no argument): start() creates a worker
    //!   thread that runs the loop. stop() posts the stop event and joins the
    //!   thread, so it blocks until the handles are closed and the thread has
    //!   exited.
    //! - External loop (start(uv_loop_t*)): the host owns the loop. stop() only
    //!   posts the stop event and returns immediately; a return value of 0 does
    //!   NOT mean the handles are already closed.
    //!
    //! External-loop shutdown:
    //! - After stop() returns, let the host loop run once (or until the stop
    //!   event is processed) so __on_stop() can close the handles. Only after
    //!   that iteration may the monitor be destroyed; destroying it earlier
    //!   leaves callbacks in the loop that capture a dead object.
    //! - Do not call stop() from the loop thread and then block waiting for the
    //!   stop event: that waits for the thread that is running stop().
    //! - start() after an external stop reuses the same loop; pass the same
    //!   uv_loop_t* again. Starting with a different loop, or with the internal
    //!   flavour, returns -1 until the monitor is destroyed.
    template<typename _Object>
    struct txtfile_monitor
    {
        using object_t   = _Object;
        using change_cb  = std::function<void(const std::shared_ptr<object_t>&)>;
        using parse_cb   = 
            std::function<int(const memepp::string_view&, std::shared_ptr<object_t>&)>;
        using default_cb = std::function<memepp::string()>;

        txtfile_monitor();
        txtfile_monitor(const txtfile_monitor&) = delete;
        txtfile_monitor& operator=(const txtfile_monitor&) = delete;

        ~txtfile_monitor();

        void set_filepath(const memepp::string& _filepath);
        void set_change_callback(const memepp::string_view& _key, const change_cb& _cb);
        void set_parse_callback(const parse_cb& _cb);
        void set_default_callback(const default_cb& _cb);

        int start(uv_loop_t* _loop);
        int start();
        int stop ();

    private:
        void __on_file_changed(const memepp::string_view& _data);
        void __on_filepath_changed();
        void __on_stop(uvw::AsyncHandle& _handle);
        void __on_fs_event(const uvw::FsEventEvent& _event, uvw::FsEventHandle& _handle);
        
        void __check_exist_and_create(const memepp::string_view& _filepath);
        void __read_file_once();

        std::mutex mutex_;
        std::thread thread_;
        std::shared_ptr<uvw::Loop> loop_;
        bool internal_loop_;
        bool external_stopped_;
        uint32_t max_file_size_;
        memepp::string filepath_;
        std::shared_ptr<object_t>  curr_object_;
        std::unordered_map<memepp::string_view, std::shared_ptr<change_cb>> change_callbacks_;
        std::shared_ptr<parse_cb>  parse_callback_;
        std::shared_ptr<default_cb> default_callback_;
		std::shared_ptr<uvw::AsyncHandle> async_stop_;
		std::shared_ptr<uvw::FileReq> file_;
		std::shared_ptr<uvw::FsEventHandle> fs_ev_;
    };

    template<typename _Object>
    txtfile_monitor<_Object>::txtfile_monitor():
        internal_loop_(false),
        external_stopped_(false),
        max_file_size_(1024 * 1024 * 10)
    {
    }

    template<typename _Object>
    txtfile_monitor<_Object>::~txtfile_monitor()
    {
    }

    template<typename _Object>
    void txtfile_monitor<_Object>::set_filepath(const memepp::string& _filepath)
    {
        std::unique_lock<std::mutex> locker(mutex_);
        if (filepath_ == _filepath)
            return;
        filepath_ = _filepath;
        locker.unlock();
        __on_filepath_changed();
    }

    template<typename _Object>
    void txtfile_monitor<_Object>::set_change_callback(const memepp::string_view& _key, const change_cb& _cb)
    {
        std::unique_lock<std::mutex> locker(mutex_);
        change_callbacks_[_key.to_string()] = std::make_shared<change_cb>(_cb);
    }

    template<typename _Object>
    void txtfile_monitor<_Object>::set_parse_callback(const parse_cb& _cb)
    {
        std::unique_lock<std::mutex> locker(mutex_);
        parse_callback_ = std::make_shared<parse_cb>(_cb);
    }

    template<typename _Object>
    void txtfile_monitor<_Object>::set_default_callback(const default_cb& _cb)
    {
        std::unique_lock<std::mutex> locker(mutex_);
        default_callback_ = std::make_shared<default_cb>(_cb);
    }

    template<typename _Object>
    int txtfile_monitor<_Object>::start(uv_loop_t* _loop)
    {
        std::unique_lock<std::mutex> locker(mutex_);
        if (filepath_.empty())
            return -1;

        auto filepath = filepath_;
        auto path = mm_to<std::string>(filepath);

        // Validate the path before creating the loop or any handle, so a bad
        // configuration never leaves a half-initialised monitor behind.
        if (ghc::filesystem::is_directory(path))
            return -1;

        bool reuse_loop = false;
        if (loop_ != nullptr) {
            if (!external_stopped_)
                return -1;

            // An external loop stopped by __on_stop keeps its wrapper so it
            // can be reused here; destroying the wrapper would close the host
            // loop. The caller must pass the same loop again.
            if (_loop == nullptr || _loop != loop_->raw())
                return -1;

            external_stopped_ = false;
            reuse_loop = true;
        }

        if (!reuse_loop) {
            if (_loop == nullptr) {
                loop_ = uvw::loop::create();
                internal_loop_ = true;
            }
            else {
                loop_ = uvw::loop::create(_loop);
                internal_loop_ = false;
            }
        }
        locker.unlock();

        try {
            __check_exist_and_create(filepath);

            async_stop_ = loop_->resource<uvw::AsyncHandle>();
            async_stop_->on<uvw::AsyncEvent>([this](const uvw::AsyncEvent&, uvw::AsyncHandle& _handle) 
            {
                __on_stop(_handle);
            });

            fs_ev_ = loop_->resource<uvw::FsEventHandle>();
            fs_ev_->on<uvw::FsEventEvent>([this](const uvw::FsEventEvent& _ev, uvw::FsEventHandle& _h) 
            {
                __on_fs_event(_ev, _h);
            });
            fs_ev_->on<uvw::ErrorEvent>([this](const uvw::ErrorEvent& _ev, uvw::FsEventHandle&) 
            {
            });

#ifdef MMBKPP_WRAP_UVW_3_0_DISABLED
            fs_ev_->start(path, uvw::FsEventHandle::Event::STAT);
#else
            fs_ev_->start(path, uvw::fs_event_handle::event_flags::STAT);
#endif

            locker.lock();
            if (internal_loop_) {
                thread_ = std::thread([this]() 
                {
                    loop_->run();
                });
            }
            
            __read_file_once();
        }
        catch (...) {
            // Any failure after the loop was created must restore the initial
            // state so the monitor can be started again.
            if (locker.owns_lock())
                locker.unlock();

            if (thread_.joinable()) {
                if (async_stop_ != nullptr)
                    async_stop_->send();
                thread_.join();
            }

            std::lock_guard<std::mutex> guard(mutex_);
            if (fs_ev_ != nullptr) {
                fs_ev_->stop();
                fs_ev_->close();
                fs_ev_.reset();
            }
            if (file_ != nullptr) {
                file_->close();
                file_.reset();
            }
            if (async_stop_ != nullptr) {
                async_stop_->close();
                async_stop_.reset();
            }
            loop_ = nullptr;
            internal_loop_ = false;
            return -1;
        }

        return 0;
    }

    template<typename _Object>
    int txtfile_monitor<_Object>::start()
    {
        return start(nullptr);
    }

    template<typename _Object>
    int txtfile_monitor<_Object>::stop()
    {
        std::unique_lock<std::mutex> locker(mutex_);
        if (loop_ == nullptr)
            return -1;

        if (async_stop_ != nullptr) {
            async_stop_->send();
        }

        if (internal_loop_) {
            locker.unlock();
            // A failed start() may leave internal_loop_ set without a running
            // thread; only join a thread that was actually started.
            if (thread_.joinable())
                thread_.join();
            locker.lock();
            loop_ = nullptr;
            internal_loop_ = false;
        }
        // External loop: __on_stop runs on the loop thread, closes the handles
        // and clears loop_ there. Clearing loop_ here would make __on_stop
        // return early and leave the handles registered on the host loop.
        return 0;
    }

    template<typename _Object>
    void txtfile_monitor<_Object>::__on_file_changed(const memepp::string_view& _data)
    {
        std::unique_lock<std::mutex> locker(mutex_);
        if (parse_callback_ == nullptr)
            return;
        auto parse_cb = parse_callback_;
        locker.unlock();
        auto object = std::make_shared<object_t>();
        if (!(*parse_cb)(_data, object))
            return;
        locker.lock();
        curr_object_ = object;
        auto change_callbacks = change_callbacks_;
        locker.unlock();
        for (auto& it : change_callbacks) {
            if (it.second == nullptr)
                continue;
            (*it.second)(object);
        }
    }
    
    template<typename _Object>
    void txtfile_monitor<_Object>::__on_filepath_changed()
    {
        
    }

    template<typename _Object>
    void txtfile_monitor<_Object>::__on_stop(uvw::AsyncHandle& _handle)
    {
        std::lock_guard<std::mutex> locker(mutex_);
        if (loop_ == nullptr)
            return;

        if (fs_ev_ != nullptr) {
            fs_ev_->stop();
            fs_ev_->close();
            fs_ev_.reset();
        }

        if (file_ != nullptr) {
            file_->close();
            file_.reset();
        }

        if (async_stop_ != nullptr) {
            async_stop_->close();
            async_stop_.reset();
        }

        // The loop reference is released only after the handles were closed.
        // For an internal loop the owner thread is still inside run(); the
        // reference is dropped by stop() after join. For an external loop keep
        // the wrapper (destroying it inside the running loop would close the
        // host loop) and mark the stop as complete so start() can reuse it.
        if (!internal_loop_) {
            external_stopped_ = true;
        }
    }

    template<typename _Object>
    void txtfile_monitor<_Object>::__on_fs_event(const uvw::FsEventEvent& _event, uvw::FsEventHandle& _handle)
    {
        auto path = _handle.path();

#ifdef MMBKPP_WRAP_UVW_3_0_DISABLED
        if (_event.flags & uvw::Flags<uvw::FsEventHandle::Event>(uvw::FsEventHandle::Event::STAT))
        {
            if (file_) {
                return;
            }

            file_ = uvw_get_loop(_handle).resource<uvw::FileReq>();
            file_->on<uvw::ErrorEvent>([this](const uvw::ErrorEvent& _ev, uvw::FileReq&) 
            {
				file_->close();
				file_.reset();
            });

            file_->on< uvw::FsEvent<uvw::FileReq::Type::OPEN> >([this](const uvw::FsEvent<uvw::FileReq::Type::OPEN>&, uvw::FileReq& _handle) 
            {
				_handle.stat();
            });

            file_->on< uvw::FsEvent<uvw::FileReq::Type::FSTAT> >([this](const uvw::FsEvent<uvw::FileReq::Type::STAT>& _ev, uvw::FileReq& _handle) 
            {
                auto size = _ev.stat.st_size;
                if (size >= 0 && size < max_file_size_) {
                    _handle.read(0, (uint32_t)size);
                }
                else {
                    _handle.close();
                    file_.reset();
                }
            });

            file_->on< uvw::FsEvent<uvw::FileReq::Type::READ> >([this](const uvw::FsEvent<uvw::FileReq::Type::READ>& _ev, uvw::FileReq& _handle) 
            {
                auto data = mm_view(_ev.data.get(), _ev.size);
                __on_file_changed(data);

                _handle.close();
                file_.reset();
            });

			file_->open(path, uvw::FileReq::FileOpen::RDONLY, 0);
        }
#else
        if (_event.flags == uvw::fs_event_handle::watch::CHANGE)
        {
            if (file_) {
                return;
            }
            file_ = mmbkpp::uvw_get_loop(_handle).resource<uvw::FileReq>();
            file_->on< uvw::FsEvent >([this](const uvw::FsEvent& _ev, uvw::FileReq& _handle)
            {
                if (_ev.type == uvw::fs_req::fs_type::OPEN)
                {
                    _handle.stat();
                }
                else if (_ev.type == uvw::fs_req::fs_type::READ)
                {
                    auto data = mm_view(_ev.read.data.get(), _ev.result);
                    __on_file_changed(data);

                    _handle.close();
                }
                else if (_ev.type == uvw::fs_req::fs_type::FSTAT)
                {
                    auto size = _ev.stat.st_size;
                    if (size >= 0 && size < max_file_size_) {
                        _handle.read(0, (uint32_t)size);
                    }
                    else {
                        _handle.close();
                    }
                }
                else if (_ev.type == uvw::fs_req::fs_type::CLOSE)
                {
                    file_.reset();
                }
            });

            file_->on<uvw::ErrorEvent>([this](const uvw::ErrorEvent& _err, uvw::FileReq& _handle)
            {
                _handle.close();
            });
            
            file_->open(path, uvw::file_req::file_open_flags::RDONLY, 0);
        }
#endif
    }

    template<typename _Object>
    void txtfile_monitor<_Object>::__check_exist_and_create(const memepp::string_view& _filepath)
    {
        auto filepath = mm_to<std::string>(_filepath);
        if (!ghc::filesystem::exists(filepath)) {
            std::unique_lock<std::mutex> locker(mutex_);
            auto default_cb = default_callback_;
            locker.unlock();
            if (default_cb != nullptr) {
                auto default_str = (*default_cb)();
                std::ofstream ofs(filepath);
                ofs << default_str.data();
                ofs.close();
            }
        }
    }

    template<typename _Object>
    void txtfile_monitor<_Object>::__read_file_once()
    {
        // TODO
    }

};

#endif // !MMBKPP_APP_TEXT_FILE_MONITOR_HPP_INCLUDED
