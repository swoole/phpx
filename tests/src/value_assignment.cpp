#include "phpx_test.h"

using namespace php;

TEST(value_assignment, plain_slots_copy_all_value_kinds) {
    std::vector<Variant> values;
    values.emplace_back(nullptr);
    values.emplace_back(false);
    values.emplace_back(true);
    values.emplace_back(42);
    values.emplace_back(2.5);
    values.emplace_back(String("owned string"));
    values.emplace_back(Array{1, "nested"});
    values.emplace_back(eval("return (object)['id'=>7];"));
    values.emplace_back(eval("return fopen('php://memory', 'r+');"));
    for (const auto &previous : values) {
        for (const auto &source : values) {
            Variant target(previous);
            target.copyFrom(source.direct_ptr());
            ASSERT_EQ(Z_TYPE_P(target.unwrap_ptr()), Z_TYPE_P(source.unwrap_ptr()));
            ASSERT_TRUE(target == source);
            target.copyFrom(target.direct_ptr());
            ASSERT_EQ(Z_TYPE_P(target.unwrap_ptr()), Z_TYPE_P(source.unwrap_ptr()));
            ASSERT_TRUE(target == source);
        }
    }
}

TEST(value_assignment, source_can_belong_to_previous_target_container) {
    Variant target = Array{String("retained"), 2};
    Variant borrowed = target.item(0);
    ASSERT_TRUE(borrowed.isIndirect());
    target.copyFrom(borrowed.unwrap_ptr());
    ASSERT_EQ(target.toStdString(), "retained");
}

TEST(value_assignment, raw_copy_and_value_assignment_keep_distinct_reference_contracts) {
    Variant owner = 7;
    Variant reference = owner.toReference();
    Variant raw;
    raw.copyFrom(reference.direct_ptr());
    ASSERT_TRUE(raw.isReference());
    raw = Variant(8);
    ASSERT_EQ(owner.toInt(), 8);
    Variant value;
    value = reference;
    ASSERT_FALSE(value.isReference());
    value = Variant(9);
    ASSERT_EQ(owner.toInt(), 8);
}

TEST(value_assignment, indirect_slots_and_string_offsets_keep_writable_views) {
    Array values{1, 2};
    Variant slot = values.item(0);
    Variant replacement("changed");
    slot.copyFrom(replacement.direct_ptr());
    ASSERT_EQ(values.get(0).toStdString(), "changed");
    Variant text("ab");
    Variant byte = text.item(0, true);
    Variant character("Z");
    byte.copyFrom(character.direct_ptr());
    ASSERT_EQ(text.toStdString(), "Zb");
    Variant invalid("too long");
    try_call([&]() { byte.copyFrom(invalid.direct_ptr()); }, "single-byte string");
    ASSERT_EQ(text.toStdString(), "Zb");
}

TEST(value_assignment, typed_reference_destination_still_validates) {
    Variant object = eval("return new class {public int $value=7;};");
    ForeachIterator properties(object, true);
    ASSERT_TRUE(properties.next());
    Variant target;
    properties.assignValueRef(target);
    Variant invalid(nullptr);
    try_call([&]() { target.copyFrom(invalid.direct_ptr()); }, "Cannot assign null to reference held by property");
    ASSERT_EQ(object.getProperty("value").toInt(), 7);
    Variant valid(11);
    target.copyFrom(valid.direct_ptr());
    ASSERT_EQ(object.getProperty("value").toInt(), 11);
}

TEST(value_assignment, publishes_new_value_before_throwing_old_destructor) {
    Variant target = eval(R"PHP(
        return new class {
            public function __destruct() { throw new RuntimeException('old value destructor'); }
        };
    )PHP");
    Variant replacement(Array{1, 2});
    try_call([&]() { target.copyFrom(replacement.direct_ptr()); }, "old value destructor");
    ASSERT_TRUE(target == replacement);
    ASSERT_TRUE(target.isArray());
}

TEST(foreach_assignment, combined_iteration_handles_refcounted_values_and_mixed_keys) {
    Array values;
    values.set(0, 1);
    values.set(1, 2);
    values.set("null", nullptr);
    values.set("bool", false);
    values.set("float", 2.5);
    values.set("string", String("text"));
    values.set("array", Array{1, 2});
    values.set("object", eval("return (object)['id'=>3];"));
    values.set("resource", eval("return fopen('php://memory', 'r+');"));
    Variant source = 99;
    values.set("reference", source.toReference());
    values.del(1);
    ForeachIterator iterator(values);
    Variant key;
    Variant value;
    size_t count = 0;
    while (iterator.nextKeyValue(key, value)) {
        auto expected = values.get(key);
        ASSERT_EQ(Z_TYPE_P(value.unwrap_ptr()), Z_TYPE_P(expected.unwrap_ptr()));
        ASSERT_TRUE(value == expected);
        ASSERT_FALSE(value.isReference());
        ASSERT_TRUE(iterator.key() == key);
        ++count;
    }
    ASSERT_EQ(count, values.count());
    ASSERT_FALSE(iterator.nextKeyValue(key, value));
}

TEST(foreach_assignment, combined_snapshot_survives_source_replacement) {
    Array values{String("first"), String("second"), String("third")};
    ForeachIterator iterator(values);
    Variant key;
    Variant value;
    ASSERT_TRUE(iterator.nextKeyValue(key, value));
    ASSERT_EQ(value.toStdString(), "first");
    values = Array{String("replacement")};
    ASSERT_TRUE(iterator.nextValue(value));
    ASSERT_EQ(iterator.key().toInt(), 1);
    ASSERT_EQ(value.toStdString(), "second");
    ASSERT_TRUE(iterator.nextKeyValue(key, value));
    ASSERT_EQ(key.toInt(), 2);
    ASSERT_EQ(value.toStdString(), "third");
    ASSERT_FALSE(iterator.nextValue(value));
}

TEST(foreach_assignment, string_offset_destination_uses_specialized_assignment) {
    Variant text("ab");
    Variant target = text.item(0, true);
    Array values{String("Z")};
    ForeachIterator iterator(values);
    ASSERT_TRUE(iterator.nextValue(target));
    ASSERT_EQ(text.toStdString(), "Zb");
    ASSERT_FALSE(iterator.nextValue(target));
}

TEST(foreach_assignment, key_assignment_precedes_reference_value_capture) {
    Variant source = 1;
    Array values;
    values.set("named", source.toReference());
    Variant key = source.toReference();
    Variant value;
    ForeachIterator iterator(values);
    ASSERT_TRUE(iterator.nextKeyValue(key, value));
    ASSERT_EQ(source.toStdString(), "named");
    ASSERT_EQ(value.toStdString(), "named");
    ASSERT_FALSE(value.isReference());
    ASSERT_FALSE(iterator.nextKeyValue(key, value));
}
