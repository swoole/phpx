/*
  +----------------------------------------------------------------------+
  | AOT Stdlib - Direct C++ wrappers for PHP array functions              |
  +----------------------------------------------------------------------+
  | Implementation of complex array functions                             |
  +----------------------------------------------------------------------+
*/

#include "std/array.h"

namespace php::fn {

static String count_method{ZEND_STRL("count"), true};

// ========================
// Internal comparison helpers
// ========================

/**
 * Search array for a value. Returns true/false or the key depending on behavior.
 * behavior: 0 = return bool (in_array), 1 = return key (array_search)
 */
static Variant _search_array(const Variant &needle, const Array &haystack, bool strict, int behavior) {
    // Loose comparisons can invoke user code that replaces the caller's inputs.
    Variant search_value(needle);
    Array values(haystack.unwrap_ptr());
    zend_array *ht = values.array();
    zval *entry;
    zend_ulong num_idx;
    zend_string *str_idx;

    if (strict) {
        ZEND_HASH_FOREACH_KEY_VAL(ht, num_idx, str_idx, entry) {
            ZVAL_DEREF(entry);
            bool matches = fast_is_identical_function(NO_CONST_V(search_value), entry);
            throwErrorIfOccurred();
            if (matches) {
                if (behavior == 0) {
                    return Variant(true);
                } else {
                    if (str_idx) {
                        return Variant(str_idx);
                    } else {
                        return Variant(static_cast<zend_long>(num_idx));
                    }
                }
            }
        }
        ZEND_HASH_FOREACH_END();
    } else {
        ZEND_HASH_FOREACH_KEY_VAL(ht, num_idx, str_idx, entry) {
            ZVAL_DEREF(entry);
            bool matches = fast_equal_check_function(NO_CONST_V(search_value), entry);
            throwErrorIfOccurred();
            if (matches) {
                if (behavior == 0) {
                    return Variant(true);
                } else {
                    if (str_idx) {
                        return Variant(str_idx);
                    } else {
                        return Variant(static_cast<zend_long>(num_idx));
                    }
                }
            }
        }
        ZEND_HASH_FOREACH_END();
    }

    return Variant(false);
}

// ========================
// 1. in_array
// ========================

Bool in_array(const Variant &needle, const Array &haystack, bool strict) {
    Variant result = _search_array(needle, haystack, strict, 0);
    // Releasing the snapshots can run user destructors after the last comparison.
    throwErrorIfOccurred();
    return result.toBool();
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
        return Array();
    }

    // Return vector-like packed arrays as-is (already indexed 0..n-1)
    if (HT_IS_PACKED(arrval) && HT_IS_WITHOUT_HOLES(arrval) &&
        arrval->nNextFreeElement == static_cast<uint32_t>(arrlen)) {
        return Array(array);
    }

    // Convert to list (re-indexed) via zend internal API
    zend_array *new_ht = zend_array_to_list(arrval);
    Array result;
    zval_ptr_dtor(result.ptr());
    ZVAL_ARR(result.ptr(), new_ht);  // take ownership of new_ht
    return result;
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
    // PHP's two-argument empty-array shortcut preserves the next insertion index.
    if (array.empty() && array_merge_can_copy_empty_pair(other.array())) {
        return Array(other);
    }
    if (other.empty() && array_merge_can_copy_empty_pair(array.array())) {
        return Array(array);
    }

    Array result = array_merge(array);
    SEPARATE_ARRAY(result.ptr());
    php_array_merge(result.array(), other.array());
    return result;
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
    Variant result = _search_array(needle, haystack, strict, 1);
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
