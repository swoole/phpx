#pragma once

#include "typephp_value_capture.h"

namespace php::detail {

// Capture native integers in source order before allocating the packed table.
template <size_t Count>
inline Array arrayFromIntegers(const Int (&values)[Count]) {
    auto *table = zend_new_array(Count);
    zend_hash_real_init(table, true);
    ZEND_HASH_FILL_PACKED(table) {
        for (const auto value : values) {
            ZEND_HASH_FILL_SET_LONG(value);
            ZEND_HASH_FILL_NEXT();
        }
    } ZEND_HASH_FILL_END();
    return Array::adoptArray(table);
}

struct StringKeyValueCapture {
    zend_string *key;
    ValueCapture value;

    // The caller holds keys alive. Moving a value snapshots an indirect
    // prvalue at the original pair-construction point.
    template <typename Value>
    StringKeyValueCapture(zend_string *name, Value &&source)
        : key(name), value{{Variant(std::forward<Value>(source))}} {}
};

// Consumes captured values; the caller continues to hold the keys alive.
PHPX_API Array arrayFromStringEntries(StringKeyValueCapture *entries, size_t count);

// Only distinct literal keys that cannot normalize to integers reach
// this builder. Entries own their values before the first insertion.
template <size_t Count>
inline Array arrayFromUniqueStringEntries(StringKeyValueCapture (&entries)[Count]) {
    Array result(Count);
    auto *table = result.array();
    for (auto &entry : entries) {
        auto *value = entry.value.value.ptr();
        zend_hash_add_new(table, entry.key, value);
        ZVAL_UNDEF(value);
    }
    return result;
}

}  // namespace php::detail
