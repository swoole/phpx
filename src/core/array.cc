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

#include "phpx.h"
#include "typephp_array_literal.h"

BEGIN_EXTERN_C()
#include "zend_execute.h"
END_EXTERN_C()

#include "slice.h"

#include "zend_closures.h"

namespace {

int arrayDataCompare(Bucket *f, Bucket *s) {
    zval result;
    zval *first = &f->val;
    zval *second = &s->val;

    if (UNEXPECTED(Z_TYPE_P(first) == IS_INDIRECT)) {
        first = Z_INDIRECT_P(first);
    }
    if (UNEXPECTED(Z_TYPE_P(second) == IS_INDIRECT)) {
        second = Z_INDIRECT_P(second);
    }
    compare_function(&result, first, second);

    return Z_LVAL(result);
}

}  // namespace

namespace php {

Array toTypedArray(const Array &values,
                   bool string_keys,
                   TypedArrayValueType value_type,
                   zend_class_entry *value_class) {
    bool needs_copy = false;
    for (auto entry : values) {
        const bool widen = value_type == TypedArrayValueType::Float && entry.value.isInt();
        needs_copy |= entry.value.isReference() || widen;
        if (string_keys ? !entry.key.isString() : !entry.key.isInt()) {
            throwExceptionEx(zend_ce_type_error, 0,
                             "Typed array key must be %s, %s given",
                             string_keys ? "string" : "int", entry.key.typeStr());
        }
        const bool valid = [&]() {
            switch (value_type) {
                case TypedArrayValueType::Int: return entry.value.isInt();
                case TypedArrayValueType::Float: return entry.value.isFloat() || widen;
                case TypedArrayValueType::Bool: return entry.value.isBool();
                case TypedArrayValueType::String: return entry.value.isString();
                case TypedArrayValueType::Array: return entry.value.isArray();
                case TypedArrayValueType::Object:
                    return entry.value.isObject()
                        && (value_class == nullptr || instanceof_function(entry.value.ce(), value_class));
                case TypedArrayValueType::Any: return true;
            }
            return false;
        }();
        if (!valid) {
            throwExceptionEx(zend_ce_type_error, 0,
                             "Typed array value has incompatible type %s", entry.value.typeStr());
        }
    }
    if (!needs_copy) {
        return values;
    }
    // Ordinary Zend array duplication preserves shared references. Snapshot
    // each referenced element so an external write cannot invalidate the
    // checked type. Preserve sparse keys, insertion order and next index.
    auto result = Array::adoptArray(zend_array_dup(values.array()));
    zval *slot;
    ZEND_HASH_FOREACH_VAL(result.array(), slot) {
        if (Z_ISREF_P(slot)) {
            zval previous;
            ZVAL_COPY_VALUE(&previous, slot);
            ZVAL_COPY_DEREF(slot, &previous);
            zval_ptr_dtor(&previous);
        }
        if (value_type == TypedArrayValueType::Float && Z_TYPE_P(slot) == IS_LONG) {
            const auto number = static_cast<double>(Z_LVAL_P(slot));
            ZVAL_DOUBLE(slot, number);
        }
    }
    ZEND_HASH_FOREACH_END();
    return result;
}

void Array::sort(bool renumber) {
    auto zarr = unwrap_ptr();
    SEPARATE_ARRAY(zarr);
    zend_hash_sort(Z_ARRVAL_P(zarr), arrayDataCompare, renumber);
    throwErrorIfOccurred();
}

Array Array::slice(Int offset, Int length, bool preserve_keys) {
    if (!detail::prepareSlice(offset, length, count())) {
        return {};
    }

    zend_string *string_key;
    zend_ulong num_key;
    zval *entry;

    zval return_value;
    array_init_size(&return_value, (uint32_t) length);

    auto zarr = unwrap_ptr();
    /* Start at the beginning and go until we hit offset */
    size_t pos = 0;
    const size_t end = static_cast<size_t>(offset) + static_cast<size_t>(length);
    if (!preserve_keys && (Z_ARRVAL_P(zarr)->u.flags & HASH_FLAG_PACKED)) {
        zend_hash_real_init(Z_ARRVAL_P(&return_value), true);
        ZEND_HASH_FILL_PACKED(Z_ARRVAL_P(&return_value)) {
            ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(zarr), entry) {
                pos++;
                if (pos <= offset) {
                    continue;
                }
                if (pos > end) {
                    break;
                }
                ZEND_HASH_FILL_ADD(entry);
                zval_add_ref(entry);
            }
            ZEND_HASH_FOREACH_END();
        }
        ZEND_HASH_FILL_END();
    } else {
        ZEND_HASH_FOREACH_KEY_VAL(Z_ARRVAL_P(zarr), num_key, string_key, entry) {
            pos++;
            if (pos <= offset) {
                continue;
            }
            if (pos > end) {
                break;
            }

            if (string_key) {
                entry = zend_hash_add_new(Z_ARRVAL_P(&return_value), string_key, entry);
            } else {
                if (preserve_keys) {
                    entry = zend_hash_index_add_new(Z_ARRVAL_P(&return_value), num_key, entry);
                } else {
                    entry = zend_hash_next_index_insert_new(Z_ARRVAL_P(&return_value), entry);
                }
            }
            zval_add_ref(entry);
        }
        ZEND_HASH_FOREACH_END();
    }
    return Array(&return_value, Ctor::Move);
}

// Insert into an array that is known to be freshly allocated: it is not shared,
// so unwrapping/separation is unnecessary. The value is copied before the
// update so a bucket borrowed from this array stays valid (see Array::set()).
static void updateFreshStringKey(zend_array *ht, zend_string *key, const Variant &v) {
    zval copied;
    ZVAL_COPY(&copied, v.direct_ptr());
    zend_symtable_update(ht, key, &copied);
}

static void updateFreshIntKey(zend_array *ht, zend_ulong index, const Variant &v) {
    zval copied;
    ZVAL_COPY(&copied, v.direct_ptr());
    zend_hash_index_update(ht, index, &copied);
}


// The copyFrom() helpers below only fill fresh constructor storage. Assignment
// builds a replacement first, so the separation-free writers are safe.
void Array::copyFrom(const StdStrKeyMap &list) {
    auto ht = Z_ARRVAL_P(unwrap_ptr());
    for (const auto &kv : list) {
        String key(kv.first);
        updateFreshStringKey(ht, key.str(), kv.second);
    }
}

void Array::copyFrom(const StrKeyMap &list) {
    auto ht = Z_ARRVAL_P(unwrap_ptr());
    for (const auto &kv : list) {
        updateFreshStringKey(ht, kv.first, kv.second);
    }
}

void Array::copyFrom(const IntKeyMap &list) {
    auto ht = Z_ARRVAL_P(unwrap_ptr());
    for (const auto &kv : list) {
        updateFreshIntKey(ht, static_cast<zend_ulong>(kv.first), kv.second);
    }
}

Array::Array(const ArrayList &list) {
    initArray(&val, list.size());
    if (list.size() == 0) {
        return;
    }
    // Fill fresh, preallocated constructor storage.
    // Copy the same zvals as append(), including explicit references, while
    // filling consecutive packed slots without per-item mutation dispatch.
    auto *ht = Z_ARRVAL(val);
    zend_hash_real_init(ht, true);
    ZEND_HASH_FILL_PACKED(ht) {
        for (const auto &value : list) {
            zval copied;
            ZVAL_COPY(&copied, value.direct_ptr());
            ZEND_HASH_FILL_ADD(&copied);
        }
    } ZEND_HASH_FILL_END();
}

Array::Array(const StrKeyMap &list) {
    initArray(&val, list.size());
    copyFrom(list);
}

Array detail::arrayFromStringEntries(detail::StringKeyValueCapture *entries, size_t count) {
    Array result(count);
    zend_array *table = result.array();
    for (size_t i = 0; i < count; ++i) {
        auto &entry = entries[i];
        // Captures own their values. Transfer that ownership to the new table
        // without incrementing and then decrementing each payload refcount.
        zval *value = entry.value.value.ptr();
        zend_symtable_update(table, entry.key, value);
        ZVAL_NULL(value);
        throwErrorIfOccurred();
    }
    return result;
}

Array::Array(const StdStrKeyMap &list) {
    initArray(&val, list.size());
    copyFrom(list);
}

Array::Array(const IntKeyMap &list) {
    initArray(&val, list.size());
    copyFrom(list);
}

Array &Array::operator=(const ArrayList &list) {
    // A list element can borrow a bucket from *this. Capture all values before
    // releasing the old array, then retain ordinary reference assignment rules.
    Array replacement(list);
    Variant::operator=(std::move(replacement));
    return *this;
}

Array &Array::operator=(const StrKeyMap &list) {
    // Map values can borrow buckets from *this: build first, then replace.
    Array replacement(list);
    Variant::operator=(std::move(replacement));
    return *this;
}

Array &Array::operator=(const StdStrKeyMap &list) {
    // Map values can borrow buckets from *this: build first, then replace.
    Array replacement(list);
    Variant::operator=(std::move(replacement));
    return *this;
}

Array &Array::operator=(const IntKeyMap &list) {
    // Map values can borrow buckets from *this: build first, then replace.
    Array replacement(list);
    Variant::operator=(std::move(replacement));
    return *this;
}

void Array::set(const Variant &key, const Variant &v) {
    if (UNEXPECTED(key.isArray() || key.isObject())) {
        throwExceptionEx(zend_ce_type_error, 0, "Illegal offset type");
    }
    if (key.isNull()) {
        append(v);
    } else if (key.isInt() || UNEXPECTED(key.isBool() || key.isFloat() || key.isResource())) {
        set(key.toInt(), v);
    } else {
        auto skey = key.toString();
        set(skey.str(), v);
    }
}

void Array::set(zend_string *str_key, const Variant &v) {
    // v may borrow a bucket from this array. Converting packed storage to a
    // mixed HashTable, separating it, or growing it can invalidate that bucket
    // before Zend copies pData. updateFreshStringKey() snapshots the zval while
    // the source is still stable.
    auto zarr = unwrap_ptr();
    SEPARATE_ARRAY(zarr);
    updateFreshStringKey(Z_ARRVAL_P(zarr), str_key, v);
    throwErrorIfOccurred();
}

void Array::set(zend_ulong i, const Variant &v) {
    auto zarr = unwrap_ptr();
    SEPARATE_ARRAY(zarr);
    updateFreshIntKey(Z_ARRVAL_P(zarr), i, v);
    throwErrorIfOccurred();
}

// Use Zend's assignment primitive so references into typed properties retain
// their type sources, and install the new value before releasing an old value
// whose destructor can reenter PHP and replace the array.
static void assignIntegerSlot(zval *slot, Int value) {
    zval replacement;
    ZVAL_LONG(&replacement, value);
    const auto *execute_data = EG(current_execute_data);
    // Assignment follows the executing function's policy, rather than the
    // policy of its caller used for argument coercion.
    const bool strict = execute_data == nullptr || execute_data->func == nullptr
        || ZEND_CALL_USES_STRICT_TYPES(execute_data);
    zend_assign_to_variable(slot, &replacement, IS_TMP_VAR, strict);
    throwErrorIfOccurred();
}

void Array::assignInteger(Int key, Int value) {
    zval *root = unwrap_ptr();
    SEPARATE_ARRAY(root);
    zval *slot;
    ZEND_HASH_INDEX_LOOKUP(Z_ARRVAL_P(root), static_cast<zend_ulong>(key), slot);
    assignIntegerSlot(slot, value);
}

void Array::assignInteger(const String &key, Int value) {
    zval *root = unwrap_ptr();
    SEPARATE_ARRAY(root);
    zend_ulong index;
    zval *slot;
    if (ZEND_HANDLE_NUMERIC(key.str(), index)) {
        ZEND_HASH_INDEX_LOOKUP(Z_ARRVAL_P(root), index, slot);
    } else {
        slot = zend_hash_lookup(Z_ARRVAL_P(root), key.str());
    }
    assignIntegerSlot(slot, value);
}

static bool captureArrayPresence(zval *value, Variant &result) {
    // Compute presence before overwriting result: releasing its old value may
    // reenter PHP and invalidate the source bucket. copyFrom() copies the
    // fetched value before releasing the destination's old value.
    const bool present = zval_is_set(value);
    if (EXPECTED(!result.isIndirect() && !result.isReference())) {
        zval old;
        ZVAL_COPY_VALUE(&old, result.ptr());
        if (present) {
            ZVAL_COPY(result.ptr(), unwrap_zval(value));
        } else {
            ZVAL_NULL(result.ptr());
        }
        zval_ptr_dtor(&old);
        throwErrorIfOccurred();
    } else {
        zval missing;
        ZVAL_NULL(&missing);
        result = present ? value : &missing;
    }
    return present;
}

// Keep the existing exported boolean entry points for already-built clients.
bool Array::issetValue(Int key) const {
    return zval_is_set(zend_hash_index_find(array(), static_cast<zend_ulong>(key)));
}

bool Array::issetValue(const String &key) const {
    return zval_is_set(zend_symtable_find(array(), key.str()));
}

bool Array::issetValue(Int key, Variant &result) const {
    return captureArrayPresence(zend_hash_index_find(array(), static_cast<zend_ulong>(key)), result);
}

bool Array::issetValue(const String &key, Variant &result) const {
    return captureArrayPresence(zend_symtable_find(array(), key.str()), result);
}

bool Array::issetStringKey(zend_string *key, Variant &result) const {
    return captureArrayPresence(zend_hash_find(array(), key), result);
}

static Int integerOrDefault(zval *value, Int fallback) {
    if (!zval_is_set(value)) {
        return fallback;
    }
    ZVAL_DEREF(value);
    if (EXPECTED(Z_TYPE_P(value) == IS_LONG)) {
        return Z_LVAL_P(value);
    }
    Int result;
    {
        // Conversion can invoke PHP (notably an object's cast handler). Hold
        // the source value even if that code unsets or replaces its array.
        Variant snapshot(value);
        result = snapshot.toInt();
    }
    throwErrorIfOccurred();
    return result;
}

Int Array::getInteger(Int key, Int fallback) const {
    return integerOrDefault(zend_hash_index_find(array(), static_cast<zend_ulong>(key)), fallback);
}

Int Array::getInteger(const String &key, Int fallback) const {
    return integerOrDefault(zend_symtable_find(array(), key.str()), fallback);
}

Int Array::getIntegerStringKey(zend_string *key, Int fallback) const {
    return integerOrDefault(zend_hash_find(array(), key), fallback);
}

void Array::setValue(const Variant &key, const Variant &v) {
    Variant value(v.direct_ptr());
    set(key, value);
}

namespace {

struct PendingAppendValue {
    zval value;

    ~PendingAppendValue() {
        if (Z_REFCOUNTED(value)) {
            zval_ptr_dtor(&value);
        }
    }

    void release() noexcept {
        ZVAL_UNDEF(&value);
    }
};

template <bool Dereference>
static zend_always_inline void appendCopiedValue(Array &target, const Variant &source) {
    const zval *input = source.direct_ptr();
    ZVAL_DEINDIRECT(input);
    if constexpr (Dereference) {
        ZVAL_DEREF(input);
    }
    PendingAppendValue pending;
    // Capture before separation or growth: input may be borrowed from target.
    ZVAL_COPY(&pending.value, input);
    detail::appendArrayValue(target.unwrap_ptr(), &pending.value);
    pending.release();
}

static zend_always_inline void appendMovedValue(Array &target, Variant &source) {
    // Compare storage slots, including an indirect receiver of source itself.
    // Keep self-append as a copy so moving cannot erase the receiver's array.
    if (UNEXPECTED(target.direct_ptr() == source.ptr())) {
        appendCopiedValue<false>(target, source);
        return;
    }
    PendingAppendValue pending;
    if (UNEXPECTED(source.isIndirect())) {
        ZVAL_COPY(&pending.value, source.direct_ptr());
    } else {
        ZVAL_COPY_VALUE(&pending.value, source.ptr());
    }
    *source.ptr() = {};
    detail::appendArrayValue(target.unwrap_ptr(), &pending.value);
    pending.release();
}

}  // namespace

void Array::appendValue(const Variant &v) {
    appendCopiedValue<true>(*this, v);
}

void Array::appendValue(Variant &&v) {
    if (UNEXPECTED(v.isReference()) || UNEXPECTED(v.isIndirect())) {
        appendCopiedValue<true>(*this, v);
    } else {
        appendMovedValue(*this, v);
    }
}

void Array::append(const Variant &v) {
    appendCopiedValue<false>(*this, v);
}

void Array::append(Variant &&v) {
    appendMovedValue(*this, v);
}

Variant Array::get(const Variant &key) const {
    if (UNEXPECTED(key.isArray() || key.isObject())) {
        throwExceptionEx(zend_ce_type_error, 0, "Illegal offset type");
    }
    if (key.isInt() || UNEXPECTED(key.isBool() || key.isFloat() || key.isResource())) {
        return get(static_cast<zend_ulong>(key.toInt()));
    }

    auto str_key = key.toString();
    return get(str_key.str());
}

bool Array::del(zend_ulong index) {
    auto zarr = unwrap_ptr();
    SEPARATE_ARRAY(zarr);
    const bool deleted = zend_hash_index_del(Z_ARRVAL_P(zarr), index) == SUCCESS;
    throwErrorIfOccurred();
    return deleted;
}

bool Array::del(const Variant &key) {
    if (UNEXPECTED(key.isArray() || key.isObject())) {
        throwExceptionEx(zend_ce_type_error, 0, "Illegal offset type");
    }
    if (key.isInt() || UNEXPECTED(key.isBool() || key.isFloat() || key.isResource())) {
        return del(key.toInt());
    } else {
        auto zarr = unwrap_ptr();
        SEPARATE_ARRAY(zarr);
        auto skey = key.toString();
        const bool deleted = zend_symtable_del(Z_ARRVAL_P(zarr), skey.str()) == SUCCESS;
        throwErrorIfOccurred();
        return deleted;
    }
}

String Array::join(const String &delim) {
    zval retval;
    ZVAL_UNDEF(&retval);
    php_implode(delim.str(), HASH_OF(unwrap_ptr()), &retval);
    if (UNEXPECTED(EG(exception) != nullptr)) {
        if (!Z_ISUNDEF(retval)) {
            zval_ptr_dtor(&retval);
        }
        throwErrorIfOccurred();
        return {};
    }
    return String(&retval, Ctor::Move);
}

void Array::merge(const Array &source) {
    auto zarr = unwrap_ptr();
    SEPARATE_ARRAY(zarr);
    php_array_merge(Z_ARRVAL_P(zarr), source.array());
    throwErrorIfOccurred();
}

void Array::mergeReferences(Array &source) {
    if (UNEXPECTED(this == &source)) {
        Array copy(source);
        mergeReferences(copy);
        return;
    }

    // PHP separates the unpacked array before turning its elements into
    // references. This is observable when the source has a COW sibling:
    // $copy = $source; byRef(...$source) changes $source, not $copy.
    auto source_zarr = source.unwrap_ptr();
    SEPARATE_ARRAY(source_zarr);

    zend_string *key;
    zval *value;
    ZEND_HASH_FOREACH_STR_KEY_VAL(Z_ARRVAL_P(source_zarr), key, value) {
        if (!Z_ISREF_P(value)) {
            ZVAL_MAKE_REF(value);
        }
        Variant reference(value, Ctor::CopyRef);
        if (key != nullptr) {
            set(key, reference);
        } else {
            append(reference);
        }
    }
    ZEND_HASH_FOREACH_END();
}

Variant ArrayIterator::key() const {
    if (HT_IS_PACKED(array_)) {
        return (zend_long) idx_;
    } else {
        auto *bucket = HT_HASH_TO_BUCKET(array_, idx_);
        if (bucket->key) {
            return {bucket->key};
        } else {
            return {static_cast<zend_long>(bucket->h)};
        }
    }
}

Reference ArrayIterator::valueRef() {
    Variant value(current(), Ctor::Indirect);
    return value.toReference();
}

void ArrayIterator::skipUndefBucket() {
    while (idx_ < array_->nNumUsed) {
        zval *cur = current();
        if (!cur || Z_TYPE_P(cur) == IS_UNDEF) {
            ++idx_;
            continue;
        }
        break;
    }
}

void ArrayIterator::skipUndefBucketBackwards() {
    while (idx_ < array_->nNumUsed) {
        zval *cur = current();
        if (!cur || Z_TYPE_P(cur) == IS_UNDEF) {
            if (idx_ == 0) {
                idx_ = array_->nNumUsed;
                break;
            }
            --idx_;
            continue;
        }
        break;
    }
}

ArrayItem::ArrayItem(Array &_array, zend_ulong _index)
    : array_(_array), index_(_index), key_(nullptr) {
    auto zv = zend_hash_index_find(array_.array(), index_);
    if (zv) {
        ZVAL_INDIRECT(&val, zv);
    }
}

ArrayItem::ArrayItem(Array &_array, const String &_key)
    : array_(_array), index_(0), key_(zend_string_copy(_key.str())) {
    auto zv = zend_symtable_find(array_.array(), key_);
    if (zv) {
        ZVAL_INDIRECT(&val, zv);
    }
}

ArrayItem::ArrayItem(const ArrayItem &other)
    : Variant(other), array_(other.array_), index_(other.index_),
      key_(other.key_ ? zend_string_copy(other.key_) : nullptr) {}

ArrayItem::ArrayItem(ArrayItem &&other) noexcept
    : Variant(std::move(other)), array_(other.array_), index_(other.index_), key_(other.key_) {
    other.key_ = nullptr;
}

ArrayItem::~ArrayItem() {
    if (key_) {
        zend_string_release(key_);
    }
}

ArrayItem &ArrayItem::operator=(const Variant &v) {
    zval copied;
    zval_copy(&copied, v.direct_ptr());

    auto zarr = array_.unwrap_ptr();
    SEPARATE_ARRAY(zarr);
    zend_array *ht = Z_ARR_P(zarr);
    zval *new_zv;
    if (key_) {
        new_zv = zend_symtable_find(ht, key_);
    } else {
        new_zv = zend_hash_index_find(ht, index_);
    }
    if (new_zv != nullptr) {
        Variant target(new_zv, Z_ISREF_P(new_zv) ? Ctor::CopyRef : Ctor::Indirect);
        target.copyFrom(&copied);
        zval_ptr_dtor(&copied);
    } else if (key_) {
        new_zv = zend_symtable_update(ht, key_, &copied);
    } else {
        new_zv = zend_hash_index_update(ht, index_, &copied);
    }
    ZVAL_INDIRECT(&val, new_zv);

    return *this;
}

static String to_array_lower{ZEND_STRL("toarray"), true};

Array toArray(const Variant &v) {
    zval result;
    zval *expr = NO_CONST_V(v);

    if (v.isArray()) {
        return Array(expr);
    }

    if (Z_TYPE_P(expr) != IS_OBJECT || Z_OBJCE_P(expr) == zend_ce_closure) {
        if (Z_TYPE_P(expr) != IS_NULL) {
            ZVAL_ARR(&result, zend_new_array(1));
            expr = zend_hash_index_add_new(Z_ARRVAL(result), 0, expr);
            if (IS_CONST == IS_CONST) {
                if (UNEXPECTED(Z_OPT_REFCOUNTED_P(expr))) Z_ADDREF_P(expr);
            } else {
                if (Z_OPT_REFCOUNTED_P(expr)) Z_ADDREF_P(expr);
            }
        } else {
            ZVAL_EMPTY_ARRAY(&result);
        }
    } else if (Variant obj(expr), ret; callKeywordMethod(obj, to_array_lower, MAY_BE_ARRAY, "array", ret)) {
        return Array(ret.unwrap_ptr());
    } else if (Z_OBJ_P(expr)->properties == NULL && Z_OBJ_HT_P(expr)->get_properties_for == NULL &&
               Z_OBJ_HT_P(expr)->get_properties == zend_std_get_properties) {
        /* Optimized version without rebuilding properties HashTable */
        ZVAL_ARR(&result, zend_std_build_object_properties_array(Z_OBJ_P(expr)));
    } else {
        HashTable *obj_ht = zend_get_properties_for(expr, ZEND_PROP_PURPOSE_ARRAY_CAST);
        if (obj_ht) {
            /* fast copy */
            ZVAL_ARR(&result,
                     zend_proptable_to_symtable(
                         obj_ht,
                         (Z_OBJCE_P(expr)->default_properties_count ||
                          Z_OBJ_P(expr)->handlers != &std_object_handlers || GC_IS_RECURSIVE(obj_ht))));
            zend_release_properties(obj_ht);
        } else {
            ZVAL_EMPTY_ARRAY(&result);
        }
    }
    return Array(&result, Ctor::Move);
}
Array Array::allocateWithCapacity(size_t capacity) {
    return Array(capacity);
}

}  // namespace php
