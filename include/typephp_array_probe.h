#pragma once

#include <phpx_helper.h>
#include <std/array.h>
#include <algorithm>
#include <tuple>

namespace php::detail {

// Only native integers and String storage reach these overloads. Preserve
// Zend's treatment of canonical decimal strings as integer keys.
static inline zval *findDim(HashTable *table, Int key) {
    if (HT_IS_PACKED(table)) {
        const auto index = static_cast<zend_ulong>(key);
        if (index >= table->nNumUsed || Z_TYPE(table->arPacked[index]) == IS_UNDEF) {
            return nullptr;
        }
        return &table->arPacked[index];
    }
    return zend_hash_index_find(table, static_cast<zend_ulong>(key));
}

static inline zval *findDim(HashTable *table, const String &key);

// A failed probe has not invoked user code. Replay both calls for magic
// properties, conversions, warnings and overflow.
template <typename Key, typename Fallback, typename Cache = std::nullptr_t>
inline Variant sumColumn(const Array &rows, const Key &key, Fallback fallback, Cache cache = nullptr) {
    if (UNEXPECTED(!rows.isArray())) {
        return fallback();
    }
    Int sum = 0;
    zval *row;
    ZEND_HASH_FOREACH_VAL(rows.array(), row) {
        ZVAL_DEREF(row);
        const zval *field;
        if (Z_TYPE_P(row) == IS_ARRAY) {
            field = findDim(Z_ARRVAL_P(row), key);
        } else if constexpr (std::is_pointer_v<Cache>) {
            field = cache->columnInteger(row, key);
            if (!field) {
                return fallback();
            }
        } else {
            return fallback();
        }
        if (field) {
            ZVAL_DEREF(field);
            if (UNEXPECTED(Z_TYPE_P(field) != IS_LONG || intAddOverflow(sum, Z_LVAL_P(field), &sum))) {
                return fallback();
            }
        }
    } ZEND_HASH_FOREACH_END();
    return sum;
}

// A loose comparison can still use the integer path until the first
// non-integer. No earlier comparison could have run user code.
template <bool StringNeedle = false, typename Needle>
inline Array keysForScalarValue(const Array &source, Needle needle, bool strict = true) {
    if (UNEXPECTED(!source.isArray())) {
        return fn::array_keys_filter(source, needle, strict);
    }
    zend_array *result = nullptr;
    zend_ulong index;
    zend_string *key;
    zval *entry;
    ZEND_HASH_FOREACH_KEY_VAL(source.array(), index, key, entry) {
        ZVAL_DEREF(entry);
        constexpr bool text = std::is_same_v<Needle, String>;
        if (Z_TYPE_P(entry) != (text ? IS_STRING : IS_LONG)) {
            if (strict) {
                continue;
            }
            if (result) {
                zend_array_destroy(result);
            }
            if constexpr (StringNeedle) {
                return fn::array_keys_filter(source, php::toString(needle), false);
            }
            return fn::array_keys_filter(source, needle, false);
        }
        if constexpr (text) {
            if (!(strict ? zend_string_equals(needle.str(), Z_STR_P(entry))
                         : zend_fast_equal_strings(needle.str(), Z_STR_P(entry)))) {
                continue;
            }
        } else if (Z_LVAL_P(entry) != needle) {
            continue;
        }
        if (!result) {
            result = zend_new_array(0);
        }
        zval value;
        if (key) {
            ZVAL_STR_COPY(&value, key);
        } else {
            ZVAL_LONG(&value, static_cast<Int>(index));
        }
        zend_hash_next_index_insert_new(result, &value);
    } ZEND_HASH_FOREACH_END();
    return result ? Array::adoptArray(result) : Array::emptyValue();
}

template <bool StringNeedle = false>
inline Array keysForIntegerValue(const Array &source, Int needle, bool strict = true) {
    return keysForScalarValue<StringNeedle>(source, needle, strict);
}

// Validate the entire input before calling user code. Falling back after
// a partial traversal could replay diagnostics or observe changed references.
inline zend_array *integerCallbackInput(const Array &source) {
    if (UNEXPECTED(!source.isArray())) {
        return nullptr;
    }
    auto *table = source.array();
    zval *entry;
    ZEND_HASH_FOREACH_VAL(table, entry) {
        if (UNEXPECTED(Z_TYPE_P(entry) != IS_LONG)) {
            return nullptr;
        }
    } ZEND_HASH_FOREACH_END();
    return table;
}

template <typename Reducer, typename Fallback>
inline Variant reduceIntegers(const Array &source, Int initial, Reducer reducer, Fallback fallback) {
    auto *table = integerCallbackInput(source);
    if (UNEXPECTED(!table)) {
        return fallback();
    }
    Array snapshot(source.unwrap_ptr());
    Variant carry(initial);
    zval *entry;
    ZEND_HASH_FOREACH_VAL(table, entry) {
        carry = reducer(std::move(carry), Variant(Z_LVAL_P(entry)));
    } ZEND_HASH_FOREACH_END();
    return carry;
}

template <typename Predicate, typename Fallback>
inline Int countFilteredIntegers(const Array &source, Predicate predicate, Fallback fallback) {
    auto *table = integerCallbackInput(source);
    if (UNEXPECTED(!table)) {
        return fallback();
    }
    zval *entry;
    // Numeric conversion diagnostics can re-enter PHP and replace source.
    Array snapshot(source.unwrap_ptr());
    Int count = 0;
    ZEND_HASH_FOREACH_VAL(table, entry) {
        count += php::toBool(predicate(Variant(Z_LVAL_P(entry))));
    } ZEND_HASH_FOREACH_END();
    return count;
}

// Plain literal keys can match the first bucket by identity on reads and writes.
static inline Bucket *firstStringBucket(HashTable *table, zend_string *key) {
    if (HT_IS_PACKED(table) || table->nNumOfElements == 0) {
        return nullptr;
    }
    const zend_ulong hash = zend_string_hash_val(key);
    const uint32_t index = HT_HASH(table, static_cast<uint32_t>(hash) | table->nTableMask);
    return index == HT_INVALID_IDX ? nullptr : HT_HASH_TO_BUCKET(table, index);
}

// Literal keys proven non-numeric by the compiler.
static inline zval *findDim(HashTable *table, zend_string *key) {
    auto *bucket = firstStringBucket(table, key);
    if (!bucket) {
        return nullptr;
    }
    if (bucket->key == key) {
        return &bucket->val;
    }
    if (bucket->h != ZSTR_H(key) && Z_NEXT(bucket->val) == HT_INVALID_IDX) {
        return nullptr;
    }
    return zend_hash_find_known_hash(table, key);
}

// Preserve symtable semantics before using the same first-bucket probe
// as a literal. Only canonical decimal strings become integer offsets.
static inline zval *findStringOffset(HashTable *table, zend_string *name) {
    zend_ulong index;
    if (ZEND_HANDLE_NUMERIC(name, index)) {
        return findDim(table, static_cast<Int>(index));
    }
    return findDim(table, name);
}

static inline zval *findDim(HashTable *table, const String &key) {
    return findStringOffset(table, key.str());
}

// Only for a read-only local: keeping this table alive must not postpone
// destruction of values that array_keys() itself would never retain.
class ArrayKeysIterator {
    Variant owner_;
    uint32_t position_ = 0;
    uint32_t ordinal_ = 0;

    bool advance() {
        auto *table = owner_.array();
        while (position_ < table->nNumUsed) {
            const auto i = position_++;
            if (HT_IS_WITHOUT_HOLES(table) ||
                (HT_IS_PACKED(table) ? Z_TYPE(table->arPacked[i]) : Z_TYPE(table->arData[i].val)) != IS_UNDEF) {
                return true;
            }
        }
        return false;
    }

    // Neither a key nor its ordinal can contain a reference. The previous
    // target can, and replacing an object may invoke a destructor.
    static void bind(Variant &target, const zval *value) {
        auto *slot = target.ptr();
        if (EXPECTED(Z_TYPE_P(slot) <= IS_STRING)) {
            auto *old = Z_TYPE_P(slot) == IS_STRING ? Z_STR_P(slot) : nullptr;
            ZVAL_COPY(slot, value);
            if (old) {
                zend_string_release(old);
            }
        } else {
            target = value;
        }
    }

  public:
    explicit ArrayKeysIterator(const Array &source) : owner_(source) {}

    bool nextKey(Variant &index) {
        if (!advance()) {
            return false;
        }
        zval value;
        ZVAL_LONG(&value, static_cast<Int>(ordinal_++));
        bind(index, &value);
        return true;
    }

    void assignCurrentValue(Variant &target) const {
        const auto i = position_ - 1;
        auto *table = owner_.array();
        zval key;
        if (HT_IS_PACKED(table)) {
            ZVAL_LONG(&key, static_cast<Int>(i));
        } else {
            const auto &bucket = table->arData[i];
            if (bucket.key) {
                ZVAL_STR(&key, bucket.key);
            } else {
                ZVAL_LONG(&key, static_cast<Int>(bucket.h));
            }
        }
        bind(target, &key);
    }

    bool nextPackedValue(Variant &target) {
        if (!advance()) {
            return false;
        }
        assignCurrentValue(target);
        return true;
    }

    bool nextKeyValue(Variant &index, Variant &target) {
        if (!nextKey(index)) {
            return false;
        }
        assignCurrentValue(target);
        return true;
    }
};

// array_map and array_filter invoke user callbacks in weak argument mode.
// Convert a dereferenced copy so filtering still returns the original values.
template <uint32_t Mask>
inline Variant arrayCallbackArgument(uint32_t index) {
    auto value = php::copyValue(php::getCallArgView(index));
    if (UNEXPECTED(((1u << Z_TYPE_P(value.ptr())) & Mask) == 0)) {
        // The generated parameter check reports a failed conversion.
        zend_verify_scalar_type_hint(Mask, value.ptr(), false, false);
        php::throwErrorIfOccurred();
    }
    return value;
}

// Only a compiler-verified arithmetic leaf is callable here. Validate the
// complete input before invoking it, retaining PHP's weak conversions on a miss.
template <typename Project, typename Fallback>
inline Array mapIntegerValues(const zval *source, Project project, Fallback fallback) {
    if (!source || Z_TYPE_P(source) != IS_ARRAY || EG(exception)) {
        return fallback();
    }
    Array snapshot(source);
    auto *table = integerCallbackInput(snapshot);
    if (!table) {
        return fallback();
    }
    zval *entry;
    auto result = Array::adoptArray(zend_new_array(zend_hash_num_elements(table)));
    zend_string *key;
    zend_ulong index;
    ZEND_HASH_FOREACH_KEY_VAL(table, index, key, entry) {
        zval mapped;
        ZVAL_LONG(&mapped, project(Z_LVAL_P(entry)));
        if (key) {
            zend_hash_add_new(result.array(), key, &mapped);
        } else {
            zend_hash_index_add_new(result.array(), index, &mapped);
        }
    } ZEND_HASH_FOREACH_END();
    return result;
}

enum class FilterResult { Values, Keys, Count, Column };

// The compiler supplies a pure predicate. A negative result means the
// original PHP expression must handle a conversion, warning or callback.
template <FilterResult Mode, typename Predicate, typename Fallback, typename Key = Int>
inline auto filterRows(const Array &source, Predicate accept, Fallback fallback, const Key &column = 0) {
    if (source.isArray()) {
        std::conditional_t<Mode == FilterResult::Count, Int, Array> output{};
        bool valid = true;
        zend_ulong index;
        zend_string *key;
        zval *item;
        ZEND_HASH_FOREACH_KEY_VAL(source.array(), index, key, item) {
            const int keep = accept(item);
            if (UNEXPECTED(keep < 0)) {
                valid = false;
                break;
            }
            if (!keep) {
                continue;
            }
            if constexpr (Mode == FilterResult::Count) {
                ++output;
            } else {
                zval value;
                if constexpr (Mode == FilterResult::Keys) {
                    if (key) {
                        ZVAL_STR_COPY(&value, key);
                    } else {
                        ZVAL_LONG(&value, static_cast<Int>(index));
                    }
                } else if constexpr (Mode == FilterResult::Column) {
                    if (UNEXPECTED(Z_TYPE_P(item) != IS_ARRAY)) {
                        valid = false;
                        break;
                    }
                    auto *field = findDim(Z_ARRVAL_P(item), column);
                    if (!field) {
                        continue;
                    }
                    if (UNEXPECTED(Z_TYPE_P(field) >= IS_REFERENCE)) {
                        valid = false;
                        break;
                    }
                    ZVAL_COPY(&value, field);
                } else {
                    ZVAL_COPY(&value, item);
                }
                zend_hash_next_index_insert_new(output.array(), &value);
            }
        } ZEND_HASH_FOREACH_END();
        if (valid) {
            return output;
        }
    }
    // Release partially collected values before invoking the original callback.
    return fallback();
}

template <typename Project, typename Fallback>
inline Variant sumMappedIntegers(const Array &source, Project project, Fallback fallback) {
    if (UNEXPECTED(!source.isArray())) {
        return fallback();
    }
    Int sum = 0;
    zval *item;
    ZEND_HASH_FOREACH_VAL(source.array(), item) {
        Int mapped;
        if (UNEXPECTED(!project(item, mapped) || intAddOverflow(sum, mapped, &sum))) {
            return fallback();
        }
    } ZEND_HASH_FOREACH_END();
    return sum;
}

// A missing bucket is a definitive miss. A non-array requires the original
// walker (string offsets, ArrayAccess), before any user code has executed.
template <typename Key, typename... Rest>
static inline const zval *probeDim(const zval *base, const Key &key, const Rest &...rest) {
    if (UNEXPECTED(Z_TYPE_P(base) != IS_ARRAY)) {
        return nullptr;
    }
    const zval *value;
    if constexpr (std::is_same_v<Key, Variant>) {
        const auto *offset = key.unwrap_ptr();
        if (Z_TYPE_P(offset) == IS_STRING) {
            value = findStringOffset(Z_ARRVAL_P(base), Z_STR_P(offset));
        } else if (Z_TYPE_P(offset) == IS_LONG) {
            value = findDim(Z_ARRVAL_P(base), Z_LVAL_P(offset));
        } else {
            return nullptr;
        }
    } else {
        value = findDim(Z_ARRVAL_P(base), key);
    }
    if (value == nullptr) {
        return undef();
    }
    if (UNEXPECTED(Z_TYPE_P(value) == IS_INDIRECT)) {
        return nullptr;
    }
    ZVAL_DEREF(value);
    if constexpr (sizeof...(rest) > 0) {
        return probeDim(value, rest...);
    }
    return value;
}

// The compiler supplies a plain declared property and its fixed
// offset. The receiver and the slot are checked afresh at each access.
template <bool Write>
static zend_always_inline zval *plainProperty(const zval *value, zend_class_entry *expected,
                                              uint32_t offset) {
    if (UNEXPECTED(Z_TYPE_P(value) != IS_OBJECT)) {
        return nullptr;
    }
    auto *object = Z_OBJ_P(value);
    if (UNEXPECTED(object->ce != expected || object->handlers->read_property != zend_std_read_property ||
                   object->handlers->has_property != zend_std_has_property ||
                   (Write && (object->handlers->write_property != zend_std_write_property ||
                              object->handlers->get_property_ptr_ptr != zend_std_get_property_ptr_ptr)) ||
                   (OBJ_EXTRA_FLAGS(object) & (IS_OBJ_LAZY_UNINITIALIZED | IS_OBJ_LAZY_PROXY)))) {
        return nullptr;
    }
    auto *property = OBJ_PROP(object, offset);
    return Z_ISUNDEF_P(property) || Z_PROP_FLAG_P(property) ? nullptr : property;
}

static zend_always_inline const zval *probeScalarProperty(const Variant &receiver, zend_class_entry *owner,
                                                         uint32_t offset) {
    auto *value = plainProperty<false>(receiver.const_ptr(), owner, offset);
    return value && (Z_TYPE_P(value) == IS_STRING || Z_TYPE_P(value) == IS_LONG) ? value : nullptr;
}

template <bool Write>
static zend_always_inline zval *probeChildProperty(const Variant &receiver, zend_class_entry *owner,
                                                    uint32_t linkOffset, zend_class_entry *child, uint32_t offset) {
    auto *link = plainProperty<false>(receiver.const_ptr(), owner, linkOffset);
    return link ? plainProperty<Write>(link, child, offset) : nullptr;
}

template <bool Write>
static zend_always_inline zval *probeChildProperty(const Variant &receiver, zend_class_entry *owner,
        uint32_t first, zend_class_entry *middle, uint32_t second, zend_class_entry *child, uint32_t offset) {
    auto *link = probeChildProperty<false>(receiver, owner, first, middle, second);
    return link ? plainProperty<Write>(link, child, offset) : nullptr;
}

template <typename... Keys>
static zend_always_inline const zval *probeChildIndex(const Variant &receiver, zend_class_entry *owner,
                                                      uint32_t linkOffset, zend_class_entry *child,
                                                      uint32_t offset, const Keys &...keys) {
    const auto *field = probeChildProperty<false>(receiver, owner, linkOffset, child, offset);
    return field && !EG(exception) ? probeDim(field, keys...) : nullptr;
}

template <bool Subtract>
static zend_always_inline bool tryAdjustInteger(zval *slot, Int amount) {
    Int result;
    if (!slot || Z_TYPE_P(slot) != IS_LONG || EG(exception) ||
        (Subtract ? intSubOverflow(Z_LVAL_P(slot), amount, &result)
                  : intAddOverflow(Z_LVAL_P(slot), amount, &result))) {
        return false;
    }
    Z_LVAL_P(slot) = result;
    return true;
}

// A borrowed link never survives a callback. Failed checks leave the
// complete expression (including a possible virtual getter) to the caller.
template <bool Write>
static zend_always_inline bool tryChildInteger(zval *slot, std::conditional_t<Write, Int, Int &> value) {
    if (UNEXPECTED(!slot || Z_TYPE_P(slot) != IS_LONG || EG(exception))) {
        return false;
    }
    if constexpr (Write) {
        Z_LVAL_P(slot) = value;
    } else {
        Int result;
        if (intAddOverflow(value, Z_LVAL_P(slot), &result)) {
            return false;
        }
        value = result;
    }
    return true;
}

template <bool Write>
static zend_always_inline bool tryChildInteger(
    const Variant &receiver, zend_class_entry *owner, uint32_t offset, std::conditional_t<Write, Int, Int &> value) {
    return tryChildInteger<Write>(plainProperty<Write>(receiver.const_ptr(), owner, offset), value);
}

template <bool Write>
static zend_always_inline bool tryChildInteger(
    const Variant &receiver, zend_class_entry *owner, uint32_t linkOffset,
    zend_class_entry *child, uint32_t offset, std::conditional_t<Write, Int, Int &> value) {
    return tryChildInteger<Write>(probeChildProperty<Write>(receiver, owner, linkOffset, child, offset), value);
}

template <bool Write>
static zend_always_inline bool tryChildInteger(const Variant &receiver, zend_class_entry *owner,
        uint32_t first, zend_class_entry *middle, uint32_t second, zend_class_entry *child, uint32_t offset,
        std::conditional_t<Write, Int, Int &> value) {
    return tryChildInteger<Write>(probeChildProperty<Write>(receiver, owner, first, middle, second, child, offset), value);
}

enum class IntegerStep { Next, Stop, StopAll, Retry };


// A step may write only to private scratch storage. No row, accumulator or
// output is exposed until every visited slot (up to an early break) is safe.
template <typename Step>
static inline bool tryVisitRows(const Array &source, Variant &target, Step step) {
    auto *out = target.ptr();
    if (EG(exception) || Z_TYPE_P(source.const_ptr()) != IS_ARRAY ||
        (Z_TYPE_P(out) > IS_STRING && (Z_TYPE_P(out) != IS_ARRAY || GC_REFCOUNT(Z_ARRVAL_P(out)) < 2))) {
        return false;
    }
    const zval *last = nullptr;
    zval *entry;
    ZEND_HASH_FOREACH_VAL(source.array(), entry) {
        if (Z_TYPE_P(entry) != IS_ARRAY) {
            return false;
        }
        last = entry;
        auto result = step(entry);
        if (result == IntegerStep::Retry) {
            return false;
        }
        if (result == IntegerStep::Stop) {
            break;
        }
    } ZEND_HASH_FOREACH_END();
    return !last || tryAssignPlainValue(out, last);
}

} // namespace php::detail

template <typename Key>
static inline bool typephp_try_sum_rows(const php::Array &source, php::Variant &target, php::Int &sum, Key key) {
    using Step = php::detail::IntegerStep;
    auto total = sum;
    if (!php::detail::tryVisitRows(source, target, [&](const zval *entry) {
            auto *row = Z_ARRVAL_P(entry);
            auto *field = php::detail::findDim(row, key);
            if (!field || Z_TYPE_P(field) != IS_LONG || php::detail::intAddOverflow(total, Z_LVAL_P(field), &total)) {
                return Step::Retry;
            }
            return Step::Next;
        })) {
        return false;
    }
    sum = total;
    return true;
}

template <typename Filter, typename Field>
static inline bool typephp_try_find_row(const php::Array &source, php::Variant &target, php::Int &output,
                                        Filter filter, php::Int needle, Field field) {
    using Step = php::detail::IntegerStep;
    auto result = output;
    if (!php::detail::tryVisitRows(source, target, [&](const zval *entry) {
            auto *row = Z_ARRVAL_P(entry);
            auto *test = php::detail::findDim(row, filter);
            if (!test || Z_TYPE_P(test) != IS_LONG) {
                return Step::Retry;
            }
            if (Z_LVAL_P(test) != needle) {
                return Step::Next;
            }
            auto *value = php::detail::findDim(row, field);
            if (!value || Z_TYPE_P(value) != IS_LONG) {
                return Step::Retry;
            }
            result = Z_LVAL_P(value);
            return Step::Stop;
        })) {
        return false;
    }
    output = result;
    return true;
}

// The offset belongs only to the expected class. Other layouts, hooks,
// references and uninitialized properties must use the ordinary BP_VAR_IS read.
static zend_always_inline bool typephp_try_read_integer(php::Int &out, const php::Object &receiver,
                                                        zend_class_entry *expected, uint32_t offset) {
    auto *slot = php::detail::plainProperty<false>(receiver.const_ptr(), expected, offset);
    if (UNEXPECTED(!slot || Z_TYPE_P(slot) != IS_LONG || EG(exception))) {
        return false;
    }
    out = Z_LVAL_P(slot);
    return true;
}

static zend_always_inline bool typephp_try_read_integer(php::Int &out, const php::Object &receiver,
                                                        zend_class_entry *expected, uint32_t offset, php::Int fallback) {
    const auto *slot = php::detail::plainProperty<false>(receiver.const_ptr(), expected, offset);
    if (!slot || EG(exception) || (Z_TYPE_P(slot) != IS_LONG && Z_TYPE_P(slot) != IS_NULL)) {
        return false;
    }
    out = Z_TYPE_P(slot) == IS_LONG ? Z_LVAL_P(slot) : fallback;
    return true;
}

// The body is a checked integer expression with no writes beyond the
// reduction and loop bindings. Commit both bindings only after a full
// traversal or a successful break, so a miss can replay both loops.
template <typename Step>
static inline bool typephp_try_fold_pairs(const zval *outer, const zval *inner, php::Int &sum,
                                           php::Variant &y, php::Variant &x, Step step) {
    if (!outer || !inner || Z_TYPE_P(outer) != IS_ARRAY || Z_TYPE_P(inner) != IS_ARRAY ||
        &x == &y || EG(exception) ||
        Z_TYPE_P(x.ptr()) > IS_DOUBLE || Z_TYPE_P(y.ptr()) > IS_DOUBLE) {
        return false;
    }
    using Action = php::detail::IntegerStep;
    php::Int total = sum, lastX = 0, lastY = 0;
    bool visited = false, paired = false, done = false;
    zval *a, *b;
    ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(outer), a) {
        if (Z_TYPE_P(a) != IS_LONG) {
            return false;
        }
        visited = true;
        lastX = Z_LVAL_P(a);
        ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(inner), b) {
            if (Z_TYPE_P(b) != IS_LONG) {
                return false;
            }
            paired = true;
            lastY = Z_LVAL_P(b);
            auto action = step(total, lastY, lastX);
            if (action == Action::Retry) {
                return false;
            }
            if (action != Action::Next) {
                done = action == Action::StopAll;
                break;
            }
        } ZEND_HASH_FOREACH_END();
        if (done) {
            break;
        }
    } ZEND_HASH_FOREACH_END();
    if (visited) {
        ZVAL_LONG(x.ptr(), lastX);
    }
    if (paired) {
        ZVAL_LONG(y.ptr(), lastY);
        sum = total;
    }
    return true;
}

// Until the entire projection succeeds, no binding may change or run a destructor.
template <bool Scalar = false, bool ByKey = false, typename Project>
static inline bool typephp_try_fold_fields(const zval *source, php::Int &sum, php::Variant &target,
                                           php::Variant *key, Project project, unsigned repeats = 1) {
    auto *previous = target.ptr();
    if (!source || Z_TYPE_P(source) != IS_ARRAY || EG(exception) ||
        (HT_FLAGS(Z_ARRVAL_P(source)) & HASH_FLAG_HAS_EMPTY_IND) ||
        (key && (key == &target || Z_TYPE_P(key->ptr()) > IS_STRING)) ||
        (Z_TYPE_P(previous) > IS_STRING &&
         !((Z_TYPE_P(previous) == IS_ARRAY || Z_TYPE_P(previous) == IS_OBJECT) && Z_REFCOUNT_P(previous) > 1))) {
        return false;
    }
    php::Int total = sum;
    zval *last = nullptr, *entry;
    zend_ulong index, lastIndex = 0;
    zend_string *name, *lastName = nullptr;
    ZEND_HASH_FOREACH_KEY_VAL(Z_ARRVAL_P(source), index, name, entry) {
        zend_ulong numeric;
        const bool supported = Scalar ? (Z_TYPE_P(entry) == IS_STRING || Z_TYPE_P(entry) == IS_LONG)
                                      : (Z_TYPE_P(entry) == IS_ARRAY || Z_TYPE_P(entry) == IS_OBJECT);
        if ((ByKey ? Z_TYPE_P(entry) >= IS_REFERENCE : !supported) ||
            (key && name && ZEND_HANDLE_NUMERIC(name, numeric))) {
            return false;
        }
        const auto part = [&]() {
            if constexpr (ByKey) {
                return project(index, name);
            } else {
                return project(entry);
            }
        }();
        if (!part.valid) {
            return false;
        }
        for (unsigned i = 0; i < repeats; ++i) {
            if (php::detail::intAddOverflow(total, part.value, &total)) {
                return false;
            }
        }
        last = entry;
        lastName = name;
        lastIndex = index;
    } ZEND_HASH_FOREACH_END();
    if (last) {
        zval_ptr_dtor(previous);
        ZVAL_COPY(previous, last);
        if (key) {
            zval_ptr_dtor(key->ptr());
            if (lastName) {
                ZVAL_STR_COPY(key->ptr(), lastName);
            } else {
                ZVAL_LONG(key->ptr(), static_cast<zend_long>(lastIndex));
            }
        }
        sum = total;
    }
    return true;
}

// Resolve the other table once. Only a plain bucket lookup may be repeated
// without running PHP. The original loop handles references and ArrayAccess.
template <typename Project>
static inline bool typephp_try_fold_keys(const zval *source, const zval *other, php::Int &sum, php::Variant &key,
                                         php::Variant *target, Project project) {
    if (!other || Z_TYPE_P(other) != IS_ARRAY || (HT_FLAGS(Z_ARRVAL_P(other)) & HASH_FLAG_HAS_EMPTY_IND)) {
        return false;
    }
    auto *table = Z_ARRVAL_P(other);
    php::Variant ignored;
    return typephp_try_fold_fields<false, true>(source, sum, target ? *target : ignored, &key,
        [&](zend_ulong index, zend_string *name) {
            auto *value = name ? zend_hash_find(table, name) : zend_hash_index_find(table, index);
            return project(value ? value : php::undef());
        });
}

// Each row is the next iterable. Keep both final bindings private until
// every visited item is validated, including a possible empty trailing row.
template <typename Step>
static inline bool typephp_try_fold_rows(const zval *source, php::Int &sum,
                                         php::Variant &value, php::Variant &row, Step step) {
    auto *previous = row.ptr();
    if (!source || Z_TYPE_P(source) != IS_ARRAY || &value == &row || EG(exception) ||
        Z_TYPE_P(value.ptr()) > IS_DOUBLE ||
        (Z_TYPE_P(previous) > IS_DOUBLE && !(Z_TYPE_P(previous) == IS_ARRAY && Z_REFCOUNT_P(previous) > 1))) {
        return false;
    }
    using Action = php::detail::IntegerStep;
    php::Int total = sum;
    zval *lastRow = nullptr, *lastValue = nullptr, *entry, *item;
    bool done = false;
    ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(source), entry) {
        if (Z_TYPE_P(entry) != IS_ARRAY) {
            return false;
        }
        lastRow = entry;
        ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(entry), item) {
            if (Z_TYPE_P(item) != IS_LONG) {
                return false;
            }
            lastValue = item;
            auto action = step(total, Z_LVAL_P(item));
            if (action == Action::Retry) {
                return false;
            }
            if (action != Action::Next) {
                done = action == Action::StopAll;
                break;
            }
        } ZEND_HASH_FOREACH_END();
        if (done) {
            break;
        }
    } ZEND_HASH_FOREACH_END();
    if (lastRow) {
        zval_ptr_dtor(previous);
        ZVAL_COPY(previous, lastRow);
    }
    if (lastValue) {
        ZVAL_LONG(value.ptr(), Z_LVAL_P(lastValue));
        sum = total;
    }
    return true;
}

// The step touches only the temporary accumulator. On a guard miss the
// original loop starts with all bindings intact, even after a continue.
template <bool KeyLength = false, typename Step>
static zend_always_inline bool typephp_try_fold_integers(const zval *base, php::Int &sum,
                                                         php::Variant &target, Step step, php::Variant *key = nullptr) {
    constexpr bool indexUsed = std::is_invocable_v<Step, php::Int &, php::Int, php::Int>;
    if (!base || Z_TYPE_P(base) != IS_ARRAY || Z_TYPE_P(target.ptr()) > IS_DOUBLE || EG(exception) ||
        (key && (key == &target || Z_TYPE_P(key->ptr()) > (KeyLength || !indexUsed ? IS_STRING : IS_DOUBLE)))) {
        return false;
    }
    const auto *table = Z_ARRVAL_P(base);
    const bool packed = HT_IS_PACKED(table);
    if ((HT_FLAGS(table) & HASH_FLAG_HAS_EMPTY_IND) || (KeyLength ? (!key || packed) : (indexUsed && key && !packed))) {
        return false;
    }
    php::Int total = sum;
    uint32_t last = 0;
    for (uint32_t i = 0; i < table->nNumUsed; ++i) {
        const auto *slot = packed ? &table->arPacked[i] : &table->arData[i].val;
        if (Z_TYPE_P(slot) != IS_LONG) {
            return false;
        }
        // A raw numeric string key inserted by an extension can resolve to a
        // different bucket when used as a PHP offset.
        if (key && !packed && table->arData[i].key) {
            zend_ulong numeric;
            if (ZEND_HANDLE_NUMERIC(table->arData[i].key, numeric)) {
                return false;
            }
        }
        last = i;
        php::detail::IntegerStep result;
        if constexpr (KeyLength) {
            auto *name = table->arData[i].key;
            if (!name) {
                return false;
            }
            result = step(total, Z_LVAL_P(slot), static_cast<php::Int>(ZSTR_LEN(name)));
        } else if constexpr (indexUsed) {
            result = step(total, Z_LVAL_P(slot), static_cast<php::Int>(i));
        } else {
            result = step(total, Z_LVAL_P(slot));
        }
        if (result == php::detail::IntegerStep::Retry) {
            return false;
        }
        if (result == php::detail::IntegerStep::Stop) {
            break;
        }
    }
    if (table->nNumUsed) {
        if (key) {
            zval_ptr_dtor(key->ptr());
            if (!packed && table->arData[last].key) {
                ZVAL_STR_COPY(key->ptr(), table->arData[last].key);
            } else {
                ZVAL_LONG(key->ptr(), packed ? last : static_cast<php::Int>(table->arData[last].h));
            }
        }
        ZVAL_LONG(target.ptr(), packed ? Z_LVAL(table->arPacked[last]) : Z_LVAL(table->arData[last].val));
        sum = total;
    }
    return true;
}

template <bool KeyLength = false, typename Step>
static zend_always_inline bool typephp_try_fold_integers(const php::Variant &source, php::Int &sum,
                                                         php::Variant &target, Step step, php::Variant *key = nullptr) {
    return typephp_try_fold_integers<KeyLength>(source.const_ptr(), sum, target, step, key);
}

// Bounds and the last binding become observable together. A later mixed
// value must restart comparisons with the original seeds.
static zend_always_inline bool typephp_try_integer_bounds(const php::Array &source, php::Variant &target,
                                                           php::Int *lower, php::Int *upper) {
    php::Int lo = lower ? *lower : 0;
    php::Int hi = upper ? *upper : 0;
    if (!typephp_try_fold_integers(source, lo, target, [&](php::Int &minimum, php::Int value) {
            if (lower && value < minimum) {
                minimum = value;
            }
            if (upper && value > hi) {
                hi = value;
            }
            return php::detail::IntegerStep::Next;
        })) {
        return false;
    }
    if (lower) {
        *lower = lo;
    }
    if (upper) {
        *upper = hi;
    }
    return true;
}

// Keep the loop counter private too. A failed arithmetic check replays
// the ordinary loop from its original counter, sum and iteration target.
template <auto Operation>
static inline bool typephp_try_sum_counted(const php::Array &source, php::Int &sum,
                                          php::Variant &target, php::Int &counter) {
    php::Int index = counter;
    if (&counter == &sum || !typephp_try_fold_integers(source, sum, target, [&](php::Int &total, php::Int value) {
            using Step = php::detail::IntegerStep;
            php::Int term;
            if (Operation(value, index, &term) || php::detail::intAddOverflow(total, term, &total) ||
                php::detail::intAddOverflow(index, 1, &index)) {
                return Step::Retry;
            }
            return Step::Next;
        })) {
        return false;
    }
    counter = index;
    return true;
}

static zend_always_inline bool typephp_try_sum_packed(const zval *source, php::Int &sum,
                                                     php::Variant &target, php::Variant *key = nullptr) {
    if (!source || Z_TYPE_P(source) != IS_ARRAY || Z_ARRVAL_P(source)->nNumUsed > 64) {
        return false;
    }
    return typephp_try_fold_integers(source, sum, target, [](php::Int &total, php::Int value) {
        using Step = php::detail::IntegerStep;
        return php::detail::intAddOverflow(total, value, &total) ? Step::Retry : Step::Next;
    }, key);
}

static zend_always_inline bool typephp_try_sum_packed(const php::Variant &source, php::Int &sum,
                                                     php::Variant &target, php::Variant *key = nullptr) {
    return typephp_try_sum_packed(source.const_ptr(), sum, target, key);
}

// No assignment is observable during a pure property reduction. Only replace
// an existing object if it cannot be destroyed by the first iteration.
template <typename Step>
static inline bool typephp_try_each_property(const php::Array &source, php::Object &target,
                                              zend_class_entry *expected, uint32_t offset, Step step) {
    if (!source.isArray() || EG(exception)) {
        return false;
    }
    auto *out = target.ptr();
    if (Z_TYPE_P(out) > IS_NULL && (Z_TYPE_P(out) != IS_OBJECT || GC_REFCOUNT(Z_OBJ_P(out)) < 2)) {
        return false;
    }
    auto *table = source.array();
    if (!HT_IS_PACKED(table) || !HT_IS_WITHOUT_HOLES(table)) {
        return false;
    }
    for (uint32_t i = 0; i < table->nNumUsed; ++i) {
        const auto *field = php::detail::plainProperty<false>(&table->arPacked[i], expected, offset);
        if (!field || Z_TYPE_P(field) != IS_LONG || !step(&table->arPacked[i], field)) {
            return false;
        }
    }
    if (table->nNumUsed) {
        php::detail::tryAssignPlainValue(out, &table->arPacked[table->nNumUsed - 1]);
    }
    return true;
}

static inline bool typephp_try_sum_property(const php::Array &source, php::Int &sum, php::Object &target,
                                             zend_class_entry *expected, uint32_t offset) {
    auto total = sum;
    if (!typephp_try_each_property(source, target, expected, offset, [&](const zval *, const zval *field) {
            return !php::detail::intAddOverflow(total, Z_LVAL_P(field), &total);
        })) {
        return false;
    }
    sum = total;
    return true;
}

template <typename Predicate>
static inline bool typephp_try_count_property(const php::Array &source, php::Int &count, php::Object &target,
                                               zend_class_entry *expected, uint32_t offset, Predicate test) {
    auto total = count;
    if (!typephp_try_each_property(source, target, expected, offset, [&](const zval *, const zval *field) {
            return !test(Z_LVAL_P(field)) || !php::detail::intAddOverflow(total, 1, &total);
        })) {
        return false;
    }
    count = total;
    return true;
}

// Build privately. A late hook, reference or subclass must see the original
// destination and iteration variable when the ordinary loop is replayed.
static inline bool typephp_try_project_property(
    const php::Array &source, php::Array &dest, php::Object &target, zend_class_entry *expected,
    uint32_t offset, zend_class_entry *keyClass = nullptr, uint32_t keyOffset = 0) {
    if (!source.isArray() || !dest.isArray() || source.array() == dest.array() ||
        !HT_IS_PACKED(source.array()) || source.array()->nNumUsed == 0 || source.array()->nNumUsed > 4096 ||
        dest.array()->nNumUsed || (dest.array()->nNextFreeElement != ZEND_LONG_MIN && dest.array()->nNextFreeElement != 0)) {
        return false;
    }
    auto *result = zend_new_array(source.array()->nNumUsed);
    bool ok = typephp_try_each_property(source, target, expected, offset, [&](const zval *object, const zval *field) {
        zval value;
        ZVAL_LONG(&value, Z_LVAL_P(field));
        if (!keyClass) {
            zend_hash_next_index_insert_new(result, &value);
            return true;
        }
        const auto *key = php::detail::plainProperty<false>(object, keyClass, keyOffset);
        if (!key || Z_TYPE_P(key) != IS_LONG) {
            return false;
        }
        zend_hash_index_update(result, Z_LVAL_P(key), &value);
        return true;
    });
    if (!ok) {
        zend_array_destroy(result);
        return false;
    }
    dest = php::Array::adoptArray(result);
    return true;
}

// Unsigned magnitude also represents the absolute value of PHP_INT_MIN.
static zend_always_inline php::Int typephp_integer_length(php::Int number) {
    zend_ulong magnitude = static_cast<zend_ulong>(number);
    if (number < 0) {
        magnitude = 0 - magnitude;
    }
    php::Int length = 1 + (number < 0);
    while (magnitude >= 10) {
        magnitude /= 10;
        ++length;
    }
    return length;
}

// A failed probe has no side effects. The caller then evaluates the
// original expression once, including notices, conversions and overflow.
struct TypePhpIntegerTerm {
    php::Int value;
    bool valid;
};

// A fixed capture can be read once only when no callback can execute PHP.
// Partial results contain plain integers and are private on every guard miss.
template <bool Map, typename Operation, typename Fallback>
static inline php::Array typephp_integer_bound_callback(const php::Array &source, TypePhpIntegerTerm operand,
        Operation operation, Fallback fallback) {
    const auto *input = source.isArray() ? source.array() : nullptr;
    if (!operand.valid || !input || !HT_IS_WITHOUT_HOLES(input)
        || (HT_FLAGS(input) & HASH_FLAG_HAS_EMPTY_IND) || EG(exception)) {
        return fallback();
    }
    const php::Int bound = operand.value;
    auto result = php::Array::adoptArray(zend_new_array(input->nNumUsed));
    for (uint32_t i = 0; i < input->nNumUsed; ++i) {
        const auto *bucket = HT_IS_PACKED(input) ? nullptr : &input->arData[i];
        const auto *item = bucket ? &bucket->val : &input->arPacked[i];
        if (UNEXPECTED(Z_TYPE_P(item) != IS_LONG)) {
            return fallback();
        }
        php::Int value = Z_LVAL_P(item);
        if constexpr (Map) {
            if (UNEXPECTED(operation(value, bound, &value))) {
                return fallback();
            }
        } else if (!operation(value, bound)) {
            continue;
        }
        zval element;
        ZVAL_LONG(&element, value);
        if (bucket && bucket->key) {
            zend_hash_add_new(result.array(), bucket->key, &element);
        } else {
            zend_hash_index_add_new(result.array(), bucket ? bucket->h : i, &element);
        }
    }
    return result;
}

template <bool Map, typename Operation, typename Fallback>
static inline php::Array typephp_integer_property_callback(const php::Array &source, const php::Variant &receiver,
        zend_class_entry *owner, uint32_t offset, Operation operation, Fallback fallback) {
    const auto *property = php::detail::probeScalarProperty(receiver, owner, offset);
    if (!property || Z_TYPE_P(property) != IS_LONG) {
        return fallback();
    }
    return typephp_integer_bound_callback<Map>(source, {Z_LVAL_P(property), true}, operation, fallback);
}

// Only commit the final key and value once every bucket has been checked.
// A hole, reference, promotion or potentially observable assignment leaves
// the iterator and both targets untouched for the ordinary foreach.
template <auto KeyOperation = nullptr>
static inline bool typephp_try_sum_associative(const php::Array &source, php::Int &sum,
                                                php::Variant &target, php::Variant *key = nullptr) {
    if (!source.isArray() || HT_IS_PACKED(source.array()) || EG(exception) ||
        Z_TYPE_P(target.ptr()) > IS_DOUBLE ||
        (key && (key == &target || Z_TYPE_P(key->ptr()) > IS_STRING))) {
        return false;
    }
    auto *table = source.array();
    if (!HT_IS_WITHOUT_HOLES(table)) {
        return false;
    }
    php::Int total = sum;
    for (uint32_t i = 0; i < table->nNumUsed; ++i) {
        const auto &bucket = table->arData[i];
        if (Z_TYPE(bucket.val) != IS_LONG) {
            return false;
        }
        php::Int term = Z_LVAL(bucket.val);
        if constexpr (!std::is_same_v<decltype(KeyOperation), std::nullptr_t>) {
            auto length = bucket.key ? static_cast<php::Int>(ZSTR_LEN(bucket.key))
                                     : typephp_integer_length(static_cast<php::Int>(bucket.h));
            if (KeyOperation(term, length, &term)) {
                return false;
            }
        }
        if (php::detail::intAddOverflow(total, term, &total)) {
            return false;
        }
    }
    if (table->nNumUsed) {
        auto &last = table->arData[table->nNumUsed - 1];
        if (key) {
            zval k;
            if (last.key) {
                ZVAL_STR(&k, last.key);
            } else {
                ZVAL_LONG(&k, static_cast<zend_long>(last.h));
            }
            php::detail::tryAssignPlainValue(key->ptr(), &k);
        }
        ZVAL_LONG(target.ptr(), Z_LVAL(last.val));
        sum = total;
    }
    return true;
}

// strlen((string) $value) can consume integers and strings without
// allocating a temporary zend_string. Magnitude is unsigned for LONG_MIN.
template <typename Fallback>
static zend_always_inline php::Int typephp_padded_length(TypePhpIntegerTerm length, php::Int width, Fallback fallback) {
    return length.valid ? std::max(length.value, width) : fallback();
}

static zend_always_inline TypePhpIntegerTerm typephp_cast_length(
    const zval *value, TypePhpIntegerTerm missing = {0, false}) {
    if (!value) {
        return {0, false};
    }
    if (Z_TYPE_P(value) <= IS_NULL) {
        return missing;
    }
    if (Z_TYPE_P(value) == IS_STRING) {
        return {static_cast<php::Int>(Z_STRLEN_P(value)), true};
    }
    if (Z_TYPE_P(value) != IS_LONG) {
        return {0, false};
    }
    return {typephp_integer_length(Z_LVAL_P(value)), true};
}

// Only plain strings and integers can bypass the ordinary conversions.
static inline bool typephp_add_join_length(size_t &bytes, size_t separator, TypePhpIntegerTerm part) {
    if (!part.valid || separator > ZSTR_MAX_LEN - bytes ||
        static_cast<size_t>(part.value) > ZSTR_MAX_LEN - bytes - separator) {
        return false;
    }
    bytes += separator + part.value;
    return true;
}

template <bool Keys = false, typename Fallback>
static inline php::Int typephp_implode_length(size_t width, const zval *array, Fallback fallback,
                                               uint32_t minimum = 0, size_t fillWidth = 0,
                                               uint32_t skip = 0, uint32_t limit = UINT32_MAX) {
    if (!array || Z_TYPE_P(array) != IS_ARRAY || (HT_FLAGS(Z_ARRVAL_P(array)) & HASH_FLAG_HAS_EMPTY_IND) || EG(exception)) {
        return fallback();
    }
    size_t bytes = 0, separator = 0;
    zval *entry;
    zend_ulong index;
    zend_string *name;
    ZEND_HASH_FOREACH_KEY_VAL(Z_ARRVAL_P(array), index, name, entry) {
        if (skip) {
            --skip;
            continue;
        }
        if (!limit) {
            break;
        }
        --limit;
        const auto part = Keys ? TypePhpIntegerTerm{name ? static_cast<php::Int>(ZSTR_LEN(name))
                                                        : typephp_integer_length(static_cast<php::Int>(index)), true}
                               : typephp_cast_length(entry);
        if (!typephp_add_join_length(bytes, separator, part)) {
            return fallback();
        }
        separator = width;
    } ZEND_HASH_FOREACH_END();
    if (minimum > zend_hash_num_elements(Z_ARRVAL_P(array))) {
        const auto extra = minimum - zend_hash_num_elements(Z_ARRVAL_P(array));
        if (!typephp_add_join_length(bytes, separator, {static_cast<php::Int>(fillWidth), true}) ||
            (extra > 1 && width + fillWidth > (ZSTR_MAX_LEN - bytes) / (extra - 1))) {
            return fallback();
        }
        bytes += (extra - 1) * (width + fillWidth);
    }
    return static_cast<php::Int>(bytes);
}

// A byte match cannot straddle two pieces. Validate even the tail after
// a hit: a later conversion may warn, throw or run user code.
template <typename Fallback>
static inline php::Variant typephp_find_join_byte(const zval *source, const zend_string *glue,
                                                  unsigned char needle, Fallback fallback) {
    if (!source || Z_TYPE_P(source) != IS_ARRAY || EG(exception) ||
        (HT_FLAGS(Z_ARRVAL_P(source)) & HASH_FLAG_HAS_EMPTY_IND)) {
        return fallback();
    }
    size_t offset = 0;
    php::Int match = -1;
    auto scan = [&](const char *data, size_t length) {
        if (length > ZSTR_MAX_LEN - offset) {
            return false;
        }
        if (match < 0) {
            if (auto *at = static_cast<const char *>(memchr(data, needle, length))) {
                match = static_cast<php::Int>(offset + (at - data));
            }
        }
        offset += length;
        return true;
    };
    bool first = true;
    zval *item;
    ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(source), item) {
        if (!first && !scan(ZSTR_VAL(glue), ZSTR_LEN(glue))) {
            return fallback();
        }
        first = false;
        if (Z_TYPE_P(item) == IS_STRING) {
            if (!scan(Z_STRVAL_P(item), Z_STRLEN_P(item))) {
                return fallback();
            }
        } else if (Z_TYPE_P(item) == IS_LONG) {
            char buffer[MAX_LENGTH_OF_LONG + 1];
            auto *end = buffer + sizeof(buffer) - 1;
            const char *start = zend_print_long_to_buf(end, Z_LVAL_P(item));
            if (!scan(start, end - start)) {
                return fallback();
            }
        } else {
            return fallback();
        }
    } ZEND_HASH_FOREACH_END();
    return match < 0 ? php::Var(false) : php::Var(match);
}

template <typename Fallback>
static inline php::Int typephp_implode_length(size_t width, std::initializer_list<TypePhpIntegerTerm> parts,
                                             Fallback fallback) {
    size_t bytes = 0, separator = 0;
    for (auto part : parts) {
        if (!typephp_add_join_length(bytes, separator, part)) {
            return fallback();
        }
        separator = width;
    }
    return static_cast<php::Int>(bytes);
}

template <int KeyType = IS_UNDEF>
static inline bool typephp_try_sum_lookups(const php::Array &keys, const php::Array &map, php::Int missing,
                                            php::Int &sum, php::Variant *target = nullptr) {
    if (!keys.isArray() || !map.isArray() || (target && Z_TYPE_P(target->ptr()) > IS_STRING) || EG(exception)) {
        return false;
    }
    auto *table = keys.array();
    if (!HT_IS_PACKED(table) || !HT_IS_WITHOUT_HOLES(table)) {
        return false;
    }
    php::Int total = sum;
    for (uint32_t i = 0; i < table->nNumUsed; ++i) {
        const auto *key = &table->arPacked[i];
        if ((KeyType != IS_UNDEF && Z_TYPE_P(key) != KeyType)
            || (Z_TYPE_P(key) != IS_STRING && Z_TYPE_P(key) != IS_LONG)) {
            return false;
        }
        const auto *slot = Z_TYPE_P(key) == IS_LONG ? php::detail::findDim(map.array(), Z_LVAL_P(key))
                                                    : php::detail::findStringOffset(map.array(), Z_STR_P(key));
        if (slot && Z_TYPE_P(slot) > IS_NULL && Z_TYPE_P(slot) != IS_LONG) {
            return false;
        }
        if (php::detail::intAddOverflow(total, slot && Z_TYPE_P(slot) == IS_LONG ? Z_LVAL_P(slot) : missing, &total)) {
            return false;
        }
    }
    if (target && table->nNumUsed) {
        php::detail::tryAssignPlainValue(target->ptr(), &table->arPacked[table->nNumUsed - 1]);
    }
    sum = total;
    return true;
}

static inline bool typephp_try_sum_lookups(const php::Array &keys, const php::Array &map, php::Int missing,
                                            php::Int &sum, php::Variant &target) {
    return typephp_try_sum_lookups(keys, map, missing, sum, &target);
}

static inline bool typephp_try_sum_lengths(const php::Array &source, php::Int &sum, php::Variant &target) {
    if (!source.isArray() || Z_TYPE_P(target.ptr()) > IS_STRING || EG(exception)) {
        return false;
    }
    php::Int total = sum;
    zval *last = nullptr;
    zval *entry;
    ZEND_HASH_FOREACH_VAL(source.array(), entry) {
        const auto term = typephp_cast_length(entry);
        if (!term.valid || php::detail::intAddOverflow(total, term.value, &total)) {
            return false;
        }
        last = entry;
    } ZEND_HASH_FOREACH_END();
    if (last) {
        php::detail::tryAssignPlainValue(target.ptr(), last);
        sum = total;
    }
    return true;
}

template <typename... Keys>
static zend_always_inline const zval *typephp_probe_integer_dim(const php::Array &base, const Keys &...keys) {
    return php::detail::probeDim(base.const_ptr(), keys...);
}

static zend_always_inline TypePhpIntegerTerm typephp_array_count_term(const zval *slot) {
    if (!slot || Z_TYPE_P(slot) != IS_ARRAY || HT_FLAGS(Z_ARRVAL_P(slot)) & HASH_FLAG_HAS_EMPTY_IND) {
        return {0, false};
    }
    return {static_cast<php::Int>(zend_hash_num_elements(Z_ARRVAL_P(slot))), true};
}

static zend_always_inline TypePhpIntegerTerm typephp_array_count_term(const php::Variant &array) {
    return typephp_array_count_term(array.unwrap_ptr());
}

template <typename Target, typename Fallback>
static zend_always_inline void typephp_read_object_link(Target &target, const zval *slot, Fallback fallback) {
    // A method can replace its own receiver. Retain it through the same
    // statement cleanup as a normally resolved property read.
    if (slot && Z_TYPE_P(slot) == IS_OBJECT && Z_TYPE_P(target.ptr()) <= IS_NULL && !EG(exception)) {
        ZVAL_OBJ_COPY(target.ptr(), Z_OBJ_P(slot));
    } else {
        target = fallback();
    }
}

template <typename Fallback>
static zend_always_inline void typephp_read_object_link(php::Object &target, const php::Variant &receiver,
                                                         zend_class_entry *expected, uint32_t offset, Fallback fallback) {
    typephp_read_object_link(target, php::detail::plainProperty<false>(receiver.const_ptr(), expected, offset), fallback);
}

template <typename Fallback>
static zend_always_inline php::Int typephp_strlen_property(const php::Variant &receiver, zend_class_entry *expected,
                                                           uint32_t offset, Fallback fallback) {
    const auto *slot = php::detail::plainProperty<false>(receiver.const_ptr(), expected, offset);
    return slot && Z_TYPE_P(slot) == IS_STRING && !EG(exception) ? static_cast<php::Int>(Z_STRLEN_P(slot)) : fallback();
}

static zend_always_inline bool typephp_dim_present(const zval *value) {
    return value && Z_TYPE_P(value) > IS_NULL;
}

template <bool Empty, typename Fallback>
static zend_always_inline bool typephp_test_dim(const zval *value, Fallback fallback) {
    if (UNEXPECTED(!value || (Empty && Z_TYPE_P(value) == IS_OBJECT))) {
        return fallback();
    }
    return Empty ? !typephp_dim_present(value) || !i_zend_is_true(value) : typephp_dim_present(value);
}

template <typename Fallback>
static zend_always_inline php::Int typephp_cast_dim_int(const zval *value, Fallback fallback,
                                                        TypePhpIntegerTerm missing = {0, false}) {
    if (missing.valid && value && Z_TYPE_P(value) <= IS_NULL) {
        return missing.value;
    }
    if (UNEXPECTED(!value || Z_ISUNDEF_P(value) || Z_TYPE_P(value) > IS_STRING)) {
        return fallback();
    }
    return zval_get_long(value);
}

static zend_always_inline bool typephp_exact_child(const php::Variant &receiver, zend_class_entry *owner,
                                                uint32_t offset, zend_class_entry *expected) {
    const auto *child = php::detail::plainProperty<false>(receiver.const_ptr(), owner, offset);
    return child && Z_TYPE_P(child) == IS_OBJECT && Z_OBJCE_P(child) == expected &&
           Z_OBJ_HT_P(child)->get_method == zend_std_get_method &&
           !(OBJ_EXTRA_FLAGS(Z_OBJ_P(child)) & (IS_OBJ_LAZY_UNINITIALIZED | IS_OBJ_LAZY_PROXY));
}

// Build privately so a late type or handler mismatch cannot expose partial results.
template <typename Project, typename Fallback>
static inline php::Array typephp_map_property(const php::Array &source, zend_class_entry *owner,
        uint32_t offset, Project project, Fallback fallback) {
    const auto *table = source.isArray() ? source.array() : nullptr;
    if (!table || !HT_IS_PACKED(table) || !HT_IS_WITHOUT_HOLES(table) || EG(exception)) {
        return fallback();
    }
    auto result = php::Array::adoptArray(zend_new_array(table->nNumUsed));
    for (uint32_t i = 0; i < table->nNumUsed; ++i) {
        const auto *field = php::detail::plainProperty<false>(&table->arPacked[i], owner, offset);
        zval element;
        if (!field || !project(field, &element)) {
            return fallback();
        }
        zend_hash_next_index_insert_new(result.array(), &element);
    }
    return result;
}

template <typename Key, typename Fallback>
static inline php::Array typephp_map_property_index(const php::Array &source, zend_class_entry *owner,
        uint32_t offset, const Key &key, php::Int missing, Fallback fallback) {
    return typephp_map_property(source, owner, offset, [&](const zval *field, zval *out) {
        const auto *slot = php::detail::probeDim(field, key);
        if (!slot || (Z_TYPE_P(slot) > IS_NULL && Z_TYPE_P(slot) != IS_LONG)) {
            return false;
        }
        ZVAL_LONG(out, Z_TYPE_P(slot) == IS_LONG ? Z_LVAL_P(slot) : missing);
        return true;
    }, fallback);
}

template <typename Fallback>
static inline php::Array typephp_map_property_prefix(const php::Array &source, zend_class_entry *owner,
        uint32_t offset, const php::String &prefix, Fallback fallback) {
    return typephp_map_property(source, owner, offset, [&](const zval *field, zval *out) {
        if (Z_TYPE_P(field) != IS_LONG) {
            return false;
        }
        php::detail::ConcatPart digits{Z_LVAL_P(field)};
        ZVAL_STR(out, zend_string_concat2(prefix.data(), prefix.length(), digits.data(), digits.length));
        return true;
    }, fallback);
}

static zend_always_inline TypePhpIntegerTerm typephp_integer_dim(const zval *slot,
                                                                TypePhpIntegerTerm missing = {0, false}) {
    if (!slot) {
        return {0, false};
    }
    if (Z_TYPE_P(slot) <= IS_NULL) {
        return missing;
    }
    return Z_TYPE_P(slot) == IS_LONG ? TypePhpIntegerTerm{Z_LVAL_P(slot), true} : TypePhpIntegerTerm{0, false};
}

template <bool (*Operation)(php::Int, php::Int, php::Int *)>
static zend_always_inline TypePhpIntegerTerm typephp_integer_binary(TypePhpIntegerTerm left, TypePhpIntegerTerm right) {
    php::Int result;
    if (!left.valid || !right.valid || Operation(left.value, right.value, &result)) {
        return {0, false};
    }
    return {result, true};
}

static zend_always_inline TypePhpIntegerTerm typephp_integer_truth(TypePhpIntegerTerm term) {
    return {term.value != 0, term.valid};
}

// A null pointer requests ordinary evaluation. Only null and missing
// buckets allow the next probe, including for falsey non-integers.
template <typename Probe, typename... Rest>
static zend_always_inline TypePhpIntegerTerm typephp_coalesce_dims(php::Int fallback, Probe probe, Rest... rest) {
    const auto *slot = probe();
    if constexpr (sizeof...(rest) > 0) {
        if (slot && Z_TYPE_P(slot) <= IS_NULL) {
            return typephp_coalesce_dims(fallback, rest...);
        }
    }
    return typephp_integer_dim(slot, {fallback, true});
}

// A missing key in an Elvis expression must still raise its ordinary warning.
static zend_always_inline TypePhpIntegerTerm typephp_integer_abs(TypePhpIntegerTerm n) {
    if (!n.valid || n.value == ZEND_LONG_MIN) {
        return {0, false};
    }
    return {n.value < 0 ? -n.value : n.value, true};
}

static zend_always_inline TypePhpIntegerTerm typephp_empty_integer(const zval *slot, php::Int fallback) {
    auto n = typephp_integer_dim(slot, {fallback, true});
    return {n.value ? n.value : fallback, n.valid};
}

static zend_always_inline TypePhpIntegerTerm typephp_elvis_integer(const zval *slot, php::Int fallback) {
    if (!slot || Z_TYPE_P(slot) != IS_LONG) {
        return {0, false};
    }
    return {Z_LVAL_P(slot) ? Z_LVAL_P(slot) : fallback, true};
}

static zend_always_inline TypePhpIntegerTerm typephp_isset_dim_select(
    const zval *slot, php::Int present, php::Int absent) {
    return {slot && Z_TYPE_P(slot) > IS_NULL ? present : absent, slot != nullptr};
}

static zend_always_inline TypePhpIntegerTerm typephp_empty_dim_select(
    const zval *slot, php::Int empty, php::Int nonempty) {
    if (!slot || Z_TYPE_P(slot) > IS_ARRAY) {
        return {0, false};
    }
    return {zend_is_true(slot) ? nonempty : empty, true};
}

// Repeated addition of one integer is monotonic. With all intermediates
// checked, commit both loop variables only after proving the final sum fits.
static zend_always_inline bool typephp_try_repeat_integer(php::Int &index, php::Int end, php::Int &sum,
                                                         TypePhpIntegerTerm term) {
    php::Int count, delta, result;
    if (!term.valid || EG(exception) || &index == &sum || index >= end ||
        php::detail::intSubOverflow(end, index, &count) ||
        php::detail::intMulOverflow(count, term.value, &delta) ||
        php::detail::intAddOverflow(sum, delta, &result)) {
        return false;
    }
    index = end;
    sum = result;
    return true;
}

template <typename... Terms>
static zend_always_inline bool typephp_accumulate_integers(php::Int &accumulator, TypePhpIntegerTerm first,
                                                           Terms... terms) {
    php::Int sum = first.value;
    if (UNEXPECTED(EG(exception) || !first.valid ||
        ((!terms.valid || php::detail::intAddOverflow(sum, terms.value, &sum)) || ...) ||
        php::detail::intAddOverflow(accumulator, sum, &sum))) {
        return false;
    }
    accumulator = sum;
    return true;
}

// Check a borrowed array slot before acquiring the object's one owning
// reference. Nonstandard keys, missing values and type errors keep item().
template <typename Key>
static inline php::Object typephp_read_object_dim(php::Array &source, const Key &key, zend_class_entry *expected) {
    auto *value = php::detail::probeDim(source.unwrap_ptr(), key);
    if (EXPECTED(value && Z_TYPE_P(value) == IS_OBJECT && Z_OBJCE_P(value) == expected)) {
        return php::Object(Z_OBJ_P(value));
    }
    return php::toObject(source.item(key, false), expected);
}

// Aggregate initialization sequences the reads. Temporary field snapshots
// remain alive until the call returns, while pure locals need no copy.
struct TypePhpMergeOperands {
    const php::Variant &left;
    const php::Variant &right;
};

// Iterate in the first array's order. Keep integer keys, numeric-looking
// string keys and shared references exactly as ext/standard does.
template <typename Resolve>
static inline php::Array typephp_array_intersect_key(Resolve resolve, TypePhpMergeOperands args) {
    const auto *left = args.left.unwrap_ptr();
    const auto *right = args.right.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(left) != IS_ARRAY || Z_TYPE_P(right) != IS_ARRAY)) {
        return php::callArray(resolve(), php::VarList{args.left, args.right});
    }
    auto *other = Z_ARR_P(right);
    if (!zend_hash_num_elements(Z_ARR_P(left)) || !zend_hash_num_elements(other)) {
        return php::Array::emptyValue();
    }
    auto *result = zend_new_array(0);
    zend_ulong index;
    zend_string *key;
    zval *value;
    ZEND_HASH_FOREACH_KEY_VAL(Z_ARR_P(left), index, key, value) {
        if (key) {
            if (zend_hash_find_known_hash(other, key)) {
                zend_hash_add_new(result, key, php::fn::detail::copyArrayEntry(value));
            }
        } else if (zend_hash_index_exists(other, index)) {
            zend_hash_index_add_new(result, index, php::fn::detail::copyArrayEntry(value));
        }
    } ZEND_HASH_FOREACH_END();
    return php::Array::adoptArray(result);
}

// Keep both arguments alive across conversions, recursion errors and callbacks.
// Zend handles nested references and recursion detection.
template <bool Replace, typename Resolve>
static inline php::Array typephp_recursive_arrays(Resolve resolve, TypePhpMergeOperands args) {
    const auto *left = args.left.unwrap_ptr();
    const auto *right = args.right.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(left) != IS_ARRAY || Z_TYPE_P(right) != IS_ARRAY)) {
        return php::callArray(resolve(), php::VarList{args.left, args.right});
    }
    auto *first = Z_ARR_P(left);
    auto *second = Z_ARR_P(right);
    if constexpr (!Replace) {
        // Zend's empty-pair shortcut may preserve the next insertion index.
        if (!zend_hash_num_elements(first) || !zend_hash_num_elements(second)) {
            return php::callArray(resolve(), php::VarList{args.left, args.right});
        }
    }
    // Preserve immutable flags and GC root tracking while pinning both inputs.
    zval firstOwner, secondOwner;
    ZVAL_COPY(&firstOwner, left);
    ZVAL_COPY(&secondOwner, right);
    auto release = make_scope_guard([&]() noexcept {
        i_zval_ptr_dtor(&secondOwner);
        i_zval_ptr_dtor(&firstOwner);
    });
    if constexpr (Replace) {
        auto result = php::Array::adoptArray(zend_array_dup(first));
        php_array_replace_recursive(result.array(), second);
        php::throwErrorIfOccurred();
        return result;
    } else {
        const size_t count = size_t(zend_hash_num_elements(first)) + zend_hash_num_elements(second);
        if (UNEXPECTED(count >= HT_MAX_SIZE)) {
            return php::callArray(resolve(), php::VarList{args.left, args.right});
        }
        auto result = php::Array::adoptArray(zend_new_array(static_cast<uint32_t>(count)));
        auto *dest = result.array();
        zend_hash_real_init(dest, HT_IS_PACKED(first));
        zend_string *key;
        zval *entry;
        ZEND_HASH_FOREACH_STR_KEY_VAL(first, key, entry) {
            auto *value = php::fn::detail::copyArrayEntry(entry);
            if (key) {
                _zend_hash_append(dest, key, value);
            } else {
                zend_hash_next_index_insert_new(dest, value);
            }
        } ZEND_HASH_FOREACH_END();
        php_array_merge_recursive(dest, second);
        php::throwErrorIfOccurred();
        return result;
    }
}

// Follow Zend's add_function_array. The left operand wins duplicate keys.
static zend_always_inline php::Array typephp_array_union(const php::Array &left, const php::Array &right) {
    if (UNEXPECTED(!left.isArray() || !right.isArray())) {
        return php::Array(left.operator+(right));
    }
    auto result = php::Array::adoptArray(zend_array_dup(left.array()));
    zend_hash_merge(result.array(), right.array(), zval_add_ref, false);
    return result;
}

template <typename Fallback>
static inline php::Int typephp_property_concat_length(size_t bytes, std::initializer_list<TypePhpIntegerTerm> parts,
                                                       Fallback fallback) {
    for (const auto length : parts) {
        if (!length.valid || static_cast<size_t>(length.value) > ZSTR_MAX_LEN - bytes) {
            return fallback();
        }
        bytes += length.value;
    }
    return static_cast<php::Int>(bytes);
}

// Materialize a packed list of keys directly, optionally applying a pure
// string mapping. Numeric keys must go through PHP's callback type checks.
template <bool Prefix = true, typename Fallback = std::nullptr_t>
static inline php::Array typephp_collect_keys(zend_array *table, zend_string *literal = nullptr,
                                              Fallback fallback = nullptr) {
    constexpr bool map = !std::is_same_v<Fallback, std::nullptr_t>;
    const auto count = zend_hash_num_elements(table);
    if (!count) {
        return php::Array::emptyValue();
    }
    zend_string *key;
    if constexpr (map) {
        ZEND_HASH_FOREACH_STR_KEY(table, key) {
            if (!key || ZSTR_LEN(key) > ZSTR_MAX_LEN - ZSTR_LEN(literal)) {
                return fallback();
            }
        } ZEND_HASH_FOREACH_END();
    }
    auto *result = zend_new_array(count);
    zend_hash_real_init_packed(result);
    zend_ulong index;
    ZEND_HASH_FILL_PACKED(result) {
        ZEND_HASH_FOREACH_KEY(table, index, key) {
            if constexpr (map) {
                auto *a = Prefix ? literal : key;
                auto *b = Prefix ? key : literal;
                auto *joined = zend_string_concat2(ZSTR_VAL(a), ZSTR_LEN(a), ZSTR_VAL(b), ZSTR_LEN(b));
                ZEND_HASH_FILL_SET_STR(joined);
            } else if (key) {
                ZEND_HASH_FILL_SET_STR_COPY(key);
            } else {
                ZEND_HASH_FILL_SET_LONG(static_cast<zend_long>(index));
            }
            ZEND_HASH_FILL_NEXT();
        } ZEND_HASH_FOREACH_END();
    } ZEND_HASH_FILL_END();
    return php::Array::adoptArray(result);
}

static inline php::Array typephp_replace_integer(const php::Array &source, php::Int key, php::Int value) {
    auto result = php::Array::adoptArray(zend_array_dup(source.array()));
    zval replacement;
    ZVAL_LONG(&replacement, value);
    zend_hash_index_update(result.array(), key, &replacement);
    php::throwErrorIfOccurred();
    return result;
}

// array_replace preserves numeric keys and references. Use the same copy
// and overwrite operations as ext/standard, without a variadic call frame.
template <typename Resolve>
static inline php::Array typephp_array_replace(Resolve resolve, TypePhpMergeOperands args) {
    const auto *left = args.left.unwrap_ptr();
    const auto *right = args.right.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(left) != IS_ARRAY || Z_TYPE_P(right) != IS_ARRAY)) {
        return php::callArray(resolve(), php::VarList{args.left, args.right});
    }
    auto result = php::Array::adoptArray(zend_array_dup(Z_ARR_P(left)));
    zend_hash_merge(result.array(), Z_ARR_P(right), zval_add_ref, true);
    php::throwErrorIfOccurred();
    return result;
}

template <typename Resolve>
static inline php::Array typephp_array_merge(Resolve resolve, TypePhpMergeOperands args) {
    const auto *left = args.left.unwrap_ptr();
    const auto *right = args.right.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(left) == IS_ARRAY && Z_TYPE_P(right) == IS_ARRAY)) {
        return php::fn::detail::mergeArrayPair(left, right);
    }
    return php::callArray(resolve(), php::VarList{args.left, args.right});
}

// Only the compiler's single-write loop may carry this proof across iterations.
// The first operand was captured before evaluating the possibly reentrant chunk.
template <typename Resolve>
static inline php::Array typephp_merge_list_chunk(Resolve resolve, php::Array &target, bool &verified,
                                                  php::Variant prefix, const php::Variant &chunk) {
    const auto *left = prefix.const_ptr();
    const auto *right = chunk.unwrap_ptr();
    const bool known = verified;
    verified = false;
    if (UNEXPECTED(Z_TYPE_P(left) != IS_ARRAY || Z_TYPE_P(right) != IS_ARRAY ||
                   Z_TYPE_P(target.ptr()) != IS_ARRAY || Z_ARR_P(left) != target.array())) {
        return typephp_array_merge(resolve, {prefix, chunk});
    }
    auto *dest = Z_ARR_P(left);
    auto *src = Z_ARR_P(right);
    // The target still owns the same value. Drop only our private snapshot
    // before testing uniqueness. Never detach or modify an alias.
    prefix.unset();
    const auto count = zend_hash_num_elements(dest);
    const auto added = zend_hash_num_elements(src);
    if (!count || !added) {
        // Zend's empty-pair shortcut can preserve a nonstandard next index.
        // An empty batch also preserves a previously verified prefix.
        verified = known && count && !added;
        return php::fn::detail::mergeArrayPair(target.const_ptr(), right);
    }
    if (!HT_IS_PACKED(dest) || !HT_IS_PACKED(src) ||
        !HT_IS_WITHOUT_HOLES(dest) || !HT_IS_WITHOUT_HOLES(src)) {
        return php::fn::arrayMergeAssign(target, php::Array(right));
    }
    if (UNEXPECTED(dest == src || !zend_may_modify_arg_in_place(target.ptr()) ||
                   HT_HAS_ITERATORS(dest) || static_cast<uint64_t>(count) + added >= HT_MAX_SIZE ||
                   (!known && !php::fn::detail::scalarPackedPrefix(dest)) ||
                   !php::fn::detail::scalarPackedPrefix(src))) {
        return php::fn::detail::mergeArrayPair(target.const_ptr(), right);
    }
    dest->nNextFreeElement = count;
    php_array_merge(dest, src);
    php::throwErrorIfOccurred();
    zend_hash_internal_pointer_reset(dest);
    verified = true;
    return target;
}

namespace typephp_detail {

// Dense input, numeric keys discarded. As in ext/standard/array.c, unwrap a
// reference owned only by its slot, but retain references shared with callers.
template <bool Reverse>
static inline php::Array copyPackedRange(zend_array *source, uint32_t start, uint32_t length) {
    if (!length) {
        return php::Array::emptyValue();
    }
    auto *result = zend_new_array(length);
    zend_hash_real_init_packed(result);
    ZEND_HASH_FILL_PACKED(result) {
        for (uint32_t i = 0; i < length; ++i) {
            auto *entry = &source->arPacked[start + (Reverse ? length - 1 - i : i)];
            auto *copy = php::fn::detail::copyArrayEntry(entry);
            ZEND_HASH_FILL_ADD(copy);
        }
    } ZEND_HASH_FILL_END();
    return php::Array::adoptArray(result);
}

static inline zend_array *denseList(const php::Variant &value) {
    const auto *slot = value.unwrap_ptr();
    if (Z_TYPE_P(slot) != IS_ARRAY) {
        return nullptr;
    }
    auto *table = Z_ARRVAL_P(slot);
    return (HT_IS_PACKED(table) && HT_IS_WITHOUT_HOLES(table)) || !zend_hash_num_elements(table) ? table : nullptr;
}
} // namespace typephp_detail

// Pair two dense lists in iteration order. Conversions, holes and length
// diagnostics stay with Zend. No user code runs before a possible fallback.
template <typename Resolve>
static inline php::Array typephp_array_combine(Resolve resolve, TypePhpMergeOperands args) {
    auto *keys = typephp_detail::denseList(args.left);
    auto *values = typephp_detail::denseList(args.right);
    if (keys && values && keys->nNumOfElements && keys->nNumOfElements == values->nNumOfElements) {
        auto *result = zend_new_array(keys->nNumUsed);
        for (uint32_t i = 0; i < keys->nNumUsed; ++i) {
            auto *key = &keys->arPacked[i];
            auto *value = &values->arPacked[i];
            if (UNEXPECTED((Z_TYPE_P(key) != IS_LONG && Z_TYPE_P(key) != IS_STRING) || Z_TYPE_P(value) >= IS_REFERENCE)) {
                zend_array_destroy(result);
                return php::callArray(resolve(), php::VarList{args.left, args.right});
            }
            Z_TRY_ADDREF_P(value);
            if (Z_TYPE_P(key) == IS_LONG) {
                zend_hash_index_update(result, Z_LVAL_P(key), value);
            } else {
                zend_symtable_update(result, Z_STR_P(key), value);
            }
        }
        return php::Array::adoptArray(result);
    }
    return php::callArray(resolve(), php::VarList{args.left, args.right});
}

// With no callback, only object truthiness may re-enter PHP. Keep the
// original key and reference cell for each selected value.
template <typename Fallback>
static inline php::Array typephp_filter_truthy(const zval *input, Fallback fallback) {
    auto *source = Z_ARRVAL_P(input);
    auto *result = zend_new_array(0);
    zend_ulong index;
    zend_string *key;
    zval *entry;
    ZEND_HASH_FOREACH_KEY_VAL(source, index, key, entry) {
        auto *value = entry;
        ZVAL_DEREF(value);
        if (UNEXPECTED(Z_TYPE_P(value) == IS_OBJECT || Z_TYPE_P(value) == IS_INDIRECT)) {
            zend_array_destroy(result);
            return fallback();
        }
        if (zend_is_true(value)) {
            Z_TRY_ADDREF_P(entry);
            if (key) {
                zend_hash_add_new(result, key, entry);
            } else {
                zend_hash_index_add_new(result, index, entry);
            }
        }
    } ZEND_HASH_FOREACH_END();
    return php::Array::adoptArray(result);
}

// As in ext/standard/array.c, numeric strings become integer keys and
// duplicate values replace the previous key without changing its position.
template <typename Resolve>
static inline php::Array typephp_array_flip(Resolve resolve, const php::Variant &input) {
    const auto *slot = input.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_ARRAY)) {
        return php::callArray(resolve(), php::VarList{input});
    }
    auto *source = Z_ARRVAL_P(slot);
    auto *result = zend_new_array(zend_hash_num_elements(source));
    zend_ulong index;
    zend_string *key;
    zval *entry;
    ZEND_HASH_FOREACH_KEY_VAL(source, index, key, entry) {
        ZVAL_DEREF(entry);
        if (UNEXPECTED(Z_TYPE_P(entry) != IS_LONG && Z_TYPE_P(entry) != IS_STRING)) {
            // Only integer/string keys have been copied. Discard them before
            // Zend emits any warning or invokes a reentrant error handler.
            zend_array_destroy(result);
            return php::callArray(resolve(), php::VarList{input});
        }
        zval value;
        if (key) {
            ZVAL_STR_COPY(&value, key);
        } else {
            ZVAL_LONG(&value, index);
        }
        if (Z_TYPE_P(entry) == IS_LONG) {
            zend_hash_index_update(result, Z_LVAL_P(entry), &value);
        } else {
            zend_symtable_update(result, Z_STR_P(entry), &value);
        }
    } ZEND_HASH_FOREACH_END();
    return php::Array::adoptArray(result);
}

// Use the evaluated argument slots for both branches. Preserve references
// in the source exactly as array_pad does, even with a single refcount.
template <typename Resolve>
static inline php::Array typephp_array_pad(Resolve resolve, php::VarList<3> &&args) {
    const auto &input = args.values_[0];
    const auto *size = args.values_[1].const_ptr();
    auto *pad = args.values_[2].ptr();
    auto *table = typephp_detail::denseList(input);
    if (!table || Z_TYPE_P(size) != IS_LONG || Z_TYPE_P(pad) > IS_DOUBLE || Z_ISUNDEF_P(pad)
        || Z_LVAL_P(size) < -static_cast<zend_long>(HT_MAX_SIZE)
        || Z_LVAL_P(size) > static_cast<zend_long>(HT_MAX_SIZE)) {
        return php::callArray(resolve(), args);
    }
    const auto length = static_cast<uint32_t>(ZEND_ABS(Z_LVAL_P(size)));
    const auto count = zend_hash_num_elements(table);
    if (length <= count) {
        return php::Array(input);
    }
    auto *result = zend_new_array(length);
    zend_hash_real_init_packed(result);
    const auto left = Z_LVAL_P(size) < 0 ? length - count : 0;
    ZEND_HASH_FILL_PACKED(result) {
        for (uint32_t i = 0; i < left; ++i) {
            ZEND_HASH_FILL_ADD(pad);
        }
        for (uint32_t i = 0; i < count; ++i) {
            auto *item = &table->arPacked[i];
            Z_TRY_ADDREF_P(item);
            ZEND_HASH_FILL_ADD(item);
        }
        for (uint32_t i = left + count; i < length; ++i) {
            ZEND_HASH_FILL_ADD(pad);
        }
    } ZEND_HASH_FILL_END();
    return php::Array::adoptArray(result);
}

namespace typephp_detail {
static inline zend_array *denseMixedArray(const php::Variant &input) {
    const auto *slot = input.unwrap_ptr();
    if (Z_TYPE_P(slot) != IS_ARRAY || EG(exception)) {
        return nullptr;
    }
    auto *table = Z_ARRVAL_P(slot);
    return !HT_IS_PACKED(table) && HT_IS_WITHOUT_HOLES(table) && !(HT_FLAGS(table) & HASH_FLAG_HAS_EMPTY_IND)
        ? table : nullptr;
}

template <bool Reverse>
static inline php::Array copyMixedRange(zend_array *table, uint32_t start, uint32_t length) {
    auto *result = zend_new_array(length);
    for (uint32_t i = 0; i < length; ++i) {
        auto *bucket = &table->arData[start + (Reverse ? length - 1 - i : i)];
        auto *value = php::fn::detail::copyArrayEntry(&bucket->val);
        if (bucket->key) {
            zend_hash_add_new(result, bucket->key, value);
        } else {
            zend_hash_next_index_insert_new(result, value);
        }
    }
    return php::Array::adoptArray(result);
}
} // namespace typephp_detail

template <typename Resolve>
static inline php::Array typephp_array_reverse(Resolve resolve, const php::Variant &input) {
    if (auto *table = typephp_detail::denseList(input)) {
        return typephp_detail::copyPackedRange<true>(table, 0, zend_hash_num_elements(table));
    }
    if (auto *table = typephp_detail::denseMixedArray(input)) {
        return typephp_detail::copyMixedRange<true>(table, 0, table->nNumUsed);
    }
    return php::callArray(resolve(), php::VarList{input});
}

namespace typephp_detail {
struct SliceRange {
    uint32_t start;
    uint32_t length;
};

template <typename... Length>
static inline SliceRange sliceRange(php::Int size, php::Int offset, Length... limit) {
    // Clamp before adding, including PHP_INT_MIN and PHP_INT_MAX.
    const auto start = offset < 0 ? std::max<php::Int>(0, size + offset) : std::min(offset, size);
    const auto remaining = size - start;
    php::Int length = remaining;
    if constexpr (sizeof...(Length) == 1) {
        length = php::Int{limit...};
        length = length < 0 ? std::max<php::Int>(0, remaining + length) : std::min(length, remaining);
    }
    return {static_cast<uint32_t>(start), static_cast<uint32_t>(length)};
}

// Never coerce or dereference elements during the probe. A failed operation
// has no visible effects, so Zend can replay it with its original diagnostics.
template <bool Product, bool Reverse = false, typename Predicate = std::nullptr_t>
static inline bool reduceIntegers(zend_array *table, SliceRange range, php::Int &total, Predicate keep = nullptr) {
    for (uint32_t n = 0; n < range.length; ++n) {
        const auto i = range.start + (Reverse ? range.length - 1 - n : n);
        auto *value = HT_IS_PACKED(table) ? &table->arPacked[i] : &table->arData[i].val;
        if (Z_TYPE_P(value) != IS_LONG) {
            return false;
        }
        if constexpr (!std::is_same_v<Predicate, std::nullptr_t>) {
            if (!keep(Z_LVAL_P(value))) {
                continue;
            }
        }
        if (Product ? php::detail::intMulOverflow(total, Z_LVAL_P(value), &total)
                    : php::detail::intAddOverflow(total, Z_LVAL_P(value), &total)) {
            return false;
        }
    }
    return true;
}
} // namespace typephp_detail

// All validation precedes the first mutation. Null, references, holes, live
// iterators and overflow must run the original loop, including its stopping test.
template <bool Pop>
static inline bool typephp_try_drain_sum(php::Array &source, php::Variant &target, php::Int &sum) {
    if (EG(exception) || Z_TYPE_P(source.ptr()) != IS_ARRAY || Z_TYPE_P(target.ptr()) > IS_DOUBLE) {
        return false;
    }
    auto *table = source.array();
    auto total = sum;
    if (!HT_IS_PACKED(table) || !HT_IS_WITHOUT_HOLES(table) || HT_HAS_ITERATORS(table)
        || !table->nNumUsed || GC_REFCOUNT(table) != 1 || (GC_FLAGS(table) & IS_ARRAY_IMMUTABLE)
        || (Pop && table->nNextFreeElement != static_cast<zend_long>(table->nNumUsed))
        || !typephp_detail::reduceIntegers<false, Pop>(table, {0, table->nNumUsed}, total)) {
        return false;
    }
    zend_hash_clean(table);
    table->nNextFreeElement = 0;
    ZVAL_NULL(target.ptr());
    sum = total;
    return true;
}

// Also accept code emitted by compilers predating the shared drain helper.
static inline bool typephp_try_shift_sum(php::Array &source, php::Variant &target, php::Int &sum) {
    return typephp_try_drain_sum<false>(source, target, sum);
}

template <typename Resolve, typename... Length>
static inline php::Array typephp_array_slice(Resolve resolve, const php::Variant &input, php::Int offset, Length... limit) {
    if (auto *table = typephp_detail::denseList(input)) {
        auto range = typephp_detail::sliceRange(zend_hash_num_elements(table), offset, limit...);
        return typephp_detail::copyPackedRange<false>(table, range.start, range.length);
    }
    if (auto *table = typephp_detail::denseMixedArray(input)) {
        const auto range = typephp_detail::sliceRange(table->nNumUsed, offset, limit...);
        return typephp_detail::copyMixedRange<false>(table, range.start, range.length);
    }
    return php::callArray(resolve(), php::VarList{input, offset, limit...});
}

template <bool Product, typename Resolve>
static inline php::Variant typephp_array_reduce_int(Resolve resolve, const php::Array &input) {
    if (input.isArray() && !EG(exception) && HT_IS_WITHOUT_HOLES(input.array())) {
        auto *table = input.array();
        php::Int total = Product ? 1 : 0;
        if (typephp_detail::reduceIntegers<Product>(table, {0, zend_hash_num_elements(table)}, total)) {
            return total;
        }
    }
    return php::call(resolve(), php::VarList{input});
}

// strlen() as an internal callback sees a nonempty decimal string for
// every integer (including zero). Other conversions may issue diagnostics.
template <typename Fallback>
static inline php::Int typephp_count_nonempty_strings(zend_array *table, Fallback fallback) {
    php::Int count = 0;
    zval *item;
    ZEND_HASH_FOREACH_VAL(table, item) {
        if (Z_TYPE_P(item) == IS_LONG) {
            ++count;
        } else if (Z_TYPE_P(item) == IS_STRING) {
            count += Z_STRLEN_P(item) != 0;
        } else {
            return fallback();
        }
    } ZEND_HASH_FOREACH_END();
    return count;
}

enum class TypePhpArrayPatch { Replace, Difference, Intersection };

struct TypePhpIntegerEntry {
    zend_string *key;
    php::Int value;
};

// Match array_replace: duplicate the original table and overwrite in insertion
// order. Overwriting a reference replaces the bucket, not the referenced value.
template <typename Fallback>
static inline php::Array typephp_replace_array_patch(const zval *input, std::initializer_list<TypePhpIntegerEntry> patch,
                                                     Fallback fallback) {
    if (!typephp_array_count_term(input).valid || EG(exception)) {
        return fallback();
    }
    auto result = php::Array::adoptArray(zend_array_dup(Z_ARRVAL_P(input)));
    for (const auto &item : patch) {
        zval replacement;
        ZVAL_LONG(&replacement, item.value);
        zend_hash_update(result.array(), item.key, &replacement);
    }
    php::throwErrorIfOccurred();
    return result;
}

// Only distinct, non-numeric string keys and integer values are emitted.
// For scalar replacements there is no recursive descent. The associative
// comparisons have exactly the same equality as decimal string conversion.
template <TypePhpArrayPatch Op, typename Fallback>
static inline php::Int typephp_count_array_patch(const zval *input, std::initializer_list<TypePhpIntegerEntry> patch,
                                                 Fallback fallback) {
    const auto size = typephp_array_count_term(input);
    if (!size.valid) {
        return fallback();
    }
    php::Int hits = 0;
    for (const auto &item : patch) {
        const auto *slot = zend_hash_find(Z_ARRVAL_P(input), item.key);
        if (!slot) {
            continue;
        }
        if (Z_TYPE_P(slot) != IS_LONG) {
            return fallback();
        }
        hits += Op == TypePhpArrayPatch::Replace || Z_LVAL_P(slot) == item.value;
    }
    if constexpr (Op == TypePhpArrayPatch::Replace) {
        return size.value + static_cast<php::Int>(patch.size()) - hits;
    }
    return Op == TypePhpArrayPatch::Difference ? size.value - hits : hits;
}

template <typename Predicate = std::nullptr_t>
static inline TypePhpIntegerTerm typephp_array_sum_term(const zval *slot, php::Int sum = 0, Predicate keep = nullptr) {
    if (!slot || Z_TYPE_P(slot) != IS_ARRAY || !HT_IS_WITHOUT_HOLES(Z_ARRVAL_P(slot)) || EG(exception)) {
        return {0, false};
    }
    auto *table = Z_ARRVAL_P(slot);
    const bool valid = typephp_detail::reduceIntegers<false>(table, {0, zend_hash_num_elements(table)}, sum, keep);
    return {sum, valid};
}

static inline TypePhpIntegerTerm typephp_count_filtered_pad(const zval *source, php::Int width, php::Int fill) {
    auto count = typephp_array_count_term(source);
    if (!count.valid || EG(exception)) {
        return {0, false};
    }
    php::Int total = fill && width > count.value ? width - count.value : 0;
    zval *entry;
    ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(source), entry) {
        if (Z_TYPE_P(entry) > IS_STRING) {
            return {0, false};
        }
        total += zend_is_true(entry);
    } ZEND_HASH_FOREACH_END();
    return {total, true};
}

template <typename Sum, typename Slice, typename... Length>
static inline php::Variant typephp_sum_slice(Sum sum, Slice slice, const php::Array &input,
                                             php::Int offset, Length... limit) {
    if (auto *table = typephp_detail::denseList(input)) {
        auto range = typephp_detail::sliceRange(zend_hash_num_elements(table), offset, limit...);
        php::Int total = 0;
        if (typephp_detail::reduceIntegers<false>(table, range, total)) {
            return total;
        }
    }
    return php::call(sum(), php::VarList{php::callArray(slice(), php::VarList{input, offset, limit...})});
}

// Preserve array_sum's grouping and the final foreach binding. No PHP
// callback, conversion or destructor may run before all chunks pass.
static inline bool typephp_try_sum_chunks(const zval *source, uint32_t width, php::Int &sum, php::Variant &row) {
    if (!width || EG(exception) || !typephp_array_count_term(source).valid) {
        return false;
    }
    auto *table = Z_ARRVAL_P(source);
    if (!HT_IS_WITHOUT_HOLES(table) || !table->nNumUsed) {
        return !table->nNumUsed;
    }
    auto *previous = row.ptr();
    if (Z_TYPE_P(previous) == IS_ARRAY) {
        zval *entry;
        ZEND_HASH_FOREACH_VAL(Z_ARRVAL_P(previous), entry) {
            if (Z_TYPE_P(entry) != IS_LONG) {
                return false;
            }
        } ZEND_HASH_FOREACH_END();
    } else if (Z_TYPE_P(previous) > IS_STRING) {
        return false;
    }

    php::Int total = sum;
    uint32_t start = 0, count;
    for (;;) {
        count = std::min(width, table->nNumUsed - start);
        php::Int part = 0;
        if (!typephp_detail::reduceIntegers<false>(table, {start, count}, part) ||
            php::detail::intAddOverflow(total, part, &total)) {
            return false;
        }
        if (start + count == table->nNumUsed) {
            break;
        }
        start += count;
    }
    auto *last = zend_new_array(count);
    zend_hash_real_init_packed(last);
    ZEND_HASH_FILL_PACKED(last) {
        for (uint32_t i = start; i < table->nNumUsed; ++i) {
            const auto *value = HT_IS_PACKED(table) ? &table->arPacked[i] : &table->arData[i].val;
            ZEND_HASH_FILL_ADD(value);
        }
    } ZEND_HASH_FILL_END();
    zval_ptr_dtor(previous);
    ZVAL_ARR(previous, last);
    sum = total;
    return true;
}

static inline TypePhpIntegerTerm typephp_sum_pad_term(const zval *input, php::Int size, php::Int value) {
    if (!typephp_array_count_term(input).valid || EG(exception)) {
        return {0, false};
    }
    auto *table = Z_ARRVAL_P(input);
    if (HT_IS_WITHOUT_HOLES(table) && size >= -static_cast<php::Int>(HT_MAX_SIZE) && size <= static_cast<php::Int>(HT_MAX_SIZE)) {
        const auto count = zend_hash_num_elements(table);
        const auto extra = std::max<php::Int>(0, ZEND_ABS(size) - count);
        php::Int padding;
        if (!php::detail::intMulOverflow(extra, value, &padding)) {
            // A left pad must participate before the first input element.
            php::Int total = size < 0 ? padding : 0;
            if (typephp_detail::reduceIntegers<false>(table, {0, count}, total)
                && (size < 0 || !php::detail::intAddOverflow(total, padding, &total))) {
                return {total, true};
            }
        }
    }
    return {0, false};
}

template <typename Sum, typename Pad>
static inline php::Variant typephp_sum_pad(Sum sum, Pad pad, const php::Array &input, php::Int size, php::Int value) {
    const auto total = typephp_sum_pad_term(input.const_ptr(), size, value);
    if (total.valid) {
        return total.value;
    }
    return php::call(sum(), php::VarList{php::callArray(pad(), php::VarList{input, size, value})});
}

// A collision only disables the shortcut. Equal keys, including canonical
// decimal strings and integer keys, always select the same bit.
namespace typephp_detail {
static inline bool distinctKeys(zend_array *keys) {
    if (zend_hash_num_elements(keys) > 64) {
        return false;
    }
    uint64_t seen = 0;
    zval *entry;
    ZEND_HASH_FOREACH_VAL(keys, entry) {
        zend_ulong hash;
        if (Z_TYPE_P(entry) == IS_LONG) {
            hash = static_cast<zend_ulong>(Z_LVAL_P(entry));
        } else if (Z_TYPE_P(entry) == IS_STRING) {
            if (!ZEND_HANDLE_NUMERIC(Z_STR_P(entry), hash)) {
                hash = zend_string_hash_val(Z_STR_P(entry));
            }
        } else {
            return false;
        }
        const auto bit = uint64_t{1} << (hash & 63);
        if (seen & bit) {
            return false;
        }
        seen |= bit;
    } ZEND_HASH_FOREACH_END();
    return true;
}

} // namespace typephp_detail

template <typename Sum, typename Fill>
static inline php::Variant typephp_sum_fill_keys(Sum sum, Fill fill, const php::Array &keys, php::Int value) {
    php::Int total;
    if (keys.isArray() && typephp_detail::distinctKeys(keys.array())
        && !php::detail::intMulOverflow(zend_hash_num_elements(keys.array()), value, &total)) {
        return total;
    }
    return php::call(sum(), php::VarList{php::callArray(fill(), php::VarList{keys, value})});
}

// A null bucket value still counts. Let Zend handle conversions and
// diagnostics for every key other than an integer or a string.
template <typename Resolve>
static zend_always_inline bool typephp_array_key_exists(Resolve resolve, const php::Variant &key, const php::Variant &base) {
    const auto *offset = key.unwrap_ptr();
    if (UNEXPECTED(!base.isArray())) {
        return php::call(resolve(), php::VarList{key, base}).toBool();
    }
    if (Z_TYPE_P(offset) == IS_STRING) {
        return zend_symtable_exists(base.array(), Z_STR_P(offset));
    }
    if (Z_TYPE_P(offset) == IS_LONG) {
        return zend_hash_index_exists(base.array(), static_cast<zend_ulong>(Z_LVAL_P(offset)));
    }
    return php::call(resolve(), php::VarList{key, base}).toBool();
}

static inline bool typephp_array_key_exists(zend_function *fn, const php::Variant &key, const php::Variant &base) {
    return typephp_array_key_exists([fn] { return fn; }, key, base);
}

template <typename... Keys>
static inline bool typephp_isset_dim(const php::Variant &base, const Keys &...keys) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), keys...);
    if (UNEXPECTED(!value)) {
        return php::exists(base, {{php::ArrayDimFetch, php::Variant(keys)}...});
    }
    return Z_TYPE_P(value) > IS_NULL;
}

// A single offset on an array only needs presence, not a sentinel for a
// missing bucket. Keep indirect views on the ordinary Zend path.
template <typename Key, std::enable_if_t<std::is_same_v<Key, php::String> ||
                                         std::is_same_v<Key, zend_string *>, int> = 0>
static zend_always_inline bool typephp_isset_dim(const php::Array &base, const Key &key) {
    const auto *root = base.const_ptr();
    if (EXPECTED(Z_TYPE_P(root) == IS_ARRAY)) {
        const auto *slot = php::detail::findDim(Z_ARRVAL_P(root), key);
        if (!slot) {
            return false;
        }
        if (EXPECTED(Z_TYPE_P(slot) != IS_INDIRECT)) {
            ZVAL_DEREF(slot);
            return Z_TYPE_P(slot) > IS_NULL;
        }
    }
    return typephp_isset_dim(static_cast<const php::Variant &>(base), key);
}

template <typename... Keys>
static inline bool typephp_empty_dim(const php::Variant &base, const Keys &...keys) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), keys...);
    if (UNEXPECTED(!value || Z_TYPE_P(value) == IS_OBJECT)) {
        return php::empty(base, {{php::ArrayDimFetch, php::Variant(keys)}...});
    }
    return !zend_is_true(value);
}

template <typename Key>
static zend_always_inline bool typephp_try_snapshot_integer(php::Variant &out, const php::Array &array,
                                                            const Key &key, php::Int fallback) {
    if (EG(exception) || Z_TYPE_P(out.ptr()) > IS_DOUBLE) {
        return false;
    }
    const auto term = typephp_integer_dim(php::detail::probeDim(array.const_ptr(), key), {fallback, true});
    if (term.valid) {
        ZVAL_LONG(out.ptr(), term.value);
    }
    return term.valid;
}

template <typename... Keys>
static inline bool typephp_fetch_dim(php::Variant &result, const php::Variant &base, const Keys &...keys) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), keys...);
    if (UNEXPECTED(!value)) {
        return php::exists(base, {{php::ArrayDimFetch, php::Variant(keys)}...}, result);
    }
    // Snapshot before releasing the previous result, whose destructor may
    // mutate the array. Never inspect the bucket after assignment.
    if (Z_TYPE_P(value) <= IS_NULL) {
        result = nullptr;
        return false;
    }
    result = value;
    return true;
}

// foreach ($row[$key] ?? [] as ...): null means no iterations. Pin the
// selected value before either loop binding can replace the parent array.
template <typename... Keys>
static inline php::Variant typephp_foreach_dim(const php::Variant &base, const Keys &...keys) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), keys...);
    if (UNEXPECTED(!value)) {
        // No user code has run yet. Use BP_VAR_IS once for overloaded offsets.
        php::Variant result;
        if (!php::exists(base, {{php::ArrayDimFetch, php::Variant(keys)}...}, result)) {
            return nullptr;
        }
        return result;
    }
    if (Z_TYPE_P(value) <= IS_NULL || (Z_TYPE_P(value) == IS_ARRAY && !zend_hash_num_elements(Z_ARR_P(value)))) {
        return nullptr;
    }
    // In particular, false and zero must still reach foreach's type check.
    return php::copyValue(*value);
}

// A coalescing read is silent and keeps false, zero and empty strings.
// No borrowed bucket survives a call to the fallback.
template <typename Key, typename Fallback>
static zend_always_inline php::Variant typephp_coalesced_dim(const php::Array &base, Key key, Fallback fallback) {
    const auto *value = php::detail::probeDim(base.const_ptr(), key);
    if (UNEXPECTED(!value)) {
        php::Variant result;
        if (typephp_fetch_dim(result, base, key)) {
            return result;
        }
    } else if (Z_TYPE_P(value) > IS_NULL) {
        return php::copyValue(*value);
    }
    return fallback();
}

// Shorthand ?: uses a normal read. Missing offsets warn, and objects
// need an owned value before their boolean conversion can run user code.
template <typename Key, typename Fallback>
static zend_always_inline php::Variant typephp_truthy_dim(const php::Array &base, Key key, Fallback fallback) {
    const auto *value = php::detail::probeDim(base.const_ptr(), key);
    if (UNEXPECTED(!value)) {
        php::Variant result;
        if (php::notEmpty(base, {{php::ArrayDimFetch, php::Variant(key)}}, result)) {
            return result;
        }
        return fallback();
    }
    if (UNEXPECTED(value == php::undef())) {
        if constexpr (std::is_same_v<Key, zend_string *>) {
            zend_error(E_WARNING, "Undefined array key \"%s\"", ZSTR_VAL(key));
        } else {
            zend_error(E_WARNING, "Undefined array key " ZEND_LONG_FMT, static_cast<zend_long>(key));
        }
        php::throwErrorIfOccurred();
        return fallback();
    }
    if (UNEXPECTED(Z_TYPE_P(value) == IS_OBJECT)) {
        auto snapshot = php::copyValue(*value);
        if (php::toBool(snapshot)) {
            return snapshot;
        }
    } else if (i_zend_is_true(value)) {
        return php::copyValue(*value);
    }
    return fallback();
}

// PHP compares array_intersect values as strings. Only canonical PHP keys
// have the same equality as a hash lookup. Extension-created tables may
// contain raw decimal strings or indirect buckets.
template <typename Fallback>
static inline php::Int typephp_count_common_keys(const php::Array &first, const php::Array &second, Fallback fallback) {
    auto *keys = first.array();
    auto *candidates = second.array();
    php::Int count = 0;
    zend_ulong index;
    zend_string *key;
    zval *value;
    ZEND_HASH_FOREACH_KEY_VAL(keys, index, key, value) {
        zend_ulong numeric;
        if (Z_TYPE_P(value) == IS_INDIRECT || (key && ZEND_HANDLE_NUMERIC(key, numeric))) {
            return fallback();
        }
        auto *other = key ? zend_hash_find(candidates, key) : zend_hash_index_find(candidates, index);
        if (other) {
            if (Z_TYPE_P(other) == IS_INDIRECT) {
                return fallback();
            }
            ++count;
        } else if (!key && !HT_IS_PACKED(candidates)) {
            // The second table might store the decimal spelling literally.
            auto *text = zend_long_to_str(static_cast<zend_long>(index));
            bool ambiguous = zend_hash_exists(candidates, text);
            zend_string_release(text);
            if (ambiguous) {
                return fallback();
            }
        }
    } ZEND_HASH_FOREACH_END();
    return count;
}

template <php::Int Mask = -1, typename... Keys>
static inline bool typephp_try_sum_offset_range(const php::Array &source, php::Int &cursor, php::Int end,
                                               php::Int &sum, TypePhpIntegerTerm offset, const Keys &...keys) {
    const auto *value = source.const_ptr();
    if constexpr (sizeof...(Keys)) {
        value = php::detail::probeDim(value, keys...);
    }
    if (!offset.valid || !value || Z_TYPE_P(value) != IS_ARRAY || &cursor == &sum || cursor < 0 || cursor >= end || EG(exception)) {
        return false;
    }
    auto *table = Z_ARRVAL_P(value);
    if (!HT_IS_PACKED(table) || static_cast<zend_ulong>(end) > table->nNumUsed) {
        return false;
    }
    auto total = sum;
    for (auto i = cursor; i < end; ++i) {
        const auto *slot = &table->arPacked[i];
        php::Int term;
        if (Z_TYPE_P(slot) != IS_LONG || php::detail::intAddOverflow(offset.value, Z_LVAL_P(slot), &term)
            || php::detail::intAddOverflow(total, term & Mask, &total)) {
            return false;
        }
    }
    sum = total;
    cursor = end;
    return true;
}

template <php::Int Mask = -1, typename... Keys>
static inline bool typephp_try_sum_range(const php::Array &source, php::Int &cursor, php::Int end, php::Int &sum,
                                         const Keys &...keys) {
    return typephp_try_sum_offset_range<Mask>(source, cursor, end, sum, {0, true}, keys...);
}

template <typename... Keys>
static inline bool typephp_try_sum_offset_range(const php::Array &source, php::Int &cursor, const php::Array &limit,
                                               php::Int &sum, TypePhpIntegerTerm offset, const Keys &...keys) {
    const auto end = typephp_array_count_term(limit);
    return end.valid && typephp_try_sum_offset_range(source, cursor, end.value, sum, offset, keys...);
}

template <php::Int Mask = -1, typename... Keys>
static inline bool typephp_try_sum_range(const php::Array &source, php::Int &cursor, const php::Array &limit,
                                         php::Int &sum, const Keys &...keys) {
    const auto end = typephp_array_count_term(limit);
    return end.valid && typephp_try_sum_range<Mask>(source, cursor, end.value, sum, keys...);
}

// Keep the cursor on the first failed comparison. Never inspect a later
// element or commit a partial sum before all visited values are validated.
template <typename Predicate>
static inline bool typephp_try_sum_prefix(const php::Array &source, php::Int &cursor, php::Int &sum,
                                          php::Int bound, Predicate accept) {
    if (!source.isArray() || cursor < 0 || &cursor == &sum || EG(exception)) {
        return false;
    }
    auto *table = source.array();
    if (!HT_IS_PACKED(table)) {
        return false;
    }
    auto total = sum;
    auto i = cursor;
    for (; i < static_cast<php::Int>(table->nNumOfElements); ++i) {
        const auto *slot = &table->arPacked[i];
        if (Z_TYPE_P(slot) != IS_LONG) {
            return false;
        }
        if (!accept(Z_LVAL_P(slot), bound)) {
            break;
        }
        if (php::detail::intAddOverflow(total, Z_LVAL_P(slot), &total)) {
            return false;
        }
    }
    cursor = i;
    sum = total;
    return true;
}

// isset() stops at the first hole or null. A packed table may still have
// holes before the initial cursor, so count() alone is not an upper bound.
static inline bool typephp_try_sum_isset(const php::Array &source, php::Int &cursor, php::Int &sum) {
    const auto *root = source.const_ptr();
    return Z_TYPE_P(root) == IS_ARRAY &&
           typephp_try_sum_range(source, cursor, static_cast<php::Int>(Z_ARRVAL_P(root)->nNumUsed), sum);
}

// count($a) - n is a numeric offset, even on sparse or associative tables.
static zend_always_inline const zval *typephp_probe_count_offset(const php::Array &source,
                                                                 const php::Array &base, php::Int distance) {
    if (&source == &base && source.isArray() && HT_IS_PACKED(source.array()) && distance > 0) {
        auto *table = source.array();
        const auto index = static_cast<php::Int>(table->nNumOfElements) - distance;
        if (index >= 0 && Z_TYPE(table->arPacked[index]) == IS_LONG) {
            return &table->arPacked[index];
        }
    }
    const auto end = typephp_array_count_term(base);
    php::Int index;
    return end.valid && !php::detail::intSubOverflow(end.value, distance, &index)
        ? typephp_probe_integer_dim(source, index) : nullptr;
}

// Traverse array_keys(left) and array_values(right) in insertion order without
// building either projection. PHP handles holes, references and unequal sizes.
template <typename Fallback>
static inline php::Array typephp_combine_keys_values(const zval *left, const zval *right, Fallback fallback) {
    if (!left || !right || Z_TYPE_P(left) != IS_ARRAY || Z_TYPE_P(right) != IS_ARRAY || EG(exception)) {
        return fallback();
    }
    auto *keys = Z_ARRVAL_P(left);
    auto *values = Z_ARRVAL_P(right);
    if (!HT_IS_WITHOUT_HOLES(keys) || !HT_IS_WITHOUT_HOLES(values) || keys->nNumUsed != values->nNumUsed ||
        ((HT_FLAGS(keys) | HT_FLAGS(values)) & HASH_FLAG_HAS_EMPTY_IND)) {
        return fallback();
    }
    auto result = php::Array::adoptArray(zend_new_array(keys->nNumUsed));
    for (uint32_t i = 0; i < keys->nNumUsed; ++i) {
        auto *item = HT_IS_PACKED(values) ? &values->arPacked[i] : &values->arData[i].val;
        if (Z_TYPE_P(item) >= IS_REFERENCE) {
            return fallback();
        }
        zval copy;
        ZVAL_COPY(&copy, item);
        if (HT_IS_PACKED(keys)) {
            zend_hash_next_index_insert(result.array(), &copy);
        } else if (auto *key = keys->arData[i].key) {
            zend_symtable_update(result.array(), key, &copy);
        } else {
            zend_hash_index_update(result.array(), keys->arData[i].h, &copy);
        }
    }
    return result;
}

// Missing fields can make the two column arrays differ in length or shift
// their alignment. Replay both calls before attempting any conversion.
template <typename Key, typename Value, typename Fallback>
static inline php::Array typephp_combine_columns(const php::Array &rows, Key index, Value field, Fallback fallback) {
    if (!rows.isArray() || EG(exception)) {
        return fallback();
    }
    auto *table = rows.array();
    auto result = php::Array::adoptArray(zend_new_array(zend_hash_num_elements(table)));
    zval *row;
    ZEND_HASH_FOREACH_VAL(table, row) {
        const auto *key = php::detail::probeDim(row, index);
        const auto *value = php::detail::probeDim(row, field);
        // EG(uninitialized_zval) is null too. Distinguish its address from
        // an actual null field, which array_column must include.
        if (!key || !value || value == php::undef() || Z_TYPE_P(value) > IS_STRING ||
            (Z_TYPE_P(key) != IS_LONG && Z_TYPE_P(key) != IS_STRING)) {
            return fallback();
        }
        zval copy;
        ZVAL_COPY(&copy, value);
        if (Z_TYPE_P(key) == IS_LONG) {
            zend_hash_index_update(result.array(), Z_LVAL_P(key), &copy);
        } else {
            zend_symtable_update(result.array(), Z_STR_P(key), &copy);
        }
    } ZEND_HASH_FOREACH_END();
    return result;
}

template <bool KeepNull, typename Key>
static zend_always_inline php::Variant typephp_select_dim(const php::Array &base, const Key &key, php::Int fallback) {
    auto *slot = php::detail::findDim(base.array(), key);
    if (slot) {
        if (Z_TYPE_P(slot) == IS_INDIRECT) {
            slot = Z_INDIRECT_P(slot);
        }
        ZVAL_DEREF(slot);
        if (Z_TYPE_P(slot) > (KeepNull ? IS_UNDEF : IS_NULL)) {
            return php::copyValue(*slot);
        }
    }
    return php::copyValue(fallback);
}

// Array::get owns the read value, unlike a mixed receiver's item() view.
static inline php::Variant typephp_read_array_string(const php::Array &base, zend_string *key) {
    return {php::detail::findDim(Z_ARRVAL_P(base.unwrap_ptr()), key), php::Ctor::CopyRef};
}

// A value-consuming read needs neither a writable view nor a second copy.
static zend_always_inline php::Variant typephp_copy_dim(php::Variant &base, const php::String &key) {
    const auto *root = base.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(root) != IS_ARRAY)) {
        return php::copyValue(base.item(key, false));
    }
    auto *value = php::detail::findDim(Z_ARRVAL_P(root), key);
    return php::copyValue(value ? *value : *php::undef());
}

static inline bool typephp_dim_is_string(php::Variant &base, const php::String &key) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), key);
    return value ? Z_TYPE_P(value) == IS_STRING : typephp_copy_dim(base, key).isString();
}

// Match Variant::item(key, false), including indirect and reference views.
template <typename Key>
static inline php::Variant typephp_read_dim(php::Variant &base, const Key &key) {
    const auto *root = base.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(root) != IS_ARRAY)) {
        return base.item(key, false);
    }
    zval *value = php::detail::findDim(Z_ARRVAL_P(root), key);
    if (!value) {
        return php::Variant(php::undef());
    }
    if constexpr (php::is_integral_non_bool_v<Key>) {
        php::throwErrorIfOccurred();
    }
    return php::Variant(value, php::zval_wrap(value));
}

namespace typephp_detail {
// The first pass is entirely read-only. A failed guard must allow the
// ordinary destructuring code to observe the original target values.
template <bool Commit, typename... Targets>
static inline bool unpackList(const zval *array, Targets &...targets) {
    if constexpr (!Commit) {
        if (Z_TYPE_P(array) != IS_ARRAY || !HT_IS_PACKED(Z_ARRVAL_P(array)) ||
            Z_ARRVAL_P(array)->nNumUsed < sizeof...(targets)) {
            return false;
        }
    }
    const zval *next = Z_ARRVAL_P(array)->arPacked;
    auto visit = [&](auto &target) {
        const zval *source = next++;
        if constexpr (std::is_same_v<std::decay_t<decltype(target)>, std::nullptr_t>) {
            return true;
        } else if constexpr (std::is_same_v<std::decay_t<decltype(target)>, php::Variant>) {
            if constexpr (Commit) {
                ZVAL_COPY_VALUE(target.ptr(), source);
                return true;
            }
            return !Z_ISUNDEF_P(source) && Z_TYPE_P(source) <= IS_DOUBLE && Z_TYPE_P(target.ptr()) <= IS_DOUBLE;
        } else {
            return std::apply([&](auto &...children) { return unpackList<Commit>(source, children...); }, target);
        }
    };
    return (visit(targets) && ...);
}
} // namespace typephp_detail

template <typename... Targets>
static zend_always_inline bool typephp_unpack_scalars(const php::Variant &base, Targets &&...targets) {
    const auto *array = base.const_ptr();
    return !EG(exception) && typephp_detail::unpackList<false>(array, targets...)
        && typephp_detail::unpackList<true>(array, targets...);
}

template <typename Key, typename... Targets>
static zend_always_inline bool typephp_unpack_row(const php::Array &base, const Key &index, Targets &&...targets) {
    const auto *row = php::detail::probeDim(base.const_ptr(), index);
    return row && !EG(exception) && typephp_detail::unpackList<false>(row, targets...)
        && typephp_detail::unpackList<true>(row, targets...);
}

template <typename... Targets>
static zend_always_inline bool typephp_try_unpack_next(php::ArraySnapshotIterator &iterator,
                                                        const php::Variant &previous, Targets &&...targets) {
    // Replacing a previous slow-path row can invoke a destructor. In that
    // case the ordinary cursor must assign the new row before destructuring.
    return Z_TYPE_P(previous.const_ptr()) <= IS_DOUBLE && iterator.tryConsumeArray([&](const zval *row) {
        return typephp_detail::unpackList<false>(row, targets...) && typephp_detail::unpackList<true>(row, targets...);
    });
}

struct TypePhpKeyedTarget {
    zend_string *key;
    php::Variant &target;
};

// Resolve each non-numeric literal key once. No writes are observable until
// every source and destination is known to be independent of user callbacks.
template <size_t N>
static zend_always_inline bool typephp_unpack_keys(const php::Array &base, const TypePhpKeyedTarget (&fields)[N]) {
    const auto *root = base.const_ptr();
    if (UNEXPECTED(EG(exception) || Z_TYPE_P(root) != IS_ARRAY)) {
        return false;
    }
    auto *table = Z_ARRVAL_P(root);
    if (HT_IS_PACKED(table) || table->nNumUsed < N) {
        return false;
    }
    const zval *values[N];
    for (size_t i = 0; i < N; ++i) {
        // Records often preserve declaration order. Verify identity on every
        // access so holes, reordered keys and different layouts are harmless.
        const auto *bucket = &table->arData[i];
        const auto *value = !Z_ISUNDEF(bucket->val) && bucket->key == fields[i].key
            ? &bucket->val : php::detail::findDim(table, fields[i].key);
        if (UNEXPECTED(!value || Z_ISUNDEF_P(value) || Z_TYPE_P(value) > IS_DOUBLE ||
                       Z_TYPE_P(fields[i].target.ptr()) > IS_DOUBLE)) {
            return false;
        }
        values[i] = value;
    }
    for (size_t i = 0; i < N; ++i) {
        ZVAL_COPY_VALUE(fields[i].target.ptr(), values[i]);
    }
    return true;
}

// Only exact positional integer lists for compiler-proven leaf callbacks.
// Objects, references, named arguments and non-lists all require Zend binding.
template <auto Function, typename Fallback, size_t... I>
static inline php::Variant typephp_call_packed(const php::Array &args, Fallback fallback, std::index_sequence<I...>) {
    const auto *table = args.array();
    if (EXPECTED(HT_IS_PACKED(table) && table->nNumUsed == sizeof...(I)
                 && HT_IS_WITHOUT_HOLES(table) && !EG(exception)
                 && ((Z_TYPE(table->arPacked[I]) == IS_LONG) && ...))) {
        return Function(Z_LVAL(table->arPacked[I])...);
    }
    return fallback();
}

// A discarded assignment result needs an owned value, never a writable
// view of the bucket. Acquire it before releasing the previous destination.
template <typename Key>
static zend_always_inline void typephp_read_dim_into(php::Variant &target, php::Variant &base, const Key &key) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), key);
    if (UNEXPECTED(!value || Z_ISUNDEF_P(value) || Z_TYPE_P(target.ptr()) >= IS_REFERENCE)) {
        if constexpr (std::is_same_v<Key, php::Variant>) {
            target = base.item(key, false);
        } else {
            target = typephp_read_dim(base, key);
        }
        return;
    }
    if constexpr (php::is_integral_non_bool_v<Key>) {
        php::throwErrorIfOccurred();
        if (Z_TYPE_P(value) == IS_LONG && Z_TYPE_P(target.ptr()) <= IS_DOUBLE) {
            ZVAL_LONG(target.ptr(), Z_LVAL_P(value));
            return;
        }
    }
    php::detail::tryAssignPlainValue(target.ptr(), value);
}

// Only native scalar cases consume a borrowed bucket. Keep an owned
// snapshot for conversions which may run PHP and invalidate the table.
namespace php::detail {
template <typename Convert, typename... Keys>
static inline Int convertDimOr(const zval *value, Int fallback, Convert convert, const Variant &base, const Keys &...keys) {
    Int converted = fallback;
    {
        Variant result(value);
        if (value || exists(base, {{ArrayDimFetch, Variant(keys)}...}, result)) {
            converted = convert(result);
        }
    }
    throwErrorIfOccurred();
    return converted;
}
} // namespace php::detail

template <typename... Keys>
static inline php::Int typephp_int_dim_or(php::Int fallback, const php::Variant &base, const Keys &...keys) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), keys...);
    if (value) {
        if (Z_TYPE_P(value) == IS_LONG) {
            return Z_LVAL_P(value);
        }
        if (Z_TYPE_P(value) <= IS_NULL) {
            return fallback;
        }
    }
    return php::detail::convertDimOr(value, fallback, [](const php::Variant &v) { return v.toInt(); }, base, keys...);
}

template <typename... Keys>
static inline php::Int typephp_strlen_dim_or(zend_function *fn, php::Int fallback_length,
                                             const php::Variant &base, const Keys &...keys) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), keys...);
    if (value) {
        if (Z_TYPE_P(value) == IS_STRING) {
            return static_cast<php::Int>(Z_STRLEN_P(value));
        }
        if (Z_TYPE_P(value) <= IS_NULL) {
            return fallback_length;
        }
    }
    // Keep Zend's argument checks and diagnostics for every non-string.
    return php::detail::convertDimOr(value, fallback_length, [fn](const php::Variant &v) {
        return php::call(fn, php::VarList{v}).toInt();
    }, base, keys...);
}

// Consume a coalesced integer directly. Non-integers and overloaded offsets
// use the ordinary lookup and PHPX arithmetic, including conversions/errors.
template <bool Subtract, typename... Keys>
static inline php::Variant typephp_dim_arithmetic(php::Int fallback, php::Int amount,
                                                  const php::Variant &base, const Keys &...keys) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), keys...);
    if (value && (Z_TYPE_P(value) == IS_LONG || Z_TYPE_P(value) <= IS_NULL)) {
        zval lhs, rhs, result;
        ZVAL_LONG(&lhs, Z_TYPE_P(value) == IS_LONG ? Z_LVAL_P(value) : fallback);
        ZVAL_LONG(&rhs, amount);
        if constexpr (Subtract) {
            fast_long_sub_function(&result, &lhs, &rhs);
        } else {
            fast_long_add_function(&result, &lhs, &rhs);
        }
        return php::Variant(&result, php::Ctor::Move);
    }
    php::Variant operand(value);
    if (!value && !php::exists(base, {{php::ArrayDimFetch, php::Variant(keys)}...}, operand)) {
        operand = fallback;
    }
    return Subtract ? operand - amount : operand + amount;
}
