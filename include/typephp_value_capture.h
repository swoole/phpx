#pragma once

#include <phpx.h>

namespace php::detail {

// Aggregate initialization constructs the Variant directly in this storage:
// a prvalue keeps C++17 copy elision, while an lvalue keeps its value snapshot.
// Union storage lets scalar/non-owning values end their lifetime without the
// out-of-line Variant destructor. Refcounted owners retain that destructor.
struct ValueCapture {
    union {
        Variant value;
    };

    const Variant &get() const noexcept { return value; }

    ~ValueCapture() {
        if (!value.isIndirect() && Z_REFCOUNTED_P(value.ptr())) {
            value.~Variant();
        }
    }
};

}  // namespace php::detail
