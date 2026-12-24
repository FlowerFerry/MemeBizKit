
#ifndef MMBKPP_APP_TEXT_FILE_HPP_INCLUDED
#define MMBKPP_APP_TEXT_FILE_HPP_INCLUDED

#include <mego/predef/os/linux.h>
#include <mego/predef/os/windows.h>

#ifndef MMBKPP_OPT__USE_STD_FILESYSTEM__ENABLED
#define MMBKPP_OPT__USE_STD_FILESYSTEM__ENABLED 0
#endif

#if MEGO_OS__WINDOWS__AVAILABLE
#   include <io.h>
#   include <process.h>
#   include <fcntl.h>
#   include <sys/stat.h>
#else
#   include <unistd.h>
#   include <fcntl.h>
#endif

#include "text_file_handler.hpp"
#include <megopp/util/scope_cleanup.h>
#include <megopp/err/err.hpp>
#include <memepp/string.hpp>
#include <memepp/convert/std/string.hpp>
#include <outcome/result.hpp>
#if !MMBKPP_OPT__USE_STD_FILESYSTEM__ENABLED
#include <ghc/filesystem.hpp>
#endif

#include <fstream>
#include <cerrno>
#include <cstring>
#include <string>
#include <atomic>
#include <chrono>
#include <thread>
#if MMBKPP_OPT__USE_STD_FILESYSTEM__ENABLED
#include <filesystem>
#endif

namespace outcome = OUTCOME_V2_NAMESPACE;

namespace mmbkpp::app {
    
#if MMBKPP_OPT__USE_STD_FILESYSTEM__ENABLED
    namespace __fs = std::filesystem;
#else
    namespace __fs = ghc::filesystem;
#endif

    namespace txtfile_detail {

        inline int open_exclusive(const __fs::path& _path)
        {
#if MEGO_OS__WINDOWS__AVAILABLE
            return ::_wopen(_path.native().c_str(),
                _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
            return ::open(_path.native().c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
#endif
        }

        inline bool write_all(int _fd, const char* _data, std::size_t _size)
        {
            while (_size > 0) {
#if MEGO_OS__WINDOWS__AVAILABLE
                const unsigned int chunk = _size > 0x40000000u
                    ? 0x40000000u : static_cast<unsigned int>(_size);
                const int n = ::_write(_fd, _data, chunk);
#else
                const ssize_t n = ::write(_fd, _data, _size);
#endif
                if (n < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    return false;
                }
                if (n == 0) {
                    return false;
                }
                _data += n;
                _size -= static_cast<std::size_t>(n);
            }
            return true;
        }

        inline bool sync_file(int _fd)
        {
#if MEGO_OS__WINDOWS__AVAILABLE
            return ::_commit(_fd) == 0;
#else
            return ::fsync(_fd) == 0;
#endif
        }

        inline bool close_file(int _fd)
        {
#if MEGO_OS__WINDOWS__AVAILABLE
            return ::_close(_fd) == 0;
#else
            return ::close(_fd) == 0;
#endif
        }

        inline void close_quiet(int _fd) noexcept
        {
#if MEGO_OS__WINDOWS__AVAILABLE
            ::_close(_fd);
#else
            ::close(_fd);
#endif
        }

        inline unsigned long long process_id() noexcept
        {
#if MEGO_OS__WINDOWS__AVAILABLE
            return static_cast<unsigned long long>(::_getpid());
#else
            return static_cast<unsigned long long>(::getpid());
#endif
        }

    } // namespace txtfile_detail

    template<typename _Object>
    class txtfile
    {
    public:
        using object_t = _Object;
        //using object_ptr_t = std::shared_ptr<object_t>;
        
        txtfile():
            utf8_bom_(true),
            auto_create_(true),
            max_file_size_(10 * 1024 * 1024)
        {}
        
        virtual ~txtfile()
        {}
        
        inline void set_path(const __fs::path& _path)
        {
            path_ = _path;
        }

        inline void set_utf8_bom_flag(bool _check)
        {
            utf8_bom_ = _check;
        }

        inline void set_auto_create_flag(bool _flag)
        {
            auto_create_ = _flag;
        }

        inline void set_max_file_size(mmint_t _size)
        {
            max_file_size_ = _size;
        }

        inline outcome::checked<object_t, mgpp::err> load();
        inline mgpp::err save(const object_t& _obj);

        inline static txtfile& instance()
        {
            static txtfile inst;
            return inst;
        }

    protected:
        __fs::path path_;
        bool utf8_bom_;
        bool auto_create_;
        mmint_t max_file_size_;
    };
    
    template<typename _Object>
    inline outcome::checked<typename txtfile<_Object>::object_t, mgpp::err> txtfile<_Object>::load()
    {
        if (path_.empty()) {
            return outcome::failure(mgpp::err{ MGEC__ERR });
        }

        auto make_open_failure = [this](const std::string& _reason)
            -> outcome::checked<object_t, mgpp::err>
        {
            std::string text = "failed to open text file '";
            text += path_.string();
            text += "': ";
            text += _reason;
            return outcome::failure(mgpp::err{ MGEC__ERR,
                memepp::string{ text.c_str(), static_cast<mmint_t>(text.size()) } });
        };

        std::error_code exists_ec;
        if (!__fs::exists(path_, exists_ec))
        {
            if (exists_ec)
                return make_open_failure(exists_ec.message());

            if (auto_create_) {
                auto obj = default_creator<_Object>::create();
                
                auto err = save(obj);
                if (err)
                    return outcome::failure(err);
                
                return obj;
            }
            else {
                return outcome::failure(mgpp::err{ MGEC__ERR });
            }
        }

        auto file_path = path_.native();
        errno = 0;
        std::ifstream ifs(file_path, std::ios::binary);
        if (!ifs.is_open()) {
            const int open_errno = errno;
            std::string reason = "cannot open file";
            if (open_errno != 0) {
                const char* sys_msg = std::strerror(open_errno);
                if (sys_msg != nullptr && sys_msg[0] != '\0')
                    reason = sys_msg;
            }
            return make_open_failure(reason);
        }

        ifs.seekg(0, std::ios::end);
        auto size = static_cast<std::size_t>(ifs.tellg());
        ifs.seekg(0, std::ios::beg);

        if (size > max_file_size_)
            return outcome::failure(mgpp::err{ MGEC__ERR });

        // BOM detection reads three bytes. A shorter file cannot start with a
        // BOM, and read() would leave failbit set, making the rewind below a
        // no-op and hiding the whole content from the deserializer.
        if (utf8_bom_ && size >= 3) {
            char bom[3] = { 0 };
            ifs.read(bom, 3);

            if (bom[0] != char(0xEF) || bom[1] != char(0xBB) || bom[2] != char(0xBF))
            {
                ifs.seekg(0, std::ios::beg);
            }
        }
        
        return deserializer<_Object>::deserialize(
            std::string{ std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>() });
    }
    
    template<typename _Object>
    inline mgpp::err txtfile<_Object>::save(const object_t& _obj)
    {
        // Serialize before touching the file: when this fails, the target has to
        // stay exactly as it was.
        auto res = serializer<_Object>::serialize(_obj);
        if (!res) {
            return res.error();
        }

        // Everything is written from one buffer: the optional BOM followed by
        // the serialized object.
        std::string payload;
        if (utf8_bom_) {
            payload.append("\xEF\xBB\xBF", 3);
        }
        payload += res.value();

        // Create a private temporary file next to the target. The name carries
        // this process id and a per-process counter, and the file is created
        // exclusively, so a pre-existing file is never reused and concurrent
        // saves never share the same temporary file.
        __fs::path tmp_file;
        int fd = -1;
        for (int attempt = 0; attempt < 64; ++attempt) {
            static std::atomic<unsigned long long> sequence{ 0 };
            const unsigned long long serial =
                sequence.fetch_add(1, std::memory_order_relaxed);

            std::string suffix = ".tmp.";
            suffix += std::to_string(txtfile_detail::process_id());
            suffix += ".";
            suffix += std::to_string(serial);

            tmp_file = path_;
            tmp_file += __fs::path(suffix);

            fd = txtfile_detail::open_exclusive(tmp_file);
            if (fd >= 0) {
                break;
            }
            if (errno != EEXIST) {
                return mgpp::err{ MGEC__ERR };
            }
        }
        if (fd < 0) {
            return mgpp::err{ MGEC__ERR };
        }

        // From here on every failure closes the descriptor (if it is still
        // open) and removes only the temporary file created above.
        bool fd_closed = false;
        bool published = false;
        MEGOPP_UTIL__ON_SCOPE_CLEANUP([&] {
            if (!fd_closed) {
                txtfile_detail::close_quiet(fd);
            }
            if (!published) {
                std::error_code ignored;
                __fs::remove(tmp_file, ignored);
            }
        });

        if (!txtfile_detail::write_all(fd, payload.data(), payload.size())) {
            return mgpp::err{ MGEC__ERR };
        }

        // The bytes have to be durable before the rename publishes them.
        if (!txtfile_detail::sync_file(fd)) {
            return mgpp::err{ MGEC__ERR };
        }

        const bool closed = txtfile_detail::close_file(fd);
        fd_closed = true;
        if (!closed) {
            return mgpp::err{ MGEC__ERR };
        }

        // rename() replaces an existing target; ghc/std::filesystem map it to
        // MoveFileExW(MOVEFILE_REPLACE_EXISTING) on Windows. Two saves replacing
        // the same target at the same time can make that call fail transiently
        // and may even leave the target missing, so retry while the temporary
        // file still holds the complete data.
        std::error_code ec;
        int rename_attempts = 0;
        for (;;) {
            ec.clear();
            __fs::rename(tmp_file, path_, ec);
            if (!ec) {
                break;
            }
#if MEGO_OS__WINDOWS__AVAILABLE
            const bool transient = ec.value() == 5    // ERROR_ACCESS_DENIED
                || ec.value() == 32                   // ERROR_SHARING_VIOLATION
                || ec.value() == 33;                  // ERROR_LOCK_VIOLATION
            if (transient && ++rename_attempts <= 20) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
#else
            (void)rename_attempts;
#endif
            return mgpp::err{ MGEC__ERR };
        }
        published = true;

#if MEGO_OS__LINUX__AVAILABLE
        // The rename lives in the parent directory, not in the file: fsync the
        // directory so the new name is durable as well. Best effort - the data
        // itself is already on disk, and failing here would only turn a saved
        // file into a reported error.
        auto dir_path = path_.parent_path().native();
        if (dir_path.empty()) {
            dir_path = ".";
        }

        auto dfd = open(dir_path.data(), O_RDONLY | O_DIRECTORY);
        if (dfd != -1) {
            fsync(dfd);
            close(dfd);
        }
#endif

        return mgpp::err{ };
    }
};

#endif // !MMBKPP_APP_TEXT_FILE_HPP_INCLUDED
