#include "phpx_test.h"
#include "std/array.h"
#include <limits>

using namespace php;
namespace {
zend_function *filterFunction() {
    return static_cast<zend_function *>(zend_hash_str_find_ptr(EG(function_table), ZEND_STRL("array_filter")));
}
Int nativeCount(Array source, const String &callback) {
    Array filtered = callArray(filterFunction(), VarList{source, callback});
    source.unset();
    const Int count = static_cast<Int>(filtered.count());
    filtered.unset();
    return count;
}
}

TEST(array_filter_type_count, false_zero_nan_and_reference_values_match_native_predicates) {
    const std::pair<const char *, uint32_t> predicates[] = {
        {"is_int", 1U << IS_LONG}, {"is_float", 1U << IS_DOUBLE},
        {"is_bool", (1U << IS_FALSE) | (1U << IS_TRUE)},
        {"is_string", 1U << IS_STRING}, {"is_array", 1U << IS_ARRAY}, {"is_null", 1U << IS_NULL}};
    const char *sources[] = {"[]", "[null,false,true,0,1,0.0,-0.0,NAN,INF,'0',[],[0],(object)[]]",
        "(function(){ $v=0; return ['x'=>&$v, 'y'=>&$v, 4=>false]; })()",
        "(function(){ $v=false; return [&$v, true, 0]; })()",
        "(function(){ $v=NAN; return [&$v, 0.0, 0]; })()",
        "(function(){ $a=[0,false,0.0,3]; unset($a[1]); return $a; })()",
        "[fopen('php://memory','r+'), (object)[], [], 0]"};
    eval("$GLOBALS['type_count_warnings']=0; set_error_handler(static function(){"
         "++$GLOBALS['type_count_warnings']; return true;});");
    for (const auto &[callback, mask] : predicates) {
        for (const auto *expression : sources) {
            SCOPED_TRACE(expression);
            Array source(eval((std::string("return ") + expression + ";").c_str()));
            EXPECT_EQ(fn::countTypeFilteredValues(filterFunction(), source, mask, String(callback)),
                      nativeCount(source, String(callback)));
        }
    }
    EXPECT_EQ(eval("return $GLOBALS['type_count_warnings'];").toInt(), 0);
    eval("restore_error_handler(); unset($GLOBALS['type_count_warnings']);");
}

TEST(array_filter_type_count, densities_keys_cow_and_shared_reference_payloads_stay_unchanged) {
    for (size_t length : {0, 1, 4, 7, 8, 9, 31, 32, 256}) {
        for (size_t density : {0, 1, 2, 3, 4}) {
            Array source = Array::emptyValue();
            for (size_t i = 0; i < length; ++i) {
                source.set(String("k" + std::to_string(i)), i % 4 < density ? Variant(Int{0}) : Variant(false));
            }
            const auto before = call("serialize", {source}).toStdString();
            EXPECT_EQ(fn::countTypeFilteredValues(filterFunction(), source, 1U << IS_LONG, String("is_int")),
                      nativeCount(source, String("is_int")));
            EXPECT_EQ(call("serialize", {source}).toStdString(), before);
        }
    }
}

TEST(array_filter_type_count, accepted_references_survive_source_destructor_writes) {
    eval("$GLOBALS['type_count_trace']=''; $GLOBALS['type_count_cell']=0;"
         "class TypeCountInner { function __destruct(){ $GLOBALS['type_count_trace'].='inner'; } }"
         "class TypeCountOuter { function __destruct(){ $GLOBALS['type_count_cell']=new TypeCountInner;"
         "unset($GLOBALS['type_count_cell']); $GLOBALS['type_count_trace'].='outer,'; } }");
    const char *make = "return [new TypeCountOuter, &$GLOBALS['type_count_cell']];";
    struct Predicate { const char *callback; uint32_t mask; const char *initial; };
    const Predicate predicates[]={{"is_int",1U << IS_LONG,"0"},{"is_float",1U << IS_DOUBLE,"0.0"},
        {"is_bool",(1U << IS_FALSE)|(1U << IS_TRUE),"false"},{"is_string",1U << IS_STRING,"''"},
        {"is_array",1U << IS_ARRAY,"[]"},{"is_null",1U << IS_NULL,"null"}};
    for(const auto &predicate:predicates) {
        const auto reset=std::string("$GLOBALS['type_count_trace']=''; $GLOBALS['type_count_cell']=")+predicate.initial+";";
        eval(reset.c_str());
        const auto expected=nativeCount(Array(eval(make)),String(predicate.callback));
        const auto trace=eval("return $GLOBALS['type_count_trace'];").toStdString();
        eval(reset.c_str());
        EXPECT_EQ(fn::countTypeFilteredValues(filterFunction(),Array(eval(make)),predicate.mask,String(predicate.callback)),expected);
        EXPECT_EQ(eval("return $GLOBALS['type_count_trace'];").toStdString(),trace);
        EXPECT_EQ(trace,"outer,inner");
    }
    eval("unset($GLOBALS['type_count_trace']);");
}

TEST(array_filter_type_count, rejected_values_destroy_before_count_publication_and_throw) {
    eval("class TypeCountThrow { function __destruct(){ throw new RuntimeException('type-count-drop'); } }");
    Int result = -1;
    bool caught = false;
    try {
        result = fn::countTypeFilteredValues(filterFunction(), Array(eval("return [0, new TypeCountThrow, false];")),
                                            1U << IS_LONG, String("is_int"));
    } catch (zend_object *) {
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("RuntimeException"));
        EXPECT_EQ(exception.call("getMessage").toStdString(), "type-count-drop");
        caught = true;
    }
    EXPECT_TRUE(caught);
    EXPECT_EQ(result, -1);
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(array_filter_type_count, rejected_object_boolean_casts_are_never_executed) {
    auto object = eval("return (object)[];");
    auto handlers = std_object_handlers;
    handlers.cast_object = [](zend_object *, zval *, int) -> zend_result {
        ADD_FAILURE() << "A type predicate must not cast rejected objects";
        return FAILURE;
    };
    auto *instance = Z_OBJ_P(object.ptr());
    auto *old = instance->handlers;
    instance->handlers = &handlers;
    EXPECT_EQ(fn::countTypeFilteredValues(filterFunction(), Array{object, Variant(Int{0})},
                                         1U << IS_LONG, String("is_int")), 1);
    instance->handlers = old;
}


TEST(array_filter_type_count, nested_array_values_release_after_rejected_objects) {
    eval("$GLOBALS['type_count_array_trace']=''; class TypeCountArrayDrop {"
         "function __construct(public string $id){} function __destruct(){"
         "$GLOBALS['type_count_array_trace'].=$this->id; }}");
    const char *make="return [[new TypeCountArrayDrop('a')],new TypeCountArrayDrop('b'),[new TypeCountArrayDrop('c')]];";
    const auto expected=nativeCount(Array(eval(make)),String("is_array"));
    const auto trace=eval("return $GLOBALS['type_count_array_trace'];").toStdString();
    eval("$GLOBALS['type_count_array_trace']='';");
    EXPECT_EQ(fn::countTypeFilteredValues(filterFunction(),Array(eval(make)),1U << IS_ARRAY,String("is_array")),expected);
    EXPECT_EQ(eval("return $GLOBALS['type_count_array_trace'];").toStdString(),trace);
    EXPECT_EQ(trace,"bac");
    eval("unset($GLOBALS['type_count_array_trace']);");
}
