/*
  +----------------------------------------------------------------------+
  | AOT Stdlib - Direct C++ wrappers for PHP string functions             |
  +----------------------------------------------------------------------+
  | Eliminates zend_call_function overhead by directly calling Zend APIs  |
  +----------------------------------------------------------------------+
*/

#pragma once

#include "phpx.h"
#include <algorithm>
#include <optional>

namespace php::detail {
// The caller has checked allocation size and the pattern is non-empty.
// Doubling the written prefix avoids one memcpy per repetition.
static inline void fillPattern(char *out, size_t length, const char *pattern, size_t size) {
    if (size == 1) {
        memset(out, *pattern, length);
        return;
    }
    size_t written = (std::min)(length, size);
    memcpy(out, pattern, written);
    while (written < length) {
        const auto chunk = (std::min)(written, length - written);
        memcpy(out + written, out, chunk);
        written += chunk;
    }
}

// width exceeds the input length and the caller validated side and pattern.
inline String padString(zend_string *input, size_t width, const char *pattern, size_t size, Int side) {
    const size_t extra = width - ZSTR_LEN(input);
    const size_t left = side == PHP_STR_PAD_LEFT ? extra : (side == PHP_STR_PAD_BOTH ? extra / 2 : 0);
    auto *result = zend_string_safe_alloc(1, width, 0, false);
    char *out = ZSTR_VAL(result);
    if (left) {
        fillPattern(out, left, pattern, size);
    }
    memcpy(out + left, ZSTR_VAL(input), ZSTR_LEN(input));
    if (extra > left) {
        fillPattern(out + left + ZSTR_LEN(input), extra - left, pattern, size);
    }
    out[width] = '\0';
    return String(result, Ctor::Move);
}

// The caller validates a non-empty needle and an expanding replacement respectively.
PHPX_API Int countSubstring(const zend_string *source, const String &needle);
PHPX_API String expandByte(zend_string *source, char byte, const String &replacement);
} // namespace php::detail

namespace php::fn {

// ========================
// str_starts_with(string $haystack, string $needle): bool
// ========================
inline Bool str_starts_with(const String &haystack, const String &needle) {
    return zend_string_starts_with(haystack.str(), needle.str());
}

// ========================
// str_ends_with(string $haystack, string $needle): bool
// ========================
inline Bool str_ends_with(const String &haystack, const String &needle) {
    size_t hlen = ZSTR_LEN(haystack.str());
    size_t nlen = ZSTR_LEN(needle.str());
    return hlen >= nlen && memcmp(ZSTR_VAL(haystack.str()) + hlen - nlen, ZSTR_VAL(needle.str()), nlen) == 0;
}

// ========================
// str_contains(string $haystack, string $needle): bool
// ========================
inline Bool str_contains(const String &haystack, const String &needle) {
    const char *found = (const char *) php_memnstr(ZSTR_VAL(haystack.str()),
                                                   ZSTR_VAL(needle.str()),
                                                   ZSTR_LEN(needle.str()),
                                                   ZSTR_VAL(haystack.str()) + ZSTR_LEN(haystack.str()));
    return found != nullptr;
}

// ========================
// lcfirst(string $s): string
// ========================
inline String lcfirst(const String &s) {
    if (s.length() == 0) {
        return String();
    }
    if (s.data()[0] < 'A' || s.data()[0] > 'Z') {
        return s;
    }
    zend_string *result = zend_string_alloc(s.length(), 0);
    ZSTR_VAL(result)[s.length()] = '\0';
    memcpy(ZSTR_VAL(result), s.data(), s.length());
    ZSTR_VAL(result)[0] = (char) (ZSTR_VAL(result)[0] + 32);
    return String(result, Ctor::Move);
}

// ========================
// explode(string $delimiter, string $string, int $limit = PHP_INT_MAX): array
// ========================
Array explode(const String &delimiter, const String &string, Int limit = ZEND_LONG_MAX);

// Whole-expression consumers that avoid the intermediate token array.
PHPX_API Int explodeCount(const String &separator, const String &source, Int limit = ZEND_LONG_MAX);
PHPX_API String explodeJoin(const String &glue, const String &separator, const String &source);

// ========================
// implode(string $glue, array $pieces): string
// join(...) — alias
// ========================
String implode(const String &glue, const Array &pieces);
inline String join(const String &glue, const Array &pieces) {
    return implode(glue, pieces);
}

// ========================
// strpos / stripos / strrpos / strripos
// ========================
Variant strpos(const String &haystack, const String &needle, Int offset = 0);
Variant stripos(const String &haystack, const String &needle, Int offset = 0);
Variant strrpos(const String &haystack, const String &needle, Int offset = 0);

// ========================
// strstr / stristr
// ========================
Variant strstr(const String &haystack, const String &needle, bool before_needle = false);
Variant stristr(const String &haystack, const String &needle, bool before_needle = false);

// ========================
// substr(string $s, int $offset, ?int $length = null): string
// ========================
String substr(const String &s, Int offset, const Variant &length = Variant());

// ========================
// trim / ltrim / rtrim
// Pass nullptr/0 for what/what_len to use default whitespace chars.
// Mode: 1=left, 2=right, 3=both.
// ========================
inline String trim(const String &s, const char *what = nullptr, size_t what_len = 0) {
    return String(php_trim(s.str(), what, what_len, 3), Ctor::Move);
}
inline String ltrim(const String &s, const char *what = nullptr, size_t what_len = 0) {
    return String(php_trim(s.str(), what, what_len, 1), Ctor::Move);
}
inline String rtrim(const String &s, const char *what = nullptr, size_t what_len = 0) {
    return String(php_trim(s.str(), what, what_len, 2), Ctor::Move);
}

// Default-whitespace trim consumers; no temporary trimmed string.
PHPX_API Int trimLength(const String &source, int mode);
PHPX_API String trimCase(const String &source, int mode, bool upper);

// A compile-time character list, expanded once into a direct byte lookup table.
struct TrimMask {
    unsigned char bytes[256];
    constexpr TrimMask(uint64_t a, uint64_t b, uint64_t c, uint64_t d) : bytes{} {
        const uint64_t words[] = {a, b, c, d};
        for (size_t byte = 0; byte < 256; ++byte) {
            bytes[byte] = (words[byte >> 6] >> (byte & 63)) & 1;
        }
    }
};

PHPX_API String deleteBytes(const String &source, const TrimMask &mask, const String &characters);
PHPX_API Variant explodeItem(const String &delimiter, const String &source, Int index, Int limit = ZEND_LONG_MAX);
PHPX_API Variant explodeItem(const String &delimiter, const String &source, const Variant &index, Int limit = ZEND_LONG_MAX);
class ExplodeTokens {
    String delimiter_;
    String source_;
    Int limit_;
public:
    PHPX_API ExplodeTokens(String delimiter, String source, Int limit = ZEND_LONG_MAX);
    // Keep the special members previously exported by the Windows DLL.
    PHPX_API ExplodeTokens(const ExplodeTokens &) = default;
    PHPX_API ExplodeTokens(ExplodeTokens &&) = default;
    PHPX_API ExplodeTokens &operator=(const ExplodeTokens &) = default;
    PHPX_API ExplodeTokens &operator=(ExplodeTokens &&) = default;
    PHPX_API ~ExplodeTokens() = default;
    PHPX_API Variant item(Int index) const;
    PHPX_API Variant item(const Variant &index) const;
};

PHPX_API Int trimLength(const String &source, int mode, const TrimMask &mask);
PHPX_API String trimCase(const String &source, int mode, bool upper, const TrimMask &mask);

// Typed consumers of a normalized substr range; no substring allocation.
PHPX_API String substrTrim(const String &source, Int offset, std::optional<Int> length, int mode,
                          const TrimMask *mask = nullptr);
PHPX_API String substrCase(const String &source, Int offset, std::optional<Int> length, bool upper);
PHPX_API String substrReplace(const String &search, const String &replacement, const String &source,
                             Int offset, std::optional<Int> length);
PHPX_API String implodeKeys(const String &glue, Array source);

// ========================
// strtolower / strtoupper
// ========================
inline String strtolower(const String &s) {
    size_t slen = s.length();
    if (slen == 0) {
        return String();
    }
    auto result = zend_string_tolower(s.str());
    return String(result, Ctor::Move);
}

inline String strtoupper(const String &s) {
    size_t slen = s.length();
    if (slen == 0) {
        return String();
    }
    auto result = zend_string_toupper(s.str());
    return String(result, Ctor::Move);
}

// ========================
// str_repeat(string $s, int $times): string
// ========================
inline String str_repeat(const String &s, Int times) {
    if (times < 0) {
        php::throwException(zend_ce_value_error,
                            "str_repeat(): Argument #2 ($times) must be greater than or equal to 0");
        return String();
    }
    if (times == 0 || s.empty()) {
        return String();
    }
    auto *result = zend_string_safe_alloc(s.length(), static_cast<size_t>(times), 0, false);
    ZSTR_COPY_CONCAT_PROPERTIES(result, s.str());
    php::detail::fillPattern(ZSTR_VAL(result), ZSTR_LEN(result), s.data(), s.length());
    ZSTR_VAL(result)[ZSTR_LEN(result)] = '\0';
    return String(result, Ctor::Move);
}

// ========================
// dirname / basename
// ========================
String dirname(const String &path, int levels = 1);
String basename(const String &path, const String &suffix = empty_string);

// ucfirst(string $s): string
inline String ucfirst(const String &s) {
    if (s.length() == 0) {
        return String();
    }
    if (s.data()[0] < 'a' || s.data()[0] > 'z') {
        return s;
    }
    zend_string *result = zend_string_alloc(s.length(), 0);
    ZSTR_VAL(result)[s.length()] = '\0';
    memcpy(ZSTR_VAL(result), s.data(), s.length());
    ZSTR_VAL(result)[0] = (char) (ZSTR_VAL(result)[0] - 32);
    return String(result, Ctor::Move);
}

// ========================
// ord(string $s): int
// ========================
#if PHP_VERSION_ID >= 80500
PHPX_API Int ordNonByte(const String &s);
#endif
inline Int ord(const String &s) {
#if PHP_VERSION_ID >= 80500
    if (UNEXPECTED(s.length() != 1)) {
        return ordNonByte(s);
    }
#endif
    if (s.length() == 0) {
        return 0;
    }
    return static_cast<Int>(static_cast<unsigned char>(s.data()[0]));
}

// ========================
// chr(int $codepoint): string
// ========================
#if PHP_VERSION_ID >= 80500
PHPX_API String chrOutOfRange(Int c);
#endif
inline String chr(Int c) {
#if PHP_VERSION_ID >= 80500
    if (UNEXPECTED(static_cast<zend_ulong>(c) > 255)) {
        return chrOutOfRange(c);
    }
#endif
    return String(zend_one_char_string[static_cast<unsigned char>(c)], Ctor::Copy);
}

// Strict integer validation for mixed TypePHP arguments. Both validation
// and chr's byte conversion stay native; no runtime function dispatch.
PHPX_API String chrChecked(const Variant &value);

}  // namespace php::fn
