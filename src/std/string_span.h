#pragma once
#include "std/string.h"
#include <algorithm>

namespace php::detail {
struct StringSpan {
    const char *data;
    size_t length;
};

inline StringSpan substringSpan(const String &source, Int offset, std::optional<Int> length) {
    const size_t size = source.length();
    size_t start;
    if (offset < 0) {
        const size_t distance = static_cast<size_t>(-(offset + 1)) + 1;
        start = distance > size ? 0 : size - distance;
    } else {
        start = std::min(static_cast<size_t>(offset), size);
    }
    size_t count = size - start;
    if (length) {
        if (*length < 0) {
            const size_t omitted = static_cast<size_t>(-(*length + 1)) + 1;
            count = omitted >= count ? 0 : count - omitted;
        } else {
            count = std::min(count, static_cast<size_t>(*length));
        }
    }
    return {source.data() + start, count};
}
}  // namespace php::detail
