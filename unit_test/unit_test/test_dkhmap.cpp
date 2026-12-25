#include <catch2/catch.hpp>
#include <mmbkpp/container/dkhmap.hpp>

#include <string>
#include <atomic>
#include <cstddef>
#include <utility>

using dkhmap = mmbkpp::container::dkhmap<std::string, std::string, int>;

TEST_CASE("dkhmap - empty", "[dkhmap]")
{
    dkhmap map;
    REQUIRE(map.empty());
    REQUIRE(map.size() == 0);
}

TEST_CASE("dkhmap - insert single", "[dkhmap]")
{
    dkhmap map;
    auto it = map.insert("key1", "sub1", 100);
    REQUIRE(it != map.end());
    REQUIRE(!map.empty());
    REQUIRE(map.size() == 1);
    REQUIRE(it->second == 100);
}

TEST_CASE("dkhmap - contains", "[dkhmap]")
{
    dkhmap map;
    map.insert("key1", "sub1", 100);
    
    REQUIRE(map.contains({"key1", "sub1"}));
    REQUIRE(map.contains("key1", "sub1"));
    REQUIRE(!map.contains({"key1", "sub2"}));
    REQUIRE(!map.contains({"key2", "sub1"}));
}

TEST_CASE("dkhmap - find", "[dkhmap]")
{
    dkhmap map;
    map.insert("key1", "sub1", 100);
    
    auto it = map.find({"key1", "sub1"});
    REQUIRE(it != map.end());
    REQUIRE(it->second == 100);
    
    auto it2 = map.find({"key1", "sub2"});
    REQUIRE(it2 == map.end());
}

TEST_CASE("dkhmap - erase single", "[dkhmap]")
{
    dkhmap map;
    map.insert("key1", "sub1", 100);
    map.insert("key1", "sub2", 200);
    
    auto it = map.erase({"key1", "sub1"});
    // erase() returns the iterator following the erased element. When the
    // erased element happens to be last in iteration order that iterator is
    // end(): MSVC and libstdc++ order the nodes differently, so both results
    // are valid.
    REQUIRE((it == map.end() || it->first == dkhmap::key_type{ "key1", "sub2" }));
    REQUIRE(map.size() == 1);
    REQUIRE(!map.contains("key1", "sub1"));
    REQUIRE(map.contains("key1", "sub2"));
}

TEST_CASE("dkhmap - erase non-existent", "[dkhmap]")
{
    dkhmap map;
    map.insert("key1", "sub1", 100);
    
    auto it = map.erase({"key1", "nonexistent"});
    REQUIRE(it == map.end());
    REQUIRE(map.size() == 1);
}

TEST_CASE("dkhmap - clear", "[dkhmap]")
{
    dkhmap map;
    map.insert("key1", "sub1", 100);
    map.insert("key2", "sub1", 200);
    
    map.clear();
    REQUIRE(map.empty());
    REQUIRE(map.size() == 0);
    REQUIRE(!map.contains("key1", "sub1"));
}

TEST_CASE("dkhmap - iteration", "[dkhmap]")
{
    dkhmap map;
    map.insert("key1", "sub1", 100);
    map.insert("key1", "sub2", 200);
    map.insert("key2", "sub1", 300);
    
    int sum = 0;
    for (auto it = map.begin(); it != map.end(); ++it) {
        sum += it->second;
    }
    REQUIRE(sum == 600);
}

TEST_CASE("dkhmap - const iteration", "[dkhmap]")
{
    dkhmap map;
    map.insert("key1", "sub1", 100);
    map.insert("key2", "sub1", 200);
    
    const dkhmap& const_map = map;
    int sum = 0;
    for (auto it = const_map.begin(); it != const_map.end(); ++it) {
        sum += it->second;
    }
    REQUIRE(sum == 300);
}

TEST_CASE("dkhmap - insert duplicate", "[dkhmap]")
{
    dkhmap map;
    auto it1 = map.insert("key1", "sub1", 100);
    auto it2 = map.insert("key1", "sub1", 200);
    
    REQUIRE(it1 == it2);
    REQUIRE(map.size() == 1);
    REQUIRE(it1->second == 100);
}

TEST_CASE("dkhmap - pair insert", "[dkhmap]")
{
    dkhmap map;
    auto it = map.insert({"key1", "sub1"}, 100);
    REQUIRE(it != map.end());
    REQUIRE(map.contains("key1", "sub1"));
}

TEST_CASE("dkhmap - multiple same_first_key", "[dkhmap]")
{
    dkhmap map;
    map.insert("key1", "sub1", 100);
    map.insert("key1", "sub2", 200);
    map.insert("key1", "sub3", 300);
    
    REQUIRE(map.size() == 3);
    REQUIRE(map.contains("key1", "sub1"));
    REQUIRE(map.contains("key1", "sub2"));
    REQUIRE(map.contains("key1", "sub3"));
    
    // Erase one
    map.erase({"key1", "sub2"});
    REQUIRE(map.size() == 2);
    REQUIRE(map.contains("key1", "sub1"));
    REQUIRE(!map.contains("key1", "sub2"));
    REQUIRE(map.contains("key1", "sub3"));
}

TEST_CASE("dkhmap - iterator consistency", "[dkhmap]")
{
    dkhmap map;
    auto it = map.insert("key1", "sub1", 100);
    
    REQUIRE(it->first.first == "key1");
    REQUIRE(it->first.second == "sub1");
    REQUIRE(it->second == 100);
}

// ============================================================================
// R24: generic pair hash for the default _MHash and reuse of _MHash in the
// auxiliary key set
// ============================================================================

namespace {

struct R24CountingHash
{
    static std::atomic<int> calls;

    std::size_t operator()(const std::pair<memepp::string, memepp::string>& _key) const noexcept
    {
        ++calls;
        return std::hash<memepp::string>()(_key.first) ^ std::hash<memepp::string>()(_key.second);
    }
};

std::atomic<int> R24CountingHash::calls{ 0 };

struct R24PairHash
{
    std::size_t operator()(const std::pair<int, int>& _key) const noexcept
    {
        return std::hash<int>()(_key.first) * 31u + std::hash<int>()(_key.second);
    }
};

struct R24FirstHash
{
    std::size_t operator()(int _key) const noexcept
    {
        return std::hash<int>()(_key) * 131u;
    }
};

} // namespace

TEST_CASE("dkhmap - R24: memepp::string keys with the default pair hash", "[dkhmap]")
{
    using MemeMap = mmbkpp::container::dkhmap<memepp::string, memepp::string, int>;
    MemeMap map;

    const memepp::string k1{ "key1" };
    const memepp::string k2{ "sub1" };

    auto it = map.insert(k1, k2, 100);
    REQUIRE(it != map.end());
    REQUIRE(it->second == 100);
    REQUIRE(map.contains(k1, k2));

    auto fit = map.find(MemeMap::key_type{ k1, k2 });
    REQUIRE(fit != map.end());
    REQUIRE(fit->second == 100);

    map.insert(MemeMap::key_type{ k1, memepp::string{ "sub2" } }, 200);
    map.erase(MemeMap::key_type{ k1, k2 });
    REQUIRE(map.size() == 1);
    REQUIRE(map.find(MemeMap::key_type{ k1, k2 }) == map.end());
    REQUIRE(map.contains(k1, memepp::string{ "sub2" }));
}

TEST_CASE("dkhmap - R24: integer keys with the default pair hash", "[dkhmap]")
{
    using IntMap = mmbkpp::container::dkhmap<int, int, int>;
    IntMap map;

    auto it = map.insert(1, 2, 100);
    REQUIRE(it != map.end());
    REQUIRE(it->first == IntMap::key_type{ 1, 2 });
    REQUIRE(it->second == 100);
    REQUIRE(map.contains(1, 2));

    auto fit = map.find(IntMap::key_type{ 1, 2 });
    REQUIRE(fit != map.end());
    REQUIRE(fit->second == 100);

    map.insert(1, 3, 200);
    map.erase(IntMap::key_type{ 1, 2 });
    REQUIRE(map.size() == 1);
    REQUIRE(!map.contains(1, 2));
    REQUIRE(map.contains(1, 3));
    REQUIRE(map.find(IntMap::key_type{ 1, 2 }) == map.end());
}

TEST_CASE("dkhmap - R24: custom hash types are accepted for the primary map and the auxiliary set", "[dkhmap]")
{
    using CustomMap = mmbkpp::container::dkhmap<int, int, int, R24PairHash, R24FirstHash>;
    CustomMap map;

    auto it = map.insert(7, 8, 100);
    REQUIRE(it != map.end());
    REQUIRE(it->second == 100);
    REQUIRE(map.contains(7, 8));
    REQUIRE(map.find(CustomMap::key_type{ 7, 8 }) != map.end());

    map.insert(7, 9, 200);
    map.erase(CustomMap::key_type{ 7, 8 });
    REQUIRE(map.size() == 1);
    REQUIRE(!map.contains(7, 8));
    REQUIRE(map.contains(7, 9));
}

TEST_CASE("dkhmap - R24: custom _MHash is also used by the auxiliary key set", "[dkhmap]")
{
    using CountingMap = mmbkpp::container::dkhmap<memepp::string, memepp::string, int, R24CountingHash>;

    R24CountingHash::calls = 0;

    CountingMap map;
    map.insert(memepp::string{ "key1" }, memepp::string{ "sub1" }, 100);

    // one call comes from the primary map's insert, at least one more from the
    // auxiliary set storing the same key: the set has to use _MHash as well
    REQUIRE(R24CountingHash::calls.load() >= 2);
}
