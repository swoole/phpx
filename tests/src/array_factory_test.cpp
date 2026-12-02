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
