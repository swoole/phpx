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

}  // namespace php::detail
