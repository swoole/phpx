#include "std/string.h"
#include <algorithm>
#include <iterator>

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

template <typename Contains>
TrimSpan trimSpan(const String &source, int mode, Contains contains) {
    const char *start = source.data();
    const char *end = start + source.length();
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
TrimSpan maskedTrimSpan(const String &source, int mode, const TrimMask &mask) {
    const char *start = source.data();
    const char *end = start + source.length();
    const auto contains = [&](char byte) { return mask.bytes[static_cast<unsigned char>(byte)] != 0; };
    // Standard bounded find unrolls the table scan without speculative overreads.
    if (mode & 1) {
        start = std::find_if_not(start, end, contains);
    }
    if (mode & 2) {
        end = std::find_if_not(std::make_reverse_iterator(end), std::make_reverse_iterator(start), contains).base();
    }
    return {start, static_cast<size_t>(end - start)};
}

zend_always_inline String caseFromSpan(const String &source, TrimSpan span, bool upper) {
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
}  // namespace

Int trimLength(const String &source, int mode) {
    return static_cast<Int>(trimSpan(source, mode, defaultTrimByte).length);
}

String trimCase(const String &source, int mode, bool upper) {
    return caseFromSpan(source, trimSpan(source, mode, defaultTrimByte), upper);
}

Int trimLength(const String &source, int mode, const TrimMask &mask) {
    return static_cast<Int>(maskedTrimSpan(source, mode, mask).length);
}

String trimCase(const String &source, int mode, bool upper, const TrimMask &mask) {
    return caseFromSpan(source, maskedTrimSpan(source, mode, mask), upper);
}
}  // namespace php::fn
