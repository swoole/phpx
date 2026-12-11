#include "phpx_test.h"
#include "std/array.h"

using namespace php;
namespace {
Int nativeKeyCount(Array source, const String &callback) {
    Array keys = fn::array_keys(source);
    source.unset();
    auto *filter = static_cast<zend_function *>(zend_hash_str_find_ptr(EG(function_table), ZEND_STRL("array_filter")));
    Array filtered = callArray(filter, VarList{keys, callback});
    return static_cast<Int>(filtered.count());
}
}

TEST(array_key_count, all_predicate_masks_and_numeric_key_normalization_match_native) {
    const std::pair<const char *, uint32_t> predicates[] = {
        {"is_int", 1U << IS_LONG}, {"is_string", 1U << IS_STRING},
        {"is_float", 1U << IS_DOUBLE}, {"is_bool", (1U << IS_FALSE) | (1U << IS_TRUE)},
        {"is_array", 1U << IS_ARRAY}, {"is_null", 1U << IS_NULL}};
    const char *sources[] = {"[]", "[0,1,2]", "['a'=>0, 'b'=>false]",
        "['1'=>null,'01'=>false,'+1'=>[],''=>1,'a'.chr(0).'b'=>2,-3=>3]",
        "(function(){ $a=[0,1,2,3,4]; unset($a[1],$a[3]); return $a; })()",
        "(function(){ $v=0; return ['a'=>&$v, 4=>&$v]; })()"};
    for (const auto &[callback, mask] : predicates) {
        for (const auto *expression : sources) {
            SCOPED_TRACE(expression);
            Array source(eval((std::string("return ") + expression + ";").c_str()));
            EXPECT_EQ(fn::countKeyTypes(source, mask), nativeKeyCount(source, String(callback)));
        }
    }
}

TEST(array_key_count, mixed_layout_holes_cow_and_input_cursor_remain_unchanged) {
    for (int length : {0, 1, 4, 8, 31, 256}) {
        Array source = Array::emptyValue();
        for (int i = 0; i < length; ++i) {
            if (i % 2) { source.set(i, i); }
            else { source.set(String("k" + std::to_string(i)), i); }
        }
        if (length > 4) { source.del("k2"); source.del(3); }
        Array alias = source;
        if (length > 1) { source.array()->nInternalPointer = 1; }
        const auto before = call("serialize", {source}).toStdString();
        const auto position = source.array()->nInternalPointer;
        EXPECT_EQ(fn::countKeyTypes(source, (1U << IS_LONG) | (1U << IS_STRING)), source.count());
        EXPECT_EQ(fn::countKeyTypes(source, 0), 0);
        EXPECT_EQ(fn::countKeyTypes(source, 1U << IS_STRING), nativeKeyCount(source, String("is_string")));
        EXPECT_EQ(call("serialize", {alias}).toStdString(), before);
        EXPECT_EQ(source.array()->nInternalPointer, position);
    }
}

TEST(array_key_count, source_destructors_and_reference_mutation_precede_publication) {
    eval("$GLOBALS['key_count_trace']=''; $GLOBALS['key_count_cell']='old';"
         "class KeyCountDrop { function __construct(public string $id){} function __destruct(){"
         "$GLOBALS['key_count_trace'].=$this->id; $GLOBALS['key_count_cell']='changed'; } }");
    const char *make = "return ['a'=>new KeyCountDrop('a'),0=>[new KeyCountDrop('b')],"
                       "'ref'=>&$GLOBALS['key_count_cell']];";
    const auto expected = nativeKeyCount(Array(eval(make)), String("is_string"));
    const auto trace = eval("return $GLOBALS['key_count_trace'];").toStdString();
    eval("$GLOBALS['key_count_trace']=''; $GLOBALS['key_count_cell']='old';");
    EXPECT_EQ(fn::countKeyTypes(Array(eval(make)), 1U << IS_STRING), expected);
    EXPECT_EQ(eval("return $GLOBALS['key_count_trace'];").toStdString(), trace);
    EXPECT_EQ(trace, "ab");
    EXPECT_EQ(eval("return $GLOBALS['key_count_cell'];").toStdString(), "changed");
    eval("unset($GLOBALS['key_count_trace'], $GLOBALS['key_count_cell']);");
}

TEST(array_key_count, destructor_exceptions_prevent_publication_for_all_match_lanes) {
    eval("class KeyCountThrow { function __destruct(){ throw new RuntimeException('key-count-drop'); } }");
    for (uint32_t mask : {0U, 1U << IS_LONG, 1U << IS_STRING, (1U << IS_LONG) | (1U << IS_STRING)}) {
        Int result = -1;
        bool caught = false;
        try {
            result = fn::countKeyTypes(Array(eval("return ['a'=>new KeyCountThrow,0=>1];")), mask);
        } catch (zend_object *) {
            auto exception = catchException();
            EXPECT_TRUE(exception.instanceOf("RuntimeException"));
            EXPECT_EQ(exception.call("getMessage").toStdString(), "key-count-drop");
            caught = true;
        }
        EXPECT_TRUE(caught);
        EXPECT_EQ(result, -1);
        EXPECT_EQ(EG(exception), nullptr);
    }
}

TEST(array_key_count, value_boolean_casts_are_not_observed) {
    auto object = eval("return (object)[];");
    auto handlers = std_object_handlers;
    handlers.cast_object = [](zend_object *, zval *, int) -> zend_result {
        ADD_FAILURE() << "Key type counting must not inspect value casts";
        return FAILURE;
    };
    auto *instance = Z_OBJ_P(object.ptr());
    auto *previous = instance->handlers;
    instance->handlers = &handlers;
    Array source = Array::emptyValue();
    source.set("object", object);
    EXPECT_EQ(fn::countKeyTypes(source, 1U << IS_STRING), 1);
    instance->handlers = previous;
}
