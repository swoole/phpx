#include "phpx_test.h"
#include "phpx_std.h"
#include <cstring>

using namespace php;

namespace {
zend_function *function(const char *name) {
    return static_cast<zend_function *>(zend_hash_str_find_ptr(EG(function_table), name, strlen(name)));
}
void same(const Array &a, const Array &b) {
    EXPECT_EQ(call("serialize", {a}).toStdString(), call("serialize", {b}).toStdString());
    EXPECT_EQ(a.array()->nNextFreeElement, b.array()->nNextFreeElement);
}
}  // namespace

TEST(array_call, fixed_dynamic_and_named_arguments_keep_array_values) {
    auto *fn = function("array_unique");
    ASSERT_NE(fn, nullptr);
    Array input{Variant("a"), Variant("b"), Variant("a")};
    auto expected = toArray(call(fn, VarList{input}));
    same(callArray(fn, VarList{input}), expected);
    ArgList list{input};
    Args args(list);
    same(callArray(fn, args), expected);
    same(callArray(fn, list), expected);
    Array packed;
    packed.append(input);
    same(callArray(fn, packed), expected);
    Array named;
    named.set("array", input);
    same(callArray(fn, named.array()), expected);
}

TEST(array_call, empty_results_and_legacy_conversion_are_owned_values) {
    auto *loaded = function("get_loaded_extensions");
    same(callArray(loaded), toArray(call(loaded)));
    Array empty;
    auto result = callArray(function("array_unique"), VarList{empty});
    EXPECT_TRUE(result.empty());
    result.append(1);
    EXPECT_TRUE(empty.empty());
    auto converted = callArray(function("strlen"), VarList{Variant("abc")});
    same(converted, toArray(call(function("strlen"), VarList{Variant("abc")})));
}

TEST(array_call, reference_results_are_captured_by_value) {
    eval("$GLOBALS['array_bridge_value']=['key'=>1]; function &array_bridge_reference():array { return "
         "$GLOBALS['array_bridge_value']; }");
    auto result = callArray(function("array_bridge_reference"));
    EXPECT_EQ(Z_TYPE_P(result.ptr()), IS_ARRAY);
    result.set("key", 9);
    EXPECT_EQ(eval("return $GLOBALS['array_bridge_value']['key'];").toInt(), 1);
    eval("unset($GLOBALS['array_bridge_value']);");
}

TEST(array_call, callbacks_remain_weak_and_exceptions_are_rethrown) {
    eval("function array_bridge_callback(int $v):int { return $v+1; }");
    Array input{Variant("1"), Variant("2")};
    auto result = callArray(function("array_map"), VarList{Variant("array_bridge_callback"), input});
    same(result, Array{Variant(2), Variant(3)});
    bool caught = false;
    try {
        callArray(function("array_unique"), VarList{Variant(42)});
    } catch (zend_object *) {
        caught = true;
    }
    EXPECT_TRUE(caught);
    ASSERT_NE(EG(exception), nullptr);
    auto error = catchException();
    EXPECT_TRUE(error.instanceOf("TypeError"));
    EXPECT_TRUE(callArray(function("array_unique"), VarList{Array::emptyValue()}).empty());
}
