#pragma once

#include "phpx.h"

namespace php::detail {

// Shared by ordinary Variant assignment and iterator assignment. References
// and indirect writable views retain their specialized assignment semantics.
// target must be the raw wrapper slot (ptr()), not the resolved direct_ptr().
static zend_always_inline bool tryAssignPlainValue(zval *target, const zval *source) {
    if (UNEXPECTED(Z_TYPE_P(target) >= IS_REFERENCE)) {
        return false;
    }
    zval previous;
    ZVAL_COPY_VALUE(&previous, target);
    // Acquire the source before releasing the previous value: source can be
    // target itself or a value inside the container currently held by target.
    zval_copy(target, source);
    if (Z_REFCOUNTED(previous)) {
        zval_ptr_dtor(&previous);
    }
    throwErrorIfOccurred();
    return true;
}

}  // namespace php::detail
