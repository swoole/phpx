/*
  +----------------------------------------------------------------------+
  | AOT Stdlib - Direct C++ wrappers for PHP array functions              |
  +----------------------------------------------------------------------+
  | Implementation of complex array functions                             |
  +----------------------------------------------------------------------+
*/

#include "std/array.h"

#include <optional>

namespace php::fn {

static String count_method{ZEND_STRL("count"), true};

// ========================
// Internal comparison helpers
// ========================

namespace {

template <bool ReturnKey>
using SearchResult = std::conditional_t<ReturnKey, Variant, bool>;

// Keep the first matching key, including zero and the empty string. The
// membership specialization needs neither the key nor a boxed return value.
template <bool ReturnKey, typename Matches>
static zend_always_inline SearchResult<ReturnKey> findEntry(zend_array *table, Matches matches) {
    zval *entry;
    if constexpr (ReturnKey) {
        zend_ulong index;
        zend_string *key;
        ZEND_HASH_FOREACH_KEY_VAL(table, index, key, entry) {
            ZVAL_DEREF(entry);
            if (matches(entry)) {
                return key ? Variant(key) : Variant(static_cast<zend_long>(index));
            }
        } ZEND_HASH_FOREACH_END();
    } else {
        ZEND_HASH_FOREACH_VAL(table, entry) {
            ZVAL_DEREF(entry);
            if (matches(entry)) {
                return true;
            }
        } ZEND_HASH_FOREACH_END();
    }
    return false;
}

// User comparisons may replace both caller variables. Keep the original
// table alive without copying its entries or detaching referenced values.
struct SearchInputs {
    Variant needle;
    Array haystack;

    SearchInputs(const Variant &value, const Array &values) : needle(value), haystack(values.unwrap_ptr()) {}
};

template <bool ReturnKey, int Type, bool Strict>
static SearchResult<ReturnKey> scalarSearch(const Variant &needle, const Array &haystack) {
    auto *target = NO_CONST_V(needle);
    std::optional<SearchInputs> snapshot;
    return findEntry<ReturnKey>(haystack.array(), [&](zval *entry) {
        if (EXPECTED(Z_TYPE_P(entry) == Type)) {
            if constexpr (Type == IS_LONG) {
                return Z_LVAL_P(entry) == Z_LVAL_P(target);
            } else if constexpr (Strict) {
                return zend_string_equals(Z_STR_P(target), Z_STR_P(entry));
            } else {
                return zend_fast_equal_strings(Z_STR_P(target), Z_STR_P(entry));
            }
        }
        if constexpr (Strict) {
            return false;
        }
        // Int/string comparisons are side-effect free. Before delegating
        // other loose comparisons to Zend, pin the inputs once and keep
        // iterating the same table, even across a reentrant object cast.
        if (UNEXPECTED(Z_TYPE_P(entry) != IS_LONG && Z_TYPE_P(entry) != IS_STRING && !snapshot)) {
            snapshot.emplace(needle, haystack);
            target = snapshot->needle.unwrap_ptr();
        }
        const bool matches = zend_compare(target, entry) == 0;
        throwErrorIfOccurred();
        return matches;
    });
}

template <bool ReturnKey>
static SearchResult<ReturnKey> searchArray(const Variant &needle, const Array &haystack, bool strict) {
    const auto *value = needle.unwrap_ptr();
    if (Z_TYPE_P(value) == IS_LONG) {
        return strict ? scalarSearch<ReturnKey, IS_LONG, true>(needle, haystack)
                      : scalarSearch<ReturnKey, IS_LONG, false>(needle, haystack);
    }
    if (Z_TYPE_P(value) == IS_STRING) {
        return strict ? scalarSearch<ReturnKey, IS_STRING, true>(needle, haystack)
                      : scalarSearch<ReturnKey, IS_STRING, false>(needle, haystack);
    }

    SearchInputs snapshot(needle, haystack);
    auto *target = snapshot.needle.unwrap_ptr();
    return findEntry<ReturnKey>(snapshot.haystack.array(), [target, strict](zval *entry) {
        const bool matches = strict ? fast_is_identical_function(target, entry)
                                    : fast_equal_check_function(target, entry);
        throwErrorIfOccurred();
        return matches;
    });
}

}  // namespace

// ========================
// 1. in_array
// ========================

Bool in_array(const Variant &needle, const Array &haystack, bool strict) {
    const bool result = searchArray<false>(needle, haystack, strict);
    // Releasing the snapshots can run user destructors after the last comparison.
    throwErrorIfOccurred();
    return result;
}

// ========================
// 2. count
// ========================

Int count(const Variant &value, Int mode) {
    if (mode != PHP_COUNT_NORMAL && mode != PHP_COUNT_RECURSIVE) {
        throwException(zend_ce_value_error,
                       "count(): Argument #2 ($mode) must be either COUNT_NORMAL or COUNT_RECURSIVE");
        return 0;
    }
    if (value.isArray()) {
        if (mode == PHP_COUNT_RECURSIVE) {
            return php_count_recursive(value.array());
        }
        return static_cast<Int>(zend_hash_num_elements(value.array()));
    }
    if (value.isObject()) {
        zend_object *zobj = Z_OBJ_P(value.unwrap_ptr());
        if (zobj->handlers->count_elements) {
            zend_long cnt = 1;
            auto rc = zobj->handlers->count_elements(zobj, &cnt);
            throwErrorIfOccurred();
            if (SUCCESS == rc) {
                return static_cast<Int>(cnt);
            }
        }
        if (instanceof_function(zobj->ce, zend_ce_countable)) {
            return Object(value).call(count_method).toInt();
        }
    }
    throwException(zend_ce_type_error, "count(): Argument #1 ($value) must be of type Countable|array");
    return 0;
}

// ========================
// 3. array_keys (without filter)
// ========================

Array array_keys(const Array &array) {
    zend_array *arrval = array.array();
    zend_ulong elem_count = zend_hash_num_elements(arrval);

    if (elem_count == 0) {
        return Array();
    }

    Array result(static_cast<size_t>(elem_count));
    zend_hash_real_init_packed(result.array());

    if (HT_IS_PACKED(arrval) && HT_IS_WITHOUT_HOLES(arrval)) {
        ZEND_HASH_FILL_PACKED(result.array()) {
            for (zend_ulong i = 0; i < elem_count; i++) {
                ZEND_HASH_FILL_SET_LONG(static_cast<zend_long>(i));
                ZEND_HASH_FILL_NEXT();
            }
        }
        ZEND_HASH_FILL_END();
    } else {
        zend_ulong num_idx;
        zend_string *str_idx;
        ZEND_HASH_FILL_PACKED(result.array()) {
            ZEND_HASH_FOREACH_KEY(arrval, num_idx, str_idx) {
                if (str_idx) {
                    ZEND_HASH_FILL_SET_STR_COPY(str_idx);
                } else {
                    ZEND_HASH_FILL_SET_LONG(static_cast<zend_long>(num_idx));
                }
                ZEND_HASH_FILL_NEXT();
            }
            ZEND_HASH_FOREACH_END();
        }
        ZEND_HASH_FILL_END();
    }

    return result;
}

// ========================
// 3b. array_keys with filter_value
// ========================

static Array _array_keys_filter(const Array &array, const Variant &filter_value, bool strict) {
    Variant search_value(filter_value);
    Array values(array.unwrap_ptr());
    zend_array *arrval = values.array();
    zend_ulong elem_count = zend_hash_num_elements(arrval);

    if (elem_count == 0) {
        return Array();
    }

    Array result(static_cast<size_t>(elem_count));
    zval *entry;
    zend_ulong num_idx;
    zend_string *str_idx;

    if (strict) {
        ZEND_HASH_FOREACH_KEY_VAL(arrval, num_idx, str_idx, entry) {
            ZVAL_DEREF(entry);
            bool matches = fast_is_identical_function(NO_CONST_V(search_value), entry);
            throwErrorIfOccurred();
            if (matches) {
                if (str_idx) {
                    zval zv;
                    ZVAL_STR_COPY(&zv, str_idx);
                    zend_hash_next_index_insert_new(result.array(), &zv);
                } else {
                    zval zv;
                    ZVAL_LONG(&zv, static_cast<zend_long>(num_idx));
                    zend_hash_next_index_insert_new(result.array(), &zv);
                }
            }
        }
        ZEND_HASH_FOREACH_END();
    } else {
        ZEND_HASH_FOREACH_KEY_VAL(arrval, num_idx, str_idx, entry) {
            bool matches = fast_equal_check_function(NO_CONST_V(search_value), entry);
            throwErrorIfOccurred();
            if (matches) {
                if (str_idx) {
                    zval zv;
                    ZVAL_STR_COPY(&zv, str_idx);
                    zend_hash_next_index_insert_new(result.array(), &zv);
                } else {
                    zval zv;
                    ZVAL_LONG(&zv, static_cast<zend_long>(num_idx));
                    zend_hash_next_index_insert_new(result.array(), &zv);
                }
            }
        }
        ZEND_HASH_FOREACH_END();
    }

    return result;
}

Array array_keys_filter(const Array &array, const Variant &filter_value, bool strict) {
    Array result = _array_keys_filter(array, filter_value, strict);
    throwErrorIfOccurred();
    return result;
}

// ========================
// 4. array_values
// ========================

Array array_values(const Array &array) {
    zend_array *arrval = array.array();
    zend_long arrlen = static_cast<zend_long>(zend_hash_num_elements(arrval));

    if (!arrlen) {
        return Array::emptyValue();
    }

    // Return vector-like packed arrays as-is (already indexed 0..n-1)
    if (HT_IS_PACKED(arrval) && HT_IS_WITHOUT_HOLES(arrval) &&
        arrval->nNextFreeElement == static_cast<uint32_t>(arrlen)) {
        return Array(array);
    }

    // Convert to list (re-indexed) via zend internal API
    return Array::adoptArray(zend_array_to_list(arrval));
}

// ========================
// 5. array_merge
// ========================

Array array_merge() {
    return Array();
}

static bool array_merge_can_copy_first(zend_array *array) {
    zend_long length = static_cast<zend_long>(zend_hash_num_elements(array));
    return HT_IS_PACKED(array) && HT_IS_WITHOUT_HOLES(array) &&
           array->nNextFreeElement == static_cast<uint32_t>(length);
}

static bool array_merge_can_copy_empty_pair(zend_array *array) {
    if (HT_IS_PACKED(array)) {
        return HT_IS_WITHOUT_HOLES(array);
    }

    zend_string *string_key;
    ZEND_HASH_FOREACH_STR_KEY(array, string_key) {
        if (string_key == nullptr) {
            return false;
        }
    }
    ZEND_HASH_FOREACH_END();
    return true;
}

Array array_merge(const Array &array) {
    zend_array *arrval = array.array();
    if (array_merge_can_copy_first(arrval)) {
        return Array(array);
    }

    Array result;
    php_array_merge(result.array(), arrval);
    return result;
}

Array array_merge(const Array &array, const Array &other) {
    return detail::mergeArrayPair(array.unwrap_ptr(), other.unwrap_ptr());
}

Array detail::mergeArrayPair(const zval *left, const zval *right) {
    auto *first = Z_ARRVAL_P(left);
    auto *second = Z_ARRVAL_P(right);
    // The two-argument empty shortcut also preserves the next insertion index.
    if (!zend_hash_num_elements(first) && array_merge_can_copy_empty_pair(second)) {
        return Array(right);
    }
    if (!zend_hash_num_elements(second) && array_merge_can_copy_empty_pair(first)) {
        return Array(left);
    }

    const auto count = static_cast<uint64_t>(zend_hash_num_elements(first)) + zend_hash_num_elements(second);
    if (UNEXPECTED(count >= HT_MAX_SIZE)) {
        // The element limit and its diagnostic depend on the PHP version.
        return callArray(getFunction(String("array_merge")), VarList{Array(left), Array(right)});
    }

    // As in php_array_merge_wrapper, the first input has unique keys. Reserve
    // the total size once and only do collision checks for the second input.
    auto *dest = zend_new_array(static_cast<uint32_t>(count));
    zval *entry;
    if (HT_IS_PACKED(first)) {
        zend_hash_real_init_packed(dest);
        ZEND_HASH_FILL_PACKED(dest) {
            ZEND_HASH_PACKED_FOREACH_VAL(first, entry) {
                auto *copy = detail::copyArrayEntry(entry);
                ZEND_HASH_FILL_ADD(copy);
            } ZEND_HASH_FOREACH_END();
        } ZEND_HASH_FILL_END();
    } else {
        zend_hash_real_init_mixed(dest);
        zend_string *key;
        ZEND_HASH_MAP_FOREACH_STR_KEY_VAL(first, key, entry) {
            auto *copy = detail::copyArrayEntry(entry);
            if (key) {
                _zend_hash_append(dest, key, copy);
            } else {
                zend_hash_next_index_insert_new(dest, copy);
            }
        } ZEND_HASH_FOREACH_END();
    }
    php_array_merge(dest, second);
    return Array::adoptArray(dest);
}

// ========================
// 16. array_push (in-place)
// ========================

Int detail::array_push_impl(Variant &arg, const Variant *values, std::size_t value_count) {
    zval *zv = arg.unwrap_ptr();
    if (!zval_is_array(zv)) {
        php::throwException(zend_ce_type_error, "array_push(): Argument #1 ($array) must be of type array");
        return 0;
    }
    SEPARATE_ARRAY(zv);

    for (std::size_t i = 0; i < value_count; i++) {
        const Variant &val = values[i];
        zval *v = NO_CONST_V(val);
        Z_TRY_ADDREF_P(v);
        if (zend_hash_next_index_insert(Z_ARRVAL_P(zv), v) == nullptr) {
            Z_TRY_DELREF_P(v);
            php::throwException(zend_ce_error,
                                "Cannot add element to the array as the next element is already occupied");
            return static_cast<Int>(zend_hash_num_elements(Z_ARRVAL_P(zv)));
        }
    }

    return static_cast<Int>(zend_hash_num_elements(Z_ARRVAL_P(zv)));
}

// ========================
// 20. array_search
// ========================

Variant array_search(const Variant &needle, const Array &haystack, bool strict) {
    Variant result = searchArray<true>(needle, haystack, strict);
    throwErrorIfOccurred();
    return result;
}

// ========================
// array_key_first
// ========================

Variant array_key_first(const Array &array) {
    HashTable *ht = array.array();
    zend_ulong num_idx;
    zend_string *str_idx;

    ZEND_HASH_FOREACH_KEY(ht, num_idx, str_idx) {
        if (str_idx) {
            return Variant(String(str_idx));
        }
        return Variant(static_cast<Int>(num_idx));
    }
    ZEND_HASH_FOREACH_END();

    return Variant(nullptr);
}

// ========================
// array_key_last
// ========================

Variant array_key_last(const Array &array) {
    HashTable *ht = array.array();
    if (zend_hash_num_elements(ht) == 0) {
        return Variant(nullptr);
    }

    zend_ulong num_idx;
    zend_string *str_idx;

    ZEND_HASH_REVERSE_FOREACH_KEY(ht, num_idx, str_idx) {
        if (str_idx) {
            return Variant(str_idx, Ctor::Copy);
        }
        return Variant(static_cast<Int>(num_idx));
    }
    ZEND_HASH_FOREACH_END();

    return Variant(nullptr);
}

// ========================
// array_fill
// ========================

Array array_fill(Int start_index, Int count, const Variant &value) {
    if (count < 0) {
        php::throwException(zend_ce_value_error,
                            "array_fill(): Argument #2 ($count) must be greater than or equal to 0");
        return Array::emptyValue();
    }

    if (count == 0) {
        return Array::emptyValue();
    }

    // Match Zend's allocation limits before narrowing the requested capacity
    // to uint32_t or evaluating start_index + i in the fill loop.
    if (UNEXPECTED(count > INT_MAX)) {
        php::throwException(zend_ce_value_error, "array_fill(): Argument #2 ($count) is too large");
        return Array::emptyValue();
    }
    if (UNEXPECTED(start_index > ZEND_LONG_MAX - count + 1)) {
        php::throwError("Cannot add element to the array as the next element is already occupied");
        return Array::emptyValue();
    }

    zend_array *dest = zend_new_array(static_cast<uint32_t>(count));
    zval val_copy;

    if (start_index == 0) {
        zend_hash_real_init_packed(dest);
        // Capture the dereferenced value once. Each packed element owns one
        // reference, so retain them together instead of testing/updating it
        // again for every element. No conversion or user code runs in this loop.
        zval seed;
        ZVAL_COPY_VALUE(&seed, value.unwrap_ptr());
        if (Z_REFCOUNTED(seed)) {
            GC_ADDREF_EX(Z_COUNTED(seed), static_cast<uint32_t>(count));
        }
        ZEND_HASH_FILL_PACKED(dest) {
            for (Int i = 0; i < count; i++) {
                ZEND_HASH_FILL_ADD(&seed);
            }
        }
        ZEND_HASH_FILL_END();
    } else {
        for (Int i = 0; i < count; i++) {
            ZVAL_COPY(&val_copy, value.unwrap_ptr());
            zend_hash_index_update(dest, start_index + i, &val_copy);
        }
    }

    return Array::adoptArray(dest);
}

}  // namespace php::fn
