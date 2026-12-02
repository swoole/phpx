#include "phpx_test.h"

using namespace php;

namespace {
constexpr const char *append_error = "Cannot add element to the array as the next element is already occupied";
void expectSameValue(const Variant &actual, const Variant &expected) {
    EXPECT_EQ(actual.type(), expected.type());
    EXPECT_TRUE(actual == expected);
}
Array saturatedArray() {
    Array result;
    result.set(ZEND_LONG_MAX, 17);
    return result;
}
}

TEST(array_append, copy_and_move_accept_all_value_types) {
    std::vector<Variant> values;
    values.emplace_back(nullptr); values.emplace_back(false); values.emplace_back(true);
    values.emplace_back(19); values.emplace_back(2.5); values.emplace_back(String("owned text"));
    values.emplace_back(Array{1, "nested"});
    values.emplace_back(eval("return (object)['id'=>3];"));
    values.emplace_back(eval("return fopen('php://memory','r+');"));
    for (const auto &expected : values) {
        for (int mode = 0; mode < 4; ++mode) {
            Variant source(expected);
            Array result;
            if (mode == 0) { result.appendValue(source); }
            else if (mode == 1) { result.appendValue(std::move(source)); }
            else if (mode == 2) { result.append(source); }
            else { result.append(std::move(source)); }
            ASSERT_EQ(result.count(), 1u);
            expectSameValue(result.get(0), expected);
            if (mode == 1 || mode == 3) { EXPECT_TRUE(Z_ISUNDEF_P(source.ptr())); }
            else { expectSameValue(source, expected); }
        }
    }
}

TEST(array_append, value_copy_dereferences_but_explicit_append_preserves_references) {
    Variant source = 7;
    auto reference = source.toReference();
    Variant wrapper(reference.const_ptr(), Ctor::CopyRef);
    Array result;
    result.appendValue(wrapper);
    result.appendValue(std::move(wrapper));
    ASSERT_TRUE(wrapper.isReference());
    result.append(wrapper);
    result.append(std::move(wrapper));
    ASSERT_TRUE(Z_ISUNDEF_P(wrapper.ptr()));
    source = Variant(99);
    for (int i = 0; i < 4; ++i) {
        auto value = result.get(i);
        EXPECT_EQ(value.toInt(), i < 2 ? 7 : 99);
        EXPECT_EQ(value.isReference(), i >= 2);
    }
}

TEST(array_append, borrowed_operands_survive_growth_and_copy_on_write) {
    for (int mode = 0; mode < 4; ++mode) {
        Array result(8);
        for (int i = 0; i < 8; ++i) { result.appendValue(Variant("text")); }
        Array alias = result;
        Variant borrowed = result.item(0);
        if (mode == 0) { result.appendValue(borrowed); }
        else if (mode == 1) { result.appendValue(std::move(borrowed)); }
        else if (mode == 2) { result.append(borrowed); }
        else { result.append(std::move(borrowed)); }
        EXPECT_EQ(result.count(), 9u);
        EXPECT_EQ(alias.count(), 8u);
        for (int i = 0; i < 9; ++i) { EXPECT_EQ(result.get(i).toStdString(), "text"); }
        if (mode == 3) { EXPECT_TRUE(Z_ISUNDEF_P(borrowed.ptr())); }
    }
}

TEST(array_append, borrowed_operands_survive_unshared_reallocation) {
    for (int mode = 0; mode < 4; ++mode) {
        Array result(8);
        for (int i = 0; i < 8; ++i) { result.appendValue(Variant(Array{i})); }
        Variant borrowed = result.item(0);
        if (mode == 0) { result.appendValue(borrowed); }
        else if (mode == 1) { result.appendValue(std::move(borrowed)); }
        else if (mode == 2) { result.append(borrowed); }
        else { result.append(std::move(borrowed)); }
        EXPECT_EQ(result.count(), 9u);
        expectSameValue(result.get(8), Array{0});
        for (int i = 0; i < 8; ++i) { expectSameValue(result.get(i), Array{i}); }
    }
}

TEST(array_append, indirect_reference_move_keeps_each_api_contract) {
    Variant source = 7;
    Array input;
    input.set(0, source.toReference());
    zval *slot = zend_hash_index_find(input.array(), 0);
    Variant ordinary(slot, Ctor::Indirect);
    Variant explicit_ref(slot, Ctor::Indirect);
    Array result;
    result.appendValue(std::move(ordinary));
    EXPECT_TRUE(ordinary.isIndirect());
    result.append(std::move(explicit_ref));
    EXPECT_TRUE(Z_ISUNDEF_P(explicit_ref.ptr()));
    source = Variant(11);
    EXPECT_EQ(result.get(0).toInt(), 7);
    EXPECT_FALSE(result.get(0).isReference());
    EXPECT_EQ(result.get(1).toInt(), 11);
    EXPECT_TRUE(result.get(1).isReference());
}

TEST(array_append, direct_self_move_retains_receiver_and_copies_snapshot) {
    for (bool ordinary : {false, true}) {
        Array result{17};
        if (ordinary) { result.appendValue(std::move(result)); }
        else { result.append(std::move(result)); }
        EXPECT_EQ(result.count(), 2u);
        expectSameValue(result.get(1), Array{17});
    }
}

TEST(array_append, receiver_slot_alias_keeps_indirect_receiver_live) {
    for (bool ordinary : {false, true}) {
        Variant source = Array{17};
        Array receiver(source.ptr(), Ctor::Indirect);
        if (ordinary) { receiver.appendValue(std::move(source)); }
        else { receiver.append(std::move(source)); }
        ASSERT_TRUE(source.isArray());
        EXPECT_EQ(receiver.count(), 2u);
        expectSameValue(receiver.get(1), Array{17});
    }
}

TEST(array_append, explicit_reference_self_move_retains_reference_cycle) {
    Variant source = Array{17};
    auto reference = source.toReference();
    Variant wrapper(reference.const_ptr(), Ctor::CopyRef);
    Array receiver(wrapper.const_ptr(), Ctor::CopyRef);
    receiver.append(std::move(receiver));
    ASSERT_TRUE(receiver.isReference());
    ASSERT_EQ(receiver.count(), 2u);
    EXPECT_TRUE(receiver.get(1).isReference());
    receiver.del(1);
}

TEST(array_append, mixed_keys_holes_and_typed_array_receiver) {
    Array result;
    result.set(0, 1); result.set(2, 2); result.set("name", 3); result.del(2);
    result.appendValue(Variant("next"));
    EXPECT_EQ(result.count(), 3u);
    EXPECT_EQ(result.get(3).toStdString(), "next");
    Variant object = eval("return new class {public array $values=[];};");
    ForeachIterator properties(object, true);
    ASSERT_TRUE(properties.next());
    Variant reference;
    properties.assignValueRef(reference);
    Array receiver(reference.unwrap_ptr(), Ctor::Indirect);
    receiver.appendValue(19);
    expectSameValue(object.getProperty("values"), Array{19});
}

TEST(array_append, failed_variant_move_consumes_source_and_releases_value_once) {
    Array result = saturatedArray();
    Variant source = eval("return new class {public static int $destroyed=0; public function __destruct(){++self::$destroyed;}};");
    auto *ce = source.ce();
    try_call([&]() { result.appendValue(std::move(source)); }, append_error);
    EXPECT_TRUE(Z_ISUNDEF_P(source.ptr()));
    EXPECT_EQ(getStaticProperty(ce,"destroyed").toInt(), 1);
    EXPECT_EQ(result.count(), 1u);
    EXPECT_EQ(result.get(ZEND_LONG_MAX).toInt(), 17);
}

TEST(array_append, failed_const_and_reference_value_copies_keep_sources) {
    Array result = saturatedArray();
    Variant source("kept");
    auto reference = source.toReference();
    Variant wrapper(reference.const_ptr(), Ctor::CopyRef);
    try_call([&]() { result.appendValue(std::move(wrapper)); }, append_error);
    EXPECT_TRUE(wrapper.isReference());
    EXPECT_EQ(source.toStdString(), "kept");
    try_call([&]() { result.append(wrapper); }, append_error);
    EXPECT_TRUE(wrapper.isReference());
    EXPECT_EQ(result.count(), 1u);
}

TEST(array_append, primitive_failure_checks_all_scalar_overloads) {
    for (int mode = 0; mode < 4; ++mode) {
        Array result = saturatedArray();
        try_call([&]() {
            if (mode == 0) { result.appendValue(1); }
            else if (mode == 1) { result.appendValue(2.5); }
            else if (mode == 2) { result.appendValue(true); }
            else { result.appendValue(nullptr); }
        }, append_error);
        EXPECT_EQ(result.count(), 1u);
        EXPECT_EQ(result.get(ZEND_LONG_MAX).toInt(), 17);
    }
}

TEST(array_append, primitive_failure_reuses_deleted_maximum_index_once) {
    Array result = saturatedArray();
    result.del(ZEND_LONG_MAX);
    result.appendValue(29);
    EXPECT_EQ(result.get(ZEND_LONG_MAX).toInt(), 29);
    try_call([&]() { result.appendValue(31); }, append_error);
    EXPECT_EQ(result.count(), 1u);
}
