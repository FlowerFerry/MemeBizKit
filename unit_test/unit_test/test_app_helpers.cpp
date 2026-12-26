#include <catch2/catch.hpp>
#include <mmbkpp/app/compare_based_str_mapper.h>
#include <mmbkpp/app/serial_port_alias.hpp>
#include <mmbkpp/log/level.h>

#include <memory>
#include <string>
#include <string_view>

namespace {

void check_mapping(const mmbkpp::app::cmp_based_str_mapper<std::string>& mapper,
                   double value, const char* expected)
{
    CAPTURE(value, expected);
    const auto* result = mapper.find(value);
    REQUIRE(result != nullptr);
    CHECK(*result == expected);
}

} // namespace

TEST_CASE("cbsm - comparisons distinguish both sides of the threshold and equality", "[cbsm]")
{
    using namespace mmbkpp::app::cbsm;
    const auto check = [](const cond_one_contrast& rule, bool below, bool equal, bool above) {
        CAPTURE(below, equal, above);
        CHECK(rule.compare_value() == -1.5);
        CHECK(rule.match(-2.0) == below);
        CHECK(rule.match(-1.5) == equal);
        CHECK(rule.match(-1.0) == above);
    };

    check(cond_equal(-1.5),                 false, true,  false);
    check(cond_not_equal(-1.5),             true,  false, true);
    check(cond_less_than(-1.5),             true,  false, false);
    check(cond_less_than_or_equal(-1.5),    true,  true,  false);
    check(cond_greater_than(-1.5),          false, false, true);
    check(cond_greater_than_or_equal(-1.5), false, true,  true);
}

TEST_CASE("cmp_based_str_mapper - nested rules match a half-open range or an exact value", "[cbsm]")
{
    using namespace mmbkpp::app::cbsm;
    mmbkpp::app::cmp_based_str_mapper<std::string> mapper;
    mapper.push_back(std::make_unique<cond_or>(
        std::make_unique<cond_and>(
            std::make_unique<cond_greater_than_or_equal>(0),
            std::make_unique<cond_less_than>(10)),
        std::make_unique<cond_equal>(20)), "selected");

    check_mapping(mapper, 0, "selected");
    check_mapping(mapper, 9.5, "selected");
    check_mapping(mapper, 20, "selected");
    CHECK(mapper.find(-1) == nullptr);
    CHECK(mapper.find(10) == nullptr);
    CHECK(mapper.find(21) == nullptr);
}

TEST_CASE("cmp_based_str_mapper - first matching rule wins until cleared", "[cbsm]")
{
    using namespace mmbkpp::app::cbsm;
    mmbkpp::app::cmp_based_str_mapper<std::string> mapper;
    REQUIRE(mapper.find(0) == nullptr);
    mapper.push_back(std::make_unique<cond_equal>(0), "zero");
    mapper.push_back(std::make_unique<cond_greater_than_or_equal>(0), "nonnegative");
    check_mapping(mapper, 0, "zero");
    check_mapping(mapper, 1, "nonnegative");

    mapper.clear();
    REQUIRE(mapper.find(0) == nullptr);
    mapper.push_back(std::make_unique<cond_not_equal>(1), "replacement");
    check_mapping(mapper, 0, "replacement");
    CHECK(mapper.find(1) == nullptr);
}

TEST_CASE("serport_alias_list - lookup returns the first alias with the requested id", "[serport_alias]")
{
    using namespace mmbkpp::app;
    serport_alias_list ports;
    REQUIRE(ports.find(0) == nullptr);
    auto first = std::make_shared<serport_alias>();
    CHECK(first->id == -1);
    CHECK(first->replace_mode == serport_alias::unknown);
    first->id = 42;
    auto second = std::make_shared<serport_alias>();
    second->id = 7;
    auto duplicate = std::make_shared<serport_alias>();
    duplicate->id = 42;
    ports.list = {first, second, duplicate};
    CHECK(ports.find(42) == first);
    CHECK(ports.find(7) == second);
    CHECK(ports.find(1) == nullptr);
}

TEST_CASE("level_to_str - known levels and out-of-range values", "[log]")
{
    using namespace mmbkpp::log;
    CHECK(std::string_view(level_to_str(level::trace)) == "TRACE");
    CHECK(std::string_view(level_to_str(level::debug)) == "DEBUG");
    CHECK(std::string_view(level_to_str(level::info)) == "INFO");
    CHECK(std::string_view(level_to_str(level::warn)) == "WARN");
    CHECK(std::string_view(level_to_str(level::error)) == "ERROR");
    CHECK(std::string_view(level_to_str(level::fatal)) == "FATAL");
    CHECK(std::string_view(level_to_str(level::off)) == "OFF");
    CHECK(std::string_view(level_to_str(static_cast<level>(7))) == "UNKNOWN");
    CHECK(std::string_view(level_to_str(static_cast<level>(255))) == "UNKNOWN");
}
