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

// Offset is an independent integer or string snapshot.
static zend_always_inline zval *lookupWritableDim(HashTable *table, const zval *offset) {
    zend_ulong index = 0;
    if (Z_TYPE_P(offset) == IS_STRING) {
        if (!ZEND_HANDLE_NUMERIC(Z_STR_P(offset), index)) {
            return zend_hash_lookup(table, Z_STR_P(offset));
        }
    } else {
        index = static_cast<zend_ulong>(Z_LVAL_P(offset));
    }
    zval *slot;
    ZEND_HASH_INDEX_LOOKUP(table, index, slot);
    return slot;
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
        // A packed table can accept its next explicit integer key with
        // one insertion. Holes, negative keys and overflow use normal lookup.
        auto *offset = key.const_ptr();
        if (Z_TYPE_P(offset) == IS_LONG && HT_IS_PACKED(table)
            && Z_LVAL_P(offset) == table->nNumUsed && Z_LVAL_P(offset) == table->nNextFreeElement
            && table->nNumUsed < table->nTableSize && !HT_HAS_ITERATORS(table) && table->nInternalPointer == 0) {
            ZEND_HASH_FILL_PACKED(table) {
                ZEND_HASH_FILL_ADD(value.ptr());
            } ZEND_HASH_FILL_END();
            ZVAL_UNDEF(value.ptr());
            return;
        }
        slot = lookupWritableDim(table, offset);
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

// Only resolve a writable bucket after the RHS and all computed keys are safe.
static zend_always_inline php::Variant typephp_writable_dim(php::Variant &base, const php::Variant &key) {
    auto *root = base.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(root) != IS_ARRAY || (!key.isString() && !key.isInt()))) {
        return base.item(key, true);
    }
    SEPARATE_ARRAY(root);
    auto *slot = php::detail::lookupWritableDim(Z_ARRVAL_P(root), key.const_ptr());
    // Only plain, untyped nulls can be promoted without reference checks
    // or false-to-array deprecation handlers. Leave references to PHPX.
    if (Z_TYPE_P(slot) <= IS_NULL) {
        array_init(slot);
    }
    return php::Variant(slot, php::zval_wrap(slot));
}

template <bool ExactString = false>
static zend_always_inline void typephp_store_dim(php::Variant &base, const php::Variant &key, php::Variant &rhs) {
    php::detail::assignDim<ExactString>(base, key, rhs);
}

static zend_always_inline void typephp_append_dim(php::Variant &base, php::Variant &rhs) {
    auto *target = base.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(target) != IS_ARRAY)) {
        base.offsetSet(php::null, rhs);
        return;
    }
    php::detail::appendArrayValue(target, rhs.ptr());
    ZVAL_UNDEF(rhs.ptr());
}
