#include "std/string.h"

namespace php::fn {
namespace {
struct TrimSpan {
    const char *data;
    size_t length;
};

bool defaultTrimByte(unsigned char byte) {
    // PHP's default trim set excludes form feed and all non-ASCII bytes.
    return byte <= ' ' && (byte == ' ' || byte == '\n' || byte == '\r' || byte == '\t' || byte == '\v' || byte == '\0');
}

TrimSpan defaultTrimSpan(const String &source, int mode) {
    const char *start = source.data();
    const char *end = start + source.length();
    // Keep the consuming edge contiguous with the loop back edge.
    if (mode & 1) {
        while (start != end && EXPECTED(defaultTrimByte(*start))) {
            ++start;
        }
    }
    if (mode & 2) {
        while (start != end && EXPECTED(defaultTrimByte(end[-1]))) {
            --end;
        }
    }
    return {start, static_cast<size_t>(end - start)};
}
}  // namespace

Int trimLength(const String &source, int mode) {
    return static_cast<Int>(defaultTrimSpan(source, mode).length);
}

String trimCase(const String &source, int mode, bool upper) {
    const auto span = defaultTrimSpan(source, mode);
    if (span.length == source.length()) {
        // Preserve Zend's allocation-free path for unchanged case and edges.
        return upper ? strtoupper(source) : strtolower(source);
    }
    if (span.length == 0) {
        return String();
    }
    auto *result = zend_string_alloc(span.length, false);
    if (upper) {
        zend_str_toupper_copy(ZSTR_VAL(result), span.data, span.length);
    } else {
        zend_str_tolower_copy(ZSTR_VAL(result), span.data, span.length);
    }
    ZSTR_VAL(result)[span.length] = '\0';
    return String(result, Ctor::Move);
}
}  // namespace php::fn
