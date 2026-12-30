#include <catch2/catch.hpp>
#include <mmbkpp/strg/sqlite3_hdl.hpp>
#include <mmbkpp/app/lmdb_env.hpp>
#include <mmbkpp/app/lmdb_based_id_mapper.hpp>
#include <mmbkpp/app/lmdb_group.hpp>

#include <ghc/filesystem.hpp>
#include <memepp/string.hpp>
#include <memepp/buffer_view.hpp>

#include <fstream>
#include <atomic>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace fs = ghc::filesystem;

namespace {
    // Declared before the mapper in each test, so it is destroyed after the
    // mapper (reverse order) and the LMDB environment files are closed first.
    struct temp_dir_guard
    {
        fs::path path;
        ~temp_dir_guard()
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    };
}

// ============================================================================
// sqlite3_hdl tests
// ============================================================================

static fs::path make_temp_db(const char* name)
{
    auto ts = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    fs::path p = fs::temp_directory_path() / ("mmbk_test_" + std::to_string(ts) + "_" + name + ".db");
    if (fs::exists(p))
        fs::remove(p);
    return p;
}

TEST_CASE("sqlite3_hdl - basic open and close", "[sqlite3_hdl]")
{
    auto db_path = make_temp_db("basic");
    
    sqlite3* raw = nullptr;
    int rc = sqlite3_open(db_path.string().c_str(), &raw);
    REQUIRE(rc == SQLITE_OK);
    
    {
        auto hdl = mmbkpp::strg::sqlite3_hdl::take(raw);
        REQUIRE(hdl->native() != nullptr);
        // hdl goes out of scope, should close
    }
    
    fs::remove(db_path);
}

TEST_CASE("sqlite3_hdl - take_to_shared", "[sqlite3_hdl]")
{
    auto db_path = make_temp_db("shared");
    
    sqlite3* raw = nullptr;
    int rc = sqlite3_open(db_path.string().c_str(), &raw);
    REQUIRE(rc == SQLITE_OK);
    
    std::shared_ptr<mmbkpp::strg::sqlite3_hdl> shared;
    {
        auto hdl = mmbkpp::strg::sqlite3_hdl::take_to_shared(raw);
        REQUIRE(hdl->native() != nullptr);
        shared = hdl;
    }
    
    REQUIRE(shared->native() != nullptr);
    shared.reset();
    
    fs::remove(db_path);
}

TEST_CASE("sqlite3_hdl - do_write and do_read", "[sqlite3_hdl]")
{
    auto db_path = make_temp_db("write_read");
    
    sqlite3* raw = nullptr;
    int rc = sqlite3_open(db_path.string().c_str(), &raw);
    REQUIRE(rc == SQLITE_OK);
    
    auto hdl = mmbkpp::strg::sqlite3_hdl::take(raw);
    
    // Create table
    auto err = hdl->do_write("CREATE TABLE test (id INTEGER PRIMARY KEY, name TEXT);");
    REQUIRE(err.ok());
    
    // Insert
    err = hdl->do_write("INSERT INTO test (id, name) VALUES (1, 'hello');");
    REQUIRE(err.ok());
    
    // Read
    std::string result;
    err = hdl->do_read("SELECT name FROM test WHERE id = 1;", [&](int col_count, char** col_values, char**) -> int {
        if (col_count > 0 && col_values[0] != nullptr)
            result = col_values[0];
        return 0;
    });
    REQUIRE(err.ok());
    REQUIRE(result == "hello");
    
    hdl.reset();
    fs::remove(db_path);
}

TEST_CASE("sqlite3_hdl - do_writes transaction", "[sqlite3_hdl]")
{
    auto db_path = make_temp_db("transaction");
    
    sqlite3* raw = nullptr;
    int rc = sqlite3_open(db_path.string().c_str(), &raw);
    REQUIRE(rc == SQLITE_OK);
    
    auto hdl = mmbkpp::strg::sqlite3_hdl::take(raw);
    
    // Create table
    auto err = hdl->do_write("CREATE TABLE test (id INTEGER PRIMARY KEY);");
    REQUIRE(err.ok());
    
    // Transaction
    err = hdl->do_writes([&](sqlite3*) -> mgpp::err {
        auto e = hdl->do_write("INSERT INTO test VALUES (1);");
        if (!e.ok())
            return e;
        return hdl->do_write("INSERT INTO test VALUES (2);");
    });
    REQUIRE(err.ok());
    
    // Verify
    int count = 0;
    err = hdl->do_read("SELECT COUNT(*) FROM test;", [&](int col_count, char** col_values, char**) -> int {
        if (col_count > 0 && col_values[0] != nullptr)
            count = std::atoi(col_values[0]);
        return 0;
    });
    REQUIRE(err.ok());
    REQUIRE(count == 2);
    
    hdl.reset();
    fs::remove(db_path);
}

TEST_CASE("sqlite3_hdl - a failed batch rolls back and releases its transaction", "[sqlite3_hdl]")
{
    auto opened = mmbkpp::strg::sqlite3_hdl::open(":memory:");
    REQUIRE(opened);
    auto& db = *opened.value();
    REQUIRE(db.do_write("PRAGMA foreign_keys = ON;"
                        "CREATE TABLE parent(id INTEGER PRIMARY KEY);"
                        "CREATE TABLE child(id INTEGER REFERENCES parent(id)"
                        " DEFERRABLE INITIALLY DEFERRED);").ok());

    SECTION("a later statement fails") {
        auto err = db.do_writes([&](sqlite3*) {
            REQUIRE(db.do_write("INSERT INTO parent VALUES (1)").ok());
            return db.do_write("INSERT INTO parent VALUES (1)");
        });
        REQUIRE_FALSE(err.ok());
    }
    SECTION("the callback throws") {
        auto batch = [&](sqlite3*) -> mgpp::err {
            REQUIRE(db.do_write("INSERT INTO parent VALUES (1)").ok());
            throw std::runtime_error("cancel batch");
        };
        REQUIRE_THROWS_AS(db.do_writes(batch), std::runtime_error);
    }
    SECTION("a deferred foreign key fails only at commit") {
        auto err = db.do_writes([&](sqlite3*) {
            auto inserted = db.do_write("INSERT INTO child VALUES (1)");
            REQUIRE(inserted.ok());
            return inserted;
        });
        REQUIRE_FALSE(err.ok());
    }

    REQUIRE(sqlite3_get_autocommit(db.native()) != 0);
    std::string rows;
    REQUIRE(db.do_read("SELECT (SELECT count(*) FROM parent) + (SELECT count(*) FROM child)",
                       [&](int, char** values, char**) { rows = values[0]; return 0; }).ok());
    CHECK(rows == "0");
    REQUIRE(db.do_writes([&](sqlite3*) { return db.do_write("INSERT INTO parent VALUES (1)"); }).ok());
}

TEST_CASE("sqlite3_hdl - busy retries start with a clean transaction", "[sqlite3_hdl]")
{
    using namespace std::chrono_literals;
    auto opened = mmbkpp::strg::sqlite3_hdl::open_to_shared(":memory:");
    REQUIRE(opened);
    auto& db = *opened.value();
    REQUIRE(db.do_write_wait_for("CREATE TABLE items(id INTEGER PRIMARY KEY)", 0ms).ok());

    int attempts = 0;
    auto write = [&](sqlite3*) {
        REQUIRE(db.do_write("INSERT INTO items VALUES (1)").ok());
        if (++attempts == 1)
            return mgpp::err{MGEC__DATABASE_BUSY, "retry this batch"};
        return mgpp::err::make_ok();
    };
    SECTION("retry after a transient failure") {
        REQUIRE(db.do_writes_wait_for(5s, write).ok());
        CHECK(attempts == 2);
    }
    SECTION("zero timeout allows only the initial attempt") {
        REQUIRE(db.do_writes_wait_for(0ms, write).code() == MGEC__DATABASE_BUSY);
        CHECK(attempts == 1);
    }
    int rows = 0;
    REQUIRE(db.do_read_wait_for("SELECT id FROM items", 0ms,
                [&](int, char**, char**) { ++rows; return 0; }).ok());
    CHECK(rows == attempts - 1);
}

namespace {
    bool g_preclose_called = false;
    bool g_preclose_ud_ok = false;
    bool g_close_called = false;
    bool g_close_ud_ok = false;
    const void* g_expected_ud = nullptr;

    void test_preclose_cb(mmbkpp::strg::sqlite3_hdl*, const std::shared_ptr<void>& ud)
    {
        g_preclose_called = true;
        g_preclose_ud_ok = (ud.get() == g_expected_ud);
    }

    void test_close_cb(const std::shared_ptr<void>& ud)
    {
        g_close_called = true;
        g_close_ud_ok = (ud.get() == g_expected_ud);
    }
}

TEST_CASE("sqlite3_hdl - callbacks", "[sqlite3_hdl]")
{
    auto db_path = make_temp_db("callbacks");
    
    sqlite3* raw = nullptr;
    int rc = sqlite3_open(db_path.string().c_str(), &raw);
    REQUIRE(rc == SQLITE_OK);
    
    g_preclose_called = false;
    g_close_called = false;
    g_preclose_ud_ok = false;
    g_close_ud_ok = false;

    std::shared_ptr<void> userdata = std::make_shared<int>(42);
    g_expected_ud = userdata.get();
    
    {
        auto hdl = mmbkpp::strg::sqlite3_hdl::take(raw);
        hdl->set_userdata(userdata);
        hdl->set_preclose_cb(&test_preclose_cb);
        hdl->set_close_cb(&test_close_cb);
    }
    
    REQUIRE(g_preclose_called);
    REQUIRE(g_close_called);
    REQUIRE(g_preclose_ud_ok);
    REQUIRE(g_close_ud_ok);
    
    fs::remove(db_path);
}

TEST_CASE("sqlite3_hdl - invalid sql", "[sqlite3_hdl]")
{
    auto db_path = make_temp_db("invalid");
    
    sqlite3* raw = nullptr;
    int rc = sqlite3_open(db_path.string().c_str(), &raw);
    REQUIRE(rc == SQLITE_OK);
    
    auto hdl = mmbkpp::strg::sqlite3_hdl::take(raw);
    
    auto err = hdl->do_write("INVALID SQL SYNTAX;");
    REQUIRE(!err.ok());
    
    hdl.reset();
    fs::remove(db_path);
}

TEST_CASE("sqlite3_hdl - userdata accessor", "[sqlite3_hdl]")
{
    auto db_path = make_temp_db("userdata");
    
    sqlite3* raw = nullptr;
    int rc = sqlite3_open(db_path.string().c_str(), &raw);
    REQUIRE(rc == SQLITE_OK);
    
    auto hdl = mmbkpp::strg::sqlite3_hdl::take(raw);
    
    std::shared_ptr<void> ud = std::make_shared<std::string>("test_data");
    hdl->set_userdata(ud);
    
    auto retrieved = hdl->userdata();
    REQUIRE(retrieved.get() == ud.get());
    
    hdl.reset();
    fs::remove(db_path);
}

// ============================================================================
// sqlite3_hdl move semantics
// ============================================================================
//
// Both types own a raw C handle and close it in the destructor, so the move
// operations must hand the handle over instead of copying the pointer. The
// move constructor empties the source; move assignment swaps the two objects'
// state, so each handle keeps exactly one owner but the moved-from object is
// not empty (it keeps whatever the destination used to own).

TEST_CASE("sqlite3_hdl - move constructor transfers ownership", "[sqlite3_hdl]")
{
    auto db_path = make_temp_db("move_ctor");

    sqlite3* raw = nullptr;
    int rc = sqlite3_open(db_path.string().c_str(), &raw);
    REQUIRE(rc == SQLITE_OK);

    std::shared_ptr<void> userdata = std::make_shared<int>(7);

    {
        auto src = mmbkpp::strg::sqlite3_hdl::take(raw);
        src->set_userdata(userdata);
        REQUIRE(src->native() == raw);

        mmbkpp::strg::sqlite3_hdl dst = std::move(*src);

        // The handle and its userdata travel together, and the source is emptied.
        REQUIRE(dst.native() == raw);
        REQUIRE(dst.userdata().get() == userdata.get());
        REQUIRE(src->native() == nullptr);
        REQUIRE(src->userdata().get() == nullptr);
    }

    fs::remove(db_path);
}

TEST_CASE("sqlite3_hdl - move assignment swaps ownership", "[sqlite3_hdl]")
{
    auto path_a = make_temp_db("move_assign_a");
    auto path_b = make_temp_db("move_assign_b");

    sqlite3* raw_a = nullptr;
    sqlite3* raw_b = nullptr;
    REQUIRE(sqlite3_open(path_a.string().c_str(), &raw_a) == SQLITE_OK);
    REQUIRE(sqlite3_open(path_b.string().c_str(), &raw_b) == SQLITE_OK);
    REQUIRE(raw_a != raw_b);

    {
        auto lhs = mmbkpp::strg::sqlite3_hdl::take(raw_a);
        auto rhs = mmbkpp::strg::sqlite3_hdl::take(raw_b);
        REQUIRE(lhs->native() == raw_a);
        REQUIRE(rhs->native() == raw_b);

        *lhs = std::move(*rhs);

        // The destination takes the source's handle; the source keeps the handle
        // the destination used to own, so nothing is closed or leaked here.
        REQUIRE(lhs->native() == raw_b);
        REQUIRE(rhs->native() == raw_a);
        REQUIRE(lhs->native() != rhs->native());
    }

    fs::remove(path_a);
    fs::remove(path_b);
}

// ============================================================================
// lmdb_based_id_mapper tests
// ============================================================================

static fs::path make_temp_dir(const char* name)
{
    auto ts = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    fs::path p = fs::temp_directory_path() / ("mmbk_lmdb_" + std::to_string(ts) + "_" + name);
    fs::create_directories(p);
    return p;
}

// Writes the persisted self-increment counter directly, so the near-limit
// behaviour can be exercised without inserting billions of ids.
static int seed_self_incr_counter(const fs::path& dir, int32_t value)
{
    const std::string env_path = (dir / "id_mapp" / "strnum.db").string();
    MDB_env* env = nullptr;
    int rc = mdb_env_create(&env);
    if (rc == 0)
        rc = mdb_env_set_mapsize(env, 10485760);
    if (rc == 0)
        rc = mdb_env_open(env, env_path.c_str(), MDB_CREATE | MDB_WRITEMAP, 0664);
    if (rc == 0) {
        MDB_txn* txn = nullptr;
        rc = mdb_txn_begin(env, nullptr, 0, &txn);
        if (rc == 0) {
            MDB_dbi dbi = 0;
            rc = mdb_dbi_open(txn, nullptr, 0, &dbi);
            if (rc == 0) {
                const char* name = "__INTERVAL__.SELF_INCR_INDEX";
                const uint32_t uvalue = static_cast<uint32_t>(value);
                uint8_t buf[sizeof(uvalue)] = {
                    static_cast<uint8_t>(uvalue & 0xff),
                    static_cast<uint8_t>((uvalue >> 8) & 0xff),
                    static_cast<uint8_t>((uvalue >> 16) & 0xff),
                    static_cast<uint8_t>((uvalue >> 24) & 0xff)
                };
                MDB_val key = { std::strlen(name), (void*)name };
                MDB_val val = { sizeof(buf), buf };
                rc = mdb_put(txn, dbi, &key, &val, 0);
            }
            if (rc == 0)
                rc = mdb_txn_commit(txn);
            else
                mdb_txn_abort(txn);
        }
    }
    if (env != nullptr)
        mdb_env_close(env);
    return rc;
}

TEST_CASE("lmdb_based_id_mapper - basic insert and get", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("basic");
    temp_dir_guard dir_guard{ dir };
    
    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    
    // Insert
    auto [num_id, err] = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ "test_id", 7 } });
    REQUIRE(err.ok());
    REQUIRE(num_id > 0);
    
    // Get back
    auto [str_id, err2] = mapper.get_id(num_id);
    REQUIRE(err2.ok());
    REQUIRE(str_id == "test_id");
    
    // Get num from str
    auto [num_id2, err3] = mapper.get_id(memepp::buffer_view{ memepp::string_view{ "test_id", 7 } });
    REQUIRE(err3.ok());
    REQUIRE(num_id2 == num_id);

}

TEST_CASE("lmdb_based_id_mapper - insert with explicit id", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("explicit");
    temp_dir_guard dir_guard{ dir };
    
    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    
    // Insert with explicit num_id
    auto err = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ "test_id", 7 } }, 12345);
    REQUIRE(err.ok());
    
    // Verify
    auto [num_id, err2] = mapper.get_id(memepp::buffer_view{ memepp::string_view{ "test_id", 7 } });
    REQUIRE(err2.ok());
    REQUIRE(num_id == 12345);

}

TEST_CASE("lmdb_based_id_mapper - remove_id", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("remove");
    temp_dir_guard dir_guard{ dir };
    
    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    
    // Insert
    auto [num_id, err] = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ "test_id", 7 } });
    REQUIRE(err.ok());
    
    // Remove by str_id and num_id
    err = mapper.remove_id(memepp::buffer_view{ memepp::string_view{ "test_id", 7 } }, num_id);
    REQUIRE(err.ok());
    
    // Verify removed
    auto [str_id, err2] = mapper.get_id(num_id);
    REQUIRE(!err2.ok());

}

TEST_CASE("lmdb_based_id_mapper - remove_id by str only", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("remove_str");
    temp_dir_guard dir_guard{ dir };
    
    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    
    // Insert
    auto [num_id, err] = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ "test_id", 7 } });
    REQUIRE(err.ok());
    
    // Remove by str only
    err = mapper.remove_id(memepp::buffer_view{ memepp::string_view{ "test_id", 7 } });
    REQUIRE(err.ok());
    
    // Verify removed
    auto [str_id, err2] = mapper.get_id(num_id);
    REQUIRE(!err2.ok());

}

TEST_CASE("lmdb_based_id_mapper - remove_id by num only", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("remove_num");
    temp_dir_guard dir_guard{ dir };
    
    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    
    // Insert
    auto [num_id, err] = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ "test_id", 7 } });
    REQUIRE(err.ok());
    
    // Remove by num only
    err = mapper.remove_id(num_id);
    REQUIRE(err.ok());
    
    // Verify removed
    auto [str_id, err2] = mapper.get_id(num_id);
    REQUIRE(!err2.ok());

}

TEST_CASE("lmdb_based_id_mapper - custom generator", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("generator");
    temp_dir_guard dir_guard{ dir };
    
    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    
    std::atomic<uint32_t> next_id{ 100 };
    mapper.set_num_generator([&](const memepp::buffer_view&, size_t) -> uint32_t {
        return next_id.fetch_add(1);
    });
    
    auto [num_id, err] = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ "test_id", 7 } });
    REQUIRE(err.ok());
    REQUIRE(num_id >= 100);

}

TEST_CASE("lmdb_based_id_mapper - get non-existent", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("nonexistent");
    temp_dir_guard dir_guard{ dir };
    
    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    
    // Get non-existent num_id
    auto [str_id, err] = mapper.get_id(99999);
    REQUIRE(!err.ok());
    
    // Get non-existent str_id
    auto [num_id, err2] = mapper.get_id(memepp::buffer_view{ memepp::string_view{ "nonexistent", 11 } });
    REQUIRE(!err2.ok());

}

TEST_CASE("lmdb_based_id_mapper - multiple inserts", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("multi");
    temp_dir_guard dir_guard{ dir };
    
    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    
    // Insert multiple
    std::vector<std::pair<std::string, uint32_t>> mappings;
    for (int i = 0; i < 10; ++i) {
        std::string str_id = "id_" + std::to_string(i);
        auto [num_id, err] = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ str_id.c_str(), static_cast<memepp::string_view::size_type>(str_id.size()) } });
        REQUIRE(err.ok());
        mappings.push_back({ str_id, num_id });
    }
    
    // Verify all
    for (const auto& [str_id, num_id] : mappings) {
        auto [str_back, err] = mapper.get_id(num_id);
        REQUIRE(err.ok());
        REQUIRE(str_back == memepp::string_view{ str_id.c_str(), static_cast<memepp::string_view::size_type>(str_id.size()) });
        
        auto [num_back, err2] = mapper.get_id(memepp::buffer_view{ memepp::string_view{ str_id.c_str(), static_cast<memepp::string_view::size_type>(str_id.size()) } });
        REQUIRE(err2.ok());
        REQUIRE(num_back == num_id);
    }

}

// --- R08: insert must be a lookup-or-create, not an unconditional allocate ---

static memepp::buffer_view id_bv(const char* s)
{
    return memepp::buffer_view{ memepp::string_view{ s,
        static_cast<memepp::string_view::size_type>(std::strlen(s)) } };
}

// Counts the keys stored in one of the two tables. Only valid once the mapper
// is gone: LMDB must not have the same environment open twice in one process.
static long count_table_entries(const fs::path& dir, const char* table)
{
    const std::string env_path =
        (dir / "id_mapp" / (std::string(table) + ".db")).string();

    long count = -1;
    MDB_env* env = nullptr;
    if (mdb_env_create(&env) != 0)
        return -1;
    mdb_env_set_mapsize(env, 10485760);
    if (mdb_env_open(env, env_path.c_str(), MDB_RDONLY, 0664) == 0) {
        MDB_txn* txn = nullptr;
        if (mdb_txn_begin(env, nullptr, MDB_RDONLY, &txn) == 0) {
            MDB_dbi dbi = 0;
            if (mdb_dbi_open(txn, nullptr, 0, &dbi) == 0) {
                MDB_stat st;
                std::memset(&st, 0, sizeof(st));
                if (mdb_stat(txn, dbi, &st) == 0)
                    count = static_cast<long>(st.ms_entries);
                mdb_dbi_close(env, dbi);
            }
            mdb_txn_abort(txn);
        }
    }
    mdb_env_close(env);
    return count;
}

TEST_CASE("lmdb_based_id_mapper - mismatched remove is refused and preserves both directions", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("remove_mismatch");
    temp_dir_guard dir_guard{ dir };

    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        REQUIRE(mapper.insert_id(id_bv("A"), 1).ok());
        REQUIRE(mapper.insert_id(id_bv("B"), 2).ok());

        // "A" is mapped to 1 and 2 belongs to "B"; removing the cross pair
        // must be refused instead of deleting strnum["A"] and numstr[2].
        auto err = mapper.remove_id(id_bv("A"), static_cast<uint32_t>(2));
        REQUIRE(!err.ok());
        REQUIRE(err.code() == MGEC__EXIST);

        auto [num_a, e_a] = mapper.get_id(id_bv("A"));
        REQUIRE(e_a.ok());
        REQUIRE(num_a == 1);

        auto [str_1, e_1] = mapper.get_id(static_cast<uint32_t>(1));
        REQUIRE(e_1.ok());
        REQUIRE(str_1 == "A");

        auto [num_b, e_b] = mapper.get_id(id_bv("B"));
        REQUIRE(e_b.ok());
        REQUIRE(num_b == 2);

        auto [str_2, e_2] = mapper.get_id(static_cast<uint32_t>(2));
        REQUIRE(e_2.ok());
        REQUIRE(str_2 == "B");
    }

    REQUIRE(count_table_entries(dir, "strnum") == 2);
    REQUIRE(count_table_entries(dir, "numstr") == 2);
}

TEST_CASE("lmdb_based_id_mapper - continuous read and write keeps both directions", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("rw_continuous");
    temp_dir_guard dir_guard{ dir };

    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

    std::vector<std::pair<std::string, uint32_t>> live;
    for (int i = 0; i < 24; ++i) {
        std::string s = "rw-" + std::to_string(i);
        auto [num, err] = mapper.insert_id(id_bv(s.c_str()));
        REQUIRE(err.ok());
        live.emplace_back(s, num);

        auto [by_str, e1] = mapper.get_id(id_bv(s.c_str()));
        REQUIRE(e1.ok());
        REQUIRE(by_str == num);
        auto [by_num, e2] = mapper.get_id(num);
        REQUIRE(e2.ok());
        REQUIRE(by_num == s.c_str());

        if (i % 3 == 0) {
            auto victim = live.front();
            live.erase(live.begin());
            REQUIRE(mapper.remove_id(id_bv(victim.first.c_str()), victim.second).ok());

            auto [gone_by_str, e3] = mapper.get_id(id_bv(victim.first.c_str()));
            REQUIRE(!e3.ok());
            auto [gone_by_num, e4] = mapper.get_id(victim.second);
            REQUIRE(!e4.ok());
        }
    }

    for (const auto& entry : live) {
        auto [by_str, e1] = mapper.get_id(id_bv(entry.first.c_str()));
        REQUIRE(e1.ok());
        REQUIRE(by_str == entry.second);
        auto [by_num, e2] = mapper.get_id(entry.second);
        REQUIRE(e2.ok());
        REQUIRE(by_num == entry.first.c_str());
    }
}

TEST_CASE("lmdb_based_id_mapper - remove then reinsert keeps both directions", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("remove_reinsert_bidir");
    temp_dir_guard dir_guard{ dir };

    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

    auto [first, e1] = mapper.insert_id(id_bv("reinsert-A"));
    REQUIRE(e1.ok());

    auto [first_num, e2] = mapper.get_id(id_bv("reinsert-A"));
    REQUIRE(e2.ok());
    REQUIRE(first_num == first);
    auto [first_str, e3] = mapper.get_id(first);
    REQUIRE(e3.ok());
    REQUIRE(first_str == "reinsert-A");

    REQUIRE(mapper.remove_id(id_bv("reinsert-A")).ok());
    auto [gone_num, e4] = mapper.get_id(id_bv("reinsert-A"));
    REQUIRE(!e4.ok());
    auto [gone_str, e5] = mapper.get_id(first);
    REQUIRE(!e5.ok());

    auto [second, e6] = mapper.insert_id(id_bv("reinsert-A"));
    REQUIRE(e6.ok());
    REQUIRE(second != first);

    auto [second_num, e7] = mapper.get_id(id_bv("reinsert-A"));
    REQUIRE(e7.ok());
    REQUIRE(second_num == second);
    auto [second_str, e8] = mapper.get_id(second);
    REQUIRE(e8.ok());
    REQUIRE(second_str == "reinsert-A");

    auto [old_num, e9] = mapper.get_id(first);
    REQUIRE(!e9.ok());
}

TEST_CASE("lmdb_based_id_mapper - reopen keeps both directions", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("reopen_bidir");
    temp_dir_guard dir_guard{ dir };

    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        REQUIRE(mapper.insert_id(id_bv("A"), 11).ok());
        REQUIRE(mapper.insert_id(id_bv("B"), 22).ok());
    }

    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        auto [num_a, e1] = mapper.get_id(id_bv("A"));
        REQUIRE(e1.ok());
        REQUIRE(num_a == 11);
        auto [str_11, e2] = mapper.get_id(static_cast<uint32_t>(11));
        REQUIRE(e2.ok());
        REQUIRE(str_11 == "A");

        auto [num_b, e3] = mapper.get_id(id_bv("B"));
        REQUIRE(e3.ok());
        REQUIRE(num_b == 22);
        auto [str_22, e4] = mapper.get_id(static_cast<uint32_t>(22));
        REQUIRE(e4.ok());
        REQUIRE(str_22 == "B");
    }
}

TEST_CASE("lmdb_based_id_mapper - duplicate insert returns the stored num", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("dup_str");
    temp_dir_guard dir_guard{ dir };

    uint32_t first_num = 0;
    uint32_t second_num = 0;
    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        auto [n1, e1] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(e1.ok());
        auto [n2, e2] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(e2.ok());
        first_num = n1;
        second_num = n2;

        // both directions still agree
        auto [by_num, e3] = mapper.get_id(n1);
        REQUIRE(e3.ok());
        REQUIRE(by_num == "dev-A");

        auto [by_str, e4] = mapper.get_id(id_bv("dev-A"));
        REQUIRE(e4.ok());
        REQUIRE(by_str == n1);
    }

    REQUIRE(second_num == first_num);

    // one string -> one key per table; strnum also holds the counter key
    REQUIRE(count_table_entries(dir, "strnum") == 2);
    REQUIRE(count_table_entries(dir, "numstr") == 1);
}

TEST_CASE("lmdb_based_id_mapper - duplicate insert leaves no ghost after remove", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("dup_ghost");
    temp_dir_guard dir_guard{ dir };

    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        auto [num, err] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(err.ok());

        auto [num2, err2] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(err2.ok());
        REQUIRE(num2 == num);

        REQUIRE(mapper.remove_id(id_bv("dev-A")).ok());

        // a leftover numstr entry would still answer here
        auto [by_num, e2] = mapper.get_id(num);
        REQUIRE(!e2.ok());

        auto [by_str, e3] = mapper.get_id(id_bv("dev-A"));
        REQUIRE(!e3.ok());
    }

    REQUIRE(count_table_entries(dir, "numstr") == 0);
}

TEST_CASE("lmdb_based_id_mapper - explicit num already taken is refused", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("dup_num");
    temp_dir_guard dir_guard{ dir };

    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

    REQUIRE(mapper.insert_id(id_bv("dev-B"), 7).ok());

    // num 7 belongs to dev-B: dev-C must not take it over
    auto err = mapper.insert_id(id_bv("dev-C"), 7);
    REQUIRE(!err.ok());
    REQUIRE(err.code() == MGEC__EXIST);

    auto [num, e1] = mapper.get_id(id_bv("dev-B"));
    REQUIRE(e1.ok());
    REQUIRE(num == 7);

    auto [str, e2] = mapper.get_id(static_cast<uint32_t>(7));
    REQUIRE(e2.ok());
    REQUIRE(str == "dev-B");

    // dev-C was not registered at all
    auto [num_c, e3] = mapper.get_id(id_bv("dev-C"));
    REQUIRE(!e3.ok());
}

TEST_CASE("lmdb_based_id_mapper - explicit insert keeps the mapping stable", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("dup_same");
    temp_dir_guard dir_guard{ dir };

    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        // the same pair twice is a no-op
        REQUIRE(mapper.insert_id(id_bv("dev-B"), 7).ok());
        REQUIRE(mapper.insert_id(id_bv("dev-B"), 7).ok());

        // an automatic insert must find the existing mapping, not allocate
        auto [auto_num, e1] = mapper.insert_id(id_bv("dev-B"));
        REQUIRE(e1.ok());
        REQUIRE(auto_num == 7);

        // rebinding the string to another num is refused
        auto err = mapper.insert_id(id_bv("dev-B"), 8);
        REQUIRE(!err.ok());
        REQUIRE(err.code() == MGEC__EXIST);

        auto [str, e2] = mapper.get_id(static_cast<uint32_t>(7));
        REQUIRE(e2.ok());
        REQUIRE(str == "dev-B");

        auto [num_8, e3] = mapper.get_id(static_cast<uint32_t>(8));
        REQUIRE(!e3.ok());
    }

    REQUIRE(count_table_entries(dir, "numstr") == 1);
}

// Only use these helpers after the mapper has closed both environments.
static mmbkpp::app::lmdb_env open_mapper_table(const fs::path& dir, const char* table, unsigned flags)
{
    const auto path = (dir / "id_mapp" / (std::string(table) + ".db")).string();
    MDB_env* raw = nullptr;
    REQUIRE(mdb_env_create(&raw) == 0);
    mmbkpp::app::lmdb_env env(raw);
    REQUIRE(mdb_env_set_mapsize(raw, 10485760) == 0);
    REQUIRE(mdb_env_open(raw, path.c_str(), flags, 0664) == 0);
    return env;
}

static size_t mapper_table_txnid(const fs::path& dir, const char* table)
{
    auto env = open_mapper_table(dir, table, MDB_RDONLY);
    MDB_envinfo info{};
    REQUIRE(mdb_env_info(env.native_handle(), &info) == 0);
    return info.me_last_txnid;
}

static void clear_mapper_table(const fs::path& dir, const char* table)
{
    auto env = open_mapper_table(dir, table, MDB_WRITEMAP);
    auto err = env.do_write([](MDB_env*, MDB_txn* txn, MDB_dbi dbi) {
        REQUIRE(mdb_drop(txn, dbi, 0) == 0);
        return mgpp::err::make_ok();
    });
    REQUIRE(err.ok());
}

TEST_CASE("lmdb_based_id_mapper - explicit registration writes only missing directions",
          "[lmdb_based_id_mapper][lmdb_explicit]")
{
    const auto dir = make_temp_dir("explicit_txn");
    temp_dir_guard dir_guard{ dir };
    const auto path = dir.string();
    using mapper_t = mmbkpp::app::lmdb_based_id_mapper<uint32_t>;
    const memepp::string_view name{ "dev\0B", 5 };
    const memepp::buffer_view key{ name };
    {
        mapper_t mapper;
        mapper.set_dir_path(path.c_str());
        REQUIRE(mapper.insert_id(key, 7).ok());
    }

    bool missing_forward = false, missing_reverse = false;
    SECTION("complete pair") {}
    SECTION("missing forward") {
        clear_mapper_table(dir, "strnum");
        missing_forward = true;
    }
    SECTION("missing reverse") {
        clear_mapper_table(dir, "numstr");
        missing_reverse = true;
    }

    const auto forward = mapper_table_txnid(dir, "strnum");
    const auto reverse = mapper_table_txnid(dir, "numstr");
    {
        mapper_t mapper;
        mapper.set_dir_path(path.c_str());
        for (int i = 0; i < 8; ++i)
            REQUIRE(mapper.insert_id(key, 7).ok());
        // A shared prefix up to a NUL byte is not a matching reverse value.
        const memepp::buffer_view other{ memepp::string_view{ "dev\0C", 5 } };
        REQUIRE(mapper.insert_id(other, 7).code() == MGEC__EXIST);
    }
    REQUIRE(mapper_table_txnid(dir, "strnum") == forward + missing_forward);
    REQUIRE(mapper_table_txnid(dir, "numstr") == reverse + missing_reverse);

    mapper_t reopened;
    reopened.set_dir_path(path.c_str());
    auto [num, e1] = reopened.get_id(key);
    REQUIRE(e1.ok());
    REQUIRE(num == 7);
    auto [str, e2] = reopened.get_id(uint32_t(7));
    REQUIRE(e2.ok());
    REQUIRE(str == name);
}

TEST_CASE("lmdb_based_id_mapper - repeat insert does not consume nums", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("dup_budget");
    temp_dir_guard dir_guard{ dir };

    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        auto [first, e1] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(e1.ok());

        for (int i = 0; i < 3; ++i) {
            auto [again, e] = mapper.insert_id(id_bv("dev-A"));
            REQUIRE(e.ok());
            REQUIRE(again == first);
        }

        // the counter must not have been touched by those three repeats
        auto [next_num, e2] = mapper.insert_id(id_bv("dev-B"));
        REQUIRE(e2.ok());
        REQUIRE(next_num == first + 1);
    }

    REQUIRE(count_table_entries(dir, "strnum") == 3);   // dev-A, dev-B, counter
    REQUIRE(count_table_entries(dir, "numstr") == 2);
}

TEST_CASE("lmdb_based_id_mapper - custom generator runs once per string", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("dup_generator");
    temp_dir_guard dir_guard{ dir };

    int calls = 0;
    uint32_t next_id = 100;
    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
        mapper.set_num_generator([&calls, &next_id](const memepp::buffer_view&, size_t) -> uint32_t {
            ++calls;
            return next_id++;
        });

        auto [n1, e1] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(e1.ok());
        REQUIRE(n1 == 100);

        auto [n1_again, e2] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(e2.ok());
        REQUIRE(n1_again == n1);

        auto [n2, e3] = mapper.insert_id(id_bv("dev-B"));
        REQUIRE(e3.ok());
        REQUIRE(n2 == 101);
    }

    REQUIRE(calls == 2);   // the repeat never reached the generator
}

TEST_CASE("lmdb_based_id_mapper - the mapping survives reopening", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("dup_reopen");
    temp_dir_guard dir_guard{ dir };

    uint32_t first = 0;
    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
        auto [n, e] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(e.ok());
        first = n;
    }

    {
        // fresh instance: the counter is reloaded from the database
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        auto [same, e1] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(e1.ok());
        REQUIRE(same == first);

        auto [next_num, e2] = mapper.insert_id(id_bv("dev-B"));
        REQUIRE(e2.ok());
        REQUIRE(next_num == first + 1);

        auto [by_num, e3] = mapper.get_id(first);
        REQUIRE(e3.ok());
        REQUIRE(by_num == "dev-A");
    }

    REQUIRE(count_table_entries(dir, "numstr") == 2);
}

TEST_CASE("lmdb_based_id_mapper - reinsert after remove allocates a new num", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("dup_reinsert");
    temp_dir_guard dir_guard{ dir };

    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        auto [n1, e1] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(e1.ok());

        REQUIRE(mapper.remove_id(id_bv("dev-A")).ok());

        auto [n2, e2] = mapper.insert_id(id_bv("dev-A"));
        REQUIRE(e2.ok());
        REQUIRE(n2 != n1);
        REQUIRE(n2 == n1 + 1);          // removed nums are not handed out again

        auto [old_str, e3] = mapper.get_id(n1);
        REQUIRE(!e3.ok());

        auto [by_str, e4] = mapper.get_id(id_bv("dev-A"));
        REQUIRE(e4.ok());
        REQUIRE(by_str == n2);
    }

    REQUIRE(count_table_entries(dir, "strnum") == 2);   // dev-A, counter
    REQUIRE(count_table_entries(dir, "numstr") == 1);
}

TEST_CASE("lmdb_based_id_mapper - a refused num becomes usable once freed", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("dup_reuse");
    temp_dir_guard dir_guard{ dir };

    {
        mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        REQUIRE(mapper.insert_id(id_bv("dev-B"), 7).ok());

        auto err = mapper.insert_id(id_bv("dev-C"), 7);
        REQUIRE(!err.ok());
        REQUIRE(err.code() == MGEC__EXIST);

        // freeing the owner releases the num for somebody else
        REQUIRE(mapper.remove_id(id_bv("dev-B")).ok());
        REQUIRE(mapper.insert_id(id_bv("dev-C"), 7).ok());

        auto [str, e1] = mapper.get_id(static_cast<uint32_t>(7));
        REQUIRE(e1.ok());
        REQUIRE(str == "dev-C");

        auto [num_b, e2] = mapper.get_id(id_bv("dev-B"));
        REQUIRE(!e2.ok());
    }

    REQUIRE(count_table_entries(dir, "numstr") == 1);
}

TEST_CASE("lmdb_based_id_mapper - setters and getters", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("setters");
    temp_dir_guard dir_guard{ dir };
    
    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    
    // Test set_dir_path and dir_path
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    auto path = mapper.dir_path();
    auto dir_str = dir.string();
    REQUIRE(path == memepp::string_view{ dir_str.c_str(), static_cast<memepp::string_view::size_type>(dir_str.size()) });
    
    // Test set_db_mapsize and db_mapsize
    mapper.set_db_mapsize(1024 * 1024);
    auto size = mapper.db_mapsize();
    REQUIRE(size == 1024 * 1024);

}

TEST_CASE("lmdb_based_id_mapper - signed counter exhaustion", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("int32_exhaust");
    temp_dir_guard dir_guard{ dir };

    using mapper_t = mmbkpp::app::lmdb_based_id_mapper<int32_t>;

    // Create the environment layout and the first mapping, then close the mapper.
    {
        mapper_t mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
        auto [id, err] = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ "seed", 4 } });
        REQUIRE(err.ok());
        REQUIRE(id == 1);
    }

    // Seed the persisted counter to INT_MAX - 1.
    REQUIRE(seed_self_incr_counter(dir, 2147483646) == 0);

    {
        mapper_t mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        // INT_MAX itself is still a valid id.
        auto [id1, err1] = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ "n1", 2 } });
        REQUIRE(err1.ok());
        REQUIRE(id1 == 2147483647);

        // The next one must fail instead of wrapping to INT_MIN.
        auto [id2, err2] = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ "n2", 2 } });
        REQUIRE(!err2.ok());
        REQUIRE(id2 == -1);
    }
}

#ifdef MMBKPP_LMDB_TEST_FAULTS
TEST_CASE("lmdb_based_id_mapper - explicit rollback preserves a pre-existing forward mapping",
          "[lmdb_based_id_mapper][lmdb_explicit]")
{
    const auto dir = make_temp_dir("explicit_rollback");
    temp_dir_guard dir_guard{ dir };
    const auto path = dir.string();
    using mapper_t = mmbkpp::app::lmdb_based_id_mapper<uint32_t>;
    bool existed = false;
    SECTION("new registration") {}
    SECTION("repairing a missing reverse mapping") {
        {
            mapper_t mapper;
            mapper.set_dir_path(path.c_str());
            REQUIRE(mapper.insert_id(id_bv("A"), 7).ok());
        }
        clear_mapper_table(dir, "numstr");
        existed = true;
    }

    {
        mapper_t mapper;
        mapper.set_dir_path(path.c_str());
        mapper_t::s_numstr_commit_fail = MDB_MAP_FULL;
        auto err = mapper.insert_id(id_bv("A"), 7);
        mapper_t::s_numstr_commit_fail = 0;
        REQUIRE_FALSE(err.ok());
    }

    mapper_t reopened;
    reopened.set_dir_path(path.c_str());
    auto [num, e1] = reopened.get_id(id_bv("A"));
    REQUIRE(e1.ok() == existed);
    if (existed)
        REQUIRE(num == 7);
    REQUIRE_FALSE(std::get<1>(reopened.get_id(uint32_t(7))).ok());
    REQUIRE(reopened.insert_id(id_bv("A"), 7).ok());
}

TEST_CASE("lmdb_based_id_mapper - numstr commit failure rolls back strnum", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("rollback");
    temp_dir_guard dir_guard{ dir };

    using mapper_t = mmbkpp::app::lmdb_based_id_mapper<uint32_t>;

    {
        mapper_t mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        // Force the second commit to fail after the strnum transaction committed.
        mapper_t::s_numstr_commit_fail = MDB_MAP_FULL;
        auto [id, err] = mapper.insert_id(memepp::buffer_view{ memepp::string_view{ "k", 1 } });
        mapper_t::s_numstr_commit_fail = 0;

        REQUIRE(!err.ok());
        REQUIRE(id == 0xFFFFFFFFu);
    }

    {
        mapper_t mapper;
        mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        // The strnum record must have been removed by the rollback.
        auto [id, err] = mapper.get_id(memepp::buffer_view{ memepp::string_view{ "k", 1 } });
        REQUIRE(!err.ok());
    }
}
#endif

// ============================================================================
// lmdb_env move semantics
// ============================================================================

TEST_CASE("lmdb_env - move constructor transfers ownership", "[lmdb_env]")
{
    auto dir = make_temp_dir("env_move_ctor");
    temp_dir_guard dir_guard{ dir };

    MDB_env* raw = nullptr;
    REQUIRE(mdb_env_create(&raw) == 0);
    REQUIRE(mdb_env_set_mapsize(raw, 1048576) == 0);
    REQUIRE(mdb_env_open(raw, dir.string().c_str(), MDB_CREATE, 0664) == 0);

    {
        mmbkpp::app::lmdb_env src(raw);
        REQUIRE(src.native_handle() == raw);

        mmbkpp::app::lmdb_env dst = std::move(src);

        REQUIRE(dst.native_handle() == raw);
        REQUIRE(src.native_handle() == nullptr);
    }
}

TEST_CASE("lmdb_env - move assignment swaps handles", "[lmdb_env]")
{
    auto dir_a = make_temp_dir("env_move_assign_a");
    auto dir_b = make_temp_dir("env_move_assign_b");
    temp_dir_guard guard_a{ dir_a };
    temp_dir_guard guard_b{ dir_b };

    MDB_env* raw_a = nullptr;
    MDB_env* raw_b = nullptr;
    REQUIRE(mdb_env_create(&raw_a) == 0);
    REQUIRE(mdb_env_create(&raw_b) == 0);
    REQUIRE(mdb_env_set_mapsize(raw_a, 1048576) == 0);
    REQUIRE(mdb_env_set_mapsize(raw_b, 1048576) == 0);
    REQUIRE(mdb_env_open(raw_a, dir_a.string().c_str(), MDB_CREATE, 0664) == 0);
    REQUIRE(mdb_env_open(raw_b, dir_b.string().c_str(), MDB_CREATE, 0664) == 0);

    {
        mmbkpp::app::lmdb_env lhs(raw_a);
        mmbkpp::app::lmdb_env rhs(raw_b);
        REQUIRE(lhs.native_handle() == raw_a);
        REQUIRE(rhs.native_handle() == raw_b);

        lhs = std::move(rhs);

        // Same swap semantics as sqlite3_hdl: one owner per env either way.
        REQUIRE(lhs.native_handle() == raw_b);
        REQUIRE(rhs.native_handle() == raw_a);
        REQUIRE(lhs.native_handle() != rhs.native_handle());
    }
}

// ============================================================================
// lmdb_group tests
// ============================================================================

static uint32_t group_fnv1a(const std::string& s)
{
    uint32_t hash = 0x811C9DC5u;
    for (unsigned char c : s) {
        hash ^= c;
        hash *= 0x01000193u;
    }
    return hash;
}

// lmdb_group has a fixed shard count of 10 and routes on fnv1a(key) % 10.
static std::string key_for_shard(int shard, const char* prefix)
{
    for (int i = 0; i < 10000; ++i) {
        std::string k = std::string(prefix) + std::to_string(i);
        if (static_cast<int>(group_fnv1a(k) % 10u) == shard)
            return k;
    }
    return std::string();
}

TEST_CASE("lmdb_group - writes and reads back across shards", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_rw");
    temp_dir_guard dir_guard{ dir };

    const std::string k0 = key_for_shard(0, "grp-a-");
    const std::string k1 = key_for_shard(1, "grp-b-");
    REQUIRE(!k0.empty());
    REQUIRE(!k1.empty());

    const std::string v0 = "value-zero";
    const std::string v1 = "value-one";

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

    std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
    kvs.insert(std::make_pair(id_bv(k0.c_str()), id_bv(v0.c_str())));
    kvs.insert(std::make_pair(id_bv(k1.c_str()), id_bv(v1.c_str())));

    auto [ec, msg] = group.set_values(kvs);
    REQUIRE(ec == 0);

    memepp::buffer out0;
    auto [ec0, msg0] = group.get_value(id_bv(k0.c_str()), out0);
    REQUIRE(ec0 == 0);
    REQUIRE(out0.size() == v0.size());
    REQUIRE(std::memcmp(out0.data(), v0.data(), v0.size()) == 0);

    memepp::buffer out1;
    auto [ec1, msg1] = group.get_value(id_bv(k1.c_str()), out1);
    REQUIRE(ec1 == 0);
    REQUIRE(out1.size() == v1.size());
    REQUIRE(std::memcmp(out1.data(), v1.data(), v1.size()) == 0);
}

TEST_CASE("lmdb_group - env that cannot be opened leaves nothing behind", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_noenv");
    temp_dir_guard dir_guard{ dir };

    const std::string k_lo = key_for_shard(0, "grp-lo-");
    const std::string k_hi = key_for_shard(9, "grp-hi-");
    REQUIRE(!k_lo.empty());
    REQUIRE(!k_hi.empty());

    // shard 9's environment path is a plain file, so it can never be opened
    {
        std::ofstream f((dir / "lt.9.db").string().c_str());
        f << "not a directory";
    }

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

    std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
    kvs.insert(std::make_pair(id_bv(k_lo.c_str()), id_bv("lo")));
    kvs.insert(std::make_pair(id_bv(k_hi.c_str()), id_bv("hi")));

    auto [ec, msg] = group.set_values(kvs);
    REQUIRE(ec != 0);

    // every environment is opened before the first commit, so shard 0 stayed
    // untouched even though its key sorts before the broken shard
    memepp::buffer out;
    auto [ec_lo, msg_lo] = group.get_value(id_bv(k_lo.c_str()), out);
    REQUIRE(ec_lo != 0);

    const std::string text = msg.c_str();
    REQUIRE(text.find("shard 9") != std::string::npos);
}

TEST_CASE("lmdb_group - a write failure names the shard and keeps earlier shards", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_mapfull");
    temp_dir_guard dir_guard{ dir };

    const std::string k0 = key_for_shard(0, "grp-f0-");
    const std::string k1 = key_for_shard(1, "grp-f1-");
    REQUIRE(!k0.empty());
    REQUIRE(!k1.empty());

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    group.set_db_mapsize(16384);

    const std::string small = "ok";
    const std::string big(64 * 1024, 'x');   // does not fit into a 16 KiB map

    std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
    kvs.insert(std::make_pair(id_bv(k0.c_str()), id_bv(small.c_str())));
    kvs.insert(std::make_pair(id_bv(k1.c_str()), id_bv(big.c_str())));

    auto [ec, msg] = group.set_values(kvs);
    REQUIRE(ec != 0);

    const std::string text = msg.c_str();
    REQUIRE(text.find("shard 1") != std::string::npos);
    REQUIRE(text.find("already committed") != std::string::npos);

    // documented behaviour: shards below the failing one are already on disk
    memepp::buffer out;
    auto [ec0, msg0] = group.get_value(id_bv(k0.c_str()), out);
    REQUIRE(ec0 == 0);
    REQUIRE(out.size() == small.size());

    memepp::buffer out1;
    auto [ec1, msg1] = group.get_value(id_bv(k1.c_str()), out1);
    REQUIRE(ec1 != 0);
}

static memepp::buffer_view bv_of(const std::string& s)
{
    return memepp::buffer_view{ memepp::string_view{ s.c_str(),
        static_cast<memepp::string_view::size_type>(s.size()) } };
}

TEST_CASE("lmdb_group - an empty batch creates no environment", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_empty");
    temp_dir_guard dir_guard{ dir };

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

    std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;

    auto [ec, msg] = group.set_values(kvs);
    REQUIRE(ec == 0);

    std::vector<memepp::buffer> previous(3);
    REQUIRE(std::get<0>(group.get_values({}, previous)) == 0);
    REQUIRE(previous.empty());

    // nothing to write means no shard environment is opened or created
    REQUIRE(!fs::exists(dir / "lt.0.db"));
    REQUIRE(!fs::exists(dir / "lt.5.db"));
    REQUIRE(!fs::exists(dir / "lt.9.db"));
}

TEST_CASE("lmdb_group - a batch touching every shard round-trips", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_all");
    temp_dir_guard dir_guard{ dir };

    std::vector<std::string> keys;
    std::vector<std::string> vals;
    for (int shard = 0; shard < 10; ++shard) {
        const std::string k = key_for_shard(shard, "grp-all-");
        REQUIRE(!k.empty());
        keys.push_back(k);
        vals.push_back("shard-" + std::to_string(shard));
    }

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

    std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
    for (size_t i = 0; i < keys.size(); ++i)
        kvs.insert(std::make_pair(bv_of(keys[i]), bv_of(vals[i])));

    auto [ec, msg] = group.set_values(kvs);
    REQUIRE(ec == 0);

    for (int shard = 0; shard < 10; ++shard) {
        INFO("shard " << shard);
        REQUIRE(fs::exists(dir / ("lt." + std::to_string(shard) + ".db")));
    }

    std::vector<memepp::buffer_view> read_keys;
    for (const auto& k : keys)
        read_keys.push_back(bv_of(k));

    std::vector<memepp::buffer> outs;
    auto [ec2, msg2] = group.get_values(read_keys, outs);
    REQUIRE(ec2 == 0);
    REQUIRE(outs.size() == vals.size());
    for (size_t i = 0; i < vals.size(); ++i) {
        INFO("key " << keys[i]);
        REQUIRE(outs[i].size() == vals[i].size());
        REQUIRE(std::memcmp(outs[i].data(), vals[i].data(), vals[i].size()) == 0);
    }
}

TEST_CASE("lmdb_group - binary keys and values round-trip", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_binary");
    temp_dir_guard dir_guard{ dir };

    const std::string key("grp\0bin", 7);
    const std::string val("va\0lue", 6);

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

    std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
    kvs.insert(std::make_pair(bv_of(key), bv_of(val)));

    auto [ec, msg] = group.set_values(kvs);
    REQUIRE(ec == 0);

    memepp::buffer out;
    auto [ec1, msg1] = group.get_value(bv_of(key), out);
    REQUIRE(ec1 == 0);
    REQUIRE(out.size() == val.size());
    REQUIRE(std::memcmp(out.data(), val.data(), val.size()) == 0);

    // a prefix of the key is a different key, so it must not match
    const memepp::buffer_view prefix{ memepp::string_view{ key.c_str(), 3 } };
    memepp::buffer out_prefix;
    auto [ec2, msg2] = group.get_value(prefix, out_prefix);
    REQUIRE(ec2 != 0);
}

TEST_CASE("lmdb_group - overwriting a key keeps the latest value", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_overwrite");
    temp_dir_guard dir_guard{ dir };

    const std::string key = key_for_shard(4, "grp-ow-");
    REQUIRE(!key.empty());

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

    {
        const std::string first = "first";
        std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
        kvs.insert(std::make_pair(bv_of(key), bv_of(first)));
        auto [ec, msg] = group.set_values(kvs);
        REQUIRE(ec == 0);
    }

    {
        const std::string second = "second";
        std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
        kvs.insert(std::make_pair(bv_of(key), bv_of(second)));
        auto [ec, msg] = group.set_values(kvs);
        REQUIRE(ec == 0);
    }

    const std::string expect = "second";
    memepp::buffer out;
    auto [ec, msg] = group.get_value(bv_of(key), out);
    REQUIRE(ec == 0);
    REQUIRE(out.size() == expect.size());
    REQUIRE(std::memcmp(out.data(), expect.data(), expect.size()) == 0);
}

TEST_CASE("lmdb_group - a broken middle shard leaves its neighbours untouched", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_middle");
    temp_dir_guard dir_guard{ dir };

    const std::string k3 = key_for_shard(3, "grp-m3-");
    const std::string k5 = key_for_shard(5, "grp-m5-");
    const std::string k7 = key_for_shard(7, "grp-m7-");
    REQUIRE(!k3.empty());
    REQUIRE(!k5.empty());
    REQUIRE(!k7.empty());

    {
        std::ofstream f((dir / "lt.5.db").string().c_str());
        f << "not a directory";
    }

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

    std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
    kvs.insert(std::make_pair(bv_of(k3), bv_of("three")));
    kvs.insert(std::make_pair(bv_of(k5), bv_of("five")));
    kvs.insert(std::make_pair(bv_of(k7), bv_of("seven")));

    auto [ec, msg] = group.set_values(kvs);
    REQUIRE(ec != 0);

    // shard 3 sorts below the broken one and shard 7 is never reached: neither
    // may hold data, because every environment is opened before the first write
    for (const std::string* k : { &k3, &k5, &k7 }) {
        INFO("key " << *k);
        memepp::buffer out;
        auto [e, m] = group.get_value(bv_of(*k), out);
        REQUIRE(e != 0);
    }

    REQUIRE(std::string(msg.c_str()).find("shard 5") != std::string::npos);
}

TEST_CASE("lmdb_group - data written by one instance is read by the next", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_persist");
    temp_dir_guard dir_guard{ dir };

    const std::string key = key_for_shard(2, "grp-p-");
    const std::string val = "persisted";
    REQUIRE(!key.empty());

    {
        mmbkpp::app::lmdb_group group;
        group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
        kvs.insert(std::make_pair(bv_of(key), bv_of(val)));
        auto [ec, msg] = group.set_values(kvs);
        REQUIRE(ec == 0);
    }

    {
        mmbkpp::app::lmdb_group group;
        group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });

        memepp::buffer out;
        auto [ec, msg] = group.get_value(bv_of(key), out);
        REQUIRE(ec == 0);
        REQUIRE(out.size() == val.size());
        REQUIRE(std::memcmp(out.data(), val.data(), val.size()) == 0);
    }
}

static bool same_dir_path(const memepp::string& _path, const fs::path& _expected)
{
    auto text = _expected.string();
    return _path == memepp::string_view{ text.c_str(),
        static_cast<memepp::string_view::size_type>(text.size()) };
}

// --- R12: configuration setters are initialization-only once envs are open ---

TEST_CASE("lmdb_group - set_dir_path after open is ignored", "[lmdb_group]")
{
    auto dir_a = make_temp_dir("group_cfg_a");
    auto dir_b = make_temp_dir("group_cfg_b");
    temp_dir_guard guard_a{ dir_a };
    temp_dir_guard guard_b{ dir_b };

    const std::string k0 = key_for_shard(0, "grp-cfg0-");
    const std::string k1 = key_for_shard(1, "grp-cfg1-");
    const std::string k2 = key_for_shard(2, "grp-cfg2-");
    REQUIRE(!k0.empty());
    REQUIRE(!k1.empty());
    REQUIRE(!k2.empty());

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir_a.string().c_str(), static_cast<memepp::string_view::size_type>(dir_a.string().size()) });
    REQUIRE(same_dir_path(group.dir_path(), dir_a));

    {
        const std::string v0 = "a0";
        const std::string v1 = "a1";
        std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
        kvs.insert(std::make_pair(bv_of(k0), bv_of(v0)));
        kvs.insert(std::make_pair(bv_of(k1), bv_of(v1)));
        auto [ec, msg] = group.set_values(kvs);
        REQUIRE(ec == 0);
    }

    // Both shards are open in A now; switching the path must not take effect.
    group.set_dir_path(memepp::string_view{ dir_b.string().c_str(), static_cast<memepp::string_view::size_type>(dir_b.string().size()) });
    REQUIRE(same_dir_path(group.dir_path(), dir_a));

    {
        const std::string v0_new = "a0-after";
        const std::string v2 = "a2-after";
        std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
        kvs.insert(std::make_pair(bv_of(k0), bv_of(v0_new)));
        kvs.insert(std::make_pair(bv_of(k2), bv_of(v2)));
        auto [ec, msg] = group.set_values(kvs);
        REQUIRE(ec == 0);
    }

    {
        const std::string expect[] = { "a0-after", "a1", "a2-after" };
        const std::string keys[] = { k0, k1, k2 };
        for (int i = 0; i < 3; ++i) {
            memepp::buffer out;
            auto [ec, msg] = group.get_value(bv_of(keys[i]), out);
            REQUIRE(ec == 0);
            REQUIRE(std::string(reinterpret_cast<const char*>(out.data()), out.size()) == expect[i]);
        }
    }

    REQUIRE(fs::exists(dir_a / "lt.0.db" / "data.mdb"));
    REQUIRE(fs::exists(dir_a / "lt.1.db" / "data.mdb"));
    REQUIRE(fs::exists(dir_a / "lt.2.db" / "data.mdb"));
    REQUIRE(!fs::exists(dir_b / "lt.0.db"));
    REQUIRE(!fs::exists(dir_b / "lt.1.db"));
    REQUIRE(!fs::exists(dir_b / "lt.2.db"));
}

TEST_CASE("lmdb_group - set_db_mapsize after open is ignored", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_cfg_mapsize");
    temp_dir_guard dir_guard{ dir };

    const std::string k0 = key_for_shard(0, "grp-cfgmap0-");
    const std::string k1 = key_for_shard(1, "grp-cfgmap1-");
    REQUIRE(!k0.empty());
    REQUIRE(!k1.empty());

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    const size_t original_mapsize = group.db_mapsize();

    {
        const std::string v = "small";
        std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
        kvs.insert(std::make_pair(bv_of(k0), bv_of(v)));
        auto [ec, msg] = group.set_values(kvs);
        REQUIRE(ec == 0);
    }

    group.set_db_mapsize(64 * 1024);
    REQUIRE(group.db_mapsize() == original_mapsize);

    const std::string big(128 * 1024, 'm');
    {
        std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
        kvs.insert(std::make_pair(bv_of(k0), bv_of(big)));
        auto [ec, msg] = group.set_values(kvs);
        REQUIRE(ec == 0);
    }
    {
        std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
        kvs.insert(std::make_pair(bv_of(k1), bv_of(big)));
        auto [ec, msg] = group.set_values(kvs);
        REQUIRE(ec == 0);
    }
}

TEST_CASE("lmdb_based_id_mapper - set_dir_path after open is ignored", "[lmdb_based_id_mapper]")
{
    auto dir_a = make_temp_dir("mapper_cfg_a");
    auto dir_b = make_temp_dir("mapper_cfg_b");
    temp_dir_guard guard_a{ dir_a };
    temp_dir_guard guard_b{ dir_b };

    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir_a.string().c_str(), static_cast<memepp::string_view::size_type>(dir_a.string().size()) });
    REQUIRE(same_dir_path(mapper.dir_path(), dir_a));
    REQUIRE(mapper.insert_id(id_bv("A"), 1).ok());
    REQUIRE(mapper.insert_id(id_bv("B"), 2).ok());

    mapper.set_dir_path(memepp::string_view{ dir_b.string().c_str(), static_cast<memepp::string_view::size_type>(dir_b.string().size()) });
    REQUIRE(same_dir_path(mapper.dir_path(), dir_a));

    auto [num_a, e_a] = mapper.get_id(id_bv("A"));
    REQUIRE(e_a.ok());
    REQUIRE(num_a == 1);
    auto [str_1, e_1] = mapper.get_id(static_cast<uint32_t>(1));
    REQUIRE(e_1.ok());
    REQUIRE(str_1 == "A");

    REQUIRE(mapper.insert_id(id_bv("C"), 3).ok());
    auto [num_c, e_c] = mapper.get_id(id_bv("C"));
    REQUIRE(e_c.ok());
    REQUIRE(num_c == 3);

    REQUIRE(fs::exists(dir_a / "id_mapp" / "strnum.db" / "data.mdb"));
    REQUIRE(fs::exists(dir_a / "id_mapp" / "numstr.db" / "data.mdb"));
    REQUIRE(!fs::exists(dir_b / "id_mapp"));
}

TEST_CASE("lmdb_based_id_mapper - set_db_mapsize after open is ignored", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("mapper_cfg_mapsize");
    temp_dir_guard dir_guard{ dir };

    mmbkpp::app::lmdb_based_id_mapper<uint32_t> mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    const size_t original_mapsize = mapper.db_mapsize();

    REQUIRE(mapper.insert_id(id_bv("A"), 1).ok());

    mapper.set_db_mapsize(64 * 1024);
    REQUIRE(mapper.db_mapsize() == original_mapsize);

    auto [num_a, e_a] = mapper.get_id(id_bv("A"));
    REQUIRE(e_a.ok());
    REQUIRE(num_a == 1);
}

static void put_group_pairs(mmbkpp::app::lmdb_group& group,
    const std::vector<std::pair<std::string, std::string>>& pairs)
{
    std::unordered_map<memepp::buffer_view, memepp::buffer_view> kvs;
    for (const auto& p : pairs)
        kvs.insert(std::make_pair(bv_of(p.first), bv_of(p.second)));
    auto [ec, msg] = group.set_values(kvs);
    REQUIRE(ec == 0);
}

static void require_buffer_text(const memepp::buffer& buf, const std::string& expected)
{
    REQUIRE(buf.size() == expected.size());
    if (!expected.empty())
        REQUIRE(std::memcmp(buf.data(), expected.data(), expected.size()) == 0);
}

static void check_group_get_values(mmbkpp::app::lmdb_group& group,
    const std::vector<std::string>& keys,
    const std::vector<std::string>& expected,
    const std::vector<std::string>& preset = {})
{
    std::vector<memepp::buffer_view> key_views;
    key_views.reserve(keys.size());
    for (const auto& key : keys)
        key_views.push_back(bv_of(key));

    std::vector<memepp::buffer> values;
    for (const auto& p : preset)
        values.emplace_back(
            reinterpret_cast<uint8_t*>(const_cast<char*>(p.data())),
            static_cast<MemeInteger_t>(p.size()));

    auto [ec, msg] = group.get_values(key_views, values);
    REQUIRE(ec == 0);
    REQUIRE(values.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i)
        require_buffer_text(values[i], expected[i]);
}

// --- R13: duplicate keys in get_values must fill every output position ---

TEST_CASE("lmdb_group - get_values fills consecutive duplicate keys", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_dup_consec");
    temp_dir_guard dir_guard{ dir };

    const std::string ka = key_for_shard(0, "grp-dup-con-a-");
    const std::string kb = key_for_shard(1, "grp-dup-con-b-");
    REQUIRE(!ka.empty());
    REQUIRE(!kb.empty());

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    put_group_pairs(group, { { ka, "value-A" }, { kb, "value-B" } });

    check_group_get_values(group, { ka, ka, kb }, { "value-A", "value-A", "value-B" });
}

TEST_CASE("lmdb_group - get_values fills cross-position duplicate keys", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_dup_cross");
    temp_dir_guard dir_guard{ dir };

    const std::string ka = key_for_shard(0, "grp-dup-cross-a-");
    const std::string kb = key_for_shard(1, "grp-dup-cross-b-");
    REQUIRE(!ka.empty());
    REQUIRE(!kb.empty());

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    put_group_pairs(group, { { ka, "value-A" }, { kb, "value-B" } });

    check_group_get_values(group, { ka, kb, ka }, { "value-A", "value-B", "value-A" });
}

TEST_CASE("lmdb_group - get_values fills all identical keys", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_dup_all");
    temp_dir_guard dir_guard{ dir };

    const std::string ka = key_for_shard(0, "grp-dup-all-a-");
    REQUIRE(!ka.empty());

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    put_group_pairs(group, { { ka, "value-A" } });

    check_group_get_values(group, { ka, ka, ka }, { "value-A", "value-A", "value-A" });
}

TEST_CASE("lmdb_group - get_values overwrites reused output slots for duplicate keys", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_dup_reuse");
    temp_dir_guard dir_guard{ dir };

    const std::string ka = key_for_shard(0, "grp-dup-reuse-a-");
    const std::string kb = key_for_shard(1, "grp-dup-reuse-b-");
    REQUIRE(!ka.empty());
    REQUIRE(!kb.empty());

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str(), static_cast<memepp::string_view::size_type>(dir.string().size()) });
    put_group_pairs(group, { { ka, "value-A" }, { kb, "value-B" } });

    check_group_get_values(group, { ka, kb, ka },
        { "value-A", "value-B", "value-A" },
        { "stale-0", "stale-1", "stale-2" });
}

TEST_CASE("lmdb_group - duplicate binary values outlive the environment and sibling slots", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_dup_lifetime");
    temp_dir_guard dir_guard{ dir };
    const auto large_key = key_for_shard(2, "large-");
    const auto small_key = key_for_shard(7, "small-");
    REQUIRE(!large_key.empty());
    REQUIRE(!small_key.empty());
    std::string payload(64 * 1024, 'x');
    payload[0] = '\0';
    payload[32768] = '\0';
    payload.back() = 'z';

    std::vector<memepp::buffer> values;
    {
        mmbkpp::app::lmdb_group group;
        group.set_dir_path(memepp::string_view{ dir.string().c_str() });
        put_group_pairs(group, { { large_key, payload }, { small_key, "tiny" } });
        const auto big = bv_of(large_key);
        const auto small = bv_of(small_key);
        auto [ec, msg] = group.get_values({ big, small, big, big, small }, values);
        REQUIRE(ec == 0);
        REQUIRE(values.size() == 5);
        put_group_pairs(group, { { large_key, "replacement" } });
    }

    require_buffer_text(values[0], payload);
    values[0] = memepp::buffer{};
    require_buffer_text(values[3], payload);
    values[3] = values[1];
    require_buffer_text(values[3], "tiny");
    require_buffer_text(values[4], "tiny");
    require_buffer_text(values[2], payload);
}

TEST_CASE("lmdb_group - get_values joins separate runs within one shard", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_runs");
    temp_dir_guard dir_guard{ dir };
    const auto a = key_for_shard(4, "a-");
    const auto b = key_for_shard(4, "b-");
    const auto c = key_for_shard(4, "c-");
    REQUIRE_FALSE(a.empty());
    REQUIRE_FALSE(b.empty());
    REQUIRE_FALSE(c.empty());
    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str() });
    put_group_pairs(group, { { a, "A" }, { b, "" }, { c, "C" } });
    check_group_get_values(group, { a, a, b, b, a, c, a, a, b },
        { "A", "A", "", "", "A", "C", "A", "A", "" });
}

TEST_CASE("lmdb_group - a missing shard key preserves partial results and untouched slots", "[lmdb_group]")
{
    auto dir = make_temp_dir("group_dup_partial");
    temp_dir_guard dir_guard{ dir };
    const auto first = key_for_shard(0, "first-");
    const auto missing = key_for_shard(5, "missing-");
    const auto last = key_for_shard(9, "last-");
    REQUIRE(!first.empty());
    REQUIRE(!missing.empty());
    REQUIRE(!last.empty());

    mmbkpp::app::lmdb_group group;
    group.set_dir_path(memepp::string_view{ dir.string().c_str() });
    const std::string payload(4096, 'a');
    put_group_pairs(group, { { first, payload }, { last, "old" } });
    std::vector<memepp::buffer> values;
    const auto tail = bv_of(last);
    REQUIRE(std::get<0>(group.get_values({ tail, tail, tail, tail, tail }, values)) == 0);
    put_group_pairs(group, { { last, "new" } });

    // One unique key per shard keeps the result independent of hash table order.
    auto [ec, msg] = group.get_values(
        { tail, bv_of(first), bv_of(missing), bv_of(first), bv_of(missing) }, values);
    REQUIRE(ec == MDB_NOTFOUND);
    REQUIRE(std::string(msg.c_str()) == "mdb_get failed");
    REQUIRE(values.size() == 5);
    require_buffer_text(values[0], "old");
    require_buffer_text(values[1], payload);
    require_buffer_text(values[2], "old");
    require_buffer_text(values[3], payload);
    require_buffer_text(values[4], "old");
}
