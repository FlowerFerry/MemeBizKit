#include <catch2/catch.hpp>
#include <mmbkpp/strg/sqlite3_hdl.hpp>
#include <mmbkpp/app/lmdb_env.hpp>
#include <mmbkpp/app/lmdb_based_id_mapper.hpp>

#include <ghc/filesystem.hpp>
#include <memepp/string.hpp>
#include <memepp/buffer_view.hpp>

#include <fstream>
#include <atomic>
#include <thread>
#include <cstdlib>
#include <cstring>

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
