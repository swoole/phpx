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
