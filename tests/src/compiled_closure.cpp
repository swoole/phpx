#include "phpx_test.h"
#include "phpx_helper.h"
#include <zend_closures.h>

using namespace php;

namespace {
void returnValue(zval *return_value, Variant value) {
    value.returnValueTo(return_value);
}
const CompiledClosureSignature &sumSignature() {
    static const CompiledClosureSignature signature{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try {
                auto &context = getCompiledClosureContext(execute_data, sumSignature());
                RETVAL_LONG(context.vars_.getValue<Int>(0) + getCallArg(0).toInt());
            } catch (zend_object *) {}
        }, {{"value", false, false, true}}, ClosureStrictTypes::Enabled};
    return signature;
}
const CompiledClosureSignature &snapshotSignature() {
    static const CompiledClosureSignature signature{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try {
                auto &context = getCompiledClosureContext(execute_data, snapshotSignature());
                auto value = context.vars_.getValue<Array>(0);
                value.append(9);
                returnValue(return_value, value);
            } catch (zend_object *) {}
        }, {}};
    return signature;
}
const CompiledClosureSignature &referenceSignature() {
    static const CompiledClosureSignature signature{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try {
                auto &context = getCompiledClosureContext(execute_data, referenceSignature());
                returnValue(return_value, context.vars_.get(0));
            } catch (zend_object *) {}
        }, {}};
    return signature;
}
} // namespace

TEST(compiled_closure, shared_metadata_keeps_instance_state_and_clone_alive) {
    auto left = newCompiledClosure(sumSignature(), {10});
    auto right = newCompiledClosure(sumSignature(), {20});
    const auto *left_function = zend_get_closure_method_def(left.object());
    const auto *right_function = zend_get_closure_method_def(right.object());
    ASSERT_EQ(left_function->common.arg_info, right_function->common.arg_info);
    ASSERT_TRUE(ZSTR_IS_INTERNED(left_function->common.arg_info[0].name));
    ASSERT_EQ(left({2}).toInt(), 12);
    ASSERT_EQ(right({2}).toInt(), 22);
    Object clone(left.object()->handlers->clone_obj(left.object()), Ctor::Move);
    left.unset();
    ASSERT_EQ(clone({3}).toInt(), 13);
    auto reflection = newObject("ReflectionFunction", {clone});
    auto parameters = reflection.call("getParameters").toArray();
    ASSERT_STREQ(parameters.get(0).toObject().call("getName").toCString(), "value");
}

TEST(compiled_closure, optional_named_holes_and_reference_parameters) {
    static const CompiledClosureSignature signature{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try {
                getCompiledClosureContext(execute_data, signature);
                auto value = getCallArgByRef(0);
                value = getCallArg(1, 7).toInt() + getCallArg(2, 8).toInt();
                returnValue(return_value, value);
            } catch (zend_object *) {}
        }, {{"value", true, false, true}, {"middle", false, false, false}, {"last", false, false, false}}};
    auto closure = newCompiledClosure(signature);
    Variant value(0);
    auto reference = value.toReference();
    Args positional;
    positional.append(&reference);
    Array named;
    named.set("last", 30);
    auto result = call(closure, positional, named.array());
    ASSERT_EQ(value.toInt(), 37);
    ASSERT_FALSE(result.isReference());
    result = 100;
    ASSERT_EQ(value.toInt(), 37);
}

TEST(compiled_closure, variadic_metadata_and_named_arguments) {
    static const CompiledClosureSignature signature{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try {
                getCompiledClosureContext(execute_data, signature);
                RETVAL_LONG(getCallArgNum());
            } catch (zend_object *) {}
        }, {{"first", false, false, true}, {"optional", false, false, false}, {"rest", false, true, false}}};
    auto closure = newCompiledClosure(signature);
    auto reflection = newObject("ReflectionFunction", {closure});
    ASSERT_EQ(reflection.call("getNumberOfParameters").toInt(), 3);
    ASSERT_EQ(reflection.call("getNumberOfRequiredParameters").toInt(), 1);
    ASSERT_TRUE(reflection.call("isVariadic").toBool());
    ASSERT_EQ(closure({1, 2, 3}).toInt(), 3);
}

TEST(compiled_closure, typed_capture_has_an_owning_cow_snapshot_per_call) {
    Array source{1, 2};
    auto closure = newCompiledClosure(snapshotSignature(), {source});
    source.append(3);
    ASSERT_EQ(closure().toArray().count(), 3u);
    ASSERT_EQ(closure().toArray().count(), 3u);
    ASSERT_EQ(source.count(), 3u);
    Args values{ArgList{String("old"), newObject("stdClass"), 12, 1.25, true}};
    auto string = values.getValue<String>(0);
    auto object = values.getValue<Object>(1);
    ASSERT_EQ(values.getValue<Int>(2), 12);
    ASSERT_DOUBLE_EQ(values.getValue<Float>(3), 1.25);
    ASSERT_TRUE(values.getValue<bool>(4));
    values.clear();
    ASSERT_STREQ(string.toCString(), "old");
    ASSERT_TRUE(object.isObject());
}

TEST(compiled_closure, reference_capture_is_shared_but_returned_as_value) {
    Variant value("captured");
    auto closure = newCompiledClosure(referenceSignature(), {value.toReference()});
    auto result = closure();
    ASSERT_FALSE(result.isReference());
    result = "changed";
    ASSERT_STREQ(value.toCString(), "captured");
    value = "new";
    ASSERT_STREQ(closure().toCString(), "new");
}

TEST(compiled_closure, cycles_are_visible_to_zend_gc) {
    Variant closure;
    Variant captured;
    closure = newCompiledClosure(referenceSignature(), {captured.toReference()});
    captured = closure;
    Object weak(call(Array{"WeakReference", "create"}, {closure}));
    closure.unset();
    captured.unset();
    zend_gc_collect_cycles();
    ASSERT_TRUE(weak.call("get").isNull());
}

TEST(compiled_closure, mismatched_entry_rebinding_bounds_and_exceptions_are_checked) {
    static const CompiledClosureSignature wrong{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try { getCompiledClosureContext(execute_data, sumSignature()); }
            catch (zend_object *) {}
        }, {}};
    auto bad = newCompiledClosure(wrong);
    try_call([&]() { bad(); }, "does not match");
    auto sum = newCompiledClosure(sumSignature(), {1});
    try_call([&]() { sum.call("call", {newObject("stdClass"), 2}); }, "not supported");
    auto empty = newCompiledClosure(sumSignature());
    auto *frame = EG(current_execute_data);
    try_call([&]() { empty({1}); }, "Invalid closure capture index");
    ASSERT_EQ(EG(current_execute_data), frame);
    ASSERT_EQ(sum({2}).toInt(), 3);
}

TEST(compiled_closure, bound_this_lexical_scope_and_strict_calls_are_preserved) {
    eval("class CompiledClosureParent {} class CompiledClosureChild extends CompiledClosureParent {}");
    static const CompiledClosureSignature scope_signature{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try {
                auto &context = getCompiledClosureContext(execute_data, scope_signature);
                Array result{String(zend_get_executed_scope()->name), context.this_};
                returnValue(return_value, result);
            } catch (zend_object *) {}
        }, {}};
    auto object = newObject("CompiledClosureChild");
    auto closure = newCompiledClosure(scope_signature, {}, object, getClassEntrySafe("CompiledClosureParent"));
    auto result = closure().toArray();
    ASSERT_STREQ(result.get(0).toCString(), "CompiledClosureParent");
    ASSERT_EQ(result.get(1).object(), object.object());
    static const CompiledClosureSignature strict_signature{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try {
                getCompiledClosureContext(execute_data, strict_signature);
                returnValue(return_value, call("sin", {"1"}));
            } catch (zend_object *) {}
        }, {}, ClosureStrictTypes::Enabled};
    auto strict = newCompiledClosure(strict_signature);
    try_call([&]() { strict(); }, "must be of type float");
}

TEST(compiled_closure, unbound_global_closures_need_no_carrier_and_reject_binding) {
    static const CompiledClosureSignature signature{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try {
                checkUnboundCompiledClosure(execute_data);
                checkCallArgCount(1, 1, false);
                RETVAL_LONG(toIntArgExact(getCallArgView(0), String("{closure}"), 1, String("value")) + 1);
            } catch (zend_object *) {}
        }, {{"value", false, false, true}}, ClosureStrictTypes::Enabled, false};
    auto closure = newCompiledClosure(signature);
    const auto *bound = zend_get_closure_this_ptr(closure.ptr());
    ASSERT_TRUE(bound == nullptr || Z_TYPE_P(bound) != IS_OBJECT);
    ASSERT_EQ(closure({2}).toInt(), 3);
    Object clone(closure.object()->handlers->clone_obj(closure.object()), Ctor::Move);
    closure.unset();
    ASSERT_EQ(clone({4}).toInt(), 5);
    try_call([&]() { clone({"1"}); }, "must be of type int");
    // Zend rejects rebinding a fake global closure before entering its handler.
    // Turn that warning into an exception so the refusal is explicitly checked.
    zend_error_handling handling;
    zend_replace_error_handling(EH_THROW, zend_ce_error_exception, &handling);
    try_call([&]() { clone.call("call", {newObject("stdClass"), 1}); }, "Cannot bind closure");
    zend_restore_error_handling(&handling);
    auto reflection = newObject("ReflectionFunction", {clone});
    EXPECT_TRUE(reflection.call("getClosureScopeClass").isNull());
    try_call([&]() { newCompiledClosure(signature, {1}); }, "cannot capture");
    try_call([&]() { newCompiledClosure(signature, {}, newObject("stdClass")); }, "cannot capture");
    try_call([&]() { newCompiledClosure(signature, {}, {}, zend_standard_class_def); }, "cannot capture");
}

TEST(compiled_closure, immediate_argument_views_preserve_references_and_own_string_values) {
    static const CompiledClosureSignature signature{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try {
                checkUnboundCompiledClosure(execute_data);
                checkCallArgCount(2, 2, false);
                auto string = toStringArgExact(getCallArgView(0), String("{closure}"), 1, String("first"));
                auto reference = getCallArgByRef(1);
                reference = "changed";
                returnValue(return_value, string);
            } catch (zend_object *) {}
        }, {{"first", false, false, true}, {"second", true, false, true}}, ClosureStrictTypes::Enabled, false};
    auto closure = newCompiledClosure(signature);
    Variant value("original");
    auto reference = value.toReference();
    Args args;
    args.append(&reference);
    args.append(&reference);
    ASSERT_STREQ(call(closure, args).toCString(), "original");
    ASSERT_STREQ(value.toCString(), "changed");
}

TEST(compiled_closure, return_storage_never_exports_an_indirect_view_or_reference_cell) {
    Array source{10};
    Variant indirect(zend_hash_index_find(source.array(), 0), Ctor::Indirect);
    zval returned;
    indirect.returnValueTo(&returned);
    source.set(0, 20);
    ASSERT_EQ(Z_TYPE(returned), IS_LONG);
    ASSERT_EQ(Z_LVAL(returned), 10);
    zval_ptr_dtor(&returned);

    Variant value("old");
    auto reference = value.toReference();
    Variant reference_value(reference.const_ptr(), Ctor::CopyRef);
    reference_value.returnValueTo(&returned);
    ASSERT_EQ(Z_TYPE(returned), IS_STRING);
    value = "changed";
    ASSERT_STREQ(Z_STRVAL(returned), "old");
    zval_ptr_dtor(&returned);

    Variant owned(Array{1, 2});
    owned.returnValueTo(&returned);
    ASSERT_TRUE(owned.isUndef());
    ASSERT_EQ(Z_TYPE(returned), IS_ARRAY);
    ASSERT_EQ(zend_hash_num_elements(Z_ARRVAL(returned)), 2u);
    zval_ptr_dtor(&returned);
}

TEST(compiled_closure, legacy_cpp_capturing_callbacks_keep_their_own_state_and_lifetime) {
    auto value = std::make_shared<Int>(41);
    std::weak_ptr<Int> weak = value;
    ClosureFn callback = [value](INTERNAL_FUNCTION_PARAMETERS, Object &, Args &) -> Variant { return *value + 1; };
    auto closure = newClosure(callback);
    callback = nullptr;
    value.reset();
    ASSERT_FALSE(weak.expired());
    ASSERT_EQ(closure().toInt(), 42);
    closure.unset();
    ASSERT_TRUE(weak.expired());
}

namespace {
Args *conversion_args = nullptr;
Object *conversion_weak = nullptr;
bool conversion_owner_alive = false;
zend_result reentrantCaptureCast(zend_object *, zval *result, int type) {
    conversion_args->clear();
    conversion_owner_alive = conversion_weak->call("get").isObject();
    if (type == IS_LONG) {
        ZVAL_LONG(result, 9);
    } else if (type == IS_DOUBLE) {
        ZVAL_DOUBLE(result, 9.5);
    } else if (type == _IS_BOOL) {
        ZVAL_TRUE(result);
    } else {
        return FAILURE;
    }
    return SUCCESS;
}
} // namespace

TEST(compiled_closure, typed_capture_conversion_owns_its_source_across_reentry) {
    for (int kind = 0; kind < 3; kind++) {
        auto handlers = std_object_handlers;
        handlers.cast_object = reentrantCaptureCast;
        auto object = newObject("stdClass");
        object.object()->handlers = &handlers;
        Object weak(call(Array{"WeakReference", "create"}, {object}));
        Args values{ArgList{object}};
        object.unset();
        conversion_args = &values;
        conversion_weak = &weak;
        conversion_owner_alive = false;
        if (kind == 0) {
            EXPECT_EQ(values.getValue<Int>(0), 9);
        } else if (kind == 1) {
            EXPECT_DOUBLE_EQ(values.getValue<Float>(0), 9.5);
        } else {
            EXPECT_TRUE(values.getValue<bool>(0));
        }
        EXPECT_TRUE(conversion_owner_alive);
        EXPECT_TRUE(values.empty());
        EXPECT_TRUE(weak.call("get").isNull());
    }
    conversion_args = nullptr;
    conversion_weak = nullptr;
}

namespace {
const CompiledClosureSignature &manyCapturesSignature() {
    static const CompiledClosureSignature signature{
        [](INTERNAL_FUNCTION_PARAMETERS) {
            try {
                auto &values = getCompiledClosureContext(execute_data, manyCapturesSignature()).vars_;
                Int sum = 0;
                for (size_t i = 0; i < 64; ++i) { sum += values.getValue<Int>(i); }
                auto text = values.getValue<String>(64);
                auto array = values.getValue<Array>(65);
                array.append(9);
                auto reference = values.get(66);
                auto object = values.getValue<Object>(67);
                Array result{sum, text, array, reference, object};
                result.returnValueTo(return_value);
            } catch (zend_object *) {}
        }, {}};
    return signature;
}
} // namespace
TEST(compiled_closure, trailing_captures_preserve_ownership_clone_and_late_gc_edges) {
    String text("snapshot");
    Array array{1, 2};
    Variant reference(4);
    auto object = newObject("stdClass");
    auto closure = newCompiledClosure(manyCapturesSignature(), {
        1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, text, array, reference.toReference(), object});
    Object weak_object(call(Array{"WeakReference", "create"}, {object}));
    const auto *function = zend_get_closure_method_def(closure.object());
    ASSERT_TRUE(function->common.fn_flags & ZEND_ACC_FAKE_CLOSURE);
    Object clone(closure.object()->handlers->clone_obj(closure.object()), Ctor::Move);
    closure.unset();
    text = "changed";
    array.append(3);
    reference = 7;
    object.unset();
    {
        auto result = clone().toArray();
        ASSERT_EQ(result.get(0).toInt(), 2080);
        ASSERT_STREQ(result.get(1).toCString(), "snapshot");
        ASSERT_EQ(result.get(2).toArray().count(), 3u);
        ASSERT_EQ(result.get(3).toInt(), 7);
        ASSERT_EQ(result.get(4).object(), weak_object.call("get").object());
    }
    ASSERT_EQ(clone().toArray().get(2).toArray().count(), 3u);
    // The cycle is in the final slot, after more than one cache line of captures.
    weak_object.call("get").toObject().set("cycle", clone);
    Object weak_closure(call(Array{"WeakReference", "create"}, {clone}));
    clone.unset();
    reference.unset();
    zend_gc_collect_cycles();
    ASSERT_TRUE(weak_closure.call("get").isNull());
    ASSERT_TRUE(weak_object.call("get").isNull());
}

TEST(compiled_closure, recovery_matches_types_not_captures_or_parameter_names) {
    static const CompiledClosureSignature typed{
        [](INTERNAL_FUNCTION_PARAMETERS) { RETVAL_LONG(7); },
        {{"x", false, false, true, MAY_BE_STRING}, {"n", true, false, true, MAY_BE_LONG}},
        ClosureStrictTypes::Enabled, false, MAY_BE_LONG};
    auto fn = newCompiledClosure(typed);
    ClosureSignature signature(MAY_BE_LONG, {{MAY_BE_STRING, false}, {MAY_BE_LONG, true}});
    ASSERT_EQ(signature.check(fn).object(), fn.object());
    auto reflection = newObject("ReflectionFunction", {fn});
    ASSERT_EQ(reflection.call("getReturnType").toObject().call("getName").toString(), "int");
    auto params = reflection.call("getParameters").toArray();
    ASSERT_EQ(params.get(0).toObject().call("getType").toObject().call("getName").toString(), "string");
    ClosureSignature wrong_ref(MAY_BE_LONG, {{MAY_BE_STRING, false}, {MAY_BE_LONG, false}});
    ClosureSignature wrong_type(MAY_BE_LONG, {{MAY_BE_LONG, false}, {MAY_BE_LONG, true}});
    ClosureSignature wrong_result(MAY_BE_BOOL, {{MAY_BE_STRING, false}, {MAY_BE_LONG, true}});
    try_call([&]() { wrong_ref.check(fn); }, "matching std::func");
    try_call([&]() { wrong_type.check(fn); }, "matching std::func");
    try_call([&]() { wrong_result.check(fn); }, "matching std::func");
    try_call([&]() { signature.check(newCompiledClosure(sumSignature(), {1})); }, "matching std::func");
}

TEST(compiled_closure, recovery_verifies_php_closures_and_rejects_erased_declarations) {
    ClosureSignature signature(MAY_BE_LONG, {{MAY_BE_STRING, false}});
    auto php_fn = eval("return fn(string $text): int => strlen($text);");
    ASSERT_EQ(signature.check(php_fn)({"hello"}).toInt(), 5);
    for (const auto *source : {
             "return fn($s): int => 1;", "return fn(string $s) => 1;",
             "return fn(?string $s): int => 1;", "return fn(string &$s): int => 1;",
             "return fn(string $s = ''): int => 1;", "return fn(string ...$s): int => 1;",
             "return strlen(...);", "return 'strlen';", "return new stdClass;"}) {
        auto value = eval(source);
        try_call([&]() { signature.check(value); }, "matching std::func");
    }
    auto mixed = eval("return fn(mixed $x): mixed => $x;");
    ClosureSignature any(MAY_BE_ANY, {{MAY_BE_ANY, false}});
    ASSERT_EQ(any.check(mixed).object(), mixed.toObject().object());
    try_call([&]() { any.check(eval("return fn($x): mixed => $x;")); }, "matching std::func");
}

TEST(compiled_closure, recovery_preserves_zero_argument_legacy_closures) {
    ClosureFn callback = [](INTERNAL_FUNCTION_PARAMETERS, Object &, Args &) -> Variant { return 42; };
    auto fn = newClosureWithParameters(callback, {}, {}, nullptr, {}, ClosureStrictTypes::Enabled, MAY_BE_LONG);
    ClosureSignature signature(MAY_BE_LONG, {});
    auto copy = signature.check(fn);
    fn.unset();
    ASSERT_EQ(copy().toInt(), 42);
    try_call([&]() { signature.check(newClosure(callback)); }, "matching std::func");
}
