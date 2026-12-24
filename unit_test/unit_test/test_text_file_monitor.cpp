#ifndef NOMINMAX
#   define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#   define WIN32_LEAN_AND_MEAN
#endif

#include <catch2/catch.hpp>
#include <mmbkpp/app/text_file_monitor.hpp>
#include <mmbkpp/wrap/uvw/loop.h>

#include <megopp/err/err.h>
#include <mego/err/ec.h>
// outcome 命名空间别名，与 text_file.hpp 内部一致
#include <outcome/result.hpp>
namespace outcome = OUTCOME_V2_NAMESPACE;

#include <mmbkpp/app/text_file.hpp>

#include <ghc/filesystem.hpp>
#include <memepp/string.hpp>
#include <memepp/convert/std/string.hpp>
#include <memepp/convert/common.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>

// ---------------------------------------------------------------------------
// 被监控的文档类型（不需要策略特化，使用回调方式）
// ---------------------------------------------------------------------------
struct MonitorDoc
{
    std::string content;
};

using Monitor = mmbkpp::app::txtfile_monitor<MonitorDoc>;

// ---------------------------------------------------------------------------
// txtfile<MonitorDoc> policy specialisations: lets the tests save through the
// same serializer contract the monitor's parse callback mirrors.
// ---------------------------------------------------------------------------
namespace mmbkpp::app {

template<>
struct serializer<MonitorDoc>
{
    static inline outcome::checked<std::string, mgpp::err>
    serialize(const MonitorDoc& obj)
    {
        return outcome::success(std::string("value=") + obj.content);
    }
};

template<>
struct deserializer<MonitorDoc>
{
    static inline outcome::checked<MonitorDoc, mgpp::err>
    deserialize(const std::string& str)
    {
        const std::string prefix = "value=";
        if (str.substr(0, prefix.size()) == prefix)
            return outcome::success(MonitorDoc{ str.substr(prefix.size()) });
        return outcome::failure(mgpp::err{ MGEC__ERR });
    }
};

template<>
struct default_creator<MonitorDoc>
{
    static inline MonitorDoc create()
    {
        return MonitorDoc{ "default" };
    }
};

} // namespace mmbkpp::app

// ---------------------------------------------------------------------------
// RAII 临时目录
// ---------------------------------------------------------------------------
struct MonitorTempDir
{
    ghc::filesystem::path path;

    MonitorTempDir()
    {
        auto ts = std::chrono::high_resolution_clock::now().time_since_epoch().count();
        path     = ghc::filesystem::temp_directory_path()
                   / ("mmbkpp_monitor_" + std::to_string(ts));
        ghc::filesystem::create_directories(path);
    }

    ~MonitorTempDir()
    {
        // Same as TempDir in test_text_file.cpp: never throw from a destructor.
        std::error_code ec;
        ghc::filesystem::remove_all(path, ec);
        if (ec) {
            std::fprintf(stderr, "[MonitorTempDir] cleanup failed for '%s': %s\n",
                         path.string().c_str(), ec.message().c_str());
        }
    }
};

// ---------------------------------------------------------------------------
// 辅助：将 ghc::filesystem::path 转为 memepp::string
// ---------------------------------------------------------------------------
static memepp::string to_mm(const ghc::filesystem::path& p)
{
    return mm_from(p.string());
}

// ---------------------------------------------------------------------------
// 测试用例
// ---------------------------------------------------------------------------

TEST_CASE("txtfile_monitor - 未设置 filepath 时 start() 返回 -1", "[txtfile_monitor]")
{
    Monitor m;
    int result = m.start();
    REQUIRE(result == -1);
}

TEST_CASE("txtfile_monitor - start/stop 生命周期完成无崩溃", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "lifecycle.txt";

    // 预先创建文件
    {
        std::ofstream ofs(filepath.native());
        ofs << "init";
    }

    Monitor m;
    m.set_filepath(to_mm(filepath));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        doc->content = std::string(data.data(), data.size());
        return 1;
    });

    int start_result = m.start();
    REQUIRE(start_result == 0);

    // 正常 stop
    int stop_result = m.stop();
    REQUIRE(stop_result == 0);
}

TEST_CASE("txtfile_monitor - 文件变更触发 change_cb", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "watch.txt";

    // 创建初始文件
    {
        std::ofstream ofs(filepath.native());
        ofs << "initial";
    }

    Monitor m;
    m.set_filepath(to_mm(filepath));

    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        doc->content = std::string(data.data(), data.size());
        return 1;
    });

    std::atomic<int> change_count{0};
    std::string last_content;
    std::mutex content_mutex;

    m.set_change_callback("test_cb",
        [&](const std::shared_ptr<MonitorDoc>& doc) {
            std::lock_guard<std::mutex> lk(content_mutex);
            last_content = doc->content;
            ++change_count;
        });

    REQUIRE(m.start() == 0);

    // 修改文件内容，期待触发 change_cb
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    {
        std::ofstream ofs(filepath.native(), std::ios::trunc);
        ofs << "updated_content";
    }

    // 等待 libuv 文件系统事件 + uvw 回调（最多 2 秒）
    const int max_wait_ms = 2000;
    const int step_ms     = 50;
    int waited = 0;
    while (change_count.load() == 0 && waited < max_wait_ms) {
        std::this_thread::sleep_for(std::chrono::milliseconds(step_ms));
        waited += step_ms;
    }

    m.stop();

    REQUIRE(change_count.load() >= 1);
    {
        std::lock_guard<std::mutex> lk(content_mutex);
        REQUIRE(last_content == "updated_content");
    }
}

TEST_CASE("txtfile_monitor - stop 时不死锁", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "nodeadlock.txt";

    {
        std::ofstream ofs(filepath.native());
        ofs << "data";
    }

    Monitor m;
    m.set_filepath(to_mm(filepath));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        doc->content = std::string(data.data(), data.size());
        return 1;
    });

    REQUIRE(m.start() == 0);

    // stop 应当在有限时间内返回（join 线程）
    auto t0     = std::chrono::steady_clock::now();
    m.stop();
    auto elapsed = std::chrono::steady_clock::now() - t0;

    // 宽泛上限：5 秒内必须完成
    REQUIRE(elapsed < std::chrono::seconds(5));
}

// ============================================================================
// Additional coverage for text_file_monitor
// ============================================================================

TEST_CASE("txtfile_monitor - file not exists", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "nonexistent.txt";

    Monitor m;
    m.set_filepath(to_mm(filepath));

    // set_default_callback returns a string, not void
    m.set_default_callback([]() -> memepp::string {
        return memepp::string{ "default" };
    });

    REQUIRE(m.start() == 0);
    m.stop();
}

TEST_CASE("txtfile_monitor - change callback registration", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "change_reg.txt";

    {
        std::ofstream ofs(filepath.native());
        ofs << "data";
    }

    Monitor m;
    m.set_filepath(to_mm(filepath));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        doc->content = std::string(data.data(), data.size());
        return 1;
    });

    int cb1_count = 0;
    int cb2_count = 0;

    m.set_change_callback("cb1", [&](const std::shared_ptr<MonitorDoc>&) {
        ++cb1_count;
    });
    m.set_change_callback("cb2", [&](const std::shared_ptr<MonitorDoc>&) {
        ++cb2_count;
    });

    REQUIRE(m.start() == 0);

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    {
        std::ofstream ofs(filepath.native(), std::ios::trunc);
        ofs << "updated";
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    m.stop();

    REQUIRE(cb1_count >= 1);
    REQUIRE(cb2_count >= 1);
}

TEST_CASE("txtfile_monitor - multiple file modifications", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "multi_mod.txt";

    {
        std::ofstream ofs(filepath.native());
        ofs << "v1";
    }

    Monitor m;
    m.set_filepath(to_mm(filepath));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        doc->content = std::string(data.data(), data.size());
        return 1;
    });

    std::atomic<int> change_count{0};
    std::string last_content;
    std::mutex content_mutex;

    m.set_change_callback("test",
        [&](const std::shared_ptr<MonitorDoc>& doc) {
            std::lock_guard<std::mutex> lk(content_mutex);
            last_content = doc->content;
            ++change_count;
        });

    REQUIRE(m.start() == 0);

    for (int i = 0; i < 3; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        {
            std::ofstream ofs(filepath.native(), std::ios::trunc);
            ofs << "v" << (i + 2);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    m.stop();

    REQUIRE(change_count.load() >= 3);
    {
        std::lock_guard<std::mutex> lk(content_mutex);
        REQUIRE(last_content == "v4");
    }
}

// ---------------------------------------------------------------------------
// R09: a failed start() must not leave the monitor half-initialised.
// ---------------------------------------------------------------------------
TEST_CASE("txtfile_monitor - directory start failure leaves no half state", "[txtfile_monitor][R09]")
{
    MonitorTempDir tmp;

    auto dir = tmp.path / "adirectory";
    ghc::filesystem::create_directories(dir);

    auto filepath = tmp.path / "watch.txt";
    {
        std::ofstream ofs(filepath.native());
        ofs << "init";
    }

    Monitor m;
    m.set_filepath(to_mm(dir));

    // Starting on a directory must fail before any loop/thread is created.
    REQUIRE(m.start() == -1);

    // Nothing was created, so stop() reports "not started" instead of joining
    // a thread that was never launched.
    REQUIRE(m.stop() == -1);

    // The monitor must still be startable with a valid file.
    m.set_filepath(to_mm(filepath));
    REQUIRE(m.start() == 0);
    REQUIRE(m.stop() == 0);
}

// ---------------------------------------------------------------------------
// R06-A: documented contract - start() does not parse content that already
// exists; the first change_cb fires on the first change.
// ---------------------------------------------------------------------------
TEST_CASE("txtfile_monitor - start() does not parse existing content", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "preexisting.txt";

    {
        std::ofstream ofs(filepath.native());
        ofs << "already here";
    }

    Monitor m;
    m.set_filepath(to_mm(filepath));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        doc->content = std::string(data.data(), data.size());
        return 1;
    });

    std::atomic<int> change_count{0};
    m.set_change_callback("counting", [&](const std::shared_ptr<MonitorDoc>&) {
        ++change_count;
    });

    REQUIRE(m.start() == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    m.stop();

    REQUIRE(change_count.load() == 0);
}

// ---------------------------------------------------------------------------
// R06-B: set_filepath() on a running monitor re-hooks the watch and parses the
// new file once; the previous file stops being watched.
// ---------------------------------------------------------------------------
TEST_CASE("txtfile_monitor - set_filepath re-hooks the watch onto the new file", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto first  = tmp.path / "switch_first.txt";
    auto second = tmp.path / "switch_second.txt";

    {
        std::ofstream ofs(first.native());
        ofs << "FIRST";
    }
    {
        std::ofstream ofs(second.native());
        ofs << "SECOND";
    }

    Monitor m;
    m.set_filepath(to_mm(first));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        doc->content = std::string(data.data(), data.size());
        return 1;
    });

    std::atomic<int> change_count{0};
    std::string last_content;
    std::mutex content_mutex;

    m.set_change_callback("switching", [&](const std::shared_ptr<MonitorDoc>& doc) {
        std::lock_guard<std::mutex> lk(content_mutex);
        last_content = doc->content;
        ++change_count;
    });

    REQUIRE(m.start() == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // Switch while running: the new file is parsed once, without a change.
    m.set_filepath(to_mm(second));

    const int max_wait_ms = 2000;
    const int step_ms     = 50;

    int waited = 0;
    while (change_count.load() == 0 && waited < max_wait_ms) {
        std::this_thread::sleep_for(std::chrono::milliseconds(step_ms));
        waited += step_ms;
    }

    const int after_switch = change_count.load();

    // The previous file must no longer be watched ...
    {
        std::ofstream ofs(first.native(), std::ios::trunc);
        ofs << "FIRST-changed";
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    const int after_old_change = change_count.load();

    // ... while the new one is.
    {
        std::ofstream ofs(second.native(), std::ios::trunc);
        ofs << "SECOND-changed";
    }

    waited = 0;
    while (change_count.load() == after_old_change && waited < max_wait_ms) {
        std::this_thread::sleep_for(std::chrono::milliseconds(step_ms));
        waited += step_ms;
    }
    const int after_new_change = change_count.load();

    // Stop before asserting: a failed REQUIRE must not leave a running monitor
    // behind (the destructor does not stop it).
    m.stop();

    std::string seen_content;
    {
        std::lock_guard<std::mutex> lk(content_mutex);
        seen_content = last_content;
    }

    REQUIRE(after_switch >= 1);                        // switch parsed the new file
    REQUIRE(after_old_change == after_switch);         // old file no longer watched
    REQUIRE(after_new_change > after_old_change);      // new file is watched
    REQUIRE(seen_content == "SECOND-changed");
}

// ---------------------------------------------------------------------------
// R17: txtfile::save() and txtfile_monitor must agree on what changed.
// save() publishes the new file by renaming a temp file over the target; the
// monitor has to reload that replacement and hand parsable text to its parse
// callback (same contract as txtfile::load(), which strips the default BOM).
// ---------------------------------------------------------------------------

TEST_CASE("txtfile_monitor - save() with the default BOM setting reloads the saved content", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "saved_default_bom.txt";

    {
        std::ofstream ofs(filepath.native(), std::ios::binary);
        ofs << "value=initial";
    }

    // Project default: txtfile::save() writes a UTF-8 BOM.
    mmbkpp::app::txtfile<MonitorDoc> saver;
    saver.set_path(filepath);

    Monitor m;
    m.set_filepath(to_mm(filepath));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        // Mirrors deserializer<MonitorDoc>: the BOM is not part of the text
        // handed to the parser.
        const std::string text(data.data(), data.size());
        const std::string prefix = "value=";
        if (text.size() < prefix.size() || text.compare(0, prefix.size(), prefix) != 0)
            return 0;
        doc->content = text.substr(prefix.size());
        return 1;
    });

    std::atomic<int> change_count{ 0 };
    std::string last_content;
    std::mutex content_mutex;
    m.set_change_callback("r17_default_bom", [&](const std::shared_ptr<MonitorDoc>& doc) {
        std::lock_guard<std::mutex> lk(content_mutex);
        last_content = doc->content;
        ++change_count;
    });

    REQUIRE(m.start() == 0);

    // start() keeps its contract: the existing file is not parsed.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const int after_start = change_count.load();

    REQUIRE(saver.save(MonitorDoc{ "save-1" }).ok());

    int waited = 0;
    while (change_count.load() == after_start && waited < 1500) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        waited += 20;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const int after_save1 = change_count.load();
    std::string content_after_save1;
    {
        std::lock_guard<std::mutex> lk(content_mutex);
        content_after_save1 = last_content;
    }

    REQUIRE(saver.save(MonitorDoc{ "save-2" }).ok());

    waited = 0;
    while (change_count.load() == after_save1 && waited < 1500) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        waited += 20;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const int after_save2 = change_count.load();
    std::string content_after_save2;
    {
        std::lock_guard<std::mutex> lk(content_mutex);
        content_after_save2 = last_content;
    }

    m.stop();

    REQUIRE(after_start == 0);
    REQUIRE(after_save1 > after_start);
    REQUIRE(content_after_save1 == "save-1");
    REQUIRE(after_save2 > after_save1);
    REQUIRE(content_after_save2 == "save-2");
}

TEST_CASE("txtfile_monitor - repeated save() delivers the latest content", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "saved_repeated.txt";

    {
        std::ofstream ofs(filepath.native(), std::ios::binary);
        ofs << "value=initial";
    }

    mmbkpp::app::txtfile<MonitorDoc> saver;
    saver.set_path(filepath);
    saver.set_utf8_bom_flag(false);

    Monitor m;
    m.set_filepath(to_mm(filepath));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        const std::string text(data.data(), data.size());
        const std::string prefix = "value=";
        if (text.size() < prefix.size() || text.compare(0, prefix.size(), prefix) != 0)
            return 0;
        doc->content = text.substr(prefix.size());
        return 1;
    });

    std::atomic<int> change_count{ 0 };
    std::string last_content;
    std::mutex content_mutex;
    m.set_change_callback("r17_repeated", [&](const std::shared_ptr<MonitorDoc>& doc) {
        std::lock_guard<std::mutex> lk(content_mutex);
        last_content = doc->content;
        ++change_count;
    });

    REQUIRE(m.start() == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const int saves = 5;
    for (int i = 1; i <= saves; ++i)
        REQUIRE(saver.save(MonitorDoc{ "save-" + std::to_string(i) }).ok());

    const std::string expected = "save-" + std::to_string(saves);
    auto latest_is = [&](const std::string& want) {
        std::lock_guard<std::mutex> lk(content_mutex);
        return last_content == want;
    };

    int waited = 0;
    while (!latest_is(expected) && waited < 2500) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        waited += 20;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    const int total = change_count.load();
    std::string seen;
    {
        std::lock_guard<std::mutex> lk(content_mutex);
        seen = last_content;
    }

    m.stop();

    REQUIRE(total >= 1);
    REQUIRE(seen == expected);
}

TEST_CASE("txtfile_monitor - changes to a sibling file in the same directory are ignored", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "watched.txt";
    auto sibling = tmp.path / "sibling.txt";
    auto sibling_tmp = tmp.path / "sibling.txt.tmp";

    {
        std::ofstream ofs(filepath.native(), std::ios::binary);
        ofs << "value=watched";
    }
    {
        std::ofstream ofs(sibling.native(), std::ios::binary);
        ofs << "value=sibling";
    }

    Monitor m;
    m.set_filepath(to_mm(filepath));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        doc->content.assign(data.data(), data.size());
        return 1;
    });

    std::atomic<int> change_count{ 0 };
    m.set_change_callback("r17_sibling", [&](const std::shared_ptr<MonitorDoc>&) {
        ++change_count;
    });

    REQUIRE(m.start() == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // In-place write of the sibling.
    {
        std::ofstream ofs(sibling.native(), std::ios::binary | std::ios::trunc);
        ofs << "value=sibling-updated";
    }

    // Rename replacement of the sibling.
    {
        std::ofstream ofs(sibling_tmp.native(), std::ios::binary | std::ios::trunc);
        ofs << "value=sibling-renamed";
    }
    std::error_code rename_ec;
    ghc::filesystem::rename(sibling_tmp, sibling, rename_ec);
    REQUIRE_FALSE(rename_ec);

    // A save() to the sibling through the same module family.
    mmbkpp::app::txtfile<MonitorDoc> sibling_saver;
    sibling_saver.set_path(sibling);
    sibling_saver.set_utf8_bom_flag(false);
    REQUIRE(sibling_saver.save(MonitorDoc{ "sibling-saved" }).ok());

    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    const int count = change_count.load();

    m.stop();

    REQUIRE(count == 0);
}

// ---------------------------------------------------------------------------
// R18: a failed watch registration must not be reported as a successful start
// ---------------------------------------------------------------------------

TEST_CASE("txtfile_monitor - start() fails when the watched directory does not exist", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto missing_parent = tmp.path / "missing_parent";
    auto filepath = missing_parent / "watch.txt";

    Monitor m;
    m.set_filepath(to_mm(filepath));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        doc->content.assign(data.data(), data.size());
        return 1;
    });

    std::atomic<int> change_count{ 0 };
    std::string last_content;
    std::mutex content_mutex;
    m.set_change_callback("r18_start", [&](const std::shared_ptr<MonitorDoc>& doc) {
        std::lock_guard<std::mutex> lk(content_mutex);
        last_content = doc->content;
        ++change_count;
    });

    // uv_fs_event_start() fails with ENOENT for a missing parent directory.
    const int rc_bad = m.start();

    std::error_code ec;
    ghc::filesystem::create_directories(missing_parent, ec);
    REQUIRE_FALSE(ec);
    {
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs << "value=after-create";
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    const int callbacks_after_bad_start = change_count.load();

    const int rc_stop_after_bad_start = m.stop();

    // Once the path is valid the monitor must be startable again.
    const int rc_restart = m.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    {
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs << "value=after-write";
    }
    int waited = 0;
    while (change_count.load() == callbacks_after_bad_start && waited < 2000) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        waited += 20;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const int total_callbacks = change_count.load();
    m.stop();

    REQUIRE(rc_bad == -1);
    REQUIRE(callbacks_after_bad_start == 0);
    REQUIRE(rc_stop_after_bad_start == -1);
    REQUIRE(rc_restart == 0);
    REQUIRE(total_callbacks >= 1);
}

TEST_CASE("txtfile_monitor - a failed set_filepath() keeps the previous watch alive", "[txtfile_monitor]")
{
    MonitorTempDir tmp;
    auto filepath = tmp.path / "watched.txt";
    auto missing_parent = tmp.path / "missing_parent";
    auto bad_filepath = missing_parent / "other.txt";

    {
        std::ofstream ofs(filepath.native(), std::ios::binary);
        ofs << "value=initial";
    }

    Monitor m;
    m.set_filepath(to_mm(filepath));
    m.set_parse_callback([](const memepp::string_view& data, std::shared_ptr<MonitorDoc>& doc) -> int {
        doc->content.assign(data.data(), data.size());
        return 1;
    });

    std::atomic<int> change_count{ 0 };
    std::string last_content;
    std::mutex content_mutex;
    m.set_change_callback("r18_switch", [&](const std::shared_ptr<MonitorDoc>& doc) {
        std::lock_guard<std::mutex> lk(content_mutex);
        last_content = doc->content;
        ++change_count;
    });

    auto latest_is = [&](const std::string& want) {
        std::lock_guard<std::mutex> lk(content_mutex);
        return last_content == want;
    };
    auto wait_latest = [&](const std::string& want) {
        int waited = 0;
        while (!latest_is(want) && waited < 2000) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            waited += 20;
        }
        return latest_is(want);
    };

    REQUIRE(m.start() == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    {
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs << "value=step1";
    }
    REQUIRE(wait_latest("value=step1"));

    // Switching to a path whose parent directory does not exist must fail
    // without losing the watch on the previous file.
    m.set_filepath(to_mm(bad_filepath));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));

    {
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs << "value=step2";
    }
    const bool kept_previous_watch = wait_latest("value=step2");

    // Switching back to a valid path must re-hook and parse the file again.
    m.set_filepath(to_mm(filepath));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    {
        std::ofstream ofs(filepath.native(), std::ios::binary | std::ios::trunc);
        ofs << "value=step3";
    }
    const bool recovered = wait_latest("value=step3");

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const int total = change_count.load();
    m.stop();

    REQUIRE(total >= 1);
    REQUIRE(kept_previous_watch);
    REQUIRE(recovered);
}
