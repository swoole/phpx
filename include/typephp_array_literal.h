#pragma once

#include "typephp_value_capture.h"

namespace php::detail {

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
