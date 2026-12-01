#include "phpx_test.h"
#include "phpx_helper.h"

using namespace php;

TEST(hotpath_values, packed_list_preserves_values_references_and_cow) {
    Variant source = 7;
    Reference reference = source.toReference();
    Array nested(ArrayList{11, 13});
    Array values(ArrayList{1, 1.5, String("a\0b", 3), true, nullptr, nested,
        Variant(reference.const_ptr(), Ctor::CopyRef)});
    ASSERT_TRUE(HT_IS_PACKED(Z_ARRVAL_P(values.unwrap_ptr())));
    ASSERT_EQ(values.count(), 7U);
    EXPECT_EQ(values.get(0UL).toInt(), 1);
    EXPECT_DOUBLE_EQ(values.get(1UL).toFloat(), 1.5);
    EXPECT_EQ(values.get(2UL).toStdString(), std::string("a\0b", 3));
    EXPECT_TRUE(values.get(3UL).toBool());
    EXPECT_TRUE(values.get(4UL).isNull());
    EXPECT_TRUE(values.get(6UL).isReference());
    Array copy(values);
    copy.set(0UL, 9);
    EXPECT_EQ(values.get(0UL).toInt(), 1);
    EXPECT_EQ(copy.get(0UL).toInt(), 9);
    reference = 17;
    EXPECT_EQ(values.get(6UL).toInt(), 17);
    EXPECT_EQ(copy.get(6UL).toInt(), 17);
    Array child(values.get(5UL));
    child.set(0UL, 99);
    EXPECT_EQ(nested.get(0UL).toInt(), 11);
    EXPECT_EQ(Array(values.get(5UL)).get(0UL).toInt(), 11);
}

TEST(hotpath_values, packed_list_assignment_resets_keys_and_has_capacity) {
    Array values;
    values.set(String("old"), 42);
    Array old(values);
    values = ArrayList{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    ASSERT_TRUE(HT_IS_PACKED(Z_ARRVAL_P(values.unwrap_ptr())));
    ASSERT_EQ(values.count(), 17U);
    EXPECT_EQ(values.get(16UL).toInt(), 16);
    EXPECT_FALSE(values.exists(String("old")));
    EXPECT_EQ(old.get(String("old")).toInt(), 42);
    values.append(99);
    EXPECT_EQ(values.get(17UL).toInt(), 99);
    values = ArrayList{};
    EXPECT_EQ(values.count(), 0U);
    values.append(8);
    EXPECT_EQ(values.get(0UL).toInt(), 8);
}

TEST(hotpath_values, borrowed_string_concat_owns_result_and_preserves_inputs) {
    String left("a\0b", 3), separator(":"), right("tail"), empty;
    const auto references = GC_REFCOUNT(left.str());
    String result = concatStrings({&left, &separator, &right});
    EXPECT_EQ(result.toStdString(), std::string("a\0b:tail", 8));
    EXPECT_EQ(GC_REFCOUNT(left.str()), references);
    left.append("!");
    EXPECT_EQ(result.toStdString(), std::string("a\0b:tail", 8));
    result.append("!");
    EXPECT_EQ(right.toStdString(), "tail");
    EXPECT_EQ(concatStrings({}).length(), 0U);
    EXPECT_EQ(concatStrings({&empty, &empty, &empty}).length(), 0U);
    EXPECT_EQ(concatStrings({&left}).toStdString(), left.toStdString());
}

TEST(hotpath_values, literal_identity_keeps_types_and_unwraps_reference_views) {
    EXPECT_TRUE(sameInteger(Variant(7), 7));
    EXPECT_TRUE(sameInteger(Variant(ZEND_LONG_MIN), ZEND_LONG_MIN));
    EXPECT_FALSE(sameInteger(Variant(7.0), 7));
    EXPECT_FALSE(sameInteger(Variant("7"), 7));
    EXPECT_FALSE(sameInteger(Variant(true), 1));
    EXPECT_FALSE(sameInteger(Variant(nullptr), 0));
    Variant source = 7;
    Reference reference = source.toReference();
    Variant view(reference.const_ptr(), Ctor::CopyRef);
    EXPECT_TRUE(sameInteger(view, 7));
    reference = 8;
    EXPECT_FALSE(sameInteger(view, 7));
    Array array(ArrayList{7});
    EXPECT_TRUE(sameInteger(array.item(0UL), 7));
    String expected("a\0b", 3);
    EXPECT_TRUE(sameString(String("a\0b", 3), expected));
    EXPECT_TRUE(sameString(Variant("a\0b", 3), expected));
    EXPECT_FALSE(sameString(Variant("a"), expected));
    EXPECT_FALSE(sameString(Variant("a\0c", 3), expected));
    EXPECT_FALSE(sameString(Variant(7), String("7")));
    EXPECT_FALSE(sameString(Variant("1"), String("01")));
    Variant text = expected;
    Reference textReference = text.toReference();
    Variant textView(textReference.const_ptr(), Ctor::CopyRef);
    EXPECT_TRUE(sameString(textView, expected));
}

TEST(hotpath_values, list_assignment_captures_borrowed_old_buckets) {
    Array values(ArrayList{101, 203, 307});
    values = ArrayList{values.item(2UL), values.item(0UL), values.item(1UL)};
    EXPECT_EQ(values.get(0UL).toInt(), 307);
    EXPECT_EQ(values.get(1UL).toInt(), 101);
    EXPECT_EQ(values.get(2UL).toInt(), 203);
}
