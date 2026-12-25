#include <catch2/catch.hpp>
#include <mmbkpp/container/mkhmap.hpp>

#include <string>
#include <tuple>

// ============================================================================
// R23: every index must observe modifications made through any other index
// ============================================================================

TEST_CASE("mkhmap - R23: write through index 0 is read back through index 1", "[mkhmap]")
{
    mmbkpp::container::mkhmap<int, int, int> map;
    REQUIRE(map.insert(std::make_tuple(1, 2), 10));

    map.find<0>(1)->second = 20;

    REQUIRE(map.find<0>(1)->second == 20);
    REQUIRE(map.find<1>(2)->second == 20);
}

TEST_CASE("mkhmap - R23: write through any index is read back through all other indexes", "[mkhmap]")
{
    mmbkpp::container::mkhmap<int, int, std::string, std::string> map;
    REQUIRE(map.insert(std::make_tuple(7, "seven", "seven@x"), 70));

    // write through index 1, read back through indexes 0 and 2
    map.find<1>("seven")->second = 71;
    REQUIRE(map.find<0>(7)->second == 71);
    REQUIRE(map.find<2>("seven@x")->second == 71);

    // write through index 2, read back through indexes 0 and 1
    map.find<2>("seven@x")->second = 72;
    REQUIRE(map.find<0>(7)->second == 72);
    REQUIRE(map.find<1>("seven")->second == 72);

    // walk index 0 with the iterator and change the object in place
    for (auto it = map.begin<0>(); it != map.end<0>(); ++it)
        it->second = 73;

    REQUIRE(map.find<1>("seven")->second == 73);
    REQUIRE(map.find<2>("seven@x")->second == 73);
}

TEST_CASE("mkhmap - R23: modifications do not leak between different records", "[mkhmap]")
{
    mmbkpp::container::mkhmap<int, int, std::string, std::string> map;
    REQUIRE(map.insert(std::make_tuple(1, "one", "one@x"), 10));
    REQUIRE(map.insert(std::make_tuple(2, "two", "two@x"), 20));

    map.find<1>("one")->second = 11;

    REQUIRE(map.find<0>(1)->second == 11);
    REQUIRE(map.find<2>("one@x")->second == 11);
    REQUIRE(map.find<0>(2)->second == 20);
    REQUIRE(map.find<1>("two")->second == 20);
    REQUIRE(map.find<2>("two@x")->second == 20);
}
