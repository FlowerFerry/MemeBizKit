#include <catch2/catch.hpp>
#include <mmbkpp/app/object_factory.hpp>

#include <atomic>

namespace {

// 每组 TEST_CASE 使用独立的 base 类型，隔离各自的工厂单例状态
struct IShape   { virtual ~IShape()   = default; virtual int  type()  const = 0; };
struct IVehicle { virtual ~IVehicle() = default; virtual int  speed() const = 0; };
struct IAnimal  { virtual ~IAnimal()  = default; virtual int  legs()  const = 0; };

struct Circle : IShape   { int type()  const override { return 1; } };
struct Square : IShape   { int type()  const override { return 2; } };
struct Car    : IVehicle { int speed() const override { return 100; } };
struct Bike   : IVehicle { int speed() const override { return 20;  } };
struct Dog    : IAnimal  { int legs()  const override { return 4;   } };

using ShapeFactory   = mmbkpp::app::object_factory<IShape>;
using VehicleFactory = mmbkpp::app::object_factory<IVehicle>;
using AnimalFactory  = mmbkpp::app::object_factory<IAnimal>;

} // namespace

TEST_CASE("object_factory - 未知 key 返回 nullptr", "[object_factory]")
{
    auto result = ShapeFactory::instance().create("nonexistent_key");
    REQUIRE(result == nullptr);
}

TEST_CASE("object_factory - 注册后创建返回正确派生类型", "[object_factory]")
{
    ShapeFactory::instance().regi(
        "circle",
        [](void*) -> IShape* { return new Circle(); },
        [](IShape* p, void*)  { delete static_cast<Circle*>(p); });

    auto c = ShapeFactory::instance().create("circle");
    REQUIRE(c != nullptr);
    REQUIRE(c->type() == 1);
}

TEST_CASE("object_factory - 重复注册被静默忽略", "[object_factory]")
{
    // 先注册 Square
    ShapeFactory::instance().regi(
        "square",
        [](void*) -> IShape* { return new Square(); },
        [](IShape* p, void*)  { delete static_cast<Square*>(p); });

    // 再次注册 square，使用不同 creator（如果被接受则会返回 Circle）
    ShapeFactory::instance().regi(
        "square",
        [](void*) -> IShape* { return new Circle(); },
        [](IShape* p, void*)  { delete static_cast<Circle*>(p); });

    auto s = ShapeFactory::instance().create("square");
    REQUIRE(s != nullptr);
    REQUIRE(s->type() == 2); // 仍是 Square，说明第二次注册被忽略
}

TEST_CASE("object_factory - 注销后 create 返回 nullptr", "[object_factory]")
{
    VehicleFactory::instance().regi(
        "car",
        [](void*) -> IVehicle* { return new Car(); },
        [](IVehicle* p, void*)  { delete static_cast<Car*>(p); });

    auto before = VehicleFactory::instance().create("car");
    REQUIRE(before != nullptr);

    VehicleFactory::instance().unregi("car");

    auto after = VehicleFactory::instance().create("car");
    REQUIRE(after == nullptr);
}

TEST_CASE("object_factory - null creator 或 null destroyer 被拒绝", "[object_factory]")
{
    VehicleFactory::instance().regi(
        "bike_null_creator",
        nullptr,
        [](IVehicle* p, void*) { delete static_cast<Bike*>(p); });
    REQUIRE(VehicleFactory::instance().create("bike_null_creator") == nullptr);

    VehicleFactory::instance().regi(
        "bike_null_destroyer",
        [](void*) -> IVehicle* { return new Bike(); },
        nullptr);
    REQUIRE(VehicleFactory::instance().create("bike_null_destroyer") == nullptr);
}

TEST_CASE("object_factory - shared_ptr 释放时 destroyer 被调用", "[object_factory]")
{
    static std::atomic<int> destroy_count{0};

    AnimalFactory::instance().regi(
        "dog",
        [](void*) -> IAnimal* { return new Dog(); },
        [](IAnimal* p, void*) {
            ++destroy_count;
            delete static_cast<Dog*>(p);
        });

    {
        auto obj = AnimalFactory::instance().create("dog");
        REQUIRE(obj != nullptr);
        REQUIRE(destroy_count.load() == 0);
    } // shared_ptr 析构，触发 destroyer

    REQUIRE(destroy_count.load() == 1);
}

TEST_CASE("object_factory - instance() 始终返回同一个单例", "[object_factory]")
{
    auto& a = ShapeFactory::instance();
    auto& b = ShapeFactory::instance();
    REQUIRE(&a == &b);
}

TEST_CASE("object_factory - 多个 key 各自产生对应类型", "[object_factory]")
{
    VehicleFactory::instance().regi(
        "multi_car",
        [](void*) -> IVehicle* { return new Car();  },
        [](IVehicle* p, void*)  { delete static_cast<Car*>(p);  });
    VehicleFactory::instance().regi(
        "multi_bike",
        [](void*) -> IVehicle* { return new Bike(); },
        [](IVehicle* p, void*)  { delete static_cast<Bike*>(p); });

    auto car  = VehicleFactory::instance().create("multi_car");
    auto bike = VehicleFactory::instance().create("multi_bike");
    REQUIRE(car  != nullptr);
    REQUIRE(bike != nullptr);
    REQUIRE(car->speed()  == 100);
    REQUIRE(bike->speed() == 20);
}

// ============================================================================
// R22: object_factory must not hold its mutex while the user creator runs
// ============================================================================

namespace {

struct IR22Nested
{
    virtual ~IR22Nested() = default;
    virtual int value() const = 0;
};

struct R22Leaf : IR22Nested
{
    int value() const override { return 1; }
};

using R22NestedFactory = mmbkpp::app::object_factory<IR22Nested>;

// Constructor creates another registered object through the same factory.
struct R22Composite : IR22Nested
{
    std::shared_ptr<IR22Nested> inner;

    R22Composite()
    {
        inner = R22NestedFactory::instance().create("r22_nested_leaf");
    }

    int value() const override { return inner ? 10 + inner->value() : -1; }
};

struct IR22Lifecycle
{
    virtual ~IR22Lifecycle() = default;
    virtual int tag() const = 0;
};

struct R22Tagged : IR22Lifecycle
{
    explicit R22Tagged(int _tag) : tag_(_tag) {}
    int tag() const override { return tag_; }
    int tag_;
};

using R22LifecycleFactory = mmbkpp::app::object_factory<IR22Lifecycle>;

} // namespace

TEST_CASE("object_factory - R22: nested create inside constructor completes", "[object_factory]")
{
    static std::atomic<int> leaf_destroyed{0};
    static std::atomic<int> composite_destroyed{0};

    R22NestedFactory::instance().regi(
        "r22_nested_leaf",
        [](void*) -> IR22Nested* { return new R22Leaf(); },
        [](IR22Nested* p, void*) { ++leaf_destroyed; delete static_cast<R22Leaf*>(p); });
    R22NestedFactory::instance().regi(
        "r22_nested_composite",
        [](void*) -> IR22Nested* { return new R22Composite(); },
        [](IR22Nested* p, void*) { ++composite_destroyed; delete static_cast<R22Composite*>(p); });

    auto obj = R22NestedFactory::instance().create("r22_nested_composite");
    REQUIRE(obj != nullptr);
    REQUIRE(obj->value() == 11); // 10 + the inner leaf's 1: the nested create returned an object

    obj.reset();
    REQUIRE(composite_destroyed.load() == 1);
    REQUIRE(leaf_destroyed.load() == 1);
}

TEST_CASE("object_factory - R22: duplicate registration, user_data and destroyer semantics unchanged", "[object_factory]")
{
    static std::atomic<int> destroyed{0};
    static std::atomic<int> destroyer_saw_token{0};
    int token = 42;

    // create() passes the registered user_data to the creator ...
    R22LifecycleFactory::instance().regi(
        "r22_lifecycle",
        [](void* u) -> IR22Lifecycle* { return new R22Tagged(*static_cast<int*>(u)); },
        [](IR22Lifecycle* p, void* u) {
            if (*static_cast<int*>(u) == 42)
                ++destroyer_saw_token;
            ++destroyed;
            delete static_cast<R22Tagged*>(p);
        },
        &token);

    // ... a second registration for the same key is still ignored ...
    R22LifecycleFactory::instance().regi(
        "r22_lifecycle",
        [](void*) -> IR22Lifecycle* { return new R22Tagged(99); },
        [](IR22Lifecycle* p, void*) { delete static_cast<R22Tagged*>(p); });

    auto first = R22LifecycleFactory::instance().create("r22_lifecycle");
    REQUIRE(first != nullptr);
    REQUIRE(first->tag() == 42);

    // ... and an object created before unregi is still destroyed by the
    // destroyer together with the original user_data.
    R22LifecycleFactory::instance().unregi("r22_lifecycle");
    REQUIRE(R22LifecycleFactory::instance().create("r22_lifecycle") == nullptr);

    first.reset();
    REQUIRE(destroyed.load() == 1);
    REQUIRE(destroyer_saw_token.load() == 1);
}
