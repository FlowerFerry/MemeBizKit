#include <catch2/catch.hpp>
#include <mmbkpp/app/text_file_monitor.hpp>
#include <mmbkpp/wrap/uvw/loop.h>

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
