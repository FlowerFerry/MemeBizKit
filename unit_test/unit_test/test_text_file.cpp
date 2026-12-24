#include <catch2/catch.hpp>

// outcome 命名空间别名，与 text_file.hpp 内部一致
#include <outcome/result.hpp>
namespace outcome = OUTCOME_V2_NAMESPACE;

#include <megopp/err/err.h>
#include <mego/err/ec.h>
#include <mmbkpp/app/text_file.hpp>

#include <ghc/filesystem.hpp>
#include <cstdio>
#include <system_error>
#include <fstream>
#include <string>
#include <atomic>
#include <thread>
#include <chrono>
#include <iterator>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#   ifndef NOMINMAX
#       define NOMINMAX
#   endif
#   ifndef WIN32_LEAN_AND_MEAN
#       define WIN32_LEAN_AND_MEAN
#   endif
#   include <windows.h>
#else
#   include <sys/stat.h>
#   include <sys/types.h>
#   include <sys/socket.h>
#   include <sys/un.h>
#   include <unistd.h>
#endif

// ---------------------------------------------------------------------------
// 测试用文档类型
// ---------------------------------------------------------------------------
struct TextFileDoc
{
    std::string value;
};

// ---------------------------------------------------------------------------
// 策略模板特化（放在 mmbkpp::app 命名空间中）
// ---------------------------------------------------------------------------
namespace mmbkpp::app {

template<>
struct serializer<TextFileDoc>
{
    static inline outcome::checked<std::string, mgpp::err>
    serialize(const TextFileDoc& obj)
    {
        return outcome::success(std::string("value=") + obj.value);
    }
};

template<>
struct deserializer<TextFileDoc>
{
    static inline outcome::checked<TextFileDoc, mgpp::err>
    deserialize(const std::string& str)
    {
        const std::string prefix = "value=";
        if (str.substr(0, prefix.size()) == prefix)
            return outcome::success(TextFileDoc{ str.substr(prefix.size()) });
        return outcome::failure(mgpp::err{ MGEC__ERR });
    }
};

template<>
struct default_creator<TextFileDoc>
{
    static inline TextFileDoc create()
    {
        return TextFileDoc{ "default" };
    }
};

} // namespace mmbkpp::app

// ---------------------------------------------------------------------------
// A document whose serializer always fails, to drive the save error path
// ---------------------------------------------------------------------------
struct FailingDoc
{
};

namespace mmbkpp::app {

template<>
struct serializer<FailingDoc>
{
    static inline outcome::checked<std::string, mgpp::err>
    serialize(const FailingDoc&)
    {
        return outcome::failure(mgpp::err{ MGEC__ERR });
    }
};

template<>
struct deserializer<FailingDoc>
{
    static inline outcome::checked<FailingDoc, mgpp::err>
    deserialize(const std::string&)
    {
        return outcome::failure(mgpp::err{ MGEC__ERR });
    }
};

template<>
struct default_creator<FailingDoc>
{
    static inline FailingDoc create()
    {
        return FailingDoc{};
    }
};

} // namespace mmbkpp::app

// ---------------------------------------------------------------------------
// A document that serializes to an empty string, which is a valid result
// ---------------------------------------------------------------------------
struct EmptyDoc
{
};

namespace mmbkpp::app {

template<>
struct serializer<EmptyDoc>
{
    static inline outcome::checked<std::string, mgpp::err>
    serialize(const EmptyDoc&)
    {
        return outcome::success(std::string{});
    }
};

template<>
struct deserializer<EmptyDoc>
{
    static inline outcome::checked<EmptyDoc, mgpp::err>
    deserialize(const std::string&)
    {
        return outcome::success(EmptyDoc{});
    }
};

template<>
struct default_creator<EmptyDoc>
{
    static inline EmptyDoc create()
    {
        return EmptyDoc{};
    }
};

} // namespace mmbkpp::app

// ---------------------------------------------------------------------------
// A document whose serialized form is the raw bytes, so tests can put
// arbitrarily short content (0, 1, 2 bytes) under load()
// ---------------------------------------------------------------------------
struct RawTextDoc
{
    std::string raw;
};

namespace mmbkpp::app {

template<>
struct serializer<RawTextDoc>
{
    static inline outcome::checked<std::string, mgpp::err>
    serialize(const RawTextDoc& obj)
    {
        return outcome::success(obj.raw);
    }
};

template<>
struct deserializer<RawTextDoc>
{
    static inline outcome::checked<RawTextDoc, mgpp::err>
    deserialize(const std::string& str)
    {
        return outcome::success(RawTextDoc{ str });
    }
};

template<>
struct default_creator<RawTextDoc>
{
    static inline RawTextDoc create()
    {
        return RawTextDoc{ "default" };
    }
};

} // namespace mmbkpp::app

static std::string read_whole_file(const ghc::filesystem::path& _path)
{
    std::ifstream ifs(_path.native(), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(ifs),
                       std::istreambuf_iterator<char>());
}

static ghc::filesystem::path tmp_sibling(const ghc::filesystem::path& _path)
{
    ghc::filesystem::path tmp = _path;
    tmp += ghc::filesystem::path(".tmp");
    return tmp;
}

// ---------------------------------------------------------------------------
// RAII 临时目录辅助
// ---------------------------------------------------------------------------
struct TempDir
{
    ghc::filesystem::path path;

    TempDir()
    {
        auto ts = std::chrono::high_resolution_clock::now().time_since_epoch().count();
        path     = ghc::filesystem::temp_directory_path()
                   / ("mmbkpp_txtfile_" + std::to_string(ts));
        ghc::filesystem::create_directories(path);
    }

    ~TempDir()
    {
        // remove_all() throws on the first filesystem error, and a throw that
        // leaves a destructor ends in std::terminate(). A leftover temp dir is
        // not worth killing the whole test binary over.
        std::error_code ec;
        ghc::filesystem::remove_all(path, ec);
        if (ec) {
            std::fprintf(stderr, "[TempDir] cleanup failed for '%s': %s\n",
                         path.string().c_str(), ec.message().c_str());
        }
    }
};

// ---------------------------------------------------------------------------
// 测试用例
// ---------------------------------------------------------------------------

TEST_CASE("txtfile - 路径为空时 load 返回失败", "[txtfile]")
{
    mmbkpp::app::txtfile<TextFileDoc> f;
    auto result = f.load();
    REQUIRE(result.has_error());
}

TEST_CASE("txtfile - auto_create=true 且文件不存在时创建默认文件并返回默认值", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "default_test.txt";

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_auto_create_flag(true);
    f.set_utf8_bom_flag(false);

    REQUIRE_FALSE(ghc::filesystem::exists(filepath));

    auto result = f.load();
    REQUIRE(result.has_value());
    REQUIRE(result.value().value == "default");
    REQUIRE(ghc::filesystem::exists(filepath)); // 文件被创建
}

TEST_CASE("txtfile - auto_create=false 且文件不存在时返回失败", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "no_create.txt";

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_auto_create_flag(false);
    f.set_utf8_bom_flag(false);

    auto result = f.load();
    REQUIRE(result.has_error());
}

TEST_CASE("txtfile - save 后 load 值完整往返", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "roundtrip.txt";

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(false);

    TextFileDoc original{ "hello_world" };
    auto save_err = f.save(original);
    REQUIRE(save_err.ok());

    auto loaded = f.load();
    REQUIRE(loaded.has_value());
    REQUIRE(loaded.value().value == "hello_world");
}

TEST_CASE("txtfile - 写入 UTF-8 BOM 后再 load 能正确跳过 BOM", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "bom_test.txt";

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(true);

    TextFileDoc doc{ "bom_value" };
    REQUIRE(f.save(doc).ok());

    // 验证文件头部包含 BOM
    {
        std::ifstream ifs(filepath.native(), std::ios::binary);
        char bom[3] = {};
        ifs.read(bom, 3);
        REQUIRE(static_cast<unsigned char>(bom[0]) == 0xEF);
        REQUIRE(static_cast<unsigned char>(bom[1]) == 0xBB);
        REQUIRE(static_cast<unsigned char>(bom[2]) == 0xBF);
    }

    // load 时 BOM 被跳过，解析正确
    auto loaded = f.load();
    REQUIRE(loaded.has_value());
    REQUIRE(loaded.value().value == "bom_value");
}

TEST_CASE("txtfile - 文件大小超过 max_file_size 时 load 返回失败", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "toobig.txt";

    // 先写一个合法文件
    {
        std::ofstream ofs(filepath.native());
        ofs << "value=x";
    }

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_auto_create_flag(false);
    f.set_utf8_bom_flag(false);
    f.set_max_file_size(3); // 比 "value=x" (7字节) 小

    auto result = f.load();
    REQUIRE(result.has_error());
}

TEST_CASE("txtfile - save keeps the target when serialization fails", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "keep.txt";

    const std::string original = "value=original-content";
    {
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs.write(original.data(), original.size());
    }
    REQUIRE(read_whole_file(filepath) == original);

    mmbkpp::app::txtfile<FailingDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(false);

    REQUIRE(!f.save(FailingDoc{}).ok());

    // The target has to be byte for byte what it was before the call: the
    // serializer runs before the file is touched.
    REQUIRE(read_whole_file(filepath) == original);
    REQUIRE(!ghc::filesystem::exists(tmp_sibling(filepath)));
}

TEST_CASE("txtfile - save leaves no temporary file behind", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "atomic.txt";

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(false);

    REQUIRE(f.save(TextFileDoc{ "hello" }).ok());
    REQUIRE(read_whole_file(filepath) == "value=hello");
    REQUIRE(!ghc::filesystem::exists(tmp_sibling(filepath)));

    // Overwriting an existing target goes through the same rename path.
    REQUIRE(f.save(TextFileDoc{ "again" }).ok());
    REQUIRE(read_whole_file(filepath) == "value=again");
    REQUIRE(!ghc::filesystem::exists(tmp_sibling(filepath)));
}

TEST_CASE("txtfile - save writes the BOM through the temporary file", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "bom.txt";

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(true);

    REQUIRE(f.save(TextFileDoc{ "bom" }).ok());

    const std::string data = read_whole_file(filepath);
    const std::string expected = "value=bom";
    REQUIRE(data.size() == 3 + expected.size());
    REQUIRE(static_cast<unsigned char>(data[0]) == 0xEF);
    REQUIRE(static_cast<unsigned char>(data[1]) == 0xBB);
    REQUIRE(static_cast<unsigned char>(data[2]) == 0xBF);
    REQUIRE(data.substr(3) == "value=bom");
    REQUIRE(!ghc::filesystem::exists(tmp_sibling(filepath)));
}

TEST_CASE("txtfile - save overwrites a longer file completely", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "shrink.txt";

    {
        const std::string big(500, 'x');
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs.write(big.data(), big.size());
    }
    REQUIRE(read_whole_file(filepath).size() == 500);

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(false);

    REQUIRE(f.save(TextFileDoc{ "small" }).ok());

    // exactly the new content: no tail of the old 500 bytes survives
    REQUIRE(read_whole_file(filepath) == "value=small");
    REQUIRE(!ghc::filesystem::exists(tmp_sibling(filepath)));
}

TEST_CASE("txtfile - save into a missing directory fails and leaves nothing", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "no_such_dir" / "cfg.txt";

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(false);

    REQUIRE(!f.save(TextFileDoc{ "value" }).ok());
    REQUIRE(!ghc::filesystem::exists(filepath));
    REQUIRE(!ghc::filesystem::exists(tmp_sibling(filepath)));
}

TEST_CASE("txtfile - save then load round-trips", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "roundtrip.txt";

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);

    REQUIRE(f.save(TextFileDoc{ "roundtrip" }).ok());

    auto loaded = f.load();
    REQUIRE(loaded.has_value());
    REQUIRE(loaded.value().value == "roundtrip");
}

TEST_CASE("txtfile - an empty serialization writes an empty file", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "empty.txt";

    mmbkpp::app::txtfile<EmptyDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(false);

    REQUIRE(f.save(EmptyDoc{}).ok());
    REQUIRE(ghc::filesystem::exists(filepath));
    REQUIRE(read_whole_file(filepath).empty());
    REQUIRE(!ghc::filesystem::exists(tmp_sibling(filepath)));
}

TEST_CASE("txtfile - repeated saves leave only the target file", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "repeat.txt";

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(false);

    for (int i = 0; i < 3; ++i)
        REQUIRE(f.save(TextFileDoc{ std::to_string(i) }).ok());

    int entries = 0;
    for (const auto& entry : ghc::filesystem::directory_iterator(tmp.path)) {
        (void)entry;
        ++entries;
    }
    REQUIRE(entries == 1);
    REQUIRE(read_whole_file(filepath) == "value=2");
}

// --- R14: auto-create must only happen when the path is confirmed missing ---

static std::string txtfile_err_text(const mgpp::err& err)
{
    const auto& msg = err.message();
    return std::string(msg.data(), msg.size());
}

static void require_open_error_mentions_path(
    const outcome::checked<TextFileDoc, mgpp::err>& result,
    const ghc::filesystem::path& filepath)
{
    REQUIRE(result.has_error());
    const std::string msg = txtfile_err_text(result.error());
    INFO("load error: " << msg);
    const std::string path_text = filepath.string();
    REQUIRE(msg.find(path_text) != std::string::npos);
    REQUIRE(msg.find("failed to open") != std::string::npos);
    const auto sep = msg.find(": ");
    REQUIRE(sep != std::string::npos);
    REQUIRE(sep + 2 < msg.size()); // a non-empty reason follows the path
}

#ifdef _WIN32
struct ExclusiveFileLock
{
    HANDLE handle = INVALID_HANDLE_VALUE;

    explicit ExclusiveFileLock(const ghc::filesystem::path& p)
    {
        handle = ::CreateFileW(p.native().c_str(), GENERIC_READ, 0, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }

    ~ExclusiveFileLock()
    {
        if (handle != INVALID_HANDLE_VALUE)
            ::CloseHandle(handle);
    }

    bool active() const { return handle != INVALID_HANDLE_VALUE; }
};
#else
static bool create_unix_socket_file(const ghc::filesystem::path& path)
{
    ::unlink(path.c_str());
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return false;

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path_text = path.string();
    bool ok = false;
    if (path_text.size() < sizeof(addr.sun_path)) {
        std::strncpy(addr.sun_path, path_text.c_str(), sizeof(addr.sun_path) - 1);
        ok = ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    }
    ::close(fd);
    return ok;
}

struct PermissionDeniedGuard
{
    ghc::filesystem::path path;
    bool active_ = false;
    bool socket_ = false;
    mode_t old_mode_ = 0;

    explicit PermissionDeniedGuard(const ghc::filesystem::path& p) : path(p)
    {
        if (::geteuid() == 0) {
            socket_ = create_unix_socket_file(path);
            active_ = socket_;
        }
        else {
            struct stat st{};
            if (::stat(path.c_str(), &st) == 0) {
                old_mode_ = st.st_mode & 07777;
                active_ = ::chmod(path.c_str(), 0) == 0;
            }
        }
    }

    ~PermissionDeniedGuard()
    {
        if (socket_)
            ::unlink(path.c_str());
        else if (active_)
            ::chmod(path.c_str(), old_mode_);
    }

    bool active() const { return active_; }
    bool used_socket() const { return socket_; }
};

struct SocketUnopenableGuard
{
    ghc::filesystem::path path;
    bool active_ = false;

    explicit SocketUnopenableGuard(const ghc::filesystem::path& p) : path(p)
    {
        active_ = create_unix_socket_file(path);
    }

    ~SocketUnopenableGuard()
    {
        if (active_)
            ::unlink(path.c_str());
    }

    bool active() const { return active_; }
};
#endif

TEST_CASE("txtfile - existing unopenable path is not replaced by default content", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "permission_denied.txt";
#ifdef _WIN32
    // Opening a directory as a file fails with permission denied on Windows.
    // MoveFileExW can replace an empty directory with a file, so the old
    // auto-create path would replace this existing entry with the default.
    ghc::filesystem::create_directories(filepath);
#else
    const std::string original = "value=original-content";
    {
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs.write(original.data(), original.size());
    }
    REQUIRE(read_whole_file(filepath) == original);
#endif

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_auto_create_flag(true);
    f.set_utf8_bom_flag(false);

#ifdef _WIN32
    auto result = f.load();
    require_open_error_mentions_path(result, filepath);
    REQUIRE(ghc::filesystem::is_directory(filepath));
#else
    bool used_socket = false;
    {
        PermissionDeniedGuard guard{ filepath };
        used_socket = guard.used_socket();
        REQUIRE(guard.active());

        auto result = f.load();
        require_open_error_mentions_path(result, filepath);

        if (used_socket) {
            struct stat st{};
            REQUIRE(::stat(filepath.c_str(), &st) == 0);
            REQUIRE(S_ISSOCK(st.st_mode));
        }
    }

    if (!used_socket)
        REQUIRE(read_whole_file(filepath) == original);
#endif
    REQUIRE(!ghc::filesystem::exists(tmp_sibling(filepath)));
}

TEST_CASE("txtfile - temporarily occupied existing file is not replaced", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "temporarily_occupied.txt";
    const std::string original = "value=original-content";
    {
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs.write(original.data(), original.size());
    }
    REQUIRE(read_whole_file(filepath) == original);

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_auto_create_flag(true);
    f.set_utf8_bom_flag(false);

    {
#ifdef _WIN32
        ExclusiveFileLock guard{ filepath };
#else
        // POSIX has no mandatory share lock; an existing socket path cannot be
        // opened as a file and is still replaceable by rename in this dir.
        SocketUnopenableGuard guard{ filepath };
#endif
        REQUIRE(guard.active());

        auto result = f.load();
        require_open_error_mentions_path(result, filepath);

#ifndef _WIN32
        struct stat st{};
        REQUIRE(::stat(filepath.c_str(), &st) == 0);
        REQUIRE(S_ISSOCK(st.st_mode));
#endif
    }

#ifdef _WIN32
    REQUIRE(read_whole_file(filepath) == original);
#endif
    REQUIRE(!ghc::filesystem::exists(tmp_sibling(filepath)));
}

// --- R15: save() must use a private temporary file and check the write ---

TEST_CASE("txtfile - save leaves an unrelated sibling .tmp file untouched", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "doc.cfg";
    auto sibling = tmp_sibling(filepath);

    const std::string original = "value=original-content";
    const std::string unrelated = "UNRELATED-OTHER-OWNER-DATA";
    {
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs.write(original.data(), original.size());
    }
    {
        std::ofstream ofs(sibling.native(), std::ios::binary | std::ios::trunc);
        ofs.write(unrelated.data(), unrelated.size());
    }

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(false);

    REQUIRE(f.save(TextFileDoc{ "test" }).ok());

    // The save has to publish the new content without touching a file it did
    // not create, even when that file happens to be called <target>.tmp.
    REQUIRE(read_whole_file(filepath) == "value=test");
    REQUIRE(ghc::filesystem::exists(sibling));
    REQUIRE(read_whole_file(sibling) == unrelated);
}

TEST_CASE("txtfile - save into a new target does not consume an unrelated sibling .tmp file", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "fresh.cfg";
    auto sibling = tmp_sibling(filepath);

    const std::string unrelated = "UNRELATED-OTHER-OWNER-DATA-2";
    {
        std::ofstream ofs(sibling.native(), std::ios::binary | std::ios::trunc);
        ofs.write(unrelated.data(), unrelated.size());
    }

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(false);

    REQUIRE(f.save(TextFileDoc{ "fresh" }).ok());

    REQUIRE(read_whole_file(filepath) == "value=fresh");
    REQUIRE(ghc::filesystem::exists(sibling));
    REQUIRE(read_whole_file(sibling) == unrelated);
}

#ifdef _WIN32
// Exclusive byte-range lock over a whole file: writes from any other handle
// fail with ERROR_LOCK_VIOLATION. Used to make a save's final flush fail.
struct ExclusiveRangeLock
{
    HANDLE handle = INVALID_HANDLE_VALUE;

    explicit ExclusiveRangeLock(const ghc::filesystem::path& p)
    {
        handle = ::CreateFileW(p.native().c_str(),
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            OVERLAPPED ov{};
            if (!::LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK, 0,
                    0xFFFFFFFFu, 0xFFFFFFFFu, &ov)) {
                ::CloseHandle(handle);
                handle = INVALID_HANDLE_VALUE;
            }
        }
    }

    ~ExclusiveRangeLock()
    {
        if (handle != INVALID_HANDLE_VALUE) {
            OVERLAPPED ov{};
            ::UnlockFileEx(handle, 0, 0xFFFFFFFFu, 0xFFFFFFFFu, &ov);
            ::CloseHandle(handle);
        }
    }

    bool active() const { return handle != INVALID_HANDLE_VALUE; }
};

TEST_CASE("txtfile - a locked sibling .tmp does not corrupt or block the save", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "locked_sibling.cfg";
    auto sibling = tmp_sibling(filepath);

    const std::string original = "value=original-config";
    {
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs.write(original.data(), original.size());
    }
    {
        std::ofstream ofs(sibling.native(), std::ios::binary | std::ios::trunc);
        ofs.close();
    }

    ExclusiveRangeLock lock(sibling);
    REQUIRE(lock.active());

    mmbkpp::app::txtfile<TextFileDoc> f;
    f.set_path(filepath);
    f.set_utf8_bom_flag(false);

    auto err = f.save(TextFileDoc{ "test" });

    // Old code used the locked sibling as its temp file: the buffered write
    // failed inside close(), that failure was ignored, and the empty temp
    // file was renamed over the target while save() reported success.
    REQUIRE(err.ok());
    REQUIRE(read_whole_file(filepath) == "value=test");
    REQUIRE(ghc::filesystem::exists(sibling));
}
#endif

TEST_CASE("txtfile - concurrent saves of the same target never publish a partial file", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "concurrent.cfg";

    const std::string payload_a(64u * 1024u, 'A');
    const std::string payload_b(192u * 1024u, 'B');
    const std::string expected_a = "value=" + payload_a;
    const std::string expected_b = "value=" + payload_b;

    const int rounds = 10;
    for (int round = 0; round < rounds; ++round) {
        std::error_code remove_ec;
        ghc::filesystem::remove(filepath, remove_ec);

        std::atomic<int> ready{ 0 };
        bool ok_a = false;
        bool ok_b = false;

        auto save_one = [&](const std::string& payload, bool& ok) {
            ready.fetch_add(1);
            while (ready.load(std::memory_order_acquire) < 2)
                std::this_thread::yield();

            mmbkpp::app::txtfile<TextFileDoc> f;
            f.set_path(filepath);
            f.set_utf8_bom_flag(false);
            ok = f.save(TextFileDoc{ payload }).ok();
        };

        std::thread ta([&] { save_one(payload_a, ok_a); });
        std::thread tb([&] { save_one(payload_b, ok_b); });
        ta.join();
        tb.join();

        INFO("round " << round << " ok_a=" << ok_a << " ok_b=" << ok_b);
        const std::string content = read_whole_file(filepath);
        REQUIRE((content == expected_a || content == expected_b));

        int entries = 0;
        for (const auto& entry : ghc::filesystem::directory_iterator(tmp.path)) {
            (void)entry;
            ++entries;
        }
        REQUIRE(entries == 1);
    }
}

// --- R16: BOM detection must not eat content shorter than the BOM ---

static void write_raw_bytes(const ghc::filesystem::path& _path, const std::string& _bytes)
{
    std::ofstream ofs(_path.native(), std::ios::binary | std::ios::trunc);
    ofs.write(_bytes.data(), _bytes.size());
    ofs.close();
}

static std::string load_raw_text(const ghc::filesystem::path& _path, bool _bom_flag = true)
{
    mmbkpp::app::txtfile<RawTextDoc> f;
    f.set_path(_path);
    f.set_utf8_bom_flag(_bom_flag);
    f.set_auto_create_flag(false);

    auto result = f.load();
    REQUIRE(result.has_value());
    return result.value().raw;
}

TEST_CASE("txtfile - load keeps files shorter than three bytes intact", "[txtfile]")
{
    TempDir tmp;

    SECTION("empty file")
    {
        auto filepath = tmp.path / "empty.cfg";
        write_raw_bytes(filepath, "");
        REQUIRE(load_raw_text(filepath).empty());
    }

    SECTION("one byte")
    {
        auto filepath = tmp.path / "one.cfg";
        write_raw_bytes(filepath, "a");
        REQUIRE(load_raw_text(filepath) == "a");
    }

    SECTION("two bytes")
    {
        auto filepath = tmp.path / "two.cfg";
        write_raw_bytes(filepath, "ab");
        REQUIRE(load_raw_text(filepath) == "ab");
    }

    SECTION("two bytes that look like the start of a BOM")
    {
        auto filepath = tmp.path / "two_partial_bom.cfg";
        const std::string partial("\xEF\xBB", 2);
        write_raw_bytes(filepath, partial);
        REQUIRE(load_raw_text(filepath) == partial);
    }
}

TEST_CASE("txtfile - load keeps three-byte and longer non-BOM text intact", "[txtfile]")
{
    TempDir tmp;

    SECTION("three bytes")
    {
        auto filepath = tmp.path / "three.cfg";
        write_raw_bytes(filepath, "abc");
        REQUIRE(load_raw_text(filepath) == "abc");
    }

    SECTION("four bytes")
    {
        auto filepath = tmp.path / "four.cfg";
        write_raw_bytes(filepath, "abcd");
        REQUIRE(load_raw_text(filepath) == "abcd");
    }

    SECTION("three bytes starting like a partial BOM")
    {
        auto filepath = tmp.path / "three_partial_bom.cfg";
        const std::string bytes("\xEF\xBB\x00", 3);
        write_raw_bytes(filepath, bytes);
        REQUIRE(load_raw_text(filepath) == bytes);
    }
}

TEST_CASE("txtfile - load strips a UTF-8 BOM and accepts a BOM-only file", "[txtfile]")
{
    TempDir tmp;
    const std::string bom("\xEF\xBB\xBF", 3);

    SECTION("BOM followed by text")
    {
        auto filepath = tmp.path / "bom_text.cfg";
        write_raw_bytes(filepath, bom + "hello");
        REQUIRE(load_raw_text(filepath) == "hello");
    }

    SECTION("BOM followed by one byte")
    {
        auto filepath = tmp.path / "bom_one.cfg";
        write_raw_bytes(filepath, bom + "a");
        REQUIRE(load_raw_text(filepath) == "a");
    }

    SECTION("BOM only")
    {
        auto filepath = tmp.path / "bom_only.cfg";
        write_raw_bytes(filepath, bom);
        REQUIRE(load_raw_text(filepath).empty());
    }
}

TEST_CASE("txtfile - BOM detection disabled leaves short files untouched", "[txtfile]")
{
    TempDir tmp;
    auto filepath = tmp.path / "short_no_bom_check.cfg";
    write_raw_bytes(filepath, "ab");
    REQUIRE(load_raw_text(filepath, false) == "ab");
}
