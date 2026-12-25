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
#include <memory>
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
