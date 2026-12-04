#include "phpx_test.h"
#include "std/pack.h"
#include <cmath>
#include <limits>

using namespace php;

TEST(binary_result, collision_chains_keys_and_values_survive_release) {
    String first("a-long"), second("q-long"), textKey("text"), payload("a\0b", 3);
    binary::Result builder(3, true);
    EXPECT_EQ((zend_string_hash_val(first.str()) & 15), (zend_string_hash_val(second.str()) & 15));
    binary::putUnique(builder.table(), first.str(), Int{65});
    binary::putUnique(builder.table(), second.str(), Float{1.25});
    binary::putUnique(builder.table(), textKey.str(), payload);
    EXPECT_FALSE(HT_FLAGS(builder.table()) & HASH_FLAG_STATIC_KEYS);
    auto value = builder.release();
    Array result(value);
    EXPECT_EQ(result.count(), 3U);
    EXPECT_EQ(result.get(first).toInt(), 65);
    EXPECT_EQ(result.get(second).toFloat(), 1.25);
    EXPECT_TRUE(result.get(textKey).toString().equals(payload));
    EXPECT_TRUE(payload.equals(String("a\0b", 3)));
    result.append(Variant("next"));
    EXPECT_TRUE(result.get(0).toString().equals("next"));
    EXPECT_EQ(Array(value).count(), 3U);
}

TEST(binary_result, partial_results_release_payloads_during_unwinding) {
    String key("payload"), payload("owned input");
    const auto refs = GC_REFCOUNT(payload.str());
    try {
        binary::Result builder(2, true);
        binary::putUnique(builder.table(), key.str(), payload);
        EXPECT_EQ(GC_REFCOUNT(payload.str()), refs + 1);
        throw 42;
    } catch (int value) { EXPECT_EQ(value, 42); }
    EXPECT_EQ(GC_REFCOUNT(payload.str()), refs);
    EXPECT_TRUE(payload.equals("owned input"));
}

TEST(binary_result, boxed_numeric_arithmetic_matches_zend) {
    const Variant operands[] = {
        Variant(Int{0}), Variant(Int{-1}), Variant(ZEND_LONG_MIN), Variant(ZEND_LONG_MAX),
        Variant(0.0), Variant(-0.0), Variant(1.25), Variant(-2.5),
        Variant(std::numeric_limits<double>::max()), Variant(std::numeric_limits<double>::infinity()),
        Variant(-std::numeric_limits<double>::infinity()), Variant(std::numeric_limits<double>::quiet_NaN())
    };
    const binary_op_type operations[] = {add_function, sub_function, mul_function};
    for (const auto &left : operands) {
        for (const auto &right : operands) {
            for (int operation = 0; operation < 3; ++operation) {
                zval expected;
                ZVAL_UNDEF(&expected);
                zval leftValue, rightValue;
                ZVAL_COPY_VALUE(&leftValue, left.unwrap_ptr());
                ZVAL_COPY_VALUE(&rightValue, right.unwrap_ptr());
                ASSERT_EQ(operations[operation](&expected, &leftValue, &rightValue), SUCCESS);
                auto actual = operation == 0 ? left + right : (operation == 1 ? left - right : left * right);
                ASSERT_EQ(actual.type(), Z_TYPE(expected));
                if (Z_TYPE(expected) == IS_LONG) { EXPECT_EQ(actual.toInt(), Z_LVAL(expected)); }
                else {
                    const double value = actual.toFloat();
                    if (std::isnan(Z_DVAL(expected))) { EXPECT_TRUE(std::isnan(value)); }
                    else { EXPECT_EQ(value, Z_DVAL(expected)); EXPECT_EQ(std::signbit(value), std::signbit(Z_DVAL(expected))); }
                }
                EXPECT_EQ(EG(exception), nullptr);
            }
        }
    }
    Variant source(1.25), right(2.5);
    Variant borrowed(source.ptr(), Ctor::Indirect);
    EXPECT_EQ((borrowed + right).toFloat(), 3.75);
    EXPECT_EQ((borrowed - right).toFloat(), -1.25);
    EXPECT_EQ((borrowed * right).toFloat(), 3.125);
    EXPECT_EQ(source.toFloat(), 1.25);
}
