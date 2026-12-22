#include "phpx_test.h"
#include "std/array.h"

using namespace php;
namespace {
std::string encode(const Variant &value) { return call("serialize", {value}).toStdString(); }
template<class Cursor> Array collect(Variant source, zend_class_entry *scope = nullptr) {
    Array result = Array::emptyValue();
    std::unique_ptr<Cursor> iterator;
    if constexpr (std::is_same_v<Cursor, ForeachIterator>) { iterator = std::make_unique<Cursor>(source, false, scope); }
    else { iterator = std::make_unique<Cursor>(source, scope); }
    Var key, value;
    while (iterator->nextKeyValue(key, value)) { result.append(Array{copyValue(key), copyValue(value)}); }
    return result;
}
}
TEST(array_snapshot_iterator, packed_mixed_holes_and_references_match_the_general_cursor) {
    const char *cases[] = {"[]", "[1,2,3]", "['a'=>1,9=>2,-1=>3]", "[''=>1,'01'=>2,'1'=>3]",
        "(function(){$a=[1,2,3,4];unset($a[1],$a[3]);return $a;})()",
        "(function(){$v=1;return ['x'=>&$v,9=>[1,2],10=>(object)['a'=>1]];})()"};
    for (auto *expression : cases) {
        auto source = eval((std::string("return ") + expression + ";").c_str());
        EXPECT_EQ(encode(collect<ArraySnapshotIterator>(source)), encode(collect<ForeachIterator>(source)));
    }
}
TEST(array_snapshot_iterator, snapshots_survive_source_replacement_and_cow_mutation) {
    Array source(eval("return [1,2,3];"));
    ArraySnapshotIterator iterator(source);
    source.set(1, 99); source.append(100); source.unset();
    Var value; Int sum = 0;
    while (iterator.nextValue(value)) { sum += value.toInt(); }
    EXPECT_EQ(sum, 6);
}
TEST(array_snapshot_iterator, future_reference_changes_remain_visible) {
    Array source(eval("$GLOBALS['snapshot_ref_cell']=2;return [1,&$GLOBALS['snapshot_ref_cell']];"));
    ArraySnapshotIterator iterator(source);
    Var value;
    ASSERT_TRUE(iterator.nextValue(value)); EXPECT_EQ(value.toInt(), 1);
    eval("$GLOBALS['snapshot_ref_cell']=9;");
    ASSERT_TRUE(iterator.nextValue(value)); EXPECT_EQ(value.toInt(), 9);
    value = 100; EXPECT_EQ(eval("return $GLOBALS['snapshot_ref_cell'];").toInt(), 9);
    eval("unset($GLOBALS['snapshot_ref_cell']);");
}
TEST(array_snapshot_iterator, preserves_the_general_cursor_order_for_reentrant_key_assignment) {
    eval("$GLOBALS['snapshot_cell']='old';class SnapshotKeyDrop{function __destruct(){$GLOBALS['snapshot_cell']='new';}}");
    Var source = eval("return [&$GLOBALS['snapshot_cell']];");
    Var key = eval("return new SnapshotKeyDrop;");
    Var value("untouched"); ArraySnapshotIterator iterator(source);
    ASSERT_TRUE(iterator.nextKeyValue(key, value));
    EXPECT_EQ(key.toInt(), 0); EXPECT_EQ(value.toStdString(), "new");
    eval("unset($GLOBALS['snapshot_cell']);");
}
TEST(array_snapshot_iterator, runtime_objects_preserve_scope_and_traversable_fallbacks) {
    eval("class SnapshotProperties{public $a=1;protected $b=2;private $c=3;}");
    auto *scope = zend_lookup_class(String("SnapshotProperties").str());
    for (const auto *expression : {"new SnapshotProperties", "new ArrayIterator([1,2,3])", "(object)['x'=>1,'y'=>2]"}) {
        auto source = eval((std::string("return ") + expression + ";").c_str());
        EXPECT_EQ(encode(collect<ArraySnapshotIterator>(source)), encode(collect<ForeachIterator>(source)));
        EXPECT_EQ(encode(collect<ArraySnapshotIterator>(source, scope)), encode(collect<ForeachIterator>(source, scope)));
    }
}
TEST(array_snapshot_iterator, invalid_runtime_types_keep_existing_diagnostics) {
    for (auto *expression : {"null", "1", "'x'"}) {
        auto source = eval((std::string("return ") + expression + ";").c_str());
        std::string errors[2];
        for (int mode = 0; mode < 2; ++mode) {
            try {
                if (mode == 0) { ForeachIterator iterator(source); }
                else { ArraySnapshotIterator iterator(source); }
                ADD_FAILURE() << "Expected TypeError";
            } catch (zend_object *) { auto error = catchException(); errors[mode] = error.call("getMessage").toStdString(); }
            EXPECT_EQ(EG(exception), nullptr);
        }
        EXPECT_EQ(errors[0], errors[1]);
    }
}

TEST(array_snapshot_iterator, packed_merge_type_checks_cover_block_boundaries_and_all_fallback_values) {
    eval("$GLOBALS['snapshot_merge_ref']=7;");
    const char *unsafe[] = {"[1,2]", "(object)['x'=>1]", "fopen('php://memory','r+')", "&$GLOBALS['snapshot_merge_ref']"};
    for (unsigned length : {1U, 15U, 16U, 17U, 31U, 32U, 33U, 64U}) {
        for (unsigned position : {0U, 1U, 7U, 15U, 16U, 31U, length-1}) {
            if (position >= length) { continue; }
            for (const char *value : unsafe) {
                std::string code = "return [";
                for (unsigned i=0;i<length;++i) { if (i) {code+=',';} code += i==position ? value : std::to_string(i); }
                code += "];";
                Array target(eval(code.c_str())), source(eval("return [99];"));
                Array expected(call("array_merge", {target, source}));
                target = fn::arrayMergeAssign(target, source);
                EXPECT_EQ(encode(target), encode(expected));
            }
        }
    }
    eval("unset($GLOBALS['snapshot_merge_ref']);");
}

TEST(array_snapshot_iterator, mixed_cursor_falls_back_before_advancing_and_refreshes_cached_keys) {
    Var source = eval("$GLOBALS['mixed_slot']=3; $a=[1,2,&$GLOBALS['mixed_slot'],4]; unset($a[1]); return $a;");
    auto iterator = ForeachIterator::byValue(source);
    source.unset();
    Var value;
    ASSERT_TRUE(iterator.nextPackedValue(value));
    EXPECT_EQ(iterator.key().toInt(), 0);
    EXPECT_EQ(value.toInt(), 1);
    eval("$GLOBALS['mixed_slot']=30;");
    ASSERT_TRUE(iterator.nextPackedValue(value));
    EXPECT_EQ(iterator.key().toInt(), 2);
    EXPECT_EQ(value.toInt(), 30);
    value = 99;
    EXPECT_EQ(eval("return $GLOBALS['mixed_slot'];").toInt(), 30);
    ASSERT_TRUE(iterator.nextPackedValue(value));
    EXPECT_EQ(iterator.key().toInt(), 3);
    EXPECT_EQ(value.toInt(), 4);
    EXPECT_FALSE(iterator.nextPackedValue(value));
    eval("unset($GLOBALS['mixed_slot']);");
}

TEST(array_snapshot_iterator, mixed_cursor_pins_objects_and_preserves_iteration_mode) {
    for (const char *expression : {"(object)['x'=>1,'y'=>2]", "new ArrayIterator(['x'=>1,'y'=>2])"}) {
        Var source = eval((std::string("return ") + expression + ";").c_str());
        auto iterator = ForeachIterator::byValue(source);
        source.unset();
        Var key, value;
        ASSERT_TRUE(iterator.nextPackedValue(value));
        EXPECT_EQ(iterator.key().toStdString(), "x");
        EXPECT_EQ(value.toInt(), 1);
        ASSERT_TRUE(iterator.nextKeyValue(key, value));
        EXPECT_EQ(key.toStdString(), "y");
        EXPECT_EQ(value.toInt(), 2);
        EXPECT_FALSE(iterator.nextPackedValue(value));
    }
}

TEST(array_snapshot_iterator, split_key_binding_reads_the_value_after_conversion) {
    auto check = [](auto &cursor) {
        Var key, value;
        ASSERT_TRUE(cursor.nextKey(key));
        EXPECT_EQ(key.toInt(), 3);
        eval("$GLOBALS['split_slot'] = 20;");
        cursor.assignCurrentValue(value);
        EXPECT_EQ(value.toInt(), 20);
        value = 30;
        EXPECT_EQ(eval("return $GLOBALS['split_slot'];").toInt(), 20);
        ASSERT_TRUE(cursor.nextKey(key));
        EXPECT_EQ(key.toStdString(), "last");
        cursor.assignCurrentValue(value);
        EXPECT_EQ(value.toInt(), 40);
        EXPECT_FALSE(cursor.nextKey(key));
    };
    Var source = eval("$GLOBALS['split_slot']=10;return [3=>&$GLOBALS['split_slot'],'last'=>40];");
    ArraySnapshotIterator array(source);
    check(array);
    eval("$GLOBALS['split_slot']=10;");
    auto mixed = ForeachIterator::byValue(source);
    check(mixed);
    eval("unset($GLOBALS['split_slot']);");
}

TEST(array_snapshot_iterator, mixed_cursor_accepts_temporary_views_and_owned_arrays) {
    Var owner = eval("return [[1, 2]];");
    auto view = ForeachIterator::byValue(owner.item(0, false));
    owner.unset();
    Var value;
    ASSERT_TRUE(view.nextPackedValue(value));
    EXPECT_EQ(value.toInt(), 1);
    ASSERT_TRUE(view.nextPackedValue(value));
    EXPECT_EQ(value.toInt(), 2);
    EXPECT_FALSE(view.nextPackedValue(value));

    auto owned = ForeachIterator::byValue(eval("return ['x' => 3];"));
    Var key;
    ASSERT_TRUE(owned.nextKey(key));
    EXPECT_EQ(key.toStdString(), "x");
    owned.assignCurrentValue(value);
    EXPECT_EQ(value.toInt(), 3);
    EXPECT_FALSE(owned.nextKey(key));
}

TEST(array_snapshot_iterator, inline_cursor_preserves_mixed_keys_holes_and_references) {
    auto source = eval("$GLOBALS['inline_cell']=5;"
                       "$a=['first'=>1,'removed'=>2,-7=>'x','01'=>3,'last'=>&$GLOBALS['inline_cell']];"
                       "unset($a['removed']);return $a;");
    auto expected = collect<ForeachIterator>(source);
    ArraySnapshotIterator pairs(source);
    auto values = ForeachIterator::byValue(source);
    source.unset();
    Var key("previous"), value, item;
    Array result;
    while (pairs.nextPackedKeyValue(key, value)) {
        ASSERT_TRUE(values.nextPackedValue(item));
        EXPECT_EQ(encode(values.key()), encode(key));
        EXPECT_EQ(encode(item), encode(value));
        result.append(Array{copyValue(key), copyValue(value)});
    }
    EXPECT_FALSE(values.nextPackedValue(item));
    EXPECT_EQ(encode(result), encode(expected));
    eval("unset($GLOBALS['inline_cell']);");
}

TEST(array_snapshot_iterator, inline_cursor_keeps_reentrant_key_assignment_before_reference_read) {
    eval("$GLOBALS['inline_ref']='old';class InlineKeyDrop{function __destruct(){$GLOBALS['inline_ref']='new';}}");
    Var source = eval("return ['field'=>&$GLOBALS['inline_ref']];");
    Var key = eval("return new InlineKeyDrop;");
    Var value;
    ArraySnapshotIterator pairs(source);
    ASSERT_TRUE(pairs.nextPackedKeyValue(key, value));
    EXPECT_EQ(key.toStdString(), "field");
    EXPECT_EQ(value.toStdString(), "new");
    eval("unset($GLOBALS['inline_ref']);");
}

TEST(array_snapshot_iterator, integer_prefix_leaves_overflow_and_referenced_targets_to_the_cursor) {
    Array values{2, 3, 4};
    ArraySnapshotIterator cursor(values);
    Variant key, value;
    Int sum = ZEND_LONG_MAX - 5;
    cursor.accumulatePackedIntegers(sum, value, &key);
    EXPECT_EQ(sum, ZEND_LONG_MAX);
    EXPECT_EQ(key.toInt(), 1);
    EXPECT_EQ(value.toInt(), 3);
    ASSERT_TRUE(cursor.nextPackedKeyValue(key, value));
    EXPECT_EQ(key.toInt(), 2);
    EXPECT_EQ(value.toInt(), 4);
    EXPECT_FALSE(cursor.next());

    Variant source(10);
    Reference alias = source.toReference();
    ArraySnapshotIterator second(values);
    sum = 0;
    second.accumulatePackedIntegers(sum, alias);
    EXPECT_EQ(sum, 0);
    EXPECT_EQ(source.toInt(), 10);
    ASSERT_TRUE(second.next());
    EXPECT_EQ(second.value().toInt(), 2);
}
