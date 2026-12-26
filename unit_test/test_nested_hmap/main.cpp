#define CATCH_CONFIG_MAIN
#include <catch2/catch.hpp>
#include <mmbkpp/container/nested_hmap.hpp>

TEST_CASE("nested_hmap - a missing key at any depth leaves the tree unchanged", "[nested_hmap]")
{
    mmbkpp::container::nested_hmap<int, int, int, int> tree;
    tree[1][2][3] = 0;
    const auto& view = tree;

    CHECK(view.value_or(-1, 1, 2, 3) == 0);
    CHECK(view.get(9, 2, 3) == nullptr);
    CHECK(tree.get(1, 9, 3) == nullptr);
    CHECK(view.get(1, 2, 9) == nullptr);
    CHECK(view.value_or(-1, 1, 9, 3) == -1);
    CHECK_THROWS_AS(view[1][9][3], std::out_of_range);
    CHECK_THROWS_AS(view[1][2][9], std::out_of_range);
    CHECK(view.size() == 1);
    CHECK(view[1].size() == 1);
    CHECK(view[1][2].size() == 1);

    auto* value = tree.get(1, 2, 3);
    REQUIRE(value != nullptr);
    *value = 42;
    CHECK(view[1][2][3] == 42);
}

TEST_CASE("nested_layered_hmap - custom key equality applies only to its own layer", "[nested_hmap]")
{
    using namespace mmbkpp::container;
    struct parity_hash {
        size_t operator()(unsigned key) const { return key % 2; }
    };
    struct parity_equal {
        bool operator()(unsigned a, unsigned b) const { return a % 2 == b % 2; }
    };
    using parity = nested_hmap_layer<unsigned, parity_hash, parity_equal>;
    nested_layered_hmap<std::unordered_map, int, parity, nested_hmap_layer<unsigned>> tree;
    tree[1][1] = 10;
    tree[3][3] = 30;
    tree[2][1] = 20;
    REQUIRE(tree.size() == 2);
    CHECK(tree.value_or(-1, 5, 1) == 10);
    CHECK(tree.value_or(-1, 1, 3) == 30);
    CHECK(tree.value_or(-1, 4, 1) == 20);
    CHECK(tree.value_or(-1, 2, 3) == -1);
}

TEST_CASE("nested_hmap basic operations", "[nested_hmap]") {
    using map_t = mmbkpp::container::nested_hmap<int, std::string, int>;
    map_t m;

    REQUIRE(m.empty());
    REQUIRE(m.size() == 0);

    SECTION("Insert and access") {
        m["foo"][42] = 123;
        REQUIRE_FALSE(m.empty());
        REQUIRE(m.size() == 1);
        REQUIRE(m["foo"][42] == 123);

        // operator[] const
        const map_t& cm = m;
        REQUIRE(cm["foo"][42] == 123);

        // Accessing non-existing key throws in const []
        REQUIRE_THROWS_AS(cm["bar"][100], std::out_of_range);

        // Non-const [] default constructs submaps
        m["bar"][100] = 456;
        REQUIRE(m["bar"][100] == 456);
        REQUIRE(m.size() == 2);
    }

    SECTION("find and iterators") {
        m["foo"][1] = 111;
        m["foo"][2] = 222;
        m["bar"][3] = 333;

        auto it = m.find("foo");
        REQUIRE(it != m.end());
        REQUIRE(it->first == "foo");

        auto submap = it->second;
        REQUIRE(submap.find(2) != submap.end());
        REQUIRE(submap.find(99) == submap.end());

        size_t count = 0;
        for (auto& pair : m) ++count;
        REQUIRE(count == 2);
    }

    SECTION("get function") {
        m["k1"][1] = 7;
        REQUIRE(m.get("k1", 1) != nullptr);
        REQUIRE(*m.get("k1", 1) == 7);

        REQUIRE(m.get("k1", 2) == nullptr);
        REQUIRE(m.get("notfound", 1) == nullptr);

        // Partial get (returns pointer to next layer)
        //auto* l1 = m.get("k1");
        //REQUIRE(l1 != nullptr);
        //REQUIRE(l1->get(1) != nullptr);
        //REQUIRE(*l1->get(1) == 7);
    }

    SECTION("value_or function") {
        m["k1"][5] = 42;
        REQUIRE(m.value_or(-1, "k1", 5) == 42);
        REQUIRE(m.value_or(-1, "k1", 6) == -1);
        REQUIRE(m.value_or(-2, "notfound", 5) == -2);
    }

    SECTION("clear function") {
        m["foo"][1] = 1;
        m["bar"][2] = 2;
        REQUIRE(m.size() == 2);
        m.clear();
        REQUIRE(m.empty());
    }
}

TEST_CASE("nested_hmap triple layer", "[nested_hmap]") {
    using map_t = mmbkpp::container::nested_hmap<std::string, int, char, double>;
    map_t m;

    m[1]['a'][3.14] = "pi";
    m[1]['b'][2.72] = "e";
    m[2]['a'][1.41] = "sqrt2";

    REQUIRE(m[1]['a'][3.14] == "pi");
    REQUIRE(m[1]['b'][2.72] == "e");
    REQUIRE(m[2]['a'][1.41] == "sqrt2");

    REQUIRE(m.get(1, 'a', 3.14) != nullptr);
    REQUIRE(*m.get(1, 'a', 3.14) == "pi");
    REQUIRE(m.value_or("none", 1, 'b', 0.0) == "none");

    //auto* l2 = m.get(1, 'a');
    //REQUIRE(l2 != nullptr);
    //REQUIRE(l2->get(3.14) != nullptr);
    //REQUIRE(*l2->get(3.14) == "pi");
}
