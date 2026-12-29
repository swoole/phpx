#include "phpx_test.h"
#include "typephp_helper.h"

using namespace php;

namespace {
zend_function *resolveMerge() {
    return static_cast<zend_function *>(zend_hash_str_find_ptr(EG(function_table), ZEND_STRL("array_merge")));
}

void mergeBatch(Array &target, bool &verified, const Variant &chunk) {
    auto first = php::copyValue(target);
    auto second = php::copyValue(chunk);
    typephp_assign_field(target, typephp_merge_list_chunk(resolveMerge, target, verified, std::move(first), second));
}

void expectMergeResult(const Array &actual, const Array &expected) {
    EXPECT_EQ(call("serialize", {actual}).toStdString(), call("serialize", {expected}).toStdString());
    EXPECT_EQ(actual.array()->nNextFreeElement, expected.array()->nNextFreeElement);
    EXPECT_EQ(actual.array()->nInternalPointer, expected.array()->nInternalPointer);
}
}  // namespace

TEST(array_merge_loop, validates_the_prefix_once_and_preserves_batch_order) {
    Array out;
    out.append(1);
    Array batch(eval("return ['a', 12, 2.5, null, false];"));
    Array expected;
    expected.append(1);
    auto *original = out.array();
    bool verified = false;
    for (int i = 0; i < 128; ++i) {
        mergeBatch(out, verified, batch);
        ASSERT_TRUE(verified);
        ASSERT_EQ(out.array(), original);
        expected = callArray(resolveMerge(), VarList{expected, batch});
    }
    mergeBatch(out, verified, Array());
    EXPECT_TRUE(verified);
    expectMergeResult(out, expected);
    Array alias(out);
    mergeBatch(out, verified, batch);
    EXPECT_FALSE(verified);
    EXPECT_NE(out.array(), alias.array());
    expectMergeResult(alias, expected);
    expected = callArray(resolveMerge(), VarList{expected, batch});
    expectMergeResult(out, expected);
}

TEST(array_merge_loop, changing_shapes_and_references_match_zend) {
    Array out, expected;
    bool verified = false;
    for (auto code : {"return [1,2];", "return ['a','b'];", "return [3,4];", "return [];",
                      "$v=7; return [&$v, 9];", "return [[1,2]];", "return [4=>11, 6=>13];",
                      "return ['key'=>3, -7=>5];", "return ['key'=>9, '01'=>5];", "return [99];"}) {
        Array batch(eval(code));
        expected = callArray(resolveMerge(), VarList{expected, batch});
        mergeBatch(out, verified, batch);
        expectMergeResult(out, expected);
    }
    expected = callArray(resolveMerge(), VarList{expected, expected});
    mergeBatch(out, verified, out);
    expectMergeResult(out, expected);
}

TEST(array_merge_loop, snapshots_reentry_iterators_and_errors) {
    Array out;
    out.append(1);
    Array batch;
    batch.append(3);
    bool verified = false;
    auto old = php::copyValue(out);
    out.append(2);
    out = typephp_merge_list_chunk(resolveMerge, out, verified, std::move(old), batch);
    EXPECT_FALSE(verified);
    EXPECT_EQ(call("json_encode", {out}).toStdString(), "[1,3]");

    auto iterator = zend_hash_iterator_add(out.array(), 0);
    Array other = typephp_merge_list_chunk(resolveMerge, out, verified, php::copyValue(out), batch);
    EXPECT_NE(out.array(), other.array());
    EXPECT_FALSE(verified);
    zend_hash_iterator_del(iterator);

    try {
        mergeBatch(out, verified, Variant(42));
        FAIL() << "array_merge should reject non-array chunks";
    } catch (zend_object *) {
        auto ex = catchException();
        EXPECT_NE(ex.call("getMessage").toStdString().find("array_merge"), std::string::npos);
    }
    EXPECT_EQ(call("json_encode", {out}).toStdString(), "[1,3]");
}

TEST(array_merge_loop, empty_batches_holes_and_pointer_resets) {
    for (auto code : {"$a=[1,2,3]; unset($a[2]); return $a;",
                      "$a=[1,2,3]; unset($a[1]); return $a;",
                      "$a=[1,2,3]; next($a); return $a;",
                      "return ['name'=>'x', 10=>1];"}) {
        Array source(eval(code));
        Array actual, expected;
        bool verified = false;
        Array empty;
        for (const auto *batch : {&source, &empty, &source, &source}) {
            expected = callArray(resolveMerge(), VarList{expected, *batch});
            mergeBatch(actual, verified, *batch);
            expectMergeResult(actual, expected);
        }
    }
}
