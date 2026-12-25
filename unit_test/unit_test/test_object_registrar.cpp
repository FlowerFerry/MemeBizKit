#include <catch2/catch.hpp>
#include <mmbkpp/app/object_registrar.hpp>

namespace {

// 使用独立的 base 类型，避免与 test_object_factory.cpp 中的工厂单例冲突
struct IPlugin  { virtual ~IPlugin()  = default; virtual int id()      const = 0; };
struct IService { virtual ~IService() = default; virtual int version() const = 0; };

struct PluginA  : IPlugin  { int id()      const override { return 1; } };
struct PluginB  : IPlugin  { int id()      const override { return 2; } };
struct ServiceV1: IService { int version() const override { return 1; } };

using PluginFactory  = mmbkpp::app::object_factory<IPlugin>;
using ServiceFactory = mmbkpp::app::object_factory<IService>;

} // namespace

TEST_CASE("object_registrar - 构造即向工厂注册", "[object_registrar]")
{
    mmbkpp::app::object_registrar<IPlugin, PluginA> reg("plugin_a");

    auto obj = PluginFactory::instance().create("plugin_a");
    REQUIRE(obj != nullptr);
    REQUIRE(obj->id() == 1);
}

TEST_CASE("object_registrar - 多个 registrar 分别注册不同派生类型", "[object_registrar]")
{
    mmbkpp::app::object_registrar<IPlugin, PluginA> reg_a("reg_plugin_a");
    mmbkpp::app::object_registrar<IPlugin, PluginB> reg_b("reg_plugin_b");

    auto a = PluginFactory::instance().create("reg_plugin_a");
    auto b = PluginFactory::instance().create("reg_plugin_b");
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(a->id() == 1);
    REQUIRE(b->id() == 2);
}

TEST_CASE("object_registrar - 注册不同 base 类型的服务", "[object_registrar]")
{
    mmbkpp::app::object_registrar<IService, ServiceV1> reg("service_v1");

    auto svc = ServiceFactory::instance().create("service_v1");
    REQUIRE(svc != nullptr);
    REQUIRE(svc->version() == 1);
}

// ============================================================================
// R22: registrar constructed while the factory is creating an object
// ============================================================================

namespace {

struct IR22Host
{
    virtual ~IR22Host() = default;
    virtual int id() const = 0;
};

struct R22Sub : IR22Host
{
    int id() const override { return 7; }
};

// Its registrar member registers another type while this object is being
// constructed inside object_factory::create().
struct R22Host : IR22Host
{
    mmbkpp::app::object_registrar<IR22Host, R22Sub> sub_reg{"r22_sub"};
    int id() const override { return 8; }
};

using R22HostFactory = mmbkpp::app::object_factory<IR22Host>;

} // namespace

TEST_CASE("object_registrar - R22: registrar constructed inside an object constructor completes", "[object_registrar]")
{
    mmbkpp::app::object_registrar<IR22Host, R22Host> host_reg("r22_host");

    auto host = R22HostFactory::instance().create("r22_host");
    REQUIRE(host != nullptr);
    REQUIRE(host->id() == 8);

    // the nested registration performed inside R22Host's constructor took effect
    auto sub = R22HostFactory::instance().create("r22_sub");
    REQUIRE(sub != nullptr);
    REQUIRE(sub->id() == 7);
}
