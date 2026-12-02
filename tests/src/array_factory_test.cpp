#include "phpx_test.h"
#include "phpx_std.h"

using namespace php;

TEST(array_factory, empty_values_separate_without_changing_default_construction) {
    Array empty = Array::emptyValue();
    Array copy = empty;
    EXPECT_EQ(empty.array(), &zend_empty_array);
    EXPECT_EQ(copy.array(), &zend_empty_array);
    empty.append(7);
    EXPECT_EQ(empty.count(), 1);
    EXPECT_EQ(empty.get(0).toInt(), 7);
    EXPECT_EQ(copy.array(), &zend_empty_array);
    copy.set(2, 9);
    EXPECT_EQ(copy.count(), 1);
    EXPECT_EQ(empty.count(), 1);
    EXPECT_EQ(Array::emptyValue().array(), &zend_empty_array);
    Array mutable_default;
    EXPECT_NE(mutable_default.array(), &zend_empty_array);
    zval value;
    ZVAL_LONG(&value, 3);
    ASSERT_NE(zend_hash_next_index_insert(mutable_default.array(), &value), nullptr);
    EXPECT_EQ(mutable_default.get(0).toInt(), 3);
}

TEST(array_factory, adopts_one_owned_reference_and_retains_cow) {
    zend_array *table = zend_new_array(2);
    zval value;
    ZVAL_LONG(&value, 7);
    ASSERT_NE(zend_hash_next_index_insert(table, &value), nullptr);
    Array array = Array::adoptArray(table);
    EXPECT_EQ(array.array(), table);
    EXPECT_EQ(GC_REFCOUNT(table), 1u);
    Array copy = array;
    array.append(9);
    EXPECT_EQ(copy.count(), 1);
    EXPECT_EQ(array.count(), 2);
    EXPECT_EQ(copy.get(0).toInt(), 7);
}

TEST(array_factory, fill_references_retain_the_dereferenced_payload_once_per_element) {
    Variant value = String("refcounted payload");
    Variant reference(&value);
    auto *string = Z_STR_P(value.unwrap_ptr());
    const auto refs = GC_REFCOUNT(string);
    {
        Array filled = fn::array_fill(0, 64, reference);
        EXPECT_EQ(GC_REFCOUNT(string), refs + 64);
        EXPECT_FALSE(filled.get(0).isReference());
        EXPECT_TRUE(filled.get(0).equals(value, true));
        filled.set(0, false);
        EXPECT_EQ(GC_REFCOUNT(string), refs + 63);
    }
    EXPECT_EQ(GC_REFCOUNT(string), refs);
    auto zero = fn::array_fill(0, 0, reference);
    EXPECT_EQ(zero.array(), &zend_empty_array);
    zero.append(1);
    EXPECT_EQ(zero.get(0).toInt(), 1);
    EXPECT_EQ(GC_REFCOUNT(string), refs);
}

TEST(array_factory, capacity_hint_is_lazy_bounded_and_does_not_add_elements) {
    const Int sizes[] = {-1, 0, 8, (Int{1} << 20) + 1, ZEND_LONG_MAX};
    for (Int size : sizes) {
        auto array = Array::withCapacityHint(size);
        EXPECT_EQ(array.array(), &zend_empty_array);
    }
    auto large = Array::withCapacityHint(1L << 20);
    EXPECT_EQ(large.count(), 0u);
    EXPECT_EQ(large.array()->nTableSize, 1u << 20);
    EXPECT_TRUE(HT_FLAGS(large.array()) & HASH_FLAG_UNINITIALIZED);
}

TEST(array_factory, predicted_capacity_removes_packed_growth_and_preserves_cow) {
    auto predicted = Array::withCapacityHint(1024);
    auto ordinary = Array::emptyValue();
    unsigned predicted_growth = 0, ordinary_growth = 0;
    for (Int i = 0; i < 1024; ++i) {
        auto predicted_size = predicted.array()->nTableSize;
        auto ordinary_size = ordinary.array()->nTableSize;
        predicted.appendValue(i);
        ordinary.appendValue(i);
        predicted_growth += predicted.array()->nTableSize != predicted_size;
        ordinary_growth += ordinary.array()->nTableSize != ordinary_size;
    }
    EXPECT_EQ(predicted_growth, 0u);
    EXPECT_EQ(ordinary_growth, 7u);
    EXPECT_TRUE(predicted.equals(ordinary, true));
    EXPECT_TRUE(HT_IS_PACKED(predicted.array()));
    auto copy = predicted;
    predicted.setValue(0, -1);
    EXPECT_EQ(copy.get(0).toInt(), 0);
    EXPECT_EQ(predicted.get(0).toInt(), -1);
}

TEST(array_factory, capacity_does_not_force_packed_keys_or_change_append_index) {
    auto array = Array::withCapacityHint(32);
    array.setValue("name", 7);
    array.appendValue(9);
    EXPECT_FALSE(HT_IS_PACKED(array.array()));
    EXPECT_EQ(array.count(), 2u);
    EXPECT_EQ(array.get("name").toInt(), 7);
    EXPECT_EQ(array.get(0).toInt(), 9);
    EXPECT_EQ(array.array()->nTableSize, 32u);
}
