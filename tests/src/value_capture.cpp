#include "phpx_test.h"
#include "typephp_value_capture.h"

using namespace php;
using php::detail::ValueCapture;

static_assert(std::is_aggregate_v<ValueCapture>);
static_assert(!std::is_copy_constructible_v<ValueCapture>);
static_assert(sizeof(ValueCapture) == sizeof(Variant));

TEST(value_capture, snapshots_all_payloads_without_changing_owners) {
    std::vector<Variant> values;
    values.emplace_back(nullptr);
    values.emplace_back(false);
    values.emplace_back(true);
    values.emplace_back(17);
    values.emplace_back(2.5);
    values.emplace_back(String("dynamic text"));
    values.emplace_back(Array{1, 2});
    values.emplace_back(eval("return (object)['id'=>3];"));
    values.emplace_back(eval("return fopen('php://memory','r+');"));
    for (const auto &source : values) {
        const int count = source.getRefCount();
        {
            ValueCapture capture{{Variant(source)}};
            EXPECT_EQ(capture.get().type(), source.type());
            EXPECT_TRUE(capture.get() == source);
            if (Z_REFCOUNTED_P(source.const_ptr())) {
                EXPECT_EQ(source.getRefCount(), count + 1);
            }
        }
        EXPECT_EQ(source.getRefCount(), count);
    }
}

TEST(value_capture, captures_reference_values_and_preserves_explicit_prvalue_references) {
    Variant source("before");
    auto reference = source.toReference();
    ValueCapture plain{{Variant(source)}};
    ValueCapture explicit_ref{{Variant(reference.const_ptr(), Ctor::CopyRef)}};
    source = "after";
    EXPECT_FALSE(plain.get().isReference());
    EXPECT_EQ(plain.get().toStdString(), "before");
    EXPECT_TRUE(explicit_ref.get().isReference());
    EXPECT_EQ(explicit_ref.get().toStdString(), "after");
}

TEST(value_capture, prvalue_indirect_elision_retains_existing_view_contract) {
    Variant source("borrowed");
    const auto count = source.getRefCount();
    {
        ValueCapture capture{{Variant(source.ptr(), Ctor::Indirect)}};
        ASSERT_TRUE(capture.get().isIndirect());
        EXPECT_EQ(capture.get().direct_ptr(), source.ptr());
        EXPECT_EQ(source.getRefCount(), count);
    }
    EXPECT_EQ(source.toStdString(), "borrowed");
    EXPECT_EQ(source.getRefCount(), count);
}

TEST(value_capture, snapshot_survives_source_replacement_and_destroys_object_once) {
    Variant source = eval("return new class {public static int $calls=0; public function __destruct(){++self::$calls;}};");
    auto *ce = source.ce();
    {
        ValueCapture capture{{Variant(source)}};
        source = 1;
        EXPECT_EQ(getStaticProperty(ce, "calls").toInt(), 0);
        EXPECT_TRUE(capture.get().isObject());
    }
    EXPECT_EQ(getStaticProperty(ce, "calls").toInt(), 1);
}

TEST(value_capture, exceptional_arithmetic_releases_captured_prvalue_once) {
    Variant object = eval("return new class {public static int $calls=0; public function __destruct(){++self::$calls;}};");
    auto *ce = object.ce();
    try_call([&]() {
        auto result = ValueCapture{{Variant(std::move(object))}}.get() + 1L;
        (void) result;
    }, "Unsupported operand types");
    EXPECT_TRUE(Z_ISUNDEF_P(object.ptr()));
    EXPECT_EQ(getStaticProperty(ce, "calls").toInt(), 1);
}

TEST(value_capture, nested_arithmetic_keeps_dynamic_coercion_and_overflow) {
    for (const Variant &source : {Variant(3), Variant(2.5), Variant("2.5"), Variant(true), Variant(nullptr), Variant(ZEND_LONG_MAX)}) {
        Variant expected = (Variant(source) * 3L) + 1L;
        Variant actual = ValueCapture{{Variant(ValueCapture{{Variant(source)}}.get() * 3L)}}.get() + 1L;
        EXPECT_EQ(actual.type(), expected.type());
        EXPECT_TRUE(actual == expected);
    }
}

TEST(value_capture, captured_array_and_resource_ownership_transfers_to_append) {
    Array destination;
    Variant source = Array{17};
    {
        ValueCapture capture{{Variant(source)}};
        destination.appendValue(capture.get());
        source = 1;
        EXPECT_TRUE(destination.get(0) == Array{17});
    }
    EXPECT_TRUE(destination.get(0) == Array{17});
    {
        ValueCapture capture{{eval("return fopen('php://memory','r+');")}};
        destination.appendValue(capture.get());
    }
    EXPECT_TRUE(destination.get(1).isResource());
}
