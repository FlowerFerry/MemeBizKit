#include <catch2/catch.hpp>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>

#include <mmbkpp/chrono/passive_timer.hpp>

using mmbkpp::chrono::intervalometer;
using mmbkpp::chrono::passive_function_timer;
using mmbkpp::chrono::passive_timer;
using mmbkpp::chrono::ticker;

TEST_CASE("passive_timer - late polls keep phase but a long stall skips missed ticks", "[passive_timer]")
{
    passive_timer timer;
    timer.set_interval(10);
    REQUIRE_FALSE(timer.timing(100));
    timer.start(100);
    REQUIRE_FALSE(timer.timing(109));
    REQUIRE(timer.due_in(109) == 1);
    REQUIRE(timer.timing(113));
    REQUIRE(timer.due_in(113) == 7);
    REQUIRE(timer.timing(120));

    REQUIRE(timer.timing(155));
    REQUIRE_FALSE(timer.timing(155));
    REQUIRE(timer.due_in(155) == 10);
    REQUIRE(timer.timing(165));
}

TEST_CASE("passive_timer - clock rollback preserves elapsed time and restart clears it", "[passive_timer]")
{
    passive_timer timer;
    timer.set_interval(10);
    timer.start(100);
    REQUIRE_FALSE(timer.timing(106));
    REQUIRE_FALSE(timer.timing(80));
    REQUIRE(timer.due_in(80) == 4);
    REQUIRE(timer.timing(84));
    REQUIRE_FALSE(timer.timing(90));
    timer.restart(91);
    REQUIRE_FALSE(timer.timing(100));
    REQUIRE(timer.timing(101));
    timer.cancel();
    REQUIRE_FALSE(timer.timing(111));
}

TEST_CASE("passive_timer - one-shot stops before callback and reports its return value", "[passive_timer]")
{
    passive_timer timer;
    bool stopped = false;
    timer.on([](passive_timer* self, void* context) {
        *static_cast<bool*>(context) = !self->is_start();
        return false;
    }, &stopped);
    timer.set_interval(5);
    timer.start_once(10);
    bool dead = false;
    REQUIRE(timer.is_once());
    REQUIRE(timer.timing(15, &dead));
    REQUIRE(stopped);
    REQUIRE(dead);
    REQUIRE_FALSE(timer.timing(20));
}

TEST_CASE("ticker - callbacks can cancel a pending timer and enqueue another for the next poll", "[passive_timer][ticker]")
{
    auto wheel = std::make_shared<ticker>();
    passive_function_timer first(wheel), pending(wheel), next(wheel);
    int pending_calls = 0, next_calls = 0;
    pending.on([&](auto*) { ++pending_calls; return true; });
    next.on([&](auto*) { ++next_calls; return true; });
    first.on([&](auto*) {
        pending.cancel();
        next.start_once(10);
        return false;
    });
    pending.set_interval(10);
    pending.start_once(0);
    first.set_interval(5);
    first.start(0);
    REQUIRE(wheel->due_in(0) == 5);
    REQUIRE(wheel->wheel_timing(10));
    REQUIRE_FALSE(first.is_start());
    REQUIRE_FALSE(pending.is_start());
    REQUIRE(pending_calls == 0);
    REQUIRE(next_calls == 0);
    REQUIRE(wheel->wheel_timing(10));
    REQUIRE(next_calls == 1);
    REQUIRE_FALSE(wheel->wheel_timing(20));
}

TEST_CASE("ticker - a throwing callback unlocks the wheel and preserves the repeating timer", "[passive_timer][ticker]")
{
    auto wheel = std::make_shared<ticker>();
    passive_function_timer timer(wheel);
    int calls = 0;
    timer.on([&](auto*) {
        if (++calls == 1)
            throw std::runtime_error("first tick");
        return false;
    });
    timer.set_interval(10);
    timer.start(0);
    REQUIRE_THROWS_AS(wheel->wheel_timing(10), std::runtime_error);
    REQUIRE_FALSE(wheel->locked());
    REQUIRE_FALSE(wheel->wheel_timing(19));
    REQUIRE(wheel->wheel_timing(20));
    REQUIRE(calls == 2);
    REQUIRE_FALSE(wheel->wheel_timing(30));
}

TEST_CASE("passive_function_timer - copy and move preserve the deadline and rebind the callback", "[passive_timer][ticker]")
{
    auto wheel = std::make_shared<ticker>();
    passive_function_timer source(wheel);
    passive_function_timer* fired = nullptr;
    source.on([&](auto* self) { fired = self; return true; });
    source.set_interval(10);
    source.start_once(100);
    REQUIRE_FALSE(wheel->wheel_timing(104));

    auto check_destination = [&](passive_function_timer& destination) {
        REQUIRE(wheel->due_in(104) == 6);
        REQUIRE(wheel->wheel_timing(110));
        REQUIRE(fired == &destination);
        REQUIRE_FALSE(wheel->wheel_timing(120));
    };
    SECTION("a copy keeps ticking independently") {
        passive_function_timer copy(source);
        REQUIRE(source.is_start());
        source.cancel();
        check_destination(copy);
    }
    SECTION("a move transfers the active registration") {
        passive_function_timer moved(std::move(source));
        REQUIRE_FALSE(source.is_start());
        check_destination(moved);
    }
    SECTION("assignment detaches the old ticker") {
        auto old_wheel = std::make_shared<ticker>();
        passive_function_timer destination(old_wheel);
        destination.set_interval(1);
        destination.start(100);
        SECTION("copy") {
            destination = source;
            REQUIRE(source.is_start());
            source.cancel();
        }
        SECTION("move") {
            destination = std::move(source);
            REQUIRE_FALSE(source.is_start());
        }
        REQUIRE_FALSE(old_wheel->wheel_timing(110));
        check_destination(destination);
    }
}

TEST_CASE("intervalometer - align to UTC boundaries with offsets and debounce", "[passive_timer][intervalometer]")
{
    // Millisecond timestamps relative to midnight UTC. Each run only needs
    // the first tick, so the callback declines wall-clock rescheduling.
    struct schedule {
        int period_s, offset_s;
        mgu_timestamp_t start_ms, expected_ms;
    };
    const schedule cases[] = {
        {7, 0, 58'000, 60'000},             // truncate at the minute
        {7 * 60, 0, 3'360'000, 3'600'000},  // 00:56 -> 01:00
        {5 * 3600, 0, 72'000'000, 86'400'000},
        {300, 360, 20'000, 60'000},         // offset reduced modulo period
        {300, 60, 61'000, 360'000},
        {10, 0, 9'949, 10'000},
        {10, 0, 9'950, 20'000},             // within 50 ms of a tick
    };
    for (const auto& s : cases) {
        CAPTURE(s.period_s, s.offset_s, s.start_ms, s.expected_ms);
        intervalometer timer;
        int calls = 0;
        timer.on([](intervalometer*, void* context) {
            ++*static_cast<int*>(context);
            return false;
        }, &calls);
        timer.set_repeat(s.period_s, s.offset_s);
        timer.start(s.start_ms);
        REQUIRE_FALSE(timer.timing(s.expected_ms - 1));
        REQUIRE(timer.timing(s.expected_ms));
        REQUIRE_FALSE(timer.timing(s.expected_ms + s.period_s * 1000));
        REQUIRE(calls == 1);
        timer.stop();
        REQUIRE_FALSE(timer.is_start());
    }
}
