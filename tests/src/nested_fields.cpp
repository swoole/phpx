#include "phpx_test.h"
#include "typephp_helper.h"

using namespace php;

TEST(nested_fields, array_reads_detach_references_before_replacing_the_root) {
    Variant original("original");
    auto ref = original.toReference();
    Array inner;
    inner.set(String("01"), ref);
    Variant root(Array(ArrayList{inner}));
    typephp_assign_field(root, typephp_copy_nested_dim(String("01"), root, Int(0)));
    ref = Variant("changed");
    EXPECT_STREQ(root.toCString(), "original");
    typephp_assign_field(ref, Variant("assigned"));
    EXPECT_STREQ(original.toCString(), "assigned");
}

TEST(nested_fields, a_getter_can_remove_its_only_owning_array_entry) {
    eval(R"PHP(
        class PhpxNestedGetter {
            public function __get($name) {
                unset($GLOBALS['phpx_nested_rows'][0]);
                return 'once';
            }
        }
        $GLOBALS['phpx_nested_rows'] = [new PhpxNestedGetter];
    )PHP");
    Variant rows(global("phpx_nested_rows").direct_ptr(), Ctor::Indirect);
    PropertyCacheSlot cache;
    auto result = typephp_copy_nested_property(String("name"), nullptr, cache, rows, Int(0));
    EXPECT_STREQ(result.toCString(), "once");
    EXPECT_EQ(zend_hash_num_elements(rows.array()), 0U);
}

TEST(nested_fields, dynamic_offsets_are_checked_against_both_names) {
    eval(R"PHP(
        $GLOBALS['phpx_nested_a'] = (object) ['child' => (object) ['name' => 'a', 'other' => 'wrong']];
        $GLOBALS['phpx_nested_b'] = (object) ['other' => 1, 'child' => (object) ['other' => 'wrong', 'name' => 'b']];
    )PHP");
    PropertyCacheSlot outer, inner;
    String name("name"), child("child");
    auto read = [&](const Variant &row) {
        return typephp_copy_nested_property(name, nullptr, inner, row, child, nullptr, outer);
    };
    EXPECT_STREQ(read(global("phpx_nested_a")).toCString(), "a");
    EXPECT_STREQ(read(global("phpx_nested_b")).toCString(), "b");
    EXPECT_STREQ(read(global("phpx_nested_a")).toCString(), "a");
}

TEST(nested_fields, property_presence_revalidates_offsets_and_preserves_null_and_false) {
    eval(R"PHP(
        $GLOBALS['phpx_presence_rows'] = [
            (object) ['name' => 'first', 'other' => 0],
            (object) ['other' => 'wrong', 'name' => false],
            (object) ['name' => null],
            (object) ['other' => 'wrong'],
        ];
    )PHP");
    Array rows(global("phpx_presence_rows"));
    PropertyCacheSlot issetCache, emptyCache, fetchCache;
    String name("name");
    Variant result;
    for (Int i : {0, 1, 2, 3, 0}) {
        EXPECT_EQ(typephp_has_nested_property(PROP_ISSET, name, nullptr, issetCache, rows, i), i < 2);
        EXPECT_EQ(typephp_has_nested_property(PROP_EMPTY, name, nullptr, emptyCache, rows, i), i == 0);
        EXPECT_EQ(typephp_fetch_nested_property(result, name, nullptr, fetchCache, rows, i), i < 2);
        if (i == 0) {
            EXPECT_EQ(result.toStdString(), "first");
        } else if (i == 1) {
            EXPECT_TRUE(result.isBool());
            EXPECT_FALSE(result.toBool());
        }
    }
}

TEST(nested_fields, presence_pins_the_receiver_through_magic_handlers) {
    eval(R"PHP(
        class PhpxPresenceReader {
            public function __isset($name) {
                unset($GLOBALS['phpx_presence_readers'][0]);
                return true;
            }
            public function __get($name) { return 'retained'; }
        }
        $GLOBALS['phpx_presence_readers'] = [new PhpxPresenceReader];
    )PHP");
    Variant rows(global("phpx_presence_readers").direct_ptr(), Ctor::Indirect);
    PropertyCacheSlot cache;
    Variant result;
    ASSERT_TRUE(typephp_fetch_nested_property(result, String("name"), nullptr, cache, rows, Int(0)));
    EXPECT_EQ(result.toStdString(), "retained");
    EXPECT_EQ(zend_hash_num_elements(rows.array()), 0U);
}

TEST(nested_fields, dimension_fetch_captures_the_value_before_replacing_its_owner) {
    eval(R"PHP(
        $GLOBALS['phpx_presence_record'] = (object) ['data' => ['01' => '0', 1 => 'one']];
    )PHP");
    Variant row(global("phpx_presence_record"));
    String data("data");
    PropertyCacheSlot cache;
    EXPECT_TRUE(typephp_has_nested_dim(PROP_ISSET, Variant("01"), row, data, nullptr, cache));
    EXPECT_FALSE(typephp_has_nested_dim(PROP_EMPTY, Variant("01"), row, data, nullptr, cache));
    EXPECT_TRUE(typephp_fetch_nested_dim(row, Variant("1"), row, data, nullptr, cache));
    EXPECT_EQ(row.toStdString(), "one");
}

TEST(nested_fields, integer_offsets_read_binary_string_bytes_and_preserve_arrays) {
    Array root(ArrayList{String(std::string("a\0\xff", 3)), Array(ArrayList{42})});
    EXPECT_EQ(typephp_copy_nested_dim(Int(0), root, Int(0)).toStdString(), "a");
    EXPECT_EQ(typephp_copy_nested_dim(Int(1), root, Int(0)).toStdString(), std::string("\0", 1));
    EXPECT_EQ(typephp_copy_nested_dim(Int(-1), root, Int(0)).toStdString(), std::string("\xff", 1));
    EXPECT_EQ(typephp_copy_nested_dim(Int(0), root, Int(1)).toInt(), 42);
}

TEST(nested_fields, ordered_fields_hold_values_without_retaining_aliases) {
    Variant original(7);
    auto ref = original.toReference();
    Array source;
    source.set(String("value"), ref);
    Variant target;
    typephp_snapshot_field(target, source, String("value"));
    ref = Variant(12);
    EXPECT_EQ(target.toInt(), 7);
    EXPECT_TRUE(typephp_order_field(std::greater<>{}, target, source, String("value")));
    EXPECT_TRUE(typephp_order_field(std::less<>{}, Int(13), source, String("value")));
    EXPECT_EQ(typephp_numeric_field(target, original, std::minus<>{}).toInt(), -5);
    typephp_release_field(target);
    EXPECT_TRUE(Z_ISUNDEF_P(target.ptr()));
    EXPECT_EQ(original.toInt(), 12);
}

TEST(nested_fields, ordered_fields_own_strings_until_release) {
    Array source(ArrayList{String("initial")});
    Variant snapshot;
    typephp_snapshot_field(snapshot, source, Int(0));
    source.set(Int(0), String("replacement"));
    EXPECT_EQ(snapshot.toStdString(), "initial");
    typephp_release_field(snapshot);
    typephp_snapshot_field(snapshot, source, Int(0));
    EXPECT_EQ(snapshot.toStdString(), "replacement");
    typephp_release_field(snapshot);
    EXPECT_TRUE(Z_ISUNDEF_P(snapshot.ptr()));
}
