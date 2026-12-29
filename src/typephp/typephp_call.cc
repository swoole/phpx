#include <typephp_helper.h>
#ifndef PHPX_NANO
#include <zend_observer.h>
extern "C" {
#include <ext/pcre/php_pcre.h>
#include <ext/standard/basic_functions.h>
}
#endif

namespace {

constexpr uint32_t NON_CACHEABLE_CALL_FLAGS = ZEND_ACC_CALL_VIA_TRAMPOLINE | ZEND_ACC_NEVER_CACHE;

void freeCallCacheEntry(zval *value) {
    efree(Z_PTR_P(value));
}

zend_fcall_info_cache *copyCallCacheEntry(const zend_fcall_info_cache &cache) {
    auto *copy = static_cast<zend_fcall_info_cache *>(emalloc(sizeof(cache)));
    *copy = cache;
    return copy;
}

php::Variant invokeResolved(const php::Variant &callable,
                            zend_object *object,
                            zend_fcall_info_cache *cache,
                            uint32_t param_count,
                            zval *params,
                            zend_array *named_args) {
    php::Variant retval{};
    zend_fcall_info fci{};
    fci.size = sizeof(fci);
    fci.object = object;
    // A callable may come from an array/property/reference expression and
    // therefore be represented by an IS_INDIRECT/IS_REFERENCE wrapper.
    // zend_is_callable_ex() and the call frame must observe the same
    // dereferenced value.
    php::zval_copy_value(&fci.function_name, callable.unwrap_ptr());
    fci.retval = retval.ptr();
    fci.param_count = param_count;
    fci.params = params;
    fci.named_params = named_args;
    zend_call_function(&fci, cache);
    php::throwErrorIfOccurred();
    return retval;
}

php::Variant invokeCached(const php::Variant &callable,
                          zend_object *object,
                          zend_fcall_info_cache *cache,
                          uint32_t param_count,
                          zval *params,
                          zend_array *named_args) {
    // A trampoline forwards inaccessible/missing method calls to __call().
    // Its arguments are always passed by value, even when a statically known
    // protected declaration led TypePHP to prepare a reference for a possible
    // compatible public override. Dereference copies here after resolving the
    // actual runtime callable so the override and __call() paths can share one
    // compiled call site without leaking references into __call() arguments.
    if (UNEXPECTED(cache->function_handler->common.fn_flags & ZEND_ACC_CALL_VIA_TRAMPOLINE)) {
        php::Args trampoline_params;
        for (uint32_t i = 0; i < param_count; i++) {
            const zval *param = &params[i];
            ZVAL_DEREF(param);
            trampoline_params.append(param);
        }
        params = trampoline_params.ptr();

        if (named_args != nullptr) {
            php::Array trampoline_named_args;
            zend_string *key;
            zval *value;
            ZEND_HASH_FOREACH_STR_KEY_VAL(named_args, key, value) {
                ZEND_ASSERT(key != nullptr);
                trampoline_named_args.setValue(php::String(key), php::Variant(value, php::Ctor::CopyRef));
            }
            ZEND_HASH_FOREACH_END();
            return invokeResolved(
                callable,
                object,
                cache,
                param_count,
                params,
                trampoline_named_args.array());
        }

        return invokeResolved(callable, object, cache, param_count, params, nullptr);
    }

    return invokeResolved(callable, object, cache, param_count, params, named_args);
}

zend_fcall_info_cache resolveCallable(const php::Variant &callable,
                                      zend_object *object,
                                      const php::CallableScope *scope = nullptr) {
    zend_fcall_info_cache cache{};
    char *error = nullptr;
    bool is_callable = scope == nullptr
        ? zend_is_callable_ex(NO_CONST_V(callable), object, 0, nullptr, &cache, &error)
        : scope->resolve(NO_CONST_V(callable), object, &cache, &error);
    if (UNEXPECTED(!is_callable)) {
        auto *callable_name = zend_get_callable_name_ex(NO_CONST_V(callable), object);
        zend_throw_error(nullptr,
                         "Invalid callback %s%s%s",
                         ZSTR_VAL(callable_name),
                         error == nullptr ? "" : ", ",
                         error == nullptr ? "" : error);
        if (error != nullptr) {
            efree(error);
        }
        zend_string_release_ex(callable_name, false);
        php::throwErrorIfOccurred();
    }
    return cache;
}

/**
 * Resolve `$object->$method()` with PHP's method-call semantics. The name must
 * be a string and is looked up only in the object's method table, never parsed
 * as a callable: arrays, Closures and "Class::method" must not reach
 * zend_is_callable_ex(), which would call arbitrary or parent implementations.
 */
zend_fcall_info_cache resolveMethodCallable(const php::Variant &method,
                                            zend_object *object,
                                            const php::CallableScope *scope = nullptr) {
    const zval *name = method.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(name) != IS_STRING)) {
        zend_throw_error(nullptr, "Method name must be a string");
        php::throwErrorIfOccurred();
    }
    zend_string *method_name = Z_STR_P(name);
    if (EXPECTED(memchr(ZSTR_VAL(method_name), ':', ZSTR_LEN(method_name)) == nullptr)) {
        return resolveCallable(method, object, scope);
    }

    // A method name cannot contain ':'. Only __call() may handle it, exactly
    // as ZEND_INIT_METHOD_CALL does.
    zend_object *target = object;
    zend_function *function = target->handlers->get_method(&target, method_name, nullptr);
    if (UNEXPECTED(function == nullptr)) {
        if (!EG(exception)) {
            zend_throw_error(nullptr,
                             "Call to undefined method %s::%s()",
                             ZSTR_VAL(object->ce->name),
                             ZSTR_VAL(method_name));
        }
        php::throwErrorIfOccurred();
    }
    zend_fcall_info_cache cache{};
    cache.function_handler = function;
    cache.calling_scope = target->ce;
    cache.called_scope = target->ce;
    cache.object = target;
    return cache;
}

bool resolveClosureCallable(const php::Variant &callable, zend_fcall_info_cache *cache) noexcept {
    const zval *value = callable.unwrap_ptr();
    return Z_TYPE_P(value) == IS_OBJECT && Z_OBJCE_P(value) == zend_ce_closure &&
           php::detail::resolveObjectCallable(Z_OBJ_P(value), cache);
}

bool resolveClosureMethodCallable(const php::Variant &object,
                                  const php::Variant &method,
                                  zend_fcall_info_cache *cache) noexcept {
    // Closure::__invoke is a synthetic trampoline. Resolve the actual Closure
    // function so its reference parameters and object binding are preserved.
    if (Z_OBJCE_P(object.unwrap_ptr()) != zend_ce_closure) {
        return false;
    }
    if (!method.isString()) {
        return false;
    }
    if (!zend_string_equals_literal_ci(Z_STR_P(method.unwrap_ptr()), "__invoke")) {
        return false;
    }
    return resolveClosureCallable(object, cache);
}

using php::detail::hasStableMethods;
using php::detail::MethodTarget;
using php::detail::MethodTargets;

bool matchesMethod(const MethodTarget &target, zend_object *object, zend_string *name) noexcept {
    return target.ce == object->ce && zend_string_equals(target.function->common.function_name, name);
}

void bindMethod(zend_fcall_info_cache &resolved, zend_object *object, zend_function *function) noexcept {
    resolved.function_handler = function;
    resolved.calling_scope = object->ce;
    resolved.called_scope = object->ce;
    resolved.object = object;
}

// Follow ZEND_INIT_METHOD_CALL: resolve the first call in Zend and reject
// trampolines, non-cacheable functions and handlers which replaced the object.
// Variable names and array callbacks also need an exact, scope-stable binding.
bool cacheableMethod(const zend_fcall_info_cache &resolved, zend_object *object, zend_string *name, bool scoped) {
    const auto *function = resolved.function_handler;
    constexpr uint32_t excluded = NON_CACHEABLE_CALL_FLAGS | ZEND_ACC_STATIC | ZEND_ACC_CHANGED |
                                  ZEND_ACC_ABSTRACT | ZEND_ACC_CLOSURE | ZEND_ACC_DEPRECATED;
    return resolved.object == object && resolved.closure == nullptr &&
           resolved.calling_scope == object->ce && resolved.called_scope == object->ce &&
           !(function->common.fn_flags & excluded) && (scoped || (function->common.fn_flags & ZEND_ACC_PUBLIC)) &&
           function->common.function_name != nullptr && zend_string_equals(function->common.function_name, name) &&
           zend_hash_find_ptr_lc(&object->ce->function_table, name) == function;
}

template <size_t N>
bool lookupMethod(const MethodTargets<N> &cache,
                  zend_object *object,
                  zend_string *name,
                  zend_fcall_info_cache &resolved) noexcept {
    for (const auto &target : cache.entries) {
        if (matchesMethod(target, object, name)) {
            bindMethod(resolved, object, target.function);
            return true;
        }
    }
    return false;
}

template <size_t N>
void rememberMethod(MethodTargets<N> &cache, zend_object *object, zend_function *function) noexcept {
    // Keep hits read-only. Only shift the two or three entries on admission.
    for (size_t i = N - 1; i > 0; --i) {
        cache.entries[i] = cache.entries[i - 1];
    }
    cache.entries[0] = {object->ce, function};
}

// Never interpret [class, name], references, sparse arrays or qualified
// callables as simple instance method calls.
bool arrayMethod(const php::Variant &callable, zend_object *&object, zend_string *&name) noexcept {
    const zval *value = callable.unwrap_ptr();
    if (Z_TYPE_P(value) != IS_ARRAY) {
        return false;
    }
    const zend_array *pair = Z_ARR_P(value);
    if (!HT_IS_PACKED(pair) || pair->nNumUsed != 2) {
        return false;
    }
    const zval *items = pair->arPacked;
    if (Z_TYPE(items[0]) != IS_OBJECT || Z_TYPE(items[1]) != IS_STRING) {
        return false;
    }
    object = Z_OBJ(items[0]);
    name = Z_STR(items[1]);
    return hasStableMethods(object) && memchr(ZSTR_VAL(name), ':', ZSTR_LEN(name)) == nullptr;
}

bool isRelativeStaticCallable(zend_string *name) {
    const char *value = ZSTR_VAL(name);
    const size_t length = ZSTR_LEN(name);
    return (length >= 6 && zend_binary_strcasecmp(value, 6, "self::", 6) == 0) ||
           (length >= 8 && zend_binary_strcasecmp(value, 8, "parent::", 8) == 0) ||
           (length >= 8 && zend_binary_strcasecmp(value, 8, "static::", 8) == 0);
}

}  // namespace

php::Variant typephp_call_closure(const php::Variant &closure,
                                  uint32_t param_count,
                                  zval *params,
                                  zend_array *named_args) {
    zend_fcall_info_cache resolved{};
    if (UNEXPECTED(!resolveClosureCallable(closure, &resolved))) {
        if (!closure.isObject()) {
            php::throwError("call method `__invoke` on %s", closure.typeStr());
        } else {
            php::throwError("Closure::__invoke() requires a Closure receiver");
        }
        return {};
    }
    return invokeCached(closure, resolved.object, &resolved, param_count, params, named_args);
}

php::FunctionCallCacheSlot::~FunctionCallCacheSlot() {
    reset();
}

void php::FunctionCallCacheSlot::reset() noexcept {
    if (name_ != nullptr) {
        zend_string_release(name_);
        name_ = nullptr;
    }
    methods_ = {};
    if (polymorphic_cache_ != nullptr) {
        zend_hash_destroy(polymorphic_cache_);
        efree(polymorphic_cache_);
        polymorphic_cache_ = nullptr;
    }
}

php::MethodCallCacheSlot::~MethodCallCacheSlot() = default;

php::MethodCallCacheSlot &php::MethodCallCacheSlot::uncached() {
    static MethodCallCacheSlot slot;
    static const bool initialized = (slot.disabled_ = true);
    (void) initialized;
    return slot;
}

void php::MethodCallCacheSlot::reset() noexcept {
    methods_ = {};
    scoped_ = false;
}

php::Variant php::FunctionCallCacheSlot::callImpl(const Variant &func,
                                                  uint32_t param_count,
                                                  zval *params,
                                                  zend_array *named_args) {
    if (UNEXPECTED(!func.isString())) {
        zend_fcall_info_cache resolved{};
        if (EXPECTED(resolveClosureCallable(func, &resolved))) {
            return invokeCached(func, resolved.object, &resolved, param_count, params, named_args);
        }
        zend_object *object;
        zend_string *name;
        if (name_ == nullptr && arrayMethod(func, object, name)) {
            if (!lookupMethod(methods_, object, name, resolved)) {
                resolved = resolveCallable(func, nullptr);
                if (name_ == nullptr && cacheableMethod(resolved, object, name, false)) {
                    rememberMethod(methods_, object, resolved.function_handler);
                }
            }
        } else {
            resolved = resolveCallable(func, nullptr);
        }
        return invokeCached(func, resolved.object, &resolved, param_count, params, named_args);
    }

    zend_string *name = Z_STR_P(func.unwrap_ptr());
    if (polymorphic_cache_ != nullptr) {
        auto *cached = static_cast<zend_fcall_info_cache *>(zend_hash_find_ptr(polymorphic_cache_, name));
        if (EXPECTED(cached != nullptr)) {
            return invokeCached(func, nullptr, cached, param_count, params, named_args);
        }
    } else if (EXPECTED(name_ != nullptr && zend_string_equals(name_, name))) {
        return invokeCached(func, nullptr, &cache_, param_count, params, named_args);
    }

    // self/parent/static depend on the runtime called scope. Do not retain a
    // resolution which may be reused when an inherited AOT method is invoked
    // with a different late-bound class.
    if (UNEXPECTED(isRelativeStaticCallable(name))) {
        zend_fcall_info_cache resolved = resolveCallable(func, nullptr);
        return invokeCached(func, resolved.object, &resolved, param_count, params, named_args);
    }

    zend_fcall_info_cache resolved = resolveCallable(func, nullptr);
    if (EXPECTED(resolved.object == nullptr &&
                 !(resolved.function_handler->common.fn_flags & NON_CACHEABLE_CALL_FLAGS))) {
        if (name_ == nullptr && polymorphic_cache_ == nullptr) {
            name_ = zend_string_copy(name);
            cache_ = resolved;
        } else {
            if (polymorphic_cache_ == nullptr) {
                polymorphic_cache_ = static_cast<zend_array *>(emalloc(sizeof(zend_array)));
                zend_hash_init(polymorphic_cache_, 2, nullptr, freeCallCacheEntry, false);
                zend_hash_add_ptr(polymorphic_cache_, name_, copyCallCacheEntry(cache_));
                zend_string_release(name_);
                name_ = nullptr;
                methods_ = {};
            }
            zend_hash_update_ptr(polymorphic_cache_, name, copyCallCacheEntry(resolved));
        }
    }

    return invokeCached(func, resolved.object, &resolved, param_count, params, named_args);
}

php::Variant php::MethodCallCacheSlot::callImpl(
    const Variant &object, const Variant &method, uint32_t param_count, zval *params, zend_array *named_args) {
    if (UNEXPECTED(!object.isObject())) {
        php::throwError("call method `%s` on %s", method.toCString(), object.typeStr());
        return {};
    }

    zend_fcall_info_cache closure_call{};
    if (resolveClosureMethodCallable(object, method, &closure_call)) {
        return invokeCached(object, closure_call.object, &closure_call, param_count, params, named_args);
    }

    zend_object *target = Z_OBJ_P(object.unwrap_ptr());
    zend_fcall_info_cache resolved{};
    if (UNEXPECTED(!method.isString() || disabled_ || scoped_ || !hasStableMethods(target))) {
        resolved = resolveMethodCallable(method, target);
    } else {
        zend_string *name = Z_STR_P(method.unwrap_ptr());
        if (!lookupMethod(methods_, target, name, resolved)) {
            resolved = resolveMethodCallable(method, target);
            if (!scoped_ && cacheableMethod(resolved, target, name, false)) {
                rememberMethod(methods_, target, resolved.function_handler);
            }
        }
    }
    return invokeCached(method, target, &resolved, param_count, params, named_args);
}

php::Variant php::MethodCallCacheSlot::callScopedImpl(const Variant &object,
                                                      const Variant &method,
                                                      const CallableScope &scope,
                                                      uint32_t param_count,
                                                      zval *params,
                                                      zend_array *named_args) {
    if (UNEXPECTED(!object.isObject())) {
        php::throwError("call method `%s` on %s", method.toCString(), object.typeStr());
        return {};
    }
    if (UNEXPECTED(!scope.isValid())) {
        php::throwError("Explicit callable scope must not be null");
        return {};
    }

    zend_fcall_info_cache closure_call{};
    if (resolveClosureMethodCallable(object, method, &closure_call)) {
        return invokeCached(object, closure_call.object, &closure_call, param_count, params, named_args);
    }

    zend_object *target_object = Z_OBJ_P(object.unwrap_ptr());
    zend_object *scope_object = scope.thisObject();
    zend_class_entry *this_scope = scope_object == nullptr ? nullptr : scope_object->ce;
    if (UNEXPECTED(!method.isString() || disabled_ || !hasStableMethods(target_object))) {
        zend_fcall_info_cache resolved = resolveMethodCallable(method, target_object, &scope);
        return invokeCached(method, target_object, &resolved, param_count, params, named_args);
    }

    zend_string *name = Z_STR_P(method.unwrap_ptr());
    zend_fcall_info_cache resolved{};
    const auto same_scope = [&]() {
        return scoped_ && scoped_methods_.lexical == scope.lexicalScope() &&
               scoped_methods_.called == scope.calledScope() && scoped_methods_.receiver == this_scope;
    };
    if (!same_scope() || !lookupMethod(scoped_methods_.targets, target_object, name, resolved)) {
        resolved = resolveMethodCallable(method, target_object, &scope);
        if (cacheableMethod(resolved, target_object, name, true)) {
            // Resolution may re-enter this site. Check the key again before
            // inserting, and never carry targets across a visibility change.
            if (!same_scope()) {
                scoped_methods_ = {{}, scope.lexicalScope(), scope.calledScope(), this_scope};
                scoped_ = true;
            }
            rememberMethod(scoped_methods_.targets, target_object, resolved.function_handler);
        }
    }
    return invokeCached(method, target_object, &resolved, param_count, params, named_args);
}

void typephp_throw_member_call_on_non_object(const php::Variant &v, const char *method) {
    const char *type = v.isUndef() || v.isNull() ? "null" : v.typeStr();
    php::throwError("Call to a member function %s() on %s", method, type);
}

// Match an existing PHP PCRE cache entry only. A miss must call preg_match()
// with its normal frame so that compilation warnings have the right context.
// Never retain a cache pointer across calls: PCRE can evict it at any time.
php::Variant typephp_preg_match(zend_function *function, const php::String &pattern,
                                const php::Variant &subject) {
    return typephp_preg_match(function, pattern, subject, nullptr);
}

// Overwriting a previous match must not invoke destructors while PCRE
// borrows its input. Aliased or typed references also require Zend binding.
static bool plainMatchOutput(const zval *matches) {
    if (!matches) {
        return true;
    }
    const auto *old = matches;
    if (Z_ISREF_P(matches)) {
        if (Z_REFCOUNT_P(matches) != 1 || ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(matches))) {
            return false;
        }
        old = Z_REFVAL_P(matches);
    }
    if (Z_TYPE_P(old) <= IS_STRING) {
        return true;
    }
    if (Z_TYPE_P(old) != IS_ARRAY) {
        return false;
    }
    auto *table = Z_ARRVAL_P(old);
    // A failed match leaves an empty array without packed storage. There
    // are no elements to destroy, even if the table was previously mixed.
    if (zend_hash_num_elements(table) == 0) {
        return true;
    }
    if (!HT_IS_PACKED(table) || table->nNumUsed > 16) {
        return false;
    }
    for (uint32_t i = 0; i < table->nNumUsed; ++i) {
        if (Z_TYPE(table->arPacked[i]) > IS_STRING) {
            return false;
        }
    }
    return true;
}

// A cache miss must leave the output and preg_last_error() untouched.
// Borrow the subject only for a cached match that cannot call back into PHP.
static bool tryCachedMatch(zend_function *function, const php::String &pattern, zend_string *subject,
                           zval *result, zval *matches) {
#if !defined(PHPX_NANO) && PHP_VERSION_ID >= 80400 && PHP_VERSION_ID < 80600
    // pcre_get_compiled_regex_cache_ex prefixes the key for non-C locales.
    if (EXPECTED(!BG(ctype_string) && !zend_execute_internal && !ZEND_OBSERVER_ENABLED &&
                 function->type == ZEND_INTERNAL_FUNCTION && function->internal_function.module &&
                 !strcmp(function->internal_function.module->name, "pcre"))) {
        auto *entry = static_cast<pcre_cache_entry *>(zend_hash_find_ptr(&PCRE_G(pcre_cache), pattern.str()));
        if (EXPECTED(entry != nullptr && !EG(exception) && plainMatchOutput(matches))) {
            php_pcre_pce_incref(entry);
            php_pcre_match_impl(entry, subject, result, matches, false, 0, 0);
            php_pcre_pce_decref(entry);
            php::throwErrorIfOccurred();
            return true;
        }
    }
#endif
    return false;
}

bool typephp_try_preg_match(zend_function *function, const php::String &pattern, zend_string *subject,
                            zval *result, php::Reference *matches) {
    if (matches && !Z_ISREF_P(matches->const_ptr())) {
        return false;
    }
    return tryCachedMatch(function, pattern, subject, result, matches ? matches->ptr() : nullptr);
}

php::Variant typephp_preg_match(zend_function *function, const php::String &pattern,
                                const php::Variant &subject, php::Array &matches) {
    const auto *input = subject.unwrap_ptr();
    if (Z_TYPE_P(input) == IS_STRING && Z_TYPE_P(matches.ptr()) == IS_ARRAY) {
        php::Variant result;
        if (tryCachedMatch(function, pattern, Z_STR_P(input), result.ptr(), matches.ptr())) {
            return result;
        }
    }
    php::RefWrap<php::Array> bridge(matches);
    auto result = php::call(function, php::VarList{pattern, subject, &bridge.ref()});
    bridge.commit();
    return result;
}

php::Variant typephp_preg_match(zend_function *function, const php::String &pattern,
                                const php::Variant &subject, php::Reference *matches) {
    const auto *input = subject.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(input) == IS_STRING)) {
        php::Variant result;
        if (typephp_try_preg_match(function, pattern, Z_STR_P(input), result.ptr(), matches)) {
            return result;
        }
    }
    if (matches) {
        return php::call(function, php::VarList{pattern, subject, matches});
    }
    return php::call(function, php::VarList{pattern, subject});
}
