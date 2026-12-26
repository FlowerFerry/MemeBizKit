#include <catch2/catch.hpp>

#include <mmbkpp/strg/sqlite3_sequence.hpp>

#include <ghc/filesystem.hpp>

#include <atomic>
#include <chrono>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

namespace fs = ghc::filesystem;

namespace {

template <typename _T>
std::string seq_result_desc(const outcome::checked<_T, mgpp::err>& _result)
{
    if (!_result.has_error())
        return "ok";
    return fmt::format("code={} message='{}'",
        static_cast<long long>(_result.error().code()),
        _result.error().message());
}

} // namespace

#define REQUIRE_SEQ_OK(_result_expr) \
    do { \
        const auto& _result_ = (_result_expr); \
        INFO("sequence result: " << seq_result_desc(_result_)); \
        REQUIRE(!_result_.has_error()); \
    } while (0)

// ---------------------------------------------------------------------------
// These tests cover the file-level helpers of sqlite3_sequence: the -wal and
// -shm companions have to travel with the main database file, and a failed
// move has to leave the set where it was.
// ---------------------------------------------------------------------------

namespace {

struct SeqTempDir
{
    fs::path path;

    SeqTempDir()
    {
        auto ts = std::chrono::high_resolution_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("mmbkpp_sqlite3_seq_" + std::to_string(ts));
        fs::create_directories(path);
    }

    ~SeqTempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_text(const fs::path& _path, const std::string& _text)
{
    std::ofstream ofs(_path.native(), std::ios::binary | std::ios::trunc);
    ofs.write(_text.data(), _text.size());
}

std::string read_text(const fs::path& _path)
{
    std::ifstream ifs(_path.native(), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(ifs),
                       std::istreambuf_iterator<char>());
}

// The three files that make up one database.
void write_db_set(const fs::path& _db, const std::string& _suffix = "")
{
    write_text(_db, "main" + _suffix);

    fs::path wal = _db;
    wal += fs::path("-wal");
    write_text(wal, "wal" + _suffix);

    fs::path shm = _db;
    shm += fs::path("-shm");
    write_text(shm, "shm" + _suffix);
}

fs::path with_suffix(const fs::path& _p, const char* _suffix)
{
    fs::path p = _p;
    p += fs::path(_suffix);
    return p;
}

} // namespace

TEST_CASE("sqlite3_sequence - a directory cannot be a database companion", "[sqlite3_sequence]")
{
    using sequence = mmbkpp::strg::sqlite3_sequence;
    SeqTempDir tmp;
    auto from = tmp.path / "source.db";
    auto to = tmp.path / "dest.db";
    auto wal = with_suffix(from, "-wal");
    write_text(from, "main");
    fs::create_directory(wal);
    std::error_code ec;
    SECTION("remove") { sequence::remove_sqlite_file(from, ec); }
    SECTION("move") { sequence::rename_sqlite_file(from, to, ec); }
    SECTION("copy") { sequence::copy_sqlite_file(from, to, ec); }
    CHECK(ec);
    CHECK(fs::is_directory(wal));
    CHECK(read_text(from) == "main");
    CHECK_FALSE(fs::exists(to));
    CHECK_FALSE(fs::exists(with_suffix(to, "-wal")));
}

TEST_CASE("sqlite3_sequence - replacement preserves a destination directory", "[sqlite3_sequence]")
{
    using sequence = mmbkpp::strg::sqlite3_sequence;
    SeqTempDir tmp;
    auto from = tmp.path / "source.db";
    auto to = tmp.path / "dest.db";
    write_text(from, "main");
    fs::create_directory(to);
    std::error_code ec;
    sequence::rename_sqlite_file(from, to, sequence::overwrite_policy_t::backup_and_replace, ec);
    REQUIRE(ec);
    REQUIRE(fs::is_directory(to));
    REQUIRE(read_text(from) == "main");
}

TEST_CASE("sqlite3_sequence - copy refuses orphaned destination companions", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    auto from = tmp.path / "source.db";
    auto to = tmp.path / "copy.db";
    write_text(from, "main");
    for (auto suffix : {"-wal", "-shm"}) {
        auto companion = with_suffix(to, suffix);
        write_text(companion, "existing");
        std::error_code ec;
        mmbkpp::strg::sqlite3_sequence::copy_sqlite_file(from, to, ec);
        REQUIRE(ec == std::errc::file_exists);
        REQUIRE_FALSE(fs::exists(to));
        REQUIRE(read_text(companion) == "existing");
        REQUIRE(fs::remove(companion));
    }
}

TEST_CASE("sqlite3_sequence - removal preserves an earlier quarantined WAL", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    auto db = tmp.path / "db.sqlite";
    write_db_set(db);
    auto prior = with_suffix(db, "-wal.removing");
    write_text(prior, "prior");
    std::error_code ec;
    REQUIRE_FALSE(mmbkpp::strg::sqlite3_sequence::remove_sqlite_file(db, ec));
    REQUIRE(ec == std::errc::file_exists);
    REQUIRE(read_text(prior) == "prior");
    REQUIRE(read_text(db) == "main");
    REQUIRE(read_text(with_suffix(db, "-wal")) == "wal");
    REQUIRE(read_text(with_suffix(db, "-shm")) == "shm");
}

TEST_CASE("sqlite3_sequence - copy takes the whole file set", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "b" / "db.sqlite";
    fs::create_directories(from.parent_path());
    fs::create_directories(to.parent_path());

    write_db_set(from);

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::copy_sqlite_file(from, to, ec);
    REQUIRE(!ec);

    REQUIRE(read_text(to) == "main");
    REQUIRE(read_text(with_suffix(to, "-wal")) == "wal");
    REQUIRE(read_text(with_suffix(to, "-shm")) == "shm");

    // the source set is left alone
    REQUIRE(read_text(from) == "main");
    REQUIRE(read_text(with_suffix(from, "-wal")) == "wal");
    REQUIRE(read_text(with_suffix(from, "-shm")) == "shm");
}

TEST_CASE("sqlite3_sequence - copy without a wal file", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "b" / "db.sqlite";
    fs::create_directories(from.parent_path());
    fs::create_directories(to.parent_path());

    write_text(from, "main");

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::copy_sqlite_file(from, to, ec);
    REQUIRE(!ec);

    REQUIRE(read_text(to) == "main");
    REQUIRE(!fs::exists(with_suffix(to, "-wal")));
}

TEST_CASE("sqlite3_sequence - rename moves the whole file set", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "a" / "renamed.sqlite";
    fs::create_directories(from.parent_path());

    write_db_set(from);

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::rename_sqlite_file(from, to, ec);
    REQUIRE(!ec);

    REQUIRE(!fs::exists(from));
    REQUIRE(!fs::exists(with_suffix(from, "-wal")));
    REQUIRE(read_text(to) == "main");
    REQUIRE(read_text(with_suffix(to, "-wal")) == "wal");
    REQUIRE(read_text(with_suffix(to, "-shm")) == "shm");
}

TEST_CASE("sqlite3_sequence - rename across directories", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "b" / "db.sqlite";
    fs::create_directories(from.parent_path());
    fs::create_directories(to.parent_path());

    write_db_set(from);

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::rename_sqlite_file(from, to, ec);
    REQUIRE(!ec);

    REQUIRE(!fs::exists(from));
    REQUIRE(read_text(to) == "main");
    REQUIRE(read_text(with_suffix(to, "-wal")) == "wal");
}

TEST_CASE("sqlite3_sequence - a blocked wal move rolls the main file back", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "a" / "blocked.sqlite";
    fs::create_directories(from.parent_path());

    write_db_set(from);

    // A NON-EMPTY directory where the -wal file should land: the rename cannot
    // replace it. An empty one can be replaced on Windows, so it would not block.
    fs::create_directories(with_suffix(to, "-wal"));
    write_text(with_suffix(to, "-wal") / "keep.txt", "keep");

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::rename_sqlite_file(from, to, ec);
    REQUIRE(ec);

    // the main file went back to where it came from
    REQUIRE(fs::exists(from));
    REQUIRE(read_text(from) == "main");
    REQUIRE(!fs::exists(to));
}

TEST_CASE("sqlite3_sequence - remove deletes the whole file set", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path db = tmp.path / "a" / "db.sqlite";
    fs::create_directories(db.parent_path());

    write_db_set(db);

    std::error_code ec;
    const bool removed = mmbkpp::strg::sqlite3_sequence::remove_sqlite_file(db, ec);
    REQUIRE(removed);
    REQUIRE(!ec);

    REQUIRE(!fs::exists(db));
    REQUIRE(!fs::exists(with_suffix(db, "-wal")));
    REQUIRE(!fs::exists(with_suffix(db, "-wal.removing")));
    REQUIRE(!fs::exists(with_suffix(db, "-shm")));
}

TEST_CASE("sqlite3_sequence - rename refuses to overwrite an existing target database", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "b" / "db.sqlite";
    fs::create_directories(from.parent_path());
    fs::create_directories(to.parent_path());

    write_text(from, "SRC-MAIN");
    write_text(to, "DST-ORIGINAL");

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::rename_sqlite_file(from, to, ec);
    REQUIRE(ec);

    // both sides keep their original content
    REQUIRE(read_text(from) == "SRC-MAIN");
    REQUIRE(read_text(to) == "DST-ORIGINAL");
}

TEST_CASE("sqlite3_sequence - rename refuses to overwrite an existing target wal", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "b" / "db.sqlite";
    fs::create_directories(from.parent_path());
    fs::create_directories(to.parent_path());

    write_text(from, "SRC-MAIN");
    write_text(with_suffix(from, "-wal"), "SRC-WAL");
    write_text(with_suffix(to, "-wal"), "DST-ORIGINAL-WAL");

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::rename_sqlite_file(from, to, ec);
    REQUIRE(ec);

    // the conflict is detected before anything moves
    REQUIRE(read_text(from) == "SRC-MAIN");
    REQUIRE(read_text(with_suffix(from, "-wal")) == "SRC-WAL");
    REQUIRE(!fs::exists(to));
    REQUIRE(read_text(with_suffix(to, "-wal")) == "DST-ORIGINAL-WAL");
}

TEST_CASE("sqlite3_sequence - blocked wal move keeps the existing target database", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "b" / "db.sqlite";
    fs::create_directories(from.parent_path());
    fs::create_directories(to.parent_path());

    write_text(from, "SRC-MAIN");
    write_text(with_suffix(from, "-wal"), "SRC-WAL");
    write_text(to, "DST-ORIGINAL");
    // a non-empty directory cannot be replaced by the wal rename
    fs::create_directories(with_suffix(to, "-wal"));
    write_text(with_suffix(to, "-wal") / "keep.txt", "blocker");

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::rename_sqlite_file(from, to, ec);
    REQUIRE(ec);

    // the source set rolls back and the pre-existing target is untouched
    REQUIRE(read_text(from) == "SRC-MAIN");
    REQUIRE(read_text(with_suffix(from, "-wal")) == "SRC-WAL");
    REQUIRE(read_text(to) == "DST-ORIGINAL");
    REQUIRE(read_text(with_suffix(to, "-wal") / "keep.txt") == "blocker");
}

TEST_CASE("sqlite3_sequence - backup_and_replace swaps the target set and drops the backups", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "b" / "db.sqlite";
    fs::create_directories(from.parent_path());
    fs::create_directories(to.parent_path());

    write_db_set(from, "-src");
    write_db_set(to, "-dst");

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::rename_sqlite_file(
        from, to,
        mmbkpp::strg::sqlite3_sequence::overwrite_policy_t::backup_and_replace, ec);
    REQUIRE(!ec);

    REQUIRE(!fs::exists(from));
    REQUIRE(read_text(to) == "main-src");
    REQUIRE(read_text(with_suffix(to, "-wal")) == "wal-src");
    REQUIRE(read_text(with_suffix(to, "-shm")) == "shm-src");

    REQUIRE(!fs::exists(with_suffix(to, ".bak")));
    REQUIRE(!fs::exists(with_suffix(to, "-wal.bak")));
    REQUIRE(!fs::exists(with_suffix(to, "-shm.bak")));
}

TEST_CASE("sqlite3_sequence - backup_and_replace refuses a stale backup file", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "b" / "db.sqlite";
    fs::create_directories(from.parent_path());
    fs::create_directories(to.parent_path());

    write_text(from, "SRC-MAIN");
    write_text(to, "DST-ORIGINAL");
    write_text(with_suffix(to, ".bak"), "STALE-BACKUP");

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::rename_sqlite_file(
        from, to,
        mmbkpp::strg::sqlite3_sequence::overwrite_policy_t::backup_and_replace, ec);
    REQUIRE(ec);

    REQUIRE(read_text(from) == "SRC-MAIN");
    REQUIRE(read_text(to) == "DST-ORIGINAL");
    REQUIRE(read_text(with_suffix(to, ".bak")) == "STALE-BACKUP");
}

TEST_CASE("sqlite3_sequence - backup_and_replace refuses a leftover backup when the target is missing", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path from = tmp.path / "a" / "db.sqlite";
    const fs::path to   = tmp.path / "b" / "db.sqlite";
    fs::create_directories(from.parent_path());
    fs::create_directories(to.parent_path());

    // state left behind by a process killed after moving the target to .bak
    write_text(from, "SRC-MAIN");
    write_text(with_suffix(to, ".bak"), "STALE-BACKUP");

    std::error_code ec;
    mmbkpp::strg::sqlite3_sequence::rename_sqlite_file(
        from, to,
        mmbkpp::strg::sqlite3_sequence::overwrite_policy_t::backup_and_replace, ec);
    REQUIRE(ec);

    REQUIRE(read_text(from) == "SRC-MAIN");
    REQUIRE(!fs::exists(to));
    REQUIRE(read_text(with_suffix(to, ".bak")) == "STALE-BACKUP");
}

namespace {

using seq_t = mmbkpp::strg::sqlite3_sequence;

struct SeqMoveFixture
{
    SeqTempDir tmp;
    std::shared_ptr<seq_t> seq;
    fs::path src;
    fs::path dst;

    SeqMoveFixture()
        : src(tmp.path / "src")
        , dst(tmp.path / "dst")
    {
        fs::create_directories(src);
        fs::create_directories(dst);
        seq = std::make_shared<seq_t>();
        REQUIRE(seq->set_dir_path(mm_from(src.string())).ok());
        seq->set_open_after_create_table_cb(
            [](const mmbkpp::strg::sqlite3_hdl_sptr& _hdl,
               const memepp::string& _table_name,
               seq_t::index_id_t,
               seq_t::node_id_t)
            {
                auto cmd = fmt::format(
                    "CREATE TABLE IF NOT EXISTS {} (id INTEGER PRIMARY KEY)",
                    _table_name);
                auto e = _hdl->do_write(cmd.data());
                REQUIRE(e.code() == 0);
            });
    }

    void create_node(int _id)
    {
        auto r = seq->get_rw_hdl(0, _id);
        REQUIRE_SEQ_OK(r);
        REQUIRE(r.value() != nullptr);
    }
};

fs::path index_dir(const fs::path& _root)
{
    return _root / "0000000000000000";
}

fs::path node_filename(int _id)
{
    return fmt::format("node.{:0>16}.db", _id);
}

// Inject a failure while migrating the given node (1 = first, 2 = middle,
// 3 = last) and check the working directory, retry and read-back behavior.
void verify_node_migration_failure(int _fail_id)
{
    SeqMoveFixture f;
    for (int id = 1; id <= 3; ++id)
        f.create_node(id);

    // a non-empty directory at the destination file makes the rename fail
    const fs::path blocker = index_dir(f.dst) / node_filename(_fail_id);
    fs::create_directories(blocker);
    write_text(blocker / "keep.txt", "blocker");

    auto r1 = f.seq->set_dir_path_and_move(mm_from(f.dst.string()));
    REQUIRE(!r1.ok());
    // the working directory must stay on the source until migration completes
    REQUIRE(f.seq->dir_path() == mm_from(f.src.string()));

    // retrying while the destination is still blocked must fail again
    auto r2 = f.seq->set_dir_path_and_move(mm_from(f.dst.string()));
    REQUIRE(!r2.ok());
    REQUIRE(f.seq->dir_path() == mm_from(f.src.string()));

    fs::remove_all(blocker);

    auto r3 = f.seq->set_dir_path_and_move(mm_from(f.dst.string()));
    INFO("set_dir_path_and_move result: code=" << static_cast<long long>(r3.code())
        << " message='" << r3.message().c_str() << "'");
    REQUIRE(r3.ok());
    REQUIRE(f.seq->dir_path() == mm_from(f.dst.string()));

    for (int id = 1; id <= 3; ++id)
    {
        REQUIRE(fs::exists(index_dir(f.dst) / node_filename(id)));
        REQUIRE(!fs::exists(index_dir(f.src) / node_filename(id)));
        auto ro = f.seq->get_ro_hdl(0, id);
        REQUIRE_SEQ_OK(ro);
        REQUIRE(ro.value() != nullptr);
    }
}

} // namespace

TEST_CASE("sqlite3_sequence - failed migration at the first node keeps the source dir active", "[sqlite3_sequence]")
{
    verify_node_migration_failure(1);
}

TEST_CASE("sqlite3_sequence - failed migration at the middle node keeps the source dir active", "[sqlite3_sequence]")
{
    verify_node_migration_failure(2);
}

TEST_CASE("sqlite3_sequence - failed migration at the last node keeps the source dir active", "[sqlite3_sequence]")
{
    verify_node_migration_failure(3);
}

TEST_CASE("sqlite3_sequence - failed index dir creation keeps the source dir active", "[sqlite3_sequence]")
{
    SeqTempDir tmp;
    const fs::path src = tmp.path / "src";
    const fs::path dst = tmp.path / "dst";
    fs::create_directories(index_dir(src));
    fs::create_directories(dst);
    for (int id = 1; id <= 3; ++id)
        write_text(index_dir(src) / node_filename(id), "data" + std::to_string(id));

    // a plain file where the destination index directory should be created
    write_text(dst / "0000000000000000", "blocker");

    auto seq = std::make_shared<seq_t>();
    REQUIRE(seq->set_dir_path(mm_from(src.string())).ok());

    auto r1 = seq->set_dir_path_and_move(mm_from(dst.string()));
    REQUIRE(!r1.ok());
    REQUIRE(seq->dir_path() == mm_from(src.string()));

    auto r2 = seq->set_dir_path_and_move(mm_from(dst.string()));
    REQUIRE(!r2.ok());

    fs::remove(dst / "0000000000000000");

    auto r3 = seq->set_dir_path_and_move(mm_from(dst.string()));
    INFO("set_dir_path_and_move result: code=" << static_cast<long long>(r3.code())
        << " message='" << r3.message().c_str() << "'");
    REQUIRE(r3.ok());
    REQUIRE(seq->dir_path() == mm_from(dst.string()));

    for (int id = 1; id <= 3; ++id)
    {
        REQUIRE(fs::exists(index_dir(dst) / node_filename(id)));
        REQUIRE(!fs::exists(index_dir(src) / node_filename(id)));
    }
}

namespace {

std::string read_table_v(const mmbkpp::strg::sqlite3_hdl_sptr& _hdl, int& _rows, int& _code)
{
    std::string value;
    _rows = 0;
    auto e = _hdl->do_read("SELECT v FROM t;", [&](int cols, char** vals, char**) {
        ++_rows;
        if (cols > 0 && vals[0])
            value = vals[0];
        return 0;
    });
    _code = (int)e.code();
    return value;
}

} // namespace

TEST_CASE("sqlite3_sequence - reopening a node during deferred migration reports busy", "[sqlite3_sequence]")
{
    SeqMoveFixture f;
    f.create_node(1);

    auto h_rw = f.seq->get_rw_hdl(0, 1).value();
    REQUIRE(h_rw != nullptr);
    REQUIRE(h_rw->do_write("PRAGMA journal_mode=DELETE;").code() == 0);
    REQUIRE(h_rw->do_write("CREATE TABLE t (v TEXT);").code() == 0);
    REQUIRE(h_rw->do_write("INSERT INTO t(v) VALUES('original');").code() == 0);

    auto h_ro = f.seq->get_ro_hdl(0, 1).value();
    REQUIRE(h_ro != nullptr);

    auto m = f.seq->set_dir_path_and_move(mm_from(f.dst.string()));
    REQUIRE(m.ok());
    REQUIRE(f.seq->dir_path() == mm_from(f.dst.string()));

    // The node is waiting for its open handles to close: the same (index,
    // node) pair must not be reopened and must not create a new database.
    auto again_rw = f.seq->get_rw_hdl(0, 1);
    REQUIRE(again_rw.has_error());
    REQUIRE(again_rw.error().code() == MGEC__BUSY);
    auto again_ro = f.seq->get_ro_hdl(0, 1);
    REQUIRE(again_ro.has_error());
    REQUIRE(again_ro.error().code() == MGEC__BUSY);

    // Release both handles; the deferred move completes and the original data
    // is visible at the new location.
    h_ro.reset();
    h_rw.reset();

    auto reopen = f.seq->get_ro_hdl(0, 1);
    REQUIRE_SEQ_OK(reopen);
    REQUIRE(reopen.value() != nullptr);

    int rows = 0, code = 0;
    std::string val = read_table_v(reopen.value(), rows, code);
    REQUIRE(rows == 1);
    REQUIRE(val == "original");
    REQUIRE(code == 0);
}

TEST_CASE("sqlite3_sequence - deferred migration completes after the last handle closes", "[sqlite3_sequence]")
{
    SeqMoveFixture f;
    f.create_node(1);

    auto h_rw = f.seq->get_rw_hdl(0, 1).value();
    REQUIRE(h_rw != nullptr);
    REQUIRE(h_rw->do_write("PRAGMA journal_mode=DELETE;").code() == 0);
    REQUIRE(h_rw->do_write("CREATE TABLE t (v TEXT);").code() == 0);
    REQUIRE(h_rw->do_write("INSERT INTO t(v) VALUES('original');").code() == 0);

    auto h_ro = f.seq->get_ro_hdl(0, 1).value();
    REQUIRE(h_ro != nullptr);

    auto m = f.seq->set_dir_path_and_move(mm_from(f.dst.string()));
    REQUIRE(m.ok());
    REQUIRE(f.seq->dir_path() == mm_from(f.dst.string()));

    // While a handle is still open the file stays at the source location.
    REQUIRE(!fs::exists(index_dir(f.dst) / node_filename(1)));

    h_ro.reset();
    h_rw.reset();

    // After the last handle closes the deferred move must have run.
    REQUIRE(fs::exists(index_dir(f.dst) / node_filename(1)));
    REQUIRE(!fs::exists(index_dir(f.src) / node_filename(1)));

    auto reopen = f.seq->get_ro_hdl(0, 1);
    REQUIRE_SEQ_OK(reopen);
    REQUIRE(reopen.value() != nullptr);

    int rows = 0, code = 0;
    std::string val = read_table_v(reopen.value(), rows, code);
    REQUIRE(rows == 1);
    REQUIRE(val == "original");
    REQUIRE(code == 0);
}

namespace {

std::string read_raw_db(const fs::path& _db, const char* _sql, int& _rows, int& _rc)
{
    _rows = 0;
    _rc = 0;
    sqlite3* db = nullptr;
    if (::sqlite3_open(_db.string().c_str(), &db) != SQLITE_OK)
    {
        if (db)
            ::sqlite3_close(db);
        _rc = -1;
        return {};
    }

    std::string first;
    char* errmsg = nullptr;
    auto cb = [](void* arg, int cols, char** vals, char**) -> int {
        auto* ctx = static_cast<std::pair<int*, std::string*>*>(arg);
        if (ctx->second->empty() && cols > 0 && vals[0])
            *ctx->second = vals[0];
        ++(*ctx->first);
        return 0;
    };
    std::pair<int*, std::string*> ctx{ &_rows, &first };
    _rc = ::sqlite3_exec(db, _sql, cb, &ctx, &errmsg);
    ::sqlite3_free(errmsg);
    ::sqlite3_close(db);
    return first;
}

} // namespace

TEST_CASE("sqlite3_sequence - delayed copy only copies the main database file", "[sqlite3_sequence]")
{
    SeqMoveFixture f;
    f.create_node(1);

    auto h_rw = f.seq->get_rw_hdl(0, 1).value();
    REQUIRE(h_rw != nullptr);
    REQUIRE(h_rw->do_write("CREATE TABLE t (v TEXT);").code() == 0);
    REQUIRE(h_rw->do_write("INSERT INTO t(v) VALUES('original');").code() == 0);

    auto c = f.seq->copy_all_to_path(mm_from(f.dst.string()));
    REQUIRE(c.ok());

    // Closing the handle runs the delayed copies.
    h_rw.reset();

    const fs::path dst_db = index_dir(f.dst) / node_filename(1);
    REQUIRE(fs::exists(dst_db));

    // -wal/-shm are handled by copy_sqlite_file() together with the main
    // database, never queued as separate node copies. After the source
    // handle closed, the source WAL has been checkpointed away, so the
    // destination must not contain the main database copied under those names.
    REQUIRE(!fs::exists(with_suffix(dst_db, "-wal")));
    REQUIRE(!fs::exists(with_suffix(dst_db, "-shm")));

    int rows = 0, rc = 0;
    auto integrity = read_raw_db(dst_db, "PRAGMA integrity_check;", rows, rc);
    REQUIRE(rc == 0);
    REQUIRE(rows >= 1);
    REQUIRE(integrity == "ok");

    rows = 0;
    rc = 0;
    auto val = read_raw_db(dst_db, "SELECT v FROM t;", rows, rc);
    REQUIRE(rc == 0);
    REQUIRE(rows == 1);
    REQUIRE(val == "original");
}

namespace {

struct SeqHdlCreateFixture
{
    SeqTempDir tmp;
    fs::path root;
    fs::path db;
    std::shared_ptr<seq_t> seq;

    SeqHdlCreateFixture()
        : root(tmp.path / "seq")
        , db(root / "0000000000000000" / "node.0000000000000001.db")
    {
        std::error_code ec;
        fs::create_directories(root, ec);
        REQUIRE(!ec);

        seq = std::make_shared<seq_t>();
        REQUIRE(seq->set_dir_path(mm_from(root.string())).ok());
        seq->set_open_after_create_table_cb(
            [](const mmbkpp::strg::sqlite3_hdl_sptr& _hdl,
               const memepp::string& _table_name,
               seq_t::index_id_t,
               seq_t::node_id_t)
            {
                auto cmd = fmt::format(
                    "CREATE TABLE IF NOT EXISTS {} (v TEXT)", _table_name);
                _hdl->do_write(cmd.c_str());
            });
    }
};

// Create node 1 through the public API and release the caller's handle. The
// node cache keeps its internal warm reference, the caller-side one is gone.
void create_node_1(SeqHdlCreateFixture& _f)
{
    {
        auto r = _f.seq->get_rw_hdl(0, 1, true);
        REQUIRE_SEQ_OK(r);
        REQUIRE(r.value() != nullptr);
    }
    REQUIRE(fs::exists(_f.db));
}

} // namespace

TEST_CASE("sqlite3_sequence - get_rw_hdl(false) on first access does not create the database", "[sqlite3_sequence]")
{
    SeqHdlCreateFixture f;
    REQUIRE(!fs::exists(f.db));

    auto r = f.seq->get_rw_hdl(0, 1, false);
    REQUIRE(r.has_error());
    REQUIRE(!fs::exists(f.db));

    // Creation still works when it is explicitly allowed.
    auto created = f.seq->get_rw_hdl(0, 1, true);
    REQUIRE_SEQ_OK(created);
    REQUIRE(fs::exists(f.db));
}

TEST_CASE("sqlite3_sequence - get_rw_hdl(false) does not recreate the database after out-of-range cleanup", "[sqlite3_sequence]")
{
    SeqHdlCreateFixture f;
    create_node_1(f);

    auto cleaned = f.seq->try_clean_dir_by_removing_out_of_range(2, MMINT_MAX);
    REQUIRE(cleaned.has_value());
    REQUIRE(cleaned.value() == 1);
    REQUIRE(!fs::exists(f.db));

    auto r = f.seq->get_rw_hdl(0, 1, false);
    REQUIRE(r.has_error());
    REQUIRE(!fs::exists(f.db));

    // A rejected non-creating open must not poison the node cache: creating
    // the database afterwards still has to work.
    auto created = f.seq->get_rw_hdl(0, 1, true);
    REQUIRE_SEQ_OK(created);
    REQUIRE(fs::exists(f.db));
}

TEST_CASE("sqlite3_sequence - get_rw_hdl(false) does not recreate the database after size-limit cleanup", "[sqlite3_sequence]")
{
    SeqHdlCreateFixture f;
    create_node_1(f);

    f.seq->set_max_kb(0);
    auto cleaned = f.seq->try_clean_dir_to_limit();
    REQUIRE(cleaned.has_value());
    REQUIRE(cleaned.value() == 1);
    REQUIRE(!fs::exists(f.db));

    auto r = f.seq->get_rw_hdl(0, 1, false);
    REQUIRE(r.has_error());
    REQUIRE(!fs::exists(f.db));

    auto created = f.seq->get_rw_hdl(0, 1, true);
    REQUIRE_SEQ_OK(created);
    REQUIRE(fs::exists(f.db));
}

TEST_CASE("sqlite3_sequence - get_rw_hdl(false) does not recreate a database deleted externally", "[sqlite3_sequence]")
{
    SeqHdlCreateFixture f;
    create_node_1(f);

    // Drop the internal warm handle so Windows lets the file be removed.
    f.seq->set_max_hdl_count(0);
    auto evicted = f.seq->check_hdl_limit_and_clean();
    REQUIRE(evicted.has_value());
    REQUIRE(evicted.value() == 1);

    std::error_code ec;
    fs::remove(f.db, ec);
    REQUIRE(!ec);
    REQUIRE(!fs::exists(f.db));

    auto r = f.seq->get_rw_hdl(0, 1, false);
    REQUIRE(r.has_error());
    REQUIRE(!fs::exists(f.db));

    auto created = f.seq->get_rw_hdl(0, 1, true);
    REQUIRE_SEQ_OK(created);
    REQUIRE(fs::exists(f.db));
}

namespace {

enum class r07_cleanup
{
    range,
    limit,
};

enum class r07_handles
{
    ro,
    rw,
    both_rw_first,
    both_ro_first,
};

struct R07Fixture
{
    SeqTempDir tmp;
    fs::path root;
    fs::path db;
    std::shared_ptr<seq_t> seq;
    mmbkpp::strg::sqlite3_hdl_sptr rw;
    mmbkpp::strg::sqlite3_hdl_sptr ro;

    explicit R07Fixture(r07_handles _handles)
        : root(tmp.path / "seq")
        , db(root / "0000000000000000" / "node.0000000000000001.db")
    {
        std::error_code ec;
        fs::create_directories(root, ec);
        REQUIRE(!ec);

        seq = std::make_shared<seq_t>();
        REQUIRE(seq->set_dir_path(mm_from(root.string())).ok());
        seq->set_open_after_create_table_cb(
            [](const mmbkpp::strg::sqlite3_hdl_sptr& _hdl,
               const memepp::string& _table_name,
               seq_t::index_id_t,
               seq_t::node_id_t)
            {
                auto cmd = fmt::format(
                    "CREATE TABLE IF NOT EXISTS {} (v TEXT)", _table_name);
                _hdl->do_write(cmd.c_str());
            });

        if (_handles == r07_handles::ro) {
            {
                auto r = seq->get_rw_hdl(0, 1, true);
                REQUIRE_SEQ_OK(r);
            }
            auto r = seq->get_ro_hdl(0, 1);
            REQUIRE_SEQ_OK(r);
            ro = r.value();
        }
        else if (_handles == r07_handles::rw) {
            auto r = seq->get_rw_hdl(0, 1, true);
            REQUIRE_SEQ_OK(r);
            rw = r.value();
        }
        else {
            auto r1 = seq->get_rw_hdl(0, 1, true);
            REQUIRE_SEQ_OK(r1);
            rw = r1.value();
            auto r2 = seq->get_ro_hdl(0, 1);
            REQUIRE_SEQ_OK(r2);
            ro = r2.value();
        }
        REQUIRE(fs::exists(db));
    }
};

void r07_verify(r07_cleanup _cleanup, r07_handles _handles, bool _destroy_seq_early)
{
    R07Fixture f(_handles);

    if (_cleanup == r07_cleanup::range) {
        auto cleaned = f.seq->try_clean_dir_by_removing_out_of_range(2, MMINT_MAX);
        REQUIRE(cleaned.has_value());
        REQUIRE(cleaned.value() == 1);
    }
    else {
        f.seq->set_max_kb(0);
        auto cleaned = f.seq->try_clean_dir_to_limit();
        REQUIRE(cleaned.has_value());
        REQUIRE(cleaned.value() == 1);
    }

    // The open business handle defers the deletion.
    REQUIRE(fs::exists(f.db));

    if (_destroy_seq_early) {
        f.seq.reset();
    }

    if (_handles == r07_handles::both_rw_first) {
        f.rw.reset();
        REQUIRE(fs::exists(f.db));
        f.ro.reset();
    }
    else if (_handles == r07_handles::both_ro_first) {
        f.ro.reset();
        REQUIRE(fs::exists(f.db));
        f.rw.reset();
    }
    else {
        f.rw.reset();
        f.ro.reset();
    }

    // Once the last business handle is released, the deferred deletion must
    // have removed the file: regardless of the cleanup path and of whether the
    // sequence object was destroyed before the handle release.
    REQUIRE(!fs::exists(f.db));
}

} // namespace

TEST_CASE("sqlite3_sequence - R07 range cleanup, seq alive, ro handle", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::range, r07_handles::ro, false);
}

TEST_CASE("sqlite3_sequence - R07 range cleanup, seq alive, rw handle", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::range, r07_handles::rw, false);
}

TEST_CASE("sqlite3_sequence - R07 range cleanup, seq alive, both handles, rw released first", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::range, r07_handles::both_rw_first, false);
}

TEST_CASE("sqlite3_sequence - R07 range cleanup, seq alive, both handles, ro released first", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::range, r07_handles::both_ro_first, false);
}

TEST_CASE("sqlite3_sequence - R07 range cleanup, seq destroyed early, ro handle", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::range, r07_handles::ro, true);
}

TEST_CASE("sqlite3_sequence - R07 range cleanup, seq destroyed early, rw handle", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::range, r07_handles::rw, true);
}

TEST_CASE("sqlite3_sequence - R07 range cleanup, seq destroyed early, both handles, rw released first", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::range, r07_handles::both_rw_first, true);
}

TEST_CASE("sqlite3_sequence - R07 range cleanup, seq destroyed early, both handles, ro released first", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::range, r07_handles::both_ro_first, true);
}

TEST_CASE("sqlite3_sequence - R07 size-limit cleanup, seq alive, ro handle", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::limit, r07_handles::ro, false);
}

TEST_CASE("sqlite3_sequence - R07 size-limit cleanup, seq alive, rw handle", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::limit, r07_handles::rw, false);
}

TEST_CASE("sqlite3_sequence - R07 size-limit cleanup, seq alive, both handles, rw released first", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::limit, r07_handles::both_rw_first, false);
}

TEST_CASE("sqlite3_sequence - R07 size-limit cleanup, seq alive, both handles, ro released first", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::limit, r07_handles::both_ro_first, false);
}

TEST_CASE("sqlite3_sequence - R07 size-limit cleanup, seq destroyed early, ro handle", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::limit, r07_handles::ro, true);
}

TEST_CASE("sqlite3_sequence - R07 size-limit cleanup, seq destroyed early, rw handle", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::limit, r07_handles::rw, true);
}

TEST_CASE("sqlite3_sequence - R07 size-limit cleanup, seq destroyed early, both handles, rw released first", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::limit, r07_handles::both_rw_first, true);
}

TEST_CASE("sqlite3_sequence - R07 size-limit cleanup, seq destroyed early, both handles, ro released first", "[sqlite3_sequence][R07]")
{
    r07_verify(r07_cleanup::limit, r07_handles::both_ro_first, true);
}

TEST_CASE("sqlite3_sequence - R07 deferred delete survives a concurrent non-creating open", "[sqlite3_sequence][R07]")
{
    const int rounds = 20;
    int leftover_rounds = 0;

    for (int round = 0; round < rounds; ++round) {
        SeqTempDir tmp;
        const fs::path root = tmp.path / "seq";
        const fs::path db = root / "0000000000000000" / "node.0000000000000001.db";

        std::error_code ec;
        fs::create_directories(root, ec);
        REQUIRE(!ec);

        auto seq = std::make_shared<seq_t>();
        REQUIRE(seq->set_dir_path(mm_from(root.string())).ok());
        seq->set_open_after_create_table_cb(
            [](const mmbkpp::strg::sqlite3_hdl_sptr& _hdl,
               const memepp::string& _table_name,
               seq_t::index_id_t,
               seq_t::node_id_t)
            {
                auto cmd = fmt::format(
                    "CREATE TABLE IF NOT EXISTS {} (v TEXT)", _table_name);
                _hdl->do_write(cmd.c_str());
            });

        mmbkpp::strg::sqlite3_hdl_sptr hdl;
        {
            auto r = seq->get_rw_hdl(0, 1, true);
            REQUIRE_SEQ_OK(r);
            hdl = r.value();
        }

        auto cleaned = seq->try_clean_dir_by_removing_out_of_range(2, MMINT_MAX);
        REQUIRE(cleaned.has_value());
        REQUIRE(cleaned.value() == 1);
        REQUIRE(fs::exists(db));

        // Race the release of the last business handle against non-creating
        // opens. Only the last close may finish the pending removal.
        std::atomic<bool> go{ false };
        std::thread releaser([&] {
            while (!go.load())
                std::this_thread::yield();
            hdl.reset();
        });
        std::thread opener([&] {
            while (!go.load())
                std::this_thread::yield();
            for (int i = 0; i < 40; ++i) {
                auto r = seq->get_rw_hdl(0, 1, false);
                (void)r;
                std::this_thread::yield();
            }
        });
        go.store(true);
        releaser.join();
        opener.join();

        if (fs::exists(db))
            ++leftover_rounds;
    }

    INFO("leftover_rounds=" << leftover_rounds << " of " << rounds);
    REQUIRE(leftover_rounds == 0);
}

namespace {

struct R08SwitchFixture
{
    SeqTempDir tmp;
    fs::path src;
    fs::path dst;
    fs::path src_db;
    fs::path dst_index_dir;
    fs::path dst_db;
    std::shared_ptr<seq_t> seq;

    R08SwitchFixture()
        : src(tmp.path / "src")
        , dst(tmp.path / "dst")
        , src_db(index_dir(src) / node_filename(1))
        , dst_index_dir(index_dir(dst))
        , dst_db(index_dir(dst) / node_filename(1))
    {
        std::error_code ec;
        fs::create_directories(src, ec);
        REQUIRE(!ec);
        fs::create_directories(dst, ec);
        REQUIRE(!ec);

        seq = std::make_shared<seq_t>();
        REQUIRE(seq->set_dir_path(mm_from(src.string())).ok());
        seq->set_open_after_create_table_cb(
            [](const mmbkpp::strg::sqlite3_hdl_sptr& _hdl,
               const memepp::string& _table_name,
               seq_t::index_id_t,
               seq_t::node_id_t)
            {
                auto cmd = fmt::format(
                    "CREATE TABLE IF NOT EXISTS {} (v TEXT)", _table_name);
                auto e = _hdl->do_write(cmd.c_str());
                REQUIRE(e.code() == 0);
            });
    }
};

std::string r08_select_v(const mmbkpp::strg::sqlite3_hdl_sptr& _hdl)
{
    std::string value;
    auto e = _hdl->do_read("SELECT v FROM data;", [&](int _cols, char** _vals, char**) {
        if (_cols > 0 && _vals[0])
            value = _vals[0];
        return 0;
    });
    REQUIRE(e.code() == 0);
    return value;
}

} // namespace

TEST_CASE("sqlite3_sequence - R08 switching to an empty directory reinitializes an existing index", "[sqlite3_sequence][R08]")
{
    R08SwitchFixture f;

    {
        auto rw = f.seq->get_rw_hdl(0, 1, true);
        REQUIRE_SEQ_OK(rw);
        REQUIRE(rw.value() != nullptr);
        REQUIRE(rw.value()->do_write("INSERT INTO data(v) VALUES('fromA');").code() == 0);
    }
    REQUIRE(fs::exists(f.src_db));

    auto sw = f.seq->set_dir_path(mm_from(f.dst.string()));
    REQUIRE(sw.ok());
    REQUIRE(f.seq->dir_path() == mm_from(f.dst.string()));

    // The switch is "and nothing": the source database stays where it was
    // and the destination is not touched until a node is accessed.
    REQUIRE(fs::exists(f.src_db));
    REQUIRE(!fs::exists(f.dst_index_dir));

    // The same (index, node) pair must initialize the new directory like a
    // first-time index: create the index directory and its database.
    {
        auto rw = f.seq->get_rw_hdl(0, 1, true);
        REQUIRE_SEQ_OK(rw);
        REQUIRE(rw.value() != nullptr);
        REQUIRE(fs::exists(f.dst_index_dir));
        REQUIRE(fs::exists(f.dst_db));
        REQUIRE(rw.value()->do_write("INSERT INTO data(v) VALUES('fromB');").code() == 0);
        REQUIRE(r08_select_v(rw.value()) == "fromB");
    }

    {
        int rows = 0;
        int rc = 0;
        const auto src_val = read_raw_db(f.src_db, "SELECT v FROM data;", rows, rc);
        REQUIRE(rc == 0);
        REQUIRE(rows == 1);
        REQUIRE(src_val == "fromA");
    }

    // Switching back must also reinitialize against the source directory.
    auto back = f.seq->set_dir_path(mm_from(f.src.string()));
    REQUIRE(back.ok());
    REQUIRE(f.seq->dir_path() == mm_from(f.src.string()));

    auto ro = f.seq->get_ro_hdl(0, 1);
    REQUIRE_SEQ_OK(ro);
    REQUIRE(ro.value() != nullptr);
    REQUIRE(r08_select_v(ro.value()) == "fromA");
}

TEST_CASE("sqlite3_sequence - R08 switching with an open node handle keeps both directories usable", "[sqlite3_sequence][R08]")
{
    R08SwitchFixture f;

    mmbkpp::strg::sqlite3_hdl_sptr old_rw;
    {
        auto rw = f.seq->get_rw_hdl(0, 1, true);
        REQUIRE_SEQ_OK(rw);
        old_rw = rw.value();
        REQUIRE(old_rw != nullptr);
        REQUIRE(old_rw->do_write("INSERT INTO data(v) VALUES('fromA');").code() == 0);
    }

    auto sw = f.seq->set_dir_path(mm_from(f.dst.string()));
    REQUIRE(sw.ok());
    REQUIRE(f.seq->dir_path() == mm_from(f.dst.string()));
    REQUIRE(fs::exists(f.src_db));

    // The same (index, node) pair in the new directory must create its own
    // index directory and database even while the old handle is still open.
    {
        auto rw = f.seq->get_rw_hdl(0, 1, true);
        REQUIRE_SEQ_OK(rw);
        REQUIRE(rw.value() != nullptr);
        REQUIRE(fs::exists(f.dst_index_dir));
        REQUIRE(fs::exists(f.dst_db));
        REQUIRE(rw.value()->do_write("INSERT INTO data(v) VALUES('fromB');").code() == 0);
        REQUIRE(r08_select_v(rw.value()) == "fromB");
    }

    // Closing the old handle must complete its own close without touching
    // the source database or the new directory's state.
    old_rw.reset();
    REQUIRE(fs::exists(f.src_db));
    REQUIRE(fs::exists(f.dst_db));

    {
        int rows = 0;
        int rc = 0;
        const auto src_val = read_raw_db(f.src_db, "SELECT v FROM data;", rows, rc);
        REQUIRE(rc == 0);
        REQUIRE(rows == 1);
        REQUIRE(src_val == "fromA");
    }

    auto b_ro = f.seq->get_ro_hdl(0, 1);
    REQUIRE_SEQ_OK(b_ro);
    REQUIRE(b_ro.value() != nullptr);
    REQUIRE(r08_select_v(b_ro.value()) == "fromB");

    auto back = f.seq->set_dir_path(mm_from(f.src.string()));
    REQUIRE(back.ok());
    auto ro = f.seq->get_ro_hdl(0, 1);
    REQUIRE_SEQ_OK(ro);
    REQUIRE(ro.value() != nullptr);
    REQUIRE(r08_select_v(ro.value()) == "fromA");
}
