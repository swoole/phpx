#include "std/array.h"

namespace php::fn {

namespace {
template <bool TypePredicate>
Array filterValuesImpl(Array source, uint32_t types = 0, const String *callback = nullptr) {
    auto *table = source.array();
    uint32_t accepted = 0;
    bool was_list = true;
    bool has_references = false;
    zend_ulong index;
    zend_string *key;
    zval *value;
    // This pass has no allocations or user callbacks. Objects can have custom
    // boolean casts and NaN can warn on PHP 8.5. Defer the whole expression
    // before copying any elements or invoking a user handler. Default object
    // casts are always true, exactly as in i_zend_is_true; no class-name list.
    ZEND_HASH_FOREACH_KEY_VAL(table, index, key, value) {
        zval *plain = value;
        while (Z_ISREF_P(plain)) {
            plain = Z_REFVAL_P(plain);
        }
        if constexpr (TypePredicate) {
            if (UNEXPECTED(Z_TYPE_P(plain) == IS_INDIRECT)) {
                Array filtered(call("array_filter", {source, *callback}));
                source.unset();
                throwErrorIfOccurred();
                return array_values(filtered);
            }
            if ((types & (1U << Z_TYPE_P(plain))) == 0) {
                continue;
            }
        } else {
            // Integers cannot invoke a cast or warning handler. Avoid the generic
            // type/diagnostic checks for this common element representation.
            if (Z_TYPE_P(plain) == IS_LONG) {
                if (Z_LVAL_P(plain) == 0) {
                    continue;
                }
            } else {
                if (UNEXPECTED((Z_TYPE_P(plain) == IS_OBJECT &&
                                Z_OBJ_HT_P(plain)->cast_object != zend_std_cast_object_tostring) ||
                               Z_TYPE_P(plain) == IS_INDIRECT ||
                               (Z_TYPE_P(plain) == IS_DOUBLE && zend_isnan(Z_DVAL_P(plain))))) {
                    Array filtered(call("array_filter", {source}));
                    source.unset();
                    return array_values(filtered);
                }
                if (!i_zend_is_true(plain)) {
                    continue;
                }
            }
        }
        was_list = was_list && key == nullptr && index == accepted;
        has_references = has_references || Z_ISREF_P(value);
        ++accepted;
    }
    ZEND_HASH_FOREACH_END();

    if (accepted == 0) {
        source.unset();
        if constexpr (TypePredicate) {
            throwErrorIfOccurred();
        }
        return Array::emptyValue();
    }
    const bool all = accepted == zend_hash_num_elements(table);
    // A full dense result without reference cells is a COW value copy. Reuse
    // only when the input already has the output's cursor and append index.
    // Do not retain excess reserved capacity or an active iterator's storage.
    if (all && !has_references && HT_IS_PACKED(table) && HT_IS_WITHOUT_HOLES(table) &&
        table->nNextFreeElement == accepted && table->nInternalPointer == 0 && !HT_HAS_ITERATORS(table) &&
        (table->nTableSize == HT_MIN_SIZE || accepted > table->nTableSize / 2)) {
        return source;
    }
    // Reserve the measured result length, never the potentially much larger
    // source length. No resize and no intermediate sparse/keyed table.
    auto *output = zend_new_array(accepted);
    zend_hash_real_init_packed(output);
    const auto matches = [types](zval *item) {
        if constexpr (TypePredicate) {
            ZVAL_DEREF(item);
            return (types & (1U << Z_TYPE_P(item))) != 0;
        } else {
            return i_zend_is_true(item) != 0;
        }
    };
    ZEND_HASH_FILL_PACKED(output) {
        ZEND_HASH_FOREACH_VAL(table, value) {
            if (all || matches(value)) {
                // array_filter uses zval_add_ref after copying, which unwraps
                // references already owned only by the source element.
                auto *copy = Z_ISREF_P(value) && Z_REFCOUNT_P(value) == 1 ? Z_REFVAL_P(value) : value;
                Z_TRY_ADDREF_P(copy);
                ZEND_HASH_FILL_ADD(copy);
            }
        }
        ZEND_HASH_FOREACH_END();
    }
    ZEND_HASH_FILL_END();
    auto result = Array::adoptArray(output);
    source.unset();
    if constexpr (TypePredicate) {
        throwErrorIfOccurred();
    }

    // array_values returns an already-packed list unchanged, but unwraps lone
    // references while copying other layouts. Observe refcounts only after the
    // original filter argument has been released, as the two PHP calls do.
    if (has_references && !was_list) {
        ZEND_HASH_FOREACH_VAL(output, value) {
            if (Z_ISREF_P(value) && Z_REFCOUNT_P(value) == 1) {
                ZVAL_UNREF(value);
            }
        }
        ZEND_HASH_FOREACH_END();
    }
    return result;
}

}  // namespace
Array filterValues(Array source) {
    return filterValuesImpl<false>(std::move(source));
}
Array filterTypeValues(Array source, uint32_t types, const String &callback) {
    return filterValuesImpl<true>(std::move(source), types, &callback);
}
}  // namespace php::fn
