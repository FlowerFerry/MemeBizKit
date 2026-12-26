#define NOMINMAX
#define WIN32_LEAN_AND_MEAN

#include <catch2/catch.hpp>
#include <mmbkpp/wrap/paho_mqtt/async_client.hpp>
#include <mego/err/ec.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

// ============================================================================
// R25: mock Paho MQTTAsync C API + concurrency tests for uvbasic_client
//
// The mock satisfies option.hpp / async_client.hpp.  Every MQTTAsync_* call
// below is served by this file; no real Paho library is required.
// ============================================================================

using namespace mmbkpp::paho_mqtt::async;

namespace {

struct MockPahoState
{
    std::atomic<bool> connected{ false };
    std::atomic<bool> stress_mode{ false };            // spin inside MQTTAsync_connect
    std::atomic<bool> auto_connect_success{ true };    // invoke onSuccess from connect
    std::atomic<bool> auto_disconnect_success{ true }; // invoke onSuccess from disconnect
    std::atomic<bool> in_flight{ false };
    std::atomic<int> mutated_during_call{ 0 };         // MQTTVersion changed while connect is in flight
    std::atomic<int> connect_calls{ 0 };
    std::atomic<int> disconnect_calls{ 0 };
    std::atomic<int> send_variant{ -1 };
    std::atomic<int> subscribe_variant{ -1 };
    std::atomic<int> unsubscribe_variant{ -1 };
};

MockPahoState g_mock;

int response_variant(const MQTTAsync_responseOptions* _response)
{
    if (!_response)
        return -1;
    if (_response->onSuccess || _response->onFailure)
        return 3;
    if (_response->onSuccess5 || _response->onFailure5)
        return 5;
    return 0;
}

} // namespace

extern "C" {

int MQTTAsync_createWithOptions(MQTTAsync* handle, const char* serverURI, const char* clientId,
    int persistence_type, void* persistence_context, MQTTAsync_createOptions* options)
{
    (void)serverURI; (void)clientId; (void)persistence_type; (void)persistence_context; (void)options;
    *handle = reinterpret_cast<MQTTAsync>(new int(0x25));
    return MQTTASYNC_SUCCESS;
}

int MQTTAsync_setCallbacks(MQTTAsync handle, void* context, MQTTAsync_connectionLost* cl,
    MQTTAsync_messageArrived* ma, MQTTAsync_deliveryComplete* dc)
{
    (void)handle; (void)context; (void)cl; (void)ma; (void)dc;
    return MQTTASYNC_SUCCESS;
}

int MQTTAsync_setConnected(MQTTAsync handle, void* context, MQTTAsync_connected* co)
{
    (void)handle; (void)context; (void)co;
    return MQTTASYNC_SUCCESS;
}

int MQTTAsync_setDisconnected(MQTTAsync handle, void* context, MQTTAsync_disconnected* co)
{
    (void)handle; (void)context; (void)co;
    return MQTTASYNC_SUCCESS;
}

int MQTTAsync_isConnected(MQTTAsync handle)
{
    (void)handle;
    return g_mock.connected.load() ? 1 : 0;
}

int MQTTAsync_connect(MQTTAsync handle, const MQTTAsync_connectOptions* options)
{
    (void)handle;
    auto* opts = const_cast<MQTTAsync_connectOptions*>(options);
    g_mock.connect_calls.fetch_add(1);

    if (g_mock.stress_mode.load())
    {
        const int entry_version = opts->MQTTVersion;
        auto on3 = opts->onSuccess;
        auto on5 = opts->onSuccess5;
        void* ctx = opts->context;

        g_mock.in_flight.store(true);
        bool mutated = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(300);
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (opts->MQTTVersion != entry_version)
                mutated = true;
            std::this_thread::yield();
        }
        if (mutated)
            g_mock.mutated_during_call.fetch_add(1);
        g_mock.in_flight.store(false);

        if (entry_version >= MQTTVERSION_5 && on5)
        {
            MQTTAsync_successData5 sd{};
            on5(ctx, &sd);
        }
        else if (on3)
        {
            MQTTAsync_successData sd{};
            on3(ctx, &sd);
        }
        return MQTTASYNC_SUCCESS;
    }

    if (g_mock.auto_connect_success.load())
    {
        if (opts->MQTTVersion >= MQTTVERSION_5 && opts->onSuccess5)
        {
            MQTTAsync_successData5 sd{};
            opts->onSuccess5(opts->context, &sd);
        }
        else if (opts->onSuccess)
        {
            MQTTAsync_successData sd{};
            opts->onSuccess(opts->context, &sd);
        }
    }
    return MQTTASYNC_SUCCESS;
}

int MQTTAsync_disconnect(MQTTAsync handle, const MQTTAsync_disconnectOptions* options)
{
    (void)handle;
    g_mock.disconnect_calls.fetch_add(1);
    if (g_mock.auto_disconnect_success.load())
    {
        auto* opts = const_cast<MQTTAsync_disconnectOptions*>(options);
        if (opts->onSuccess5)
        {
            MQTTAsync_successData5 sd{};
            opts->onSuccess5(opts->context, &sd);
        }
        else if (opts->onSuccess)
        {
            MQTTAsync_successData sd{};
            opts->onSuccess(opts->context, &sd);
        }
    }
    return MQTTASYNC_SUCCESS;
}

int MQTTAsync_sendMessage(MQTTAsync handle, const char* destinationName, const MQTTAsync_message* msg,
    MQTTAsync_responseOptions* response)
{
    (void)handle; (void)destinationName; (void)msg;
    g_mock.send_variant.store(response_variant(response));
    return MQTTASYNC_SUCCESS;
}

int MQTTAsync_subscribe(MQTTAsync handle, const char* topic, int qos, MQTTAsync_responseOptions* response)
{
    (void)handle; (void)topic; (void)qos;
    g_mock.subscribe_variant.store(response_variant(response));
    return MQTTASYNC_SUCCESS;
}

int MQTTAsync_unsubscribe(MQTTAsync handle, const char* topic, MQTTAsync_responseOptions* response)
{
    (void)handle; (void)topic;
    g_mock.unsubscribe_variant.store(response_variant(response));
    return MQTTASYNC_SUCCESS;
}

void MQTTAsync_destroy(MQTTAsync* handle)
{
    if (handle && *handle)
    {
        delete reinterpret_cast<int*>(*handle);
        *handle = nullptr;
    }
}

void MQTTAsync_free(void* ptr)
{
    (void)ptr;
}

void MQTTAsync_freeMessage(MQTTAsync_message** msg)
{
    if (msg)
        *msg = nullptr;
}

} // extern "C"

namespace {

void reset_mock(bool _stress = false, bool _auto_connect = true, bool _auto_disconnect = true)
{
    g_mock.connected.store(false);
    g_mock.stress_mode.store(_stress);
    g_mock.auto_connect_success.store(_auto_connect);
    g_mock.auto_disconnect_success.store(_auto_disconnect);
    g_mock.in_flight.store(false);
    g_mock.mutated_during_call.store(0);
    g_mock.connect_calls.store(0);
    g_mock.disconnect_calls.store(0);
    g_mock.send_variant.store(-1);
    g_mock.subscribe_variant.store(-1);
    g_mock.unsubscribe_variant.store(-1);
}

create_options make_create_options()
{
    create_options opts;
    opts.set_client_id(memepp::string{ "r25-test-client" });
    return opts;
}

connect_options make_connect_options(int _version, const char* _username)
{
    connect_options opts;
    opts.set_server_url(memepp::string{ "tcp://127.0.0.1:1883" });
    opts.set_version(_version);
    opts.set_auto_reconnect(false);
    opts.set_username(memepp::string{ _username });
    opts.set_password(memepp::string{ "pw" });
    return opts;
}

uv_loop_t* test_loop()
{
    static uv_loop_t loop;
    static const int rc = uv_loop_init(&loop);
    (void)rc;
    return &loop;
}

outcome::checked<std::shared_ptr<uvbasic_client>, mgpp::err> make_client(int _version)
{
    return uvbasic_client::create(
        make_create_options(), make_connect_options(_version, "user"), disconnect_options{}, test_loop());
}

} // namespace

TEST_CASE("paho options - toggling TLS preserves endpoint and keeps copies independent", "[paho_options]")
{
    struct endpoint {
        const char* plain;
        const char* secure;
    };
    const endpoint endpoints[] = {
        {"tcp://example.test:1883", "ssl://example.test:1883"},
        {"ws://example.test:8080/mqtt", "wss://example.test:8080/mqtt"}
    };
    for (const auto& url : endpoints) {
        CAPTURE(url.plain);
        connect_options options;
        options.set_server_url(url.plain);
        ssl_options tls;
        tls.set_trust_store("first.pem");
        options.set_ssl(tls);
        CHECK(options.server_url() == url.secure);

        auto copy = options;
        REQUIRE(copy.ssl());
        copy.ssl()->set_trust_store("second.pem");
        REQUIRE(options.ssl());
        CHECK(options.ssl()->trust_store() == "first.pem");
        options.ssl_clear();
        CHECK(options.server_url() == url.plain);
        CHECK(copy.server_url() == url.secure);
        copy = options;
        CHECK_FALSE(copy.ssl());
        CHECK(copy.server_url() == url.plain);
    }
}

TEST_CASE("paho options - connection snapshots own their native TLS configuration", "[paho_options]")
{
    auto options = make_connect_options(MQTTVERSION_5, "reader");
    ssl_options tls;
    tls.set_trust_store("roots.pem");
    tls.set_ssl_version(mmbkpp::paho_mqtt::ssl_version::tlsv1_2);
    options.set_ssl(tls);
    connect_native_options live;
    live.assign(options);
    connect_native_options snapshot(live);
    REQUIRE(snapshot.ssl());
    REQUIRE(snapshot.raw().ssl == &snapshot.ssl()->raw());
    REQUIRE(snapshot.raw().ssl != live.raw().ssl);

    live.ssl()->set_trust_store("new.pem");
    live.ssl_clear();
    live.set_username("");
    live.set_password("");
    CHECK(live.raw().ssl == nullptr);
    CHECK(live.raw().username == nullptr);
    CHECK(live.raw().password == nullptr);
    REQUIRE(snapshot.raw().username);
    REQUIRE(snapshot.raw().password);
    REQUIRE(snapshot.raw().ssl->trustStore);
    CHECK(std::string(snapshot.raw().username) == "reader");
    CHECK(std::string(snapshot.raw().password) == "pw");
    CHECK(std::string(snapshot.raw().ssl->trustStore) == "roots.pem");
    CHECK(snapshot.raw().ssl->sslVersion == MQTT_SSL_VERSION_TLS_1_2);
}

TEST_CASE("paho client - enabling TLS after creation wires callbacks and v5 disconnect reason", "[paho_options]")
{
    reset_mock();
    auto created = make_client(MQTTVERSION_5);
    REQUIRE(created);
    auto& client = *created.value();
    auto options = make_connect_options(MQTTVERSION_5, "user");
    options.set_ssl(ssl_options{});
    REQUIRE(client.set_conn_opts(options).ok());
    const auto* tls = client.connect_opts().raw().ssl;
    REQUIRE(tls);
    CHECK(tls->ssl_error_cb != nullptr);
    CHECK(tls->ssl_error_context == &client);
    CHECK(tls->ssl_psk_cb != nullptr);
    CHECK(tls->ssl_psk_context == &client);

    disconnect_options disconnect;
    disconnect.timeout_ = 75;
    disconnect.reasonCode_ = MQTTREASONCODE_UNSPECIFIED_ERROR;
    REQUIRE(client.set_disconn_opts(disconnect).ok());
    const auto& raw = client.disconnect_opts().raw();
    CHECK(raw.struct_version == 1);
    CHECK(raw.timeout == 75);
    CHECK(raw.reasonCode == MQTTREASONCODE_UNSPECIFIED_ERROR);
}

TEST_CASE("paho_async_client - R25: set_conn_opts cannot modify options during an in-flight connect", "[paho_async_client]")
{
    reset_mock(true, true, true);
    auto res = make_client(MQTTVERSION_3_1_1);
    REQUIRE(!res.has_error());
    auto cli = res.value();

    connect_options opts_v3 = make_connect_options(MQTTVERSION_3_1_1, "user3");
    connect_options opts_v5 = make_connect_options(MQTTVERSION_5, "user5");

    std::atomic<bool> stop{ false };
    std::atomic<int> cfg_ok{ 0 };
    std::atomic<int> connects{ 0 };
    std::atomic<int> disconnects{ 0 };

    std::thread t_cfg([&] {
        int i = 0;
        while (!stop.load(std::memory_order_relaxed))
        {
            auto e = cli->set_conn_opts((i++ & 1) ? opts_v5 : opts_v3);
            if (e.ok())
                cfg_ok.fetch_add(1, std::memory_order_relaxed);
        }
    });

    std::thread t_conn([&] {
        for (int i = 0; i < 600; ++i)
        {
            auto e1 = cli->connect();
            if (e1.ok())
            {
                connects.fetch_add(1, std::memory_order_relaxed);
                auto e2 = cli->disconnect();
                if (e2.ok())
                    disconnects.fetch_add(1, std::memory_order_relaxed);
            }
        }
        stop.store(true, std::memory_order_relaxed);
    });

    t_conn.join();
    stop.store(true, std::memory_order_relaxed);
    t_cfg.join();

    g_mock.stress_mode.store(false);

    INFO("connect ok=" << connects.load()
        << " disconnect ok=" << disconnects.load()
        << " set_conn_opts ok=" << cfg_ok.load());
    REQUIRE(connects.load() > 0);
    REQUIRE(g_mock.mutated_during_call.load() == 0);
}

TEST_CASE("paho_async_client - R25: sequential state guards and connect/disconnect lifecycle remain intact", "[paho_async_client]")
{
    // pending CONNACK: connect() leaves the wrapper in connecting
    reset_mock(false, false, true);
    {
        auto res = make_client(MQTTVERSION_3_1_1);
        REQUIRE(!res.has_error());
        auto cli = res.value();

        auto e = cli->set_conn_opts(make_connect_options(MQTTVERSION_5, "u1"));
        REQUIRE(e.ok());

        e = cli->connect();
        REQUIRE(e.ok());
        REQUIRE(g_mock.connect_calls.load() == 1);

        auto rejected = cli->set_conn_opts(make_connect_options(MQTTVERSION_3_1_1, "u2"));
        REQUIRE(!rejected.ok());
        REQUIRE(rejected.code() == MGEC__PERM);

        auto disc = cli->disconnect();
        REQUIRE(disc.ok());
        REQUIRE(g_mock.disconnect_calls.load() == 1);
    }

    // auto CONNACK/DISCONNECT: rejected while connected, accepted again after disconnect
    reset_mock(false, true, true);
    {
        auto res = make_client(MQTTVERSION_3_1_1);
        REQUIRE(!res.has_error());
        auto cli = res.value();

        auto e = cli->connect();
        REQUIRE(e.ok());

        auto rejected = cli->set_conn_opts(make_connect_options(MQTTVERSION_5, "u3"));
        REQUIRE(!rejected.ok());
        REQUIRE(rejected.code() == MGEC__PERM);

        auto disc = cli->disconnect();
        REQUIRE(disc.ok());
        REQUIRE(g_mock.disconnect_calls.load() == 1);

        auto accepted = cli->set_conn_opts(make_connect_options(MQTTVERSION_5, "u4"));
        REQUIRE(accepted.ok());
    }
}

TEST_CASE("paho_async_client - R25: send/subscribe/unsubscribe wire callbacks for the configured MQTT version", "[paho_async_client]")
{
    reset_mock(false, true, true);
    auto res = make_client(MQTTVERSION_3_1_1);
    REQUIRE(!res.has_error());
    auto cli = res.value();

    auto expect_v3 = [&] {
        MQTTAsync_responseOptions ro = MQTTAsync_responseOptions_initializer;
        MQTTAsync_message msg = MQTTAsync_message_initializer;

        REQUIRE(cli->send_message(memepp::string{ "topic" }, msg, ro).ok());
        REQUIRE(ro.onSuccess != nullptr);
        REQUIRE(ro.onFailure != nullptr);
        REQUIRE(ro.onSuccess5 == nullptr);
        REQUIRE(ro.onFailure5 == nullptr);

        ro = MQTTAsync_responseOptions_initializer;
        REQUIRE(cli->subscribe(memepp::string{ "topic" }, 0, ro).ok());
        REQUIRE(ro.onSuccess != nullptr);
        REQUIRE(ro.onFailure != nullptr);
        REQUIRE(ro.onSuccess5 == nullptr);
        REQUIRE(ro.onFailure5 == nullptr);

        ro = MQTTAsync_responseOptions_initializer;
        REQUIRE(cli->unsubscribe(memepp::string{ "topic" }, ro).ok());
        REQUIRE(ro.onSuccess != nullptr);
        REQUIRE(ro.onFailure != nullptr);
        REQUIRE(ro.onSuccess5 == nullptr);
        REQUIRE(ro.onFailure5 == nullptr);

        REQUIRE(g_mock.send_variant.load() == 3);
        REQUIRE(g_mock.subscribe_variant.load() == 3);
        REQUIRE(g_mock.unsubscribe_variant.load() == 3);
    };

    auto expect_v5 = [&] {
        MQTTAsync_responseOptions ro = MQTTAsync_responseOptions_initializer;
        MQTTAsync_message msg = MQTTAsync_message_initializer;

        REQUIRE(cli->send_message(memepp::string{ "topic" }, msg, ro).ok());
        REQUIRE(ro.onSuccess5 != nullptr);
        REQUIRE(ro.onFailure5 != nullptr);
        REQUIRE(ro.onSuccess == nullptr);
        REQUIRE(ro.onFailure == nullptr);

        ro = MQTTAsync_responseOptions_initializer;
        REQUIRE(cli->subscribe(memepp::string{ "topic" }, 0, ro).ok());
        REQUIRE(ro.onSuccess5 != nullptr);
        REQUIRE(ro.onFailure5 != nullptr);
        REQUIRE(ro.onSuccess == nullptr);
        REQUIRE(ro.onFailure == nullptr);

        ro = MQTTAsync_responseOptions_initializer;
        REQUIRE(cli->unsubscribe(memepp::string{ "topic" }, ro).ok());
        REQUIRE(ro.onSuccess5 != nullptr);
        REQUIRE(ro.onFailure5 != nullptr);
        REQUIRE(ro.onSuccess == nullptr);
        REQUIRE(ro.onFailure == nullptr);

        REQUIRE(g_mock.send_variant.load() == 5);
        REQUIRE(g_mock.subscribe_variant.load() == 5);
        REQUIRE(g_mock.unsubscribe_variant.load() == 5);
    };

    REQUIRE(cli->set_conn_opts(make_connect_options(MQTTVERSION_3_1_1, "u3")).ok());
    expect_v3();

    REQUIRE(cli->set_conn_opts(make_connect_options(MQTTVERSION_5, "u5")).ok());
    expect_v5();

    REQUIRE(cli->set_conn_opts(make_connect_options(MQTTVERSION_3_1_1, "u3b")).ok());
    expect_v3();
}

TEST_CASE("paho_async_client - R25: concurrent send/subscribe/unsubscribe with option switching stays consistent", "[paho_async_client]")
{
    reset_mock(false, true, true);
    auto res = make_client(MQTTVERSION_3_1_1);
    REQUIRE(!res.has_error());
    auto cli = res.value();

    connect_options opts_v3 = make_connect_options(MQTTVERSION_3_1_1, "user3");
    connect_options opts_v5 = make_connect_options(MQTTVERSION_5, "user5");

    std::atomic<bool> stop{ false };
    std::atomic<int> errors{ 0 };
    std::atomic<int> inconsistent{ 0 };

    std::thread t_cfg([&] {
        int i = 0;
        while (!stop.load(std::memory_order_relaxed))
        {
            auto e = cli->set_conn_opts((i++ & 1) ? opts_v5 : opts_v3);
            (void)e;
        }
    });

    std::thread t_ops([&] {
        auto check_resp = [&](const MQTTAsync_responseOptions& _ro) {
            const bool v3 = (_ro.onSuccess != nullptr) || (_ro.onFailure != nullptr);
            const bool v5 = (_ro.onSuccess5 != nullptr) || (_ro.onFailure5 != nullptr);
            if (v3 == v5)
                inconsistent.fetch_add(1, std::memory_order_relaxed);
        };

        for (int i = 0; i < 300; ++i)
        {
            {
                MQTTAsync_responseOptions ro = MQTTAsync_responseOptions_initializer;
                MQTTAsync_message msg = MQTTAsync_message_initializer;
                if (!cli->send_message(memepp::string{ "topic" }, msg, ro).ok())
                    errors.fetch_add(1, std::memory_order_relaxed);
                check_resp(ro);
            }
            {
                MQTTAsync_responseOptions ro = MQTTAsync_responseOptions_initializer;
                if (!cli->subscribe(memepp::string{ "topic" }, 0, ro).ok())
                    errors.fetch_add(1, std::memory_order_relaxed);
                check_resp(ro);
            }
            {
                MQTTAsync_responseOptions ro = MQTTAsync_responseOptions_initializer;
                if (!cli->unsubscribe(memepp::string{ "topic" }, ro).ok())
                    errors.fetch_add(1, std::memory_order_relaxed);
                check_resp(ro);
            }
        }
        stop.store(true, std::memory_order_relaxed);
    });

    t_ops.join();
    stop.store(true, std::memory_order_relaxed);
    t_cfg.join();

    REQUIRE(errors.load() == 0);
    REQUIRE(inconsistent.load() == 0);
}
