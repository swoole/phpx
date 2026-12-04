#include "std/misc.h"
#include <algorithm>

namespace php::fn {

Variant unserialize_substr(const String &source, Int offset, const Array &options) {
    // Keep both inputs alive across option conversion, autoload, __wakeup,
    // __unserialize and error handlers that may replace the caller's values.
    String input(source.str());
    Array stable_options(options.unwrap_ptr());
    const size_t size = input.length();
    size_t start;
    if (offset < 0) {
        // Avoid negating PHP_INT_MIN.
        const size_t distance = static_cast<size_t>(-(offset + 1)) + 1;
        start = distance > size ? 0 : size - distance;
    } else {
        start = std::min(static_cast<size_t>(offset), size);
    }
    Variant result(nullptr);
    // The parser always sees the original NUL terminator. Interior slices
    // cannot use this entry point: a length alone does not bound its scanner.
    php_unserialize_with_options(result.ptr(), input.data() + start, size - start,
                                 stable_options.empty() ? nullptr : stable_options.array(), "unserialize");
    throwErrorIfOccurred();
    return result;
}
}  // namespace php::fn
