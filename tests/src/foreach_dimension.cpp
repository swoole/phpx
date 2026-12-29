#include "phpx_test.h"
#include "typephp_helper.h"

using namespace php;

TEST(foreach_dimension, absent_null_and_empty_do_not_bind_targets) {
    Var row(eval("return ['empty'=>[], 'null'=>null, 1=>[2], '01'=>[3]];"));
    for (const char *key : {"missing", "empty", "null"}) {
        EXPECT_TRUE(typephp_foreach_dim(row, String(key)).isNull());
    }
    EXPECT_EQ(call("serialize", {typephp_foreach_dim(row, String("1"))}).toStdString(), "a:1:{i:0;i:2;}");
    EXPECT_EQ(call("serialize", {typephp_foreach_dim(row, Var("01"))}).toStdString(), "a:1:{i:0;i:3;}");
    for (auto value : {Var(false), Var(0), Var("")}) {
        Array input;
        input.append(value);
        auto source = typephp_foreach_dim(input, Int(0));
        ASSERT_FALSE(source.isNull());
        try {
            ArraySnapshotIterator cursor(source);
            FAIL() << "Invalid foreach operand was skipped";
        } catch (zend_object *) {
            auto error = catchException();
            EXPECT_NE(error.call("getMessage").toStdString().find("foreach()"), std::string::npos);
        }
    }
}

TEST(foreach_dimension, nested_source_is_owned_even_if_first_binding_replaces_the_root) {
    Var row(eval("$GLOBALS['dim_items']=[3,4,5]; unset($GLOBALS['dim_items'][1]);"
                 "return ['root'=>['items'=>&$GLOBALS['dim_items']]];"));
    auto source = typephp_foreach_dim(row, String("root"), String("items"));
    eval("$GLOBALS['dim_items']=[99];");
    ArraySnapshotIterator cursor(source);
    Var key;
    ASSERT_TRUE(cursor.nextPackedKeyValue(key, row));
    EXPECT_EQ(key.toInt(), 0);
    EXPECT_EQ(row.toInt(), 3);
    ASSERT_TRUE(cursor.nextPackedKeyValue(key, row));
    EXPECT_EQ(key.toInt(), 2);
    EXPECT_EQ(row.toInt(), 5);
    EXPECT_FALSE(cursor.nextPackedKeyValue(key, row));
    eval("unset($GLOBALS['dim_items']);");
}

TEST(foreach_dimension, overloaded_offsets_are_read_once_and_errors_propagate) {
    Var row(eval(R"PHP(return new class implements ArrayAccess {
        public string $log = '';
        public function offsetExists(mixed $key): bool { $this->log .= 'e'; return $key !== 'missing'; }
        public function offsetGet(mixed $key): mixed {
            $this->log .= 'g';
            if ($key === 'fail') throw new RuntimeException('offset error');
            return $key === 'null' ? null : new ArrayIterator(['x'=>7, 4=>8]);
        }
        public function offsetSet(mixed $key, mixed $value): void {}
        public function offsetUnset(mixed $key): void {}
    };)PHP"));
    EXPECT_TRUE(typephp_foreach_dim(row, String("missing")).isNull());
    EXPECT_TRUE(typephp_foreach_dim(row, String("null")).isNull());
    auto source = typephp_foreach_dim(row, String("items"));
    ArraySnapshotIterator cursor(source);
    Var key, value;
    ASSERT_TRUE(cursor.nextPackedKeyValue(key, value));
    EXPECT_EQ(key.toStdString(), "x");
    EXPECT_EQ(value.toInt(), 7);
    ASSERT_TRUE(cursor.nextPackedKeyValue(key, value));
    EXPECT_EQ(key.toInt(), 4);
    EXPECT_EQ(value.toInt(), 8);
    EXPECT_FALSE(cursor.nextPackedKeyValue(key, value));
    try {
        typephp_foreach_dim(row, String("fail"));
        FAIL() << "offsetGet did not throw";
    } catch (zend_object *) {
        auto error = catchException();
        EXPECT_EQ(error.call("getMessage").toStdString(), "offset error");
    }
    EXPECT_EQ(Object(row).attr("log").toStdString(), "eegegeg");
}

TEST(foreach_dimension, integer_reduction_retains_the_last_pair_and_resumes_at_a_reference) {
    Var row(eval("$GLOBALS['dim_last']=5; return ['items'=>[2,3,&$GLOBALS['dim_last']]];"));
    String name("items");
    auto source = typephp_foreach_dim(row, name.str());
    ArraySnapshotIterator cursor(source);
    Var key, value;
    Int sum = 0;
    cursor.accumulatePackedIntegers(sum, value, &key);
    EXPECT_EQ(sum, 5);
    EXPECT_EQ(key.toInt(), 1);
    EXPECT_EQ(value.toInt(), 3);
    eval("$GLOBALS['dim_last']=7;");
    ASSERT_TRUE(cursor.nextPackedKeyValue(key, value));
    EXPECT_EQ(key.toInt(), 2);
    EXPECT_EQ(value.toInt(), 7);
    EXPECT_FALSE(cursor.nextPackedKeyValue(key, value));
    eval("unset($GLOBALS['dim_last']);");
}
