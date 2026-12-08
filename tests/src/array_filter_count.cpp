#include "phpx_test.h"
#include "std/array.h"
#include <limits>

using namespace php;

namespace {
zend_function *filterFunction() {
    return static_cast<zend_function *>(zend_hash_str_find_ptr(EG(function_table), ZEND_STRL("array_filter")));
}
Int referenceCount(Array source, bool explicit_null = false) {
    Array filtered(explicit_null ? call("array_filter", {source, nullptr}) : call("array_filter", {source}));
    source.unset();
    const Int count = static_cast<Int>(filtered.count());
    filtered.unset();
    return count;
}
int boolean_casts = 0;
bool capture_roots = false;
Int observed_roots = -1;
zend_result countBooleanCast(zend_object *, zval *result, int type) {
    if (type != _IS_BOOL) {
        return FAILURE;
    }
    ++boolean_casts;
    if (capture_roots) {
        observed_roots = eval("return gc_status()['roots'];").toInt();
    }
    ZVAL_FALSE(result);
    return SUCCESS;
}
}  // namespace

TEST(array_filter_count, scalar_truth_values_and_input_cow_match_php) {
    Array source{Variant(nullptr),
                 Variant(false),
                 Variant(0),
                 Variant(0.0),
                 Variant(""),
                 Variant("0"),
                 Variant("00"),
                 Variant("0\0", 2),
                 Variant(true),
                 Variant(-1),
                 Variant(0.5),
                 Variant(std::numeric_limits<double>::infinity())};
    const auto before = call("serialize", {source}).toStdString();
    for (bool explicit_null : {false, true}) {
        EXPECT_EQ(fn::countFilteredValues(filterFunction(), source, explicit_null),
                  referenceCount(source, explicit_null));
    }
    EXPECT_EQ(call("serialize", {source}).toStdString(), before);
    EXPECT_EQ(fn::countFilteredValues(filterFunction(), Array::emptyValue()), 0);
}

TEST(array_filter_count, holes_keys_references_and_densities_match_php) {
    for (size_t length : {0, 1, 4, 7, 8, 9, 16, 31, 32, 256}) {
        for (unsigned density : {0, 1, 2, 3, 4}) {
            Array source = Array::emptyValue();
            for (size_t i = 0; i < length; ++i) {
                source.set(String("key-" + std::to_string(i)), Variant(i % 4 < density ? Int{1} : Int{0}));
            }
            EXPECT_EQ(fn::countFilteredValues(filterFunction(), source), referenceCount(source));
            EXPECT_EQ(source.count(), length);
        }
    }
    for (const auto &code : {"$v=3; return [&$v, 0, '0'];",
                             "return [0=>1, 3=>0, 8=>2];",
                             "return (function(){ $a=[1,0,2]; unset($a[1]); return $a; })();"}) {
        Array source(eval(code));
        EXPECT_EQ(fn::countFilteredValues(filterFunction(), source), referenceCount(source));
    }
}

TEST(array_filter_count, complex_values_keep_the_native_filter_path) {
    Array source(eval("return [(object)['a'=>1], [], [0], fopen('php://memory','r+'), null, '0'];"));
    for (bool explicit_null : {false, true}) {
        EXPECT_EQ(fn::countFilteredValues(filterFunction(), source, explicit_null),
                  referenceCount(source, explicit_null));
    }
    auto handlers = std_object_handlers;
    handlers.cast_object = countBooleanCast;
    auto object = eval("return (object)['name'=>'custom'];");
    auto *instance = Z_OBJ_P(object.ptr());
    auto *original = instance->handlers;
    instance->handlers = &handlers;
    Array custom{Variant(1), object, Variant(2)};
    boolean_casts = 0;
    const auto count = fn::countFilteredValues(filterFunction(), custom);
    instance->handlers = original;
    EXPECT_EQ(count, 2);
    EXPECT_EQ(boolean_casts, 1);
}

TEST(array_filter_count, nan_diagnostics_and_handler_exceptions_are_not_duplicated) {
    eval("$GLOBALS['filter_count_warnings']=0; set_error_handler(static function($s,$m,$f,$l){"
         "++$GLOBALS['filter_count_warnings']; return true;});");
    EXPECT_EQ(
        fn::countFilteredValues(filterFunction(), Array{Variant(1), Variant(std::numeric_limits<double>::quiet_NaN())}),
        2);
    EXPECT_EQ(eval("return $GLOBALS['filter_count_warnings'];").toInt(), PHP_VERSION_ID >= 80500 ? 1 : 0);
    eval("restore_error_handler(); set_error_handler(static function($s,$m,$f,$l){"
         "throw new RuntimeException('nan-count');});");
    bool caught = false;
    try {
        (void) fn::countFilteredValues(filterFunction(),
                                       Array{Variant(1), Variant(std::numeric_limits<double>::quiet_NaN())});
    } catch (zend_object *) {
        auto error = catchException();
        EXPECT_TRUE(error.instanceOf("RuntimeException"));
        caught = true;
    }
    EXPECT_EQ(caught, PHP_VERSION_ID >= 80500);
    eval("restore_error_handler(); unset($GLOBALS['filter_count_warnings']);");
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(array_filter_count, temporary_destructors_run_before_result_publication) {
    Int published = -1;
    bool caught = false;
    try {
        published = fn::countFilteredValues(
            filterFunction(),
            Array(eval(
                "return [new class { function __destruct() { throw new RuntimeException('count-dtor'); } }, 0];")));
    } catch (zend_object *) {
        auto error = catchException();
        EXPECT_TRUE(error.instanceOf("RuntimeException"));
        EXPECT_STREQ(error.call("getMessage").toString().toCString(), "count-dtor");
        caught = true;
    }
    EXPECT_TRUE(caught);
    EXPECT_EQ(published, -1);
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(array_filter_count, abandoning_retains_does_not_register_gc_roots_before_a_native_cast) {
    auto prefix = eval("return (object)['prefix'=>1];");
    auto object = eval("return (object)['custom'=>1];");
    auto handlers = std_object_handlers;
    handlers.cast_object = countBooleanCast;
    auto *instance = Z_OBJ_P(object.ptr());
    auto *original = instance->handlers;
    instance->handlers = &handlers;
    Array source{prefix, Variant(1), object, Variant(0)};
    capture_roots = true;
    eval("gc_collect_cycles();");
    const auto expected = referenceCount(source);
    const auto roots = observed_roots;
    eval("gc_collect_cycles();");
    boolean_casts = 0;
    const auto actual = fn::countFilteredValues(filterFunction(), source);
    capture_roots = false;
    instance->handlers = original;
    EXPECT_EQ(actual, expected);
    EXPECT_EQ(observed_roots, roots);
    EXPECT_EQ(boolean_casts, 1);
}

TEST(array_filter_count, rejected_reference_cells_are_released_before_kept_destructors) {
    eval("$GLOBALS['count_order_trace']=''; $GLOBALS['count_order_cell']=0;"
         "class CountOrderInner { function __destruct() { $GLOBALS['count_order_trace'].='inner,'; } }"
         "class CountOrderOuter { function __destruct() {"
         "$GLOBALS['count_order_cell']=new CountOrderInner; unset($GLOBALS['count_order_cell']);"
         "$GLOBALS['count_order_trace'].='outer'; } }");
    EXPECT_EQ(fn::countFilteredValues(filterFunction(),
                                      Array(eval("return [new CountOrderOuter, &$GLOBALS['count_order_cell']];"))),
              1);
    EXPECT_EQ(eval("return $GLOBALS['count_order_trace'];").toStdString(), "inner,outer");
    eval("unset($GLOBALS['count_order_trace']);");
}

TEST(array_filter_count, late_nan_undoes_retains_before_reporting_once) {
    eval("$GLOBALS['count_late_nan']=0; set_error_handler(static function($s,$m,$f,$l){"
         "++$GLOBALS['count_late_nan']; return true;});");
    EXPECT_EQ(fn::countFilteredValues(filterFunction(), Array(eval("return [(object)[], [1], NAN];"))), 3);
    EXPECT_EQ(eval("return $GLOBALS['count_late_nan'];").toInt(), PHP_VERSION_ID >= 80500 ? 1 : 0);
    eval("restore_error_handler(); unset($GLOBALS['count_late_nan']);");
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(array_filter_count, retained_reference_cells_observe_later_destructor_writes) {
    eval("$GLOBALS['count_accept_trace']=''; $GLOBALS['count_accept_cell']=1;"
         "class CountAcceptInner { function __destruct() { $GLOBALS['count_accept_trace'].='inner'; } }"
         "class CountAcceptOuter { function __destruct() {"
         "$GLOBALS['count_accept_cell']=new CountAcceptInner; unset($GLOBALS['count_accept_cell']);"
         "$GLOBALS['count_accept_trace'].='outer,'; } }");
    EXPECT_EQ(fn::countFilteredValues(filterFunction(),
                                      Array(eval("return [new CountAcceptOuter, &$GLOBALS['count_accept_cell']];"))),
              2);
    EXPECT_EQ(eval("return $GLOBALS['count_accept_trace'];").toStdString(), "outer,inner");
    eval("unset($GLOBALS['count_accept_trace']);");
}

TEST(array_filter_count, reference_and_resource_retains_are_undone_before_a_native_cast) {
    eval("$GLOBALS['count_undo_cell']=1;");
    Array source(eval("return [(object)[], &$GLOBALS['count_undo_cell'], fopen('php://memory','r+'), (object)[]];"));
    auto object = source.get(3);
    auto handlers = std_object_handlers;
    handlers.cast_object = countBooleanCast;
    auto *instance = Z_OBJ_P(object.ptr());
    auto *original = instance->handlers;
    instance->handlers = &handlers;
    capture_roots = true;
    eval("gc_collect_cycles();");
    const auto expected = referenceCount(source);
    const auto roots = observed_roots;
    eval("gc_collect_cycles();");
    const auto actual = fn::countFilteredValues(filterFunction(), source);
    capture_roots = false;
    instance->handlers = original;
    EXPECT_EQ(actual, expected);
    EXPECT_EQ(observed_roots, roots);
    EXPECT_EQ(eval("return $GLOBALS['count_undo_cell'];").toInt(), 1);
    eval("unset($GLOBALS['count_undo_cell']);");
}

TEST(array_filter_count, reference_nan_diagnostics_keep_the_array_filter_frame) {
    eval("$GLOBALS['count_ref_nan']=0; $GLOBALS['count_ref_native']=true;"
         "set_error_handler(static function($s,$m,$f,$l){ ++$GLOBALS['count_ref_nan'];"
         "$names=array_column(debug_backtrace(DEBUG_BACKTRACE_IGNORE_ARGS),'function');"
         "$GLOBALS['count_ref_native']=$GLOBALS['count_ref_native'] && in_array('array_filter',$names,true); return "
         "true;});");
    EXPECT_EQ(fn::countFilteredValues(filterFunction(), Array(eval("$n=NAN; return [&$n];"))), 1);
    EXPECT_EQ(fn::countFilteredValues(
                  filterFunction(),
                  Array(eval("$GLOBALS['count_shared_nan']=NAN; return [(object)[], &$GLOBALS['count_shared_nan']];"))),
              2);
    EXPECT_EQ(eval("return $GLOBALS['count_ref_nan'];").toInt(), PHP_VERSION_ID >= 80500 ? 2 : 0);
    EXPECT_TRUE(eval("return $GLOBALS['count_ref_native'];").toBool());
    eval("restore_error_handler(); "
         "unset($GLOBALS['count_ref_nan'],$GLOBALS['count_ref_native'],$GLOBALS['count_shared_nan']);");
}
