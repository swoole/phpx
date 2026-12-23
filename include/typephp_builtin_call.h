#pragma once

#include "phpx_helper.h"

#include <cstddef>
#include <zend_weakrefs.h>

#ifndef PHPX_NANO
namespace php {

// A zif_handler reads its positional zvals immediately after the ABI header.
// Keep the owning VarList in place, including during callbacks and unwinding.
// Aggregate initialization preserves the order of argument evaluation.
struct alignas(sizeof(zval)) BuiltinHeader {
    zend_execute_data data;

    // Fill every field together just before dispatch. Value-initializing the
    // entire header here would clear it before evaluating the arguments.
    BuiltinHeader() noexcept {}
};

template <size_t N>
struct BuiltinArgs final {
    BuiltinHeader header;
    VarList<N> args;
};

template <size_t N>
BuiltinArgs(BuiltinHeader, VarList<N>) -> BuiltinArgs<N>;

namespace detail {

template <size_t N>
inline bool canInvokeBuiltin(zend_function *fn, BuiltinArgs<N> &input, zend_class_entry *scope) noexcept {
    static_assert(N <= MAX_ARG_FLAG_NUM);
    constexpr uint32_t excluded = ZEND_ACC_DEPRECATED | ZEND_ACC_CALL_VIA_TRAMPOLINE |
        ZEND_ACC_CLOSURE | ZEND_ACC_RETURN_REFERENCE | ZEND_ACC_USER_ARG_INFO;
    if (UNEXPECTED(fn->type != ZEND_INTERNAL_FUNCTION || fn->common.scope != scope ||
                   (fn->common.fn_flags & excluded) || zend_execute_internal ||
                   !EG(active) || EG(exception) || EG(fake_scope))) {
        return false;
    }
    // The target PHP installation may have different arginfo from the compiler.
    for (size_t i = 0; i < N; ++i) {
        const auto *slot = input.args.values_[i].ptr();
        if (QUICK_ARG_SHOULD_BE_SENT_BY_REF(fn, i + 1)) {
            // BuiltinArrayRef already supplies an owning reference. Zend
            // still separates the array when the handler parses its arguments.
            if (UNEXPECTED(!Z_ISREF_P(slot) || Z_TYPE_P(Z_REFVAL_P(slot)) != IS_ARRAY)) {
                return false;
            }
        } else if (UNEXPECTED(Z_TYPE_P(slot) == IS_UNDEF || Z_TYPE_P(slot) >= IS_REFERENCE)) {
            return false;
        }
    }
    return true;
}

template <size_t N>
inline void invokeBuiltin(zend_function *fn, BuiltinArgs<N> &input, zval *result,
                          zend_class_entry *scope = nullptr, zend_object *receiver = nullptr) {
    static_assert(offsetof(BuiltinArgs<N>, args) == ZEND_CALL_FRAME_SLOT * sizeof(zval));
    if (UNEXPECTED(!canInvokeBuiltin(fn, input, scope))) {
        zend_call_known_function(fn, receiver, fn->common.scope, result, N, FixedArgs(input.args).ptr(), nullptr);
        throwErrorIfOccurred();
        return;
    }

    auto &call = input.header.data;
    ZVAL_NULL(result);
    call.opline = nullptr;
    call.call = nullptr;
    call.return_value = result;
    call.func = fn;
    if (receiver) {
        Z_OBJ(call.This) = receiver;
    } else {
        Z_CE(call.This) = scope;
    }
    ZEND_CALL_INFO(&call) = ZEND_CALL_TOP_FUNCTION | ZEND_CALL_DYNAMIC | (receiver ? ZEND_CALL_HAS_THIS : 0);
    ZEND_CALL_NUM_ARGS(&call) = N;
    call.prev_execute_data = EG(current_execute_data);
    call.symbol_table = nullptr;
    call.run_time_cache = nullptr;
    call.extra_named_params = nullptr;

    // Parameter errors, strictness and nested PHP callbacks need the active
    // function. Restore the caller before propagating any exception.
    {
        auto restore = make_scope_guard([caller = call.prev_execute_data]() noexcept {
            EG(current_execute_data) = caller;
        });
        EG(current_execute_data) = &call;
        fn->internal_function.handler(&call, result);
    }
    if (UNEXPECTED(zend_atomic_bool_load_ex(&EG(vm_interrupt))) &&
        zend_atomic_bool_exchange_ex(&EG(vm_interrupt), false)) {
        if (zend_atomic_bool_load_ex(&EG(timed_out))) {
            zend_timeout();
        } else if (zend_interrupt_function) {
            zend_interrupt_function(EG(current_execute_data));
        }
    }
    if (UNEXPECTED(EG(exception))) {
        auto *caller = EG(current_execute_data);
        if (caller && caller->func && ZEND_USER_CODE(caller->func->type) && caller->opline) {
            zend_rethrow_exception(caller);
        }
        throwErrorIfOccurred();
    }
}

}  // namespace detail

// Only audited internal classes with a public, non-inherited constructor.
// Keep Zend's allocation, constructor handler and failed-construction rules.
template <size_t N>
inline Object newObject(zend_class_entry *ce, BuiltinArgs<N> &&input) {
    auto *ctor = ce->constructor;
    if (UNEXPECTED(!ctor || ce->type != ZEND_INTERNAL_CLASS || ctor->common.scope != ce ||
                   !(ctor->common.fn_flags & ZEND_ACC_PUBLIC))) {
        return newObject(ce, FixedArgs(input.args));
    }
    Object object;
    if (EXPECTED(object_init_ex(object.ptr(), ce) == SUCCESS)) {
        auto *receiver = object.object();
        PHPX_TRY {
            Variant ignored;
            detail::invokeBuiltin(ctor, input, ignored.ptr(), ce, receiver);
        } PHPX_CATCH_ALL {
            zend_object_store_ctor_failed(receiver);
            PHPX_RETHROW();
        }
    }
    throwErrorIfOccurred();
    return object;
}

// The compiler has already resolved the method. Inherited implementations
// and non-object receivers need the ordinary called scope and diagnostics.
inline Variant callBuiltinMethod(Variant &receiver, zend_function *method) {
    if (UNEXPECTED(!receiver.isObject())) {
        return receiver.call(method);
    }
    if (UNEXPECTED(receiver.ce() != method->common.scope)) {
        return receiver.call(String(method->common.function_name));
    }
    BuiltinArgs<0> input{};
    Variant result;
    // A nested constructor can rebind the variable holding the receiver.
    Object owner(receiver.object());
    detail::invokeBuiltin(method, input, result.ptr(), method->common.scope, owner.object());
    return result;
}

// An inherited internal method's declaring scope can differ from the
// receiver's class. Only the exact class used for lookup may bypass dispatch.
template <size_t N>
inline Variant callBuiltinMethod(Variant &receiver, zend_class_entry *expected,
                                 zend_function *method, BuiltinArgs<N> &&input) {
    if (UNEXPECTED(!receiver.isObject() || receiver.ce() != expected)) {
        return receiver.call(String(method->common.function_name), FixedArgs(input.args));
    }
    Object owner(receiver.object());
    Variant result;
    detail::invokeBuiltin(method, input, result.ptr(), method->common.scope, owner.object());
    return result;
}

// The built-in linked lists implement both queries using the same size
// as count_elements. A subclass may override either method independently.
template <bool Empty>
inline Variant linkedListSize(Variant &receiver, zend_class_entry *expected, zend_function *method) {
    if (EXPECTED(receiver.isObject() && receiver.ce() == expected && !zend_execute_internal && !EG(exception))) {
        auto *object = receiver.object();
        auto count = object->handlers->count_elements;
        zend_long size;
        if (count && count(object, &size) == SUCCESS) {
            return Empty ? Variant(size == 0) : Variant(size);
        }
        throwErrorIfOccurred();
    }
    return receiver.call(String(method->common.function_name));
}

inline Object newStdClass(zend_class_entry *ce) {
    if (UNEXPECTED(ce != zend_standard_class_def)) {
        return newObject(ce);
    }
    Object result;
    object_init(result.ptr());
    throwErrorIfOccurred();
    return result;
}

// Both methods belong to the final built-in class. Keep all ownership
// and referent tracking inside Zend, including reuse of existing weakrefs.
inline Variant createWeakReference(zend_function *method, const Variant &target) {
    BuiltinArgs<1> input{{}, VarList{target}};
    Variant result;
    detail::invokeBuiltin(method, input, result.ptr(), zend_ce_weakref);
    return result;
}

inline Variant getWeakReference(zend_function *method, const Variant &receiver) {
    BuiltinArgs<0> input{};
    Variant result;
    detail::invokeBuiltin(method, input, result.ptr(), zend_ce_weakref, receiver.object());
    return result;
}

template <size_t N>
inline Variant call(zend_function *fn, BuiltinArgs<N> &&input) {
    Variant result;
    detail::invokeBuiltin(fn, input, result.ptr());
    return result;
}

template <size_t N>
inline String callString(zend_function *fn, BuiltinArgs<N> &&input) {
    String result;
    detail::invokeBuiltin(fn, input, result.ptr());
    if (UNEXPECTED(Z_TYPE_P(result.ptr()) != IS_STRING)) {
        return toString(static_cast<const Variant &>(result));
    }
    return result;
}

template <size_t N>
inline Array callArray(zend_function *fn, BuiltinArgs<N> &&input) {
    auto result = Array::emptyValue();
    detail::invokeBuiltin(fn, input, result.ptr());
    if (UNEXPECTED(Z_TYPE_P(result.ptr()) != IS_ARRAY)) {
        return toArray(static_cast<const Variant &>(result));
    }
    return result;
}

}  // namespace php
#endif
