#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif

#include <catch2/catch.hpp>
#include <mmbkpp/wrap/uvw/loop.h>
#include <mmbkpp/wrap/uvw/subprocess.h>
#include <mmbkpp/wrap/uvw/tcp.h>
#include <mmbkpp/wrap/uvw/timer.h>
#include <mmbkpp/wrap/uvw/udp.h>
#include <mmbkpp/wrap/uvw/uv_type.h>

#include <chrono>
#include <csignal>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using mmbkpp::uvw_loop_run;
using mmbkpp::uvw_run_mode;
using mmbkpp::wrap::uvw::subprocess;

// subprocess keeps the loop alive until close(), even after its child exits.
template<class Done>
bool poll_until(uvw::Loop& loop, Done done)
{
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    do {
        uvw_loop_run(loop, uvw_run_mode::NOWAIT);
        if (done())
            return true;
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

TEST_CASE("uvw - reset removes only the selected timer listener", "[uvw][timer]")
{
    auto loop = uvw::Loop::create();
    REQUIRE(loop);
    auto timer = loop->resource<uvw::TimerHandle>();
    REQUIRE(timer);
    CHECK(&mmbkpp::uvw_get_loop(*timer) == loop.get());

    int fired = 0;
    int closed = 0;
    timer->on<uvw::CloseEvent>([&](auto&, auto&) { ++closed; });
    timer->on<uvw::TimerEvent>([&](auto&, auto&) { ++fired; });
    mmbkpp::uvw_reset_event<uvw::TimerEvent>(*timer);
    REQUIRE(timer->start(0ms, 0ms) == 0);
    CHECK(uvw_loop_run(*loop, uvw_run_mode::NOWAIT) == 0);
    CHECK(fired == 0);
    CHECK(closed == 0);

    timer->on<uvw::TimerEvent>([&](auto&, auto& handle) {
        ++fired;
        handle.close();
    });
    REQUIRE(timer->start(0ms, 0ms) == 0);
    uvw_loop_run(*loop, uvw_run_mode::ONCE);
    CHECK(fired == 1);
    CHECK(uvw_loop_run(*loop) == 0);
    CHECK(closed == 1);
    CHECK(loop->close() == 0);
}

TEST_CASE("uvw - invalid addresses leave TCP and UDP handles available for loopback", "[uvw][bind]")
{
    auto loop = uvw::Loop::create();
    REQUIRE(loop);
    auto tcp = loop->resource<uvw::TCPHandle>();
    auto udp = loop->resource<uvw::UDPHandle>();
    REQUIRE(tcp);
    REQUIRE(udp);
    CHECK(mmbkpp::uvw_bind(*tcp, "not-an-ip", 0) == UV_EINVAL);
    CHECK(mmbkpp::uvw_bind_ipv4only(*tcp, "not-an-ip", 0) == UV_EINVAL);
    CHECK(mmbkpp::uvw_bind_ipv4only(*udp, "not-an-ip", 0) == UV_EINVAL);
    REQUIRE(mmbkpp::uvw_bind_ipv4only(*tcp, "127.0.0.1", 0) == 0);
    REQUIRE(mmbkpp::uvw_bind_ipv4only(*udp, "127.0.0.1", 0) == 0);
    const auto address = mmbkpp::uvw_getsock(*tcp);
    CHECK(address.ip == "127.0.0.1");
    CHECK(address.port != 0);
    CHECK(mmbkpp::uvw_getsock_ipv4try(*tcp).port == address.port);
    CHECK(udp->sock().ip == "127.0.0.1");
    CHECK(udp->sock().port != 0);
    tcp->close();
    udp->close();
    CHECK(uvw_loop_run(*loop) == 0);
    CHECK(loop->close() == 0);
}

TEST_CASE("subprocess - failed spawn releases pipes and allows another attempt", "[uvw][subprocess]")
{
    auto loop = uvw::Loop::create();
    REQUIRE(loop);
    auto proc = loop->resource<subprocess>();
    REQUIRE(proc);
    int exits = 0;
    int closes = 0;
    proc->on<uvw::exit_event>([&](auto&, auto&) { ++exits; });
    proc->on<uvw::close_event>([&](auto&, auto&) { ++closes; });
    proc->on<uvw::data_event>([](auto&, auto&) {});
    proc->ready_read_stderr([](auto&, auto&) {});

    // An executable is a file, so this path cannot name a real child.
    const auto executable = uvw::utilities::path();
    REQUIRE_FALSE(executable.empty());
    for (int attempt = 0; attempt < 2; ++attempt) {
        CAPTURE(attempt);
        const int rc = proc->spawn(executable + "/missing");
        CHECK(rc < 0);
        CHECK(rc != UV_EALREADY);
        CHECK(proc->state() == subprocess::state::STOPPED);
        CHECK(proc->pid() == UV_EBADF);
        CHECK(proc->kill(SIGTERM) == UV_EALREADY);
        char byte = 'x';
        CHECK(proc->write(&byte, 1) == UV_EBADF);
        CHECK(proc->write(std::make_unique<char[]>(1), 1) == UV_EBADF);
        uvw_loop_run(*loop, uvw_run_mode::NOWAIT);
        CHECK(closes == 0);
    }
    proc->close();
    CHECK(proc->closing());
    proc->close();
    REQUIRE(poll_until(*loop, [&] { return !loop->alive(); }));
    CHECK(closes == 1);
    CHECK(exits == 0);
    CHECK(loop->close() == 0);
}

TEST_CASE("subprocess - exit status precedes close and the final reference is released", "[uvw][subprocess]")
{
    auto loop = uvw::Loop::create();
    REQUIRE(loop);
    auto proc = loop->resource<subprocess>();
    REQUIRE(proc);
    std::string events;
    std::int64_t status = -1;
    proc->on<uvw::exit_event>([&](auto& event, auto&) {
        status = event.status;
        events += 'E';
    });
    proc->on<uvw::close_event>([&](auto&, auto&) { events += 'C'; });

#ifdef _WIN32
    const auto root = uvw::utilities::os::env("SystemRoot");
    REQUIRE_FALSE(root.empty());
    const auto program = root + "\\System32\\cmd.exe";
    const std::vector<std::string> args{"/d", "/c", "exit", "23"};
    proc->flags(uvw::process_handle::process_flags::WINDOWS_HIDE);
#else
#ifdef __ANDROID__
    const std::string program = "/system/bin/sh";
#else
    const std::string program = "/bin/sh";
#endif
    const std::vector<std::string> args{"-c", "exit 23"};
#endif
    REQUIRE(proc->spawn(program, args) == 0);
    CHECK(proc->state() == subprocess::state::RUNNING);
    CHECK(proc->pid() > 0);
    CHECK(proc->spawn(program, args) == UV_EALREADY);
    CHECK(poll_until(*loop, [&] { return proc->state() == subprocess::state::STOPPED; }));
    CHECK(status == 23);
    CHECK(events == "E");
    CHECK(proc->pid() == UV_EBADF);

    std::weak_ptr<subprocess> lifetime = proc;
    proc->close();
    proc.reset();
    CHECK_FALSE(lifetime.expired());
    REQUIRE(poll_until(*loop, [&] { return !loop->alive(); }));
    CHECK(events == "EC");
    CHECK(lifetime.expired());
    CHECK(loop->close() == 0);
}

} // namespace
