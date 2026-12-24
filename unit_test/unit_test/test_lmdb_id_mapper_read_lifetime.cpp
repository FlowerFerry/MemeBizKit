#include <catch2/catch.hpp>

#include <memepp/string.hpp>
#include <memepp/string_view.hpp>
#include <memepp/buffer_view.hpp>
#include <ghc/filesystem.hpp>
#include <liblmdb/lmdb.h>

#include <chrono>
#include <cstring>
#include <string>
#include <utility>

// Test-local instrumentation for R11: when enabled, a write transaction runs
// on the same env immediately after the read transaction is aborted. That
// simulates another writer reusing the page while the caller still holds the
// MDB_val returned by mdb_get().
namespace r11_hook {
    bool inject_enabled = false;
    std::string inject_key;
    std::string inject_value;
    int committed_writes = 0;
    int failed_writes = 0;

    void real_txn_abort(::MDB_txn* _txn)
    {
        ::mdb_txn_abort(_txn);
    }

    void abort_and_inject(::MDB_txn* _txn)
    {
        ::MDB_env* env = ::mdb_txn_env(_txn);
        const bool inject = inject_enabled;
        real_txn_abort(_txn);

        if (!inject)
            return;
        inject_enabled = false;

        for (int i = 0; i < 5; ++i) {
            ::MDB_txn* wtxn = nullptr;
            if (::mdb_txn_begin(env, nullptr, 0, &wtxn) != 0) {
                ++failed_writes;
                break;
            }

            ::MDB_dbi dbi = 0;
            int rc = ::mdb_dbi_open(wtxn, nullptr, 0, &dbi);
            if (rc == 0) {
                ::MDB_val key = { inject_key.size(), (void*)inject_key.data() };
                ::MDB_val val = { inject_value.size(), (void*)inject_value.data() };
                rc = ::mdb_put(wtxn, dbi, &key, &val, 0);
            }
            if (rc == 0) {
                rc = ::mdb_txn_commit(wtxn);
            }
            else {
                real_txn_abort(wtxn);
            }

            if (rc != 0) {
                ++failed_writes;
                break;
            }
            ++committed_writes;
        }
    }
}

#define mdb_txn_abort(txn) r11_hook::abort_and_inject(txn)
#include <mmbkpp/app/lmdb_based_id_mapper.hpp>
#undef mdb_txn_abort

namespace fs = ghc::filesystem;
using mapper_t = mmbkpp::app::lmdb_based_id_mapper<uint32_t>;

static fs::path make_temp_dir(const char* name)
{
    auto ts = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    fs::path p = fs::temp_directory_path() / ("mmbk_lmdb_lifetime_" + std::to_string(ts) + "_" + name);
    fs::create_directories(p);
    return p;
}

static memepp::buffer_view id_bv(const char* s)
{
    return memepp::buffer_view{ memepp::string_view{ s,
        static_cast<memepp::string_view::size_type>(std::strlen(s)) } };
}

struct temp_dir_guard
{
    fs::path path;
    ~temp_dir_guard()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

struct read_abort_injector
{
    read_abort_injector(std::string key, std::string value)
    {
        r11_hook::inject_key = std::move(key);
        r11_hook::inject_value = std::move(value);
        r11_hook::committed_writes = 0;
        r11_hook::failed_writes = 0;
        r11_hook::inject_enabled = true;
    }

    ~read_abort_injector()
    {
        r11_hook::inject_enabled = false;
    }
};

TEST_CASE("lmdb_based_id_mapper - get_id by string decodes before read txn ends", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("read_txn_str");
    temp_dir_guard dir_guard{ dir };

    mapper_t mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(),
        static_cast<memepp::string_view::size_type>(dir.string().size()) });

    REQUIRE(mapper.insert_id(id_bv("A"), 1).ok());
    REQUIRE(mapper.insert_id(id_bv("B"), 2).ok());

    // Simulate the strnum value page being overwritten right after the read
    // transaction ends: A must still decode to its value from the snapshot.
    read_abort_injector injector{
        std::string("A"),
        std::string("\x78\x56\x34\x12", 4)
    };
    auto [num, err] = mapper.get_id(id_bv("A"));
    REQUIRE(err.ok());
    REQUIRE(r11_hook::failed_writes == 0);
    REQUIRE(r11_hook::committed_writes == 5);
    REQUIRE(num == 1);
}

TEST_CASE("lmdb_based_id_mapper - get_id by num copies the string before read txn ends", "[lmdb_based_id_mapper]")
{
    auto dir = make_temp_dir("read_txn_num");
    temp_dir_guard dir_guard{ dir };

    mapper_t mapper;
    mapper.set_dir_path(memepp::string_view{ dir.string().c_str(),
        static_cast<memepp::string_view::size_type>(dir.string().size()) });

    REQUIRE(mapper.insert_id(id_bv("str-id-A"), 1).ok());

    // Simulate the numstr value page being overwritten right after the read
    // transaction ends: get_id(1) must still return the snapshot's string.
    std::string num_key(4, '\0');
    num_key[0] = 1;
    read_abort_injector injector{
        std::move(num_key),
        std::string("INJECTED")
    };
    auto [str, err] = mapper.get_id(static_cast<uint32_t>(1));
    REQUIRE(err.ok());
    REQUIRE(r11_hook::failed_writes == 0);
    REQUIRE(r11_hook::committed_writes == 5);
    REQUIRE(str == "str-id-A");
}
