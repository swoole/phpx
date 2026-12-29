/*
  +----------------------------------------------------------------------+
  | AOT Stdlib - Direct C++ wrappers for PHP array functions              |
  +----------------------------------------------------------------------+
  | Eliminates zend_call_function overhead by directly calling Zend APIs  |
  +----------------------------------------------------------------------+
*/

#pragma once

#include "phpx.h"

extern "C" {
#include "ext/standard/php_array.h"
}

#include <algorithm>
#include <cstddef>
#include <type_traits>

namespace php::fn {

// ========================
// Array existence / search
// ========================

Bool in_array(const Variant &needle, const Array &haystack, bool strict = false);

inline Bool array_key_exists(const Variant &key, const Array &array) {
    auto *value = key.unwrap_ptr();
    switch (Z_TYPE_P(value)) {
    case IS_LONG:
        return zend_hash_index_exists(array.array(), Z_LVAL_P(value));
    case IS_STRING:
        return zend_symtable_exists(array.array(), Z_STR_P(value));
    case IS_FALSE:
        return zend_hash_index_exists(array.array(), 0);
    case IS_TRUE:
        return zend_hash_index_exists(array.array(), 1);
    default:
        break;
    }

    // Diagnostics may invoke user handlers that replace either caller argument.
    // Retain value snapshots just as PHP's by-value function call does.
    Variant stable_key(key);
    Array stable_array(array.unwrap_ptr());
    value = stable_key.unwrap_ptr();
    switch (Z_TYPE_P(value)) {
    case IS_NULL:
#if PHP_VERSION_ID >= 80500
        zend_error(E_DEPRECATED,
                   "Using null as the key parameter for array_key_exists() is deprecated, use an empty string instead");
        throwErrorIfOccurred();
#endif
        return zend_hash_exists(stable_array.array(), ZSTR_EMPTY_ALLOC());
    case IS_DOUBLE: {
        zend_long index = zend_dval_to_lval_safe(Z_DVAL_P(value));
        throwErrorIfOccurred();
        return zend_hash_index_exists(stable_array.array(), index);
    }
    case IS_RESOURCE:
        zend_use_resource_as_offset(value);
        throwErrorIfOccurred();
        return zend_hash_index_exists(stable_array.array(), Z_RES_HANDLE_P(value));
    default:
        throwExceptionEx(zend_ce_type_error, 0, "array_key_exists(): Argument #1 ($key) must be a valid array offset type");
        return false;
    }
}

Variant array_search(const Variant &needle, const Array &haystack, bool strict = false);

// ========================
// Array key/value extraction
// ========================

Array array_keys(const Array &array);
Array array_keys_filter(const Array &array, const Variant &filter_value, bool strict = false);
Array array_values(const Array &array);
// Consumes an owned input, preserving filter/values reference-release boundaries.
PHPX_API Array filterValues(Array source);
PHPX_API Int countKeyTypes(Array source, uint32_t types);
PHPX_API Int countFilteredValues(zend_function *filter, Array source, bool explicit_null = false);
PHPX_API Int countTypeFilteredValues(zend_function *filter, Array source, uint32_t types, const String &callback);
PHPX_API Array filterTypeValues(Array source, uint32_t types, const String &callback);

// ========================
// Array first/last key
// ========================

Variant array_key_first(const Array &array);
Variant array_key_last(const Array &array);

// ========================
// Array merge operations
// ========================

namespace detail {
// Both operands have already been dereferenced and checked for IS_ARRAY.
PHPX_API Array mergeArrayPair(const zval *left, const zval *right);
PHPX_API Array mergeArrayFallback(FixedArgs args);

// Check bounded blocks without a data-dependent branch for every scalar.
// An unsafe value still exits after at most one block; no values are converted.
inline bool scalarPackedPrefix(const zend_array *array) {
    const zval *cursor = array->arPacked;
    const zval *end = cursor + array->nNumUsed;
    while (end - cursor >= 16) {
        unsigned char highest = 0;
        for (unsigned int lane = 0; lane < 16; ++lane) {
            highest = (std::max)(highest, Z_TYPE(cursor[lane]));
        }
        if (highest >= IS_ARRAY) { return false; }
        cursor += 16;
    }
    while (cursor != end) {
        if (Z_TYPE_P(cursor) >= IS_ARRAY) { return false; }
        ++cursor;
    }
    return true;
}

// Copy a value into a new array, retaining only shared references. The
// caller transfers this added reference directly into the destination.
static zend_always_inline zval *copyArrayEntry(zval *entry) {
    if (UNEXPECTED(Z_ISREF_P(entry) && Z_REFCOUNT_P(entry) == 1)) {
        entry = Z_REFVAL_P(entry);
    }
    Z_TRY_ADDREF_P(entry);
    return entry;
}
} // namespace detail

PHPX_API Array arrayMergeAssign(Array &target, const Array &source);
Array array_merge();
Array array_merge(const Array &array);
Array array_merge(const Array &array, const Array &other);

template <typename... Rest>
inline Array array_merge(const Array &array, const Array &other, const Rest &...arrays) {
    static_assert((std::is_same_v<Array, std::decay_t<Rest>> && ...), "array_merge only accepts Array arguments");
    // The two-array overload's empty-input shortcut must not apply to a larger call.
    const uint64_t size = static_cast<uint64_t>(array.count()) + other.count() + (arrays.count() + ... + 0ULL);
    if (UNEXPECTED(size >= HT_MAX_SIZE)) {
        return detail::mergeArrayFallback(VarList{array, other, arrays...});
    }
    auto result = Array::adoptArray(zend_new_array(static_cast<uint32_t>(size)));
    php_array_merge(result.array(), array.array());
    php_array_merge(result.array(), other.array());
    (php_array_merge(result.array(), arrays.array()), ...);
    return result;
}

// ========================
// Array counting
// ========================

Int count(const Variant &value, Int mode = 0);

// ========================
// Array type checks
// ========================

inline Bool array_is_list(const Array &array) {
    return zend_array_is_list(Z_ARRVAL_P(array.unwrap_ptr()));
}

// ========================
// Array in-place mutation
// ========================

inline Bool shuffle(Array &input) {
    auto *slot = input.unwrap_ptr();
    SEPARATE_ARRAY(slot);
    php_array_data_shuffle(php_random_default_engine(), slot);
    throwErrorIfOccurred();
    return true;
}

// The complete argument list can be forwarded to Zend without reevaluation.
PHPX_API Int array_unshift(zend_function *fn, FixedArgs args);
PHPX_API Array array_splice(zend_function *fn, FixedArgs args);

namespace detail {
// The caller has separated the array. Packed shifts require a dense table
// without live iterators.
PHPX_API Variant takeArrayValue(zend_array *table, bool front);
Int array_push_impl(Variant &arg, const Variant *values, std::size_t value_count);
}  // namespace detail

inline Int array_push(Variant &arg) {
    return detail::array_push_impl(arg, nullptr, 0);
}

template <typename First, typename... Rest>
inline Int array_push(Variant &arg, const First &first, const Rest &...rest) {
    Variant values[] = {Variant(first), Variant(rest)...};
    return detail::array_push_impl(arg, values, sizeof...(Rest) + 1);
}

// ========================
// Array construction
// ========================

Array array_fill(Int start_index, Int count, const Variant &value);

}  // namespace php::fn
