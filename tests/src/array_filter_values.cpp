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

TEST(array_filter_values, fully_retained_dense_arrays_share_cow_storage_without_cross_writes) {
    Array source{Variant(Int{1}), Variant("kept"), Variant(Array{Variant(Int{2})})};
    auto expected = referenceValues(source);
    auto actual = fn::filterValues(source);
    EXPECT_EQ(actual.array(), source.array());
    compareValues(actual, expected);
    actual.set(Int{0}, Variant(Int{9}));
    EXPECT_EQ(source.get(Int{0}).toInt(), Int{1});
    EXPECT_EQ(actual.get(Int{0}).toInt(), Int{9});
    source.set(Int{0}, Variant(Int{7}));
    EXPECT_EQ(actual.get(Int{0}).toInt(), Int{9});
}

TEST(array_filter_values, cursor_append_index_capacity_and_iterators_block_storage_reuse) {
    {
        Array source{Variant(Int{1}), Variant(Int{2}), Variant(Int{3})};
        zend_hash_internal_pointer_end(source.array());
        auto expected = referenceValues(source);
        auto actual = fn::filterValues(source);
        EXPECT_NE(actual.array(), source.array());
        EXPECT_EQ(source.array()->nInternalPointer, uint32_t{2});
        EXPECT_EQ(actual.array()->nInternalPointer, uint32_t{0});
        compareValues(actual, expected);
    }
    {
        Array source{Variant(Int{1}), Variant(Int{2}), Variant(Int{3})};
        zend_hash_index_del(source.array(), 2);
        auto expected = referenceValues(source);
        auto actual = fn::filterValues(source);
        EXPECT_NE(actual.array(), source.array());
        compareValues(actual, expected);
    }
    {
        Array source(size_t{1024});
        source.set(Int{0}, Variant(Int{1}));
        source.set(Int{1}, Variant(Int{2}));
        auto expected = referenceValues(source);
        auto actual = fn::filterValues(source);
        EXPECT_NE(actual.array(), source.array());
        EXPECT_EQ(actual.array()->nTableSize, expected.array()->nTableSize);
        compareValues(actual, expected);
    }
    {
        Array source{Variant(Int{1}), Variant(Int{2})};
        const auto iterator = zend_hash_iterator_add(source.array(), 0);
        auto expected = referenceValues(source);
        auto actual = fn::filterValues(source);
        EXPECT_NE(actual.array(), source.array());
        compareValues(actual, expected);
        zend_hash_iterator_del(iterator);
    }
}

TEST(array_filter_values, static_type_predicates_match_php_with_refs_false_zero_and_nan) {
    const std::vector<std::string> cases{"[]",
                                         "[0,1,2]",
                                         "[false,true,false]",
                                         "[0.0,NAN,INF,-0.0]",
                                         "[0,1,false,true,0.0,NAN,INF,'1',null,[],(object)[]]",
                                         "[-7=>0,PHP_INT_MIN=>1,'x'=>false,'y'=>true,'z'=>1.0]",
                                         "(function(){ $a=0;$b=false;$c=1.5;return ['a'=>&$a,'b'=>&$b,'c'=>&$c];})()",
                                         "(function(){ $x=2;return [&$x,&$x,0,false];})()",
                                         "(function(){ $a=[1,2,3];unset($a[1]);next($a);return $a;})()"};
    struct Predicate {
        const char *name;
        uint32_t mask;
    };
    for (const auto &expression : cases) {
        for (auto predicate : {Predicate{"is_int", 1U << IS_LONG},
                               Predicate{"is_float", 1U << IS_DOUBLE},
                               Predicate{"is_bool", (1U << IS_FALSE) | (1U << IS_TRUE)}}) {
            Array source(eval("return " + expression + ";"));
            String callback(predicate.name);
            Array expected(call("array_values", {call("array_filter", {source, callback})}));
            compareValues(fn::filterTypeValues(source, predicate.mask, callback), expected);
            Array owned(eval("return " + expression + ";"));
            compareValues(fn::filterTypeValues(std::move(owned), predicate.mask, callback), expected);
        }
    }
}
TEST(array_filter_values, static_predicates_do_not_invoke_boolean_casts_or_nan_diagnostics) {
    auto handlers = std_object_handlers;
    handlers.cast_object = filterBooleanCast;
    auto object = eval("return (object)['name'=>'custom'];");
    auto *instance = Z_OBJ_P(object.ptr());
    auto *original = instance->handlers;
    instance->handlers = &handlers;
    eval("$GLOBALS['filter_type_warnings']=0; set_error_handler(static "
         "function(){++$GLOBALS['filter_type_warnings'];return true;});");
    Array source{object, Variant(std::numeric_limits<double>::quiet_NaN()), Variant(Int{0})};
    filter_boolean_casts = 0;
    auto ints = fn::filterTypeValues(source, 1U << IS_LONG, String("is_int"));
    auto floats = fn::filterTypeValues(source, 1U << IS_DOUBLE, String("is_float"));
    EXPECT_EQ(ints.count(), size_t{1});
    EXPECT_EQ(floats.count(), size_t{1});
    EXPECT_EQ(filter_boolean_casts, 0);
    EXPECT_EQ(eval("return $GLOBALS['filter_type_warnings'];").toInt(), 0);
    eval("restore_error_handler();unset($GLOBALS['filter_type_warnings']);");
    instance->handlers = original;
}
