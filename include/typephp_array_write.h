#pragma once

#include <typephp_value_capture.h>
#include <typephp_array_probe.h>

namespace php::detail {

// Aggregate initialization captures a literal key before the RHS.
struct ArrayDimAssignment {
    ValueCapture key;
    ValueCapture rhs;
};

static zend_never_inline void assignDimReference(zval *slot, Variant &value) {
    const auto *frame = EG(current_execute_data);
    const bool strict = !frame || !frame->func || ZEND_CALL_USES_STRICT_TYPES(frame);
    zend_assign_to_variable(slot, value.ptr(), IS_CV, strict);
    throwErrorIfOccurred();
}

static zend_always_inline void storeDim(zval *slot, Variant &value) {
    if (UNEXPECTED(Z_ISREF_P(slot))) {
        assignDimReference(slot, value);
        return;
    }
    // Move the independent snapshot into the bucket before releasing
    // the old value. A destructor may remove the bucket or replace its array.
    zval old;
    ZVAL_COPY_VALUE(&old, slot);
    ZVAL_COPY_VALUE(slot, value.ptr());
    ZVAL_UNDEF(value.ptr());
    if (Z_REFCOUNTED(old)) {
        zval_ptr_dtor(&old);
        throwErrorIfOccurred();
    }
}

template <bool ExactString>
static zend_always_inline void assignDim(Variant &base, const Variant &key, Variant &value) {
    auto *root = base.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(root) != IS_ARRAY)) {
        base.offsetSet(key, value);
        return;
    }
    if constexpr (!ExactString) {
        if (UNEXPECTED(!key.isString() && !key.isInt())) {
            base.item(key, true) = value;
            return;
        }
    }
    SEPARATE_ARRAY(root);
    auto *table = Z_ARRVAL_P(root);
    zval *slot;
    if constexpr (ExactString) {
        auto *name = Z_STR_P(key.const_ptr());
        auto *bucket = firstStringBucket(table, name);
        slot = bucket && bucket->key == name ? &bucket->val : zend_hash_lookup(table, name);
    } else {
        zend_ulong index = 0;
        auto *offset = key.const_ptr();
        if (Z_TYPE_P(offset) == IS_STRING && !ZEND_HANDLE_NUMERIC(Z_STR_P(offset), index)) {
            slot = zend_hash_lookup(table, Z_STR_P(offset));
        } else {
            if (Z_TYPE_P(offset) == IS_LONG) {
                index = static_cast<zend_ulong>(Z_LVAL_P(offset));
            }
            ZEND_HASH_INDEX_LOOKUP(table, index, slot);
        }
    }
    storeDim(slot, value);
}

}  // namespace php::detail

static zend_always_inline void typephp_assign_string_dim(php::Variant &base, php::detail::ArrayDimAssignment operands) {
    php::detail::assignDim<true>(base, operands.key.get(), operands.rhs.value);
}

// A variable key is read at assignment time, after capturing the RHS.
static inline void typephp_assign_dim(php::Variant &base, php::detail::ValueCapture rhs, const php::Variant &key) {
    php::detail::ValueCapture captured{php::copyValue(key)};
    php::detail::assignDim<false>(base, captured.get(), rhs.value);
}
