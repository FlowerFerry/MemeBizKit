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
#include <chrono>
#include <iterator>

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
