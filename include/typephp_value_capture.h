#pragma once

#include <phpx.h>

namespace php::detail {

// Aggregate initialization constructs the Variant directly in this storage:
// a prvalue keeps C++17 copy elision, while an lvalue keeps its value snapshot.
// Union storage lets scalar/non-owning values end their lifetime without the
// out-of-line Variant destructor. Refcounted owners retain that destructor.
// Naming the union itself makes its explicit destructor available to Clang.
union ValueCapture {
    Variant value;

    // A native numeric operation on these slots never invokes user code.
    // References, indirect views and coercions still require a snapshot.
    static bool canBorrowNumber(const Variant &value) noexcept {
        const auto type = Z_TYPE_P(value.const_ptr());
        return type == IS_LONG || type == IS_DOUBLE;
    }

    const Variant &get() const noexcept { return value; }

    ~ValueCapture() {
        if (!value.isIndirect() && Z_REFCOUNTED_P(value.ptr())) {
            value.~Variant();
        }
    }
};

}  // namespace php::detail
