#pragma once
#include "std/string.h"
#include <algorithm>

namespace php::detail {
struct StringSpan {
    const char *data;
    size_t length;
};

inline StringSpan substringSpan(const zend_string *source, Int offset, std::optional<Int> length) {
    const size_t size = ZSTR_LEN(source);
    size_t start;
    if (offset < 0) {
        const size_t distance = static_cast<size_t>(-(offset + 1)) + 1;
        start = distance > size ? 0 : size - distance;
    } else {
        start = (std::min)(static_cast<size_t>(offset), size);
    }
    size_t count = size - start;
    if (length) {
        if (*length < 0) {
            const size_t omitted = static_cast<size_t>(-(*length + 1)) + 1;
            count = omitted >= count ? 0 : count - omitted;
        } else {
            count = (std::min)(count, static_cast<size_t>(*length));
        }
    }
    return {ZSTR_VAL(source) + start, count};
}

inline bool defaultTrimByte(unsigned char byte) {
    // PHP's default trim set excludes form feed and all non-ASCII bytes.
    return byte <= ' ' && (byte == ' ' || byte == '\n' || byte == '\r' || byte == '\t' || byte == '\v' || byte == '\0');
}

template <typename Contains>
StringSpan trimSpan(StringSpan input, int mode, Contains contains) {
    const char *start = input.data;
    const char *end = start + input.length;
    // Keep the consuming edge contiguous with the loop back edge.
    if (mode & 1) {
        while (start != end && EXPECTED(contains(static_cast<unsigned char>(*start)))) {
            ++start;
        }
    }
    if (mode & 2) {
        while (start != end && EXPECTED(contains(static_cast<unsigned char>(end[-1])))) {
            --end;
        }
    }
    return {start, static_cast<size_t>(end - start)};
}
}  // namespace php::detail
