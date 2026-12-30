#pragma once

#include <phpx.h>
#include <phpx_helper.h>
#include <typephp_resolved_call.h>
#include <typephp_builtin_call.h>
#include <typephp_value_capture.h>
#include <typephp_array_literal.h>
#include <typephp_array_probe.h>
#include <typephp_array_write.h>
#include <typephp_mixed_string.h>
#include <typephp_std_container.h>
#include <std/core.h>
#include <std/math.h>

#include <zend_attributes.h>
#include <zend_call_stack.h>
#include <zend_closures.h>
#include <zend_observer.h>
#include <cstddef>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <functional>
#include <type_traits>
#include <utility>
#include <string_view>

// Generic Zend/PHPX wrappers belong to namespace php. Helpers implementing
// TypePHP-only semantics use the typephp_ prefix. A global php_* helper can
// collide with the compiled symbol of a user-defined global PHP function.

#if defined(_WIN32)
#define TYPEPHP_SYMBOL_EXPORT __declspec(dllexport)
#define TYPEPHP_SYMBOL_IMPORT __declspec(dllimport)
#elif defined(__GNUC__) && __GNUC__ >= 4
#define TYPEPHP_SYMBOL_EXPORT __attribute__((visibility("default")))
#define TYPEPHP_SYMBOL_IMPORT __attribute__((visibility("default")))
#else
#define TYPEPHP_SYMBOL_EXPORT
#define TYPEPHP_SYMBOL_IMPORT
#endif

using typephp_attribute_value_factory = php::Var (*)(php::Bool describe);

// A non-escaping closure can take its own callable as an extra argument.
// Keep Zend's native stack check even though no Zend call frame is built.
template <typename Body>
struct TypePhpRecursiveClosure {
    Body body;

    template <typename... Args>
    php::Variant operator()(Args &&...args) {
#ifdef ZEND_CHECK_STACK_LIMIT
        if (UNEXPECTED(zend_call_stack_overflowed(EG(stack_limit)))) {
            zend_call_stack_size_error();
            php::throwErrorIfOccurred();
        }
#endif
        return body(*this, std::forward<Args>(args)...);
    }
};
template <typename Body>
TypePhpRecursiveClosure(Body) -> TypePhpRecursiveClosure<Body>;

// Match toArray's standard property-table path without pinning the object
// for a keyword call when the class has no such method.
static inline php::Array typephp_object_array(const php::Variant &value) {
    const auto *source = value.const_ptr();
    if (Z_TYPE_P(source) == IS_OBJECT && !EG(exception)) {
        auto *object = Z_OBJ_P(source);
        if (!object->properties && !object->handlers->get_properties_for &&
            object->handlers->get_properties == zend_std_get_properties && object->ce != zend_ce_closure &&
            !(OBJ_EXTRA_FLAGS(object) & (IS_OBJ_LAZY_UNINITIALIZED | IS_OBJ_LAZY_PROXY)) &&
            !zend_hash_str_exists(&object->ce->function_table, ZEND_STRL("toarray"))) {
            return php::Array::adoptArray(zend_std_build_object_properties_array(object));
        }
    }
    return php::toArray(value);
}

/** Direct trait-use metadata emitted for one TypePHP class or trait. */
struct typephp_trait_metadata_entry {
    std::string_view name;
    const std::string_view *traits;
    size_t trait_count;
    bool is_trait;
};

/**
 * Register immutable TypePHP trait-use metadata for one extension module.
 *
 * TypePHP traits remain compile-time AST templates and deliberately have no
 * zend_class_entry. This side table lets SPL class_uses() recover their direct
 * trait list without exposing incomplete runtime trait classes.
 */
PHPX_API zend_result typephp_register_trait_metadata(int module_number,
                                                     const typephp_trait_metadata_entry *entries,
                                                     size_t entry_count) noexcept;

/** Remove every trait metadata entry owned by an extension module. */
PHPX_API void typephp_unregister_trait_metadata(int module_number) noexcept;

/** Mark one persistent attribute argument for request-time value materialization. */
PHPX_API void typephp_attribute_set_lazy_value_argument(zend_attribute *attribute,
                                                        uint32_t argument_index,
                                                        typephp_attribute_value_factory factory);

/** Install/uninstall TypePHP's ReflectionAttribute lazy-argument handlers. */
PHPX_API zend_result typephp_install_reflection_attribute_handlers();
PHPX_API void typephp_uninstall_reflection_attribute_handlers();

/** Attach TypePHP-lowered concrete hooks to an internal class property. */
PHPX_API void typephp_register_property_hooks(zend_class_entry *class_entry,
                                              zend_property_info *property_info,
                                              std::string_view getter,
                                              std::string_view setter);

/** Attach abstract hook metadata emitted for a TypePHP interface property. */
PHPX_API void typephp_register_abstract_property_hooks(zend_class_entry *class_entry,
                                                       zend_property_info *property_info,
                                                       bool getter,
                                                       bool setter);

/** Prepare an inherited property-info entry for a TypePHP redeclaration. */
PHPX_API void typephp_prepare_property_redeclaration(zend_class_entry *class_entry, zend_string *name);

/** Inherit hook kinds omitted by a TypePHP child property declaration. */
PHPX_API void typephp_finalize_property_hook_inheritance(zend_class_entry *class_entry);

/**
 * Resolve the hook targeted by a TypePHP parent::$property::get()/set() call.
 * Keep property alive until the returned function has been invoked because a
 * standard-property trampoline borrows its zend_string.
 */
PHPX_API zend_function *typephp_get_parent_property_hook(zend_class_entry *parent_class_entry,
                                                         const php::String &property,
                                                         zend_property_hook_kind kind);

#if defined(__GNUC__) || defined(__clang__)
#define TYPEPHP_HOT_ATTRIBUTE __attribute__((hot))
#define TYPEPHP_COLD_ATTRIBUTE __attribute__((cold))
#else
#define TYPEPHP_HOT_ATTRIBUTE
#define TYPEPHP_COLD_ATTRIBUTE
#endif

namespace php {

/**
 * Bridge a fixed TypePHP value and a Zend reference without weakening the
 * native function ABI.  Typed TypePHP functions receive T&, while dynamic PHP
 * calls still require a real zend_reference.
 *
 * A wrapper constructed from T& owns a temporary Reference.  commit() checks
 * that dynamic code did not replace the value with another PHP type before it
 * writes the value back.  A wrapper constructed from Reference uses an
 * isolated proxy and commits it after the native call.  This slower bridge is
 * reserved for dynamic/Zend boundaries; statically resolved TypePHP calls
 * pass T& directly and do not construct RefWrap.
 */
template <typename T>
class RefWrap;

namespace detail {

static inline void refWrapTypeError(const char *expected, const Variant &value) {
    zend_type_error("Typed reference expects %s, %s given", expected, value.typeStr());
    throwErrorIfOccurred();
}

static inline void refWrapEscapeError() {
    throwError("A temporary typed reference cannot escape a dynamic call");
}

static inline void refWrapConflictError(const char *expected) {
    throwError("Conflicting writes to a bridged %s reference", expected);
}

static inline bool refWrapIdentical(const Variant &left, const Variant &right) noexcept {
    return zend_is_identical(
        const_cast<zval *>(left.unwrap_ptr()),
        const_cast<zval *>(right.unwrap_ptr()));
}

static inline void commitRefWrapValue(Reference &target, const Variant &proxy) {
    // A native call can turn the proxy into a reference (e.g. foreach by
    // reference). Write its value through the original typed reference.
    target.copyFrom(proxy.unwrap_ptr());
}

// Called only after verifying that the current slot still holds the
// corresponding scalar. Property-backed references need Zend's type checks.
template <typename T>
static inline void commitRefWrapNumber(Reference &reference, T value) {
    static_assert(std::is_same_v<T, Int> || std::is_same_v<T, Float>);
    if (reference.hasTypedReference()) {
        reference = Variant(value);
    } else {
        php::move(value, reference.unwrap_ptr());
        throwErrorIfOccurred();
    }
}

static inline String copyRefWrapString(const Reference &reference) {
    if (UNEXPECTED(!reference.isString())) {
        refWrapTypeError("string", reference);
    }
    const zval *value = reference.unwrap_ptr();
    // A class-property default may point at a persistent, non-interned
    // zend_string.  A shallow proxy would let an in-place concat attempt to
    // erealloc() persistent storage with the request allocator.  The dynamic
    // Reference -> typed-ref bridge is deliberately a copy/commit path, so
    // give its proxy request-owned mutable storage.
    return String(Z_STRVAL_P(value), Z_STRLEN_P(value));
}

static inline Array copyRefWrapArray(const Reference &reference) {
    if (UNEXPECTED(!reference.isArray())) {
        refWrapTypeError("array", reference);
    }
    zval value;
    ZVAL_ARR(&value, zend_array_dup(Z_ARR_P(reference.unwrap_ptr())));
    return Array(&value, Ctor::Move);
}

}  // namespace detail

template <>
class RefWrap<Int> final {
    Int *typed_ = nullptr;
    Reference reference_;
    Int proxy_ = 0;
    Int initial_ = 0;
    bool native_to_zend_ = false;
    bool committed_ = false;

    void commitAfterException() noexcept {
        if (committed_) {
            return;
        }
        if (native_to_zend_) {
            if (reference_.isInt()) {
                *typed_ = Z_LVAL_P(reference_.unwrap_ptr());
            }
        } else if (reference_.isInt()) {
            const Int current = Z_LVAL_P(reference_.unwrap_ptr());
            const bool source_changed = current != initial_;
            const bool proxy_changed = proxy_ != initial_;
            if (proxy_changed && (!source_changed || current == proxy_)) {
                PHPX_TRY {
                    detail::commitRefWrapNumber(reference_, proxy_);
                } PHPX_CATCH_ALL {
                }
            }
        }
        committed_ = true;
    }

  public:
    explicit RefWrap(Int &value) : typed_(&value), native_to_zend_(true) {
        reference_ = Variant(value);
    }

    explicit RefWrap(Reference reference) : reference_(std::move(reference)) {
        if (UNEXPECTED(!reference_.isInt())) {
            detail::refWrapTypeError("int", reference_);
        }
        proxy_ = initial_ = Z_LVAL_P(reference_.unwrap_ptr());
        typed_ = &proxy_;
    }

    RefWrap(const RefWrap &) = delete;
    RefWrap &operator=(const RefWrap &) = delete;

    ~RefWrap() noexcept {
        commitAfterException();
    }

    Int &typed() noexcept {
        return *typed_;
    }

    Reference &ref() noexcept {
        return reference_;
    }

    void commit() {
        if (committed_) {
            return;
        }
        if (UNEXPECTED(!reference_.isInt())) {
            detail::refWrapTypeError("int", reference_);
        }
        if (native_to_zend_) {
            if (UNEXPECTED(reference_.getRefCount() != 1)) {
                detail::refWrapEscapeError();
            }
            *typed_ = Z_LVAL_P(reference_.unwrap_ptr());
        } else {
            const Int current = Z_LVAL_P(reference_.unwrap_ptr());
            const bool source_changed = current != initial_;
            const bool proxy_changed = proxy_ != initial_;
            if (UNEXPECTED(source_changed && proxy_changed && current != proxy_)) {
                detail::refWrapConflictError("int");
            }
            if (proxy_changed) {
                detail::commitRefWrapNumber(reference_, proxy_);
            }
        }
        committed_ = true;
    }
};

template <>
class RefWrap<Float> final {
    Float *typed_ = nullptr;
    Reference reference_;
    Float proxy_ = 0;
    Float initial_ = 0;
    bool native_to_zend_ = false;
    bool committed_ = false;

    void commitAfterException() noexcept {
        if (committed_) {
            return;
        }
        if (native_to_zend_) {
            if (reference_.isFloat()) {
                *typed_ = Z_DVAL_P(reference_.unwrap_ptr());
            }
        } else if (reference_.isFloat()) {
            const Float current = Z_DVAL_P(reference_.unwrap_ptr());
            const bool source_changed = current != initial_;
            const bool proxy_changed = proxy_ != initial_;
            if (proxy_changed && (!source_changed || current == proxy_)) {
                PHPX_TRY {
                    detail::commitRefWrapNumber(reference_, proxy_);
                } PHPX_CATCH_ALL {
                }
            }
        }
        committed_ = true;
    }

  public:
    explicit RefWrap(Float &value) : typed_(&value), native_to_zend_(true) {
        reference_ = Variant(value);
    }

    explicit RefWrap(Reference reference) : reference_(std::move(reference)) {
        if (UNEXPECTED(!reference_.isFloat())) {
            detail::refWrapTypeError("float", reference_);
        }
        proxy_ = initial_ = Z_DVAL_P(reference_.unwrap_ptr());
        typed_ = &proxy_;
    }

    RefWrap(const RefWrap &) = delete;
    RefWrap &operator=(const RefWrap &) = delete;

    ~RefWrap() noexcept {
        commitAfterException();
    }

    Float &typed() noexcept {
        return *typed_;
    }

    Reference &ref() noexcept {
        return reference_;
    }

    void commit() {
        if (committed_) {
            return;
        }
        if (UNEXPECTED(!reference_.isFloat())) {
            detail::refWrapTypeError("float", reference_);
        }
        if (native_to_zend_) {
            if (UNEXPECTED(reference_.getRefCount() != 1)) {
                detail::refWrapEscapeError();
            }
            *typed_ = Z_DVAL_P(reference_.unwrap_ptr());
        } else {
            const Float current = Z_DVAL_P(reference_.unwrap_ptr());
            const bool source_changed = current != initial_;
            const bool proxy_changed = proxy_ != initial_;
            if (UNEXPECTED(source_changed && proxy_changed && current != proxy_)) {
                detail::refWrapConflictError("float");
            }
            if (proxy_changed) {
                detail::commitRefWrapNumber(reference_, proxy_);
            }
        }
        committed_ = true;
    }
};

template <>
class RefWrap<Bool> final {
    Bool *typed_ = nullptr;
    Reference reference_;
    Bool proxy_ = false;
    Bool initial_ = false;
    bool native_to_zend_ = false;
    bool committed_ = false;

    void commitAfterException() noexcept {
        if (committed_) {
            return;
        }
        if (native_to_zend_) {
            if (reference_.isBool()) {
                *typed_ = reference_.toBool();
            }
        } else if (reference_.isBool()) {
            const Bool current = reference_.toBool();
            const bool source_changed = current != initial_;
            const bool proxy_changed = proxy_ != initial_;
            if (proxy_changed && (!source_changed || current == proxy_)) {
                ZVAL_BOOL(reference_.unwrap_ptr(), proxy_);
            }
        }
        committed_ = true;
    }

  public:
    explicit RefWrap(Bool &value) : typed_(&value), native_to_zend_(true) {
        reference_ = Variant(value);
    }

    explicit RefWrap(Reference reference) : reference_(std::move(reference)) {
        if (UNEXPECTED(!reference_.isBool())) {
            detail::refWrapTypeError("bool", reference_);
        }
        proxy_ = initial_ = reference_.toBool();
        typed_ = &proxy_;
    }

    RefWrap(const RefWrap &) = delete;
    RefWrap &operator=(const RefWrap &) = delete;

    ~RefWrap() noexcept {
        commitAfterException();
    }

    Bool &typed() noexcept {
        return *typed_;
    }

    Reference &ref() noexcept {
        return reference_;
    }

    void commit() {
        if (committed_) {
            return;
        }
        if (native_to_zend_) {
            if (UNEXPECTED(!reference_.isBool())) {
                detail::refWrapTypeError("bool", reference_);
            }
            if (UNEXPECTED(reference_.getRefCount() != 1)) {
                detail::refWrapEscapeError();
            }
            *typed_ = reference_.toBool();
        } else {
            if (UNEXPECTED(!reference_.isBool())) {
                detail::refWrapTypeError("bool", reference_);
            }
            const Bool current = reference_.toBool();
            const bool source_changed = current != initial_;
            const bool proxy_changed = proxy_ != initial_;
            if (UNEXPECTED(source_changed && proxy_changed && current != proxy_)) {
                detail::refWrapConflictError("bool");
            }
            if (proxy_changed) {
                ZVAL_BOOL(reference_.unwrap_ptr(), proxy_);
            }
        }
        committed_ = true;
    }
};

template <>
class RefWrap<String> final {
    String *typed_ = nullptr;
    Reference reference_;
    String proxy_;
    Variant initial_;
    bool native_to_zend_ = false;
    bool committed_ = false;

    void commitAfterException() noexcept {
        if (committed_) {
            return;
        }
        if (native_to_zend_) {
            if (reference_.isString()) {
                PHPX_TRY {
                    *typed_ = String(reference_.unwrap_ptr());
                } PHPX_CATCH_ALL {
                }
            }
        } else if (reference_.isString()) {
            const bool source_changed = !detail::refWrapIdentical(reference_, initial_);
            const bool proxy_changed = !detail::refWrapIdentical(proxy_, initial_);
            if (proxy_changed && (!source_changed || detail::refWrapIdentical(reference_, proxy_))) {
                PHPX_TRY {
                    detail::commitRefWrapValue(reference_, proxy_);
                } PHPX_CATCH_ALL {
                }
            }
        }
        committed_ = true;
    }

  public:
    explicit RefWrap(String &value) : typed_(&value), native_to_zend_(true) {
        reference_ = Variant(value);
    }

    explicit RefWrap(const Reference &reference)
        : reference_(reference),
          proxy_(detail::copyRefWrapString(reference)),
          initial_(proxy_) {
        typed_ = &proxy_;
    }

    RefWrap(const RefWrap &) = delete;
    RefWrap &operator=(const RefWrap &) = delete;

    ~RefWrap() noexcept {
        commitAfterException();
    }

    String &typed() noexcept {
        return *typed_;
    }

    Reference &ref() noexcept {
        return reference_;
    }

    void commit() {
        if (committed_) {
            return;
        }
        if (native_to_zend_) {
            if (UNEXPECTED(!reference_.isString())) {
                detail::refWrapTypeError("string", reference_);
            }
            if (UNEXPECTED(reference_.getRefCount() != 1)) {
                detail::refWrapEscapeError();
            }
            *typed_ = String(reference_.unwrap_ptr());
        } else {
            if (UNEXPECTED(!reference_.isString())) {
                detail::refWrapTypeError("string", reference_);
            }
            const bool source_changed = !detail::refWrapIdentical(reference_, initial_);
            const bool proxy_changed = !detail::refWrapIdentical(proxy_, initial_);
            if (UNEXPECTED(source_changed && proxy_changed && !detail::refWrapIdentical(reference_, proxy_))) {
                detail::refWrapConflictError("string");
            }
            if (proxy_changed) {
                detail::commitRefWrapValue(reference_, proxy_);
            }
        }
        committed_ = true;
    }
};

template <>
class RefWrap<Array> final {
    Array *typed_ = nullptr;
    Reference reference_;
    Array proxy_;
    Variant initial_;
    zend_array *initial_proxy_array_ = nullptr;
    bool native_to_zend_ = false;
    bool committed_ = false;

    void commitAfterException() noexcept {
        if (committed_) {
            return;
        }
        if (native_to_zend_) {
            if (reference_.isArray()) {
                PHPX_TRY {
                    *typed_ = Array(reference_.unwrap_ptr());
                } PHPX_CATCH_ALL {
                }
            }
        } else if (reference_.isArray()) {
            const bool source_changed = !detail::refWrapIdentical(reference_, initial_);
            const bool proxy_changed = proxy_.array() != initial_proxy_array_
                || !detail::refWrapIdentical(proxy_, initial_);
            if (proxy_changed && (!source_changed || detail::refWrapIdentical(reference_, proxy_))) {
                PHPX_TRY {
                    detail::commitRefWrapValue(reference_, proxy_);
                } PHPX_CATCH_ALL {
                }
            }
        }
        committed_ = true;
    }

  public:
    explicit RefWrap(Array &value) : typed_(&value), native_to_zend_(true) {
        reference_ = Variant(value);
    }

    explicit RefWrap(const Reference &reference)
        : reference_(reference), proxy_(detail::copyRefWrapArray(reference)), initial_(proxy_) {
        initial_proxy_array_ = proxy_.array();
        typed_ = &proxy_;
    }

    RefWrap(const RefWrap &) = delete;
    RefWrap &operator=(const RefWrap &) = delete;

    ~RefWrap() noexcept {
        commitAfterException();
    }

    Array &typed() noexcept {
        return *typed_;
    }

    Reference &ref() noexcept {
        return reference_;
    }

    void commit() {
        if (committed_) {
            return;
        }
        if (native_to_zend_) {
            if (UNEXPECTED(!reference_.isArray())) {
                detail::refWrapTypeError("array", reference_);
            }
            if (UNEXPECTED(reference_.getRefCount() != 1)) {
                detail::refWrapEscapeError();
            }
            *typed_ = Array(reference_.unwrap_ptr());
        } else {
            if (UNEXPECTED(!reference_.isArray())) {
                detail::refWrapTypeError("array", reference_);
            }
            const bool source_changed = !detail::refWrapIdentical(reference_, initial_);
            const bool proxy_changed = proxy_.array() != initial_proxy_array_
                || !detail::refWrapIdentical(proxy_, initial_);
            if (UNEXPECTED(source_changed && proxy_changed && !detail::refWrapIdentical(reference_, proxy_))) {
                detail::refWrapConflictError("array");
            }
            if (proxy_changed) {
                detail::commitRefWrapValue(reference_, proxy_);
            }
        }
        committed_ = true;
    }
};

/**
 * Release a generated temporary argument array both after a successful full
 * expression and while a C++ exception unwinds into the surrounding PHP
 * try/catch lowering.
 */
class ArrayCleanupGuard {
    Array *array_;

  public:
    explicit ArrayCleanupGuard(Array &array) noexcept : array_(&array) {}
    ArrayCleanupGuard(const ArrayCleanupGuard &) = delete;
    ArrayCleanupGuard &operator=(const ArrayCleanupGuard &) = delete;

    ~ArrayCleanupGuard() noexcept(false) {
        if (array_ == nullptr) {
            return;
        }
        if (std::uncaught_exceptions() == 0) {
            cleanup();
        } else {
            try {
                cleanup();
            } catch (zend_object *) {
                // Zend retains the pending exception (including destructor
                // chaining). Let the original C++ unwind reach the PHP catch.
            }
        }
    }

    void cleanup() {
        if (array_ != nullptr) {
            Array *array = array_;
            array_ = nullptr;
            array->clean();
        }
    }
};

/**
 * Validate an indexed list write against PHP's real append position.
 *
 * HashTable::nNextFreeElement deliberately does not shrink when elements are
 * unset. It is therefore the correct upper boundary for a write that may
 * either update an earlier numeric key or append without skipping the key PHP
 * itself would choose for `$array[]`.
 */
static inline Int safeArrayIndex(Int index, const Variant &array) {
    const zval *value = array.unwrap_ptr();
    if (UNEXPECTED(!zval_is_array(value))) {
        throwError("Array index validation expects an array, %s given", array.typeStr());
        return -1;
    }

    Int next_index = zend_hash_next_free_element(Z_ARRVAL_P(value));
    // zend_hash_next_index_insert() maps the uninitialized sentinel to the
    // first normal list index. Do the same without mutating the HashTable.
    if (next_index == ZEND_LONG_MIN) {
        next_index = 0;
    }
    if (UNEXPECTED(index < 0 || index > next_index)) {
        throwError(
            "Array index out of bounds: index " ZEND_LONG_FMT ", append index " ZEND_LONG_FMT, index, next_index);
        return -1;
    }
    return index;
}

/**
 * One request-local Zend object-handler cache entry.
 *
 * Zend treats three adjacent pointers as one polymorphic property cache: the
 * runtime class entry, an encoded property offset/sentinel, and optional
 * property metadata. Keep the representation opaque so generated code can
 * only pass it back to the standard object handlers, never dereference a
 * cached offset itself.
 */
class PropertyCacheSlot final {
    void *slots_[3]{};

  public:
    PropertyCacheSlot() = default;
    PropertyCacheSlot(const PropertyCacheSlot &) = delete;
    PropertyCacheSlot &operator=(const PropertyCacheSlot &) = delete;

    void **data() noexcept {
        return slots_;
    }

    void reset() noexcept {
        slots_[0] = nullptr;
        slots_[1] = nullptr;
        slots_[2] = nullptr;
    }
};

static_assert(sizeof(PropertyCacheSlot) == sizeof(void *) * 3);

namespace detail {
// Only a standard, non-lazy receiver has a class-stable method lookup.
static inline bool hasStableMethods(zend_object *object) noexcept {
    return object->handlers->get_method == zend_std_get_method && !zend_object_is_lazy(object);
}

// A target borrows request-stable class and method metadata, never an object.
struct MethodTarget {
    zend_class_entry *ce;
    zend_function *function;
};

template <size_t N>
struct MethodTargets {
    MethodTarget entries[N];
};

static inline bool resolveObjectCallable(zend_object *object, zend_fcall_info_cache *cache) noexcept {
    // Only borrow the function and binding for this invocation. Caching
    // either would pin captures or leave dangling pointers after rebinding.
    ZEND_ASSERT(object->handlers->get_closure != nullptr);
    if (UNEXPECTED(object->handlers->get_closure(
                       object, &cache->calling_scope, &cache->function_handler, &cache->object, true) != SUCCESS)) {
        return false;
    }
    cache->called_scope = cache->calling_scope;
    cache->closure = object;
    return true;
}
}  // namespace detail

// Only an exact class with standard dispatch can use the compiled body.
// Pin the receiver for the call even if the callee replaces an alias.
static inline Object matchMethodReceiver(const Variant &receiver, const zend_class_entry *expected) noexcept {
    if (receiver.isObject() && receiver.ce() == expected && detail::hasStableMethods(receiver.object())) {
        return Object(receiver.object());
    }
    return {};
}

// The native branch and Zend fallback share the same left-to-right argument list.
template <size_t Index, size_t N>
static inline const Variant &callArgument(const VarList<N> &args) noexcept {
    static_assert(Index < N);
    return args.values_[Index];
}

/**
 * Request-local cache owned by one TypePHP dynamic function-call site.
 *
 * The first stable string callable stays in the inline entry. A call site
 * that observes several names is promoted to a private HashTable, avoiding a
 * process-global cache and preventing one extension from retaining another
 * extension's request functions. Object-bearing callables are never stored.
 */
class PHPX_API FunctionCallCacheSlot final {
    zend_string *name_ = nullptr;
    // name_ selects the active member. A string uses cache_ until promotion
    // to the hash table. Otherwise the two public targets share this space.
    union {
        detail::MethodTargets<2> methods_{};
        zend_fcall_info_cache cache_;
    };
    zend_array *polymorphic_cache_ = nullptr;

    Variant callImpl(const Variant &func,
                     uint32_t param_count,
                     zval *params,
                     zend_array *named_args);

    zend_always_inline const zend_fcall_info_cache *findTarget(
        const zval *value, zend_fcall_info_cache &resolved) const noexcept {
        if (EXPECTED(Z_TYPE_P(value) == IS_OBJECT)) {
            // Use the current binding for each call, never a cached object.
            zend_object *object = Z_OBJ_P(value);
            if (object->ce != zend_ce_closure &&
                (object->handlers->get_closure != zend_std_get_closure || zend_object_is_lazy(object))) {
                return nullptr;
            }
            if (!detail::resolveObjectCallable(object, &resolved) ||
                (resolved.function_handler->common.fn_flags & ZEND_ACC_CALL_VIA_TRAMPOLINE)) {
                return nullptr;
            }
            return &resolved;
        }
        // Only callImpl populates this slot, excluding relative names and trampolines.
        return Z_TYPE_P(value) == IS_STRING && name_ && zend_string_equals(name_, Z_STR_P(value)) ? &cache_ : nullptr;
    }

    static zend_always_inline Variant invokeKnown(const zend_fcall_info_cache &target,
                                                  uint32_t count,
                                                  zval *params,
                                                  zend_array *named_args) {
        Variant result;
        zend_call_known_function(target.function_handler, target.object, target.called_scope,
                                 result.ptr(), count, params, named_args);
        throwErrorIfOccurred();
        return result;
    }

    zend_always_inline Variant dispatch(const Variant &func, uint32_t count, zval *params, zend_array *named_args) {
        zend_fcall_info_cache resolved;
        const auto *target = findTarget(func.unwrap_ptr(), resolved);
        if (EXPECTED(target && EG(active))) {
            return invokeKnown(*target, count, params, named_args);
        }
        return callImpl(func, count, params, named_args);
    }

  public:
    FunctionCallCacheSlot() = default;
    ~FunctionCallCacheSlot();
    FunctionCallCacheSlot(const FunctionCallCacheSlot &) = delete;
    FunctionCallCacheSlot &operator=(const FunctionCallCacheSlot &) = delete;

    void reset() noexcept;
    zend_always_inline Variant call(const Variant &func) {
        return dispatch(func, 0, nullptr, nullptr);
    }
    Variant call(const Variant &func, Args &args, zend_array *named_args = nullptr) {
        return dispatch(func, args.count(), args.ptr(), named_args);
    }
    zend_always_inline Variant call(const Variant &func, FixedArgs args, zend_array *named_args = nullptr) {
        return dispatch(func, args.count(), args.ptr(), named_args);
    }
};

/** Request-local cache for one dynamic method-call site. */
class PHPX_API MethodCallCacheSlot final {
    struct ScopedMethods {
        detail::MethodTargets<2> targets;
        zend_class_entry *lexical;
        zend_class_entry *called;
        zend_class_entry *receiver;
    };
    // An unscoped site has room for three targets within the original slot.
    // Scoped calls share one complete visibility key across two targets.
    union {
        detail::MethodTargets<3> methods_{};
        ScopedMethods scoped_methods_;
    };
    bool scoped_ = false;
    bool disabled_ = false;

    Variant callImpl(const Variant &object,
                     const Variant &method,
                     uint32_t param_count,
                     zval *params,
                     zend_array *named_args);
    Variant callScopedImpl(const Variant &object,
                           const Variant &method,
                           const CallableScope &scope,
                           uint32_t param_count,
                           zval *params,
                           zend_array *named_args);

  public:
    MethodCallCacheSlot() = default;
    ~MethodCallCacheSlot();
    /**
     * Stateless slot for call sites whose method name is a runtime value. It
     * never caches, but resolves the name with method-call semantics (string
     * only, no "Class::method" callable parsing).
     */
    static MethodCallCacheSlot &uncached();
    MethodCallCacheSlot(const MethodCallCacheSlot &) = delete;
    MethodCallCacheSlot &operator=(const MethodCallCacheSlot &) = delete;

    void reset() noexcept;
    Variant call(const Variant &object, const Variant &method) {
        return callImpl(object, method, 0, nullptr, nullptr);
    }
    Variant call(const Variant &object, const Variant &method, Args &args, zend_array *named_args = nullptr) {
        return callImpl(object, method, args.count(), args.ptr(), named_args);
    }
    Variant call(const Variant &object, const Variant &method, FixedArgs args, zend_array *named_args = nullptr) {
        return callImpl(object, method, args.count(), args.ptr(), named_args);
    }
    Variant callScoped(const Variant &object,
                       const Variant &method,
                       const CallableScope &scope) {
        return callScopedImpl(object, method, scope, 0, nullptr, nullptr);
    }
    Variant callScoped(const Variant &object,
                       const Variant &method,
                       const CallableScope &scope,
                       Args &args,
                       zend_array *named_args = nullptr) {
        return callScopedImpl(object, method, scope, args.count(), args.ptr(), named_args);
    }
    Variant callScoped(const Variant &object,
                       const Variant &method,
                       const CallableScope &scope,
                       FixedArgs args,
                       zend_array *named_args = nullptr) {
        return callScopedImpl(object, method, scope, args.count(), args.ptr(), named_args);
    }
};

/** Exception-safe owner of Zend's per-object magic-property recursion guard. */
class MagicPropertyGuard final {
    zend_object *object_ = nullptr;
    uint32_t *guard_ = nullptr;
    uint32_t flag_ = 0;
    bool active_ = false;

  public:
    MagicPropertyGuard(zend_object *object, zend_string *member, uint32_t flag) noexcept
        : object_(object), guard_(zend_get_property_guard(object, member)), flag_(flag) {}

    MagicPropertyGuard(const MagicPropertyGuard &) = delete;
    MagicPropertyGuard &operator=(const MagicPropertyGuard &) = delete;

    bool enter() noexcept {
        if (UNEXPECTED((*guard_ & flag_) != 0)) {
            return false;
        }
        GC_ADDREF(object_);
        *guard_ |= flag_;
        active_ = true;
        return true;
    }

    ~MagicPropertyGuard() noexcept {
        if (active_) {
            *guard_ &= ~flag_;
            OBJ_RELEASE(object_);
        }
    }
};

/**
 * Create a deep copy from $GLOBALS. $GLOBALS is a special INDIRECT zval
 * pointing to &EG(symbol_table), whose refcount MUST NOT be directly
 * manipulated. Use zend_array_dup to create a proper separated copy.
 */
static inline Var globalsArray() {
    return Var(zend_array_dup(&EG(symbol_table)), Ctor::Move);
}

/**
 * Temporarily exposes the called class through the nearest user-code frame.
 *
 * TypePHP uses this only when argument unpacking hides the callback position
 * from the compiler. Ordinary callable resolution uses CallableScope instead.
 */
class PHPX_API UserCodeScopeGuard final {
  public:
    explicit UserCodeScopeGuard(const CallableScope &scope);
    ~UserCodeScopeGuard() noexcept;

    UserCodeScopeGuard(const UserCodeScopeGuard &) = delete;
    UserCodeScopeGuard &operator=(const UserCodeScopeGuard &) = delete;
    UserCodeScopeGuard(UserCodeScopeGuard &&) = delete;
    UserCodeScopeGuard &operator=(UserCodeScopeGuard &&) = delete;

  private:
    zend_function *function_ = nullptr;
    zend_class_entry *previous_scope_ = nullptr;
};
static inline Variant aotExit() {
    std::exit(0);
    return null;
}

static inline Variant aotExit(const Variant &status) {
    if (status.isInt()) {
        std::exit(status.toInt());
    }
    echo(toString(status));
    std::exit(0);
    return null;
}

static inline Variant throwValue(const Variant &e) {
    if (!e.isObject()) {
        throwError("Can only throw objects");
        return null;
    }
    return throwException(Object(e));
}

static inline void appendCallExtraNamedArgs(Array &args) {
    zend_array *named_args = getCallExtraNamedArgs();
    if (named_args == nullptr) {
        return;
    }
    zend_string *key;
    zval *value;
    ZEND_HASH_MAP_FOREACH_STR_KEY_VAL(named_args, key, value) {
        if (key) {
            args.set(key, Variant(value, Ctor::CopyRef));
        }
    }
    ZEND_HASH_FOREACH_END();
}

PHPX_API Str getCalledClass(Object &this_);
PHPX_API zend_class_entry *getCalledCe(Object &this_);

static inline CallableScope getCallableScope(zend_function *caller_function, Object &this_) {
    auto *called_scope = getCalledCe(this_);
    return CallableScope{
        caller_function,
        called_scope,
        this_.isObject() ? this_.object() : nullptr,
    };
}
inline Var deindirect(const Var &var) {
    return Var{var.const_ptr(), Ctor::CopyRef};
}

static inline auto stdCreateObject(zend_class_entry *ce) {
    auto obj = zend_objects_new(ce);
    object_properties_init(obj, ce);
    return obj;
}

static inline auto getCreateObjectFn(zend_class_entry *ce) {
    return ce->create_object ? ce->create_object : stdCreateObject;
}

}  // namespace php

// A static Zend frame carries the late-bound class in the value field of
// an UNDEF This slot. Keep the class pointer, without copying call flags
// or treating the slot as a refcounted receiver.
static inline php::Object typephp_static_method_scope(const zend_execute_data *frame) {
    php::Object scope;
    if (EXPECTED(Z_TYPE(frame->This) == IS_UNDEF)) {
        ZVAL_UNDEF(scope.ptr());
        Z_PTR_P(scope.ptr()) = Z_PTR(frame->This);
    } else {
        scope = php::Object(&frame->This);
    }
    return scope;
}

/**
 * Hot AOT equivalents of php::getCalledCe()/getCalledClass(). Keep these in
 * the TypePHP helper layer so generated code can inline the representation
 * check without exposing Zend macros at each call site.
 */
static inline zend_class_entry *typephp_get_called_ce(php::Object &this_) noexcept {
    if (EXPECTED(this_.isObject())) {
        return this_.ce();
    }
    return static_cast<zend_class_entry *>(Z_PTR_P(this_.ptr()));
}

static inline php::Str typephp_get_called_class(zend_class_entry *called_scope) {
    return called_scope == nullptr ? php::empty_string : php::Str(called_scope->name);
}

static inline php::String typephp_mixed_get_class(TypePhpBuiltinResolver resolve, const php::Variant &value) {
    if (EXPECTED(value.isObject())) {
        return php::String(value.ce()->name);
    }
    return php::call(resolve(), php::VarList{value}).toString();
}

static inline php::Variant typephp_mixed_abs(TypePhpBuiltinResolver resolve, const php::Variant &value) {
    if (EXPECTED(value.isInt() || value.isFloat())) {
        return php::fn::abs(value);
    }
    return php::call(resolve(), php::VarList{value});
}

static inline php::Int typephp_mixed_ord_at(TypePhpBuiltinResolver resolve, php::Variant &source, php::Int offset) {
    if (EXPECTED(source.isString())) {
        return php::String(source.unwrap_ptr()).byteAt(offset);
    }
    auto value = typephp_read_dim(source, offset);
    return php::call(resolve(), php::VarList{php::deindirect(value)}).toInt();
}

/**
 * Read a statically resolved TypePHP static-property slot by its cached
 * offset. This is semantically identical to php::getStaticProperty(ce,
 * offset), but is inline because static property access is emitted in hot
 * generated paths. zval_wrap() deliberately preserves PHP references.
 */
static inline zval *typephp_get_static_property_slot(zend_class_entry *ce, uint32_t offset) {
    if (UNEXPECTED(CE_STATIC_MEMBERS(ce) == nullptr)) {
        zend_class_init_statics(ce);
    }
    zval *slot = CE_STATIC_MEMBERS(ce) + offset;
    ZVAL_DEINDIRECT(slot);
    return slot;
}

static inline zval *typephp_get_static_property_slot(zend_class_entry *ce, const php::String &property) {
    zval *slot = zend_read_static_property_ex(ce, property.str(), true);
    php::throwErrorIfOccurred();
    return slot;
}

/**
 * Lazily resolve one static-property slot into a generated function local.
 * The resolver is not evaluated on a hit, so lookup disappears from hot loops
 * without moving static-member initialization ahead of the PHP access itself.
 * Only the final storage address is cached. A fresh lightweight Variant view is
 * returned so the property's current value/reference state is always observed.
 */
template <typename Resolver>
static zend_always_inline php::Variant typephp_get_static_property_cached(zval *&cached_slot,
                                                                          Resolver &&resolver) {
    if (UNEXPECTED(cached_slot == nullptr)) {
        cached_slot = resolver();
    }
    return php::Variant{cached_slot, php::zval_wrap(cached_slot)};
}

/**
 * Fast isset/coalesce lookup for a value statically known to be an array.
 * Unusual key types stay on PHPX's general operation-chain path so this
 * helper changes cost, not semantics.
 */
static inline bool typephp_array_isset(const php::Variant &array,
                                       const php::Variant &key,
                                       php::Variant *result = nullptr) {
    const zval *root = array.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(root) != IS_ARRAY)) {
        if (result == nullptr) {
            return php::exists(array, {{php::ArrayDimFetch, key}});
        }
        return php::exists(array, {{php::ArrayDimFetch, key}}, *result);
    }

    zval *value;
    if (EXPECTED(key.isString())) {
        value = zend_symtable_find(Z_ARRVAL_P(root), Z_STR_P(key.unwrap_ptr()));
    } else if (key.isInt() || key.isBool() || key.isFloat()) {
        value = zend_hash_index_find(Z_ARRVAL_P(root), static_cast<zend_ulong>(key.toInt()));
    } else {
        if (result == nullptr) {
            return php::exists(array, {{php::ArrayDimFetch, key}});
        }
        return php::exists(array, {{php::ArrayDimFetch, key}}, *result);
    }

    if (UNEXPECTED(value == nullptr)) {
        if (result != nullptr) {
            *result = nullptr;
        }
        return false;
    }
    if (result != nullptr) {
        *result = value;
    }
    ZVAL_DEREF(value);
    return Z_TYPE_P(value) != IS_NULL && Z_TYPE_P(value) != IS_UNDEF;
}

/**
 * Keyword conversions on a dynamic receiver. Only an object whose class
 * declares the same-named method is dispatched to it (the compiler enforces the
 * signature for compiled classes); every other value takes the inline direct
 * conversion, so php::toInt() and friends keep their semantics and cost one
 * type-tag test.
 */
PHPX_API bool typephp_keyword_object_to_int(const php::Variant &v, php::Int *out);
PHPX_API bool typephp_keyword_object_to_float(const php::Variant &v, php::Float *out);
PHPX_API bool typephp_keyword_object_to_string(const php::Variant &v, php::String *out);
PHPX_API bool typephp_keyword_object_to_bool(const php::Variant &v, bool *out);

// Closure::fromCallable for an already resolved, exported free function.
// Use Zend's own constructor every time, preserving identity and reflection.
static inline php::Variant typephp_function_closure(zend_function *function) {
    php::Variant result;
    zend_create_fake_closure(result.ptr(), function, nullptr, nullptr, nullptr);
    php::throwErrorIfOccurred();
    return result;
}

// Each site has a fixed constant name. Recheck the target on every hit.
// Keep the slot, not a value snapshot, for request-initialized constants.
struct TypePhpConstantCache {
    struct Entry {
        zend_class_entry *ce;
        const zval *value;
    } entries[2]{};
    unsigned next = 0;

    php::Variant read(const php::String &target, const php::String &name, zend_class_entry *scope) {
        if (EXPECTED(Z_TYPE_P(target.const_ptr()) == IS_STRING && !EG(exception))) {
            auto *key = Z_STR_P(target.const_ptr());
            for (const auto &entry : entries) {
                if (entry.ce && zend_string_equals(entry.ce->name, key)) {
                    return php::Variant(entry.value);
                }
            }
            // Do not run autoload here. The slow path owns all callbacks,
            // diagnostics, visibility checks and lazy constant evaluation.
            auto *ce = zend_lookup_class_ex(key, nullptr, ZEND_FETCH_CLASS_NO_AUTOLOAD);
            if (ce && !(ce->ce_flags & ZEND_ACC_TRAIT) && zend_string_equals(ce->name, key)) {
                auto *c = static_cast<zend_class_constant *>(zend_hash_find_ptr(CE_CONSTANTS_TABLE(ce), name.str()));
                if (c && (ZEND_CLASS_CONST_FLAGS(c) & (ZEND_ACC_PUBLIC | ZEND_ACC_DEPRECATED)) == ZEND_ACC_PUBLIC &&
                    Z_TYPE(c->value) <= IS_STRING && !Z_ISUNDEF(c->value)) {
                    entries[next++ & 1] = {ce, &c->value};
                    return php::Variant(&c->value);
                }
            }
        }
        return php::classConstant(target, name, scope);
    }
};

// A resolved enum case is owned by its class for the whole request.
struct TypePhpEnumCaseCache {
    zend_object *object = nullptr;

    template <typename Resolve>
    zend_always_inline php::Object read(zend_class_entry *ce, Resolve resolve) {
        if (EXPECTED(object && object->ce == ce)) {
            return php::Object(object);
        }
        const auto &name = resolve();
        auto result = php::getEnumCase(ce, name);
        if (UNEXPECTED(!result.isObject())) {
            return result;
        }
        auto *c = static_cast<zend_class_constant *>(zend_hash_find_ptr(CE_CONSTANTS_TABLE(ce), name.str()));
        if (c && !(ZEND_CLASS_CONST_FLAGS(c) & ZEND_ACC_DEPRECATED)) {
            object = result.object();
        }
        return result;
    }
};

// Only inline the standard, declared-property portion of zend_objects_clone_members.
// Dynamic tables, typed references and readonly reinitialization belong to Zend.
template <typename Clone>
static inline php::Object typephp_clone_with_hook(const php::Object &source, zend_class_entry *expected, Clone hook) {
    if (UNEXPECTED(!source.isObject())) {
        return php::clone(source);
    }
    auto *object = source.object();
    // TypePHP installs per-class property handlers. Compare the actual
    // cloning and storage contracts, not the address of the shared Zend table.
    if (UNEXPECTED(object->ce != expected || object->handlers != expected->default_object_handlers
                   || object->handlers->clone_obj != zend_objects_clone_obj || object->handlers->offset != 0
                   || object->handlers->free_obj != zend_get_std_object_handlers()->free_obj
                   || expected->create_object || !expected->clone || expected->clone->common.scope != expected
                   || expected->clone->type != ZEND_INTERNAL_FUNCTION || !(expected->clone->common.fn_flags & ZEND_ACC_PUBLIC)
                   || object->properties || zend_execute_internal || ZEND_OBSERVER_ENABLED || EG(exception) || EG(fake_scope)
                   || (expected->ce_flags & ZEND_ACC_HAS_READONLY_PROPS)
                   || (expected->clone->common.fn_flags & ZEND_ACC_DEPRECATED)
                   || zend_lazy_object_must_init(object))) {
        return php::clone(source);
    }
    const auto count = expected->default_properties_count;
    for (int i = 0; i < count; ++i) {
        const auto *slot = OBJ_PROP_NUM(object, i);
        if (UNEXPECTED(Z_TYPE_P(slot) == IS_UNDEF || Z_TYPE_P(slot) >= IS_REFERENCE || Z_PROP_FLAG_P(slot))) {
            return php::clone(source);
        }
    }
    php::Object owner(object);
    auto *copy = zend_objects_new(expected);
    for (int i = 0; i < count; ++i) {
        auto *target = OBJ_PROP_NUM(copy, i);
        ZVAL_COPY_VALUE_PROP(target, OBJ_PROP_NUM(object, i));
        Z_TRY_ADDREF_P(target);
    }
    php::Object result(copy, php::Ctor::Move);
    hook(result);
    php::throwErrorIfOccurred();
    return result;
}

// Zend owns the enum's backing table, singleton objects and ValueError.
template <bool TryFrom = false>
static inline php::Object typephp_enum_from(zend_class_entry *ce, php::Int number, zend_string *text = nullptr) {
    zend_object *result = nullptr;
    if (UNEXPECTED(!ce || !(ce->ce_flags & ZEND_ACC_ENUM) || ce->enum_backing_type != (text ? IS_STRING : IS_LONG))) {
        php::throwError("Invalid backed enum type");
        return {};
    }
    if (UNEXPECTED(zend_enum_get_case_by_value(&result, ce, number, text, TryFrom) != SUCCESS)) {
        php::throwErrorIfOccurred();
        return {};
    }
    return result ? php::Object(result) : php::Object(php::null);
}

template <bool TryFrom = false>
static inline php::Object typephp_enum_from(zend_class_entry *ce, const php::String &text) {
    return typephp_enum_from<TryFrom>(ce, 0, text.str());
}

// Both properties are immutable. Return an owning copy even on a temporary receiver.
static inline php::Variant typephp_nullable_enum_field(const php::Object &value, bool backing) {
    if (value.isNull()) {
        return php::null;
    }
    auto *object = value.object();
    return php::copyValue(*(backing ? zend_enum_fetch_case_value(object) : zend_enum_fetch_case_name(object)));
}

static inline php::Int typephp_enum_value_length(const php::Object &value) {
    return static_cast<php::Int>(Z_STRLEN_P(zend_enum_fetch_case_value(value.object())));
}

// Per invocation only. Cache successful canonical class names, never a
// borrowed input string, a negative lookup or an instanceof result.
struct TypePhpClassNameCache {
    zend_class_entry *entries[2]{};
    unsigned next = 0;

    zend_class_entry *find(zend_string *name) const noexcept {
        for (auto *ce : entries) {
            if (ce && zend_string_equals(ce->name, name)) {
                return ce;
            }
        }
        return nullptr;
    }

    void remember(zend_string *name, zend_class_entry *ce) noexcept {
        if (ce && (ce->ce_flags & ZEND_ACC_LINKED) && zend_string_equals(ce->name, name)) {
            entries[next++ & 1] = ce;
        }
    }

    // Leave autoload, diagnostics and misses to the caller.
    zend_class_entry *lookupLoaded(zend_string *name) {
        if (auto *ce = find(name)) {
            return ce;
        }
        auto *ce = zend_lookup_class_ex(name, nullptr, ZEND_FETCH_CLASS_NO_AUTOLOAD);
        remember(name, ce);
        return ce;
    }
};

// TypePHP expands traits at compile time. Only the installed class_uses
// handler knows the direct trait list. Remember its count for loaded classes
// in this invocation, never a failed lookup or an autoload result.
struct TypePhpTraitCountCache {
    TypePhpClassNameCache names;
    struct Entry {
        zend_class_entry *ce;
        php::Int count;
    };
    Entry entries[2]{};
    unsigned next = 0;

    php::Int count(TypePhpBuiltinResolver resolve, const php::Variant &input) {
        const auto *slot = input.unwrap_ptr();
        auto *ce = Z_TYPE_P(slot) == IS_OBJECT ? Z_OBJCE_P(slot)
                   : Z_TYPE_P(slot) == IS_STRING ? names.lookupLoaded(Z_STR_P(slot)) : nullptr;
        if (UNEXPECTED(!ce || !(ce->ce_flags & ZEND_ACC_LINKED) || EG(exception) || zend_execute_internal)) {
            return php::fn::count(php::call(resolve(), php::VarList{php::copyValue(input)}));
        }
        for (const auto &entry : entries) {
            if (entry.ce == ce) {
                return entry.count;
            }
        }
        auto result = php::call(resolve(), php::VarList{php::copyValue(input)});
        auto size = php::fn::count(result);
        if (result.isArray()) {
            entries[next++ & 1] = {ce, size};
        }
        return size;
    }
};

// A class-name lookup only checks declared properties. Object operands
// additionally require has_property and stay on the normal Zend path.
static inline bool typephp_class_property_exists(TypePhpBuiltinResolver resolve, const php::String &name,
                                                 const php::String &property, TypePhpClassNameCache &cache) {
    auto *ce = cache.lookupLoaded(name.str());
    if (UNEXPECTED(!ce || !(ce->ce_flags & ZEND_ACC_LINKED) || EG(exception) || zend_execute_internal)) {
        return php::call(resolve(), php::VarList{name, property}).toBool();
    }
    auto *info = static_cast<zend_property_info *>(zend_hash_find_ptr(&ce->properties_info, property.str()));
    return info && (!(info->flags & ZEND_ACC_PRIVATE) || info->ce == ce);
}

static inline bool typephp_class_method_exists(TypePhpBuiltinResolver resolve, const php::String &name,
                                               const php::String &method, TypePhpClassNameCache &cache) {
    auto *ce = cache.lookupLoaded(name.str());
    if (UNEXPECTED(!ce || ce == zend_ce_closure || EG(exception))) {
        return php::call(resolve(), php::VarList{name, method}).toBool();
    }
    const auto *fn = static_cast<zend_function *>(zend_hash_find_ptr_lc(&ce->function_table, method.str()));
    return fn && (!(fn->common.fn_flags & ZEND_ACC_PRIVATE) || fn->common.scope == ce);
}

// An ordinary public method is callable from every scope. Keep Zend's full
// callable resolution for magic, scoped, lazy and custom method handlers.
static inline bool typephp_callable_method(const php::Variant &receiver, const php::String &method) {
    if (receiver.isObject() && php::detail::hasStableMethods(receiver.object())) {
        const auto *fn = static_cast<zend_function *>(zend_hash_find_ptr(&receiver.ce()->function_table, method.str()));
        if (fn && (fn->common.fn_flags & (ZEND_ACC_PUBLIC | ZEND_ACC_ABSTRACT | ZEND_ACC_CALL_VIA_TRAMPOLINE))
                      == ZEND_ACC_PUBLIC) {
            return true;
        }
    }
    return php::fn::is_callable(php::Array{receiver, method});
}

// Keep the name alive across autoload, including a callback that rebinds
// the caller's variable. A miss must invoke the loader again on every call.
static inline bool typephp_class_exists(TypePhpBuiltinResolver resolve, const php::Variant &name,
                                        uint32_t required, uint32_t excluded, TypePhpClassNameCache *cache = nullptr) {
    auto *value = name.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(value) != IS_STRING)) {
        return php::toBool(php::call(resolve(), php::VarList{php::copyValue(name)}));
    }
    auto *key = Z_STR_P(value);
    auto *ce = cache ? cache->find(key) : nullptr;
    if (!ce) {
        php::String keepAlive(key);
        ce = zend_lookup_class(key);
        php::throwErrorIfOccurred();
        if (cache) {
            cache->remember(key, ce);
        }
    }
    return ce && (ce->ce_flags & required) == required && !(ce->ce_flags & excluded);
}

#ifndef PHPX_NANO
// ext/reflection exports this PHPAPI but does not install php_reflection.h.
extern "C" PHPAPI void zend_reflection_class_factory(zend_class_entry *ce, zval *object);

static inline php::Object typephp_reflect_declared_class(zend_class_entry *reflection, zend_class_entry *ce) {
    if (UNEXPECTED(EG(exception) || zend_execute_internal || EG(fake_scope) || !EG(active)
                   || ZEND_OBSERVER_ENABLED || (ce->ce_flags & ZEND_ACC_ENUM))) {
        return php::newObject(reflection, php::VarList{php::String(ce->name)});
    }
    php::Object result;
    zend_reflection_class_factory(ce, result.ptr());
    php::throwErrorIfOccurred();
    return result;
}

static inline php::Object typephp_reflect_class(zend_class_entry *reflection, php::VarList<1> &&args,
                                                TypePhpClassNameCache *cache = nullptr) {
    const auto *value = args.values_[0].const_ptr();
    if (EXPECTED(!EG(exception) && !zend_execute_internal && !EG(fake_scope) && EG(active)
                 && reflection->type == ZEND_INTERNAL_CLASS && !ZEND_OBSERVER_ENABLED)) {
        zend_class_entry *ce = nullptr;
        if (Z_TYPE_P(value) == IS_OBJECT) {
            ce = Z_OBJCE_P(value);
        } else if (Z_TYPE_P(value) == IS_STRING) {
            auto *key = Z_STR_P(value);
            ce = cache ? cache->lookupLoaded(key) : zend_lookup_class_ex(key, nullptr, ZEND_FETCH_CLASS_NO_AUTOLOAD);
        }
        // The factory would produce ReflectionEnum, unlike new ReflectionClass.
        if (ce && !(ce->ce_flags & ZEND_ACC_ENUM)) {
            php::Object result;
            zend_reflection_class_factory(ce, result.ptr());
            php::throwErrorIfOccurred();
            return result;
        }
    }
    // Let the constructor handle autoload, exceptions, and argument coercion once.
    return php::newObject(reflection, args);
}
#endif

template <bool SubclassOnly = false>
static inline bool typephp_instanceof_name(const php::Variant &object,
                                           const php::String &name,
                                           TypePhpClassNameCache *cache = nullptr) {
    const auto *value = object.unwrap_ptr();
    if (Z_TYPE_P(value) != IS_OBJECT) {
        return false;
    }
    const auto *className = name.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(className) != IS_STRING)) {
        php::throwError("Class name must be a valid object or a string");
        return false;
    }
    auto *key = Z_STR_P(className);
    auto *ce = cache ? cache->lookupLoaded(key) : zend_lookup_class_ex(key, nullptr, ZEND_FETCH_CLASS_NO_AUTOLOAD);
    if (!ce) {
        return false;
    }
    auto *actual = Z_OBJCE_P(value);
    return (!SubclassOnly || actual != ce) && instanceof_function(actual, ce);
}

template <bool SubclassOnly>
static inline bool typephp_class_relation(TypePhpBuiltinResolver resolve, const php::Variant &value,
                                          const php::String &name, TypePhpClassNameCache &cache) {
    if (EXPECTED(value.isObject() && name.isString())) {
        return typephp_instanceof_name<SubclassOnly>(value, name, &cache);
    }
    // A string in the first position may autoload and run user code.
    return php::toBool(php::call(resolve(), php::VarList{php::copyValue(value), name}));
}

// SPL builds a name-keyed array from the linked interface list or parent
// chain. A plain count needs neither the names nor an intermediate array.
template <bool Interfaces>
static inline php::Int typephp_class_list_count(TypePhpBuiltinResolver resolve, const php::Variant &value,
                                               TypePhpClassNameCache &cache) {
    const auto *arg = value.unwrap_ptr();
    zend_class_entry *ce = nullptr;
    if (Z_TYPE_P(arg) == IS_OBJECT) {
        ce = Z_OBJCE_P(arg);
    } else if (Z_TYPE_P(arg) == IS_STRING) {
        ce = cache.lookupLoaded(Z_STR_P(arg));
    }
    if (UNEXPECTED(!ce || !(ce->ce_flags & ZEND_ACC_LINKED) || EG(exception))) {
        return php::fn::count(php::call(resolve(), php::VarList{php::copyValue(value)}));
    }
    if constexpr (Interfaces) {
        return ce->num_interfaces;
    }
    php::Int count = 0;
    for (auto *parent = ce->parent; parent; parent = parent->parent) {
        ++count;
    }
    return count;
}

// A fresh standard object with only public, backed properties has no
// scope-dependent names, dynamic buckets or getters to execute.
static inline php::Int typephp_object_vars_count(TypePhpBuiltinResolver resolve, const php::Variant &value) {
    const auto *arg = value.unwrap_ptr();
    if (Z_TYPE_P(arg) == IS_OBJECT && !EG(exception)) {
        auto *object = Z_OBJ_P(arg);
        auto *ce = object->ce;
        if (!object->properties && !ce->num_hooked_props && !object->handlers->get_properties_for &&
            (!ce->default_properties_count || ce->properties_info_table) &&
            object->handlers->get_properties == zend_std_get_properties &&
            !(OBJ_EXTRA_FLAGS(object) & (IS_OBJ_LAZY_UNINITIALIZED | IS_OBJ_LAZY_PROXY))) {
            php::Int count = 0;
            int i = 0;
            for (; i < ce->default_properties_count; ++i) {
                const auto *info = ce->properties_info_table[i];
                if (!info || !(info->flags & ZEND_ACC_PUBLIC)) {
                    break;
                }
                count += !Z_ISUNDEF_P(OBJ_PROP_NUM(object, i));
            }
            if (i == ce->default_properties_count) {
                return count;
            }
        }
    }
    return php::callArray(resolve(), php::VarList{php::copyValue(value)}).count();
}

// All public methods are visible from every scope. Leave scope-sensitive
// visibility, Closure's synthetic __invoke and class-name autoload to Zend.
static inline php::Int typephp_method_count(TypePhpBuiltinResolver resolve, const php::Variant &value) {
    const auto *object = value.unwrap_ptr();
    if (Z_TYPE_P(object) == IS_OBJECT && Z_OBJCE_P(object) != zend_ce_closure) {
        auto *methods = &Z_OBJCE_P(object)->function_table;
        zval *entry;
        ZEND_HASH_FOREACH_VAL(methods, entry) {
            if (!(Z_FUNC_P(entry)->common.fn_flags & ZEND_ACC_PUBLIC)) {
                return php::callArray(resolve(), php::VarList{php::copyValue(value)}).count();
            }
        } ZEND_HASH_FOREACH_END();
        return zend_hash_num_elements(methods);
    }
    return php::callArray(resolve(), php::VarList{php::copyValue(value)}).count();
}

static zend_always_inline php::Int typephp_compare_integers(php::Int left, php::Int right) {
    return (left > right) - (left < right);
}

// Native int/float universal methods keep the receiver's type, unlike the PHP
// functions of the same names. abs(INT_MIN) wraps to INT_MIN as in C++ two's
// complement arithmetic instead of becoming a float.
static zend_always_inline php::Int typephp_int_abs(php::Int v) {
    return v < 0 ? static_cast<php::Int>(0 - static_cast<uint64_t>(v)) : v;
}

static zend_always_inline php::Int typephp_native_max(php::Int a, php::Int b) {
    return b > a ? b : a;
}

static zend_always_inline php::Int typephp_native_min(php::Int a, php::Int b) {
    return b < a ? b : a;
}

static zend_always_inline php::Float typephp_native_max(php::Float a, php::Float b) {
    return b > a ? b : a;
}

static zend_always_inline php::Float typephp_native_min(php::Float a, php::Float b) {
    return b < a ? b : a;
}

// The terminal throw and its catch are in the same C++ scope. Still notify
// Zend when there is an execute frame, and dispatch the actual pending object
// (a hook can replace it). Leave validation and chaining to PHPX.
static inline php::Object typephp_throw_to_catch(php::Object exception) {
    if (UNEXPECTED(EG(exception) || !instanceof_function(exception.ce(), zend_ce_throwable))) {
        php::throwException(exception);
    }
    if (!EG(current_execute_data)) {
        return exception;
    }
    zval value;
    ZVAL_OBJ_COPY(&value, exception.object());
    zend_throw_exception_object(&value);
    if (EG(exception)) {
        php::augmentException();
        if (EG(exception) == exception.object()) {
            zend_clear_exception();
            return exception;
        }
    }
    return php::catchException();
}

// A positive literal divisor excludes division by zero and LONG_MIN % -1.
static zend_always_inline php::Variant typephp_mod_positive(const php::Variant &input, php::Int divisor) {
    const auto *slot = input.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(slot) == IS_LONG)) {
        return php::Variant(Z_LVAL_P(slot) % divisor);
    }
    return php::Variant(input) % php::Variant(divisor);
}

// The caller already validated the arity. Do not unwrap typed references
// or commit an overflowing operation: both require normal PHP assignment.
template <auto Overflow>
static inline bool typephp_try_update_reference(uint32_t index, php::Int operand) {
    auto *arg = ZEND_CALL_ARG(EG(current_execute_data), index + 1);
    if (!Z_ISREF_P(arg) || ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(arg))) {
        return false;
    }
    auto *slot = Z_REFVAL_P(arg);
    php::Int result;
    if (Z_TYPE_P(slot) != IS_LONG || Overflow(Z_LVAL_P(slot), operand, &result)) {
        return false;
    }
    Z_LVAL_P(slot) = result;
    return true;
}

static zend_always_inline php::Int typephp_int_add(const php::Int &left, const php::Variant &right) {
    const auto *value = right.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(value) == IS_LONG)) {
        const auto operand = Z_LVAL_P(value);
        php::Int result;
        if (EXPECTED(!php::detail::intAddOverflow(left, operand, &result))) {
            return result;
        }
    }
    return php::toInt(left + php::Variant(right));
}

template <typename Default>
static zend_always_inline bool typephp_accumulate_default(php::Int &sum, const zval *slot, Default otherwise) {
    if (!slot || EG(exception)) {
        return false;
    }
    if (Z_TYPE_P(slot) > IS_NULL) {
        return typephp_accumulate_integers(sum, typephp_integer_dim(slot));
    }
    // The call may invalidate slot. Never probe it again or retry the call.
    auto value = otherwise();
    sum = typephp_int_add(sum, php::Variant(value));
    return true;
}

template <typename Key>
static zend_always_inline php::Int typephp_add_property_index(const php::Int &sum, const php::Variant &receiver,
                                                             zend_class_entry *expected, uint32_t offset, const Key &key) {
    auto result = sum;
    if (typephp_accumulate_integers(result, typephp_integer_dim(php::detail::probePropertyIndex(
            receiver, expected, offset, key)))) {
        return result;
    }
    auto owner = php::copyValue(receiver);
    auto property = owner.attr(php::detail::arrayPropertyName(expected, offset), php::AttrMode::Get);
    return typephp_int_add(sum, property.item(key, false));
}

// Try a left-associated sum without changing its grouping. On overflow
// the caller replays the original expression with PHP float promotion.
template <typename... Tail>
static zend_always_inline bool typephp_try_int_sum(php::Int &result, const php::Variant &first, const Tail &...tail) {
    if (Z_TYPE_P(first.const_ptr()) != IS_LONG) {
        return false;
    }
    result = Z_LVAL_P(first.const_ptr());
    return ((Z_TYPE_P(tail.const_ptr()) == IS_LONG &&
             !php::detail::intAddOverflow(result, Z_LVAL_P(tail.const_ptr()), &result)) && ...);
}

// Read the accumulator only after evaluating the RHS. Numbers need no
// boxing. Snapshot other values before coercion or an object handler runs.
static zend_always_inline php::Float typephp_float_add(const php::Float &left, const php::Variant &right) {
    const auto *value = right.unwrap_ptr();
    if (Z_TYPE_P(value) == IS_DOUBLE) {
        return left + Z_DVAL_P(value);
    }
    if (Z_TYPE_P(value) == IS_LONG) {
        return left + static_cast<php::Float>(Z_LVAL_P(value));
    }
    if (Z_TYPE_P(value) == IS_STRING) {
        // Strict parsing is side-effect free. Let Zend warn on trailing data.
        zend_long integer;
        double floating;
        switch (is_numeric_string(Z_STRVAL_P(value), Z_STRLEN_P(value), &integer, &floating, false)) {
        case IS_LONG:
            return left + static_cast<php::Float>(integer);
        case IS_DOUBLE:
            return left + floating;
        }
    }
    return php::toFloat(php::Variant(left) + php::copyValue(*value));
}

static zend_always_inline php::Float typephp_float_pow(php::Float base, php::Float exp) {
    return std::pow(base, exp);
}

PHPX_API void typephp_throw_member_call_on_non_object(const php::Variant &v, const char *method);

// Static types cannot prove an object receiver is non-null; mirror PHP's
// "Call to a member function on null" Error before an extension call.
template <typename T>
static zend_always_inline T &&typephp_object_receiver(T &&v, const char *method) {
    const php::Variant &variant = v;
    if (!variant.isObject()) {
        typephp_throw_member_call_on_non_object(variant, method);
    }
    return std::forward<T>(v);
}

static zend_always_inline php::Int typephp_keyword_to_int(const php::Variant &v) {
    php::Int out;
    if (v.isObject() && typephp_keyword_object_to_int(v, &out)) {
        return out;
    }
    return php::toInt(v);
}

static zend_always_inline php::Float typephp_keyword_to_float(const php::Variant &v) {
    php::Float out;
    if (v.isObject() && typephp_keyword_object_to_float(v, &out)) {
        return out;
    }
    return php::toFloat(v);
}

static zend_always_inline php::String typephp_keyword_to_string(const php::Variant &v) {
    if (v.isObject()) {
        php::String out;
        if (typephp_keyword_object_to_string(v, &out)) {
            return out;
        }
    }
    return php::toString(v);
}

static zend_always_inline bool typephp_keyword_to_bool(const php::Variant &v) {
    bool out;
    if (v.isObject() && typephp_keyword_object_to_bool(v, &out)) {
        return out;
    }
    return php::toBool(v);
}

namespace typephp_detail {

template <typename T>
static inline bool promotionMatches(const zval *value) noexcept {
    if constexpr (std::is_same_v<T, php::Int>) {
        return Z_TYPE_P(value) == IS_LONG;
    } else if constexpr (std::is_same_v<T, php::Float>) {
        return Z_TYPE_P(value) == IS_DOUBLE;
    } else if constexpr (std::is_same_v<T, php::Bool>) {
        return Z_TYPE_P(value) == IS_TRUE || Z_TYPE_P(value) == IS_FALSE;
    } else {
        static_assert(std::is_same_v<T, php::Str>);
        return Z_TYPE_P(value) == IS_STRING;
    }
}

template <typename T>
static inline T promotionValue(const zval *value) {
    if constexpr (std::is_same_v<T, php::Int>) {
        return Z_LVAL_P(value);
    } else if constexpr (std::is_same_v<T, php::Float>) {
        return Z_DVAL_P(value);
    } else if constexpr (std::is_same_v<T, php::Bool>) {
        return Z_TYPE_P(value) == IS_TRUE;
    } else {
        return php::Str(value);
    }
}

template <typename... T, size_t... I, typename... Defaults>
static inline php::Object newPromotedObject(zend_class_entry *ce,
                                             void (*construct)(php::Object &, T...),
                                             php::FixedArgs args,
                                             std::index_sequence<I...>, Defaults... defaults) {
    using Params = std::tuple<T...>;
    php::Object result;
    if (UNEXPECTED(object_init_ex(result.ptr(), ce) != SUCCESS)) {
        php::throwErrorIfOccurred();
        return result;
    }
    // Array defaults can install a create_object callback. Run it first,
    // then guard the actual object and dispatch the original arguments on a miss.
    PHPX_TRY {
        php::throwErrorIfOccurred();
        auto *ctor = ce->constructor;
        auto *object = result.object();
        if (UNEXPECTED(!ctor || ctor->type != ZEND_INTERNAL_FUNCTION || ctor->common.scope != ce ||
                       (ctor->common.fn_flags & ZEND_ACC_DEPRECATED) || object->ce != ce ||
                       object->handlers != ce->default_object_handlers ||
                       object->handlers->write_property != zend_std_write_property ||
                       zend_execute_internal || ZEND_OBSERVER_ENABLED ||
                       !(promotionMatches<std::tuple_element_t<I, Params>>(args.ptr() + I) && ...))) {
            if (ctor) {
                zend_call_known_function(ctor, object, ce, nullptr, args.count(), args.ptr(), nullptr);
            }
        } else {
            construct(result, promotionValue<std::tuple_element_t<I, Params>>(args.ptr() + I)..., defaults...);
        }
        php::throwErrorIfOccurred();
    } PHPX_CATCH_ALL {
        zend_object_store_ctor_failed(result.object());
        PHPX_RETHROW();
    }
    return result;
}

}  // namespace typephp_detail

template <typename... T, size_t N, typename... Defaults>
static inline php::Object typephp_new_promoted_object(zend_class_entry *ce,
                                                      void (*construct)(php::Object &, T...),
                                                      php::VarList<N> &&args, Defaults... defaults) {
    static_assert(N + sizeof...(Defaults) == sizeof...(T));
    return typephp_detail::newPromotedObject(ce, construct, args, std::make_index_sequence<N>{}, defaults...);
}

/** Known Closure::__invoke call: no method-name lookup or request-local cache. */
PHPX_API php::Variant typephp_call_closure(const php::Variant &closure,
                                          uint32_t param_count = 0,
                                          zval *params = nullptr,
                                          zend_array *named_args = nullptr);

static inline php::Variant typephp_call_closure(const php::Variant &closure,
                                                php::Args &args,
                                                zend_array *named_args = nullptr) {
    return typephp_call_closure(closure, args.count(), args.ptr(), named_args);
}

static zend_always_inline php::Variant typephp_call_closure(const php::Variant &closure,
                                                            php::FixedArgs args,
                                                            zend_array *named_args = nullptr) {
    return typephp_call_closure(closure, args.count(), args.ptr(), named_args);
}

static inline php::Variant typephp_call_cached(const php::Variant &func,
                                               php::FunctionCallCacheSlot &cache,
                                               php::Args &args,
                                               zend_array *named_args = nullptr) {
    return cache.call(func, args, named_args);
}

static zend_always_inline php::Variant typephp_call_cached(const php::Variant &func,
                                                            php::FunctionCallCacheSlot &cache,
                                                            php::FixedArgs args,
                                                            zend_array *named_args = nullptr) {
    return cache.call(func, args, named_args);
}

static zend_always_inline php::Variant typephp_call_cached(const php::Variant &func,
                                                            php::FunctionCallCacheSlot &cache) {
    return cache.call(func);
}

static inline php::Variant typephp_call_method_cached(const php::Variant &object,
                                                      const php::Variant &method,
                                                      php::MethodCallCacheSlot &cache,
                                                      php::Args &args,
                                                      zend_array *named_args = nullptr) {
    return cache.call(object, method, args, named_args);
}

static zend_always_inline php::Variant typephp_call_method_cached(const php::Variant &object,
                                                                  const php::Variant &method,
                                                                  php::MethodCallCacheSlot &cache,
                                                                  php::FixedArgs args,
                                                                  zend_array *named_args = nullptr) {
    return cache.call(object, method, args, named_args);
}

static inline php::Variant typephp_call_method_cached(const php::Variant &object,
                                                      const php::Variant &method,
                                                      php::MethodCallCacheSlot &cache) {
    return cache.call(object, method);
}

static inline php::Variant typephp_call_method_scoped_cached(const php::Variant &object,
                                                             const php::Variant &method,
                                                             const php::CallableScope &scope,
                                                             php::MethodCallCacheSlot &cache,
                                                             php::Args &args,
                                                             zend_array *named_args = nullptr) {
    return cache.callScoped(object, method, scope, args, named_args);
}

static zend_always_inline php::Variant typephp_call_method_scoped_cached(
    const php::Variant &object,
    const php::Variant &method,
    const php::CallableScope &scope,
    php::MethodCallCacheSlot &cache,
    php::FixedArgs args,
    zend_array *named_args = nullptr) {
    return cache.callScoped(object, method, scope, args, named_args);
}

static inline php::Variant typephp_call_method_scoped_cached(const php::Variant &object,
                                                             const php::Variant &method,
                                                             const php::CallableScope &scope,
                                                             php::MethodCallCacheSlot &cache) {
    return cache.callScoped(object, method, scope);
}

/**
 * Custom unset_property handler that resets typed properties to their
 * type-appropriate default values instead of making them uninitialized.
 * Only simple scalar/array types (int, float, bool, string, array) and
 * direct object property slots are handled; union/object types and static
 * properties fall through to std behavior. Existing reference containers are
 * preserved by resetting their inner value.
 */
PHPX_API void typephp_unset_typed_property(zend_object *object, zend_string *member, void **cache_slot);

/**
 * Install TypePHP's property hook and asymmetric-set handlers. On PHP 8.5+
 * this also installs a clone-with handler that preserves the handler table and
 * applies updated properties using the lexical calling scope.
 */
PHPX_API void typephp_install_property_handlers(zend_class_entry *class_entry, zend_object_handlers *handlers);

PHPX_API void typephp_register_callback_property(int module_number,
                                                 zend_class_entry *ce,
                                                 std::string_view name,
                                                 php::ClosureSignature signature);
PHPX_API void typephp_unregister_callback_properties(int module_number);
PHPX_API void typephp_write_checked_callback(const php::Variant &object,
                                            const php::String &member,
                                            const php::Variant &value,
                                            zend_class_entry *scope);
PHPX_API php::Variant typephp_write_dynamic_static_property(const php::String &class_name,
                                                           const php::String &member,
                                                           php::Variant value,
                                                           zend_class_entry *scope);

// Empty callback properties are nullable Closure slots. Keep check() strict
// for explicit toStdFunc conversions and other non-property boundaries.
static inline php::Object typephp_check_callback_property(const php::Variant &value,
                                                         const php::ClosureSignature &signature) {
    return value.isNull() ? php::Object{} : signature.check(value);
}

// Ordinary instance writes have already verified the signature. An external
// alias can update a referenced slot without invoking the object handler.
static inline php::Object typephp_read_callback_property(const php::Variant &slot,
                                                        const php::ClosureSignature &signature) {
    if (UNEXPECTED(slot.isNull())) {
        return {};
    }
    return UNEXPECTED(slot.isReference()) ? signature.check(slot) : php::toObjectExact(slot, zend_ce_closure);
}

// The request template is owned separately. Copy it into a fresh placeholder
// and let Zend separate the array when an instance first writes to it.
static zend_always_inline void typephp_init_array_default(zend_object *object, uint32_t offset,
                                                           const php::Variant &value) {
    auto *slot = OBJ_PROP(object, offset);
    if (EXPECTED(!Z_PROP_FLAG_P(slot) && Z_TYPE_INFO_P(slot) == IS_ARRAY &&
                 Z_ARRVAL_P(slot) == &zend_empty_array && Z_TYPE_P(value.const_ptr()) == IS_ARRAY)) {
        ZVAL_COPY(slot, value.const_ptr());
    } else {
        php::Object(object).attr(offset, php::AttrMode::Update) = value;
    }
}

/**
 * Create an AOT object and initialize its runtime property defaults. A class
 * delegates to the saved allocator when an ancestor owns runtime
 * initialization or custom object storage.
 */
template <typename Initializer>
static inline zend_object *typephp_create_object_with_defaults(zend_class_entry *class_type,
                                                               zend_object *(*base_create_object)(zend_class_entry *),
                                                               bool delegate_to_base,
                                                               Initializer &&initializer) {
    const auto *handlers = class_type->default_object_handlers;
    zend_object *object;
    if (delegate_to_base) {
        object = base_create_object(class_type);
    } else {
        object = zend_objects_new(class_type);
        object_properties_init(object, class_type);
    }

    object->handlers = const_cast<zend_object_handlers *>(zend_get_std_object_handlers());
    PHPX_TRY {
        initializer(object);
    } PHPX_CATCH_ALL {
        object->handlers = handlers;
        PHPX_RETHROW();
    }
    object->handlers = handlers;
    return object;
}

/** Write a dynamic property while preserving the AOT source-level class scope. */
PHPX_API void typephp_write_property_scoped(const php::Variant &object,
                                            const php::Variant &member,
                                            const php::Variant &value,
                                            zend_class_entry *scope);

/**
 * Write a statically named property through its normal object handler while
 * supplying one request-local cache entry dedicated to this write site.
 */
PHPX_API void typephp_write_property_cached(const php::Variant &object,
                                            const php::String &member,
                                            const php::Variant &value,
                                            zend_class_entry *scope,
                                            php::PropertyCacheSlot &cache);

// A native integer needs no indirect/reference resolution or owning
// temporary. Let Zend enforce visibility, types, readonly and hooks.
template <typename T, php::enable_if_integral_non_bool<T> = 0>
static zend_always_inline void typephp_write_property_cached(const php::Variant &receiver, const php::String &member,
                                                             T value, zend_class_entry *scope,
                                                             php::PropertyCacheSlot &cache) {
    php::detail::ValueCapture input{php::copyValue(value)};
    auto *target = receiver.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(target) != IS_OBJECT || (scope && (scope->ce_flags & ZEND_ACC_TRAIT)))) {
        typephp_write_property_cached(receiver, member, input.get(), scope, cache);
        return;
    }
    auto *object = Z_OBJ_P(target);
    {
        php::FakeScopeGuard guard{scope};
        object->handlers->write_property(object, member.str(), input.value.ptr(), cache.data());
    }
    php::throwErrorIfOccurred();
}

/**
 * Bind an object property to an existing PHP reference while preserving
 * declared-property type sources and runtime property-handler semantics.
 */
PHPX_API void typephp_rebind_property_reference(const php::Variant &object,
                                                const php::Variant &member,
                                                const php::Variant &reference,
                                                zend_class_entry *scope);

/** Read a dynamic property using the lexical scope supplied by an AOT trait wrapper. */
PHPX_API php::Variant typephp_read_property_scoped(const php::Variant &object,
                                                   const php::Variant &member,
                                                   zend_class_entry *scope,
                                                   php::AttrMode mode);

/** Write a proven mutable bool/float declaration; return the assigned scalar value. */
PHPX_API php::Bool typephp_write_bool_property(const php::Variant &object,
                                               uint32_t offset,
                                               zend_class_entry *expected,
                                               zend_class_entry *scope,
                                               php::Bool value);
PHPX_API php::Float typephp_write_float_property(const php::Variant &object,
                                                 uint32_t offset,
                                                 zend_class_entry *expected,
                                                 zend_class_entry *scope,
                                                 php::Float value);

/** Read a declared integer value, falling back to Zend for subclasses, hooks and lazy objects. */
PHPX_API php::Int typephp_read_integer_property(const php::Variant &object,
                                                uint32_t offset,
                                                zend_class_entry *expected,
                                                const php::String &name,
                                                zend_class_entry *scope);

namespace php {
// One loop site, public access only. Cache the declaration, never the
// receiver, a slot address, or a borrowed runtime string. Even a hit must
// check the current name, handlers, lazy state and actual slot contents.
class IntegerPropertyCache final {
    zend_class_entry *ce_ = nullptr;
    const zend_property_info *info_ = nullptr;
    zend_class_entry *other_ce_ = nullptr;
    const zend_property_info *other_info_ = nullptr;
    String name_;

    zend_never_inline const zend_property_info *resolve(zend_class_entry *ce, zend_string *name) {
        const auto *info = static_cast<const zend_property_info *>(zend_hash_find_ptr(&ce->properties_info, name));
        if (!info || !(info->flags & ZEND_ACC_PUBLIC) || info->hooks ||
            (info->flags & (ZEND_ACC_STATIC | ZEND_ACC_VIRTUAL | ZEND_ACC_CHANGED)) ||
            !IS_VALID_PROPERTY_OFFSET(info->offset) || !zend_string_equals(name, info->name)) {
            return nullptr;
        }
        // Both slots describe exactly the same member. A dynamic name
        // change invalidates the other class before releasing the old name.
        if (ce_ && name == Z_STR_P(name_.const_ptr())) {
            other_ce_ = ce_;
            other_info_ = info_;
        } else {
            other_ce_ = nullptr;
            other_info_ = nullptr;
            name_ = String(name);
        }
        ce_ = ce;
        return info_ = info;
    }

    template <bool Write, int Kind = IS_LONG>
    zend_always_inline zval *lookup(const zval *value, const String &member) {
        if (UNEXPECTED(!value || Z_TYPE_P(value) != IS_OBJECT || EG(exception))) {
            return nullptr;
        }
        auto *object = Z_OBJ_P(value);
        if (UNEXPECTED(object->handlers->read_property != zend_std_read_property ||
                       object->handlers->write_property != zend_std_write_property ||
                       (OBJ_EXTRA_FLAGS(object) & (IS_OBJ_LAZY_UNINITIALIZED | IS_OBJ_LAZY_PROXY)) ||
                       Z_TYPE_P(member.const_ptr()) != IS_STRING)) {
            return nullptr;
        }
        auto *name = Z_STR_P(member.const_ptr());
        if constexpr (!Write && Kind == IS_LONG) {
            // stdClass has no declared slots. Never retain a bucket across
            // reads: another operation may separate or resize the table.
            if (object->ce == zend_standard_class_def && object->properties && ZSTR_LEN(name) && ZSTR_VAL(name)[0]) {
                auto *slot = detail::findDim(object->properties, name);
                return slot && Z_TYPE_P(slot) == IS_LONG ? slot : nullptr;
            }
        }
        const auto *info = object->ce == ce_ ? info_ : (object->ce == other_ce_ ? other_info_ : nullptr);
        if (!info || name != Z_STR_P(name_.const_ptr())) {
            info = resolve(object->ce, name);
        }
        if (!info) {
            return nullptr;
        }
        if constexpr (Write) {
            if (info->flags & (ZEND_ACC_READONLY | ZEND_ACC_PRIVATE_SET | ZEND_ACC_PROTECTED_SET)) {
                return nullptr;
            }
        }
        auto *slot = OBJ_PROP(object, info->offset);
        return Z_TYPE_P(slot) == Kind && !Z_PROP_FLAG_P(slot) ? slot : nullptr;
    }

  public:
    template <bool Subtract>
    zend_always_inline bool tryAdjust(const Variant &receiver, const String &member, Int amount) {
        return tryAdjust<Subtract>(receiver.unwrap_ptr(), member, amount);
    }

    template <bool Subtract>
    zend_always_inline bool tryAdjust(const zval *receiver, const String &member, Int amount) {
        auto *slot = lookup<true>(receiver, member);
        if (slot && Z_OBJ_HT_P(receiver)->get_property_ptr_ptr != zend_std_get_property_ptr_ptr) {
            return false;
        }
        return detail::tryAdjustInteger<Subtract>(slot, amount);
    }

    // A previous by-reference traversal may have already wrapped every element.
    // Validate the entire update before writing. The same object may occur in
    // every bucket, so bound the total adjustment, not just a single step.
    template <bool Subtract>
    inline bool tryAdjustReferences(Array &source, Variant &target, const String &member, Int amount) {
        if (!source.isArray() || Z_TYPE_P(target.ptr()) > IS_DOUBLE || EG(exception)) {
            return false;
        }
        auto *table = source.array();
        const auto count = table->nNumUsed;
        Int bound;
        if (!count || GC_REFCOUNT(table) != 1 || !HT_IS_PACKED(table) || HT_HAS_ITERATORS(table) ||
            !HT_IS_WITHOUT_HOLES(table) || detail::intMulOverflow(amount, count, &bound)) {
            return false;
        }
        uint32_t offset = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const auto *item = &table->arPacked[i];
            if (!Z_ISREF_P(item) || Z_REFCOUNT_P(item) != 1 || ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(item))) {
                return false;
            }
            auto *object = Z_REFVAL_P(item);
            const auto *slot = lookup<true>(object, member);
            Int limit;
            if (!slot || (Subtract ? detail::intSubOverflow(Z_LVAL_P(slot), bound, &limit)
                                   : detail::intAddOverflow(Z_LVAL_P(slot), bound, &limit))) {
                return false;
            }
            const auto current = (Z_OBJCE_P(object) == ce_ ? info_ : other_info_)->offset;
            if (i && current != offset) {
                return false;
            }
            offset = current;
        }
        for (uint32_t i = 0; i < count; ++i) {
            auto *slot = OBJ_PROP(Z_OBJ_P(Z_REFVAL(table->arPacked[i])), offset);
            Z_LVAL_P(slot) = Subtract ? Z_LVAL_P(slot) - amount : Z_LVAL_P(slot) + amount;
        }
        target.rebindReference(Variant(&table->arPacked[count - 1], Ctor::CopyRef));
        return true;
    }

    zend_always_inline void write(const Variant &receiver, const String &member, Int value) {
        if (auto *slot = lookup<true>(receiver.const_ptr(), member)) {
            ZVAL_LONG(slot, value);
        } else {
            typephp_write_property_scoped(receiver, member, Variant(value), nullptr);
        }
    }

    zend_always_inline Int add(const Int &sum, const Variant &receiver, const String &member) {
        if (const auto *slot = lookup<false>(receiver.const_ptr(), member)) {
            Int result;
            if (!detail::intAddOverflow(sum, Z_LVAL_P(slot), &result)) {
                return result;
            }
        }
        return typephp_int_add(sum, typephp_read_property_scoped(receiver, member, nullptr, AttrMode::Get));
    }

    // Borrow only for a non-reentrant scalar operation. Materialize an
    // owning receiver before any warning, magic method or conversion.
    zend_always_inline bool tryWriteAt(const zval *entry, const String &member, Int value) {
        auto *slot = lookup<true>(entry, member);
        if (!slot) {
            return false;
        }
        Z_LVAL_P(slot) = value;
        return true;
    }

    zend_always_inline void writeAt(const Array &base, Int key, const String &member, Int value) {
        if (tryWriteAt(detail::probeDim(base.const_ptr(), key), member, value)) {
            return;
        }
        typephp_write_property_scoped(base.get(key), member, Variant(value), nullptr);
    }

    zend_always_inline zval *writableArrayAt(const Array &base, Int key, const String &member) {
        return writableArrayAt(detail::probeDim(base.const_ptr(), key), member);
    }

    zend_always_inline zval *writableArrayAt(const zval *object, const String &member) {
        auto *field = lookup<true, IS_ARRAY>(object, member);
        return field && Z_OBJ_HT_P(object)->get_property_ptr_ptr == zend_std_get_property_ptr_ptr &&
               Z_OBJ_HT_P(object)->has_property == zend_std_has_property ? field : nullptr;
    }

    template <typename Key>
    zend_always_inline const zval *probeIndexAt(const Array &base, Int key, const String &member, const Key &index) {
        return probeIndexAt(detail::probeDim(base.const_ptr(), key), member, index);
    }

    template <typename... Keys>
    zend_always_inline const zval *probeIndexAt(const zval *entry, const String &member, const Keys &...indices) {
        if (!entry || Z_TYPE_P(entry) != IS_OBJECT || Z_OBJ_HT_P(entry)->has_property != zend_std_has_property) {
            return nullptr;
        }
        if (auto *field = lookup<false, IS_ARRAY>(entry, member)) {
            return detail::probeDim(field, indices...);
        }
        // A missing declared member is conclusive only for ordinary objects
        // without dynamic properties, lazy initialization or magic accessors.
        auto *obj = Z_OBJ_P(entry);
        auto *ce = obj->ce;
        if (!obj->properties && !ce->__isset && !ce->__get && obj->handlers->read_property == zend_std_read_property &&
            !(OBJ_EXTRA_FLAGS(obj) & (IS_OBJ_LAZY_UNINITIALIZED | IS_OBJ_LAZY_PROXY)) && !EG(exception) &&
            !zend_hash_exists(&ce->properties_info, Z_STR_P(member.const_ptr()))) {
            return php::undef();
        }
        return nullptr;
    }

    // A borrowed link is only valid until the next operation that can run PHP.
    zend_always_inline const zval *objectLink(const zval *entry, const String &member) {
        const auto *slot = lookup<false, IS_OBJECT>(entry, member);
        return slot && Z_OBJ_HT_P(entry)->has_property == zend_std_has_property ? slot : nullptr;
    }

    template <int Kind>
    zend_always_inline const zval *readAt(const zval *entry, const String &member) {
        const auto *slot = lookup<false, Kind>(entry, member);
        return slot && Z_OBJ_HT_P(entry)->has_property == zend_std_has_property ? slot : nullptr;
    }

    zend_always_inline const zval *columnInteger(const zval *entry, const String &member) {
        return readAt<IS_LONG>(entry, member);
    }

    // For integer columns SORT_STRING equality is exactly integer equality.
    // On a collision retry the whole expression before exposing a result.
    template <typename Fallback>
    inline Int countDistinctColumn(const zval *source, const String &member, Fallback fallback) {
        if (!source || Z_TYPE_P(source) != IS_ARRAY || zend_hash_num_elements(Z_ARRVAL_P(source)) > 32 || EG(exception)) {
            return fallback();
        }
        Int keys[32];
        uint32_t seen = 0;
        Int count = 0;
        zval *entry;
        ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(source), entry) {
            auto *field = columnInteger(entry, member);
            if (!field) {
                return fallback();
            }
            const Int value = Z_LVAL_P(field);
            const auto index = static_cast<zend_ulong>(value) & 31;
            const uint32_t bit = 1u << index;
            if (!(seen & bit)) {
                keys[index] = value;
                seen |= bit;
                ++count;
            } else if (keys[index] != value) {
                return fallback();
            }
        } ZEND_HASH_FOREACH_END();
        return count;
    }

    // Both probes are non-reentrant. Pin the new value before releasing the
    // old string, including when the receiver and source alias each other.
    zend_always_inline bool tryCopyString(const zval *entry, const String &member, const zval *source) {
        if (!source) {
            return false;
        }
        auto *target = lookup<true, IS_STRING>(entry, member);
        if (!target) {
            return false;
        }
        if (Z_STR_P(target) != Z_STR_P(source)) {
            auto *value = zend_string_copy(Z_STR_P(source));
            zend_string_release(Z_STR_P(target));
            ZVAL_STR(target, value);
        }
        return true;
    }

    zend_always_inline zval *exclusiveArrayAt(const zval *entry, const String &member) {
        auto *field = writableArrayAt(entry, member);
        return field && detail::exclusiveArray(field) ? field : nullptr;
    }

    zend_always_inline const zval *tryStoreIndex(const Array &base, Int key, const String &member,
                                          const detail::ArrayDimAssignment &operands) {
        return tryStoreIndex(detail::probeDim(base.const_ptr(), key), member, operands);
    }

    zend_always_inline const zval *tryStoreIndex(const zval *entry, const String &member,
                                          const detail::ArrayDimAssignment &operands) {
        auto *field = exclusiveArrayAt(entry, member);
        // Only a successful non-reentrant store can lend its array to an
        // immediate scalar read. Never hold this pointer across a statement.
        if (field && typephp_try_store_scalar_index(field, operands.key.get(), operands.rhs.get()).valid) {
            return field;
        }
        return nullptr;
    }

    // A local subscript is read after evaluating the right-hand side.
    template <typename Key>
    zend_always_inline const zval *tryStoreLateIndex(const zval *entry, const String &member,
                                                   detail::ValueCapture &&rhs, const Key &key) {
        auto *field = exclusiveArrayAt(entry, member);
        return field && typephp_try_store_scalar_index(field, copyValue(key), rhs.get()).valid ? field : nullptr;
    }

    template <typename Key>
    zend_always_inline const zval *tryStoreLateIndex(const Array &base, Int index, const String &member,
                                                   detail::ValueCapture &&rhs, const Key &key) {
        return tryStoreLateIndex(detail::probeDim(base.const_ptr(), index), member, std::move(rhs), key);
    }

    zend_always_inline const zval *tryStoreNestedIndex(const zval *entry, const String &member,
                                                        detail::NestedAssignment &&operands) {
        auto *field = writableArrayAt(entry, member);
        return typephp_try_store_nested_index(field, operands);
    }

    // Only public, initialized integer fields are safe to copy without a
    // handler call. Discard the private partial result before replaying PHP.
    template <typename Fallback>
    inline Array integerColumn(zend_array *rows, const String &member, Fallback fallback) {
        auto *result = zend_new_array(rows->nNumUsed);
        zend_hash_real_init_packed(result);
        ZEND_HASH_FILL_PACKED(result) {
            for (uint32_t i = 0; i < rows->nNumUsed; ++i) {
                const auto *entry = &rows->arPacked[i];
                const auto *slot = columnInteger(entry, member);
                if (!slot) {
                    zend_array_destroy(result);
                    return fallback();
                }
                ZEND_HASH_FILL_SET_LONG(Z_LVAL_P(slot));
                ZEND_HASH_FILL_NEXT();
            }
        } ZEND_HASH_FILL_END();
        return Array::adoptArray(result);
    }

    template <typename Key>
    inline bool trySumIndex(const Array &source, Variant &target, Int &sum, const String &member, const Key &index,
                            Int fallback) {
        auto *out = target.ptr();
        if (Z_TYPE_P(source.const_ptr()) != IS_ARRAY || EG(exception) ||
            (Z_TYPE_P(out) > IS_NULL && (Z_TYPE_P(out) != IS_OBJECT || GC_REFCOUNT(Z_OBJ_P(out)) < 2))) {
            return false;
        }
        auto total = sum;
        zval *entry;
        const zval *last = nullptr;
        ZEND_HASH_FOREACH_VAL(source.array(), entry) {
            const auto *field = lookup<false, IS_ARRAY>(entry, member);
            if (!field || Z_OBJ_HT_P(entry)->has_property != zend_std_has_property) {
                return false;
            }
            auto term = typephp_integer_dim(detail::probeDim(field, index), {fallback, true});
            if (!term.valid || detail::intAddOverflow(total, term.value, &total)) {
                return false;
            }
            last = entry;
        } ZEND_HASH_FOREACH_END();
        if (last) {
            detail::tryAssignPlainValue(out, last);
            sum = total;
        }
        return true;
    }

    zend_always_inline Int addAt(const Int &sum, const Array &base, Int key, const String &member) {
        if (const auto *slot = lookup<false>(detail::probeDim(base.const_ptr(), key), member)) {
            Int result;
            if (!detail::intAddOverflow(sum, Z_LVAL_P(slot), &result)) {
                return result;
            }
        }
        return typephp_int_add(sum, typephp_read_property_scoped(base.get(key), member, nullptr, AttrMode::Get));
    }
};
} // namespace php

// The VM supplies a dedicated three-pointer cache to has_property for a
// constant name. Leave offset validation, magic methods and hooks to Zend.
static inline bool typephp_has_property(const php::Variant &receiver, const php::String &name,
                                        zend_class_entry *scope, php::PropertyCacheSlot &cache,
                                        php::PropertyOperation op) {
    const auto *value = receiver.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(value) != IS_OBJECT)) {
        return false;
    }
    auto *object = Z_OBJ_P(value);
    php::FakeScopeGuard guard{scope};
    const bool result = object->handlers->has_property(object, name.str(), op, cache.data());
    php::throwErrorIfOccurred();
    return result;
}

namespace typephp_detail {
template <int Mode, typename Consume>
static zend_never_inline auto readPropertySlow(zend_object *object, const php::String &name, zend_class_entry *scope,
                                               void **cache, Consume consume) {
    zval rv;
    ZVAL_UNDEF(&rv);
    zval *slot;
    {
        php::FakeScopeGuard guard{scope};
        slot = object->handlers->read_property(object, name.str(), Mode, cache, &rv);
    }
    if (UNEXPECTED(EG(exception))) {
        zval_ptr_dtor(&rv);
        php::throwErrorIfOccurred();
    }
    if (UNEXPECTED(slot == &rv)) {
        php::Variant owned(&rv, php::Ctor::Move);
        return consume(owned.unwrap_ptr());
    }
    if (UNEXPECTED(!slot)) {
        return consume(php::undef());
    }
    ZVAL_DEINDIRECT(slot);
    ZVAL_DEREF(slot);
    return consume(slot);
}

// The caller has checked the handler and lazy state. A cache belongs
// to one literal name, scope and access mode, never to an object.
static zend_always_inline zval *cachedProperty(zend_object *object, const php::String &name,
                                               php::PropertyCacheSlot &cache) {
    if (UNEXPECTED(object->ce != cache.data()[0])) {
        return nullptr;
    }
    const auto offset = reinterpret_cast<uintptr_t>(cache.data()[1]);
    if (IS_VALID_PROPERTY_OFFSET(offset)) {
        auto *slot = OBJ_PROP(object, offset);
        return Z_ISUNDEF_P(slot) ? nullptr : slot;
    }
    // A dynamic offset is a hint. Check the current table and its key,
    // including after another object of the same class populated the cache.
    auto *table = object->properties;
    if (object->ce == zend_standard_class_def && table && !HT_IS_PACKED(table)
        && IS_DYNAMIC_PROPERTY_OFFSET(offset) && !IS_UNKNOWN_DYNAMIC_PROPERTY_OFFSET(offset)) {
        const auto index = ZEND_DECODE_DYN_PROP_OFFSET(offset) / sizeof(Bucket);
        if (index < table->nNumUsed) {
            auto &bucket = table->arData[index];
            if (bucket.key && zend_string_equals(bucket.key, name.str())
                && Z_TYPE(bucket.val) != IS_INDIRECT && !Z_ISUNDEF(bucket.val)) {
                return &bucket.val;
            }
        }
    }
    return nullptr;
}

template <int Mode, bool Borrowed, typename Consume>
static zend_always_inline auto probeObjectProperty(zend_object *object, const php::String &name,
                                                   zend_class_entry *scope, php::PropertyCacheSlot &cache, Consume consume) {
    const bool standard = object->handlers->read_property == zend_std_read_property
        && !(OBJ_EXTRA_FLAGS(object) & (IS_OBJ_LAZY_UNINITIALIZED | IS_OBJ_LAZY_PROXY));
    if constexpr (Mode == BP_VAR_R) {
        if (UNEXPECTED(object->ce->ce_flags & ZEND_ACC_ENUM)) {
            if (object->ce->enum_backing_type != IS_UNDEF && zend_string_equals_literal(name.str(), "value")) {
                return consume(zend_enum_fetch_case_value(object));
            }
            if (zend_string_equals_literal(name.str(), "name")) {
                return consume(zend_enum_fetch_case_name(object));
            }
        }
    }
    auto *slot = standard ? cachedProperty(object, name, cache) : nullptr;
    if (EXPECTED(slot)) {
        ZVAL_DEREF(slot);
        return consume(slot);
    }
    if constexpr (Borrowed) {
        // A getter can erase the receiver or resize its owning container.
        // Pin it before any user code runs, through the final value copy.
        php::Object owner(object);
        return readPropertySlow<Mode>(object, name, scope, standard ? cache.data() : nullptr, consume);
    }
    return readPropertySlow<Mode>(object, name, scope, standard ? cache.data() : nullptr, consume);
}

// BP_VAR_IS performs the complete ?? lookup, including __isset and __get.
// Never retain a borrowed property address across assignment or conversion.
template <int Mode, bool Borrowed = false, typename Consume>
static zend_always_inline auto probeProperty(const php::Variant &receiver, const php::String &name,
                                             zend_class_entry *scope, php::PropertyCacheSlot &cache, Consume consume) {
    const auto *value = receiver.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(value) != IS_OBJECT)) {
        if constexpr (Mode == BP_VAR_R) {
            auto result = typephp_read_property_scoped(receiver, name, scope, php::AttrMode::Get);
            return consume(result.unwrap_ptr());
        }
        return consume(php::undef());
    }
    auto *object = Z_OBJ_P(value);
    return probeObjectProperty<Mode, Borrowed>(object, name, scope, cache, consume);
}
} // namespace typephp_detail

static zend_always_inline php::Variant typephp_copy_element_property(const php::Object &receiver,
                                                                    const php::String &name,
                                                                    php::PropertyCacheSlot &cache) {
    auto *scope = receiver.isObject() ? receiver.ce() : nullptr;
    return typephp_detail::probeProperty<BP_VAR_R, true>(receiver, name, scope, cache, [](const zval *value) {
        return php::copyValue(*value);
    });
}

static zend_always_inline php::Variant typephp_copy_property(const php::Variant &receiver, const php::String &name,
                                                            zend_class_entry *scope, php::PropertyCacheSlot &cache) {
    return typephp_detail::probeProperty<BP_VAR_R>(receiver, name, scope, cache, [](const zval *value) {
        if (Z_TYPE_P(value) == IS_LONG) {
            return php::copyValue(Z_LVAL_P(value));
        }
        return php::copyValue(*value);
    });
}

static zend_always_inline typephp_detail::FieldString typephp_property_string(
    const php::Variant &receiver, const php::String &name, zend_class_entry *scope, php::PropertyCacheSlot &cache) {
    return typephp_detail::probeProperty<BP_VAR_R>(receiver, name, scope, cache, typephp_detail::fieldString);
}

template <auto Search, typename... Option>
static inline php::Variant typephp_search_property(TypePhpBuiltinResolver resolve, const php::Variant &receiver,
                                                 const php::String &name, zend_class_entry *scope,
                                                 php::PropertyCacheSlot &cache, const php::String &needle,
                                                 Option... option) {
    return typephp_detail::probeProperty<BP_VAR_R>(receiver, name, scope, cache, [&](const zval *value) {
        return typephp_mixed_search<Search>(resolve, value, needle, option...);
    });
}

template <TypePhpStringTransform Op>
static inline php::String typephp_transform_string(TypePhpBuiltinResolver resolve, const php::Variant &receiver,
                                                  const php::String &name, zend_class_entry *scope,
                                                  php::PropertyCacheSlot &cache) {
    return typephp_detail::probeProperty<BP_VAR_R>(receiver, name, scope, cache, [resolve](const zval *value) {
        return typephp_transform_string<Op>(resolve, value);
    });
}

template <bool Strict>
static inline bool typephp_compare_property(const php::String &literal, const php::Variant &receiver,
                                            const php::String &name, zend_class_entry *scope, php::PropertyCacheSlot &cache) {
    return typephp_detail::probeProperty<BP_VAR_R>(receiver, name, scope, cache, [&](const zval *value) {
        if (Z_TYPE_P(value) == IS_STRING) {
            return zend_string_equals(Z_STR_P(value), literal.str());
        }
        // Own the operand before a loose comparison can invoke user code.
        return !Strict && php::equals(php::copyValue(*value), literal);
    });
}

namespace typephp_detail {
// Integer string offsets share Zend's single-byte strings. The caller
// owns the temporary zval and must consume it before leaving this scope.
template <int Mode, typename Key>
static zend_always_inline const zval *probeFieldOffset(const zval *root, const Key &key, zval &byte) {
    if constexpr (Mode == BP_VAR_R && php::is_integral_non_bool_v<Key>) {
        if (Z_TYPE_P(root) == IS_STRING) {
            const auto index = php::String::normalizeOffset(key, Z_STRLEN_P(root));
            if (index >= 0) {
                ZVAL_STR(&byte, zend_one_char_string[static_cast<unsigned char>(Z_STRVAL_P(root)[index])]);
                return &byte;
            }
        }
    }
    return php::detail::probeDim(root, key);
}

// Assignment operands are normal reads. Report a missing key before the
// next operand runs, without retaining a bucket across the error handler.
template <typename Key>
static zend_always_inline php::Variant copyOffsetOperand(php::Variant &input, const Key &key) {
    zval byte;
    const auto *slot = probeFieldOffset<BP_VAR_R>(input.unwrap_ptr(), key, byte);
    if (UNEXPECTED(slot == php::undef())) {
        if constexpr (php::is_integral_non_bool_v<Key>) {
            zend_error(E_WARNING, "Undefined array key " ZEND_LONG_FMT, static_cast<zend_long>(key));
        } else if constexpr (std::is_same_v<Key, zend_string *>) {
            zend_error(E_WARNING, "Undefined array key \"%s\"", ZSTR_VAL(key));
        } else {
            zend_ulong index;
            if (ZEND_HANDLE_NUMERIC(key.str(), index)) {
                zend_error(E_WARNING, "Undefined array key " ZEND_LONG_FMT, static_cast<zend_long>(index));
            } else {
                zend_error(E_WARNING, "Undefined array key \"%s\"", key.data());
            }
        }
        php::throwErrorIfOccurred();
        return php::copyValue(nullptr);
    }
    if (slot) {
        if (Z_TYPE_P(slot) == IS_LONG) {
            return php::copyValue(Z_LVAL_P(slot));
        }
        return php::copyValue(*slot);
    }
    if constexpr (std::is_same_v<Key, zend_string *>) {
        return php::copyValue(input.item(php::String(key), false));
    } else {
        if constexpr (php::is_integral_non_bool_v<Key>) {
            if (input.isString()) {
                zend_error(E_WARNING, "Uninitialized string offset " ZEND_LONG_FMT, static_cast<zend_long>(key));
                php::throwErrorIfOccurred();
                return php::copyValue(ZSTR_EMPTY_ALLOC());
            }
        }
        return php::copyValue(input.item(key, false));
    }
}

// A consumer may borrow the slot until it calls back into PHP. A failed
// array probe has not invoked ArrayAccess yet, so read exactly once here.
template <int Mode = BP_VAR_R, typename Consume, typename Key>
static zend_always_inline auto consumeValue(Consume consume, php::Variant &base, const Key &key) {
    zval byte;
    const auto *value = probeFieldOffset<Mode>(base.unwrap_ptr(), key, byte);
    if (EXPECTED(value)) {
        return consume(value);
    }
    if constexpr (Mode == BP_VAR_IS) {
        // Coalescing a missing offset must not call offsetGet().
        php::Variant result;
        const bool found = php::exists(base, {{php::ArrayDimFetch, php::Variant(key)}}, result);
        return consume(found ? result.unwrap_ptr() : php::undef());
    } else if constexpr (std::is_same_v<Key, zend_string *>) {
        return consume(php::copyValue(base.item(php::String(key), false)).unwrap_ptr());
    } else {
        return consume(php::copyValue(base.item(key, false)).unwrap_ptr());
    }
}

template <int Mode = BP_VAR_R, typename Consume>
static zend_always_inline auto consumeValue(Consume consume, const php::Variant &receiver, const php::String &name,
                                            zend_class_entry *scope, php::PropertyCacheSlot &cache) {
    return probeProperty<Mode>(receiver, name, scope, cache, consume);
}

template <int Mode = BP_VAR_R, typename Consume>
static zend_always_inline auto consumeValue(Consume consume, const php::Variant &value) {
    return consume(value.unwrap_ptr());
}

// A nested coalesce reads both fields in BP_VAR_IS mode. The outer
// object may belong to a bucket that its own getter removes.
template <int Mode, typename Consume, typename... Args>
static zend_always_inline auto consumeValue(Consume consume, const php::String &name, zend_class_entry *scope,
                                            php::PropertyCacheSlot &cache, php::Variant &base, Args &&...args) {
    static_assert(Mode == BP_VAR_IS);
    return consumeValue<Mode>([&](const zval *parent) {
        if (UNEXPECTED(Z_TYPE_P(parent) != IS_OBJECT)) {
            return consume(php::undef());
        }
        return probeObjectProperty<Mode, true>(Z_OBJ_P(parent), name, scope, cache, consume);
    }, base, std::forward<Args>(args)...);
}

// Only scalar comparisons can safely borrow a field. Object comparison
// handlers may mutate either operand, and arrays can contain objects.
template <bool Strict>
static zend_always_inline bool compareValues(const zval *left, const zval *right) {
    if (Z_TYPE_P(left) == IS_STRING && Z_TYPE_P(right) == IS_STRING) {
        return Strict ? zend_string_equals(Z_STR_P(left), Z_STR_P(right))
                      : zend_fast_equal_strings(Z_STR_P(left), Z_STR_P(right));
    }
    if constexpr (Strict) {
        return fast_is_identical_function(NO_CONST_Z(left), NO_CONST_Z(right));
    }
    if (UNEXPECTED(Z_TYPE_P(left) >= IS_ARRAY || Z_TYPE_P(right) >= IS_ARRAY ||
                   Z_ISUNDEF_P(left) || Z_ISUNDEF_P(right))) {
        return php::equals(php::copyValue(*left), php::copyValue(*right));
    }
    return fast_equal_check_function(NO_CONST_Z(left), NO_CONST_Z(right));
}

} // namespace typephp_detail

// Acquire the leaf before releasing the previous destination, which
// can itself own the entire path. Reference writes still need validation.
static zend_always_inline void typephp_assign_field(php::Variant &target, php::Variant value) {
    if (EXPECTED(Z_TYPE_P(target.ptr()) < IS_REFERENCE && Z_TYPE_P(value.ptr()) < IS_REFERENCE)) {
        php::detail::storeDim(target.ptr(), value);
    } else {
        target = std::move(value);
    }
}

// An ordinary array bucket can be borrowed through the second lookup.
// Snapshot a non-array before item() can call back into PHP.
template <typename Key, typename... Args>
static zend_always_inline php::Variant typephp_copy_nested_dim(const Key &key, Args &&...args) {
    return typephp_detail::consumeValue([&](const zval *parent) {
        zval byte;
        const auto *value = typephp_detail::probeFieldOffset<BP_VAR_R>(parent, key, byte);
        if (EXPECTED(value)) {
            return php::copyValue(*value);
        }
        auto owner = php::copyValue(*parent);
        return php::copyValue(owner.item(key, false));
    }, std::forward<Args>(args)...);
}

// The slow property path pins a borrowed receiver before running a getter.
// The leaf always leaves the probe as an owned, dereferenced value.
template <typename... Args>
static zend_always_inline php::Variant typephp_copy_nested_property(const php::String &name, zend_class_entry *scope,
                                                                    php::PropertyCacheSlot &cache, Args &&...args) {
    return typephp_detail::consumeValue([&](const zval *parent) {
        if (UNEXPECTED(Z_TYPE_P(parent) != IS_OBJECT)) {
            return typephp_read_property_scoped(php::copyValue(*parent), name, scope, php::AttrMode::Get);
        }
        return typephp_detail::probeObjectProperty<BP_VAR_R, true>(Z_OBJ_P(parent), name, scope, cache,
            [](const zval *value) { return php::copyValue(*value); });
    }, std::forward<Args>(args)...);
}

// Only a string/string append may borrow the slot across the write.
// Conversion can run PHP and invalidate the field, so own it first.
template <typename Target, typename... Args>
static zend_always_inline void typephp_append_field(Target &target, Args &&...args) {
    typephp_detail::consumeValue([&](const zval *value) {
        if (Z_TYPE_P(value) == IS_STRING && php::tryAppendParts(target, {Z_STR_P(value)})) {
            return;
        }
        auto rhs = php::copyValue(*value);
        if constexpr (std::is_same_v<Target, php::String>) {
            target.append(rhs);
        } else {
            target = php::concat({php::toString(target), php::toString(rhs)});
        }
    }, std::forward<Args>(args)...);
}

static zend_always_inline void typephp_append_property(php::String &target, const php::Variant &receiver,
                                                        const php::String &name, zend_class_entry *scope,
                                                        php::PropertyCacheSlot &cache) {
    typephp_append_field(target, receiver, name, scope, cache);
}

// Bind the other local by reference. A property getter or offsetGet may
// update it before the comparison opcode would read its value.
template <bool Strict, bool Reverse, typename Expected, typename... Args>
static zend_always_inline bool typephp_compare_value(const Expected &expected, Args &&...args) {
    return typephp_detail::consumeValue([&](const zval *value) {
        zval number;
        const zval *other;
        if constexpr (std::is_integral_v<Expected>) {
            if constexpr (Strict) {
                return Z_TYPE_P(value) == IS_LONG && Z_LVAL_P(value) == expected;
            }
            ZVAL_LONG(&number, expected);
            other = &number;
        } else {
            other = expected.unwrap_ptr();
        }
        if constexpr (Reverse) {
            return typephp_detail::compareValues<Strict>(other, value);
        }
        return typephp_detail::compareValues<Strict>(value, other);
    }, std::forward<Args>(args)...);
}

template <auto Predicate, int Mode = BP_VAR_R, typename... Args>
static inline bool typephp_field_is(Args &&...args) {
    return typephp_detail::consumeValue<Mode>([](const zval *value) {
        if constexpr (std::is_integral_v<decltype(Predicate)>) {
            // A missing key in (field ?? null) tests as null.
            const auto type = Mode == BP_VAR_IS && Z_ISUNDEF_P(value) ? IS_NULL : Z_TYPE_P(value);
            return (Predicate & (1U << type)) != 0;
        } else {
            return Predicate(value);
        }
    }, std::forward<Args>(args)...);
}

template <typename Transform, typename... Args>
static inline php::String typephp_apply_string(TypePhpBuiltinResolver resolve, Transform transform, Args &&...args) {
    return typephp_detail::consumeValue([=](const zval *value) {
        if (EXPECTED(Z_TYPE_P(value) == IS_STRING)) {
            return transform(php::String(Z_STR_P(value)));
        }
        return php::call(resolve(), php::VarList{php::copyValue(*value)}).toString();
    }, std::forward<Args>(args)...);
}

// Only equal types with a compiler-proven exact comparison reach match.
// Snapshot the operand before a loose comparison can invoke __toString.
template <int Type, typename Match, typename ArrayFactory, typename... Args>
static inline bool typephp_literal_contains(Match match, ArrayFactory make, Args &&...args) {
    return typephp_detail::consumeValue([&](const zval *value) {
        if (UNEXPECTED(Z_TYPE_P(value) != Type)) {
            return php::fn::in_array(php::copyValue(*value), make());
        }
        if constexpr (Type == IS_STRING) {
            return match(Z_STR_P(value));
        } else {
            static_assert(Type == IS_LONG);
            return match(Z_LVAL_P(value));
        }
    }, std::forward<Args>(args)...);
}

static inline bool typephp_property_is_string(const php::Variant &receiver, const php::String &name,
                                             zend_class_entry *scope, php::PropertyCacheSlot &cache) {
    return typephp_detail::probeProperty<BP_VAR_R>(receiver, name, scope, cache, [](const zval *value) {
        return Z_TYPE_P(value) == IS_STRING;
    });
}

// Ordered temporaries are independent slots, never lvalues. Acquire the
// field before releasing any previous value left by an interrupted statement.
namespace typephp_detail {
struct FieldSnapshot {
    php::Variant &target;

    zend_always_inline void operator()(const zval *value) const {
        if (UNEXPECTED(!php::detail::tryAssignPlainValue(target.ptr(), value))) {
            target = php::copyValue(*value);
        }
    }
};
} // namespace typephp_detail

template <typename... Args>
static zend_always_inline void typephp_snapshot_field(php::Variant &target, Args &&...args) {
    typephp_detail::consumeValue(typephp_detail::FieldSnapshot{target}, std::forward<Args>(args)...);
}

static zend_always_inline void typephp_release_field(php::Variant &target) {
    const zval empty{};
    if (UNEXPECTED(!php::detail::tryAssignPlainValue(target.ptr(), &empty))) {
        target.unset();
    }
}

// Both operands have already been evaluated. An integer RHS can use
// Variant's checked integer overloads without a second conversion.
template <typename Operation>
static zend_always_inline auto typephp_numeric_field(const php::Variant &left, const php::Variant &right, Operation op) {
    const auto *value = right.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(value) == IS_LONG)) {
        return op(left, Z_LVAL_P(value));
    }
    return op(left, right);
}

// Read a local RHS after the getter. Only integer pairs can compare
// borrowed slots here. Conversions and object handlers need owned operands.
template <typename Operation, typename Right, typename... Args>
static zend_always_inline bool typephp_order_field(Operation op, const Right &right, Args &&...args) {
    return typephp_detail::consumeValue([&](const zval *left) {
        if (Z_TYPE_P(left) == IS_LONG) {
            if constexpr (php::is_integral_non_bool_v<Right>) {
                return op(Z_LVAL_P(left), right);
            } else if (right.isInt()) {
                return op(Z_LVAL_P(left), Z_LVAL_P(right.unwrap_ptr()));
            }
        }
        return op(php::copyValue(*left), php::copyValue(right));
    }, std::forward<Args>(args)...);
}

// Only count(array) can borrow the slot. Keep Countable dispatch and errors
// in the regular count wrapper, with a snapshot across any callbacks.
template <typename Count, typename... Args>
static inline php::Int typephp_count_field(Count count, Args &&...args) {
    return typephp_detail::consumeValue([count](const zval *value) {
        return Z_TYPE_P(value) == IS_ARRAY ? static_cast<php::Int>(zend_hash_num_elements(Z_ARRVAL_P(value)))
                                          : count(php::copyValue(*value), 0);
    }, std::forward<Args>(args)...);
}

// The compiler has already resolved the literal property name "value".
// Resolve the member string and property cache only for a regular read.
template <typename Fallback>
static zend_always_inline php::Int typephp_enum_value_strlen_or(const php::Variant &receiver, Fallback fallback) {
    const auto *object = receiver.const_ptr();
    if (Z_TYPE_P(object) == IS_OBJECT && (Z_OBJCE_P(object)->ce_flags & ZEND_ACC_ENUM)
        && Z_OBJCE_P(object)->enum_backing_type == IS_STRING) {
        return static_cast<php::Int>(Z_STRLEN_P(zend_enum_fetch_case_value(Z_OBJ_P(object))));
    }
    return fallback();
}

static zend_always_inline php::Int typephp_property_strlen(TypePhpBuiltinResolver resolve, const php::Variant &receiver,
                                                          const php::String &name, zend_class_entry *scope,
                                                          php::PropertyCacheSlot &cache) {
    return typephp_detail::probeProperty<BP_VAR_R>(receiver, name, scope, cache, [resolve](const zval *value) -> php::Int {
        if (Z_TYPE_P(value) == IS_STRING) {
            return static_cast<php::Int>(Z_STRLEN_P(value));
        }
        return php::call(resolve(), php::VarList{php::Variant(value)}).toInt();
    });
}

namespace typephp_detail {
// Read scalars in place. Take ownership before any conversion that can
// invoke user code (object handlers, or a warning on array-to-string).
template <typename Result>
static zend_always_inline Result castFieldValue(const zval *value) {
    if constexpr (std::is_same_v<Result, php::Bool>) {
        if (Z_TYPE_P(value) == IS_LONG) {
            return Z_LVAL_P(value) != 0;
        }
        if (Z_TYPE_P(value) <= IS_TRUE) {
            return Z_TYPE_P(value) == IS_TRUE;
        }
        // NaN coercion can invoke an error handler on PHP 8.5.
        if (EXPECTED(Z_TYPE_P(value) != IS_DOUBLE && Z_TYPE_P(value) != IS_OBJECT)) {
            return i_zend_is_true(value);
        }
        const bool result = php::copyValue(*value).toBool();
        php::throwErrorIfOccurred();
        return result;
    } else if constexpr (std::is_same_v<Result, php::Int>) {
        if (Z_TYPE_P(value) == IS_LONG) {
            return Z_LVAL_P(value);
        }
        return Z_TYPE_P(value) == IS_STRING ? php::toInt(NO_CONST_Z(value)) : php::copyValue(*value).toInt();
    } else if constexpr (std::is_same_v<Result, php::Float>) {
        if (Z_TYPE_P(value) == IS_LONG) {
            return static_cast<php::Float>(Z_LVAL_P(value));
        }
        if (Z_TYPE_P(value) == IS_DOUBLE) {
            return Z_DVAL_P(value);
        }
        return Z_TYPE_P(value) == IS_STRING ? php::toFloat(NO_CONST_Z(value)) : php::copyValue(*value).toFloat();
    } else {
        static_assert(std::is_same_v<Result, php::String>);
        if (Z_TYPE_P(value) == IS_STRING) {
            return php::String(Z_STR_P(value));
        }
        if (Z_TYPE_P(value) == IS_LONG) {
            return php::toString(Z_LVAL_P(value));
        }
        return php::copyValue(*value).toString();
    }
}
} // namespace typephp_detail

template <typename Result, typename... Args>
static zend_always_inline Result typephp_cast_field(Args &&...args) {
    return typephp_detail::consumeValue(typephp_detail::castFieldValue<Result>, std::forward<Args>(args)...);
}

template <typename Key>
static zend_always_inline bool typephp_array_truth(php::Array &array, const Key &key) {
    auto *slot = php::detail::findDim(array.array(), key);
    if (EXPECTED(slot && Z_TYPE_P(slot) == IS_LONG)) {
        return Z_LVAL_P(slot) != 0;
    }
    return typephp_cast_field<php::Bool>(array, key);
}

static inline php::Int typephp_property_int(const php::Variant &receiver, const php::String &name,
                                            zend_class_entry *scope, php::PropertyCacheSlot &cache) {
    return typephp_cast_field<php::Int>(receiver, name, scope, cache);
}

static inline bool typephp_property_bool(const php::Variant &receiver, const php::String &name,
                                         zend_class_entry *scope, php::PropertyCacheSlot &cache) {
    return typephp_cast_field<php::Bool>(receiver, name, scope, cache);
}

namespace typephp_detail {
static zend_always_inline bool testField(const zval *value, php::PropertyOperation op) {
    return op == php::PROP_ISSET ? Z_TYPE_P(value) > IS_NULL : castFieldValue<php::Bool>(value);
}

// A miss leaves the fallback to the caller. Do not clear a live result
// here and then assign the default a second time.
static zend_always_inline bool fetchField(php::Variant &result, const zval *value) {
    if (Z_TYPE_P(value) <= IS_NULL) {
        return false;
    }
    typephp_assign_field(result, php::copyValue(*value));
    return true;
}

// Keep the leaf operation inline on cache hits, and share one slow-path
// instantiation across different forms of the intermediate read.
struct PropertyPresence {
    php::PropertyOperation op;
    const php::String &name;
    zend_class_entry *scope;
    php::PropertyCacheSlot &cache;

    zend_always_inline bool operator()(const zval *parent) const {
        if (UNEXPECTED(Z_TYPE_P(parent) != IS_OBJECT)) {
            return false;
        }
        auto *object = Z_OBJ_P(parent);
        if (object->handlers->has_property == zend_std_has_property
            && !(OBJ_EXTRA_FLAGS(object) & (IS_OBJ_LAZY_UNINITIALIZED | IS_OBJ_LAZY_PROXY))) {
            if (auto *slot = cachedProperty(object, name, cache)) {
                ZVAL_DEREF(slot);
                return testField(slot, op);
            }
        }
        // A magic method can erase the only reference to this receiver.
        return typephp_has_property(php::copyValue(*parent), name, scope, cache, op);
    }
};
} // namespace typephp_detail

// Only the intermediate read is shared. An isset/empty leaf needs the
// has_property handler, whereas ?? must fetch the value once in BP_VAR_IS.
template <typename... Args>
static zend_always_inline bool typephp_has_nested_property(php::PropertyOperation op, const php::String &name,
                                                           zend_class_entry *scope, php::PropertyCacheSlot &cache,
                                                           Args &&...args) {
    return typephp_detail::consumeValue<BP_VAR_IS>(typephp_detail::PropertyPresence{op, name, scope, cache},
                                                   std::forward<Args>(args)...);
}

template <typename... Args>
static zend_always_inline bool typephp_fetch_nested_property(php::Variant &result, const php::String &name,
                                                             zend_class_entry *scope, php::PropertyCacheSlot &cache,
                                                             Args &&...args) {
    return typephp_detail::consumeValue<BP_VAR_IS>([&](const zval *value) {
        return typephp_detail::fetchField(result, value);
    }, name, scope, cache, std::forward<Args>(args)...);
}

template <typename Key, typename... Args>
static zend_always_inline bool typephp_has_nested_dim(php::PropertyOperation op, const Key &key, Args &&...args) {
    return typephp_detail::consumeValue<BP_VAR_IS>([&](const zval *parent) {
        if (Z_TYPE_P(parent) <= IS_NULL) {
            return false;
        }
        if (const auto *value = php::detail::probeDim(parent, key)) {
            return typephp_detail::testField(value, op);
        }
        auto owner = php::copyValue(*parent);
        return op == php::PROP_ISSET ? typephp_isset_dim(owner, key) : !typephp_empty_dim(owner, key);
    }, std::forward<Args>(args)...);
}

template <typename Key, typename Fallback>
static zend_always_inline bool typephp_fetch_property_index(php::Variant &result, const php::Variant &receiver,
        zend_class_entry *expected, uint32_t offset, const Key &key, Fallback fallback) {
    const auto *value = php::detail::probePropertyIndex(receiver, expected, offset, key);
    if (value && Z_TYPE_P(value) == IS_LONG && Z_TYPE_P(result.ptr()) <= IS_DOUBLE) {
        ZVAL_LONG(result.ptr(), Z_LVAL_P(value));
        return true;
    }
    return value ? typephp_detail::fetchField(result, value) : fallback();
}

template <typename Key, typename... Args>
static zend_always_inline bool typephp_fetch_nested_dim(php::Variant &result, const Key &key, Args &&...args) {
    return typephp_detail::consumeValue<BP_VAR_IS>([&](const zval *parent) {
        if (Z_TYPE_P(parent) <= IS_NULL) {
            return false;
        }
        if (const auto *value = php::detail::probeDim(parent, key)) {
            return typephp_detail::fetchField(result, value);
        }
        return typephp_fetch_dim(result, php::copyValue(*parent), key);
    }, std::forward<Args>(args)...);
}

static inline bool typephp_fetch_property(php::Variant &target, const php::Variant &receiver, const php::String &name,
                                          zend_class_entry *scope, php::PropertyCacheSlot &cache) {
    return typephp_detail::probeProperty<BP_VAR_IS>(receiver, name, scope, cache, [&](const zval *value) {
        if (Z_TYPE_P(value) <= IS_NULL) {
            target = nullptr;
            return false;
        }
        target = php::Variant(value);
        return true;
    });
}

// Only literal defaults can be passed eagerly. A value result must own
// the selected slot before an assignment or append can invalidate it.
template <typename Result = php::Variant, typename Fallback, typename... Args>
static zend_always_inline Result typephp_field_or(const Fallback &fallback, Args &&...args) {
    return typephp_detail::consumeValue<BP_VAR_IS>([&](const zval *value) -> Result {
        if (Z_TYPE_P(value) <= IS_NULL) {
            return Result(fallback);
        }
        if constexpr (std::is_same_v<Result, php::Variant>) {
            return php::copyValue(*value);
        } else {
            return typephp_detail::castFieldValue<Result>(value);
        }
    }, std::forward<Args>(args)...);
}

static inline php::Int typephp_int_property_or(php::Int fallback, const php::Variant &receiver, const php::String &name,
                                              zend_class_entry *scope, php::PropertyCacheSlot &cache) {
    return typephp_detail::probeProperty<BP_VAR_IS>(receiver, name, scope, cache, [fallback](const zval *value) -> php::Int {
        if (Z_TYPE_P(value) == IS_LONG) {
            return Z_LVAL_P(value);
        }
        return Z_TYPE_P(value) <= IS_NULL ? fallback : php::Variant(value).toInt();
    });
}

/**
 * Read a statically named property through its normal object handler while
 * supplying one request-local cache entry dedicated to this read site.
 */
PHPX_API php::Variant typephp_read_property_cached(const php::Variant &object,
                                                   const php::String &member,
                                                   php::AttrMode mode,
                                                   php::PropertyCacheSlot &cache);

/**
 * Directly invoke a statically proven TypePHP __get() implementation only
 * while the runtime object remains the exact simple object anticipated by the
 * compiler. Every dynamic or custom-handler case falls back to Zend.
 */
template <typename Getter>
static inline php::Variant typephp_read_magic_property_direct(
    const php::Variant &object,
    const php::String &member,
    zend_class_entry *expected_class,
    php::PropertyCacheSlot &cache,
    Getter &&getter) {
    if (EXPECTED(object.isObject())) {
        zend_object *zobj = object.object();
        const zend_object_handlers *standard_handlers = zend_get_std_object_handlers();
        if (EXPECTED(zobj->ce == expected_class)
            && EXPECTED(zobj->handlers->read_property == standard_handlers->read_property)
            && EXPECTED(!zend_lazy_object_must_init(zobj))
            && EXPECTED(zend_hash_find(&zobj->ce->properties_info, member.str()) == nullptr)
            && EXPECTED(zobj->properties == nullptr || zend_hash_find(zobj->properties, member.str()) == nullptr)) {
            php::MagicPropertyGuard guard{zobj, member.str(), ZEND_GUARD_PROPERTY_GET};
            if (EXPECTED(guard.enter())) {
                return getter();
            }
        }
    }
    return typephp_read_property_cached(object, member, php::AttrMode::Get, cache);
}

// isset alone calls __isset without a subsequent __get. Keep Zend's guard
// active even when the compiled method calls back through the VM.
template <typename Isset>
static inline bool typephp_isset_magic_property_direct(const php::Variant &receiver, const php::String &member,
                                                       zend_class_entry *expected, zend_class_entry *scope,
                                                       php::PropertyCacheSlot &cache, Isset issetter) {
    if (EXPECTED(receiver.isObject())) {
        auto *object = receiver.object();
        if (object->ce == expected && object->handlers->has_property == zend_std_has_property
            && object->ce->__isset && !(object->ce->__isset->common.fn_flags & ZEND_ACC_DEPRECATED)
            && !zend_lazy_object_must_init(object)
            && !zend_hash_exists(&expected->properties_info, member.str())
            && (!object->properties || !zend_hash_exists(object->properties, member.str()))) {
            php::MagicPropertyGuard guard{object, member.str(), ZEND_GUARD_PROPERTY_ISSET};
            if (guard.enter()) {
                php::Object owner(object);
                return issetter(owner, member);
            }
        }
    }
    return typephp_has_property(receiver, member, scope, cache, php::PROP_ISSET);
}

/** Guarded direct counterpart for a statically proven TypePHP __set(). */
template <typename Value, typename Setter>
static inline void typephp_write_magic_property_direct(
    const php::Variant &object,
    const php::String &member,
    const Value &value,
    zend_class_entry *scope,
    zend_class_entry *expected_class,
    php::PropertyCacheSlot &cache,
    Setter &&setter) {
    if (EXPECTED(object.isObject())) {
        zend_object *zobj = object.object();
        const zend_object_handlers *standard_handlers = zend_get_std_object_handlers();
        if (EXPECTED(zobj->ce == expected_class)
            && EXPECTED(zobj->handlers->write_property == standard_handlers->write_property)
            && EXPECTED(expected_class->__set && !(expected_class->__set->common.fn_flags & ZEND_ACC_DEPRECATED))
            && EXPECTED(!zend_lazy_object_must_init(zobj))
            && EXPECTED(zend_hash_find(&zobj->ce->properties_info, member.str()) == nullptr)
            && EXPECTED(zobj->properties == nullptr || zend_hash_find(zobj->properties, member.str()) == nullptr)) {
            php::MagicPropertyGuard guard{zobj, member.str(), ZEND_GUARD_PROPERTY_SET};
            if (EXPECTED(guard.enter())) {
                if constexpr (std::is_invocable_v<Setter>) {
                    setter();
                } else {
                    php::Object owner(zobj);
                    setter(owner, member, value);
                }
                return;
            }
        }
    }
    typephp_write_property_cached(object, member, value, scope, cache);
}

/**
 * Return a typed C++ reference into a static-property (or object-property) zval's
 * value slot, used by the AOT local-ref hoisting optimizer. If the slot was
 * turned into a PHP reference (IS_REFERENCE), alias the referenced value so the
 * hoisted local keeps pointing at the live storage.
 */
static inline php::Int &typephp_static_int_ref(zval *slot) {
    return Z_LVAL_P(Z_ISREF_P(slot) ? Z_REFVAL_P(slot) : slot);
}

static inline php::Float &typephp_static_float_ref(zval *slot) {
    return Z_DVAL_P(Z_ISREF_P(slot) ? Z_REFVAL_P(slot) : slot);
}
