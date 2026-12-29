#include <catch2/catch.hpp>
#include <mmbkpp/stream/package_preproc.hpp>
#include <mego/err/ec.h>
#include <mego/util/std/time.h>

#include <vector>
#include <string>
#include <cstring>
#include <utility>

namespace {

// Convert a const char array to memepp::buffer_view (the API requires const MemeByte_t*).
static memepp::buffer_view bv(const char* data, mmint_t size)
{
    return memepp::buffer_view{
        reinterpret_cast<memepp::buffer_view::const_pointer>(data), size
    };
}

struct TestCtx
{
    std::vector<std::string> received;
    bool   calc_len_fail = false;
    bool   chksum_fail   = false;
    bool   recv_fail     = false;
    size_t forced_len    = 0; // if > 0 use this length instead of first byte
    memepp::buffer_view* input_to_reset = nullptr;
};

// calc_len: length is taken from the first byte of `curr`
static mgpp::err s_calc_len(
    const memepp::buffer_view& curr, const memepp::buffer_view& /*wait*/,
    size_t* len, void* ud)
{
    auto* ctx = static_cast<TestCtx*>(ud);
    if (ctx->calc_len_fail)
        return mgpp::err{ MGEC__ERR };
    if (ctx->forced_len > 0) {
        *len = ctx->forced_len;
        return {};
    }
    if (curr.empty())
        return mgpp::err{ MGEC__INVAL };
    *len = static_cast<unsigned char>(curr.at(0));
    return {};
}

static mgpp::err s_chksum(const memepp::buffer_view& /*buf*/, void* ud)
{
    auto* ctx = static_cast<TestCtx*>(ud);
    if (ctx->chksum_fail)
        return mgpp::err{ MGEC__ERR };
    return {};
}

static mgpp::err s_recv(
    const memepp::buffer_view& buf,
    mmbkpp::stream::package_preproc* /*pp*/,
    void* ud)
{
    auto* ctx = static_cast<TestCtx*>(ud);
    if (ctx->recv_fail)
        return mgpp::err{ MGEC__ERR };
    ctx->received.emplace_back(
        reinterpret_cast<const char*>(buf.data()), static_cast<size_t>(buf.size()));
    return {};
}

static mmbkpp::stream::package_preproc make_pp(TestCtx& ctx)
{
    mmbkpp::stream::package_preproc pp(&ctx);
    pp.set_recv_cb(&s_recv);
    pp.set_calc_len_cb(&s_calc_len);
    pp.set_checksum_succ_cb(&s_chksum);
    return pp;
}

static const mgu_timestamp_t k_now = 0;

} // namespace

// ---------------------------------------------------------------------------
// TC#1 – default limit values after construction
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - constructor default limit sizes", "[package_preproc]")
{
    mmbkpp::stream::package_preproc pp;
    REQUIRE(pp.min_limit_package_size() == 0);
    REQUIRE(pp.max_limit_package_size() == SIZE_MAX);
}

// ---------------------------------------------------------------------------
// TC#2 – set/get min and max limit sizes
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - set and get limit sizes", "[package_preproc]")
{
    mmbkpp::stream::package_preproc pp;
    pp.set_min_limit_package_size(8);
    pp.set_max_limit_package_size(1024);
    REQUIRE(pp.min_limit_package_size() == 8);
    REQUIRE(pp.max_limit_package_size() == 1024);
}

// ---------------------------------------------------------------------------
// TC#3 – single complete packet → recv_cb fires exactly once
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - single complete packet fires recv_cb", "[package_preproc]")
{
    TestCtx ctx;
    auto pp = make_pp(ctx);

    const char pkt[] = {'\x04', 'a', 'b', 'c'}; // length=4
    auto err = pp.raw_input(bv(pkt, mmint_t(sizeof(pkt))), k_now);

    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0].size() == 4);
    REQUIRE(ctx.received[0][1] == 'a');
    REQUIRE(ctx.received[0][2] == 'b');
    REQUIRE(ctx.received[0][3] == 'c');
}

// ---------------------------------------------------------------------------
// TC#4 – packet split across two raw_input calls → recv_cb fires on second call
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - split packet across two calls fires recv_cb on second", "[package_preproc]")
{
    TestCtx ctx;
    auto pp = make_pp(ctx);

    // first half: length byte says 4, but only 2 bytes available
    const char part1[] = {'\x04', 'x'};
    auto err = pp.raw_input(bv(part1, mmint_t(sizeof(part1))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.empty()); // not enough data yet

    // second half: remaining 2 bytes
    const char part2[] = {'y', 'z'};
    err = pp.raw_input(bv(part2, mmint_t(sizeof(part2))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0].size() == 4);
    REQUIRE(ctx.received[0][1] == 'x');
    REQUIRE(ctx.received[0][2] == 'y');
    REQUIRE(ctx.received[0][3] == 'z');
}

// ---------------------------------------------------------------------------
// TC#5 – two complete packets in one buffer:
//         first fires immediately, second via poll()
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - two packets in one buffer: first fires immediately, second via poll", "[package_preproc]")
{
    TestCtx ctx;
    auto pp = make_pp(ctx);

    // two 3-byte packets back-to-back
    const char buf[] = {'\x03', 'A', 'B', '\x03', 'C', 'D'};
    auto err = pp.raw_input(bv(buf, mmint_t(sizeof(buf))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1); // second packet is queued in wait_cache
    REQUIRE(ctx.received[0][1] == 'A');

    err = pp.poll(k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 2);
    REQUIRE(ctx.received[1][1] == 'C');
}

// ---------------------------------------------------------------------------
// TC#6 – buffer smaller than min_limit_package_size → recv_cb NOT called
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - buffer below min_limit: recv_cb not called", "[package_preproc]")
{
    TestCtx ctx;
    auto pp = make_pp(ctx);
    pp.set_min_limit_package_size(10);

    const char buf[] = {'\x03', 'A', 'B'};
    auto err = pp.raw_input(bv(buf, mmint_t(sizeof(buf))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.empty());
}

// ---------------------------------------------------------------------------
// TC#7 – calc_len exceeds max_limit_package_size → raw_input returns error
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - calc_len exceeds max_limit: error returned", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 10; // calc_len will return 10
    auto pp = make_pp(ctx);
    pp.set_max_limit_package_size(5); // only 5 allowed

    const char buf[] = {'\x0A', '1', '2', '3', '4', '5', '6', '7', '8', '9'};
    auto err = pp.raw_input(bv(buf, mmint_t(sizeof(buf))), k_now);

    REQUIRE(!err.ok()); // MGEC__PROTO
    REQUIRE(ctx.received.empty());
}

// ---------------------------------------------------------------------------
// TC#8 – head_match set, packet starts with matching head → recv_cb fires
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - head_match: packet with matching head fires recv_cb", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 4; // ignore first-byte protocol; fixed length
    auto pp = make_pp(ctx);

    // set 1-byte head marker
    const char head[] = {'\xAB'};
    pp.set_head_match(bv(head, 1));

    const char pkt[] = {'\xAB', 'X', 'Y', 'Z'}; // starts with head, forced_len=4
    auto err = pp.raw_input(bv(pkt, mmint_t(sizeof(pkt))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0][1] == 'X');
}

// ---------------------------------------------------------------------------
// TC#9 – head_match set, junk bytes before head: first call returns without firing
//         recv_cb; aligned second call fires recv_cb
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - head_match: junk before head skipped in the same call", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 3;
    auto pp = make_pp(ctx);

    const char head[] = {'\xAB'};
    pp.set_head_match(bv(head, 1));

    // The two junk bytes are skipped in place, so the frame behind them is
    // delivered by this same call.
    const char buf_junk[] = {'\x00', '\x00', '\xAB', 'P', 'Q'};
    auto err = pp.raw_input(bv(buf_junk, mmint_t(sizeof(buf_junk))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0][1] == 'P');

    // The same frame arrives again: nothing is deduplicated.
    const char buf_aligned[] = {'\xAB', 'P', 'Q'};
    err = pp.raw_input(bv(buf_aligned, mmint_t(sizeof(buf_aligned))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 2);
}

// ---------------------------------------------------------------------------
// TC#10 – head_match set, no matching byte in buffer → recv_cb never fires
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - head_match: no matching byte, recv_cb never fires", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 3;
    auto pp = make_pp(ctx);

    const char head[] = {'\xAB'};
    pp.set_head_match(bv(head, 1));

    const char buf[] = {'\x01', '\x02', '\x03', '\x04'};
    auto err = pp.raw_input(bv(buf, mmint_t(sizeof(buf))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.empty());
}

// ---------------------------------------------------------------------------
// TC#11 – checksum callback returns error → raw_input returns that error
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - checksum failure propagates error", "[package_preproc]")
{
    TestCtx ctx;
    ctx.chksum_fail = true;
    auto pp = make_pp(ctx);

    const char pkt[] = {'\x03', 'M', 'N'};
    auto err = pp.raw_input(bv(pkt, mmint_t(sizeof(pkt))), k_now);
    REQUIRE(!err.ok());
    REQUIRE(ctx.received.empty());
}

// ---------------------------------------------------------------------------
// TC#12 – calc_len callback returns error → raw_input returns that error
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - calc_len failure propagates error", "[package_preproc]")
{
    TestCtx ctx;
    ctx.calc_len_fail = true;
    auto pp = make_pp(ctx);

    const char pkt[] = {'\x03', 'M', 'N'};
    auto err = pp.raw_input(bv(pkt, mmint_t(sizeof(pkt))), k_now);
    REQUIRE(!err.ok());
    REQUIRE(ctx.received.empty());
}

// ---------------------------------------------------------------------------
// TC#13 – clear_recv_cache() discards partial data; next complete packet succeeds
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - clear_recv_cache resets state for fresh packet", "[package_preproc]")
{
    TestCtx ctx;
    auto pp = make_pp(ctx);

    // send partial packet: announces length 4 but only 2 bytes arrive
    const char partial[] = {'\x04', 'A'};
    auto err = pp.raw_input(bv(partial, mmint_t(sizeof(partial))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.empty());

    // clear the accumulated state
    pp.clear_recv_cache();

    // now send a fresh complete packet
    const char pkt[] = {'\x03', 'B', 'Z'};
    err = pp.raw_input(bv(pkt, mmint_t(sizeof(pkt))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0][1] == 'B');
    REQUIRE(ctx.received[0][2] == 'Z');
}

// ---------------------------------------------------------------------------
// TC#14 - a cached packet is delivered while the same call carries new data:
//         the new data must be queued, not dropped
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - new input is kept when a cached packet is delivered", "[package_preproc]")
{
    TestCtx ctx;
    auto pp = make_pp(ctx);

    // call1: packet 1 + packet 2 + the first byte of packet 3.
    // Packet 1 is delivered; "03 C D 03" stays in the wait cache.
    const char buf1[] = { '\x03', 'A', 'B', '\x03', 'C', 'D', '\x03' };
    auto err = pp.raw_input(bv(buf1, mmint_t(sizeof(buf1))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);

    // call2: the rest of packet 3 arrives. The cached path delivers packet 2;
    // "E F" must be appended to the cache instead of being dropped.
    const char buf2[] = { 'E', 'F' };
    err = pp.raw_input(bv(buf2, mmint_t(sizeof(buf2))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 2);
    REQUIRE(ctx.received[1][1] == 'C');
    REQUIRE(ctx.received[1][2] == 'D');

    // The kept bytes complete packet 3.
    err = pp.poll(k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 3);
    REQUIRE(ctx.received[2][1] == 'E');
    REQUIRE(ctx.received[2][2] == 'F');
}

// ---------------------------------------------------------------------------
// TC#15 – unconfigured instance reports INVAL instead of calling a null callback
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - missing callbacks return INVAL instead of crashing", "[package_preproc]")
{
    TestCtx ctx;
    const char pkt[] = {'\x04', 'a', 'b', 'c'};

    SECTION("only recv_cb set")
    {
        mmbkpp::stream::package_preproc pp(&ctx);
        pp.set_recv_cb(&s_recv);

        auto err = pp.raw_input(bv(pkt, mmint_t(sizeof(pkt))), k_now);

        REQUIRE(!err.ok());
        REQUIRE(err == mgpp::make_err_cond(MGEC__INVAL, mgpp::get_genrc_err_cat()));
        REQUIRE(ctx.received.empty());
    }

    SECTION("no callback set at all")
    {
        mmbkpp::stream::package_preproc pp(&ctx);

        auto err = pp.raw_input(bv(pkt, mmint_t(sizeof(pkt))), k_now);

        REQUIRE(!err.ok());
        REQUIRE(err == mgpp::make_err_cond(MGEC__INVAL, mgpp::get_genrc_err_cat()));
        REQUIRE(ctx.received.empty());
    }

    SECTION("only recv_cb missing")
    {
        mmbkpp::stream::package_preproc pp(&ctx);
        pp.set_calc_len_cb(&s_calc_len);
        pp.set_checksum_succ_cb(&s_chksum);

        auto err = pp.raw_input(bv(pkt, mmint_t(sizeof(pkt))), k_now);

        REQUIRE(!err.ok());
        REQUIRE(err == mgpp::make_err_cond(MGEC__INVAL, mgpp::get_genrc_err_cat()));
        REQUIRE(ctx.received.empty());
    }
}

// ---------------------------------------------------------------------------
// TC#16 – contradictory limits are rejected instead of silently buffering
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - min_limit above max_limit returns INVAL", "[package_preproc]")
{
    TestCtx ctx;
    auto pp = make_pp(ctx);
    pp.set_min_limit_package_size(64);
    pp.set_max_limit_package_size(8);

    const char pkt[] = {'\x04', 'a', 'b', 'c'};
    auto err = pp.raw_input(bv(pkt, mmint_t(sizeof(pkt))), k_now);

    REQUIRE(!err.ok());
    REQUIRE(err == mgpp::make_err_cond(MGEC__INVAL, mgpp::get_genrc_err_cat()));
    REQUIRE(ctx.received.empty());
}

// ---------------------------------------------------------------------------
// R07: losing sync must not swallow the frames that follow the junk.
// head = {0xAA, 0x55}, frame length forced to 6 bytes.
// ---------------------------------------------------------------------------
static void set_head_aa55(mmbkpp::stream::package_preproc& pp)
{
    const char head[] = {'\xAA', '\x55'};
    pp.set_head_match(bv(head, 2));
}

TEST_CASE("package_preproc - junk between two frames in one buffer", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    // frame 1, two junk bytes, frame 2 - all in one call
    const char buf[] = {'\xAA', '\x55', 'A', 'B', 'C', 'D',
                        '\x00', '\x00',
                        '\xAA', '\x55', 'E', 'F', 'G', 'H'};

    auto err = pp.raw_input(bv(buf, mmint_t(sizeof(buf))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);   // frame 1, the junk goes to the cache

    // let the parser continue on the cached bytes
    err = pp.poll(k_now);
    REQUIRE(err.ok());

    REQUIRE(ctx.received.size() == 2);   // frame 2 must survive
    REQUIRE(ctx.received[0][2] == 'A');
    REQUIRE(ctx.received[1][2] == 'E');
}

TEST_CASE("package_preproc - junk before the head in one buffer", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    const char buf[] = {'\x00', '\x00',
                        '\xAA', '\x55', 'A', 'B', 'C', 'D'};

    auto err = pp.raw_input(bv(buf, mmint_t(sizeof(buf))), k_now);
    REQUIRE(err.ok());

    // the junk is skipped, the frame that follows it is delivered
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0][2] == 'A');
    REQUIRE(pp.dropped_bytes() == 2);
}

TEST_CASE("package_preproc - frame split at the pending bytes boundary", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    // frame 1 delivered, the trailing 0xAA stays pending
    const char first[] = {'\xAA', '\x55', 'A', 'B', 'C', 'D', '\xAA'};
    auto err = pp.raw_input(bv(first, mmint_t(sizeof(first))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);

    // together with the pending 0xAA this is frame 2: AA 55 45 46 47 48
    const char second[] = {'\x55', 'E', 'F', 'G', 'H'};
    err = pp.raw_input(bv(second, mmint_t(sizeof(second))), k_now);
    REQUIRE(err.ok());

    REQUIRE(ctx.received.size() == 2);
    REQUIRE(ctx.received[1][2] == 'E');
}

TEST_CASE("package_preproc - pure noise is dropped without an error", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    const char noise[] = {'\x01', '\x02', '\x03'};
    auto err = pp.raw_input(bv(noise, mmint_t(sizeof(noise))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.empty());

    const char frame[] = {'\xAA', '\x55', 'A', 'B', 'C', 'D'};
    err = pp.raw_input(bv(frame, mmint_t(sizeof(frame))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0][2] == 'A');
}

TEST_CASE("package_preproc - trailing junk after a frame fires nothing extra", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    const char buf[] = {'\xAA', '\x55', 'A', 'B', 'C', 'D', '\x13', '\x37'};
    auto err = pp.raw_input(bv(buf, mmint_t(sizeof(buf))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);

    // the junk must not be turned into a phantom frame
    err = pp.poll(k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
}

TEST_CASE("package_preproc - junk pending, then a complete frame in a later call", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    const char first[] = {'\xAA', '\x55', 'A', 'B', 'C', 'D', '\x13', '\x37'};
    auto err = pp.raw_input(bv(first, mmint_t(sizeof(first))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);

    const char second[] = {'\xAA', '\x55', 'E', 'F', 'G', 'H'};
    err = pp.raw_input(bv(second, mmint_t(sizeof(second))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 2);
    REQUIRE(ctx.received[1][2] == 'E');
}

TEST_CASE("package_preproc - payload may contain the head bytes", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    const char buf[] = {'\xAA', '\x55', '\xAA', '\x55', 'A', 'B'};
    auto err = pp.raw_input(bv(buf, mmint_t(sizeof(buf))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    // the whole frame is handed over, including the head bytes inside it
    REQUIRE(ctx.received[0].size() == 6);
    REQUIRE(ctx.received[0][2] == '\xAA');
    REQUIRE(ctx.received[0][3] == '\x55');
}

TEST_CASE("package_preproc - two complete frames in one buffer, second via poll", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    const char buf[] = {'\xAA', '\x55', 'A', 'B', 'C', 'D',
                        '\xAA', '\x55', 'E', 'F', 'G', 'H'};
    auto err = pp.raw_input(bv(buf, mmint_t(sizeof(buf))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);

    err = pp.poll(k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 2);
    REQUIRE(ctx.received[1][2] == 'E');
}

TEST_CASE("package_preproc - half a head at the end of a call", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    const char first[] = {'\xAA'};
    auto err = pp.raw_input(bv(first, mmint_t(sizeof(first))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.empty());

    // together with the pending 0xAA this is AA 55 41 42 43 44
    const char second[] = {'\x55', 'A', 'B', 'C', 'D'};
    err = pp.raw_input(bv(second, mmint_t(sizeof(second))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0][2] == 'A');
}

TEST_CASE("package_preproc - junk plus half a head, completed later", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    const char first[] = {'\x00', '\xAA'};
    auto err = pp.raw_input(bv(first, mmint_t(sizeof(first))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.empty());

    const char second[] = {'\x55', 'A', 'B', 'C', 'D'};
    err = pp.raw_input(bv(second, mmint_t(sizeof(second))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0][2] == 'A');
}

TEST_CASE("package_preproc - repeated head byte before the real frame", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    set_head_aa55(pp);

    // 0xAA at the end is a candidate whose second byte never arrives
    const char first[] = {'\xAA', '\xAA', '\xAA'};
    auto err = pp.raw_input(bv(first, mmint_t(sizeof(first))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.empty());

    const char second[] = {'\x55', 'A', 'B', 'C', 'D'};
    err = pp.raw_input(bv(second, mmint_t(sizeof(second))), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0][2] == 'A');
}

// ---------------------------------------------------------------------------
// R07: the same losses with a real frame format - Modbus RTU responses.
// The slave address is the sync byte, the checksum callback verifies a real
// CRC-16/MODBUS, and every delivered frame is compared byte for byte.
// ---------------------------------------------------------------------------
namespace {

static uint16_t mb_crc16(const uint8_t* data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; ++i)
    {
        crc ^= uint16_t(data[i]);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 1u) ? uint16_t((crc >> 1) ^ 0xA001u) : uint16_t(crc >> 1);
    }
    return crc;
}

// addr, func, middle bytes..., crc_lo, crc_hi
static std::vector<uint8_t> mb_frame(uint8_t addr, uint8_t func, const std::vector<uint8_t>& body)
{
    std::vector<uint8_t> f;
    f.push_back(addr);
    f.push_back(func);
    f.insert(f.end(), body.begin(), body.end());

    const uint16_t crc = mb_crc16(f.data(), f.size());
    f.push_back(uint8_t(crc & 0xFFu));
    f.push_back(uint8_t((crc >> 8) & 0xFFu));
    return f;
}

// addr, func, byte_count, data..., crc_lo, crc_hi
static std::vector<uint8_t> mb_response(uint8_t addr, uint8_t func, const std::vector<uint8_t>& data)
{
    std::vector<uint8_t> body;
    body.push_back(uint8_t(data.size()));
    body.insert(body.end(), data.begin(), data.end());
    return mb_frame(addr, func, body);
}

// addr, func|0x80, exception_code, crc_lo, crc_hi
static std::vector<uint8_t> mb_exception(uint8_t addr, uint8_t func, uint8_t code)
{
    return mb_frame(addr, uint8_t(func | 0x80u), { code });
}

struct MbCtx
{
    std::vector<std::string> frames;
};

static mgpp::err mb_recv(const memepp::buffer_view& buf, mmbkpp::stream::package_preproc*, void* ud)
{
    auto* ctx = static_cast<MbCtx*>(ud);
    ctx->frames.emplace_back(reinterpret_cast<const char*>(buf.data()), size_t(buf.size()));
    return mgpp::err::make_ok();
}

// Header bytes may span the accumulated prefix and the newly arrived bytes.
static uint8_t mb_byte_at(const memepp::buffer_view& curr, const memepp::buffer_view& wait, size_t idx)
{
    if (idx < size_t(curr.size()))
        return uint8_t(curr.at(mmint_t(idx)));
    return uint8_t(wait.at(mmint_t(idx - size_t(curr.size()))));
}

static mgpp::err mb_calc_len(const memepp::buffer_view& curr, const memepp::buffer_view& wait, size_t* len, void*)
{
    const size_t have = size_t(curr.size()) + size_t(wait.size());

    // Not enough to read addr + func + count yet: ask for one more byte.
    if (have < 3)
    {
        *len = have + 1;
        return mgpp::err::make_ok();
    }

    const uint8_t func = mb_byte_at(curr, wait, 1);

    if ((func & 0x80u) != 0)                       // exception response
    {
        *len = 5;
        return mgpp::err::make_ok();
    }
    if (func == 0x06 || func == 0x10 || func == 0x05 || func == 0x0F)
    {
        *len = 8;                                  // fixed-size request/echo
        return mgpp::err::make_ok();
    }

    // addr + func + byte_count + data[byte_count] + crc[2]
    *len = 3 + size_t(mb_byte_at(curr, wait, 2)) + 2;
    return mgpp::err::make_ok();
}

static mgpp::err mb_chksum(const memepp::buffer_view& buf, void*)
{
    const size_t n = size_t(buf.size());
    if (n < 4)
        return mgpp::err{ MGEC__PROTO };

    const auto* p = reinterpret_cast<const uint8_t*>(buf.data());
    const uint16_t expect = uint16_t(uint16_t(p[n - 2]) | uint16_t(uint16_t(p[n - 1]) << 8));
    if (mb_crc16(p, n - 2) != expect)
        return mgpp::err{ MGEC__PROTO };
    return mgpp::err::make_ok();
}

static void mb_setup(mmbkpp::stream::package_preproc& pp)
{
    pp.set_recv_cb(&mb_recv);
    pp.set_calc_len_cb(&mb_calc_len);
    pp.set_checksum_succ_cb(&mb_chksum);

    const char head[] = { 0x01 };        // slave address as the sync byte
    pp.set_head_match(bv(head, 1));
    pp.set_min_limit_package_size(3);    // addr + func + byte count
}

static void mb_feed(mmbkpp::stream::package_preproc& pp, const std::vector<uint8_t>& v)
{
    (void)pp.raw_input(bv(reinterpret_cast<const char*>(v.data()), mmint_t(v.size())), k_now);
}

static bool mb_same(const std::string& s, const std::vector<uint8_t>& v)
{
    return s.size() == v.size() && std::memcmp(s.data(), v.data(), v.size()) == 0;
}

} // namespace

TEST_CASE("package_preproc - modbus: three responses appended in one buffer", "[package_preproc]")
{
    MbCtx ctx;
    mmbkpp::stream::package_preproc pp(&ctx);
    mb_setup(pp);

    const auto r1 = mb_response(0x01, 0x03, { 0x00, 0x0A, 0x00, 0x0B });
    const auto r2 = mb_response(0x01, 0x03, { 0x01, 0x02 });
    const auto r3 = mb_response(0x01, 0x04, { 0x00, 0x64 });

    std::vector<uint8_t> all = r1;
    all.insert(all.end(), r2.begin(), r2.end());
    all.insert(all.end(), r3.begin(), r3.end());
    mb_feed(pp, all);

    (void)pp.poll(k_now);
    (void)pp.poll(k_now);

    REQUIRE(ctx.frames.size() == 3);
    REQUIRE(mb_same(ctx.frames[0], r1));
    REQUIRE(mb_same(ctx.frames[1], r2));
    REQUIRE(mb_same(ctx.frames[2], r3));
}

TEST_CASE("package_preproc - modbus: tail of an earlier response before a valid one", "[package_preproc]")
{
    MbCtx ctx;
    mmbkpp::stream::package_preproc pp(&ctx);
    mb_setup(pp);

    const auto good = mb_response(0x01, 0x03, { 0x00, 0x0A, 0x00, 0x0B });

    // what is left of a previous response: data + CRC, no address in front
    std::vector<uint8_t> buf = { 0x00, 0x0B, 0x11, 0x22 };
    buf.insert(buf.end(), good.begin(), good.end());

    mb_feed(pp, buf);

    REQUIRE(ctx.frames.size() == 1);
    REQUIRE(mb_same(ctx.frames[0], good));
}

TEST_CASE("package_preproc - modbus: one stray byte between two responses", "[package_preproc]")
{
    MbCtx ctx;
    mmbkpp::stream::package_preproc pp(&ctx);
    mb_setup(pp);

    const auto r1 = mb_response(0x01, 0x03, { 0x00, 0x0A, 0x00, 0x0B });
    const auto r2 = mb_response(0x01, 0x03, { 0x00, 0x14, 0x00, 0x15 });

    std::vector<uint8_t> buf = r1;
    buf.push_back(0xFF);                       // a byte dropped in by line noise
    buf.insert(buf.end(), r2.begin(), r2.end());

    mb_feed(pp, buf);
    REQUIRE(ctx.frames.size() == 1);

    (void)pp.poll(k_now);

    REQUIRE(ctx.frames.size() == 2);
    REQUIRE(mb_same(ctx.frames[0], r1));
    REQUIRE(mb_same(ctx.frames[1], r2));
    REQUIRE(pp.dropped_bytes() == 1);      // the 0xFF only
}

TEST_CASE("package_preproc - modbus: response split across two calls", "[package_preproc]")
{
    MbCtx ctx;
    mmbkpp::stream::package_preproc pp(&ctx);
    mb_setup(pp);

    const auto resp = mb_response(0x01, 0x03, { 0x00, 0x0A, 0x00, 0x0B });
    REQUIRE(resp.size() == 9);

    const std::vector<uint8_t> part1(resp.begin(), resp.begin() + 5);
    const std::vector<uint8_t> part2(resp.begin() + 5, resp.end());

    mb_feed(pp, part1);
    REQUIRE(ctx.frames.empty());

    mb_feed(pp, part2);
    REQUIRE(ctx.frames.size() == 1);
    REQUIRE(mb_same(ctx.frames[0], resp));
}

TEST_CASE("package_preproc - modbus: response split at every possible offset", "[package_preproc]")
{
    const auto resp = mb_response(0x01, 0x03, { 0x00, 0x0A, 0x00, 0x0B, 0x00, 0x0C });
    REQUIRE(resp.size() == 11);

    for (size_t cut = 1; cut < resp.size(); ++cut)
    {
        MbCtx ctx;
        mmbkpp::stream::package_preproc pp(&ctx);
        mb_setup(pp);

        const std::vector<uint8_t> head_part(resp.begin(), resp.begin() + cut);
        const std::vector<uint8_t> tail_part(resp.begin() + cut, resp.end());

        mb_feed(pp, head_part);
        (void)pp.poll(k_now);
        mb_feed(pp, tail_part);
        (void)pp.poll(k_now);

        INFO("cut = " << cut);
        REQUIRE(ctx.frames.size() == 1);
        REQUIRE(mb_same(ctx.frames[0], resp));
    }
}

TEST_CASE("package_preproc - modbus: exception response", "[package_preproc]")
{
    MbCtx ctx;
    mmbkpp::stream::package_preproc pp(&ctx);
    mb_setup(pp);

    const auto ex = mb_exception(0x01, 0x03, 0x02);   // illegal data address
    REQUIRE(ex.size() == 5);
    REQUIRE(ex[1] == 0x83);

    mb_feed(pp, ex);

    REQUIRE(ctx.frames.size() == 1);
    REQUIRE(mb_same(ctx.frames[0], ex));
}

TEST_CASE("package_preproc - modbus: fixed length write response", "[package_preproc]")
{
    MbCtx ctx;
    mmbkpp::stream::package_preproc pp(&ctx);
    mb_setup(pp);

    // 0x06 echo: addr, func, reg_hi, reg_lo, val_hi, val_lo, crc
    const auto echo = mb_frame(0x01, 0x06, { 0x00, 0x01, 0x00, 0x7B });
    REQUIRE(echo.size() == 8);

    mb_feed(pp, echo);

    REQUIRE(ctx.frames.size() == 1);
    REQUIRE(mb_same(ctx.frames[0], echo));
}

TEST_CASE("package_preproc - modbus: long response with 40 data bytes", "[package_preproc]")
{
    MbCtx ctx;
    mmbkpp::stream::package_preproc pp(&ctx);
    mb_setup(pp);

    std::vector<uint8_t> data;
    for (int i = 0; i < 40; ++i)
        data.push_back(uint8_t(i));

    const auto long_resp = mb_response(0x01, 0x03, data);
    REQUIRE(long_resp.size() == 45);

    // arrive in three pieces, at offsets that are not frame boundaries
    const std::vector<uint8_t> p1(long_resp.begin(), long_resp.begin() + 7);
    const std::vector<uint8_t> p2(long_resp.begin() + 7, long_resp.begin() + 30);
    const std::vector<uint8_t> p3(long_resp.begin() + 30, long_resp.end());

    mb_feed(pp, p1);
    (void)pp.poll(k_now);
    mb_feed(pp, p2);
    (void)pp.poll(k_now);
    mb_feed(pp, p3);
    (void)pp.poll(k_now);

    REQUIRE(ctx.frames.size() == 1);
    REQUIRE(mb_same(ctx.frames[0], long_resp));
}

TEST_CASE("package_preproc - modbus: data contains the address and function bytes", "[package_preproc]")
{
    MbCtx ctx;
    mmbkpp::stream::package_preproc pp(&ctx);
    mb_setup(pp);

    // the payload looks like the start of another frame
    const auto resp = mb_response(0x01, 0x03, { 0x01, 0x03, 0x01, 0x03 });
    REQUIRE(resp.size() == 9);

    mb_feed(pp, resp);

    REQUIRE(ctx.frames.size() == 1);
    REQUIRE(mb_same(ctx.frames[0], resp));
}

TEST_CASE("package_preproc - modbus: stream of mixed responses fed one byte at a time", "[package_preproc]")
{
    MbCtx ctx;
    mmbkpp::stream::package_preproc pp(&ctx);
    mb_setup(pp);

    const auto r1 = mb_response(0x01, 0x03, { 0x00, 0x0A, 0x00, 0x0B });
    const auto r2 = mb_exception(0x01, 0x04, 0x03);
    const auto r3 = mb_frame(0x01, 0x06, { 0x00, 0x02, 0x00, 0x64 });

    std::vector<uint8_t> stream = r1;
    stream.insert(stream.end(), r2.begin(), r2.end());
    stream.insert(stream.end(), r3.begin(), r3.end());

    for (uint8_t b : stream)
    {
        const std::vector<uint8_t> one{ b };
        mb_feed(pp, one);
        (void)pp.poll(k_now);
    }

    REQUIRE(ctx.frames.size() == 3);
    REQUIRE(mb_same(ctx.frames[0], r1));
    REQUIRE(mb_same(ctx.frames[1], r2));
    REQUIRE(mb_same(ctx.frames[2], r3));
}

TEST_CASE("package_preproc - modbus: byte at a time with a stray byte between responses", "[package_preproc]")
{
    MbCtx ctx;
    mmbkpp::stream::package_preproc pp(&ctx);
    mb_setup(pp);

    const auto r1 = mb_response(0x01, 0x03, { 0x00, 0x0A, 0x00, 0x0B });
    const auto r2 = mb_response(0x01, 0x03, { 0x00, 0x14, 0x00, 0x15 });

    std::vector<uint8_t> stream = r1;
    stream.push_back(0xFF);                 // one byte of line noise
    stream.insert(stream.end(), r2.begin(), r2.end());

    for (uint8_t b : stream)
    {
        const std::vector<uint8_t> one{ b };
        mb_feed(pp, one);
        (void)pp.poll(k_now);
    }

    REQUIRE(ctx.frames.size() == 2);
    REQUIRE(mb_same(ctx.frames[0], r1));
    REQUIRE(mb_same(ctx.frames[1], r2));
}

// ---------------------------------------------------------------------------
// R19: a multi-byte head that straddles two input calls must still complete
// when min_limit_package_size is non-zero. A truncated head used to be parked
// in recv_curr_cache_, and the head was then matched only against that cache,
// so the frame (and every frame after it) was never delivered.
// ---------------------------------------------------------------------------
TEST_CASE("package_preproc - R19: split two-byte head with non-zero min_limit", "[package_preproc]")
{
    // The scenario from the R19 report: head "AB", frame length fixed to 6,
    // calls "A", "B1234", "AB5678". min_limit 0 behaves; 2/3/6 used to stall.
    const size_t mins[] = { 0, 2, 3, 6 };

    for (size_t m : mins)
    {
        INFO("min_limit = " << m);
        TestCtx ctx;
        ctx.forced_len = 6;
        auto pp = make_pp(ctx);
        pp.set_min_limit_package_size(m);
        pp.set_head_match(bv("AB", 2));

        auto err = pp.raw_input(bv("A", 1), k_now);
        REQUIRE(err.ok());
        REQUIRE(ctx.received.empty());

        err = pp.raw_input(bv("B1234", 5), k_now);
        REQUIRE(err.ok());
        REQUIRE(ctx.received.size() == 1);
        REQUIRE(ctx.received[0] == "AB1234");

        err = pp.raw_input(bv("AB5678", 6), k_now);
        REQUIRE(err.ok());
        REQUIRE(ctx.received.size() == 2);
        REQUIRE(ctx.received[1] == "AB5678");

        // a later frame must still be parsed, not lost behind the stall
        err = pp.raw_input(bv("AB9999", 6), k_now);
        REQUIRE(err.ok());
        REQUIRE(ctx.received.size() == 3);
        REQUIRE(ctx.received[2] == "AB9999");
        REQUIRE(pp.dropped_bytes() == 0);
    }
}

TEST_CASE("package_preproc - R19: multi-byte heads split at every offset with non-zero min_limit", "[package_preproc]")
{
    struct SplitCase { std::string head; std::string f1; std::string f2; };
    const SplitCase cases[] = {
        { "AB",  "AB1234", "AB5678" },
        { "XYZ", "XYZabc", "XYZdef" },
    };

    for (const auto& c : cases)
    {
        const std::string stream = c.f1 + c.f2;
        for (size_t m = 0; m <= 6; ++m)
        {
            for (size_t cut = 0; cut <= stream.size(); ++cut)
            {
                INFO("head = " << c.head << ", min_limit = " << m << ", cut = " << cut);
                TestCtx ctx;
                ctx.forced_len = 6;
                auto pp = make_pp(ctx);
                pp.set_min_limit_package_size(m);
                pp.set_head_match(bv(c.head.data(), mmint_t(c.head.size())));

                if (cut > 0)
                    REQUIRE(pp.raw_input(bv(stream.data(), mmint_t(cut)), k_now).ok());
                if (cut < stream.size())
                    REQUIRE(pp.raw_input(bv(stream.data() + cut,
                                             mmint_t(stream.size() - cut)), k_now).ok());
                for (int i = 0; i < 4; ++i)
                    (void)pp.poll(k_now);

                REQUIRE(ctx.received.size() == 2);
                REQUIRE(ctx.received[0] == c.f1);
                REQUIRE(ctx.received[1] == c.f2);
                REQUIRE(pp.dropped_bytes() == 0);
            }
        }
    }
}

TEST_CASE("package_preproc - R19: multi-byte head fed one byte at a time with non-zero min_limit", "[package_preproc]")
{
    struct FeedCase { std::string head; std::string f1; std::string f2; };
    const FeedCase cases[] = {
        { "AB",  "AB1234", "AB5678" },
        { "XYZ", "XYZabc", "XYZdef" },
    };

    for (const auto& c : cases)
    {
        const std::string stream = c.f1 + c.f2;
        for (size_t m = 0; m <= 6; ++m)
        {
            INFO("head = " << c.head << ", min_limit = " << m);
            TestCtx ctx;
            ctx.forced_len = 6;
            auto pp = make_pp(ctx);
            pp.set_min_limit_package_size(m);
            pp.set_head_match(bv(c.head.data(), mmint_t(c.head.size())));

            for (size_t i = 0; i < stream.size(); ++i)
            {
                REQUIRE(pp.raw_input(bv(stream.data() + i, 1), k_now).ok());
                (void)pp.poll(k_now);
            }

            REQUIRE(ctx.received.size() == 2);
            REQUIRE(ctx.received[0] == c.f1);
            REQUIRE(ctx.received[1] == c.f2);
            REQUIRE(pp.dropped_bytes() == 0);
        }
    }
}

TEST_CASE("package_preproc - R19: junk before a split head is counted with non-zero min_limit", "[package_preproc]")
{
    const size_t mins[] = { 0, 2, 3, 6 };

    for (size_t m : mins)
    {
        INFO("min_limit = " << m);
        TestCtx ctx;
        ctx.forced_len = 6;
        auto pp = make_pp(ctx);
        pp.set_min_limit_package_size(m);
        pp.set_head_match(bv("AB", 2));

        // call 1: one junk byte and the first head byte
        // call 2: the rest of the head and the payload
        const std::string stream = std::string("Z") + "AB1234";
        REQUIRE(pp.raw_input(bv(stream.data(), 2), k_now).ok());
        REQUIRE(pp.raw_input(bv(stream.data() + 2, mmint_t(stream.size() - 2)), k_now).ok());
        for (int i = 0; i < 4; ++i)
            (void)pp.poll(k_now);

        REQUIRE(ctx.received.size() == 1);
        REQUIRE(ctx.received[0] == "AB1234");
        REQUIRE(pp.dropped_bytes() == 1);
    }
}

// ---------------------------------------------------------------------------
// R20: error propagation. recv_cb_ returns an error that used to be dropped at
// both call sites, and poll() used to return success no matter what raw_input()
// reported for the cached frame it was draining.
// ---------------------------------------------------------------------------
static void park_second_frame(TestCtx& ctx, mmbkpp::stream::package_preproc& pp)
{
    ctx.forced_len = 6;
    pp.set_head_match(bv("AB", 2));

    // one call carrying two frames: "AB1234" is delivered right away and
    // "AB5678" is left in recv_wait_cache_ for poll()
    auto err = pp.raw_input(bv("AB1234AB5678", 12), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0] == "AB1234");
}

static void drain_polls(mmbkpp::stream::package_preproc& pp)
{
    for (int i = 0; i < 3; ++i)
        REQUIRE(pp.poll(k_now).ok());
}

TEST_CASE("package_preproc - R20: direct input propagates calc_len failure", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    ctx.calc_len_fail = true;
    auto pp = make_pp(ctx);
    pp.set_head_match(bv("AB", 2));

    auto err = pp.raw_input(bv("AB1234", 6), k_now);
    REQUIRE(!err.ok());
    REQUIRE(err.code() == MGEC__ERR);
    REQUIRE(ctx.received.empty());

    ctx.calc_len_fail = false;
    err = pp.raw_input(bv("AB5678", 6), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0] == "AB5678");
}

TEST_CASE("package_preproc - R20: direct input propagates chksum failure", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    ctx.chksum_fail = true;
    auto pp = make_pp(ctx);
    pp.set_head_match(bv("AB", 2));

    auto err = pp.raw_input(bv("AB1234", 6), k_now);
    REQUIRE(!err.ok());
    REQUIRE(err.code() == MGEC__ERR);
    REQUIRE(ctx.received.empty());

    ctx.chksum_fail = false;
    err = pp.raw_input(bv("AB5678", 6), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0] == "AB5678");
}

TEST_CASE("package_preproc - R20: direct input propagates recv_cb failure", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    ctx.recv_fail = true;
    auto pp = make_pp(ctx);
    pp.set_head_match(bv("AB", 2));

    auto err = pp.raw_input(bv("AB1234", 6), k_now);
    REQUIRE(!err.ok());
    REQUIRE(err.code() == MGEC__ERR);
    REQUIRE(ctx.received.empty());

    ctx.recv_fail = false;
    err = pp.raw_input(bv("AB5678", 6), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.size() == 1);
    REQUIRE(ctx.received[0] == "AB5678");
}

TEST_CASE("package_preproc - R20: poll propagates calc_len failure from a cached frame", "[package_preproc]")
{
    TestCtx ctx;
    auto pp = make_pp(ctx);
    park_second_frame(ctx, pp);

    ctx.calc_len_fail = true;
    auto err = pp.poll(k_now);
    REQUIRE(!err.ok());
    REQUIRE(err.code() == MGEC__ERR);

    // with the failure cleared the next frame must still be processed
    ctx.calc_len_fail = false;
    err = pp.raw_input(bv("AB9999", 6), k_now);
    REQUIRE(err.ok());
    drain_polls(pp);

    REQUIRE(!ctx.received.empty());
    REQUIRE(ctx.received.back() == "AB9999");
}

TEST_CASE("package_preproc - R20: poll propagates chksum failure from a cached frame", "[package_preproc]")
{
    TestCtx ctx;
    auto pp = make_pp(ctx);
    park_second_frame(ctx, pp);

    ctx.chksum_fail = true;
    auto err = pp.poll(k_now);
    REQUIRE(!err.ok());
    REQUIRE(err.code() == MGEC__ERR);

    ctx.chksum_fail = false;
    err = pp.raw_input(bv("AB9999", 6), k_now);
    REQUIRE(err.ok());
    drain_polls(pp);

    REQUIRE(!ctx.received.empty());
    REQUIRE(ctx.received.back() == "AB9999");
}

TEST_CASE("package_preproc - R20: poll propagates recv_cb failure from a cached frame", "[package_preproc]")
{
    TestCtx ctx;
    auto pp = make_pp(ctx);
    park_second_frame(ctx, pp);

    ctx.recv_fail = true;
    auto err = pp.poll(k_now);
    REQUIRE(!err.ok());
    REQUIRE(err.code() == MGEC__ERR);

    ctx.recv_fail = false;
    err = pp.raw_input(bv("AB9999", 6), k_now);
    REQUIRE(err.ok());
    drain_polls(pp);

    REQUIRE(!ctx.received.empty());
    REQUIRE(ctx.received.back() == "AB9999");
}

TEST_CASE("package_preproc - R20: recv_curr_cache_ completion propagates recv_cb failure", "[package_preproc]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    pp.set_head_match(bv("AB", 2));
    pp.set_min_limit_package_size(2);

    // first byte is parked in recv_curr_cache_, second call completes the frame
    auto err = pp.raw_input(bv("A", 1), k_now);
    REQUIRE(err.ok());
    REQUIRE(ctx.received.empty());

    ctx.recv_fail = true;
    err = pp.raw_input(bv("B1234", 5), k_now);
    REQUIRE(!err.ok());
    REQUIRE(err.code() == MGEC__ERR);

    ctx.recv_fail = false;
    err = pp.raw_input(bv("AB5678", 6), k_now);
    REQUIRE(err.ok());
    drain_polls(pp);

    REQUIRE(!ctx.received.empty());
    REQUIRE(ctx.received.back() == "AB5678");
}

TEST_CASE("package_preproc - partially drained burst accepts a larger tail and delivers one frame per call",
          "[package_preproc][pending]")
{
    constexpr size_t frame_size = 128;
    constexpr size_t count = 1024;
    constexpr size_t split = 256 * frame_size + 17;
    TestCtx ctx;
    ctx.forced_len = frame_size;
    auto pp = make_pp(ctx);

    std::string bytes;
    for (size_t i = 0; i < count; ++i) {
        bytes += std::to_string(i);
        bytes.resize((i + 1) * frame_size, '\0');
    }

    for (size_t i = 0; i < count; ++i) {
        if (i == 0) {
            REQUIRE(pp.raw_input(bv(bytes.data(), split), k_now).ok());
        } else if (i == 128) {
            // Both complete frames and the first 17 bytes of a frame are still pending.
            REQUIRE(pp.raw_input(bv(bytes.data() + split, mmint_t(bytes.size() - split)), k_now).ok());
        } else {
            REQUIRE(pp.poll(k_now).ok());
        }
        REQUIRE(ctx.received.size() == i + 1);
        REQUIRE(ctx.received.back() == bytes.substr(i * frame_size, frame_size));
    }
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(ctx.received.size() == count);
    REQUIRE(pp.dropped_bytes() == 0);
}

TEST_CASE("package_preproc - pending length errors retry and rejected frames consume only their own bytes",
          "[package_preproc][pending]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    pp.set_head_match(bv("AB", 2));
    const char batch[] = "AB0001AB0002??AB0003AB0004AB0005AB0006";
    REQUIRE(pp.raw_input(bv(batch, sizeof(batch) - 1), k_now).ok());
    REQUIRE(pp.poll(k_now).ok());

    ctx.calc_len_fail = true;
    REQUIRE(pp.poll(k_now).code() == MGEC__ERR);
    REQUIRE(pp.dropped_bytes() == 2);
    ctx.calc_len_fail = false;
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(ctx.received.size() == 3);
    REQUIRE(ctx.received.back() == "AB0003");

    ctx.chksum_fail = true;
    REQUIRE(pp.poll(k_now).code() == MGEC__ERR);
    ctx.chksum_fail = false;
    ctx.recv_fail = true;
    REQUIRE(pp.poll(k_now).code() == MGEC__ERR);
    ctx.recv_fail = false;
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(pp.poll(k_now).ok());
    const std::vector<std::string> expected{"AB0001", "AB0002", "AB0003", "AB0006"};
    REQUIRE(ctx.received == expected);
    REQUIRE(pp.dropped_bytes() == 2);
}

TEST_CASE("package_preproc - split pending head survives a poll and clear discards only the unread tail",
          "[package_preproc][pending]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    pp.set_head_match(bv("AB", 2));
    REQUIRE(pp.raw_input(bv("AB0001AB0002??A", 15), k_now).ok());
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(ctx.received.size() == 2);
    REQUIRE(pp.dropped_bytes() == 2);

    REQUIRE(pp.raw_input(bv("B0003AB0004AB0005", 17), k_now).ok());
    REQUIRE(ctx.received.size() == 3);
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(ctx.received.size() == 4);
    pp.clear_recv_cache();
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(pp.raw_input(bv("AB0006AB0007", 12), k_now).ok());
    REQUIRE(pp.poll(k_now).ok());
    const std::vector<std::string> expected{"AB0001", "AB0002", "AB0003", "AB0004", "AB0006", "AB0007"};
    REQUIRE(ctx.received == expected);
    REQUIRE(pp.dropped_bytes() == 2);
}

TEST_CASE("package_preproc - callbacks can reset the input view or clear the cache during delivery",
          "[package_preproc][pending]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto pp = make_pp(ctx);
    const char batch[] = "AB0001AB0002AB0003AB0004AB0005AB0006";
    REQUIRE(pp.raw_input(bv(batch, sizeof(batch) - 1), k_now).ok());
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(ctx.received.size() == 2);

    auto input = bv("AB0007", 6);
    std::vector<std::string> expected{"AB0001", "AB0002", "AB0003"};
    SECTION("resetting the caller's view does not discard the bytes supplied at entry")
    {
        ctx.input_to_reset = &input;
        pp.set_recv_cb([](const memepp::buffer_view& frame, mmbkpp::stream::package_preproc* self, void* ud) {
            *static_cast<TestCtx*>(ud)->input_to_reset = memepp::buffer_view{};
            return s_recv(frame, self, ud);
        });
        REQUIRE(pp.raw_input(input, k_now).ok());
        REQUIRE(input.empty());
        expected.insert(expected.end(), {"AB0004", "AB0005", "AB0006"});
    }
    SECTION("clearing the cache drops the old tail but not the concurrent input")
    {
        pp.set_recv_cb([](const memepp::buffer_view& frame, mmbkpp::stream::package_preproc* self, void* ud) {
            auto err = s_recv(frame, self, ud);
            self->clear_recv_cache();
            return err;
        });
        REQUIRE(pp.raw_input(input, k_now).ok());
    }
    REQUIRE(ctx.received.size() == 3);
    pp.set_recv_cb(&s_recv);
    expected.push_back("AB0007");
    for (size_t i = 3; i < expected.size(); ++i)
        REQUIRE(pp.poll(k_now).ok());
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(ctx.received == expected);
    REQUIRE(pp.dropped_bytes() == 0);
}

static void check_reuse_after_move(TestCtx& ctx, mmbkpp::stream::package_preproc& source)
{
    source.clear_recv_cache();
    source.set_userdata(&ctx);
    source.set_recv_cb(&s_recv);
    source.set_calc_len_cb(&s_calc_len);
    source.set_checksum_succ_cb(&s_chksum);
    source.set_min_limit_package_size(2);
    source.set_max_limit_package_size(6);
    ctx.received.clear();
    park_second_frame(ctx, source);
    REQUIRE(source.poll(k_now).ok());
    REQUIRE(ctx.received.size() == 2);
    REQUIRE(ctx.received.back() == "AB5678");
}

TEST_CASE("package_preproc - copies and moves preserve the unread part of a burst",
          "[package_preproc][pending]")
{
    TestCtx ctx;
    ctx.forced_len = 32;
    auto pp = make_pp(ctx);
    const std::string batch = std::string(32, 'a') + std::string(32, 'b') + std::string(32, 'c')
                            + std::string(32, 'd') + std::string(32, 'e');
    REQUIRE(pp.raw_input(bv(batch.data(), mmint_t(batch.size())), k_now).ok());
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(ctx.received.size() == 3);

    auto copy = pp;
    mmbkpp::stream::package_preproc assigned;
    assigned = pp;
    const std::vector<std::string> tail{std::string(32, 'd'), std::string(32, 'e')};
    auto check_tail = [&](auto& parser) {
        ctx.received.clear();
        drain_polls(parser);
        REQUIRE(ctx.received == tail);
    };
    check_tail(pp);
    auto moved = std::move(copy);
    pp = std::move(assigned);
    check_tail(moved);
    check_tail(pp);

    // Reconfigure the moved-from parsers before using them with a smaller batch.
    check_reuse_after_move(ctx, copy);
    check_reuse_after_move(ctx, assigned);
}

TEST_CASE("package_preproc - moving a partially drained original preserves its position",
          "[package_preproc][pending]")
{
    TestCtx ctx;
    ctx.forced_len = 6;
    auto source = make_pp(ctx);
    const char batch[] = "AB0001AB0002AB0003AB0004AB0005AB0006AB0007";
    REQUIRE(source.raw_input(bv(batch, sizeof(batch) - 1), k_now).ok());
    drain_polls(source);
    REQUIRE(ctx.received.size() == 4);
    ctx.received.clear();

    SECTION("move construction")
    {
        auto target = std::move(source);
        drain_polls(target);
        REQUIRE(target.poll(k_now).ok());
    }
    SECTION("move assignment replaces the target's existing pending frame")
    {
        TestCtx old_ctx;
        auto target = make_pp(old_ctx);
        park_second_frame(old_ctx, target);
        target = std::move(source);
        drain_polls(target);
        REQUIRE(target.poll(k_now).ok());
        REQUIRE(old_ctx.received.size() == 1);
    }
    const std::vector<std::string> expected{"AB0005", "AB0006", "AB0007"};
    REQUIRE(ctx.received == expected);
    check_reuse_after_move(ctx, source);
}

TEST_CASE("package_preproc - an owning input stays alive while the callback resets its last external view",
          "[package_preproc][pending]")
{
    TestCtx ctx;
    ctx.forced_len = 32;
    auto pp = make_pp(ctx);
    const auto batch = std::string(32, 'a') + std::string(32, 'b');
    memepp::buffer_view input{memepp::buffer{
        reinterpret_cast<const uint8_t*>(batch.data()), mmint_t(batch.size()), memepp::buffer_storage_t::large}};
    ctx.input_to_reset = &input;
    pp.set_recv_cb([](const memepp::buffer_view& frame, mmbkpp::stream::package_preproc* self, void* ud) {
        *static_cast<TestCtx*>(ud)->input_to_reset = memepp::buffer_view{};
        return s_recv(frame, self, ud);
    });
    REQUIRE(pp.raw_input(input, k_now).ok());
    REQUIRE(input.empty());
    REQUIRE(pp.poll(k_now).ok());
    const std::vector<std::string> expected{std::string(32, 'a'), std::string(32, 'b')};
    REQUIRE(ctx.received == expected);
}

TEST_CASE("package_preproc - fixed-depth appends preserve every frame across repeated compactions",
          "[package_preproc][pending]")
{
    TestCtx ctx;
    ctx.forced_len = 64;
    auto pp = make_pp(ctx);
    constexpr size_t depth = 256;
    constexpr size_t frames = 2048;
    std::string bytes;
    for (size_t i = 0; i < frames; ++i) {
        bytes += std::to_string(i);
        bytes.resize((i + 1) * ctx.forced_len, '\0');
    }
    // The first call leaves a full queue. Every following input both
    // delivers a pending frame and adds one new frame at the tail.
    const auto initial = (depth + 1) * ctx.forced_len;
    REQUIRE(pp.raw_input(bv(bytes.data(), mmint_t(initial)), k_now).ok());
    for (size_t pos = initial; pos < bytes.size(); pos += ctx.forced_len) {
        REQUIRE(pp.raw_input(bv(bytes.data() + pos, mmint_t(ctx.forced_len)), k_now).ok());
        REQUIRE(ctx.received.size() == pos / ctx.forced_len - depth + 1);
    }
    for (size_t i = 0; i < depth; ++i)
        REQUIRE(pp.poll(k_now).ok());
    REQUIRE(pp.poll(k_now).ok());
    REQUIRE(ctx.received.size() == frames);
    REQUIRE(pp.dropped_bytes() == 0);
    for (size_t i = 0; i < frames; ++i)
        REQUIRE(ctx.received[i] == bytes.substr(i * ctx.forced_len, ctx.forced_len));
}

TEST_CASE("package_preproc - length callback sees the entire unread range across reuse and growth",
          "[package_preproc][pending]")
{
    struct History {
        std::string bytes;
        size_t first = 0;
        size_t end = 0;
    } history;
    static constexpr size_t width = 64;
    for (size_t i = 0; i < 2048 * width; ++i)
        history.bytes.push_back(static_cast<char>((i * 17 + i / width) % 251));

    mmbkpp::stream::package_preproc pp(&history);
    pp.set_calc_len_cb([](const memepp::buffer_view& curr, const memepp::buffer_view& wait,
                          size_t* len, void* ud) -> mgpp::err {
        const auto& h = *static_cast<History*>(ud);
        REQUIRE(wait.empty());
        REQUIRE(size_t(curr.size()) == h.end - h.first);
        REQUIRE(std::memcmp(curr.data(), h.bytes.data() + h.first, h.end - h.first) == 0);
        *len = width;
        return {};
    });
    pp.set_checksum_succ_cb([](const memepp::buffer_view&, void*) -> mgpp::err { return {}; });
    pp.set_recv_cb([](const memepp::buffer_view& frame, mmbkpp::stream::package_preproc*,
                      void* ud) -> mgpp::err {
        auto& h = *static_cast<History*>(ud);
        REQUIRE(size_t(frame.size()) == width);
        REQUIRE(std::memcmp(frame.data(), h.bytes.data() + h.first, width) == 0);
        h.first += width;
        return {};
    });

    for (const size_t depth : {255u, 256u, 257u}) {
        history.first = 0;
        history.end = (depth + 1) * width;
        REQUIRE(pp.raw_input(bv(history.bytes.data(), mmint_t(history.end)), k_now).ok());
        auto append = [&](size_t count) {
            // A pending frame is delivered before the new bytes are appended.
            REQUIRE(pp.raw_input(bv(history.bytes.data() + history.end, mmint_t(count)), k_now).ok());
            history.end += count;
        };
        for (size_t i = 0; i < 160; ++i)
            append(width);
        append(512 * width);
        for (size_t i = 0; i < 100; ++i)
            REQUIRE(pp.poll(k_now).ok());
        if (depth == 256) {
            pp.clear_recv_cache();
        } else {
            while (history.first < history.end) {
                const auto previous = history.first;
                REQUIRE(pp.poll(k_now).ok());
                REQUIRE(history.first == previous + width);
            }
        }
        REQUIRE(pp.poll(k_now).ok());
        REQUIRE(pp.dropped_bytes() == 0);
    }
}

TEST_CASE("package_preproc - retry of direct input leaves reentrantly queued bytes for poll",
          "[package_preproc][pending]")
{
    TestCtx ctx;
    ctx.forced_len = 1;
    auto pp = make_pp(ctx);
    pp.set_recv_cb([](const memepp::buffer_view& frame, mmbkpp::stream::package_preproc* self,
                      void* ud) -> mgpp::err {
        auto status = s_recv(frame, self, ud);
        if (frame.data()[0] == 'A') {
            REQUIRE(self->raw_input(bv("BC", 2), k_now).ok());
            return MGEC__AGAIN;
        }
        return status;
    });
    REQUIRE(pp.raw_input(bv("A", 1), k_now).ok());
    const std::vector<std::string> direct{"A", "B"};
    REQUIRE(ctx.received == direct);
    REQUIRE(pp.poll(k_now).ok());
    const std::vector<std::string> drained{"A", "B", "C"};
    REQUIRE(ctx.received == drained);
}
