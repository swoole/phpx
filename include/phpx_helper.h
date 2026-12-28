/*
  +----------------------------------------------------------------------+
  | PHP-X                                                                |
  +----------------------------------------------------------------------+
  | This source file is subject to version 2.0 of the Apache license,    |
  | that is bundled with this package in the file LICENSE, and is        |
  | available through the world-wide-web at the following url:           |
  | http://www.apache.org/licenses/LICENSE-2.0.html                      |
  | If you did not receive a copy of the Apache2.0 license and are unable|
  | to obtain it through the world-wide-web, please send a note to       |
  | license@swoole.com so we can mail you a copy immediately.            |
  +----------------------------------------------------------------------+
  | Author: Tianfeng Han  <rango@swoole.com>                             |
  +----------------------------------------------------------------------+
*/

#pragma once

#include "phpx.h"
#include "phpx_fake_scope_guard.h"
#include "phpx_scope_guard.h"
#include "phpx_operator.h"

extern "C" {
#ifndef PHPX_NANO
#include <main/php_streams.h>
#endif
}

#include <array>
#ifdef ZTS
#include <atomic>
#endif
#include <type_traits>

namespace php {

namespace detail {
// Pair these calls in MINIT and MSHUTDOWN. No symbol is resolved at startup.
PHPX_API void registerBuiltinCache(int moduleType) noexcept;
PHPX_API void unregisterBuiltinCache(int moduleType) noexcept;

// Compile-time reflection describes the build host. A disabled function
// can have a user definition under the same name in the running request.
static inline bool isPersistentFunction(const zend_function *fn) {
    constexpr uint32_t excluded = ZEND_ACC_CALL_VIA_TRAMPOLINE | ZEND_ACC_NEVER_CACHE | ZEND_ACC_CLOSURE;
    return fn && fn->type == ZEND_INTERNAL_FUNCTION && !(fn->common.fn_flags & excluded) &&
           fn->internal_function.module && fn->internal_function.module->type == MODULE_PERSISTENT &&
           (!fn->common.scope || fn->common.scope->type == ZEND_INTERNAL_CLASS);
}
}  // namespace detail

/**
 * One module-lifetime cache slot for a symbol resolved after PHP startup.
 * ZTS publishes the value atomically; NTS deliberately remains a plain value.
 */
#ifdef ZTS
template <typename T>
using PersistentCacheSlot = std::atomic<T>;
#else
template <typename T>
using PersistentCacheSlot = T;
#endif

template <typename T, typename Resolver>
static inline T getPersistentCache(PersistentCacheSlot<T> &slot, Resolver &&resolver) {
#ifdef ZTS
    T value = slot.load(std::memory_order_acquire);
#else
    T value = slot;
#endif
    if (EXPECTED(value != T{})) {
        return value;
    }
    T resolved = resolver();
    if constexpr (std::is_same_v<T, zend_function *>) {
        if (!detail::isPersistentFunction(resolved)) {
            return resolved;
        }
    }
#ifdef ZTS
    if (!slot.compare_exchange_strong(value, resolved, std::memory_order_release, std::memory_order_acquire)) {
        return value;
    }
#else
    slot = resolved;
#endif
    return resolved;
}

template <typename T>
static inline void resetPersistentCache(PersistentCacheSlot<T> &slot) {
#ifdef ZTS
    slot.store(T{}, std::memory_order_relaxed);
#else
    slot = T{};
#endif
}

// Capture a borrowed Zend slot directly, resolving references and indirect
// buckets exactly as copyValue(const Variant &) does.
static zend_always_inline Variant copyValue(const zval &source) {
    return Variant(&source, Ctor::Copy);
}

/**
 * Slow paths for declared parameter and return-type boundary failures.
 *
 * Keep message construction outside generated wrappers so the common path
 * contains only the inlined zval type test and an unlikely branch.
 */
PHPX_API ZEND_COLD zend_never_inline void throwArgumentTypeError(const Variant &value,
                                                                 const String &callable_name,
                                                                 zend_long argument_number,
                                                                 const String &parameter_name,
                                                                 const String &expected_type);
PHPX_API ZEND_COLD zend_never_inline void throwReturnTypeError(const Variant &value,
                                                               const String &callable_name,
                                                               const String &expected_type,
                                                               bool use_returned_word);

namespace detail {
// The strings are borrowed for one full expression. Digits live in the
// argument itself, so no intermediate zend_string or pointer list is needed.
struct ConcatPart {
    const char *bytes;
    size_t length;
    char digits[MAX_LENGTH_OF_LONG + 1];

  protected:
    ConcatPart() : bytes(nullptr), length(SIZE_MAX) {}

    void setInteger(Int value) {
        auto *end = digits + sizeof(digits) - 1;
        length = static_cast<size_t>(end - zend_print_long_to_buf(end, value));
    }

  public:
    ConcatPart(const char *data, size_t size) : bytes(data), length(size) {}
    ConcatPart(const zend_string *value) : bytes(ZSTR_VAL(value)), length(ZSTR_LEN(value)) {}
    ConcatPart(const String *value) : bytes(value->data()), length(value->length()) {}
    template <typename T, enable_if_integral_non_bool<T> = 0>
    ConcatPart(T value) : bytes(nullptr) {
        setInteger(static_cast<Int>(value));
    }

    const char *data() const { return bytes ? bytes : digits + sizeof(digits) - 1 - length; }
};

// Only borrow or format values that cannot invoke user code. Other types
// keep the SIZE_MAX sentinel until the caller takes the original path.
struct LocalConcatPart : ConcatPart {
    using ConcatPart::ConcatPart;
    LocalConcatPart(const Variant *value) {
        const auto *slot = value->unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(slot) == IS_STRING)) {
            bytes = Z_STRVAL_P(slot);
            length = Z_STRLEN_P(slot);
        } else if (Z_TYPE_P(slot) == IS_LONG) {
            setInteger(Z_LVAL_P(slot));
        } else if (Z_TYPE_P(slot) == IS_TRUE) {
            bytes = "1";
            length = 1;
        } else if (Z_TYPE_P(slot) == IS_FALSE || Z_TYPE_P(slot) == IS_NULL) {
            bytes = "";
            length = 0;
        }
    }
};
} // namespace detail

// All operands are pure local reads. A failed guard leaves the target
// untouched so the caller can evaluate PHP's original concatenation.
static zend_always_inline bool tryAppendParts(Variant &target, std::initializer_list<detail::LocalConcatPart> parts) {
    if (UNEXPECTED(Z_TYPE_P(target.ptr()) != IS_STRING)) {
        return false;
    }
    auto *out = Z_STR_P(target.ptr());
    if (UNEXPECTED((GC_FLAGS(out) & IS_STR_PERSISTENT) && !ZSTR_IS_INTERNED(out))) {
        return false;
    }
    const size_t prefix = ZSTR_LEN(out);
    size_t size = prefix;
    for (const auto &part : parts) {
        // extend may relocate out, invalidating a self-append operand.
        if (UNEXPECTED(part.length > ZSTR_MAX_LEN - size || (part.length && part.bytes == ZSTR_VAL(out)))) {
            return false;
        }
        size += part.length;
    }
    if (size == prefix) {
        return true;
    }
    out = zend_string_extend(out, size, false);
    ZVAL_STR(target.ptr(), out);
    auto *position = ZSTR_VAL(out) + prefix;
    for (const auto &part : parts) {
        if (!part.length) {
            continue;
        }
        memcpy(position, part.data(), part.length);
        position += part.length;
    }
    *position = '\0';
    return true;
}

namespace detail {
template <typename Part, typename Fallback>
static inline String joinParts(std::initializer_list<Part> parts, Fallback fallback) {
    size_t total = 0;
    for (const auto &part : parts) {
        if (UNEXPECTED(part.length > ZSTR_MAX_LEN - total)) {
            return fallback();
        }
        total += part.length;
    }
    throwErrorIfOccurred();
    auto *result = zend_string_alloc(total, false);
    char *position = ZSTR_VAL(result);
    for (const auto &part : parts) {
        memcpy(position, part.data(), part.length);
        position += part.length;
    }
    *position = '\0';
    return String(result, Ctor::Move);
}
} // namespace detail

static inline String concatParts(std::initializer_list<detail::ConcatPart> parts) {
    return detail::joinParts(parts, []() -> String {
        throwError("String size overflow");
        return {};
    });
}

template <typename Fallback>
static inline String concatLocalParts(std::initializer_list<detail::LocalConcatPart> parts, Fallback fallback) {
    return detail::joinParts(parts, fallback);
}

// Literal edges survive arbitrary callbacks during the one conversion.
// Deduct only the final terminator. Embedded NUL bytes belong to the string.
template <size_t N, size_t M>
static inline String concatAffixes(const char (&prefix)[N], const Variant &value, const char (&suffix)[M]) {
    constexpr size_t edges = (N - 1) + (M - 1);
    static_assert(edges <= ZSTR_MAX_LEN);
    auto join = [&](const char *data, size_t length) -> String {
        if (UNEXPECTED(length > ZSTR_MAX_LEN - edges)) {
            throwError("String size overflow");
            return {};
        }
        auto *result = zend_string_alloc(edges + length, false);
        auto *out = ZSTR_VAL(result);
        memcpy(out, prefix, N - 1);
        memcpy(out + (N - 1), data, length);
        memcpy(out + (N - 1) + length, suffix, M - 1);
        out[edges + length] = '\0';
        return String(result, Ctor::Move);
    };
    throwErrorIfOccurred();
    const detail::LocalConcatPart part(&value);
    if (EXPECTED(part.length != SIZE_MAX)) {
        return join(part.data(), part.length);
    }
    const auto text = copyValue(value).toString();
    return join(text.data(), text.length());
}

// Both inputs are evaluated String values. Reuse only an exclusive buffer
// of exactly the required size, so the terminator stays in place.
static inline void assignConcat(String &target, const String &left, const String &right) {
    if (UNEXPECTED(Z_TYPE_P(target.ptr()) != IS_STRING || Z_TYPE_P(left.const_ptr()) != IS_STRING ||
                   Z_TYPE_P(right.const_ptr()) != IS_STRING)) {
        target = concat(left, right);
        return;
    }
    zend_string *a = Z_STR_P(left.const_ptr());
    zend_string *b = Z_STR_P(right.const_ptr());
    const size_t first = ZSTR_LEN(a);
    const size_t second = ZSTR_LEN(b);
    if (UNEXPECTED(!first || !second || first > ZSTR_MAX_LEN - second)) {
        target = concat(left, right);
        return;
    }

    throwErrorIfOccurred();
    zend_string *out = Z_STR_P(target.ptr());
    const auto flags = ZSTR_GET_COPYABLE_CONCAT_PROPERTIES_BOTH(a, b);
    if (ZSTR_LEN(out) == first + second && out != a && out != b &&
        !(GC_FLAGS(out) & (IS_STR_INTERNED | IS_STR_PERSISTENT)) && GC_REFCOUNT(out) == 1) {
        zend_string_forget_hash_val(out);
        memcpy(ZSTR_VAL(out), ZSTR_VAL(a), first);
        memcpy(ZSTR_VAL(out) + first, ZSTR_VAL(b), second);
        GC_ADD_FLAGS(out, flags);
        return;
    }
    // The old target may own either operand. Finish both reads before release.
    zend_string *result = zend_string_concat2(ZSTR_VAL(a), first, ZSTR_VAL(b), second);
    GC_ADD_FLAGS(result, flags);
    ZVAL_NEW_STR(target.ptr(), result);
    zend_string_release(out);
}

static inline bool same(Int a, Int b) {
    return a == b;
}

static inline bool same(Float a, Float b) {
    return a == b;
}

static inline bool same(Bool a, Bool b) {
    return a == b;
}

static inline bool same(Float a, Int b) {
    return same(a, static_cast<Float>(b));
}

static inline bool same(Int a, Float b) {
    return same(static_cast<Float>(a), b);
}

// Literal identity checks keep exact PHP types without boxing the RHS.
static inline bool sameInteger(const Variant &value, Int expected) {
    const zval *actual = value.unwrap_ptr();
    return Z_TYPE_P(actual) == IS_LONG && Z_LVAL_P(actual) == expected;
}

static inline bool sameString(const Variant &value, const String &expected) {
    const zval *actual = value.unwrap_ptr();
    return Z_TYPE_P(actual) == IS_STRING && zend_string_equals(Z_STR_P(actual), expected.str());
}

static inline bool sameString(const String &value, const String &expected) {
    return zend_string_equals(value.str(), expected.str());
}

static inline bool equals(Int a, Int b) {
    return a == b;
}

static inline bool equals(Float a, Float b) {
    return a == b;
}

static inline bool equals(Float a, Int b) {
    return equals(a, static_cast<Float>(b));
}

static inline bool equals(Int a, Float b) {
    return equals(static_cast<Float>(a), b);
}

static inline bool equals(Bool a, Bool b) {
    return a == b;
}

static inline bool equals(Bool a, Int b) {
    return a == (b != 0);
}

static inline bool equals(Int a, Bool b) {
    return (a != 0) == b;
}

static inline bool equals(Bool a, Float b) {
    return a == (b != 0.0);
}

static inline bool equals(Float a, Bool b) {
    return (a != 0.0) == b;
}

template <typename T, enable_if_integral_non_bool<T> = 0>
static inline Int toInt(T v) {
    return static_cast<Int>(v);
}

static inline Int toInt(Float v) {
    // A direct C++ floating-to-integer conversion is undefined when the value
    // is NaN, infinite, or outside the signed range. Zend implements PHP's
    // defined modulo conversion for those cases without invoking C++ UB.
    return zend_dval_to_lval(v);
}

static inline Int toInt(Bool v) {
    return static_cast<Int>(v);
}

static inline Int toInt(const char *v) {
    return Variant(v).toInt();
}

static inline Int toInt(const std::string &v) {
    return Variant(v).toInt();
}

static inline Int toInt(const Variant &v) {
    return v.toInt();
}

static inline Int toInt(zval *zv) {
    const Int result = zval_get_long(zv);
    throwErrorIfOccurred();
    return result;
}

static inline Float toFloat(Int v) {
    return static_cast<Float>(v);
}

static inline Float toFloat(Float v) {
    return v;
}

static inline Float toFloat(Bool v) {
    return static_cast<Float>(v);
}

static inline Float toFloat(const char *v) {
    return Variant(v).toFloat();
}

static inline Float toFloat(const std::string &v) {
    return Variant(v).toFloat();
}

static inline Float toFloat(const Variant &v) {
    return v.toFloat();
}

static inline Float toFloat(zval *zv) {
    const Float result = zval_get_double(zv);
    throwErrorIfOccurred();
    return result;
}

static inline bool toBool(bool v) {
    return v;
}

template <typename T, enable_if_integral_non_bool<T> = 0>
static inline bool toBool(T v) {
    return v != 0;
}

template <typename T, enable_if_floating_point<T> = 0>
static inline bool toBool(T v) {
    return v != 0.0;
}

static inline bool toBool(const Variant &v) {
    return v.toBool();
}

static inline bool toBool(zval *zv) {
    return zend_is_true(zv);
}

// Keep float and bool on their existing conversions; native integers can
// use Zend's formatter without constructing a temporary Variant.
template <typename T, enable_if_integral_non_bool<T> = 0>
static inline String toString(T value) {
    String result(value);
    if (UNEXPECTED(EG(exception) != nullptr)) {
        throwErrorIfOccurred();
    }
    return result;
}

static inline String toString(const Variant &v) {
    const auto *value = v.const_ptr();
    if (EXPECTED(Z_TYPE_P(value) == IS_STRING && !EG(exception))) {
        return String(Z_STR_P(value));
    }
    return v.toString();
}

#ifndef PHPX_NANO
static inline Variant toStream(const Variant &v) {
    php_stream *stream = nullptr;
    if (EXPECTED(v.isResource())) {
        php_stream_from_zval_no_verify(stream, NO_CONST_V(v));
    }
    if (UNEXPECTED(stream == nullptr)) {
        php::throwException(zend_ce_type_error, "Invalid stream resource");
        return php::null;
    }
    return v;
}
#endif

static inline void throwExactTypeError(const Variant &v, const char *expected, const char *property = nullptr) {
    if (property) {
        throwExceptionEx(
            zend_ce_type_error, 0, "Cannot assign %s to property %s of type %s", v.typeStr(), property, expected);
    } else {
        throwExceptionEx(zend_ce_type_error, 0, "Expected value of type %s, %s given", expected, v.typeStr());
    }
}

static inline Int toIntExact(const Variant &v, const char *property = nullptr) {
    const zval *zv = v.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_LONG)) {
        throwExactTypeError(v, "int", property);
        return 0;
    }
    return Z_LVAL_P(zv);
}

static inline Float toFloatExact(const Variant &v, const char *property = nullptr) {
    const zval *zv = v.unwrap_ptr();
    if (Z_TYPE_P(zv) == IS_DOUBLE) {
        return Z_DVAL_P(zv);
    }
    if (Z_TYPE_P(zv) == IS_LONG) {
        return static_cast<Float>(Z_LVAL_P(zv));
    }
    throwExactTypeError(v, "float", property);
    return 0;
}

static inline Bool toBoolExact(const Variant &v, const char *property = nullptr) {
    const zval *zv = v.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_TRUE && Z_TYPE_P(zv) != IS_FALSE)) {
        throwExactTypeError(v, "bool", property);
        return false;
    }
    return Z_TYPE_P(zv) == IS_TRUE;
}

static inline String toStringExact(const Variant &v, const char *property = nullptr) {
    const zval *zv = v.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_STRING)) {
        throwExactTypeError(v, "string", property);
        return {};
    }
    return String(Z_STR_P(zv));
}

/**
 * Native-type fast paths for ArgExact and Exact functions.
 *
 * Constrained templates ensure only the exact native type matches.
 * Standard conversions (int→bool, double→int, etc.) do NOT match,
 * so they fall through to the strict Variant overload and raise TypeError.
 *
 * callable_name / parameter_name use const String & to mirror the
 * Variant overloads — generated AOT code that passes String objects
 * can still hit the fast path.
 */
template <typename T, std::enable_if_t<std::is_same_v<T, Int>, int> = 0>
static inline Int toIntArgExact(T v,
                                const String &callable_name,
                                zend_long argument_number,
                                const String &parameter_name) {
    return v;
}

template <typename T, std::enable_if_t<std::is_same_v<T, Float>, int> = 0>
static inline Float toFloatArgExact(T v,
                                    const String &callable_name,
                                    zend_long argument_number,
                                    const String &parameter_name) {
    return v;
}

template <typename T, std::enable_if_t<std::is_same_v<T, Bool>, int> = 0>
static inline Bool toBoolArgExact(T v,
                                  const String &callable_name,
                                  zend_long argument_number,
                                  const String &parameter_name) {
    return v;
}

template <typename T, std::enable_if_t<std::is_same_v<T, String>, int> = 0>
static inline String toStringArgExact(T v,
                                      const String &callable_name,
                                      zend_long argument_number,
                                      const String &parameter_name) {
    return v;
}

/**
 * Native-type fast paths for Exact functions (property access).
 */
template <typename T, std::enable_if_t<std::is_same_v<T, Int>, int> = 0>
static inline Int toIntExact(T v, const char *property = nullptr) {
    return v;
}

template <typename T, std::enable_if_t<std::is_same_v<T, Float>, int> = 0>
static inline Float toFloatExact(T v, const char *property = nullptr) {
    return v;
}

template <typename T, std::enable_if_t<std::is_same_v<T, Bool>, int> = 0>
static inline Bool toBoolExact(T v, const char *property = nullptr) {
    return v;
}

template <typename T, std::enable_if_t<std::is_same_v<T, String>, int> = 0>
static inline String toStringExact(T v, const char *property = nullptr) {
    return v;
}

/**
 * Strict scalar conversions at a native call boundary.
 *
 * These helpers keep the zval type check and successful conversion inline,
 * while delegating the unlikely error path to throwArgumentTypeError().
 * The argument expression is evaluated once before entering the helper.
 */
static inline Int toIntArgExact(const Variant &v,
                                const String &callable_name,
                                zend_long argument_number,
                                const String &parameter_name) {
    const zval *zv = v.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_LONG)) {
        throwArgumentTypeError(v, callable_name, argument_number, parameter_name, String("int"));
        return 0;
    }
    return Z_LVAL_P(zv);
}

static inline Float toFloatArgExact(const Variant &v,
                                    const String &callable_name,
                                    zend_long argument_number,
                                    const String &parameter_name) {
    const zval *zv = v.unwrap_ptr();
    if (Z_TYPE_P(zv) == IS_DOUBLE) {
        return Z_DVAL_P(zv);
    }
    if (Z_TYPE_P(zv) == IS_LONG) {
        return static_cast<Float>(Z_LVAL_P(zv));
    }
    throwArgumentTypeError(v, callable_name, argument_number, parameter_name, String("float"));
    return 0;
}

static inline Bool toBoolArgExact(const Variant &v,
                                  const String &callable_name,
                                  zend_long argument_number,
                                  const String &parameter_name) {
    const zval *zv = v.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_TRUE && Z_TYPE_P(zv) != IS_FALSE)) {
        throwArgumentTypeError(v, callable_name, argument_number, parameter_name, String("bool"));
        return false;
    }
    return Z_TYPE_P(zv) == IS_TRUE;
}

static inline String toStringArgExact(const Variant &v,
                                      const String &callable_name,
                                      zend_long argument_number,
                                      const String &parameter_name) {
    const zval *zv = v.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_STRING)) {
        throwArgumentTypeError(v, callable_name, argument_number, parameter_name, String("string"));
        return {};
    }
    return String(Z_STR_P(zv));
}

static inline Array toArrayExact(const Variant &v, const char *property = nullptr) {
    const zval *zv = v.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_ARRAY)) {
        throwExactTypeError(v, "array", property);
        return {};
    }
    return Array(v);
}

static inline Object toObjectExact(const Variant &v, const char *property = nullptr) {
    const zval *zv = v.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_OBJECT)) {
        throwExactTypeError(v, "object", property);
        return {};
    }
    return Object(v);
}

static inline Object toObjectExact(const Variant &v, zend_class_entry *expected_ce, const char *property = nullptr) {
    const zval *zv = v.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_OBJECT || !instanceof_function(Z_OBJCE_P(zv), expected_ce))) {
        throwExactTypeError(v, ZSTR_VAL(expected_ce->name), property);
        return {};
    }
    return Object(v);
}

#ifndef PHPX_NANO
static inline Variant toStreamExact(const Variant &v, const char *property = nullptr) {
    php_stream *stream = nullptr;
    if (EXPECTED(v.isResource())) {
        php_stream_from_zval_no_verify(stream, NO_CONST_V(v));
    }
    if (UNEXPECTED(stream == nullptr)) {
        throwExactTypeError(v, "stream", property);
        return php::null;
    }
    return v;
}
#endif

template <typename T>
static inline Variant toBoxExact(const Variant &v, const char *property = nullptr, const char *expected = "Box") {
    static_assert(std::is_base_of_v<Box, T>, "T must derive from php::Box");
    const zval *zv = v.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_RESOURCE)) {
        throwExactTypeError(v, expected, property);
        return php::null;
    }
    zend_resource *resource = Z_RES_P(zv);
    if (UNEXPECTED(resource->type != getBoxResourceId() ||
                   dynamic_cast<T *>(static_cast<Box *>(resource->ptr)) == nullptr)) {
        throwExactTypeError(v, expected, property);
        return php::null;
    }
    return v;
}

static inline Reference toReferenceExact(const Variant &v, const char *property = nullptr) {
    const zval *zv = v.direct_ptr();
    if (UNEXPECTED(Z_TYPE_P(zv) != IS_REFERENCE)) {
        throwExactTypeError(v, "reference", property);
        return {};
    }
    return {zv, Ctor::CopyRef};
}

static inline Int print(const Variant &v) {
    echo(v);
    return 1;
}

static inline void echo(int val) {
    echo((Int) val);
}

static inline Int len(const Variant &v) {
    return v.length();
}

static inline Bool empty(Int v) {
    return v == 0;
}

static inline Bool empty(Float v) {
    return v == 0;
}

static inline Bool empty(Bool v) {
    return !v;
}

static inline Bool empty(const Variant &v) {
    return !v.toBool();
}

static inline bool exists(Int v) {
    return true;
}

static inline bool exists(Float v) {
    return true;
}

static inline bool exists(Bool v) {
    return true;
}

template <typename T>
static inline bool notEmpty(T v) {
    return !empty(v);
}

static inline bool notEmpty(const Variant &v, const OperationChain &list) {
    return !empty(v, list);
}

static inline bool notEmpty(const Variant &v, const OperationChain &list, Variant &result) {
    return !empty(v, list, result);
}

static inline Bool exists(const Variant &v) {
    return !(v.isNull() || v.isUndef());
}

static inline void move(Int v, zval *retval) {
    ZVAL_LONG(retval, v);
}

static inline void move(Float v, zval *retval) {
    ZVAL_DOUBLE(retval, v);
}

static inline void move(Bool v, zval *retval) {
    ZVAL_BOOL(retval, v);
}

static inline void move(Variant &v, zval *retval) {
    v.moveTo(retval);
}

static inline bool instanceOf(const Variant &v, const String &cls) {
    if (!v.isObject()) {
        return false;
    }
    Object tmp(v);
    return tmp.instanceOf(cls);
}

static inline bool instanceOf(const Variant &v, zend_class_entry *ce) {
    const auto *slot = v.unwrap_ptr();
    return Z_TYPE_P(slot) == IS_OBJECT && ce && instanceof_function(Z_OBJCE_P(slot), ce);
}

static inline Object clone(const Variant &v) {
    if (!v.isObject()) {
        throwError("Attempt to clone on %s", v.typeStr());
        return {};
    }
    // Pin the checked receiver even when allocation runs the collector.
    auto *object = v.object();
    Object owner(object);
    if (EXPECTED(object->handlers->clone_obj == zend_objects_clone_obj && !object->ce->clone
                 && !(OBJ_EXTRA_FLAGS(object) & (IS_OBJ_LAZY_UNINITIALIZED | IS_OBJ_LAZY_PROXY)))) {
        Object result;
        if (auto *copy = zend_objects_clone_obj(object)) {
            ZVAL_OBJ(result.ptr(), copy);
        }
        throwErrorIfOccurred();
        return result;
    }
    return owner.clone();
}

static inline bool instanceOf(const Object &v, const String &cls) {
    return v.instanceOf(cls);
}

static inline Variant getCallArg(uint32_t i) {
    return {ZEND_CALL_ARG(EG(current_execute_data), i + 1), Ctor::CopyRef};
}

// Borrow only for immediate checked conversion to an owning/native value.
// Generated closures finish this conversion before entering any user code.
static inline Variant getCallArgView(uint32_t i) {
    auto *frame = EG(current_execute_data);
    if (UNEXPECTED(i >= ZEND_CALL_NUM_ARGS(frame))) {
        return {};
    }
    return {ZEND_CALL_ARG(frame, i + 1), Ctor::Indirect};
}

static inline Reference getCallArgByRef(uint32_t i) {
    return {ZEND_CALL_ARG(EG(current_execute_data), i + 1), Ctor::CopyRef};
}

static inline uint32_t getCallArgNum() {
    return ZEND_CALL_NUM_ARGS(EG(current_execute_data));
}

/**
 * Validate arguments at a generated Zend-to-C++ wrapper boundary.
 *
 * The declared count excludes the open-ended part of a variadic signature.
 * Zend owns the ArgumentCountError wording; throwErrorIfOccurred() then brings
 * the exception into the native C++ frame so its RAII objects unwind safely.
 */
static inline void checkCallArgCount(uint32_t required, uint32_t declared, bool variadic) {
    const uint32_t given = getCallArgNum();
    if (UNEXPECTED(given < required || (!variadic && given > declared))) {
        zend_wrong_parameters_count_error(required, variadic ? UINT32_MAX : declared);
        throwErrorIfOccurred();
    }
}

static inline zend_array *getCallExtraNamedArgs() {
    auto execute_data = EG(current_execute_data);
    if (UNEXPECTED(ZEND_CALL_INFO(execute_data) & ZEND_CALL_HAS_EXTRA_NAMED_PARAMS)) {
        return execute_data->extra_named_params;
    }
    return nullptr;
}

static inline Variant getCallArg(uint32_t i, const Variant &defaultValue) {
    if (i >= getCallArgNum() || Z_ISUNDEF_P(ZEND_CALL_ARG(EG(current_execute_data), i + 1))) {
        return defaultValue;
    } else {
        return getCallArg(i);
    }
}

static inline Reference getCallArgByRef(uint32_t i, const Reference &defaultValue) {
    if (i >= getCallArgNum() || Z_ISUNDEF_P(ZEND_CALL_ARG(EG(current_execute_data), i + 1))) {
        return defaultValue;
    } else {
        return getCallArgByRef(i);
    }
}
}  // namespace php
