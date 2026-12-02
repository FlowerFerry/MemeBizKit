#include <catch2/catch.hpp>

#include <mmbkpp/strg/sqlite3_sequence.hpp>

#include <ghc/filesystem.hpp>

#include <chrono>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = ghc::filesystem;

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
