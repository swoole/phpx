#include "phpx_test.h"
#include "std/array.h"
#include <limits>
#include <string>
#include <vector>

using namespace php;

namespace {
Array referenceValues(Array source) {
    Array filtered(call("array_filter", {source}));
    source.unset();
    return Array(call("array_values", {filtered}));
}
void compareValues(const Array &actual, const Array &expected) {
    EXPECT_EQ(call("serialize", {actual}).toStdString(), call("serialize", {expected}).toStdString());
    EXPECT_TRUE(actual.isList());
    EXPECT_EQ(actual.array()->nNextFreeElement, expected.array()->nNextFreeElement);
    zval *entry;
    uint32_t index = 0;
    ZEND_HASH_FOREACH_VAL(actual.array(), entry) {
        auto *other = zend_hash_index_find(expected.array(), index++);
        ASSERT_NE(other, nullptr);
        EXPECT_EQ(Z_ISREF_P(entry), Z_ISREF_P(other));
    }
    ZEND_HASH_FOREACH_END();
}
}  // namespace

TEST(array_filter_values, keys_falsey_values_nested_payloads_and_reference_shapes_match_php) {
    const std::vector<std::string> expressions{"[]",
                                               "[0, false, null, '', '0', [], -0.0]",
                                               "[1,2,3]",
                                               "[0,1,0,2]",
                                               "['a'=>0, 'b'=>1, 'c'=>'0', 'd'=>chr(0)]",
                                               "[-5=>1, 7=>0, PHP_INT_MAX=>'yes']",
                                               "[[1], [], [0]]",
                                               "[INF, -INF, 0.0, -1]",
                                               "[(object)['x'=>3], 0]",
                                               "(function(){ $v=7; return [0=>&$v, 1=>0]; })()",
                                               "(function(){ $v=7; return ['key'=>&$v, 'zero'=>0]; })()",
                                               "(function(){ $v=7; return ['first'=>&$v, 'second'=>&$v, 5=>0]; })()",
                                               "(function(){ $v=[1,2]; return ['key'=>&$v, 'zero'=>0]; })()",
                                               "(function(){ $a=[0,1,2,3]; unset($a[1]); return $a; })()",
                                               "get_mangled_object_vars((object)['0'=>1, '1'=>0, '2'=>2])"};
    for (const auto &expression : expressions) {
        SCOPED_TRACE(expression);
        const auto code = "return " + expression + ";";
        auto expected = referenceValues(Array(eval(code.c_str())));
        auto actual = fn::filterValues(Array(eval(code.c_str())));
        compareValues(actual, expected);
    }
}

TEST(array_filter_values, all_densities_at_packed_capacity_boundaries_match_php) {
    for (size_t length : {0, 1, 4, 7, 8, 9, 16, 31, 32, 256}) {
        for (unsigned density : {0, 1, 2, 3, 4}) {
            for (bool string_keys : {false, true}) {
                Array source = Array::emptyValue();
                for (size_t i = 0; i < length; ++i) {
                    Variant value(i % 4 < density ? static_cast<Int>(i + 1) : Int{0});
                    if (string_keys) {
                        source.set(String("key-" + std::to_string(i)), value);
                    } else {
                        source.set(static_cast<Int>(i * 3 + 2), value);
                    }
                }
                auto expected = referenceValues(source);
                auto actual = fn::filterValues(source);
                compareValues(actual, expected);
                EXPECT_EQ(source.count(), length);
            }
        }
    }
}

TEST(array_filter_values, nan_diagnostic_is_not_speculated_or_duplicated) {
    eval("$GLOBALS['filter_values_warnings']=0; set_error_handler(static "
         "function($s,$m,$f,$l){++$GLOBALS['filter_values_warnings']; return true;});");
    auto actual = fn::filterValues(Array{Variant(std::numeric_limits<double>::quiet_NaN())});
    EXPECT_EQ(actual.count(), size_t{1});
    EXPECT_EQ(eval("return $GLOBALS['filter_values_warnings'];").toInt(), PHP_VERSION_ID >= 80500 ? 1 : 0);
    eval("restore_error_handler(); unset($GLOBALS['filter_values_warnings']);");
}

namespace {
int filter_boolean_casts = 0;
zend_result filterBooleanCast(zend_object *, zval *result, int type) {
    if (type != _IS_BOOL) {
        return FAILURE;
    }
    ++filter_boolean_casts;
    ZVAL_FALSE(result);
    return SUCCESS;
}
}  // namespace

TEST(array_filter_values, custom_object_boolean_cast_is_not_speculated_or_duplicated) {
    auto handlers = std_object_handlers;
    handlers.cast_object = filterBooleanCast;
    auto object = eval("return (object)['name'=>'custom'];");
    auto *instance = Z_OBJ_P(object.ptr());
    auto *original = instance->handlers;
    instance->handlers = &handlers;
    Array source{Variant(Int{1}), object, Variant(Int{2})};
    filter_boolean_casts = 0;
    auto expected = referenceValues(source);
    auto actual = fn::filterValues(source);
    compareValues(actual, expected);
    EXPECT_EQ(filter_boolean_casts, 2);
    EXPECT_EQ(actual.count(), size_t{2});
    instance->handlers = original;
}
