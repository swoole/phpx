#include "phpx_test.h"
#include "typephp_array_write.h"

using namespace php;

TEST(array_hotpaths, ordered_counters_commit_only_after_all_checks) {
    Array items(ArrayList{2, ZEND_LONG_MAX});
    auto *first = typephp_counter_slot(items, Int{0});
    auto *last = typephp_counter_slot(items, Int{1});
    ASSERT_NE(first, nullptr);
    ASSERT_NE(last, nullptr);
    Int total = 10;
    EXPECT_FALSE(typephp_accumulate_counters(total, {{first, 1, false}, {last, 1, true}}));
    EXPECT_EQ(total, 10);
    EXPECT_EQ(Z_LVAL_P(first), 2);
    EXPECT_EQ(Z_LVAL_P(last), ZEND_LONG_MAX);
    EXPECT_TRUE(typephp_accumulate_counters(total, {{first, 1, false}, {first, -1, true}}));
    EXPECT_EQ(total, 16);
    EXPECT_EQ(Z_LVAL_P(first), 2);
    total = ZEND_LONG_MAX;
    EXPECT_FALSE(typephp_accumulate_counters(total, {{first, 1, true}, {first, 1, false}}));
    EXPECT_EQ(total, ZEND_LONG_MAX);
    EXPECT_EQ(Z_LVAL_P(first), 2);
    Array shared(items);
    EXPECT_EQ(typephp_counter_slot(items, Int{0}), nullptr);
}

TEST(array_hotpaths, integer_stores_preserve_keys_cow_and_shared_references) {
    Array values(ArrayList{1, 2});
    Array old(values);
    values.assignInteger(-2L, 9);
    values.assignInteger(String("01"), 11);
    values.assignInteger(String("2"), 13);
    values.append(17);
    EXPECT_EQ(old.count(), 2U);
    EXPECT_EQ(values.get(-2L).toInt(), 9);
    EXPECT_EQ(values.get(String("01")).toInt(), 11);
    EXPECT_EQ(values.get(2UL).toInt(), 13);
    EXPECT_EQ(values.get(3UL).toInt(), 17);
    String binary("a\0b", 3);
    values.assignInteger(binary, 19);
    EXPECT_EQ(values.get(binary).toInt(), 19);
    Variant source(23);
    Reference reference = source.toReference();
    values.set(String("ref"), reference);
    Array copy(values);
    copy.assignInteger(String("ref"), 29);
    EXPECT_EQ(reference.toInt(), 29);
    EXPECT_EQ(values.get(String("ref")).toInt(), 29);
    copy.assignInteger(0L, ZEND_LONG_MIN);
    EXPECT_EQ(copy.get(0UL).toInt(), ZEND_LONG_MIN);
    EXPECT_EQ(values.get(0UL).toInt(), 1);
}

TEST(array_hotpaths, integer_stores_validate_typed_property_references) {
    eval(R"PHP(
        class PhpxArrayIntegerTypes {
            public int $number = 3;
            public float $amount = 1.5;
            public array $items = ['keep'];
        }
        $GLOBALS['phpx_array_integer_holder'] = new PhpxArrayIntegerTypes;
        $holder = $GLOBALS['phpx_array_integer_holder'];
        $GLOBALS['phpx_array_integer_refs'] = [&$holder->number, &$holder->amount, &$holder->items];
    )PHP");
    Array values(global("phpx_array_integer_refs"));
    values.assignInteger(0L, 31);
    values.assignInteger(1L, 37);
    EXPECT_EQ(values.get(0UL).toInt(), 31);
    EXPECT_TRUE(values.get(1UL).isFloat());
    EXPECT_DOUBLE_EQ(values.get(1UL).toFloat(), 37.0);
    bool thrown = false;
    try {
        values.assignInteger(2L, 41);
    } catch (zend_object *) {
        thrown = true;
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("TypeError"));
    }
    EXPECT_TRUE(thrown);
    EXPECT_EQ(Array(values.get(2UL)).get(0UL).toStdString(), "keep");
    EXPECT_EQ(Array(global("phpx_array_integer_refs")).get(0UL).toInt(), 31);
}

TEST(array_hotpaths, integer_store_installs_value_before_destructor_reentry) {
    eval(R"PHP(
        class PhpxArrayStoreDestructor {
            public function __destruct() {
                $GLOBALS['phpx_array_store_seen'] = $GLOBALS['phpx_array_store_root']['slot'];
                $GLOBALS['phpx_array_store_root'] = ['after' => 43];
            }
        }
        $GLOBALS['phpx_array_store_root'] = ['slot' => new PhpxArrayStoreDestructor];
    )PHP");
    Array values(global("phpx_array_store_root").direct_ptr(), Ctor::Indirect);
    values.assignInteger(String("slot"), 47);
    EXPECT_EQ(global("phpx_array_store_seen").toInt(), 47);
    EXPECT_EQ(values.get(String("after")).toInt(), 43);
}

TEST(array_hotpaths, integer_store_propagates_destructor_exception_after_assignment) {
    eval(R"PHP(
        class PhpxArrayStoreThrowingDestructor {
            public function __destruct() { throw new RuntimeException('store destructor'); }
        }
        $GLOBALS['phpx_array_store_throw'] = [new PhpxArrayStoreThrowingDestructor];
    )PHP");
    Array values(global("phpx_array_store_throw").direct_ptr(), Ctor::Indirect);
    bool thrown = false;
    try {
        values.assignInteger(0L, 53);
    } catch (zend_object *) {
        thrown = true;
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("RuntimeException"));
    }
    EXPECT_TRUE(thrown);
    EXPECT_EQ(values.get(0UL).toInt(), 53);
}

TEST(array_hotpaths, presence_captures_values_without_retaining_reference_views) {
    Array values(ArrayList{0, false, nullptr, String(""), Array(ArrayList{59})});
    Variant captured("old");
    EXPECT_TRUE(values.issetValue(0L, captured));
    EXPECT_EQ(captured.toInt(), 0);
    EXPECT_TRUE(values.issetValue(1L));
    EXPECT_FALSE(values.issetValue(2L, captured));
    EXPECT_TRUE(captured.isNull());
    EXPECT_FALSE(values.issetValue(-1L, captured));
    EXPECT_TRUE(captured.isNull());
    EXPECT_TRUE(values.issetValue(String("0")));
    EXPECT_FALSE(values.issetValue(String("00")));
    EXPECT_TRUE(values.issetValue(3L, captured));
    EXPECT_EQ(captured.toStdString(), "");
    EXPECT_TRUE(values.issetValue(4L, captured));
    values.assignInteger(4L, 61);
    EXPECT_EQ(Array(captured).get(0UL).toInt(), 59);
    Variant source = String("a\0b", 3);
    Reference reference = source.toReference();
    String key("a\0key", 5);
    values.set(key, reference);
    EXPECT_TRUE(values.issetValue(key, captured));
    reference = "changed";
    EXPECT_FALSE(captured.isReference());
    EXPECT_EQ(captured.toStdString(), std::string("a\0b", 3));
}

TEST(array_hotpaths, presence_keeps_snapshot_when_releasing_old_result_mutates_source) {
    eval(R"PHP(
        class PhpxArrayPresenceDestructor {
            public function __destruct() { $GLOBALS['phpx_array_presence_source'] = []; }
        }
        $GLOBALS['phpx_array_presence_source'] = ['word' => str_repeat('keep', 32)];
    )PHP");
    Array values(global("phpx_array_presence_source").direct_ptr(), Ctor::Indirect);
    Variant captured = newObject("PhpxArrayPresenceDestructor");
    EXPECT_TRUE(values.issetValue(String("word"), captured));
    std::string expected;
    for (int i = 0; i < 32; ++i) { expected += "keep"; }
    EXPECT_EQ(captured.toStdString(), expected);
    EXPECT_EQ(values.count(), 0U);
}

TEST(array_hotpaths, presence_capture_keeps_destination_reference_views) {
    Array source(ArrayList{7, String("nine"), nullptr});
    Variant destination(0);
    Reference reference = destination.toReference();
    EXPECT_TRUE(source.issetValue(0L, reference));
    EXPECT_TRUE(reference.isReference());
    EXPECT_EQ(destination.toInt(), 7);
    Array slots(ArrayList{0});
    Variant view = slots.item(0L, true);
    ASSERT_TRUE(view.isIndirect());
    EXPECT_TRUE(source.issetValue(1L, view));
    EXPECT_TRUE(view.isIndirect());
    EXPECT_EQ(slots.get(0UL).toStdString(), "nine");
    EXPECT_FALSE(source.issetValue(2L, view));
    EXPECT_TRUE(slots.get(0UL).isNull());
}

TEST(array_hotpaths, integer_selection_uses_php_conversion_and_native_fallback) {
    Array values(ArrayList{11, 11.75, String("13"), String("-2.5"), false, true,
        Array(), Array(ArrayList{1}), nullptr, String(""), String("foo")});
    const Int expected[] = {11, 11, 13, -2, 0, 1, 0, 1, 17, 0, 0};
    for (Int i = 0; i < 11; ++i) {
        EXPECT_EQ(values.getInteger(i, 17), expected[i]);
    }
    EXPECT_EQ(values.getInteger(-1L, 19), 19);
    Variant source(23);
    Reference reference = source.toReference();
    values.set(String("source"), reference);
    EXPECT_EQ(values.getInteger(String("source"), 7), 23);
    reference = Variant(nullptr);
    EXPECT_EQ(values.getInteger(String("source"), 7), 7);
}

TEST(array_hotpaths, exact_string_key_queries_preserve_binary_and_nonnumeric_keys) {
    Array values;
    values.assignInteger(2L, 29);
    values.assignInteger(String("02"), 31);
    String numeric("2"), leadingZero("02"), binary("a\0b", 3), missing("missing");
    values.assignInteger(binary, 37);
    EXPECT_EQ(values.getInteger(numeric, 7), 29);
    EXPECT_EQ(values.getIntegerStringKey(leadingZero.str(), 7), 31);
    EXPECT_EQ(values.getIntegerStringKey(binary.str(), 7), 37);
    EXPECT_TRUE(values.issetStringKey(binary.str()));
    EXPECT_FALSE(values.issetStringKey(missing.str()));
    Variant result;
    EXPECT_TRUE(values.issetStringKey(binary.str(), result));
    EXPECT_EQ(result.toInt(), 37);
    EXPECT_FALSE(values.issetStringKey(missing.str(), result));
    EXPECT_TRUE(result.isNull());
}

TEST(array_hotpaths, array_argument_move_keeps_cow_without_extra_refcount) {
    Array original(ArrayList{41, 43});
    Variant argument(original);
    auto *storage = Z_ARRVAL_P(argument.ptr());
    const auto references = GC_REFCOUNT(storage);
    Array converted(std::move(argument));
    EXPECT_TRUE(argument.isUndef());
    EXPECT_EQ(converted.array(), storage);
    EXPECT_EQ(GC_REFCOUNT(storage), references);
    converted.assignInteger(0L, 47);
    EXPECT_EQ(original.get(0UL).toInt(), 41);
    EXPECT_EQ(converted.get(0UL).toInt(), 47);
}

TEST(array_hotpaths, array_argument_conversion_dereferences_reference_and_indirect_inputs) {
    Variant source(Array(ArrayList{53}));
    Reference reference = source.toReference();
    Variant argument(reference.const_ptr(), Ctor::CopyRef);
    Array converted(std::move(argument));
    EXPECT_TRUE(argument.isReference());
    EXPECT_FALSE(converted.isReference());
    converted.assignInteger(0L, 59);
    EXPECT_EQ(Array(reference).get(0UL).toInt(), 53);
    Array nested(ArrayList{Array(ArrayList{61})});
    Variant view = nested.item(0L, true);
    ASSERT_TRUE(view.isIndirect());
    Array detached(std::move(view));
    EXPECT_TRUE(view.isIndirect());
    detached.assignInteger(0L, 67);
    EXPECT_EQ(Array(nested.get(0UL)).get(0UL).toInt(), 61);
}

TEST(array_hotpaths, array_argument_conversion_preserves_null_and_failure_inputs) {
    Variant empty(nullptr);
    Array converted(std::move(empty));
    EXPECT_TRUE(empty.isNull());
    EXPECT_EQ(converted.count(), 0U);
    Variant invalid("not an array");
    bool thrown = false;
    try {
        Array rejected(std::move(invalid));
    } catch (zend_object *) {
        thrown = true;
        auto error = catchException();
        EXPECT_TRUE(error.instanceOf("Error"));
    }
    EXPECT_TRUE(thrown);
    EXPECT_EQ(invalid.toStdString(), "not an array");
}

TEST(array_hotpaths, direct_writes_snapshot_borrowed_storage_before_growth) {
    Array values;
    for (int i = 0; i < 8; ++i) {
        values.set(i, i + 1);
    }
    String name("name");
    typephp_assign_string_dim(values, {{copyValue(name.str())}, {copyValue(values.item(0L, false))}});
    values.set(0, 42);
    EXPECT_EQ(values.get(name).toInt(), 1);
    typephp_assign_string_dim(values, {{copyValue(name.str())}, {copyValue(values)}});
    EXPECT_EQ(Array(values.get(name)).get(name).toInt(), 1);
}

TEST(array_hotpaths, direct_writes_preserve_cow_and_typed_references) {
    eval(R"PHP(
        class DimStoreHolder { public string $text = 'before'; }
        $holder = new DimStoreHolder;
        $GLOBALS['dim_store_refs'] = ['text' => &$holder->text, 'plain' => 'old'];
    )PHP");
    Array source(global("dim_store_refs"));
    Array copy(source);
    String text("text");
    String value("updated");
    typephp_assign_dim(copy, {copyValue(value)}, String("plain"));
    EXPECT_EQ(source.get("plain").toStdString(), "old");
    typephp_assign_string_dim(copy, {{copyValue(text.str())}, {copyValue(value)}});
    EXPECT_EQ(source.get(text).toStdString(), "updated");
    try {
        typephp_assign_dim(copy, {copyValue(Array{})}, text);
        FAIL() << "expected typed reference validation";
    } catch (zend_object *) {
        EXPECT_TRUE(catchException().instanceOf("TypeError"));
    }
    EXPECT_EQ(source.get(text).toStdString(), "updated");
}

TEST(array_hotpaths, direct_writes_install_before_throwing_destructor_reentry) {
    eval(R"PHP(
        class DimStoreDestructor {
            public function __destruct() {
                $GLOBALS['dim_store_seen'] = $GLOBALS['dim_store_array']['slot'];
                $GLOBALS['dim_store_array'] = ['replaced' => true];
                throw new RuntimeException('reentrant');
            }
        }
        $GLOBALS['dim_store_array'] = ['slot' => new DimStoreDestructor];
    )PHP");
    Variant values(global("dim_store_array").direct_ptr(), Ctor::Indirect);
    String key("slot");
    try {
        typephp_assign_string_dim(values, {{copyValue(key.str())}, {copyValue(String("installed"))}});
        FAIL() << "expected destructor exception";
    } catch (zend_object *) {
        EXPECT_TRUE(catchException().instanceOf("RuntimeException"));
    }
    EXPECT_EQ(global("dim_store_seen").toStdString(), "installed");
    EXPECT_TRUE(Array(values).get("replaced").toBool());
}

TEST(array_hotpaths, compound_concat_separates_arrays_and_handles_a_shared_suffix) {
    String key("body");
    Array values;
    values.set(key, String("text"));
    Array copy(values);
    auto suffix = copyValue(values.item(key, false));
    typephp_concat_dim<true>(values, key, suffix);
    EXPECT_EQ(values.get(key).toStdString(), "texttext");
    EXPECT_EQ(copy.get(key).toStdString(), "text");
    EXPECT_EQ(suffix.toStdString(), "text");
    typephp_concat_dim(values, key, suffix);
    EXPECT_EQ(values.get(key).toStdString(), "texttexttext");
}

TEST(array_hotpaths, compound_concat_preserves_typed_reference_constraints) {
    Array values(eval(R"PHP(
        $holder = new class { public int $number = 42; public string $label = 'start'; };
        return ['number' => &$holder->number, 'label' => &$holder->label, 'owner' => $holder];
    )PHP"));
    Array copy(values);
    String suffix("!");
    typephp_concat_dim<true>(values, String("label"), suffix);
    EXPECT_EQ(copy.get("label").toStdString(), "start!");
    try {
        typephp_concat_dim<true>(values, String("number"), suffix);
        FAIL() << "expected typed reference validation";
    } catch (zend_object *) {
        EXPECT_TRUE(catchException().instanceOf("TypeError"));
    }
    EXPECT_EQ(values.get("number").toInt(), 42);
}

TEST(array_hotpaths, mixed_offsets_snapshot_before_overwriting_the_key_or_source) {
    Variant original("before");
    auto ref = original.toReference();
    Array values;
    values.set(String("01"), ref);
    Variant key("01");
    typephp_read_dim_into(key, values, key);
    ref = Variant("after");
    EXPECT_EQ(key.toStdString(), "before");

    Variant root(Array(ArrayList{String("zero"), String("one")}));
    typephp_read_dim_into(root, root, Variant("1"));
    EXPECT_EQ(root.toStdString(), "one");
}

TEST(array_hotpaths, mixed_offsets_keep_destination_views_and_normalize_fallback_keys) {
    Array values(ArrayList{String("zero"), String("one")});
    Variant target;
    auto ref = target.toReference();
    typephp_read_dim_into(ref, values, Variant(0));
    EXPECT_EQ(target.toStdString(), "zero");
    Array slots(ArrayList{0});
    Variant view = slots.item(0L, true);
    typephp_read_dim_into(view, values, Variant(true));
    EXPECT_EQ(slots.get(0UL).toStdString(), "one");
    Variant result;
    typephp_read_dim_into(result, values, Variant(true));
    EXPECT_EQ(result.toStdString(), "one");
}

TEST(array_hotpaths, counted_reduction_retries_without_mutating_locals) {
    Array values(ArrayList{2, 3});
    Int total = 5;
    Int index = ZEND_LONG_MAX / 3;
    Variant last(91);
    EXPECT_FALSE(typephp_try_sum_counted<detail::intMulOverflow>(values, total, last, index));
    EXPECT_EQ(index, ZEND_LONG_MAX / 3);
    EXPECT_EQ(total, 5);
    EXPECT_EQ(last.toInt(), 91);

    Array zero(ArrayList{0});
    index = ZEND_LONG_MAX;
    EXPECT_FALSE(typephp_try_sum_counted<detail::intMulOverflow>(zero, total, last, index));
    EXPECT_EQ(index, ZEND_LONG_MAX);
    EXPECT_EQ(total, 5);
    EXPECT_EQ(last.toInt(), 91);

    index = -1;
    EXPECT_TRUE(typephp_try_sum_counted<detail::intMulOverflow>(values, total, last, index));
    EXPECT_EQ(index, 1);
    EXPECT_EQ(total, 3);
    EXPECT_EQ(last.toInt(), 3);
}

TEST(array_hotpaths, key_length_reduction_handles_integer_keys_and_retries_on_overflow) {
    Int total = 5;
    Variant key("original"), last(91);
    Array values;
    values.assignInteger(String("x"), 2);
    values.assignInteger(String("yz"), ZEND_LONG_MAX);
    EXPECT_FALSE(typephp_try_sum_associative<detail::intAddOverflow>(values, total, last, &key));
    EXPECT_EQ(total, 5);
    EXPECT_EQ(key.toStdString(), "original");
    EXPECT_EQ(last.toInt(), 91);

    values.assignInteger(String("yz"), 3);
    values.assignInteger(21L, 2);
    EXPECT_TRUE(typephp_try_sum_associative<detail::intAddOverflow>(values, total, last, &key));
    EXPECT_EQ(total, 17);
    EXPECT_EQ(key.toInt(), 21);
    EXPECT_EQ(last.toInt(), 2);
    EXPECT_EQ(typephp_integer_length(ZEND_LONG_MIN), sizeof(zend_long) == 8 ? 20 : 11);
    EXPECT_EQ(typephp_integer_length(-10), 3);
    EXPECT_EQ(typephp_integer_length(0), 1);
}

TEST(array_hotpaths, counted_offsets_use_element_count_and_preserve_holes) {
    Array values(ArrayList{4, 9, 3});
    values.offsetUnset(Variant(1));
    auto *slot = typephp_probe_count_offset(values, values, 1);
    ASSERT_NE(slot, nullptr);
    EXPECT_EQ(slot, php::undef());
    Int sum = 10;
    Int cursor = 0;
    EXPECT_FALSE(typephp_try_sum_range(values, cursor, values, sum));
    EXPECT_EQ(cursor, 0);
    EXPECT_EQ(sum, 10);

    Array sparse;
    sparse.assignInteger(-1L, 5);
    sparse.assignInteger(8L, 12);
    slot = typephp_probe_count_offset(sparse, sparse, 3);
    ASSERT_NE(slot, nullptr);
    ASSERT_EQ(Z_TYPE_P(slot), IS_LONG);
    EXPECT_EQ(Z_LVAL_P(slot), 5);
}

TEST(array_hotpaths, cast_lengths_commit_only_after_success) {
    Variant minimum(ZEND_LONG_MIN);
    auto length = typephp_cast_length(minimum.const_ptr());
    EXPECT_TRUE(length.valid);
    EXPECT_EQ(length.value, static_cast<Int>(std::to_string(ZEND_LONG_MIN).size()));
    Array values(ArrayList{-11, 0, String("a\0b", 3)});
    Int total = ZEND_LONG_MAX - 4;
    Variant last("original");
    EXPECT_FALSE(typephp_try_sum_lengths(values, total, last));
    EXPECT_EQ(total, ZEND_LONG_MAX - 4);
    EXPECT_EQ(last.toStdString(), "original");
    total = 4;
    EXPECT_TRUE(typephp_try_sum_lengths(values, total, last));
    EXPECT_EQ(total, 11);
    EXPECT_EQ(last.toStdString(), std::string("a\0b", 3));
    values.append(false);
    EXPECT_FALSE(typephp_try_sum_lengths(values, total, last));
    EXPECT_EQ(total, 11);
    EXPECT_EQ(last.toStdString(), std::string("a\0b", 3));
}

TEST(array_hotpaths, row_index_and_group_preserve_order_and_normalize_keys) {
    Array rows;
    rows.set(String("first"), Array(ArrayList{String("7"), String("first")}));
    rows.set(String("second"), Array(ArrayList{String("07"), String("other")}));
    rows.set(String("last"), Array(ArrayList{7, String("last")}));
    Variant last("before");
    auto index = Array::emptyValue();
    ASSERT_TRUE(typephp_try_index_rows(rows, last, index, Int{0}));
    EXPECT_EQ(index.count(), 2U);
    EXPECT_EQ(Array(index.get(7UL)).get(1UL).toStdString(), "last");
    EXPECT_EQ(Array(index.get("07")).get(1UL).toStdString(), "other");
    EXPECT_EQ(Array(last).get(1UL).toStdString(), "last");

    auto groups = Array::emptyValue();
    ASSERT_TRUE(typephp_try_group_rows(rows, last, groups, Int{0}, Int{1}));
    Array group(groups.get(7UL));
    ASSERT_EQ(group.count(), 2U);
    EXPECT_EQ(group.get(0UL).toStdString(), "first");
    EXPECT_EQ(group.get(1UL).toStdString(), "last");
    EXPECT_EQ(Array(groups.get("07")).get(0UL).toStdString(), "other");
}

TEST(array_hotpaths, failed_row_projection_leaves_both_outputs_untouched) {
    Array rows;
    rows.append(Array(ArrayList{1, String("first")}));
    rows.append(Array(ArrayList{1}));
    Variant last("before");
    auto output = Array::emptyValue();
    EXPECT_FALSE(typephp_try_group_rows(rows, last, output, Int{0}, Int{1}));
    EXPECT_FALSE(typephp_try_index_rows(rows, last, output, Int{0}, Int{1}));
    EXPECT_EQ(output.count(), 0U);
    EXPECT_EQ(last.toStdString(), "before");

    rows.append(Array(ArrayList{false, String("last")}));
    EXPECT_FALSE(typephp_try_index_rows(rows, last, output, Int{0}));
    EXPECT_FALSE(typephp_try_group_rows(rows, last, output, Int{0}));
    EXPECT_EQ(output.count(), 0U);
    EXPECT_EQ(last.toStdString(), "before");

    Array valid;
    valid.append(Array(ArrayList{1, 2}));
    output.append(42);
    EXPECT_FALSE(typephp_try_group_rows(valid, last, output, Int{0}));
    EXPECT_EQ(output.get(0UL).toInt(), 42);
    EXPECT_EQ(last.toStdString(), "before");
}

TEST(array_hotpaths, reference_updates_validate_before_commit_and_keep_the_final_binding) {
    Array items(ArrayList{1, 2, 3});
    Array snapshot(items);
    Reference target;
    ASSERT_TRUE(typephp_try_update_references<false>(items, target, 4));
    EXPECT_EQ(target.toInt(), 7);
    target = Variant(12);
    EXPECT_EQ(items.get(2L).toInt(), 12);
    EXPECT_EQ(snapshot.get(2L).toInt(), 3);
    EXPECT_FALSE(typephp_try_update_references<true>(items, target, 1));
    EXPECT_EQ(items.get(0L).toInt(), 5);

    Array overflow(ArrayList{1, ZEND_LONG_MAX});
    EXPECT_FALSE(typephp_try_update_references<false>(overflow, target, 1));
    EXPECT_EQ(overflow.get(0L).toInt(), 1);
    EXPECT_EQ(target.toInt(), 12);
}

TEST(array_hotpaths, isset_ranges_stop_at_holes_and_nulls_without_partial_sums) {
    Array values(ArrayList{1, 2, 3, 4});
    values.offsetUnset(Variant(1));
    Int cursor = 0, sum = 5;
    EXPECT_FALSE(typephp_try_sum_isset(values, cursor, sum));
    EXPECT_EQ(cursor, 0);
    EXPECT_EQ(sum, 5);
    cursor = 2;
    EXPECT_TRUE(typephp_try_sum_isset(values, cursor, sum));
    EXPECT_EQ(cursor, 4);
    EXPECT_EQ(sum, 12);
}
