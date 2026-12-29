#include "phpx_test.h"
#include "typephp_helper.h"

using namespace php;

TEST(array_keys_iterator, keys_and_ordinals_match_zend) {
    for (const char *code : {
             "return [];",
             "return range(10, 20);",
             "$a=range(1, 8); unset($a[0],$a[3],$a[4],$a[7]); return $a;",
             "return [-12=>true, 7=>3, '01'=>4, ''=>null, '5'=>1, \"a\\0b\"=>[]];",
             "$a=['drop'=>false,'keep'=>null,10=>5,12=>6]; unset($a['drop'],$a[10]); return $a;",
             "$v=1;return ['x'=>&$v, 9=>[1,2], 'y'=>(object)['a'=>1]];"}) {
        Array rows(eval(code));
        const auto expected = call("serialize", {call("array_keys", {rows})}).toStdString();
        for (int mode = 0; mode < 3; ++mode) {
            php::detail::ArrayKeysIterator cursor(rows);
            Array keys;
            Var index(-1), key("original");
            Int count = 0;
            while (mode == 0 ? cursor.nextPackedValue(key)
                             : mode == 1 ? cursor.nextKeyValue(index, key) : cursor.nextKey(index)) {
                if (mode == 2) {
                    cursor.assignCurrentValue(key);
                }
                if (mode != 0) {
                    ASSERT_EQ(index.toInt(), count);
                }
                ++count;
                keys.append(key);
            }
            EXPECT_EQ(call("serialize", {keys}).toStdString(), expected);
            if (count == 0) {
                EXPECT_EQ(index.toInt(), -1);
                EXPECT_EQ(key.toStdString(), "original");
            }
        }
    }
}

TEST(array_keys_iterator, early_exit_keeps_the_bound_string_and_source_position) {
    Array rows(eval("$a=['first'=>1, 'middle'=>2, 'last'=>3]; next($a); return $a;"));
    Var key, index;
    const auto position = rows.array()->nInternalPointer;
    const auto refs = GC_REFCOUNT(rows.array());
    {
        php::detail::ArrayKeysIterator cursor(rows);
        ASSERT_TRUE(cursor.nextKeyValue(index, key));
        ASSERT_TRUE(cursor.nextKeyValue(index, key));
    }
    EXPECT_EQ(GC_REFCOUNT(rows.array()), refs);
    EXPECT_EQ(rows.array()->nInternalPointer, position);
    rows.unset();
    EXPECT_EQ(index.toInt(), 1);
    EXPECT_EQ(key.toStdString(), "middle");
}

TEST(array_keys_iterator, assignments_update_references_and_release_old_targets) {
    Array rows(eval("return ['one'=>1, -7=>2];"));
    Var cell(42);
    auto alias = cell.toReference();
    php::detail::ArrayKeysIterator cursor(rows);
    ASSERT_TRUE(cursor.nextPackedValue(alias));
    EXPECT_EQ(cell.toStdString(), "one");
    ASSERT_TRUE(cursor.nextPackedValue(alias));
    EXPECT_EQ(cell.toInt(), -7);

    Var previous(eval("$GLOBALS['dropped_key']=0; return new class {"
                      "function __destruct() { ++$GLOBALS['dropped_key']; }};"));
    php::detail::ArrayKeysIterator second(rows);
    ASSERT_TRUE(second.nextPackedValue(previous));
    EXPECT_EQ(eval("return $GLOBALS['dropped_key'];").toInt(), 1);
    EXPECT_EQ(previous.toStdString(), "one");
    eval("unset($GLOBALS['dropped_key']);");
}
