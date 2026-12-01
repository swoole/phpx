#include "phpx_test.h"

using namespace php;

TEST(array_hotpaths, integer_stores_preserve_keys_cow_and_shared_references) {
    Array values(ArrayList{1, 2});
    Array old(values);
    values.assignInteger(-2L, 9);
    values.assignInteger(String("01"), 11);
    values.assignInteger(String("2"), 13);
    values.append(17);
    EXPECT_EQ(old.count(), 2U);
    EXPECT_EQ(values.get(-2L).toInt(), 9);
    EXPECT_EQ(values.get(String("01")).toInt(), 11);
    EXPECT_EQ(values.get(2UL).toInt(), 13);
    EXPECT_EQ(values.get(3UL).toInt(), 17);
    String binary("a\0b", 3);
    values.assignInteger(binary, 19);
    EXPECT_EQ(values.get(binary).toInt(), 19);
    Variant source(23);
    Reference reference = source.toReference();
    values.set(String("ref"), reference);
    Array copy(values);
    copy.assignInteger(String("ref"), 29);
    EXPECT_EQ(reference.toInt(), 29);
    EXPECT_EQ(values.get(String("ref")).toInt(), 29);
    copy.assignInteger(0L, ZEND_LONG_MIN);
    EXPECT_EQ(copy.get(0UL).toInt(), ZEND_LONG_MIN);
    EXPECT_EQ(values.get(0UL).toInt(), 1);
}

TEST(array_hotpaths, integer_stores_validate_typed_property_references) {
    eval(R"PHP(
        class PhpxArrayIntegerTypes {
            public int $number = 3;
            public float $amount = 1.5;
            public array $items = ['keep'];
        }
        $GLOBALS['phpx_array_integer_holder'] = new PhpxArrayIntegerTypes;
        $holder = $GLOBALS['phpx_array_integer_holder'];
        $GLOBALS['phpx_array_integer_refs'] = [&$holder->number, &$holder->amount, &$holder->items];
    )PHP");
    Array values(global("phpx_array_integer_refs"));
    values.assignInteger(0L, 31);
    values.assignInteger(1L, 37);
    EXPECT_EQ(values.get(0UL).toInt(), 31);
    EXPECT_TRUE(values.get(1UL).isFloat());
    EXPECT_DOUBLE_EQ(values.get(1UL).toFloat(), 37.0);
    bool thrown = false;
    try {
        values.assignInteger(2L, 41);
    } catch (zend_object *) {
        thrown = true;
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("TypeError"));
    }
    EXPECT_TRUE(thrown);
    EXPECT_EQ(Array(values.get(2UL)).get(0UL).toStdString(), "keep");
    EXPECT_EQ(Array(global("phpx_array_integer_refs")).get(0UL).toInt(), 31);
}

TEST(array_hotpaths, integer_store_installs_value_before_destructor_reentry) {
    eval(R"PHP(
        class PhpxArrayStoreDestructor {
            public function __destruct() {
                $GLOBALS['phpx_array_store_seen'] = $GLOBALS['phpx_array_store_root']['slot'];
                $GLOBALS['phpx_array_store_root'] = ['after' => 43];
            }
        }
        $GLOBALS['phpx_array_store_root'] = ['slot' => new PhpxArrayStoreDestructor];
    )PHP");
    Array values(global("phpx_array_store_root").direct_ptr(), Ctor::Indirect);
    values.assignInteger(String("slot"), 47);
    EXPECT_EQ(global("phpx_array_store_seen").toInt(), 47);
    EXPECT_EQ(values.get(String("after")).toInt(), 43);
}

TEST(array_hotpaths, integer_store_propagates_destructor_exception_after_assignment) {
    eval(R"PHP(
        class PhpxArrayStoreThrowingDestructor {
            public function __destruct() { throw new RuntimeException('store destructor'); }
        }
        $GLOBALS['phpx_array_store_throw'] = [new PhpxArrayStoreThrowingDestructor];
    )PHP");
    Array values(global("phpx_array_store_throw").direct_ptr(), Ctor::Indirect);
    bool thrown = false;
    try {
        values.assignInteger(0L, 53);
    } catch (zend_object *) {
        thrown = true;
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("RuntimeException"));
    }
    EXPECT_TRUE(thrown);
    EXPECT_EQ(values.get(0UL).toInt(), 53);
}

TEST(array_hotpaths, presence_captures_values_without_retaining_reference_views) {
    Array values(ArrayList{0, false, nullptr, String(""), Array(ArrayList{59})});
    Variant captured("old");
    EXPECT_TRUE(values.issetValue(0L, captured));
    EXPECT_EQ(captured.toInt(), 0);
    EXPECT_TRUE(values.issetValue(1L));
    EXPECT_FALSE(values.issetValue(2L, captured));
    EXPECT_TRUE(captured.isNull());
    EXPECT_FALSE(values.issetValue(-1L, captured));
    EXPECT_TRUE(captured.isNull());
    EXPECT_TRUE(values.issetValue(String("0")));
    EXPECT_FALSE(values.issetValue(String("00")));
    EXPECT_TRUE(values.issetValue(3L, captured));
    EXPECT_EQ(captured.toStdString(), "");
    EXPECT_TRUE(values.issetValue(4L, captured));
    values.assignInteger(4L, 61);
    EXPECT_EQ(Array(captured).get(0UL).toInt(), 59);
    Variant source = String("a\0b", 3);
    Reference reference = source.toReference();
    String key("a\0key", 5);
    values.set(key, reference);
    EXPECT_TRUE(values.issetValue(key, captured));
    reference = "changed";
    EXPECT_FALSE(captured.isReference());
    EXPECT_EQ(captured.toStdString(), std::string("a\0b", 3));
}

TEST(array_hotpaths, presence_keeps_snapshot_when_releasing_old_result_mutates_source) {
    eval(R"PHP(
        class PhpxArrayPresenceDestructor {
            public function __destruct() { $GLOBALS['phpx_array_presence_source'] = []; }
        }
        $GLOBALS['phpx_array_presence_source'] = ['word' => str_repeat('keep', 32)];
    )PHP");
    Array values(global("phpx_array_presence_source").direct_ptr(), Ctor::Indirect);
    Variant captured = newObject("PhpxArrayPresenceDestructor");
    EXPECT_TRUE(values.issetValue(String("word"), captured));
    std::string expected;
    for (int i = 0; i < 32; ++i) { expected += "keep"; }
    EXPECT_EQ(captured.toStdString(), expected);
    EXPECT_EQ(values.count(), 0U);
}
