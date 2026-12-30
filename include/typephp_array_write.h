#pragma once

#include <optional>
#include <typephp_value_capture.h>
#include <typephp_array_probe.h>

static zend_always_inline void typephp_unset_index(php::Array &array, php::Int key) {
    auto *root = array.ptr();
    if (UNEXPECTED(Z_TYPE_P(root) != IS_ARRAY)) {
        array.offsetUnset(key);
        return;
    }
    SEPARATE_ARRAY(root);
    zend_hash_index_del(Z_ARRVAL_P(root), static_cast<zend_ulong>(key));
    php::throwErrorIfOccurred();
}

static zend_always_inline void typephp_unset_index(php::Array &array, const php::String &key) {
    auto *root = array.ptr();
    if (UNEXPECTED(Z_TYPE_P(root) != IS_ARRAY)) {
        array.offsetUnset(key);
        return;
    }
    SEPARATE_ARRAY(root);
    zend_symtable_del(Z_ARRVAL_P(root), key.str());
    php::throwErrorIfOccurred();
}

// Keep the original expression for out-of-range keys (including its warning).
static zend_always_inline bool typephp_select_literal_string(php::Variant &dest, php::Int index,
                                                             std::initializer_list<zend_string *> values) {
    if (static_cast<zend_ulong>(index) >= values.size() || EG(exception)) {
        return false;
    }
    auto *selected = values.begin()[index];
    if (Z_TYPE_INFO_P(dest.ptr()) == IS_INTERNED_STRING_EX && ZSTR_IS_INTERNED(selected)) {
        Z_STR_P(dest.ptr()) = selected;
        return true;
    }
    zval value;
    ZVAL_STR(&value, selected);
    return php::detail::tryAssignPlainValue(dest.ptr(), &value);
}

// Swapping interned strings needs no reference count changes.
static zend_always_inline void typephp_assign_literal_string(php::String &dest, zend_string *value) {
    auto *slot = dest.ptr();
    if (EXPECTED(Z_TYPE_INFO_P(slot) == IS_INTERNED_STRING_EX && ZSTR_IS_INTERNED(value) && !EG(exception))) {
        Z_STR_P(slot) = value;
        return;
    }
    dest = php::String(value);
}

// Both operands are native integers captured by value. Never overwrite
// an existing reference or mutate a shared table.
static zend_always_inline void typephp_assign_integer_index(php::Array &array, php::Int key, php::Int value) {
    auto *table = array.array();
    if (EXPECTED(HT_IS_PACKED(table) && GC_REFCOUNT(table) == 1 && !(GC_FLAGS(table) & IS_ARRAY_IMMUTABLE)
                 && static_cast<zend_ulong>(key) < table->nNumUsed && !EG(exception)
                 && Z_TYPE(table->arPacked[key]) == IS_LONG)) {
        Z_LVAL(table->arPacked[key]) = value;
        return;
    }
    if (key == 0 && table == &zend_empty_array && !EG(exception)) {
        auto *result = zend_new_array(1);
        zend_hash_real_init_packed(result);
        ZEND_HASH_FILL_PACKED(result) {
            ZEND_HASH_FILL_SET_LONG(value);
            ZEND_HASH_FILL_NEXT();
        } ZEND_HASH_FILL_END();
        ZVAL_ARR(array.unwrap_ptr(), result);
        return;
    }
    array.assignInteger(key, value);
}

namespace php::detail {

// Aggregate initialization captures a literal key before the RHS.
// Bind consumed snapshots by rvalue reference. Passing them by value makes
// MSVC attempt to copy the non-copyable ValueCapture union (C2280).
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

// An exclusive packed array with spare capacity needs no lookup or resize.
// Keep Zend's insertion path for holes, iterators and non-default cursors.
static zend_always_inline bool tryAppendPacked(zend_array *table, zval *value) {
    if (!HT_IS_PACKED(table) || !HT_IS_WITHOUT_HOLES(table) || table->nNumUsed != table->nNextFreeElement
        || table->nNumUsed >= table->nTableSize || HT_HAS_ITERATORS(table) || table->nInternalPointer != 0) {
        return false;
    }
    ZEND_HASH_FILL_PACKED(table) {
        ZEND_HASH_FILL_ADD(value);
    } ZEND_HASH_FILL_END();
    ZVAL_UNDEF(value);
    return true;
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
        if (Z_TYPE_P(offset) == IS_LONG && Z_LVAL_P(offset) == table->nNumUsed
            && tryAppendPacked(table, value.ptr())) {
            return;
        }
        slot = lookupWritableDim(table, offset);
    }
    storeDim(slot, value);
}

}  // namespace php::detail

namespace php::detail {

static zend_always_inline bool reusablePackedCopy(const zend_array *dst, const zend_array *src) {
    return dst != src && GC_REFCOUNT(dst) == 1 && !(GC_FLAGS(dst) & IS_ARRAY_IMMUTABLE) &&
           HT_IS_PACKED(dst) && HT_IS_PACKED(src) && HT_IS_WITHOUT_HOLES(dst) && HT_IS_WITHOUT_HOLES(src) &&
           !HT_HAS_ITERATORS(dst) && !HT_HAS_ITERATORS(src) && dst->pDestructor == ZVAL_PTR_DTOR &&
           src->pDestructor == ZVAL_PTR_DTOR && dst->nNumUsed >= src->nNumUsed && dst->nNumUsed <= 64 &&
           src->nInternalPointer < src->nNumUsed && src->nTableSize == dst->nTableSize;
}

// Neither the copied prefix nor the discarded tail may own references.
static zend_always_inline bool copyPackedScalars(zend_array *dst, const zend_array *src) {
    const auto count = src->nNumUsed;
    uint32_t i = 0;
    for (; i < count; ++i) {
        if (Z_TYPE(src->arPacked[i]) > IS_DOUBLE || Z_TYPE(dst->arPacked[i]) > IS_DOUBLE) {
            return false;
        }
    }
    for (; i < dst->nNumUsed; ++i) {
        if (Z_TYPE(dst->arPacked[i]) > IS_DOUBLE) {
            return false;
        }
    }
    memcpy(dst->arPacked, src->arPacked, count * sizeof(zval));
    dst->nNumUsed = dst->nNumOfElements = count;
    dst->nNextFreeElement = src->nNextFreeElement;
    dst->nInternalPointer = src->nInternalPointer;
    return true;
}

// Reuse a single private row. Every sibling must already be the very same
// array, so no refcount or destructor can be observed during the copy.
static inline bool copyPackedRow(zend_array *dst, const zend_array *src, php::Int row) {
    if (static_cast<zend_ulong>(row) >= src->nNumUsed || dst->nNumUsed != src->nNumUsed) {
        return false;
    }
    for (uint32_t i = 0; i < src->nNumUsed; ++i) {
        const auto &a = dst->arPacked[i], &b = src->arPacked[i];
        if (Z_TYPE(a) != IS_ARRAY || Z_TYPE(b) != IS_ARRAY || (i != row && Z_ARR(a) != Z_ARR(b))) {
            return false;
        }
    }
    auto *target = Z_ARR(dst->arPacked[row]);
    const auto *source = Z_ARR(src->arPacked[row]);
    if (!reusablePackedCopy(target, source) || !copyPackedScalars(target, source)) {
        return false;
    }
    dst->nNextFreeElement = src->nNextFreeElement;
    dst->nInternalPointer = src->nInternalPointer;
    return true;
}

}  // namespace php::detail

// The following write still evaluates its own keys and captures its RHS.
static zend_always_inline void typephp_copy_for_write(php::Array &to, const php::Array &from, php::Int row = -1) {
    auto *target = to.ptr();
    const auto *source = from.const_ptr();
    if (Z_TYPE_P(target) == IS_ARRAY && Z_TYPE_P(source) == IS_ARRAY && !EG(exception)) {
        auto *dst = Z_ARRVAL_P(target);
        const auto *src = Z_ARRVAL_P(source);
        if (php::detail::reusablePackedCopy(dst, src) &&
            (row >= 0 ? php::detail::copyPackedRow(dst, src, row) : php::detail::copyPackedScalars(dst, src))) {
            return;
        }
    }
    to = from;
}

static zend_always_inline bool typephp_try_append_sum(php::Array &array, const php::Variant &left, php::Int right) {
    auto *root = array.ptr();
    const auto *operand = left.const_ptr();
    php::Int sum;
    if (Z_TYPE_P(root) != IS_ARRAY || Z_TYPE_P(operand) != IS_LONG || EG(exception) ||
        php::detail::intAddOverflow(Z_LVAL_P(operand), right, &sum)) {
        return false;
    }
    php::detail::ValueCapture value{php::copyValue(sum)};
    auto *table = Z_ARRVAL_P(root);
    return GC_REFCOUNT(table) == 1 && !(GC_FLAGS(table) & IS_ARRAY_IMMUTABLE) &&
           php::detail::tryAppendPacked(table, value.value.ptr());
}

// A computed key precedes its RHS. Keep both snapshots through separation.
static zend_always_inline void typephp_assign_computed_index(php::Array &array,
                                                              php::detail::ArrayDimAssignment &&operands) {
    auto *root = array.ptr();
    const auto *key = operands.key.get().const_ptr();
    const auto *rhs = operands.rhs.get().const_ptr();
    if (Z_TYPE_P(root) == IS_ARRAY && Z_TYPE_P(key) == IS_LONG && Z_TYPE_P(rhs) == IS_LONG && !EG(exception)) {
        SEPARATE_ARRAY(root);
        auto *table = Z_ARRVAL_P(root);
        const auto index = static_cast<zend_ulong>(Z_LVAL_P(key));
        if (HT_IS_PACKED(table) && index < table->nNumUsed && Z_TYPE(table->arPacked[index]) == IS_LONG) {
            Z_LVAL(table->arPacked[index]) = Z_LVAL_P(rhs);
            return;
        }
    }
    php::detail::assignDim<false>(array, operands.key.get(), operands.rhs.value);
}

// Build in isolation: a non-scalar key, a reference or a non-plain value
// must leave both the loop variable and destination available for replay.
template <typename Scalar>
static inline bool typephp_try_project_keys(const php::Array &keys, php::Variant &target, php::Array &output,
                                             Scalar fallback, const php::Array *input = nullptr) {
    if (EG(exception) || Z_TYPE_P(keys.const_ptr()) != IS_ARRAY || Z_TYPE_P(target.ptr()) > IS_STRING ||
        Z_TYPE_P(output.ptr()) != IS_ARRAY || Z_ARRVAL_P(output.ptr()) != &zend_empty_array ||
        (input && Z_TYPE_P(input->const_ptr()) != IS_ARRAY)) {
        return false;
    }
    auto *table = keys.array();
    if (!table->nNumOfElements) {
        return true;
    }
    php::Array result(static_cast<size_t>(std::min<uint32_t>(table->nNumOfElements, 1024)));
    zval *entry;
    const zval *last = nullptr;
    ZEND_HASH_FOREACH_VAL(table, entry) {
        if (Z_TYPE_P(entry) != IS_LONG && Z_TYPE_P(entry) != IS_STRING) {
            return false;
        }
        if (!input && Z_TYPE_P(entry) == IS_LONG) {
            php::detail::ValueCapture rhs{php::copyValue(fallback)};
            php::detail::ValueCapture key{php::copyValue(Z_LVAL_P(entry))};
            zend_hash_index_update(result.array(), Z_LVAL_P(key.get().const_ptr()), rhs.value.ptr());
            ZVAL_UNDEF(rhs.value.ptr());
            last = entry;
            continue;
        }
        const zval *value = nullptr;
        if (input) {
            const auto *item = Z_TYPE_P(entry) == IS_LONG
                ? zend_hash_index_find(input->array(), Z_LVAL_P(entry))
                : zend_symtable_find(input->array(), Z_STR_P(entry));
            if (item && Z_TYPE_P(item) > IS_NULL) {
                if (Z_TYPE_P(item) > IS_STRING) {
                    return false;
                }
                value = item;
            }
        }
        php::detail::ValueCapture rhs{value ? php::copyValue(*value) : php::copyValue(fallback)};
        php::detail::ValueCapture key{php::copyValue(*entry)};
        auto *slot = php::detail::lookupWritableDim(result.array(), key.get().const_ptr());
        php::detail::storeDim(slot, rhs.value);
        last = entry;
    } ZEND_HASH_FOREACH_END();
    if (last) {
        php::detail::tryAssignPlainValue(target.ptr(), last);
        output = std::move(result);
    }
    return true;
}

namespace php::detail {

// The result stays private until every row is safe. A failed probe must leave
// both the destination and the foreach binding intact for the ordinary loop.
template <bool Group, typename Key, typename Field>
static inline bool tryBuildRowIndex(const Array &source, Variant &target, Array &output, Key key, Field field) {
    if (EG(exception) || Z_TYPE_P(source.const_ptr()) != IS_ARRAY ||
        Z_TYPE_P(output.ptr()) != IS_ARRAY || Z_ARRVAL_P(output.ptr()) != &zend_empty_array) {
        return false;
    }
    auto *table = source.array();
    if (!table->nNumOfElements) {
        return true;
    }
    // The number of distinct groups can be much smaller than the row count.
    Array result(Group ? HT_MIN_SIZE : std::min<uint32_t>(table->nNumOfElements, 1024));
    if (!tryVisitRows(source, target, [&](const zval *entry) {
            auto *row = Z_ARRVAL_P(entry);
            auto *index = findDim(row, key);
            if (!index || (Z_TYPE_P(index) != IS_LONG && Z_TYPE_P(index) != IS_STRING)) {
                return IntegerStep::Retry;
            }
            ValueCapture offset{php::copyValue(*index)};
            const zval *item = entry;
            if constexpr (!std::is_same_v<Field, std::nullptr_t>) {
                item = findDim(row, field);
                if (!item || Z_TYPE_P(item) > IS_ARRAY) {
                    return IntegerStep::Retry;
                }
            }
            ValueCapture value{php::copyValue(*item)};
            const auto *k = offset.get().const_ptr();
            if constexpr (Group) {
                auto *list = lookupWritableDim(result.array(), k);
                if (Z_TYPE_P(list) == IS_NULL) {
                    array_init(list);
                }
                if (!tryAppendPacked(Z_ARRVAL_P(list), value.value.ptr())) {
                    appendArrayValue(list, value.value.ptr());
                }
            } else if (Z_TYPE_P(k) == IS_LONG) {
                zend_hash_index_update(result.array(), Z_LVAL_P(k), value.value.ptr());
            } else {
                zend_symtable_update(result.array(), Z_STR_P(k), value.value.ptr());
            }
            ZVAL_UNDEF(value.value.ptr());
            return IntegerStep::Next;
        })) {
        return false;
    }
    output = std::move(result);
    return true;
}

}  // namespace php::detail

template <typename Key, typename Field = std::nullptr_t>
static inline bool typephp_try_index_rows(const php::Array &source, php::Variant &target, php::Array &output,
                                          Key key, Field field = nullptr) {
    return php::detail::tryBuildRowIndex<false>(source, target, output, key, field);
}

template <typename Key, typename Field = std::nullptr_t>
static inline bool typephp_try_group_rows(const php::Array &source, php::Variant &target, php::Array &output,
                                          Key key, Field field = nullptr) {
    return php::detail::tryBuildRowIndex<true>(source, target, output, key, field);
}

// Sequential indexing and foreach visit the same rows only on a dense list.
template <typename Key, typename Field>
static inline bool typephp_try_index_range(const php::Array &source, php::Int &cursor, php::Array &output,
                                           Key key, Field field) {
    if (cursor != 0 || !source.isArray() || !HT_IS_PACKED(source.array()) || !HT_IS_WITHOUT_HOLES(source.array())) {
        return false;
    }
    php::Variant last;
    if (!typephp_try_index_rows(source, last, output, key, field)) {
        return false;
    }
    cursor = source.array()->nNumUsed;
    return true;
}

// Rebinding an existing reference must replace the bucket, not a temporary
// copy of its reference wrapper. Only borrow the slot for this assignment.
static inline php::Variant typephp_array_reference_slot(php::Variant &base, const php::Variant &key) {
    auto *root = base.unwrap_ptr();
    if (Z_TYPE_P(root) != IS_ARRAY || (!key.isInt() && !key.isString())) {
        return base.item(key, true);
    }
    auto offset = php::copyValue(key);
    SEPARATE_ARRAY(root);
    auto *slot = php::detail::lookupWritableDim(Z_ARRVAL_P(root), offset.unwrap_ptr());
    return php::Variant(slot, php::Ctor::Indirect);
}

static zend_always_inline TypePhpIntegerTerm typephp_assign_string_dim(
    php::Variant &base, php::detail::ArrayDimAssignment &&operands) {
    const auto *key = operands.key.get().const_ptr();
    const auto *value = operands.rhs.get().const_ptr();
    if (Z_TYPE_P(base.ptr()) == IS_ARRAY && Z_TYPE_P(value) == IS_LONG) {
        auto *table = Z_ARRVAL_P(base.ptr());
        if (GC_REFCOUNT(table) == 1 && !(GC_FLAGS(table) & IS_ARRAY_IMMUTABLE)) {
            auto *slot = php::detail::findDim(table, Z_STR_P(key));
            if (slot && Z_TYPE_P(slot) == IS_LONG) {
                Z_LVAL_P(slot) = Z_LVAL_P(value);
                return {Z_LVAL_P(slot), true};
            }
        }
    }
    php::detail::assignDim<true>(base, operands.key.get(), operands.rhs.value);
    return {0, false};
}

// Only an effect-free native integer RHS can be evaluated before the probe.
// A hit must not separate a shared array. Never overwrite a reference wrapper.
template <typename Key>
static zend_always_inline TypePhpIntegerTerm typephp_coalesce_integer(php::Array &base, const Key &key, php::Int value) {
    auto *table = base.array();
    auto *slot = php::detail::findDim(table, key);
    if (slot) {
        auto *target = slot;
        ZVAL_DEREF(target);
        if (Z_TYPE_P(target) > IS_NULL) {
            return typephp_integer_dim(target);
        }
        if (slot == target && GC_REFCOUNT(table) == 1 && !(GC_FLAGS(table) & IS_ARRAY_IMMUTABLE)) {
            ZVAL_LONG(slot, value);
            return {value, true};
        }
    }
    if constexpr (std::is_same_v<Key, zend_string *>) {
        base.assignInteger(php::String(key), value);
    } else {
        base.assignInteger(key, value);
    }
    return {0, false};
}

namespace php::detail {

template <bool Write>
static zend_always_inline zval *propertyArray(const Variant &receiver, zend_class_entry *expected,
                                              uint32_t offset) {
    auto *property = plainProperty<Write>(receiver.const_ptr(), expected, offset);
    if (UNEXPECTED(!property || Z_TYPE_P(property) != IS_ARRAY || EG(exception))) {
        return nullptr;
    }
    auto *table = Z_ARRVAL_P(property);
    if (Write && (GC_REFCOUNT(table) != 1 || (GC_FLAGS(table) & IS_ARRAY_IMMUTABLE))) {
        return nullptr;
    }
    return property;
}

template <typename... Keys>
static zend_always_inline const zval *probePropertyIndex(const Variant &receiver, zend_class_entry *expected,
                                                         uint32_t offset, const Keys &...keys) {
    const auto *property = propertyArray<false>(receiver, expected, offset);
    return property ? probeDim(property, keys...) : nullptr;
}

// A subclass can override a field with hooks. Resolve it by name on a
// miss, without ever applying the expected class's offset to that object.
static inline String arrayPropertyName(zend_class_entry *expected, uint32_t offset) {
    return String(expected->properties_info_table[OBJ_PROP_TO_NUM(offset)]->name);
}

} // namespace php::detail

static zend_always_inline bool typephp_try_sum_array_property(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, php::Int &sum,
    php::Variant &target, php::Variant *key = nullptr) {
    return typephp_try_sum_packed(php::detail::propertyArray<false>(receiver, expected, offset), sum, target, key);
}

template <typename Fallback>
static zend_always_inline php::Int typephp_count_array_property(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, Fallback fallback) {
    const auto *property = php::detail::propertyArray<false>(receiver, expected, offset);
    return property ? static_cast<php::Int>(zend_hash_num_elements(Z_ARRVAL_P(property))) : fallback();
}

// A plain array property can be separated in place. Never manufacture a
// reference to the property or retain a pointer across a user callback.
static zend_always_inline php::Int typephp_try_append_property(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, php::detail::ValueCapture &&rhs) {
    auto *slot = php::detail::plainProperty<true>(receiver.const_ptr(), expected, offset);
    if (!slot || Z_TYPE_P(slot) != IS_ARRAY || EG(exception) || !rhs.get().isInt() ||
        !HT_IS_PACKED(Z_ARRVAL_P(slot))) {
        return 0;
    }
    SEPARATE_ARRAY(slot);
    auto *table = Z_ARRVAL_P(slot);
    if (!php::detail::tryAppendPacked(table, rhs.value.ptr()) &&
        !zend_hash_next_index_insert(table, rhs.value.ptr())) {
        return 0;
    }
    return zend_hash_num_elements(table);
}

template <typename Fallback>
static zend_always_inline php::Int typephp_push_property(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, php::Int value, Fallback fallback) {
    const auto count = typephp_try_append_property(receiver, expected, offset, {php::copyValue(value)});
    return count ? count : fallback();
}

template <typename Key, typename Fallback>
static zend_always_inline bool typephp_property_key_exists(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, const Key &key, Fallback fallback) {
    const auto *property = php::detail::propertyArray<false>(receiver, expected, offset);
    return property ? php::detail::findDim(Z_ARRVAL_P(property), key) != nullptr : fallback();
}

// A nullable integer may use either tag, but never bypass references or hooks.
static zend_always_inline zval *typephp_nullable_integer_slot(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset) {
    auto *slot = php::detail::plainProperty<true>(receiver.const_ptr(), expected, offset);
    return slot && !EG(exception) && (Z_TYPE_P(slot) == IS_LONG || Z_TYPE_P(slot) == IS_NULL) ? slot : nullptr;
}

static zend_always_inline bool typephp_try_read_nullable_integer(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, php::Variant &target) {
    const auto *slot = typephp_nullable_integer_slot(receiver, expected, offset);
    return slot && php::detail::tryAssignPlainValue(target.ptr(), slot);
}

static zend_always_inline bool typephp_try_write_nullable_integer(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, std::optional<php::Int> value) {
    auto *slot = typephp_nullable_integer_slot(receiver, expected, offset);
    if (!slot) {
        return false;
    }
    if (value) {
        ZVAL_LONG(slot, *value);
    } else {
        ZVAL_NULL(slot);
    }
    return true;
}

template <typename Default>
static zend_always_inline bool typephp_try_fill_integer(php::Int &sum, const php::Variant &receiver,
        zend_class_entry *expected, uint32_t offset, Default otherwise) {
    auto *slot = typephp_nullable_integer_slot(receiver, expected, offset);
    if (!slot) {
        return false;
    }
    const php::Int selected = Z_TYPE_P(slot) == IS_LONG ? Z_LVAL_P(slot) : otherwise();
    if (!typephp_accumulate_integers(sum, {selected, true})) {
        return false;
    }
    ZVAL_LONG(slot, selected);
    return true;
}

// Strict comparison with an integer cannot invoke user code, so no copy
// of the array is needed even when it contains objects or references.
static zend_always_inline bool typephp_array_contains_int(const zval *values, php::Int needle) {
    zval *item;
    ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(values), item) {
        ZVAL_DEREF(item);
        if (Z_TYPE_P(item) == IS_LONG && Z_LVAL_P(item) == needle) {
            return true;
        }
    } ZEND_HASH_FOREACH_END();
    return false;
}

template <typename Fallback>
static zend_always_inline bool typephp_property_contains_int(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, php::Int needle, Fallback fallback) {
    const auto *property = php::detail::propertyArray<false>(receiver, expected, offset);
    return property ? typephp_array_contains_int(property, needle) : fallback();
}

// A strict scalar search never calls user code. For a loose integer
// comparison, restart in Zend before the first conversion or callback.
// Reindex counts live entries, including those after holes in a packed array.
template <bool ReturnKey, bool Strict, bool Reindex, bool DecimalString = false, typename Needle, typename Fallback>
static zend_always_inline std::conditional_t<ReturnKey, php::Variant, bool> typephp_array_lookup(
    const zval *values, Needle needle, Fallback fallback) {
    if (UNEXPECTED(!values || Z_TYPE_P(values) != IS_ARRAY || EG(exception) ||
                   (HT_FLAGS(Z_ARRVAL_P(values)) & HASH_FLAG_HAS_EMPTY_IND))) {
        return fallback();
    }
    php::Int position = 0;
    zend_ulong index;
    zend_string *key;
    zval *item;
    ZEND_HASH_FOREACH_KEY_VAL(Z_ARRVAL_P(values), index, key, item) {
        ZVAL_DEREF(item);
        bool match;
        if constexpr (std::is_same_v<Needle, zend_string *>) {
            if (Z_TYPE_P(item) == IS_STRING) {
                match = Strict ? zend_string_equals(needle, Z_STR_P(item)) : zend_fast_equal_strings(needle, Z_STR_P(item));
            } else if constexpr (!Strict) {
                return fallback();
            } else {
                continue;
            }
        } else if constexpr (DecimalString) {
            // PHP array keys recognize precisely the canonical decimal strings
            // produced by casting a zend_long. Leading zeroes and '+' do not match.
            zend_ulong number;
            match = Z_TYPE_P(item) == IS_STRING && ZEND_HANDLE_NUMERIC(Z_STR_P(item), number)
                && number == static_cast<zend_ulong>(needle);
        } else if (!Strict && Z_TYPE_P(item) == IS_STRING) {
            zend_long number;
            double decimal;
            const auto kind = is_numeric_string(Z_STRVAL_P(item), Z_STRLEN_P(item), &number, &decimal, false);
            if (kind == IS_DOUBLE) {
                return fallback();
            }
            match = kind == IS_LONG && number == needle;
        } else {
            if (!Strict && Z_TYPE_P(item) != IS_LONG) {
                return fallback();
            }
            match = Z_TYPE_P(item) == IS_LONG && Z_LVAL_P(item) == needle;
        }
        if (match) {
            if constexpr (!ReturnKey) {
                return true;
            } else if constexpr (Reindex) {
                return position;
            } else {
                return key ? php::Variant(key) : php::Variant(static_cast<php::Int>(index));
            }
        }
        ++position;
    } ZEND_HASH_FOREACH_END();
    return false;
}

// Retain the entry point used by previously generated translation units.
template <typename Fallback>
static zend_always_inline php::Variant typephp_property_search_int(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, php::Int needle, Fallback fallback) {
    return typephp_array_lookup<true, true, false>(
        php::detail::propertyArray<false>(receiver, expected, offset), needle, fallback);
}

template <typename Fallback>
static zend_always_inline php::Int typephp_property_join_length(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, size_t separator, Fallback fallback) {
    const auto *property = php::detail::propertyArray<false>(receiver, expected, offset);
    if (!property) {
        return fallback();
    }
    auto *table = Z_ARRVAL_P(property);
    const size_t count = zend_hash_num_elements(table);
    if (count > 1 && separator > ZSTR_MAX_LEN / (count - 1)) {
        return fallback();
    }
    size_t length = count > 1 ? separator * (count - 1) : 0;
    zval *item;
    ZEND_HASH_FOREACH_VAL(table, item) {
        ZVAL_DEREF(item);
        if (Z_TYPE_P(item) != IS_LONG && Z_TYPE_P(item) != IS_STRING) {
            return fallback();
        }
        const size_t bytes = Z_TYPE_P(item) == IS_LONG ? typephp_integer_length(Z_LVAL_P(item)) : Z_STRLEN_P(item);
        if (UNEXPECTED(bytes > ZSTR_MAX_LEN - length)) {
            return fallback();
        }
        length += bytes;
    } ZEND_HASH_FOREACH_END();
    return static_cast<php::Int>(length);
}

static zend_always_inline const zval *typephp_probe_property_count_offset(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, php::Int distance) {
    auto *property = php::detail::propertyArray<false>(receiver, expected, offset);
    if (!property) {
        return nullptr;
    }
    // Numeric offset, not the last insertion. Preserve holes and string keys.
    const php::Int count = zend_hash_num_elements(Z_ARRVAL_P(property));
    return php::detail::probeDim(property, count - distance);
}

template <typename Fallback>
static zend_always_inline php::Array typephp_property_values(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, Fallback fallback) {
    auto *slot = php::detail::propertyArray<false>(receiver, expected, offset);
    if (!slot) {
        return fallback();
    }
    auto *table = Z_ARRVAL_P(slot);
    if (HT_IS_PACKED(table)) {
        return php::fn::array_values(php::Array(slot));
    }
    return table->nNumOfElements ? php::Array::adoptArray(zend_array_to_list(table)) : php::Array::emptyValue();
}

template <bool Front, typename Fallback>
static zend_always_inline php::Variant typephp_take_property(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, Fallback fallback) {
    auto *slot = php::detail::plainProperty<true>(receiver.const_ptr(), expected, offset);
    if (slot && Z_TYPE_P(slot) == IS_ARRAY && !EG(exception)) {
        auto *table = Z_ARRVAL_P(slot);
        if (HT_IS_WITHOUT_HOLES(table) && !HT_HAS_ITERATORS(table)
            && (HT_IS_PACKED(table) || (!Front && !(HT_FLAGS(table) & HASH_FLAG_HAS_EMPTY_IND)))) {
            SEPARATE_ARRAY(slot);
            return php::fn::detail::takeArrayValue(Z_ARRVAL_P(slot), Front);
        }
    }
    return fallback();
}

// A variable string may denote an integer index. Always normalize it in
// exactly the same way for reads, insertion and deletion.
static zend_always_inline bool typephp_try_coalesce_property_index(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset,
    const php::detail::ArrayDimAssignment &operands) {
    auto *property = php::detail::propertyArray<true>(receiver, expected, offset);
    if (!property) {
        return false;
    }
    auto *table = Z_ARRVAL_P(property);
    const auto &key = operands.key.get();
    auto *slot = php::detail::lookupWritableDim(table, key.const_ptr());
    if (UNEXPECTED(Z_TYPE_P(slot) >= IS_REFERENCE)) {
        return false;
    }
    if (Z_TYPE_P(slot) <= IS_NULL) {
        ZVAL_LONG(slot, Z_LVAL_P(operands.rhs.get().const_ptr()));
    }
    return true;
}

static zend_always_inline TypePhpIntegerTerm typephp_property_count_term(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset) {
    auto *property = php::detail::propertyArray<false>(receiver, expected, offset);
    return property ? TypePhpIntegerTerm{static_cast<php::Int>(zend_hash_num_elements(Z_ARRVAL_P(property))), true}
                    : TypePhpIntegerTerm{0, false};
}

// A previous binding already registered the typed property as a reference
// source. Reuse it only if the current slot still owns that exact reference.
static zend_always_inline bool typephp_try_rebind_array(php::Reference &dest, const php::Reference &previous,
        const php::Variant &receiver, zend_class_entry *expected, uint32_t offset) {
    auto *slot = php::detail::plainProperty<true>(receiver.const_ptr(), expected, offset);
    if (EG(exception) || !slot || !Z_ISREF_P(slot) || !Z_ISREF_P(previous.const_ptr()) ||
        Z_REF_P(slot) != Z_REF_P(previous.const_ptr()) || Z_TYPE_P(dest.ptr()) > IS_NULL) {
        return false;
    }
    ZVAL_COPY(dest.ptr(), slot);
    return true;
}

static zend_always_inline TypePhpIntegerTerm typephp_store_reference_index(
    php::Variant &base, php::detail::ValueCapture &&rhs, php::Int index) {
    php::detail::ValueCapture key{php::copyValue(index)};
    auto *root = base.unwrap_ptr();
    if (Z_TYPE_P(root) == IS_ARRAY && rhs.get().isInt() && !EG(exception)) {
        auto *table = Z_ARRVAL_P(root);
        auto *slot = php::detail::findDim(table, index);
        if (slot && Z_TYPE_P(slot) == IS_LONG && GC_REFCOUNT(table) == 1 && !(GC_FLAGS(table) & IS_ARRAY_IMMUTABLE)) {
            Z_LVAL_P(slot) = Z_LVAL_P(rhs.get().const_ptr());
            return {Z_LVAL_P(slot), true};
        }
    }
    php::detail::assignDim<false>(base, key.get(), rhs.value);
    return {0, false};
}

// Only an existing, unaliased integer can be overwritten without invoking PHP.
// On every miss leave both the accumulator and the destination unchanged.
static zend_always_inline bool typephp_try_accumulate_index(
    php::Int &sum, TypePhpIntegerTerm first, const php::Variant &receiver, zend_class_entry *expected,
    uint32_t offset, const php::detail::ArrayDimAssignment &operands) {
    auto *property = php::detail::propertyArray<true>(receiver, expected, offset);
    const auto &key = operands.key.get();
    const auto &rhs = operands.rhs.get();
    if (!property || !first.valid || !rhs.isInt() || (!key.isInt() && !key.isString())) {
        return false;
    }
    auto *table = Z_ARRVAL_P(property);
    auto *slot = key.isInt() ? php::detail::findDim(table, Z_LVAL_P(key.const_ptr()))
                             : zend_symtable_find(table, Z_STR_P(key.const_ptr()));
    const auto value = Z_LVAL_P(rhs.const_ptr());
    if (!slot || Z_TYPE_P(slot) != IS_LONG || !typephp_accumulate_integers(sum, first, TypePhpIntegerTerm{value, true})) {
        return false;
    }
    Z_LVAL_P(slot) = value;
    return true;
}

static zend_always_inline TypePhpIntegerTerm typephp_try_store_scalar_index(
    zval *property, const php::Variant &key, const php::Variant &value) {
    if (property && value.isInt() && (key.isInt() || key.isString())) {
        auto *table = Z_ARRVAL_P(property);
        auto *slot = key.isInt() ? php::detail::findDim(table, Z_LVAL_P(key.const_ptr()))
                                 : php::detail::findStringOffset(table, Z_STR_P(key.const_ptr()));
        // A completed by-reference foreach can leave private, untyped cells.
        if (slot && Z_ISREF_P(slot) && Z_REFCOUNT_P(slot) == 1 && !ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(slot))) {
            slot = Z_REFVAL_P(slot);
        }
        if (EXPECTED(slot && Z_TYPE_P(slot) == IS_LONG)) {
            Z_LVAL_P(slot) = Z_LVAL_P(value.const_ptr());
            return {Z_LVAL_P(slot), true};
        }
        if (!slot && key.isString()) {
            zval inserted;
            ZVAL_LONG(&inserted, Z_LVAL_P(value.const_ptr()));
            zend_symtable_update(table, Z_STR_P(key.const_ptr()), &inserted);
            return {Z_LVAL_P(value.const_ptr()), true};
        }
    }
    return {0, false};
}

static zend_always_inline TypePhpIntegerTerm typephp_store_property_index(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset,
    const php::Variant &key, const php::Variant &value) {
    auto *property = php::detail::propertyArray<true>(receiver, expected, offset);
    auto stored = typephp_try_store_scalar_index(property, key, value);
    if (stored.valid) {
        return stored;
    }
    auto owner = php::copyValue(receiver);
    owner.attr(php::detail::arrayPropertyName(expected, offset), php::AttrMode::Update).item(key, true) = value;
    return {0, false};
}

static zend_always_inline TypePhpIntegerTerm typephp_store_property_index(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset,
    const php::detail::ArrayDimAssignment &operands) {
    return typephp_store_property_index(receiver, expected, offset, operands.key.get(), operands.rhs.get());
}

template <typename Key>
static zend_always_inline TypePhpIntegerTerm typephp_store_property_index_cv(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset,
    php::detail::ValueCapture &&value, const Key &key) {
    php::detail::ValueCapture captured{php::copyValue(key)};
    return typephp_store_property_index(receiver, expected, offset, captured.get(), value.get());
}

// Do not destroy user values while borrowing an unpinned property slot.
static zend_always_inline bool typephp_try_unset_scalar_key(zval *property, zend_string *key) {
    if (!property) {
        return false;
    }
    auto *table = Z_ARRVAL_P(property);
    const auto *slot = zend_symtable_find(table, key);
    if (slot && Z_TYPE_P(slot) > IS_DOUBLE) {
        return false;
    }
    if (slot) {
        zend_symtable_del(table, key);
    }
    return true;
}

static zend_always_inline bool typephp_try_unset_property_key(const php::Variant &receiver,
                                                              zend_class_entry *expected, uint32_t offset,
                                                              zend_string *key) {
    return typephp_try_unset_scalar_key(php::detail::propertyArray<true>(receiver, expected, offset), key);
}

// Capture CV keys after evaluating the RHS. The all-integer path is
// deliberately separate so neither a destructor nor a callback can run
// while borrowing an array bucket.
static zend_always_inline void typephp_assign_index(php::Array &array, php::detail::ValueCapture &&rhs,
                                                     const php::Int &index) {
    php::detail::ValueCapture key{php::copyValue(index)};
    auto *root = array.ptr();
    if (Z_TYPE_P(root) == IS_ARRAY && rhs.get().isInt()) {
        auto *table = Z_ARRVAL_P(root);
        if (HT_IS_PACKED(table) && GC_REFCOUNT(table) == 1 && !(GC_FLAGS(table) & IS_ARRAY_IMMUTABLE) &&
            static_cast<zend_ulong>(index) < table->nNumUsed && Z_TYPE(table->arPacked[index]) == IS_LONG) {
            Z_LVAL(table->arPacked[index]) = Z_LVAL_P(rhs.get().const_ptr());
            return;
        }
    }
    php::detail::assignDim<false>(array, key.get(), rhs.value);
}

namespace php::detail {

static zend_always_inline bool exclusiveArray(const zval *value) {
    return Z_TYPE_P(value) == IS_ARRAY && GC_REFCOUNT(Z_ARRVAL_P(value)) == 1
        && !(GC_FLAGS(Z_ARRVAL_P(value)) & IS_ARRAY_IMMUTABLE);
}

// All participants are checked before the first assignment. A sequence
// of integer copies cannot invalidate a slot, change an index or invoke PHP.
struct PackedIntegerTransfers {
    zend_array *table;

    bool valid(Int index) const {
        return HT_IS_PACKED(table) && static_cast<zend_ulong>(index) < table->nNumUsed &&
               Z_TYPE(table->arPacked[index]) == IS_LONG;
    }
    bool valid(const String &key) const {
        auto *value = zend_hash_find(table, key.str());
        return value && Z_TYPE_P(value) == IS_LONG;
    }
    bool valid(const Variant &local) const {
        return Z_TYPE_P(local.const_ptr()) == IS_LONG;
    }
    Int &slot(Int index) const {
        return Z_LVAL(table->arPacked[index]);
    }
    Int &slot(const String &key) const {
        return Z_LVAL_P(zend_hash_find(table, key.str()));
    }
    Int &slot(Variant &local) const {
        return Z_LVAL_P(local.ptr());
    }
    template <typename Dest, typename Source>
    void copy(Dest &&dest, Source &&source) const {
        if constexpr (std::is_same_v<std::decay_t<Dest>, String>) {
            ValueCapture key{php::copyValue(dest)};
            ValueCapture value{php::copyValue(slot(source))};
            auto *target = zend_hash_find(table, Z_STR_P(key.get().const_ptr()));
            Z_LVAL_P(target) = Z_LVAL_P(value.get().const_ptr());
        } else if constexpr (std::is_integral_v<std::decay_t<Dest>>) {
            ValueCapture value{php::copyValue(slot(source))};
            ValueCapture key{php::copyValue(dest)};
            slot(Z_LVAL_P(key.get().const_ptr())) = Z_LVAL_P(value.get().const_ptr());
        } else {
            ValueCapture value{php::copyValue(slot(source))};
            slot(dest) = Z_LVAL_P(value.get().const_ptr());
        }
    }
};

}  // namespace php::detail

template <typename Copy, typename... Slots>
static zend_always_inline bool typephp_try_packed_transfers(zval *field, Copy copy, const Slots &...slots) {
    if (!field || !php::detail::exclusiveArray(field) || EG(exception)) {
        return false;
    }
    php::detail::PackedIntegerTransfers transfers{Z_ARRVAL_P(field)};
    if (!(transfers.valid(slots) && ...)) {
        return false;
    }
    copy(transfers);
    return true;
}

template <typename Copy, typename... Slots>
static zend_always_inline bool typephp_try_packed_transfers(php::Array &array, Copy copy, const Slots &...slots) {
    if (!array.isArray() || EG(exception)) {
        return false;
    }
    auto *table = array.array();
    php::detail::PackedIntegerTransfers transfers{table};
    if (!HT_IS_PACKED(table) || GC_REFCOUNT(table) != 1 || (GC_FLAGS(table) & IS_ARRAY_IMMUTABLE) ||
        !(transfers.valid(slots) && ...)) {
        return false;
    }
    copy(transfers);
    return true;
}

// No references or conversions may intervene between a coalescing read
// and a write to the same index. A missing offset is inserted only after
// the arithmetic is known to have succeeded.
namespace php::detail {
template <bool Subtract, typename Key>
static zend_always_inline bool updateIntegerIndex(zend_array *table, const Key &index, Int fallback, Int amount,
                                                  zval *owner = nullptr) {
    auto *slot = php::detail::findDim(table, index);
    if (slot && Z_TYPE_P(slot) != IS_LONG && Z_TYPE_P(slot) != IS_NULL) {
        return false;
    }
    const auto left = slot && Z_TYPE_P(slot) == IS_LONG ? Z_LVAL_P(slot) : fallback;
    php::Int result;
    if (Subtract ? php::detail::intSubOverflow(left, amount, &result)
                 : php::detail::intAddOverflow(left, amount, &result)) {
        return false;
    }
    php::detail::ValueCapture value{php::copyValue(result)};
    php::detail::ValueCapture key{php::copyValue(index)};
    if (owner && (GC_REFCOUNT(table) != 1 || (GC_FLAGS(table) & IS_ARRAY_IMMUTABLE))) {
        // No conversions or overflow after this point. Reacquire the slot in the copy.
        SEPARATE_ARRAY(owner);
        table = Z_ARRVAL_P(owner);
        slot = nullptr;
    }
    if (!slot) {
        slot = php::detail::lookupWritableDim(table, key.get().const_ptr());
    }
    ZVAL_LONG(slot, Z_LVAL_P(value.get().const_ptr()));
    return true;
}
}  // namespace php::detail

template <bool Subtract>
static zend_always_inline bool typephp_try_update_index(php::Array &array, const php::Int &index,
                                                        php::Int fallback, php::Int amount) {
    if (!array.isArray() || EG(exception)) {
        return false;
    }
    auto *table = array.array();
    if (table == &zend_empty_array && Z_TYPE_P(array.ptr()) == IS_ARRAY) {
        // No previous value or reference: only commit after checking overflow.
        php::Int result;
        if (Subtract ? php::detail::intSubOverflow(fallback, amount, &result)
                     : php::detail::intAddOverflow(fallback, amount, &result)) {
            return false;
        }
        php::detail::ValueCapture value{php::copyValue(result)};
        php::detail::ValueCapture key{php::copyValue(index)};
        auto *fresh = zend_new_array(0);
        zend_hash_index_add_new(fresh, Z_LVAL_P(key.get().const_ptr()), value.value.ptr());
        ZVAL_ARR(array.ptr(), fresh);
        return true;
    }
    return GC_REFCOUNT(table) == 1 && !(GC_FLAGS(table) & IS_ARRAY_IMMUTABLE) &&
           php::detail::updateIntegerIndex<Subtract>(table, index, fallback, amount);
}

template <bool Subtract>
static zend_always_inline bool typephp_try_update_index(php::Array &array, const php::String &index,
                                                        php::Int fallback, php::Int amount) {
    const auto *root = array.const_ptr();
    if (Z_TYPE_P(root) != IS_ARRAY || EG(exception)) {
        return false;
    }
    auto *table = Z_ARRVAL_P(root);
    return php::detail::updateIntegerIndex<Subtract>(table, index, fallback, amount, array.ptr());
}

template <bool Subtract>
static zend_always_inline bool typephp_try_update_index(php::Array &array, const php::Variant &index,
                                                        php::Int fallback, php::Int amount) {
    const auto *key = index.const_ptr();
    if (Z_TYPE_P(key) == IS_STRING) {
        return typephp_try_update_index<Subtract>(array, php::String(Z_STR_P(key)), fallback, amount);
    }
    return Z_TYPE_P(key) == IS_LONG && typephp_try_update_index<Subtract>(array, Z_LVAL_P(key), fallback, amount);
}

static zend_always_inline zval *typephp_array_field(const php::Variant &receiver, zend_class_entry *owner,
                                                    uint32_t offset) {
    return php::detail::plainProperty<true>(receiver.const_ptr(), owner, offset);
}

template <typename Key>
static zend_always_inline zval *typephp_writable_array_row(zval *field, const Key &key) {
    if (!field || Z_TYPE_P(field) != IS_ARRAY || EG(exception) || HT_HAS_ITERATORS(Z_ARRVAL_P(field))) {
        return nullptr;
    }
    auto *row = php::detail::findDim(Z_ARRVAL_P(field), key);
    if (!row || Z_TYPE_P(row) != IS_ARRAY) {
        return nullptr;
    }
    if (!php::detail::exclusiveArray(field)) {
        SEPARATE_ARRAY(field);
        row = php::detail::findDim(Z_ARRVAL_P(field), key);
    }
    return row;
}

static zend_always_inline bool typephp_try_array_append(zval *field, php::Int value) {
    if (!field || Z_TYPE_P(field) != IS_ARRAY || EG(exception) || HT_HAS_ITERATORS(Z_ARRVAL_P(field))) {
        return false;
    }
    php::detail::ValueCapture rhs{php::copyValue(value)};
    SEPARATE_ARRAY(field);
    auto *table = Z_ARRVAL_P(field);
    return php::detail::tryAppendPacked(table, rhs.value.ptr()) || zend_hash_next_index_insert(table, rhs.value.ptr());
}

// A scalar tail cannot invoke PHP. Preserve the next free index and the
// internal cursor just as array_pop does, including on mixed tables.
static zend_always_inline TypePhpIntegerTerm typephp_try_array_pop(zval *field) {
    if (!field || !php::detail::exclusiveArray(field) || EG(exception)) {
        return {0, false};
    }
    auto *table = Z_ARRVAL_P(field);
    if (!table->nNumUsed || HT_HAS_ITERATORS(table) || (HT_FLAGS(table) & HASH_FLAG_HAS_EMPTY_IND)) {
        return {0, false};
    }
    const auto last = table->nNumUsed - 1;
    auto *bucket = HT_IS_PACKED(table) ? nullptr : &table->arData[last];
    auto *slot = bucket ? &bucket->val : &table->arPacked[last];
    if (Z_TYPE_P(slot) != IS_LONG) {
        return {0, false};
    }
    const auto result = Z_LVAL_P(slot);
    if (bucket && bucket->key) {
        zend_hash_del(table, bucket->key);
    } else {
        const auto index = bucket ? bucket->h : static_cast<zend_ulong>(last);
        if (table->nNextFreeElement != ZEND_LONG_MIN && static_cast<zend_long>(index) == table->nNextFreeElement - 1) {
            --table->nNextFreeElement;
        }
        zend_hash_index_del(table, index);
    }
    zend_hash_internal_pointer_reset(table);
    return {result, true};
}

static inline TypePhpIntegerTerm typephp_try_array_shift(zval *field) {
    if (!field || !php::detail::exclusiveArray(field) || EG(exception)) {
        return {0, false};
    }
    auto *table = Z_ARRVAL_P(field);
    if (!table->nNumUsed || HT_HAS_ITERATORS(table) || (HT_FLAGS(table) & HASH_FLAG_HAS_EMPTY_IND)
        || (HT_IS_PACKED(table) && !HT_IS_WITHOUT_HOLES(table))) {
        return {0, false};
    }
    zval *first = nullptr, *entry;
    ZEND_HASH_FOREACH_VAL(table, entry) {
        first = entry;
        break;
    } ZEND_HASH_FOREACH_END();
    if (!first || Z_TYPE_P(first) != IS_LONG) {
        return {0, false};
    }
    return {php::fn::detail::takeArrayValue(table, true).toInt(), true};
}

// SORT_REGULAR on plain integers cannot call user code. Equal integers
// are indistinguishable after sort() renumbers the keys.
static inline bool typephp_try_array_sort(zval *field) {
    if (!field || Z_TYPE_P(field) != IS_ARRAY || EG(exception)) {
        return false;
    }
    auto *table = Z_ARRVAL_P(field);
    if (HT_HAS_ITERATORS(table) || (HT_FLAGS(table) & HASH_FLAG_HAS_EMPTY_IND)) {
        return false;
    }
    zval *entry;
    ZEND_HASH_FOREACH_VAL(table, entry) {
        if (Z_TYPE_P(entry) != IS_LONG) {
            return false;
        }
    } ZEND_HASH_FOREACH_END();
    SEPARATE_ARRAY(field);
    zend_hash_sort(Z_ARRVAL_P(field), [](Bucket *a, Bucket *b) {
        const auto x = Z_LVAL(a->val), y = Z_LVAL(b->val);
        return (x > y) - (x < y);
    }, true);
    return true;
}

template <typename Key>
static zend_always_inline bool typephp_try_array_erase(zval *field, const Key &key) {
    if (!field || !php::detail::exclusiveArray(field) || EG(exception)) {
        return false;
    }
    auto *table = Z_ARRVAL_P(field);
    const auto *slot = php::detail::findDim(table, key);
    if (!slot) {
        return true;
    }
    if (Z_TYPE_P(slot) > IS_STRING || HT_HAS_ITERATORS(table)) {
        return false;
    }
    if constexpr (std::is_integral_v<Key>) {
        zend_hash_index_del(table, key);
    } else {
        zend_symtable_del(table, key.str());
    }
    return true;
}

template <typename First, typename Second>
static zend_always_inline bool typephp_try_array_exchange(zval *field, const First &first, const Second &second) {
    if (!field || !php::detail::exclusiveArray(field) || EG(exception)) {
        return false;
    }
    auto *table = Z_ARRVAL_P(field);
    php::detail::ValueCapture firstKey{php::copyValue(first)};
    php::detail::ValueCapture secondKey{php::copyValue(second)};
    auto lookup = [table](const php::Variant &key) {
        return key.isInt() ? zend_hash_index_find(table, Z_LVAL_P(key.const_ptr()))
                           : zend_symtable_find(table, Z_STR_P(key.const_ptr()));
    };
    auto *a = lookup(firstKey.get());
    auto *b = lookup(secondKey.get());
    if (!a || !b || Z_TYPE_P(a) != IS_LONG || Z_TYPE_P(b) != IS_LONG) {
        return false;
    }
    // Both slots are stable and neither write can change the other key.
    php::detail::ValueCapture saved{php::copyValue(Z_LVAL_P(a))};
    php::detail::ValueCapture value{php::copyValue(Z_LVAL_P(b))};
    Z_LVAL_P(a) = Z_LVAL_P(value.get().const_ptr());
    Z_LVAL_P(b) = Z_LVAL_P(saved.get().const_ptr());
    return true;
}

static inline bool typephp_try_array_merge(zval *field, const php::Array &other) {
    if (!field || Z_TYPE_P(field) != IS_ARRAY || EG(exception) || Z_TYPE_P(other.const_ptr()) != IS_ARRAY) {
        return false;
    }
    auto *table = Z_ARRVAL_P(field);
    if (HT_HAS_ITERATORS(table) || (HT_FLAGS(table) & HASH_FLAG_HAS_EMPTY_IND)
        || (HT_FLAGS(other.array()) & HASH_FLAG_HAS_EMPTY_IND)
        || static_cast<uint64_t>(table->nNumOfElements) + other.array()->nNumOfElements >= HT_MAX_SIZE) {
        return false;
    }
    // Replacing the original array must not run a destructor or release a referenced cell.
    zval *value;
    ZEND_HASH_FOREACH_VAL(table, value) {
        if (Z_TYPE_P(value) > IS_STRING) {
            return false;
        }
    } ZEND_HASH_FOREACH_END();
    auto merged = php::fn::detail::mergeArrayPair(field, other.const_ptr());
    zval_ptr_dtor(field);
    ZVAL_COPY(field, merged.const_ptr());
    return true;
}

template <auto CheckedOp>
static zend_always_inline bool typephp_try_update_integer_property(const php::Variant &receiver,
        zend_class_entry *expected, uint32_t offset, php::Int amount) {
    auto *field = php::detail::plainProperty<true>(receiver.const_ptr(), expected, offset);
    php::Int result;
    if (!field || Z_TYPE_P(field) != IS_LONG || EG(exception) || CheckedOp(Z_LVAL_P(field), amount, &result)) {
        return false;
    }
    ZVAL_LONG(field, result);
    return true;
}

template <bool Subtract, typename Key>
static zend_always_inline bool typephp_try_update_property_index(zval *field, const Key &index,
        php::Int fallback, php::Int amount) {
    return field && Z_TYPE_P(field) == IS_ARRAY && !EG(exception)
        && php::detail::updateIntegerIndex<Subtract>(Z_ARRVAL_P(field), index, fallback, amount, field);
}

template <bool Subtract, typename Key>
static zend_always_inline bool typephp_try_update_property_index(const php::Variant &receiver,
        zend_class_entry *expected, uint32_t offset, const Key &index, php::Int fallback, php::Int amount) {
    return typephp_try_update_property_index<Subtract>(typephp_array_field(receiver, expected, offset),
                                                       index, fallback, amount);
}

// Even a zero-length splice renumbers integer keys and resets the cursor.
static zend_always_inline bool typephp_splice_past_end(const php::Array &source, php::Int offset) {
    if (!source.isArray() || EG(exception)) {
        return false;
    }
    const auto *table = source.array();
    if (offset < table->nNumUsed || table->nInternalPointer != 0 || HT_HAS_ITERATORS(table) ||
        GC_REFCOUNT(table) != 1 || (GC_FLAGS(table) & IS_ARRAY_IMMUTABLE) || !HT_IS_WITHOUT_HOLES(table) || HT_IS_PACKED(table) ||
        table->nNextFreeElement != ZEND_LONG_MIN) {
        return false;
    }
    for (uint32_t i = 0; i < table->nNumUsed; ++i) {
        if (!table->arData[i].key || Z_TYPE(table->arData[i].val) >= IS_REFERENCE) {
            return false;
        }
    }
    return true;
}

// Validate before separating storage. Existing references, holes, live
// iterators and promotion to double require the ordinary by-reference loop.
template <bool Subtract, typename Stop = std::nullptr_t>
static inline bool typephp_try_update_references(zval *root, php::Variant *target, php::Int amount,
                                                 zend_string *field = nullptr, php::Int mask = -1, Stop stop = nullptr) {
    if (!root || EG(exception) || Z_TYPE_P(root) != IS_ARRAY ||
        (target && (target->isIndirect() || Z_TYPE_P(target->unwrap_ptr()) > IS_DOUBLE))) {
        return false;
    }
    auto *table = Z_ARRVAL_P(root);
    if (!HT_IS_WITHOUT_HOLES(table) || HT_HAS_ITERATORS(table) || !table->nNumUsed ||
        (!HT_IS_PACKED(table) && (!target || (HT_FLAGS(table) & HASH_FLAG_HAS_EMPTY_IND)))) {
        return false;
    }
    auto element = [&table](uint32_t i) {
        return HT_IS_PACKED(table) ? &table->arPacked[i] : &table->arData[i].val;
    };
    uint32_t limit = table->nNumUsed;
    for (uint32_t i = 0; i < limit; i++) {
        const auto *slot = element(i);
        // A previous by-reference loop can leave unaliased references. Never
        // write through shared cells or bypass typed property references.
        if (!field && Z_ISREF_P(slot)) {
            if (GC_REFCOUNT(table) != 1 || Z_REFCOUNT_P(slot) != 1 || ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(slot))) {
                return false;
            }
            slot = Z_REFVAL_P(slot);
        }
        if (field) {
            if (Z_TYPE_P(slot) != IS_ARRAY || HT_HAS_ITERATORS(Z_ARRVAL_P(slot))) {
                return false;
            }
            slot = php::detail::findDim(Z_ARRVAL_P(slot), field);
        }
        php::Int result;
        if (!slot || Z_TYPE_P(slot) != IS_LONG ||
            (Subtract ? php::detail::intSubOverflow(Z_LVAL_P(slot), amount, &result)
                      : php::detail::intAddOverflow(Z_LVAL_P(slot), amount, &result))) {
            return false;
        }
        if constexpr (!std::is_same_v<Stop, std::nullptr_t>) {
            if (stop(result & mask)) {
                limit = i + 1;
                break;
            }
        }
    }
    SEPARATE_ARRAY(root);
    table = Z_ARRVAL_P(root);
    for (uint32_t i = 0; i < limit; i++) {
        auto *item = element(i);
        auto *slot = item;
        ZVAL_DEREF(slot);
        if (field) {
            SEPARATE_ARRAY(item);
            slot = php::detail::findDim(Z_ARRVAL_P(item), field);
        }
        Z_LVAL_P(slot) = (Subtract ? Z_LVAL_P(slot) - amount : Z_LVAL_P(slot) + amount) & mask;
        // Only foreach exposes an element reference after the loop. The
        // inlined array_walk callback cannot retain or rebind its parameter.
        if (target) {
            ZVAL_MAKE_REF(item);
        }
    }
    if (target) {
        target->rebindReference(php::Variant(element(limit - 1), php::Ctor::CopyRef));
    }
    return true;
}

template <bool Subtract, typename Stop = std::nullptr_t>
static inline bool typephp_try_update_references(php::Array &source, php::Variant &target, php::Int amount,
                                                 zend_string *field = nullptr, php::Int mask = -1, Stop stop = nullptr) {
    return typephp_try_update_references<Subtract>(source.unwrap_ptr(), &target, amount, field, mask, stop);
}

template <bool Subtract>
static inline bool typephp_try_walk_property(const php::Variant &receiver, zend_class_entry *owner,
                                              uint32_t offset, php::Int amount) {
    auto *field = php::detail::plainProperty<true>(receiver.const_ptr(), owner, offset);
    return typephp_try_update_references<Subtract>(field, nullptr, amount);
}

// The only writes are to distinct locals and an initially empty destination.
// Validate the complete snapshot before separating the destination. No step
// can invoke user code, so only the final foreach bindings are observable.
template <typename Store>
static inline bool typephp_try_build_integer_array(const php::Array &source, php::Array &dest, php::Variant &value,
                                                   php::Variant *key, Store store) {
    if (EG(exception) || Z_TYPE_P(source.const_ptr()) != IS_ARRAY || Z_TYPE_P(dest.ptr()) != IS_ARRAY ||
        Z_TYPE_P(value.ptr()) > IS_DOUBLE || (key && (key == &value || Z_TYPE_P(key->ptr()) > IS_DOUBLE))) {
        return false;
    }
    auto *input = source.array();
    if (!input->nNumUsed || !HT_IS_PACKED(input) || !HT_IS_WITHOUT_HOLES(input) || dest.array()->nNumUsed ||
        HT_HAS_ITERATORS(dest.array())) {
        return false;
    }
    for (uint32_t i = 0; i < input->nNumUsed; ++i) {
        if (Z_TYPE(input->arPacked[i]) != IS_LONG) {
            return false;
        }
    }
    auto *root = dest.ptr();
    if (Z_ARRVAL_P(root) == &zend_empty_array) {
        ZVAL_ARR(root, zend_new_array(0));
    } else {
        SEPARATE_ARRAY(root);
    }
    auto *output = Z_ARRVAL_P(root);
    for (uint32_t i = 0; i < input->nNumUsed; ++i) {
        store(output, Z_LVAL(input->arPacked[i]), i);
    }
    const auto last = input->nNumUsed - 1;
    ZVAL_LONG(value.ptr(), Z_LVAL(input->arPacked[last]));
    if (key) {
        ZVAL_LONG(key->ptr(), last);
    }
    return true;
}

static inline bool typephp_try_index_values(const php::Array &source, php::Array &dest, php::Variant &value,
                                             php::Variant *key, php::Int marker) {
    return typephp_try_build_integer_array(source, dest, value, key, [=](zend_array *out, php::Int n, php::Int i) {
        zval rhs;
        ZVAL_LONG(&rhs, Z_LVAL_P(php::copyValue(key ? i : marker).ptr()));
        const auto index = Z_LVAL_P(php::copyValue(n).ptr());
        // Duplicate markers are identical, while a reverse index keeps the last position.
        zend_hash_index_update(out, index, &rhs);
    });
}

static inline bool typephp_try_group_values(const php::Array &source, php::Array &dest, php::Variant &value,
                                             php::Int mask) {
    return typephp_try_build_integer_array(source, dest, value, nullptr, [=](zend_array *out, php::Int n, php::Int) {
        const auto index = Z_LVAL_P(php::copyValue(n & mask).ptr());
        zval rhs;
        ZVAL_LONG(&rhs, Z_LVAL_P(php::copyValue(n).ptr()));
        auto *group = zend_hash_index_find(out, index);
        if (!group) {
            zval list;
            array_init(&list);
            group = zend_hash_index_add_new(out, index, &list);
        }
        zend_hash_next_index_insert_new(Z_ARRVAL_P(group), &rhs);
    });
}

// Verify the entire snapshot before touching loop targets. With no references,
// destructors or active iterators, deleting the current key cannot re-enter PHP.
template <typename Predicate>
static inline bool typephp_try_erase_current(php::Array &source, php::Variant &key, php::Variant &value, Predicate erase) {
    if (EG(exception) || !source.isArray() || &key == &value || key.isIndirect() || value.isIndirect()
        || Z_TYPE_P(key.ptr()) > IS_STRING || Z_TYPE_P(value.ptr()) > IS_DOUBLE) {
        return false;
    }
    auto *table = source.array();
    if (!table->nNumUsed || HT_HAS_ITERATORS(table) || !HT_IS_WITHOUT_HOLES(table)) {
        return false;
    }
    zval *item;
    ZEND_HASH_FOREACH_VAL(table, item) {
        if (Z_TYPE_P(item) != IS_LONG) {
            return false;
        }
    } ZEND_HASH_FOREACH_END();
    auto *root = source.unwrap_ptr();
    SEPARATE_ARRAY(root);
    table = Z_ARRVAL_P(root);
    const auto last = table->nNumUsed - 1;
    zval finalKey;
    if (!HT_IS_PACKED(table) && table->arData[last].key) {
        ZVAL_STR(&finalKey, table->arData[last].key);
    } else {
        ZVAL_LONG(&finalKey, HT_IS_PACKED(table) ? last : static_cast<php::Int>(table->arData[last].h));
    }
    php::detail::tryAssignPlainValue(key.ptr(), &finalKey);
    ZVAL_LONG(value.ptr(), Z_LVAL_P(HT_IS_PACKED(table) ? &table->arPacked[last] : &table->arData[last].val));
    zend_ulong index;
    zend_string *name;
    ZEND_HASH_FOREACH_KEY_VAL(table, index, name, item) {
        if (erase(Z_LVAL_P(item))) {
            if (name) {
                zend_hash_del(table, name);
            } else {
                zend_hash_index_del(table, index);
            }
        }
    } ZEND_HASH_FOREACH_END();
    return true;
}

// Compound assignment must report missing keys, and overflow may change
// the result type. Only commit an existing integer after both checks.
template <bool (*Operation)(php::Int, php::Int, php::Int *), typename Key>
static zend_always_inline bool typephp_try_adjust_property_index(
    zval *property, const Key &key, php::Int amount) {
    auto *slot = property ? php::detail::findDim(Z_ARRVAL_P(property), key) : nullptr;
    if (!slot || Z_TYPE_P(slot) != IS_LONG) {
        return false;
    }
    php::Int result;
    if (Operation(Z_LVAL_P(slot), amount, &result)) {
        return false;
    }
    Z_LVAL_P(slot) = result;
    return true;
}

template <bool (*Operation)(php::Int, php::Int, php::Int *), typename Key>
static zend_always_inline bool typephp_try_adjust_property_index(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, const Key &key, php::Int amount) {
    return typephp_try_adjust_property_index<Operation>(php::detail::propertyArray<true>(receiver, expected, offset),
                                                        key, amount);
}

// Older generated code selects addition or subtraction with a boolean.
template <bool Subtract, typename Key>
static zend_always_inline bool typephp_try_adjust_property_index(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, const Key &key, php::Int amount) {
    return typephp_try_adjust_property_index<Subtract ? php::detail::intSubOverflow : php::detail::intAddOverflow>(
        receiver, expected, offset, key, amount);
}

// A variable key is read at assignment time, after capturing the RHS.
static inline void typephp_assign_dim(php::Variant &base, php::detail::ValueCapture &&rhs, const php::Variant &key) {
    php::detail::ValueCapture captured{php::copyValue(key)};
    php::detail::assignDim<false>(base, captured.get(), rhs.value);
}

static zend_always_inline TypePhpIntegerTerm typephp_store_mixed_index(
    php::Array &base, php::detail::ValueCapture &&rhs, const php::Variant &key) {
    php::detail::ValueCapture captured{php::copyValue(key)};
    if (php::detail::exclusiveArray(base.ptr()) && !EG(exception)) {
        auto stored = typephp_try_store_scalar_index(base.ptr(), captured.get(), rhs.get());
        if (stored.valid) {
            return stored;
        }
    }
    php::detail::assignDim<false>(base, captured.get(), rhs.value);
    return {0, false};
}

static zend_always_inline void typephp_store_static_index(php::Variant base, php::detail::ValueCapture &&rhs,
                                                            const php::String &key) {
    typephp_assign_dim(base, std::move(rhs), key);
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

namespace php::detail {

// Both operands are snapshots. Do not replace a reference, run a
// destructor, or write through a table that still needs COW separation.
static zend_always_inline TypePhpIntegerTerm tryStoreStringIndex(zval *field, const ArrayDimAssignment &operands) {
    if (!field || !exclusiveArray(field) || !operands.rhs.get().isString()) {
        return {0, false};
    }
    const auto *key = operands.key.get().const_ptr();
    auto *table = Z_ARRVAL_P(field);
    auto *slot = Z_TYPE_P(key) == IS_STRING ? findStringOffset(table, Z_STR_P(key))
               : Z_TYPE_P(key) == IS_LONG ? findDim(table, Z_LVAL_P(key)) : nullptr;
    if (!slot || Z_TYPE_P(slot) != IS_STRING) {
        return {0, false};
    }
    zend_string_release(Z_STR_P(slot));
    ZVAL_STR_COPY(slot, Z_STR_P(operands.rhs.get().const_ptr()));
    return {static_cast<php::Int>(Z_STRLEN_P(slot)), true};
}

static zend_always_inline zval *writableChildArray(const Variant &receiver, zend_class_entry *owner,
        uint32_t link, zend_class_entry *child, uint32_t offset) {
    auto *value = probeChildProperty<true>(receiver, owner, link, child, offset);
    return value && !EG(exception) && exclusiveArray(value) ? value : nullptr;
}

template <bool Subtract, typename Key>
static zend_always_inline bool tryUpdateChildIndex(const Variant &receiver, zend_class_entry *owner,
        uint32_t link, zend_class_entry *child, uint32_t offset, const Key &index, Int fallback, Int amount) {
    auto *property = writableChildArray(receiver, owner, link, child, offset);
    return property && updateIntegerIndex<Subtract>(Z_ARRVAL_P(property), index, fallback, amount);
}

template <typename Key>
static zend_always_inline bool tryStoreChildIndex(const Variant &receiver, zend_class_entry *owner,
        uint32_t link, zend_class_entry *child, uint32_t offset, ValueCapture &&rhs, const Key &key) {
    auto *property = writableChildArray(receiver, owner, link, child, offset);
    ValueCapture captured{php::copyValue(key)};
    return typephp_try_store_scalar_index(property, captured.get(), rhs.get()).valid;
}

// Only native integers and non-numeric literal strings reach these helpers.
static zend_always_inline zval *literalIndex(zend_array *table, const zval *key) {
    return Z_TYPE_P(key) == IS_LONG ? findDim(table, Z_LVAL_P(key)) : findDim(table, Z_STR_P(key));
}

struct NestedAssignment {
    ValueCapture outer;
    ValueCapture inner;
    ValueCapture rhs;
};

static zend_always_inline bool tryStoreNestedScalar(zval *root, const Variant &outer,
                                                      const Variant &inner, Variant &rhs) {
    if (!EG(exception) && exclusiveArray(root) && (rhs.isInt() || rhs.isString())
        && (outer.isInt() || outer.isString()) && (inner.isInt() || inner.isString())) {
        auto *row = literalIndex(Z_ARRVAL_P(root), outer.const_ptr());
        if (row && exclusiveArray(row)) {
            auto *table = Z_ARRVAL_P(row);
            auto *slot = literalIndex(table, inner.const_ptr());
            if (slot && Z_TYPE_P(slot) <= IS_STRING) {
                // The RHS snapshot owns its string even on self-assignment.
                i_zval_ptr_dtor(slot);
                ZVAL_COPY(slot, rhs.const_ptr());
                return true;
            }
            if (!slot && inner.isString()) {
                zend_hash_add_new(table, Z_STR_P(inner.const_ptr()), php::fn::detail::copyArrayEntry(rhs.ptr()));
                return true;
            }
        }
    }
    return false;
}
} // namespace php::detail

// All operands are independent snapshots. Validate before either COW
// separation and look up each bucket again after its table changes.
template <auto CheckedOperation>
static inline bool typephp_try_update_nested(zval *root, const php::Variant &outer,
                                              const php::Variant &inner, const php::Variant &step,
                                              const php::Variant &source) {
    if (!root || EG(exception) || Z_TYPE_P(root) != IS_ARRAY || !step.isInt() ||
        (!outer.isInt() && !outer.isString()) || (!inner.isInt() && !inner.isString()) ||
        (!source.isInt() && !source.isString())) {
        return false;
    }
    auto find = [](zval *array, const php::Variant &key) {
        auto *table = Z_ARRVAL_P(array);
        return key.isInt() ? php::detail::findDim(table, Z_LVAL_P(key.const_ptr()))
                           : php::detail::findStringOffset(table, Z_STR_P(key.const_ptr()));
    };
    auto *row = find(root, outer);
    if (!row || Z_TYPE_P(row) != IS_ARRAY) {
        return false;
    }
    auto *slot = find(row, inner);
    const auto *operand = &source == &inner ? slot : find(row, source);
    php::Int result;
    if (!slot || Z_TYPE_P(slot) != IS_LONG || !operand || Z_TYPE_P(operand) != IS_LONG ||
        CheckedOperation(Z_LVAL_P(operand), Z_LVAL_P(step.const_ptr()), &result)) {
        return false;
    }
    if (!php::detail::exclusiveArray(root)) {
        SEPARATE_ARRAY(root);
        row = find(root, outer);
    }
    if (!php::detail::exclusiveArray(row)) {
        SEPARATE_ARRAY(row);
        slot = find(row, inner);
    }
    Z_LVAL_P(slot) = result;
    return true;
}

template <auto CheckedOperation>
static inline bool typephp_try_update_nested(zval *root, const php::Variant &outer,
                                              const php::Variant &inner, const php::Variant &step) {
    return typephp_try_update_nested<CheckedOperation>(root, outer, inner, step, inner);
}

template <auto CheckedOperation>
static inline bool typephp_try_update_nested(php::Variant &base, const php::Variant &outer,
                                              const php::Variant &inner, const php::Variant &step) {
    return typephp_try_update_nested<CheckedOperation>(base.ptr(), outer, inner, step);
}

// Both keys and the RHS are already independent snapshots. A direct store
// must not separate either array or bypass references and destructors.
static zend_always_inline void typephp_store_nested_index(php::Variant &base, const php::Variant &outer,
                                                          const php::Variant &inner, php::Variant &rhs) {
    auto *root = base.ptr();
    if (php::detail::tryStoreNestedScalar(root, outer, inner, rhs)) {
        return;
    }
    auto row = typephp_writable_dim(base, outer);
    typephp_store_dim(row, inner, rhs);
}

// Copy into existing integer cells only. No inserts, table separation,
// callbacks or reference writes are allowed while these slots are borrowed.
static inline bool typephp_try_copy_sum(const zval *source, zval *destination, php::Variant &key,
                                        php::Variant &value, php::Int &sum, php::Int delta = 0) {
    struct Update {
        zval *slot;
        php::Int number;
    };
    Update updates[32];
    if (!destination || !typephp_array_count_term(source).valid || EG(exception) ||
        &key == &value ||
        Z_TYPE_P(key.ptr()) > IS_STRING || Z_TYPE_P(value.ptr()) > IS_STRING ||
        zend_hash_num_elements(Z_ARRVAL_P(source)) > std::size(updates)) {
        return false;
    }
    auto *table = Z_ARRVAL_P(destination);
    php::Int total = sum;
    size_t count = 0;
    php::Int original = 0;
    zend_ulong index, lastIndex = 0;
    zend_string *name, *lastName = nullptr;
    zval *entry;
    ZEND_HASH_FOREACH_KEY_VAL(Z_ARRVAL_P(source), index, name, entry) {
        zend_ulong numeric;
        if (Z_TYPE_P(entry) != IS_LONG || (name && ZEND_HANDLE_NUMERIC(name, numeric))) {
            return false;
        }
        original = Z_LVAL_P(entry);
        php::Int adjusted;
        if (php::detail::intAddOverflow(original, delta, &adjusted)) {
            return false;
        }
        const auto rhs = php::copyValue(adjusted);
        const auto offset = name ? php::copyValue(name) : php::copyValue(static_cast<php::Int>(index));
        auto *slot = name ? zend_hash_find(table, Z_STR_P(offset.const_ptr()))
                          : zend_hash_index_find(table, Z_LVAL_P(offset.const_ptr()));
        const auto number = Z_LVAL_P(rhs.const_ptr());
        if (!slot || Z_TYPE_P(slot) != IS_LONG || php::detail::intAddOverflow(total, number, &total)) {
            return false;
        }
        updates[count++] = {slot, number};
        lastName = name;
        lastIndex = index;
    } ZEND_HASH_FOREACH_END();
    if (count) {
        // An in-place transform still leaves the original value bound to the loop variable.
        for (size_t i = 0; i < count; ++i) {
            Z_LVAL_P(updates[i].slot) = updates[i].number;
        }
        zval_ptr_dtor(key.ptr());
        if (lastName) {
            ZVAL_STR_COPY(key.ptr(), lastName);
        } else {
            ZVAL_LONG(key.ptr(), static_cast<php::Int>(lastIndex));
        }
        zval_ptr_dtor(value.ptr());
        ZVAL_LONG(value.ptr(), original);
        sum = total;
    }
    return true;
}

template <typename Key>
static zend_always_inline zval *typephp_exclusive_array_row(zval *root, const Key &key) {
    if (!root || !php::detail::exclusiveArray(root)) {
        return nullptr;
    }
    auto *row = php::detail::findDim(Z_ARRVAL_P(root), key);
    return row && Z_TYPE_P(row) == IS_ARRAY && php::detail::exclusiveArray(row) ? row : nullptr;
}

static zend_always_inline const zval *typephp_try_store_nested_index(
    zval *field, const php::detail::NestedAssignment &operands) {
    if (!field || !php::detail::exclusiveArray(field)) {
        return nullptr;
    }
    const auto *key = operands.outer.get().const_ptr();
    auto *table = Z_ARRVAL_P(field);
    auto *row = Z_TYPE_P(key) == IS_STRING ? php::detail::findStringOffset(table, Z_STR_P(key))
              : Z_TYPE_P(key) == IS_LONG ? php::detail::findDim(table, Z_LVAL_P(key)) : nullptr;
    if (!row || Z_TYPE_P(row) != IS_ARRAY || !php::detail::exclusiveArray(row)) {
        return nullptr;
    }
    return typephp_try_store_scalar_index(row, operands.inner.get(), operands.rhs.get()).valid ? field : nullptr;
}

static zend_always_inline TypePhpIntegerTerm typephp_store_nested_property_index(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset, php::detail::NestedAssignment &&operands) {
    auto *root = php::detail::propertyArray<true>(receiver, expected, offset);
    const auto &outer = operands.outer.get();
    const auto &inner = operands.inner.get();
    auto &rhs = operands.rhs.value;
    if (root && php::detail::tryStoreNestedScalar(root, outer, inner, rhs)) {
        return rhs.isInt() ? TypePhpIntegerTerm{Z_LVAL_P(rhs.const_ptr()), true} : TypePhpIntegerTerm{0, false};
    }
    auto owner = php::copyValue(receiver);
    auto field = owner.attr(php::detail::arrayPropertyName(expected, offset), php::AttrMode::Update);
    auto row = field.item(outer, true);
    typephp_store_dim(row, inner, rhs);
    return {0, false};
}

// Read a late CV key only after checking that the parent lookup cannot call PHP.
// The caller still owns the original expression for COW and overloaded offsets.
template <typename Key>
static zend_always_inline bool typephp_try_store_nested(zval *root, const php::Variant &outer,
                                                         const Key &inner, const php::Variant &value) {
    if (!root || EG(exception) || !php::detail::exclusiveArray(root) || !value.isInt()) {
        return false;
    }
    // A local string key may be the decimal spelling of an integer index.
    const auto *keyValue = outer.const_ptr();
    if (UNEXPECTED(Z_TYPE_P(keyValue) != IS_STRING && Z_TYPE_P(keyValue) != IS_LONG)) {
        return false;
    }
    auto *row = Z_TYPE_P(keyValue) == IS_STRING
        ? php::detail::findStringOffset(Z_ARRVAL_P(root), Z_STR_P(keyValue))
        : php::detail::findDim(Z_ARRVAL_P(root), Z_LVAL_P(keyValue));
    if (!row || !php::detail::exclusiveArray(row)) {
        return false;
    }
    php::detail::ValueCapture key{php::copyValue(inner)};
    auto *table = Z_ARRVAL_P(row);
    auto *slot = php::detail::findDim(table, inner);
    if (slot && Z_TYPE_P(slot) > IS_LONG) {
        return false;
    }
    if (!slot) {
        slot = php::detail::lookupWritableDim(table, key.get().const_ptr());
    }
    ZVAL_LONG(slot, Z_LVAL_P(value.const_ptr()));
    return true;
}

template <typename Key>
static zend_always_inline bool typephp_try_store_nested_property(
    const php::Variant &receiver, zend_class_entry *expected, uint32_t offset,
    const php::detail::ArrayDimAssignment &operands, const Key &inner) {
    return typephp_try_store_nested(php::detail::propertyArray<true>(receiver, expected, offset),
                                     operands.key.get(), inner, operands.rhs.get());
}

template <typename Outer, typename Inner>
static zend_always_inline bool typephp_try_unset_nested(zval *root, const Outer &outer, const Inner &inner) {
    if (!root || EG(exception) || !php::detail::exclusiveArray(root)) {
        return false;
    }
    auto *row = php::detail::findDim(Z_ARRVAL_P(root), outer);
    if (!row) {
        return true;
    }
    if (!php::detail::exclusiveArray(row)) {
        return false;
    }
    auto *table = Z_ARRVAL_P(row);
    auto *slot = php::detail::findDim(table, inner);
    if (!slot) {
        return true;
    }
    if (Z_TYPE_P(slot) > IS_STRING) {
        return false;
    }
    if constexpr (std::is_integral_v<Inner>) {
        zend_hash_index_del(table, inner);
    } else if constexpr (std::is_same_v<Inner, php::String>) {
        zend_symtable_del(table, inner.str());
    } else {
        zend_hash_del(table, inner);
    }
    return true;
}

// A missing row must stay missing. Leave separation, references, ArrayAccess
// and deletions that may invoke destructors to the regular unset walker.
template <typename Key>
static zend_always_inline void typephp_unset_nested_index(php::Array &base, const Key &outer, zend_string *inner) {
    if (typephp_try_unset_nested(base.ptr(), outer, inner)) {
        return;
    }
    php::unset(base, {{php::ArrayDimFetch, php::Variant(outer)}, {php::ArrayDimFetch, php::Variant(inner)}});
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

// The key and RHS already own their snapshots. Borrow the row only after
// separating its parent and leave aliased or overloaded writes to PHPX.
static zend_always_inline void typephp_append_nested_dim(php::Variant &base, const php::Variant &key,
                                                         php::Variant &rhs) {
    auto *root = base.unwrap_ptr();
    if (!EG(exception) && Z_TYPE_P(root) == IS_ARRAY && (key.isInt() || key.isString())) {
        SEPARATE_ARRAY(root);
        auto *row = php::detail::literalIndex(Z_ARRVAL_P(root), key.const_ptr());
        if (row && Z_TYPE_P(row) == IS_ARRAY) {
            SEPARATE_ARRAY(row);
            if (!php::detail::tryAppendPacked(Z_ARRVAL_P(row), rhs.ptr())) {
                php::detail::appendArrayValue(row, rhs.ptr());
                ZVAL_UNDEF(rhs.ptr());
            }
            return;
        }
    }
    auto list = typephp_writable_dim(base, key);
    typephp_append_dim(list, rhs);
}

// Descend only after both keys and the RHS have been captured. Each array
// separates independently. References and overloaded writes use the ordinary
// path before we borrow any slot that could be invalidated by user code.
static zend_always_inline void typephp_append_nested_dim(php::Variant &base, const php::Variant &outer,
                                                         const php::Variant &inner, php::Variant &rhs) {
    auto *root = base.direct_ptr();
    if (!EG(exception) && Z_TYPE_P(root) == IS_ARRAY && (outer.isInt() || outer.isString())) {
        SEPARATE_ARRAY(root);
        auto *row = php::detail::lookupWritableDim(Z_ARRVAL_P(root), outer.const_ptr());
        if (Z_TYPE_P(row) <= IS_NULL) {
            array_init(row);
        }
        if (Z_TYPE_P(row) == IS_ARRAY) {
            SEPARATE_ARRAY(row);
            // The inner key is a native integer or a non-numeric literal string.
            auto *table = Z_ARRVAL_P(row);
            auto *list = php::detail::literalIndex(table, inner.const_ptr());
            if (!list) {
                zval entry;
                array_init(&entry);
                auto *packed = Z_ARRVAL(entry);
                zend_hash_real_init_packed(packed);
                ZEND_HASH_FILL_PACKED(packed) {
                    ZEND_HASH_FILL_ADD(rhs.ptr());
                } ZEND_HASH_FILL_END();
                ZVAL_UNDEF(rhs.ptr());
                if (inner.isString()) {
                    zend_hash_add_new(table, Z_STR_P(inner.const_ptr()), &entry);
                } else {
                    zend_hash_index_add_new(table, Z_LVAL_P(inner.const_ptr()), &entry);
                }
                return;
            }
            if (Z_TYPE_P(list) == IS_ARRAY) {
                if (php::detail::exclusiveArray(list) && php::detail::tryAppendPacked(Z_ARRVAL_P(list), rhs.ptr())) {
                    return;
                }
                php::detail::appendArrayValue(list, rhs.ptr());
                ZVAL_UNDEF(rhs.ptr());
                return;
            }
        }
    }
    auto row = typephp_writable_dim(base, outer);
    auto list = typephp_writable_dim(row, inner);
    typephp_append_dim(list, rhs);
}

// Only owned array results reach this path. Keep the value alive across
// COW separation and transfer ownership only after successful insertion.
static zend_always_inline void typephp_append_owned_array(php::Array &base, php::Array value) {
    auto *target = base.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(target) != IS_ARRAY)) {
        typephp_append_dim(base, value);
        return;
    }
    auto *table = Z_ARRVAL_P(target);
    if (GC_REFCOUNT(table) == 1 && !(GC_FLAGS(table) & IS_ARRAY_IMMUTABLE)
        && php::detail::tryAppendPacked(table, value.ptr())) {
        return;
    }
    typephp_append_dim(base, value);
}

namespace php {

enum class DimUpdate { Increment, Decrement, Add, Subtract };

namespace detail {

// BP_VAR_RW must warn before inserting a missing key. Zend also protects
// the table and key if the error handler replaces the array or throws.
static zend_always_inline zval *compoundDimSlot(HashTable *table, zend_ulong index) {
    zval *slot;
    ZEND_HASH_INDEX_FIND(table, index, slot, missing);
    return slot;
missing:
    return zend_undefined_offset_write(table, static_cast<zend_long>(index));
}

static zend_always_inline zval *compoundDimSlot(HashTable *table, zend_string *key) {
    zend_ulong index;
    if (ZEND_HANDLE_NUMERIC(key, index)) {
        return compoundDimSlot(table, index);
    }
    auto *slot = zend_hash_find(table, key);
    return EXPECTED(slot) ? slot : zend_undefined_index_write(table, key);
}

// Non-integer offsets may run user code. Pin the separated table during
// conversion, as Zend does for BP_VAR_RW, then release it before insertion.
static zend_never_inline zval *convertedCompoundDimSlot(zval *root, const zval *offset) {
    auto *table = Z_ARRVAL_P(root);
    zend_ulong index = 0;
    const bool empty = Z_TYPE_P(offset) <= IS_NULL;
    {
        Variant guard(root);
        switch (Z_TYPE_P(offset)) {
        case IS_TRUE:
        case IS_FALSE:
            index = Z_TYPE_P(offset) == IS_TRUE;
            break;
        case IS_DOUBLE:
            index = static_cast<zend_ulong>(zend_dval_to_lval_safe(Z_DVAL_P(offset)));
            break;
        case IS_RESOURCE:
            index = Z_RES_HANDLE_P(offset);
            zend_use_resource_as_offset(offset);
            break;
        case IS_NULL:
        case IS_UNDEF:
#if PHP_VERSION_ID >= 80500
            zend_error(E_DEPRECATED, "Using null as an array offset is deprecated, use an empty string instead");
#endif
            break;
        default:
            zend_illegal_container_offset(ZSTR_KNOWN(ZEND_STR_ARRAY), offset, BP_VAR_RW);
            return nullptr;
        }
        // Only the original owner and the guard may still hold the table.
        if (GC_REFCOUNT(table) != 2 || EG(exception)) {
            return nullptr;
        }
    }
    return empty ? compoundDimSlot(table, ZSTR_EMPTY_ALLOC()) : compoundDimSlot(table, index);
}

static zend_always_inline zval *compoundDimSlot(zval *root, const Variant &key) {
    const auto *offset = key.unwrap_ptr();
    if (Z_TYPE_P(offset) == IS_LONG) {
        return compoundDimSlot(Z_ARRVAL_P(root), static_cast<zend_ulong>(Z_LVAL_P(offset)));
    }
    if (Z_TYPE_P(offset) == IS_STRING) {
        return compoundDimSlot(Z_ARRVAL_P(root), Z_STR_P(offset));
    }
    return convertedCompoundDimSlot(root, offset);
}

static zend_always_inline zval *compoundDimSlot(zval *root, Int key) {
    return compoundDimSlot(Z_ARRVAL_P(root), static_cast<zend_ulong>(key));
}

template <DimUpdate Op>
static zend_never_inline void updateCounterSlow(Variant slot, Int step) {
    if constexpr (Op == DimUpdate::Increment) {
        ++slot;
    } else if constexpr (Op == DimUpdate::Decrement) {
        --slot;
    } else if constexpr (Op == DimUpdate::Add) {
        slot += step;
    } else {
        slot -= step;
    }
}

}  // namespace detail
}  // namespace php

// Key and RHS are independent snapshots. Only string/string concatenation
// can safely keep a writable bucket across the operation.
template <bool ExactString = false>
static zend_always_inline void typephp_concat_dim(php::Array &base, const php::Variant &key, php::Variant &rhs) {
    auto *root = base.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(root) == IS_ARRAY && (ExactString || key.isInt() || key.isString()))) {
        SEPARATE_ARRAY(root);
        zval *slot;
        if constexpr (ExactString) {
            auto *name = Z_STR_P(key.const_ptr());
            slot = php::detail::findDim(Z_ARRVAL_P(root), name);
            if (UNEXPECTED(!slot)) {
                slot = zend_undefined_index_write(Z_ARRVAL_P(root), name);
            }
        } else {
            slot = php::detail::compoundDimSlot(root, key);
        }
        if (UNEXPECTED(!slot)) {
            php::throwErrorIfOccurred();
            return;
        }
        if (EXPECTED(Z_TYPE_P(slot) == IS_STRING && rhs.isString())) {
            concat_function(slot, slot, rhs.ptr());
            php::throwErrorIfOccurred();
            return;
        }
    }
    // Conversion may reenter PHP and replace the table. Read by value,
    // then resolve the destination again for reference-aware assignment.
    auto current = php::copyValue(base.item(key, false));
    auto result = php::concat(current, rhs);
    base.item(key, true) = result;
}

template <typename Key>
static zend_always_inline zval *typephp_counter_slot(php::Array &base, const Key &key) {
    auto *root = base.ptr();
    return php::detail::exclusiveArray(root) ? php::detail::findDim(Z_ARRVAL_P(root), key) : nullptr;
}

struct TypePhpCounterStep {
    zval *slot;
    php::Int delta;
    bool post;
};

// Keep the left-to-right results of pre/post updates in local storage.
// Different keys may select the same slot. Nothing is written until every
// update and both levels of addition are known to stay in integer range.
template <size_t N>
static zend_always_inline bool typephp_accumulate_counters(php::Int &total, const TypePhpCounterStep (&steps)[N]) {
    if (EG(exception)) {
        return false;
    }
    php::Int values[N], sum = 0;
    for (size_t i = 0; i < N; ++i) {
        const auto &step = steps[i];
        if (!step.slot || Z_TYPE_P(step.slot) != IS_LONG) {
            return false;
        }
        auto previous = Z_LVAL_P(step.slot);
        for (size_t j = 0; j < i; ++j) {
            if (steps[j].slot == step.slot) {
                previous = values[j];
            }
        }
        if (php::detail::intAddOverflow(previous, step.delta, &values[i]) ||
            php::detail::intAddOverflow(sum, step.post ? previous : values[i], &sum)) {
            return false;
        }
    }
    if (php::detail::intAddOverflow(total, sum, &sum)) {
        return false;
    }
    for (size_t i = 0; i < N; ++i) {
        Z_LVAL_P(steps[i].slot) = values[i];
    }
    total = sum;
    return true;
}

// Return an independent snapshot at the original expression evaluation point.
template <bool Decrement, bool Post, typename Key>
static zend_always_inline php::Variant typephp_counter_value(php::Array &base, const Key &key) {
    if (!EG(exception)) {
        auto *slot = typephp_counter_slot(base, key);
        php::Int next;
        if (slot && Z_TYPE_P(slot) == IS_LONG &&
            !php::detail::intAddOverflow(Z_LVAL_P(slot), Decrement ? -1 : 1, &next)) {
            const auto result = Post ? Z_LVAL_P(slot) : next;
            Z_LVAL_P(slot) = next;
            return php::Variant(result);
        }
    }
    auto item = base.item(key, true);
    if constexpr (Post) {
        return Decrement ? item-- : item++;
    } else {
        return php::copyValue(Decrement ? --item : ++item);
    }
}

// Statement-only updates. The key is a simple local or literal and the
// native integer step is captured by value before any diagnostic can run.
template <php::DimUpdate Op, typename Key>
static zend_always_inline void typephp_update_dim(php::Variant &base, const Key &key, php::Int step = 1) {
    auto *root = base.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(root) != IS_ARRAY)) {
        return php::detail::updateCounterSlow<Op>(base.item(key, true), step);
    }
    SEPARATE_ARRAY(root);
    auto *slot = php::detail::compoundDimSlot(root, key);
    if (UNEXPECTED(!slot)) {
        php::throwErrorIfOccurred();
        return;
    }
    if (EXPECTED(Z_TYPE_P(slot) == IS_LONG)) {
        constexpr bool add = Op == php::DimUpdate::Increment || Op == php::DimUpdate::Add;
        zend_long result;
        const bool overflow = add ? php::detail::intAddOverflow(Z_LVAL_P(slot), step, &result)
                                  : php::detail::intSubOverflow(Z_LVAL_P(slot), step, &result);
        if (EXPECTED(!overflow)) {
            Z_LVAL_P(slot) = result;
            return;
        }
    }
    // References (including typed properties), coercion and overflow use
    // the existing PHPX operators on the original bucket.
    php::detail::updateCounterSlow<Op>(php::Variant(slot, php::zval_wrap(slot)), step);
}

namespace php {

// Used only in a fixed argument list for a resolved in-place builtin.
// Promote the actual slot, so Zend separates only real
// array owners. The temporary lives through the call (including unwinding).
class BuiltinArrayRef final {
    Array &value_;
    bool promoted_;

  public:
    explicit BuiltinArrayRef(Array &value) noexcept : value_(value), promoted_(Z_TYPE_P(value.ptr()) == IS_ARRAY) {}
    BuiltinArrayRef(const BuiltinArrayRef &) = delete;
    BuiltinArrayRef &operator=(const BuiltinArrayRef &) = delete;

    Variant arg() const {
        // A fresh argument has no previous binding to release. Retain the
        // real Zend reference for nested calls and aliases that outlive us.
        auto *slot = value_.ptr();
        if (EXPECTED(Z_TYPE_P(slot) == IS_ARRAY && !EG(exception))) {
            ZVAL_MAKE_REF(slot);
            return Variant(slot, Ctor::CopyRef);
        }
        return Variant(&value_);
    }

    ~BuiltinArrayRef() noexcept {
        auto *slot = value_.ptr();
        // Never break an existing alias, or one still held after re-entry.
        if (promoted_ && Z_ISREF_P(slot) && Z_REFCOUNT_P(slot) == 1) {
            ZVAL_UNREF(slot);
        }
    }
};

} // namespace php

enum class TypePhpArrayOp { Pop, Shift, Reset, End, Next, Prev, Current, Key };

namespace typephp_detail {

template <typename T>
static zend_never_inline php::Variant callArrayByReference(zend_function *fn, T &input) {
    if constexpr (std::is_same_v<T, php::Array>) {
        return php::call(fn, php::VarList{php::BuiltinArrayRef(input).arg()});
    } else {
        auto ref = input.toReference();
        return php::call(fn, php::VarList{&ref});
    }
}

} // namespace typephp_detail

template <TypePhpArrayOp Op, typename Resolve, typename T>
static inline php::Variant typephp_array_op(Resolve resolve, T &input) {
    constexpr bool reads = Op == TypePhpArrayOp::Current || Op == TypePhpArrayOp::Key;
    auto *slot = input.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_ARRAY)) {
        if constexpr (reads) {
            return php::call(resolve(), php::VarList{input});
        }
        return typephp_detail::callArrayByReference(resolve(), input);
    }
    if constexpr (Op == TypePhpArrayOp::Shift) {
        auto *table = Z_ARRVAL_P(slot);
        // Let Zend compact holes and update external iterator positions.
        if (UNEXPECTED(HT_HAS_ITERATORS(table) || (HT_IS_PACKED(table) && !HT_IS_WITHOUT_HOLES(table)))) {
            return typephp_detail::callArrayByReference(resolve(), input);
        }
    }
    if constexpr (!reads) {
        SEPARATE_ARRAY(slot);
    }
    auto *table = Z_ARRVAL_P(slot);
    if constexpr (Op == TypePhpArrayOp::Pop) {
        // Removing a dense scalar tail cannot run destructors. Let Zend
        // maintain its bucket bookkeeping and leave active iterators alone.
        const auto used = table->nNumUsed;
        if (EXPECTED(used && HT_IS_PACKED(table) && HT_IS_WITHOUT_HOLES(table) && !HT_HAS_ITERATORS(table)
                     && Z_TYPE(table->arPacked[used - 1]) == IS_LONG)) {
            auto *last = &table->arPacked[used - 1];
            const auto result = Z_LVAL_P(last);
            zend_hash_packed_del_val(table, last);
            if (table->nNextFreeElement == used) {
                --table->nNextFreeElement;
            }
            zend_hash_internal_pointer_reset(table);
            return php::Variant(result);
        }
    }
    if constexpr (Op == TypePhpArrayOp::Pop || Op == TypePhpArrayOp::Shift) {
        return php::fn::detail::takeArrayValue(table, Op == TypePhpArrayOp::Shift);
    } else if constexpr (Op == TypePhpArrayOp::Key) {
        php::Variant result;
        zend_hash_get_current_key_zval(table, result.ptr());
        return result;
    } else {
        if (zend_hash_num_elements(table) == 0) {
            return php::Variant(false);
        }
        if constexpr (Op == TypePhpArrayOp::Reset || Op == TypePhpArrayOp::End) {
            // After separation a live boundary bucket is already the answer.
            // Let Zend scan past holes when that boundary has been deleted.
            const uint32_t position = Op == TypePhpArrayOp::Reset ? 0 : table->nNumUsed - 1;
            const auto *entry = HT_IS_PACKED(table) ? &table->arPacked[position] : &table->arData[position].val;
            if (EXPECTED(!Z_ISUNDEF_P(entry))) {
                table->nInternalPointer = position;
                return php::Variant(entry);
            }
        }
        if constexpr (Op == TypePhpArrayOp::Reset) {
            zend_hash_internal_pointer_reset(table);
        } else if constexpr (Op == TypePhpArrayOp::End) {
            zend_hash_internal_pointer_end(table);
        } else if constexpr (Op == TypePhpArrayOp::Next) {
            zend_hash_move_forward(table);
        } else if constexpr (Op == TypePhpArrayOp::Prev) {
            zend_hash_move_backwards(table);
        }
        const auto *entry = zend_hash_get_current_data(table);
        return entry ? php::Variant(entry) : php::Variant(false);
    }
}

static inline php::Int typephp_array_push_integer(php::Array &input, php::Int value) {
    auto *root = input.unwrap_ptr();
    SEPARATE_ARRAY(root);
    auto *table = Z_ARRVAL_P(root);
    zval item;
    ZVAL_LONG(&item, value);
    if (EXPECTED(php::detail::tryAppendPacked(table, &item))) {
        return zend_hash_num_elements(table);
    }
    return php::fn::array_push(input, value);
}

// The compiler has already captured these expressions in PHP evaluation order.
template <size_t N>
static inline php::Int typephp_array_push_values(php::Array &input, php::VarList<N> &&values) {
    return php::fn::detail::array_push_impl(input, values.values_.data(), N);
}

template <typename Resolve, typename... Values>
static inline php::Int typephp_array_push(Resolve resolve, php::Variant &input, const Values &...values) {
    if (EXPECTED(input.isArray())) {
        return php::fn::array_push(input, values...);
    }
    auto ref = input.toReference();
    return php::call(resolve(), php::VarList{&ref, values...}).toInt();
}
