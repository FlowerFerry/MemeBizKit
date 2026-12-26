// R32: isolated SQLite lifecycle tests for mmbkpp::strg::sqlite3_sequence.
//
// Unlike the legacy unit_test/sqlite3_sequence/sqlite3_sequence.cpp draft,
// every test case here works inside its own temporary directory (never in the
// program directory) and is registered as the separate CTest entry
// "test_sqlite3_sequence_lifecycle".
#include <catch2/catch.hpp>

#include <mmbkpp/strg/sqlite3_sequence.hpp>

#include <ghc/filesystem.hpp>

#include <chrono>
#include <atomic>
#include <cstdlib>
#include <future>
#include <thread>
#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <memory>
#include <stdexcept>
#include <string>

namespace fs = ghc::filesystem;
using seq_t = mmbkpp::strg::sqlite3_sequence;

namespace {

struct SeqTempDir
{
    fs::path path;

    SeqTempDir()
    {
        auto ts = std::chrono::high_resolution_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("mmbkpp_sqlite3_lifecycle_" + std::to_string(ts));
        fs::create_directories(path);
    }

    ~SeqTempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void require_seq_ok(const mgpp::err& _err)
{
    const std::string desc = fmt::format(
        "sqlite3_sequence error: code={} message='{}'",
        static_cast<long long>(_err.code()), _err.message());
    INFO(desc);
    REQUIRE(!_err);
}

void create_table_cb(const mmbkpp::strg::sqlite3_hdl_sptr& _hdl,
                     const memepp::string& _table_name,
                     seq_t::index_id_t,
                     seq_t::node_id_t)
{
    auto cmd = fmt::format("CREATE TABLE IF NOT EXISTS {} (id INTEGER PRIMARY KEY, v TEXT)",
        _table_name);
    require_seq_ok(_hdl->do_write(cmd.data()));
}

std::string read_value(const mmbkpp::strg::sqlite3_hdl_sptr& _hdl)
{
    std::string out;
    auto e = _hdl->do_read("SELECT v FROM data WHERE id = 1",
        [&](int, char** _values, char**) {
            if (_values && _values[0])
                out = _values[0];
            return 0;
        });
    require_seq_ok(e);
    return out;
}

fs::path index_dir(const fs::path& _root)
{
    return _root / "0000000000000000";
}

fs::path node_file(const fs::path& _root, int _node)
{
    return index_dir(_root) / fmt::format("node.{:0>16}.db", _node);
}

} // namespace

TEST_CASE("sqlite3_sequence lifecycle - handles work inside the temporary directory",
    "[sqlite3_sequence_lifecycle]")
{
    SeqTempDir tmp;
    const fs::path root = tmp.path / "seq";

    auto seq = std::make_shared<seq_t>();
    require_seq_ok(seq->set_dir_path(mm_from(root.string())));
    seq->set_open_after_create_table_cb(create_table_cb);

    {
        auto rw = seq->get_rw_hdl(0, 1);
        REQUIRE(rw.has_value());
        require_seq_ok(rw.value()->do_write(
            "INSERT INTO data (id, v) VALUES (1, 'lifecycle-value')"));

        auto ro = seq->get_ro_hdl(0, 1);
        REQUIRE(ro.has_value());
        REQUIRE(read_value(ro.value()) == "lifecycle-value");
    }

    // Files must live under the requested temp directory, not next to the exe.
    REQUIRE(fs::exists(node_file(root, 1)));
    REQUIRE(fs::is_directory(index_dir(root)));
    REQUIRE(fs::equivalent(fs::path(seq->dir_path().c_str()), root));
}

TEST_CASE("sqlite3_sequence lifecycle - deferred removal waits for the last handle",
    "[sqlite3_sequence_lifecycle]")
{
    SeqTempDir tmp;
    const fs::path root = tmp.path / "seq";
    const fs::path db = node_file(root, 1);

    auto seq = std::make_shared<seq_t>();
    require_seq_ok(seq->set_dir_path(mm_from(root.string())));
    seq->set_open_after_create_table_cb(create_table_cb);

    mmbkpp::strg::sqlite3_hdl_sptr rw_hdl;
    mmbkpp::strg::sqlite3_hdl_sptr ro_hdl;
    {
        auto r = seq->get_rw_hdl(0, 1);
        REQUIRE(r.has_value());
        rw_hdl = r.value();
        auto r2 = seq->get_ro_hdl(0, 1);
        REQUIRE(r2.has_value());
        ro_hdl = r2.value();
    }
    REQUIRE(fs::exists(db));

    auto cleaned = seq->try_clean_dir_by_removing_out_of_range(2, MMINT_MAX);
    REQUIRE(cleaned.has_value());
    REQUIRE(cleaned.value() == 1);

    // An open business handle defers the file removal.
    REQUIRE(fs::exists(db));

    rw_hdl.reset();
    REQUIRE(fs::exists(db));

    ro_hdl.reset();
    REQUIRE(!fs::exists(db));
}

TEST_CASE("sqlite3_sequence lifecycle - set_dir_path_and_move relocates node files",
    "[sqlite3_sequence_lifecycle]")
{
    SeqTempDir tmp;
    const fs::path src = tmp.path / "src";
    const fs::path dst = tmp.path / "dst";

    auto seq = std::make_shared<seq_t>();
    require_seq_ok(seq->set_dir_path(mm_from(src.string())));
    seq->set_open_after_create_table_cb(create_table_cb);

    {
        auto rw = seq->get_rw_hdl(0, 1);
        REQUIRE(rw.has_value());
        require_seq_ok(rw.value()->do_write(
            "INSERT INTO data (id, v) VALUES (1, 'moved-value')"));
    }
    REQUIRE(fs::exists(node_file(src, 1)));

    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    REQUIRE(seq->dir_path() == mm_from(dst.string()));
    REQUIRE(!fs::exists(node_file(src, 1)));
    REQUIRE(fs::exists(node_file(dst, 1)));

    auto ro = seq->get_ro_hdl(0, 1);
    REQUIRE(ro.has_value());
    REQUIRE(read_value(ro.value()) == "moved-value");
}

namespace {
struct SequenceFixture {
    SeqTempDir tmp;
    fs::path src = tmp.path / "src";
    fs::path dst = tmp.path / "dst";
    std::shared_ptr<seq_t> seq = std::make_shared<seq_t>();

    SequenceFixture()
    {
        require_seq_ok(seq->set_dir_path(mm_from(src.string())));
        seq->set_open_after_create_table_cb(create_table_cb);
    }

    mmbkpp::strg::sqlite3_hdl_sptr write(int id = 1)
    {
        auto r = seq->get_rw_hdl(0, id);
        REQUIRE(r.has_value());
        require_seq_ok(r.value()->do_write("INSERT INTO data VALUES(1,'original')"));
        return r.value();
    }
};

void check_copy(const fs::path& path, const std::string& expected)
{
    auto r = mmbkpp::strg::sqlite3_hdl::open_to_shared(path.string().c_str(), SQLITE_OPEN_READONLY);
    REQUIRE(r.has_value());
    REQUIRE(read_value(r.value()) == expected);
    std::string integrity;
    require_seq_ok(r.value()->do_read("PRAGMA integrity_check", [&](int, char** v, char**) {
        integrity = v[0];
        return 0;
    }));
    REQUIRE(integrity == "ok");
}
} // namespace

TEST_CASE_METHOD(SequenceFixture, "sequence handles signed and full width ids", "[sqlite3_sequence_lifecycle]")
{
    auto r = seq->get_rw_hdl(-7, MMINT_MAX);
    REQUIRE(r.has_value());
    require_seq_ok(r.value()->do_write("INSERT INTO data VALUES(1,'edge')"));
    r.value().reset();
    require_seq_ok(seq->copy_all_to_path(mm_from(dst.string())));
    auto path = seq_t::make_filepath(mm_from(dst.string()), "node", "db", -7, MMINT_MAX);
    check_copy(mm_to<memepp::native_string>(path), "edge");
}

TEST_CASE_METHOD(SequenceFixture, "migration clears empty cached indexes", "[sqlite3_sequence_lifecycle]")
{
    write();
    auto r = seq->try_clean_dir_by_removing_out_of_range(1);
    REQUIRE(r.has_value());
    REQUIRE(r.value() == 1);
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    write(2);
    REQUIRE(fs::exists(node_file(dst, 2)));
    REQUIRE_FALSE(fs::exists(node_file(src, 2)));
}

TEST_CASE_METHOD(SequenceFixture, "cached open recovers after initialization fails", "[sqlite3_sequence_lifecycle]")
{
    write();
    seq->set_max_hdl_count(0);
    REQUIRE(seq->check_hdl_limit_and_clean().has_value());
    seq->set_open_after_create_table_cb([](const auto&, const auto&, auto, auto) {
        throw std::runtime_error("temporary failure");
    });
    REQUIRE_FALSE(seq->get_rw_hdl(0, 1, false).has_value());
    seq->set_open_after_create_table_cb(create_table_cb);
    auto rw = seq->get_rw_hdl(0, 1, false);
    REQUIRE(rw.has_value());
    REQUIRE(read_value(rw.value()) == "original");
}

TEST_CASE_METHOD(SequenceFixture, "busy WAL checkpoint is not counted as completed", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    REQUIRE(sqlite3_busy_timeout(rw->native(), 0) == SQLITE_OK);
    auto reader = mmbkpp::strg::sqlite3_hdl::open_to_shared(
        node_file(src, 1).string().c_str(), SQLITE_OPEN_READONLY);
    REQUIRE(reader.has_value());
    REQUIRE(sqlite3_exec(reader.value()->native(), "BEGIN", nullptr, nullptr, nullptr) == SQLITE_OK);
    REQUIRE(read_value(reader.value()) == "original");
    require_seq_ok(rw->do_write("UPDATE data SET v='next'"));
    rw.reset();
    auto r = seq->try_checkpoint_idle_files(0);
    REQUIRE(r.has_value());
    CHECK(r.value() == 0);
    reader.value().reset();
    auto retry = seq->try_checkpoint_idle_files(0);
    REQUIRE(retry.has_value());
    REQUIRE(retry.value() == 1);
    check_copy(node_file(src, 1), "next");
}

TEST_CASE_METHOD(SequenceFixture, "cleanup logs and respects descending node order", "[sqlite3_sequence_lifecycle]")
{
    write(1);
    auto big = write(2);
    require_seq_ok(big->do_write("CREATE TABLE payload AS SELECT zeroblob(262144) AS bytes"));
    big.reset();
    seq->set_max_hdl_count(0);
    REQUIRE(seq->check_hdl_limit_and_clean().has_value());
    bool traced = false;
    seq->set_log_cb([&](auto level, const auto&) { traced |= level == seq_t::level_t::trace; });
    seq->set_max_kb(64);
    auto r = seq->try_clean_dir_to_limit(seq_t::sort_t::node_desc);
    REQUIRE(r.has_value());
    CHECK(traced);
    REQUIRE(r.value() == 1);
    REQUIRE_FALSE(fs::exists(node_file(src, 2)));
    check_copy(node_file(src, 1), "original");
}

TEST_CASE_METHOD(SequenceFixture, "deferred migration waits for both handles after owner destruction", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    auto ro = seq->get_ro_hdl(0, 1).value();
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    seq.reset();
    rw.reset();
    CHECK_FALSE(fs::exists(node_file(dst, 1)));
    REQUIRE(read_value(ro) == "original");
    ro.reset();
    check_copy(node_file(dst, 1), "original");
    REQUIRE_FALSE(fs::exists(node_file(src, 1)));
}

TEST_CASE_METHOD(SequenceFixture, "copy reports a known conflict before deferring", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    fs::create_directories(node_file(dst, 1));
    CHECK_FALSE(seq->copy_all_to_path(mm_from(dst.string())).ok());
    CHECK(seq->get_rw_hdl(0, 1, false).has_value());
    REQUIRE(fs::is_directory(node_file(dst, 1)));
}

TEST_CASE_METHOD(SequenceFixture, "migration cannot detach a node while opening it", "[sqlite3_sequence_lifecycle]")
{
    bool refused = false;
    seq->set_open_after_create_table_cb([&](const auto& h, const auto& table, auto i, auto n) {
        refused = !seq->set_dir_path_and_move(mm_from(dst.string())).ok();
        create_table_cb(h, table, i, n);
    });
    auto rw = write();
    REQUIRE(refused);
    rw.reset();
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    check_copy(node_file(dst, 1), "original");
}

TEST_CASE_METHOD(SequenceFixture, "sequence scans only its own canonical nodes", "[sqlite3_sequence_lifecycle]")
{
    write();
    seq.reset();
    const auto foreign = index_dir(src) / "report.2024.db";
    const auto bad = index_dir(src) / "node.000000000000002x.db";
    const auto other = src / "unrelated" / node_file(src, 1).filename();
    fs::create_directories(other.parent_path());
    for (const auto& path : {foreign, bad, other})
        fs::copy_file(node_file(src, 1), path);

    seq = std::make_shared<seq_t>();
    require_seq_ok(seq->set_dir_path(mm_from(src.string())));
    SECTION("range cleanup") {
        auto r = seq->try_clean_dir_by_removing_out_of_range(3000);
        REQUIRE(r.has_value());
        CHECK(r.value() == 1);
        CHECK_FALSE(fs::exists(node_file(src, 1)));
    }
    SECTION("capacity counts only the managed set") {
        seq->set_max_kb(static_cast<mmint_t>(fs::file_size(node_file(src, 1)) / 1024));
        auto r = seq->try_clean_dir_to_limit();
        REQUIRE(r.has_value());
        CHECK(r.value() == 0);
        CHECK(fs::exists(node_file(src, 1)));
    }
    SECTION("copy") {
        require_seq_ok(seq->copy_all_to_path(mm_from(dst.string())));
        check_copy(node_file(dst, 1), "original");
        CHECK_FALSE(fs::exists(index_dir(dst) / foreign.filename()));
        CHECK_FALSE(fs::exists(index_dir(dst) / bad.filename()));
        CHECK_FALSE(fs::exists(dst / "unrelated"));
    }
    SECTION("move") {
        require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
        check_copy(node_file(dst, 1), "original");
    }
    CHECK(fs::exists(foreign));
    CHECK(fs::exists(bad));
    CHECK(fs::exists(other));
}

TEST_CASE_METHOD(SequenceFixture, "sequence recognizes its own dotted prefix and suffix", "[sqlite3_sequence_lifecycle]")
{
    seq->set_file_prefix("part.a");
    seq->set_file_suffix("sqlite.db");
    write();
    require_seq_ok(seq->copy_all_to_path(mm_from(dst.string())));
    check_copy(index_dir(dst) / "part.a.0000000000000001.sqlite.db", "original");
    auto r = seq->try_clean_dir_by_removing_out_of_range(2);
    REQUIRE(r.has_value());
    REQUIRE(r.value() == 1);
}

TEST_CASE_METHOD(SequenceFixture, "deferred copies survive detachment and wait for the last close", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    auto ro = seq->get_ro_hdl(0, 1).value();
    const auto second = tmp.path / "second";
    require_seq_ok(seq->copy_all_to_path(mm_from(dst.string())));
    require_seq_ok(seq->copy_all_to_path(mm_from(second.string())));
    SECTION("owner destroyed") { seq.reset(); }
    SECTION("directory switched") { require_seq_ok(seq->set_dir_path(mm_from((tmp.path / "new").string()))); }
    ro.reset();
    CHECK_FALSE(fs::exists(node_file(dst, 1)));
    require_seq_ok(rw->do_write("UPDATE data SET v='last'"));
    rw.reset();
    check_copy(node_file(dst, 1), "last");
    check_copy(node_file(second, 1), "last");
}

TEST_CASE_METHOD(SequenceFixture, "pending migration cannot be redirected by another migration", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    auto next = tmp.path / "next";
    REQUIRE_FALSE(seq->set_dir_path_and_move(mm_from(next.string())).ok());
    REQUIRE(seq->dir_path() == mm_from(dst.string()));
    rw.reset();
    check_copy(node_file(dst, 1), "original");
    require_seq_ok(seq->set_dir_path_and_move(mm_from(next.string())));
    check_copy(node_file(next, 1), "original");
}

TEST_CASE_METHOD(SequenceFixture, "a delayed move conflict can be retried after the last close", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    fs::create_directory(node_file(dst, 1));
    rw.reset();
    REQUIRE(fs::exists(node_file(src, 1)));
    REQUIRE_FALSE(seq->set_dir_path_and_move(mm_from(dst.string())).ok());
    REQUIRE(fs::remove(node_file(dst, 1)));
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    check_copy(node_file(dst, 1), "original");
    REQUIRE_FALSE(fs::exists(node_file(src, 1)));
}

TEST_CASE_METHOD(SequenceFixture, "cache eviction cannot orphan a live handle or its copy", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    seq->set_max_hdl_count(0);
    REQUIRE(seq->check_hdl_limit_and_clean().has_value());
    auto again = seq->get_rw_hdl(0, 1, false);
    REQUIRE(again.has_value());
    REQUIRE(again.value() == rw);
    again.value().reset();
    require_seq_ok(seq->copy_all_to_path(mm_from(dst.string())));
    seq.reset();
    rw.reset();
    check_copy(node_file(dst, 1), "original");
}

TEST_CASE_METHOD(SequenceFixture, "non-creating lookup leaves missing directories alone", "[sqlite3_sequence_lifecycle]")
{
    REQUIRE_FALSE(seq->get_ro_hdl(0, 1).has_value());
    CHECK_FALSE(fs::exists(src));
    REQUIRE_FALSE(seq->get_rw_hdl(0, 1, false).has_value());
    CHECK_FALSE(fs::exists(src));
}

TEST_CASE_METHOD(SequenceFixture, "invalid capacity cannot purge the sequence", "[sqlite3_sequence_lifecycle]")
{
    write();
    seq->set_max_kb(-1);
    auto r = seq->try_clean_dir_to_limit();
    CHECK(r.has_error());
    REQUIRE(fs::exists(node_file(src, 1)));
    check_copy(node_file(src, 1), "original");
}

TEST_CASE_METHOD(SequenceFixture, "capacity cleanup uses actual file sizes in requested order", "[sqlite3_sequence_lifecycle]")
{
    auto big = write(1);
    require_seq_ok(big->do_write("CREATE TABLE payload AS SELECT zeroblob(262144) AS bytes"));
    big.reset();
    write(2);
    write(3);
    seq.reset();
    seq = std::make_shared<seq_t>();
    require_seq_ok(seq->set_dir_path(mm_from(src.string())));
    seq->set_max_kb(64);
    auto r = seq->try_clean_dir_to_limit();
    REQUIRE(r.has_value());
    REQUIRE(r.value() == 1);
    REQUIRE_FALSE(fs::exists(node_file(src, 1)));
    check_copy(node_file(src, 2), "original");
    check_copy(node_file(src, 3), "original");
}

namespace {
// Leave a committed row and a later uncommitted change in a real WAL.
// _Exit bypasses sqlite3_close, sequence callbacks and C++ destructors.
enum class child_mode { wal, move, probe, read, write, blocked };
constexpr const char* child_modes[] = {"exit-wal", "exit-moving", "exit-probe",
    "share-read", "share-write", "share-blocked"};

[[noreturn]] void exit_worker(const fs::path& root, child_mode mode)
{
    auto seq = std::make_shared<seq_t>();
    if (!seq->set_dir_path(mm_from((root / "src").string())).ok())
        std::_Exit(1);
    if (mode == child_mode::read || mode == child_mode::write || mode == child_mode::blocked) {
        auto ro = seq->get_ro_hdl(0, 1);
        auto rw = seq->get_rw_hdl(0, 1, false);
        if (mode == child_mode::blocked)
            std::_Exit(!ro && !rw ? 73 : 11);
        if (!ro || !rw)
            std::_Exit(12);
        std::string value;
        auto e = ro.value()->do_read("SELECT v FROM data WHERE id=1", [&](int, char** row, char**) {
            value = row[0];
            return 0;
        });
        if (!e.ok() || value != "original")
            std::_Exit(13);
        auto db = rw.value()->native();
        sqlite3_busy_timeout(db, 0);
        int rc = sqlite3_exec(db, "UPDATE data SET v='child'", nullptr, nullptr, nullptr);
        if (rc != (mode == child_mode::read ? SQLITE_BUSY : SQLITE_OK))
            std::_Exit(14);
        if (seq->try_clean_dir_by_removing_out_of_range(1).has_value())
            std::_Exit(15);
        std::_Exit(73);
    }
    if (mode == child_mode::probe) {
#ifdef _WIN32
        // Exercise first-time initialization in this child only.
        if (!SetEnvironmentVariableW(L"TMP", root.c_str()) ||
            !SetEnvironmentVariableW(L"TEMP", root.c_str()))
            std::_Exit(7);
        std::promise<void> start;
        auto gate = start.get_future().share();
        std::vector<std::future<bool>> workers;
        for (int i = 0; i < 8; ++i)
            workers.emplace_back(std::async(std::launch::async, [gate] {
                gate.wait();
                return seq_t::global_init().ok();
            }));
        start.set_value();
        for (auto& worker : workers)
            if (!worker.get())
                std::_Exit(8);
        if (!fs::is_directory(root / "sqlite3_sequence_temp"))
            std::_Exit(9);
#endif
        auto copy = seq->copy_all_to_path(mm_from((root / "dst").string()));
        std::_Exit(copy.ok() ? 6 : 73);
    }
    auto result = seq->get_rw_hdl(0, 1);
    if (!result)
        std::_Exit(2);
    auto rw = result.value();
    if (!rw->do_write("CREATE TABLE data(id INTEGER PRIMARY KEY, v TEXT);"
                      "INSERT INTO data VALUES(1,'committed');").ok())
        std::_Exit(3);
    if (mode == child_mode::move && !seq->set_dir_path_and_move(mm_from((root / "dst").string())).ok())
        std::_Exit(4);
    if (!rw->do_write("BEGIN; UPDATE data SET v='uncommitted'").ok())
        std::_Exit(5);
    std::_Exit(73);
}

void run_exit_child(const fs::path& root, child_mode mode)
{
    const auto flag = root / child_modes[static_cast<unsigned>(mode)];
    REQUIRE(fs::create_directory(flag));
#ifdef _WIN32
    // Use a separate working directory, without changing the parent's cwd.
    wchar_t exe[32768]{};
    auto len = GetModuleFileNameW(nullptr, exe, 32768);
    REQUIRE(len > 0);
    REQUIRE(len < 32768);
    wchar_t args[] = L"sequence-test [seq_crash_child]";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    REQUIRE(CreateProcessW(exe, args, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
        nullptr, root.c_str(), &startup, &child));
    CloseHandle(child.hThread);
    auto wait = WaitForSingleObject(child.hProcess, 20000);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(child.hProcess, 10);
        WaitForSingleObject(child.hProcess, 5000);
    }
    DWORD code = 0;
    auto ok = GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess);
    REQUIRE(wait == WAIT_OBJECT_0);
    REQUIRE(ok);
    REQUIRE(code == 73);
#else
    auto pid = fork();
    if (!pid) {
#if defined(__linux__) && (defined(__x86_64__) || defined(__i386__))
        // A fresh executable must not inherit the parent's SQLite state or
        // a reference to its open file description when testing flock.
        if (::chdir(root.c_str()) == 0)
            ::execl("/proc/self/exe", "sequence-test", "[seq_crash_child]", static_cast<char*>(nullptr));
        std::_Exit(16);
#else
        exit_worker(root, mode);
#endif
    }
    REQUIRE(pid > 0);
    int status = 0;
    REQUIRE(waitpid(pid, &status, 0) == pid);
    REQUIRE(WIFEXITED(status));
    int code = WEXITSTATUS(status);
    REQUIRE(code == 73);
#endif
    REQUIRE(fs::remove(flag));
    REQUIRE(fs::file_size(node_file(root / "src", 1).string() + "-wal") > 0);
}
} // namespace

#if defined(_WIN32) || defined(__linux__)
TEST_CASE("sqlite3_sequence abnormal exit worker", "[.][seq_crash_child]")
{
    auto root = fs::current_path();
    for (unsigned i = 0; i < sizeof(child_modes) / sizeof(*child_modes); ++i)
        if (fs::is_directory(root / child_modes[i]))
            exit_worker(root, static_cast<child_mode>(i));
}
#endif

namespace {
std::shared_ptr<seq_t> peer_at(const fs::path& root)
{
    auto peer = std::make_shared<seq_t>();
    require_seq_ok(peer->set_dir_path(mm_from(root.string())));
    return peer;
}
} // namespace

TEST_CASE_METHOD(SequenceFixture, "separate sequences share readers and serialize writes in SQLite", "[sqlite3_sequence_lifecycle][seq_locks]")
{
    auto first = write();
    auto peer = peer_at(src);
    auto reader = peer->get_ro_hdl(0, 1);
    REQUIRE(reader.has_value());
    auto writer = peer->get_rw_hdl(0, 1, false);
    REQUIRE(writer.has_value());
    REQUIRE(writer.value()->native() != first->native());
    REQUIRE(sqlite3_busy_timeout(writer.value()->native(), 0) == SQLITE_OK);
    require_seq_ok(first->do_write("BEGIN IMMEDIATE; UPDATE data SET v='uncommitted'"));
    REQUIRE(read_value(reader.value()) == "original");
    REQUIRE(sqlite3_exec(writer.value()->native(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_BUSY);
    require_seq_ok(first->do_write("COMMIT"));
    REQUIRE(read_value(reader.value()) == "uncommitted");
    require_seq_ok(writer.value()->do_write("UPDATE data SET v='second'"));
    REQUIRE(read_value(first) == "second");
}

TEST_CASE_METHOD(SequenceFixture, "concurrent creators can open the same new database", "[sqlite3_sequence_lifecycle][seq_locks]")
{
    // Share a start gate but no sequence cache. Keep the handles until all
    // opens finish, then check that they see the same committed row.
    for (int id = 1; id <= 12; ++id) {
        std::promise<void> start;
        auto gate = start.get_future().share();
        using handle = mmbkpp::strg::sqlite3_hdl_sptr;
        std::vector<std::future<handle>> jobs;
        for (int i = 0; i < 10; ++i) {
            auto instance = peer_at(src);
            jobs.emplace_back(std::async(std::launch::async, [instance, gate, id] {
                gate.wait();
                auto result = instance->get_rw_hdl(0, id);
                if (!result)
                    throw std::runtime_error(fmt::format("node {} open error {}", id, result.error().code()));
                return result.value();
            }));
        }
        start.set_value();
        std::vector<handle> handles;
        for (auto& job : jobs)
            handles.push_back(job.get());
        require_seq_ok(handles.front()->do_write("CREATE TABLE data(id INTEGER PRIMARY KEY, v TEXT);"
                                                 "INSERT INTO data VALUES(1,'created')"));
        for (const auto& h : handles)
            REQUIRE(read_value(h) == "created");
    }
}

TEST_CASE_METHOD(SequenceFixture, "a failed upgrade preserves every live shared lock", "[sqlite3_sequence_lifecycle][seq_locks]")
{
    auto first = write();
    auto peer = peer_at(src);
    auto ro = peer->get_ro_hdl(0, 1);
    REQUIRE(ro.has_value());
    SECTION("copy") { REQUIRE_FALSE(seq->copy_all_to_path(mm_from(dst.string())).ok()); }
    SECTION("move") { REQUIRE_FALSE(seq->set_dir_path_and_move(mm_from(dst.string())).ok()); }
    SECTION("range cleanup") { REQUIRE(seq->try_clean_dir_by_removing_out_of_range(1).has_error()); }
    SECTION("capacity cleanup") {
        seq->set_max_kb(0);
        REQUIRE(seq->try_clean_dir_to_limit().has_error());
    }
    REQUIRE(read_value(ro.value()) == "original");
    ro.value().reset();
    peer.reset();
    // flock conversions can drop LOCK_SH on failure. The remaining owner
    // must still exclude an unrelated raw file operation.
    std::error_code ec;
    seq_t::copy_sqlite_file(node_file(src, 1), tmp.path / "raw.db", ec);
    REQUIRE(ec);
    REQUIRE_FALSE(fs::exists(tmp.path / "raw.db"));
    REQUIRE_FALSE(fs::exists(node_file(dst, 1)));
    REQUIRE(seq->dir_path() == mm_from(src.string()));
    require_seq_ok(first->do_write("UPDATE data SET v='intact'"));
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    first.reset();
    check_copy(node_file(dst, 1), "intact");
}

TEST_CASE_METHOD(SequenceFixture, "a queued file operation excludes new readers and writers of this node only", "[sqlite3_sequence_lifecycle][seq_locks]")
{
    auto first = write();
    auto peer = peer_at(src);
    bool remove = false;
    SECTION("move") { require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string()))); }
    SECTION("copy") {
        require_seq_ok(seq->copy_all_to_path(mm_from(dst.string())));
        require_seq_ok(seq->copy_all_to_path(mm_from(dst.string())));
    }
    SECTION("remove") {
        remove = true;
        REQUIRE(seq->try_clean_dir_by_removing_out_of_range(1).has_value());
    }
    REQUIRE_FALSE(peer->get_ro_hdl(0, 1).has_value());
    REQUIRE_FALSE(peer->get_rw_hdl(0, 1, false).has_value());
    REQUIRE(peer->get_rw_hdl(0, 2).has_value());
    require_seq_ok(first->do_write("UPDATE data SET v='last'"));
    first.reset();
    if (remove)
        REQUIRE_FALSE(fs::exists(node_file(src, 1)));
    else
        check_copy(node_file(dst, 1), "last");
}

TEST_CASE_METHOD(SequenceFixture, "a later busy node cannot leave an earlier deletion scheduled", "[sqlite3_sequence_lifecycle][seq_locks]")
{
    auto first = write(1);
    write(2);
    auto peer = peer_at(src);
    auto reader = peer->get_ro_hdl(0, 2);
    REQUIRE(reader.has_value());
    seq->set_max_kb(0);
    REQUIRE(seq->try_clean_dir_to_limit(seq_t::sort_t::node_asc).has_error());
    auto still_open = seq->get_ro_hdl(0, 1);
    CHECK(still_open.has_value());
    first.reset();
    REQUIRE(fs::exists(node_file(src, 1)));
    REQUIRE(read_value(reader.value()) == "original");
    reader.value().reset();
    peer.reset();
    seq.reset();
    check_copy(node_file(src, 1), "original");
}

TEST_CASE_METHOD(SequenceFixture, "a failed multi-node transfer restores the earlier shared leases", "[sqlite3_sequence_lifecycle][seq_locks]")
{
    auto left = write(1);
    auto right = write(2);
    auto peer = peer_at(src);
    REQUIRE(peer->get_ro_hdl(0, 2).has_value());
    REQUIRE_FALSE(seq->set_dir_path_and_move(mm_from(dst.string())).ok());
    auto after = peer_at(src);
    REQUIRE(after->get_ro_hdl(0, 1).has_value());
    REQUIRE(after->get_ro_hdl(0, 2).has_value());
    after.reset();
    peer.reset();
    left.reset();
    right.reset();
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    check_copy(node_file(dst, 1), "original");
    check_copy(node_file(dst, 2), "original");
}

TEST_CASE_METHOD(SequenceFixture, "concurrent upgrades cannot steal another sequence's database", "[sqlite3_sequence_lifecycle][seq_locks]")
{
    auto first = write();
    auto peer = peer_at(src);
    auto second = peer->get_rw_hdl(0, 1, false);
    REQUIRE(second.has_value());
    auto second_dst = tmp.path / "other";
    for (int i = 0; i < 12; ++i) {
        std::promise<void> start;
        auto gate = start.get_future().share();
        auto job = std::async(std::launch::async, [&] {
            gate.wait();
            return peer->copy_all_to_path(mm_from(second_dst.string())).ok();
        });
        start.set_value();
        bool moved = seq->set_dir_path_and_move(mm_from(dst.string())).ok();
        bool copied = job.get();
        REQUIRE_FALSE(moved);
        REQUIRE_FALSE(copied);
    }
    require_seq_ok(second.value()->do_write("UPDATE data SET v='survived'"));
    REQUIRE(read_value(first) == "survived");
    REQUIRE_FALSE(fs::exists(node_file(dst, 1)));
    REQUIRE_FALSE(fs::exists(node_file(second_dst, 1)));
}

#ifdef __linux__
TEST_CASE_METHOD(SequenceFixture, "Linux flock remains shared across contention and is released at last close", "[sqlite3_sequence_lifecycle][seq_locks]")
{
    auto first = write();
    auto lease_path = node_file(src, 1).string() + ".seq-lock";
    int fd = ::open(lease_path.c_str(), O_RDWR | O_CLOEXEC);
    REQUIRE(fd >= 0);
    struct Close { int fd; ~Close() { ::close(fd); } } close{fd};
    REQUIRE(::flock(fd, LOCK_SH | LOCK_NB) == 0);
    REQUIRE_FALSE(seq->copy_all_to_path(mm_from(dst.string())).ok());
    REQUIRE(::flock(fd, LOCK_UN) == 0);
    REQUIRE(::flock(fd, LOCK_EX | LOCK_NB) == -1);
    REQUIRE(errno == EWOULDBLOCK);
    seq.reset();
    REQUIRE(::flock(fd, LOCK_EX | LOCK_NB) == -1);
    first.reset();
    REQUIRE(::flock(fd, LOCK_EX | LOCK_NB) == 0);
    REQUIRE_FALSE(peer_at(src)->get_ro_hdl(0, 1).has_value());
    REQUIRE(::flock(fd, LOCK_UN) == 0);
    check_copy(node_file(src, 1), "original");
}
#endif

TEST_CASE_METHOD(SequenceFixture, "a second process reads a WAL snapshot and commits after rollback", "[sqlite3_sequence_lifecycle][seq_locks]")
{
    auto first = write();
    require_seq_ok(first->do_write("BEGIN IMMEDIATE; UPDATE data SET v='not committed'"));
    run_exit_child(tmp.path, child_mode::read);
    require_seq_ok(first->do_write("ROLLBACK"));
    run_exit_child(tmp.path, child_mode::write);
    REQUIRE(read_value(first) == "child");
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    run_exit_child(tmp.path, child_mode::blocked);
    first.reset();
    check_copy(node_file(dst, 1), "child");
}

TEST_CASE_METHOD(SequenceFixture, "a child process cannot copy a live node", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    run_exit_child(tmp.path, child_mode::probe);
    REQUIRE_FALSE(fs::exists(node_file(dst, 1)));
    REQUIRE(read_value(rw) == "original");
}

TEST_CASE_METHOD(SequenceFixture, "restart recovers only committed WAL changes", "[sqlite3_sequence_lifecycle]")
{
    run_exit_child(tmp.path, child_mode::wal);
    auto rw = seq->get_rw_hdl(0, 1, false);
    REQUIRE(rw.has_value());
    REQUIRE(read_value(rw.value()) == "committed");
}

TEST_CASE_METHOD(SequenceFixture, "interrupted WAL quarantine cannot silently lose commits", "[sqlite3_sequence_lifecycle]")
{
    run_exit_child(tmp.path, child_mode::wal);
    const auto db = node_file(src, 1);
    const auto wal = db.string() + "-wal";
    const auto saved = wal + ".removing";
    // On-disk state between quarantining the WAL and unlinking the main file.
    fs::rename(wal, saved);
    SECTION("open") {
        seq->set_open_after_create_table_cb({});
        auto rw = seq->get_rw_hdl(0, 1, false);
        REQUIRE_FALSE(rw.has_value());
    }
    SECTION("remove") {
        auto r = seq->try_clean_dir_by_removing_out_of_range(1);
        REQUIRE(r.has_error());
    }
    SECTION("copy") { REQUIRE_FALSE(seq->copy_all_to_path(mm_from(dst.string())).ok()); }
    SECTION("move") { REQUIRE_FALSE(seq->set_dir_path_and_move(mm_from(dst.string())).ok()); }
    REQUIRE(fs::exists(db));
    REQUIRE_FALSE(fs::exists(wal));
    REQUIRE_FALSE(fs::exists(node_file(dst, 1)));
    fs::rename(saved, wal);
    check_copy(db, "committed");
}

TEST_CASE_METHOD(SequenceFixture, "restart cannot create an empty database over a pending move", "[sqlite3_sequence_lifecycle]")
{
    run_exit_child(tmp.path, child_mode::move);
    auto other = std::make_shared<seq_t>();
    require_seq_ok(other->set_dir_path(mm_from(dst.string())));
    REQUIRE_FALSE(other->get_rw_hdl(0, 1, true).has_value());
    REQUIRE_FALSE(fs::exists(node_file(dst, 1)));
    // A different source must not take over the interrupted transfer.
    auto different = std::make_shared<seq_t>();
    require_seq_ok(different->set_dir_path(mm_from((tmp.path / "different").string())));
    REQUIRE(different->get_rw_hdl(0, 1).has_value());
    REQUIRE_FALSE(different->set_dir_path_and_move(mm_from(dst.string())).ok());
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    check_copy(node_file(dst, 1), "committed");
    REQUIRE_FALSE(fs::exists(node_file(src, 1)));
}

TEST_CASE_METHOD(SequenceFixture, "an interrupted destination cannot be silently exported as empty", "[sqlite3_sequence_lifecycle]")
{
    run_exit_child(tmp.path, child_mode::move);
    auto restarted = std::make_shared<seq_t>();
    require_seq_ok(restarted->set_dir_path(mm_from(dst.string())));
    auto next = mm_from((tmp.path / "next").string());
    CHECK_FALSE(restarted->copy_all_to_path(next).ok());
    CHECK_FALSE(restarted->set_dir_path_and_move(next).ok());
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    check_copy(node_file(dst, 1), "committed");
}

TEST_CASE_METHOD(SequenceFixture, "stack owned sequences retire moved nodes on final close", "[sqlite3_sequence_lifecycle]")
{
    seq_t local;
    require_seq_ok(local.set_dir_path(mm_from(src.string())));
    local.set_open_after_create_table_cb(create_table_cb);
    auto rw = local.get_rw_hdl(0, 1);
    REQUIRE(rw.has_value());
    require_seq_ok(rw.value()->do_write("INSERT INTO data VALUES(1,'original')"));
    require_seq_ok(local.set_dir_path_and_move(mm_from(dst.string())));
    rw.value().reset();
    auto ro = local.get_ro_hdl(0, 1);
    REQUIRE(ro.has_value());
    REQUIRE(read_value(ro.value()) == "original");
}

TEST_CASE_METHOD(SequenceFixture, "concurrent writers retain every committed row under cache eviction", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    seq->set_max_hdl_count(0);
    std::promise<void> start;
    auto gate = start.get_future().share();
    std::vector<std::future<bool>> workers;
    for (int i = 0; i < 4; ++i) {
        workers.emplace_back(std::async(std::launch::async, [&, gate] {
            gate.wait();
            for (int j = 0; j < 25; ++j) {
                auto h = seq->get_rw_hdl(0, 1, false);
                if (!h || h.value() != rw ||
                    !h.value()->do_write("INSERT INTO data(v) VALUES('parallel')").ok())
                    return false;
                if (!seq->check_hdl_limit_and_clean())
                    return false;
            }
            return true;
        }));
    }
    start.set_value();
    for (auto& worker : workers)
        REQUIRE(worker.get());
    require_seq_ok(seq->copy_all_to_path(mm_from(dst.string())));
    rw.reset();
    check_copy(node_file(dst, 1), "original");
    auto copy = mmbkpp::strg::sqlite3_hdl::open_to_shared(node_file(dst, 1).string().c_str(), SQLITE_OPEN_READONLY);
    REQUIRE(copy.has_value());
    std::string rows;
    require_seq_ok(copy.value()->do_read("SELECT count(*) FROM data WHERE v='parallel'", [&](int, char** values, char**) {
        rows = values[0];
        return 0;
    }));
    REQUIRE(rows == "100");
}

TEST_CASE_METHOD(SequenceFixture, "incomplete replacement or orphan WAL blocks automatic creation", "[sqlite3_sequence_lifecycle]")
{
    write();
    seq->set_max_hdl_count(0);
    REQUIRE(seq->check_hdl_limit_and_clean().has_value());
    auto db = node_file(src, 1);
    fs::path prior;
    SECTION("backup") { prior = db.string() + ".bak"; }
    SECTION("orphan WAL") { prior = db.string() + "-wal"; }
    fs::rename(db, prior);
    REQUIRE_FALSE(seq->get_rw_hdl(0, 1, true).has_value());
    REQUIRE_FALSE(fs::exists(db));
    fs::rename(prior, db);
    check_copy(db, "original");
}

TEST_CASE_METHOD(SequenceFixture, "another opener cannot claim a queued transfer destination", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    SECTION("move") { require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string()))); }
    SECTION("copy") { require_seq_ok(seq->copy_all_to_path(mm_from(dst.string()))); }
    auto other = std::make_shared<seq_t>();
    require_seq_ok(other->set_dir_path(mm_from(dst.string())));
    auto contender = std::async(std::launch::async, [&] {
        return other->get_rw_hdl(0, 1).has_value();
    });
    REQUIRE_FALSE(contender.get());
    require_seq_ok(rw->do_write("UPDATE data SET v='last'"));
    rw.reset();
    check_copy(node_file(dst, 1), "last");
}

TEST_CASE_METHOD(SequenceFixture, "directory round trip cannot bypass outstanding removal", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    auto r = seq->try_clean_dir_by_removing_out_of_range(1);
    REQUIRE(r.has_value());
    REQUIRE(r.value() == 1);
    require_seq_ok(seq->set_dir_path(mm_from(dst.string())));
    require_seq_ok(seq->set_dir_path(mm_from(src.string())));
    auto contender = std::async(std::launch::async, [&] {
        return seq->get_rw_hdl(0, 1).has_value();
    });
    REQUIRE_FALSE(contender.get());
    rw.reset();
    REQUIRE_FALSE(fs::exists(node_file(src, 1)));
    REQUIRE(seq->get_rw_hdl(0, 1).has_value());
}

TEST_CASE_METHOD(SequenceFixture, "second instance cannot copy a node with a live writer", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    auto other = std::make_shared<seq_t>();
    require_seq_ok(other->set_dir_path(mm_from(src.string())));
    auto copy = std::async(std::launch::async, [&] {
        return other->copy_all_to_path(mm_from(dst.string())).ok();
    });
    REQUIRE_FALSE(copy.get());
    REQUIRE_FALSE(fs::exists(node_file(dst, 1)));
    rw.reset();
    seq.reset();
    require_seq_ok(other->copy_all_to_path(mm_from(dst.string())));
    check_copy(node_file(dst, 1), "original");
}

TEST_CASE_METHOD(SequenceFixture, "simultaneous last closes copy once without losing the final write", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    auto ro = seq->get_ro_hdl(0, 1).value();
    require_seq_ok(seq->copy_all_to_path(mm_from(dst.string())));
    require_seq_ok(rw->do_write("UPDATE data SET v='last'"));
    std::atomic<int> errors{0};
    seq->set_log_cb([&](auto level, const auto&) { if (level == seq_t::level_t::error) ++errors; });
    std::promise<void> start;
    auto gate = start.get_future().share();
    std::thread a([&] { gate.wait(); rw.reset(); });
    std::thread b([&] { gate.wait(); ro.reset(); });
    start.set_value();
    a.join();
    b.join();
    REQUIRE(errors.load() == 0);
    check_copy(node_file(dst, 1), "last");
}

TEST_CASE_METHOD(SequenceFixture, "a caller close hook cannot replace sequence cleanup", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    auto observed = std::make_shared<bool>(false);
    rw->set_close_cb([](const std::shared_ptr<void>& data) {
        *std::static_pointer_cast<bool>(data) = true;
    });
    rw->set_userdata(observed);
    require_seq_ok(seq->copy_all_to_path(mm_from(dst.string())));
    rw.reset();
    REQUIRE(*observed);
    check_copy(node_file(dst, 1), "original");
    REQUIRE(seq->get_rw_hdl(0, 1, false).has_value());
}

TEST_CASE_METHOD(SequenceFixture, "a cached handle with an outstanding statement blocks raw operations", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(rw->native(), "SELECT v FROM data", -1, &stmt, nullptr) == SQLITE_OK);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(stmt, sqlite3_finalize);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    rw.reset();
    SECTION("copy") { CHECK_FALSE(seq->copy_all_to_path(mm_from(dst.string())).ok()); }
    SECTION("move") { CHECK_FALSE(seq->set_dir_path_and_move(mm_from(dst.string())).ok()); }
    SECTION("cleanup") { CHECK(seq->try_clean_dir_by_removing_out_of_range(1).has_error()); }
    REQUIRE_FALSE(fs::exists(node_file(dst, 1)));
    REQUIRE(fs::exists(node_file(src, 1)));
    statement.reset();
    require_seq_ok(seq->set_dir_path_and_move(mm_from(dst.string())));
    check_copy(node_file(dst, 1), "original");
}

TEST_CASE_METHOD(SequenceFixture, "pending work waits for a native statement to finish", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    sqlite3_stmt* stmt = nullptr;
    REQUIRE(sqlite3_prepare_v2(rw->native(), "SELECT v FROM data", -1, &stmt, nullptr) == SQLITE_OK);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(stmt, sqlite3_finalize);
    REQUIRE(sqlite3_step(stmt) == SQLITE_ROW);
    bool move = false;
    SECTION("move") { move = true; }
    SECTION("copy") {}
    require_seq_ok(move ? seq->set_dir_path_and_move(mm_from(dst.string()))
                        : seq->copy_all_to_path(mm_from(dst.string())));
    rw.reset();
    CHECK_FALSE(fs::exists(node_file(dst, 1)));
    CHECK_FALSE(seq->get_rw_hdl(0, 1, false).has_value());
    statement.reset();
    check_copy(node_file(dst, 1), "original");
    REQUIRE(seq->get_rw_hdl(0, 1, false).has_value());
}

TEST_CASE_METHOD(SequenceFixture, "a rollback journal must be recovered before transfer", "[sqlite3_sequence_lifecycle]")
{
    auto rw = write();
    require_seq_ok(rw->do_write("PRAGMA journal_mode=DELETE"));
    require_seq_ok(rw->do_write("BEGIN IMMEDIATE; UPDATE data SET v='dirty'"));
    REQUIRE(sqlite3_db_cacheflush(rw->native()) == SQLITE_OK);
    // Snapshot a process interruption after a dirty page was flushed.
    auto src_db = node_file(src, 1);
    auto snap = tmp.path / "snapshot";
    auto db = node_file(snap, 1);
    fs::create_directories(db.parent_path());
    fs::copy_file(src_db, db);
    fs::copy_file(src_db.string() + "-journal", db.string() + "-journal");
    require_seq_ok(rw->do_write("ROLLBACK"));
    auto recovery = std::make_shared<seq_t>();
    require_seq_ok(recovery->set_dir_path(mm_from(snap.string())));
    SECTION("copy") { REQUIRE_FALSE(recovery->copy_all_to_path(mm_from(dst.string())).ok()); }
    SECTION("move") { REQUIRE_FALSE(recovery->set_dir_path_and_move(mm_from(dst.string())).ok()); }
    SECTION("remove") { REQUIRE(recovery->try_clean_dir_by_removing_out_of_range(1).has_error()); }
    REQUIRE_FALSE(fs::exists(node_file(dst, 1)));
    auto opened = recovery->get_rw_hdl(0, 1, false);
    REQUIRE(opened.has_value());
    REQUIRE(read_value(opened.value()) == "original");
}

TEST_CASE_METHOD(SequenceFixture, "failed initializer cannot leak an untracked live writer", "[sqlite3_sequence_lifecycle]")
{
    mmbkpp::strg::sqlite3_hdl_sptr retained;
    seq->set_open_after_create_table_cb([&](const auto& h, auto&&... args) {
        create_table_cb(h, args...);
        retained = h;
        throw std::runtime_error("failed after handoff");
    });
    REQUIRE_FALSE(seq->get_rw_hdl(0, 1).has_value());
    REQUIRE(retained);
    seq->set_open_after_create_table_cb(create_table_cb);
    REQUIRE_FALSE(seq->get_rw_hdl(0, 1).has_value());
    REQUIRE_FALSE(seq->copy_all_to_path(mm_from(dst.string())).ok());
    require_seq_ok(retained->do_write("INSERT INTO data VALUES(1,'saved')"));
    retained.reset();
    auto retry = seq->get_rw_hdl(0, 1, false);
    REQUIRE(retry.has_value());
    REQUIRE(read_value(retry.value()) == "saved");
}
