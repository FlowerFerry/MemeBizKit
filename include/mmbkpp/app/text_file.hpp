
#ifndef MMBKPP_APP_TEXT_FILE_HPP_INCLUDED
#define MMBKPP_APP_TEXT_FILE_HPP_INCLUDED

#include <mego/predef/os/linux.h>

#ifndef MMBKPP_OPT__USE_STD_FILESYSTEM__ENABLED
#define MMBKPP_OPT__USE_STD_FILESYSTEM__ENABLED 0
#endif

#if MEGO_OS__LINUX__AVAILABLE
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

        if (utf8_bom_) {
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

        // Write next to the target and rename over it, so a half-written file is
        // never visible under the target name.
        __fs::path tmp_file = path_;
        tmp_file += __fs::path(".tmp");
        auto tmp_path = tmp_file.native();

        std::ofstream ofs{ tmp_path, std::ios::trunc | std::ios::binary };
        if (!ofs.is_open()) {
            return mgpp::err{ MGEC__ERR };
        }

        if (utf8_bom_) {
            char bom[] = { char(0xEF), char(0xBB), char(0xBF), '\0'};
            ofs.write(bom, strlen(bom));
        }

        ofs.write(res.value().data(), res.value().size());
        if (!ofs.good()) {
            ofs.close();
            std::error_code ignored;
            __fs::remove(tmp_file, ignored);
            return mgpp::err{ MGEC__ERR };
        }

        ofs.close();

#if MEGO_OS__LINUX__AVAILABLE
        // The bytes have to be durable before the rename publishes them.
        auto fd = open(tmp_path.data(), O_RDONLY);
        if (fd == -1) {
            std::error_code ignored;
            __fs::remove(tmp_file, ignored);
            return mgpp::err{ MGEC__ERR };
        }
        MEGOPP_UTIL__ON_SCOPE_CLEANUP([&fd] { close(fd); });

        fsync(fd);
#endif

        // rename() replaces an existing target; ghc/std::filesystem map it to
        // MoveFileExW(MOVEFILE_REPLACE_EXISTING) on Windows.
        std::error_code ec;
        __fs::rename(tmp_file, path_, ec);
        if (ec) {
            std::error_code ignored;
            __fs::remove(tmp_file, ignored);
            return mgpp::err{ MGEC__ERR };
        }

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
