#include <typephp_resolved_call.h>

#include <exception>

namespace typephp_detail {

using php::ArgList;
using php::Args;
using php::Array;
using php::copyValue;
using php::Ctor;
using php::FixedArgs;
using php::Object;
using php::String;
using php::throwError;
using php::throwErrorIfOccurred;
using php::Variant;

namespace {

zend_function *resolveStaticMethod(zend_function *caller,
                                   zend_class_entry *lookup_class,
                                   zend_object *receiver,
                                   zend_string *method) {
    // Use a fresh lookup context for each call: custom handlers may re-enter.
    // Both lexical visibility and the current receiver affect Zend's lookup.
    zend_execute_data frame{};
    uint32_t flags = ZEND_CALL_TOP_FUNCTION;
    void *object_or_scope = lookup_class;
    if (receiver != nullptr) {
        flags |= ZEND_CALL_HAS_THIS;
        object_or_scope = receiver;
    }
    zend_vm_init_call_frame(&frame, flags, caller, 0, object_or_scope);
    zend_function lookup_caller{};
    if (ZEND_USER_CODE(frame.func->type)) {
        // This is a lookup context, not an executing PHP opcode. Exposing a
        // user-function frame without an opline crashes exception backtraces.
        // Keep its lexical metadata in an internal frame instead; never
        // modify the caller's persistent function or borrow its live opline.
        lookup_caller.common.type = ZEND_INTERNAL_FUNCTION;
        lookup_caller.common.fn_flags =
            frame.func->common.fn_flags & (ZEND_ACC_STATIC | ZEND_ACC_PUBLIC | ZEND_ACC_PROTECTED | ZEND_ACC_PRIVATE);
        lookup_caller.common.function_name = frame.func->common.function_name;
        lookup_caller.common.scope = frame.func->common.scope;
        frame.func = &lookup_caller;
    }
    zend_execute_data *previous = EG(current_execute_data);
    frame.prev_execute_data = previous;
    zend_function *function = nullptr;
    std::exception_ptr failure;
    EG(current_execute_data) = &frame;
    zend_try {
        try {
            function = lookup_class->get_static_method != nullptr
                           ? lookup_class->get_static_method(lookup_class, method)
                           : zend_std_get_static_method(lookup_class, method, nullptr);
        } catch (...) {
            // Leave zend_try normally so its bailout pointer is restored too.
            failure = std::current_exception();
        }
    }
    zend_catch {
        EG(current_execute_data) = previous;
        zend_bailout();
    }
    zend_end_try();
    EG(current_execute_data) = previous;
    if (failure) {
        std::rethrow_exception(failure);
    }
    return function;
}

}  // namespace

ResolvedMethodCall::ResolvedMethodCall() = default;

Variant ResolvedMethodCall::invoke(uint32_t count, zval *params, zend_array *named_args) {
    Variant result;
    zend_fcall_info call{};
    call.size = sizeof(call);
    ZVAL_UNDEF(&call.function_name);
    call.object = cache_.object;
    call.retval = result.ptr();
    call.param_count = count;
    call.params = params;
    call.named_params = named_args;
    // Zend clears function_handler when it consumes a magic trampoline.
    zend_call_function(&call, &cache_);
    throwErrorIfOccurred();
    return result;
}

Variant ResolvedMethodCall::callImpl(uint32_t count, zval *params, zend_array *named_args) {
    if (UNEXPECTED(cache_.function_handler == nullptr)) {
        throwError("Resolved method target is empty or has already been consumed");
        return {};
    }
    if (UNEXPECTED(cache_.function_handler->common.fn_flags & ZEND_ACC_CALL_VIA_TRAMPOLINE)) {
        // __call/__callStatic receive values, even when the lexical
        // declaration led the compiler to prepare a reference argument.
        Args values;
        for (uint32_t i = 0; i < count; ++i) {
            const zval *value = &params[i];
            ZVAL_DEREF(value);
            values.append(value);
        }
        Array named_values;
        if (named_args != nullptr) {
            zend_string *key;
            zval *value;
            ZEND_HASH_FOREACH_STR_KEY_VAL(named_args, key, value) {
                named_values.setValue(String(key), copyValue(Variant(value, Ctor::CopyRef)));
            }
            ZEND_HASH_FOREACH_END();
        }
        return invoke(count, values.ptr(), named_args == nullptr ? nullptr : named_values.array());
    }
    return invoke(count, params, named_args);
}

ResolvedMethodCall::ResolvedMethodCall(ResolvedMethodCall &&other) noexcept
    : cache_(other.cache_), method_(std::move(other.method_)) {
    other.cache_ = {};
}

ResolvedMethodCall::~ResolvedMethodCall() {
    reset();
}

void ResolvedMethodCall::reset() noexcept {
    auto cache = cache_;
    cache_ = {};
    // Unlike zend_fcc_dtor(), this also accepts a consumed trampoline.
    if (cache.object != nullptr) {
        OBJ_RELEASE(cache.object);
    }
    if (cache.function_handler != nullptr) {
        zend_release_fcall_info_cache(&cache);
    }
    if (cache.closure != nullptr) {
        OBJ_RELEASE(cache.closure);
    }
}

void ResolvedMethodCall::resolveLateStatic(zend_class_entry *lookup_class,
                                           const Variant &method,
                                           zend_function *caller,
                                           const Object &this_) {
    // Capture a property/array name before lookup can invoke user code.
    Variant name = copyValue(method);
    // Direct TypePHP calls may use an Object as the called-class carrier
    // even in a static method. The caller's flags decide whether $this
    // exists, rather than the representation of that carrier alone.
    Object receiver = caller != nullptr && !(caller->common.fn_flags & ZEND_ACC_STATIC) && this_.isObject()
                          ? Object{this_}
                          : Object{};
    reset();
    if (UNEXPECTED(caller == nullptr || caller->common.scope == nullptr || lookup_class == nullptr)) {
        throwError("Late static method lookup requires a class and a valid caller scope");
        return;
    }
    if (UNEXPECTED(!name.isString())) {
        throwError("Method name must be a string");
        return;
    }
    method_ = std::move(name);
    zend_function *function = resolveStaticMethod(
        caller, lookup_class, receiver.isObject() ? receiver.object() : nullptr, Z_STR_P(method_.unwrap_ptr()));
    throwErrorIfOccurred();
    if (UNEXPECTED(function == nullptr)) {
        throwError("Call to undefined method %s::%s()", ZSTR_VAL(lookup_class->name), method_.toCString());
        return;
    }
    if (!(function->common.fn_flags & ZEND_ACC_STATIC)) {
        if (UNEXPECTED(!receiver.isObject() || !instanceof_function(receiver.ce(), lookup_class))) {
            zend_fcall_info_cache rejected{};
            rejected.function_handler = function;
            zend_release_fcall_info_cache(&rejected);
            throwError("Non-static method %s::%s() cannot be called statically",
                       ZSTR_VAL(lookup_class->name),
                       method_.toCString());
            return;
        }
        cache_.object = receiver.object();
    }
    cache_.function_handler = function;
    cache_.calling_scope = lookup_class;
    cache_.called_scope = lookup_class;
    zend_fcc_addref(&cache_);
}

Variant ResolvedMethodCall::call() {
    return callImpl(0, nullptr, nullptr);
}

Variant ResolvedMethodCall::call(Args &args, zend_array *named_args) {
    return callImpl(args.count(), args.ptr(), named_args);
}

Variant ResolvedMethodCall::call(FixedArgs args, zend_array *named_args) {
    return callImpl(args.count(), args.ptr(), named_args);
}

Variant ResolvedMethodCall::call(Array &args, zend_array *named_args) {
    Args values(args);
    return call(values, named_args);
}

Variant ResolvedMethodCall::call(const ArgList &args, zend_array *named_args) {
    Args values(args);
    return call(values, named_args);
}

}  // namespace typephp_detail

typephp_detail::ResolvedMethodCall typephp_resolve_late_static_method(zend_class_entry *lookup_class,
                                                                      const php::Variant &method,
                                                                      zend_function *caller,
                                                                      const php::Object &this_) {
    typephp_detail::ResolvedMethodCall result;
    result.resolveLateStatic(lookup_class, method, caller, this_);
    return result;
}
