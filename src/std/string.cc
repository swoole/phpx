/*
  +----------------------------------------------------------------------+
  | AOT Stdlib - Direct C++ wrappers for PHP string functions             |
  +----------------------------------------------------------------------+
  | Implementation of complex string functions                            |
  +----------------------------------------------------------------------+
*/

#include "std/string.h"
#include <algorithm>
#include <vector>
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

extern "C" {
// php_explode_negative_limit is PHPAPI in string.c but not declared in php_string.h
PHPAPI void php_explode_negative_limit(const zend_string *delim, zend_string *str, zval *return_value, zend_long limit);
}

namespace php::detail {

static inline size_t countByte(const char *cursor, const char *end, char byte) {
    size_t count = 0;
    // Consume only complete vectors. Widen each block before accumulating so
    // long runs of the same byte cannot overflow an eight-bit lane.
#if defined(__SSE2__) || defined(_M_X64)
    if (end - cursor >= 16) {
        const auto needle = _mm_set1_epi8(byte);
        const auto zero = _mm_setzero_si128();
        auto sums = zero;
        do {
            const auto chunk = _mm_loadu_si128(reinterpret_cast<const __m128i *>(cursor));
            const auto matches = _mm_sub_epi8(zero, _mm_cmpeq_epi8(chunk, needle));
            sums = _mm_add_epi64(sums, _mm_sad_epu8(matches, zero));
            cursor += 16;
        } while (end - cursor >= 16);
        uint64_t lanes[2];
        memcpy(lanes, &sums, sizeof(lanes));
        count = static_cast<size_t>(lanes[0] + lanes[1]);
    }
#elif defined(__aarch64__) && defined(__ARM_NEON)
    const auto needle = vdupq_n_u8(static_cast<uint8_t>(byte));
    while (end - cursor >= 16) {
        const auto chunk = vld1q_u8(reinterpret_cast<const uint8_t *>(cursor));
        count += vaddvq_u8(vshrq_n_u8(vceqq_u8(chunk, needle), 7));
        cursor += 16;
    }
#endif
    return count + std::count(cursor, end, byte);
}

Int countSubstring(const zend_string *source, const String &needle) {
    const auto *pattern = needle.str();
    const auto length = ZSTR_LEN(pattern);
    const auto *data = ZSTR_VAL(pattern);
    ZEND_ASSERT(length != 0);
    const char *cursor = ZSTR_VAL(source);
    const char *end = cursor + ZSTR_LEN(source);
    if (length == 1) {
        return static_cast<Int>(countByte(cursor, end, *data));
    }
    const auto countMatches = [&](size_t width) {
        Int count = 0;
        while (const char *match = php_memnstr(cursor, data, width, end)) {
            ++count;
            cursor = match + width;
        }
        return count;
    };
    // php_memnstr checks the first and last bytes separately. A known pair
    // has no interior, so the compiler can remove memcmp from the loop.
    return length == 2 ? countMatches(2) : countMatches(length);
}

String expandByte(zend_string *source, char byte, const String &replacement) {
    ZEND_ASSERT(replacement.length() > 1);
    // Expansion needs the exact size. Reuse the byte count instead of
    // doing two passes of substring searches in php_str_to_str().
    const char *cursor = ZSTR_VAL(source);
    const char *end = cursor + ZSTR_LEN(source);
    size_t matches = countByte(cursor, end, byte);
    if (!matches) {
        return String(source);
    }
    auto *result = zend_string_safe_alloc(matches, replacement.length() - 1, ZSTR_LEN(source), false);
    char *out = ZSTR_VAL(result);
    do {
        const char *hit = static_cast<const char *>(memchr(cursor, byte, end - cursor));
        memcpy(out, cursor, hit - cursor);
        out += hit - cursor;
        memcpy(out, replacement.data(), replacement.length());
        out += replacement.length();
        cursor = hit + 1;
    } while (--matches);
    memcpy(out, cursor, end - cursor);
    ZSTR_VAL(result)[ZSTR_LEN(result)] = '\0';
    return String(result, Ctor::Move);
}

} // namespace php::detail

namespace php::fn {

#if PHP_VERSION_ID >= 80500
Int ordNonByte(const String &s) {
    // An error handler may replace the caller's String. Capture the result
    // before invoking it, exactly as a by-value PHP argument would.
    const bool empty = s.empty();
    const Int result = empty ? 0 : static_cast<Int>(static_cast<unsigned char>(s.data()[0]));
    zend_error(E_DEPRECATED,
               empty ? "ord(): Providing an empty string is deprecated"
                     : "ord(): Providing a string that is not one byte long is deprecated. Use ord($str[0]) instead");
    throwErrorIfOccurred();
    return result;
}

String chrOutOfRange(Int c) {
    zend_error(E_DEPRECATED,
               "chr(): Providing a value not in-between 0 and 255 is deprecated, this is because a byte value must be in "
               "the [0, 255] interval. The value used will be constrained using %% 256");
    throwErrorIfOccurred();
    return String(zend_one_char_string[static_cast<unsigned char>(c)], Ctor::Copy);
}
#endif

String chrChecked(const Variant &value) {
    auto *raw = value.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(raw) != IS_LONG)) {
        throwExceptionEx(zend_ce_type_error,
                         0,
                         "chr(): Argument #1 ($codepoint) must be of type int, %s given",
                         zend_zval_value_name(raw));
        return {};
    }
    return php::fn::chr(Z_LVAL_P(raw));
}

// ========================
// explode
// ========================

Array explode(const String &delimiter, const String &string, Int limit) {
    if (UNEXPECTED(delimiter.empty())) {
        php::throwException(zend_ce_value_error, "explode(): Argument #1 ($separator) must not be empty");
        return Array();
    }

    Array result;

    if (string.empty()) {
        if (limit >= 0) {
            result.append(empty_string);
        }
        return result;
    }

    if (limit > 1) {
        php_explode(delimiter.str(), string.str(), result.ptr(), limit);
    } else if (limit < 0) {
        php_explode_negative_limit(delimiter.str(), string.str(), result.ptr(), limit);
    } else {
        // limit == 0 or 1: return the whole string as a single element
        result.append(string);
    }

    return result;
}

// ========================
// implode
// ========================

static String implodeWithConversions(const String &glue, const Array &pieces) {
    Variant result;
    {
        // Element conversion may invoke user code that replaces either input.
        String stable_glue(glue);
        Array stable_pieces(pieces.unwrap_ptr());
        php_implode(stable_glue.str(), stable_pieces.array(), result.ptr());
    }
    // Include exceptions raised while releasing the last reference to an element.
    throwErrorIfOccurred();
    return String(result);
}

// A packed string list cannot invoke PHP between measuring and copying.
// Leave conversions and references to php_implode with stable operands.
String implode(const String &glue, const Array &pieces) {
    if (UNEXPECTED(!pieces.isArray() || !glue.isString() || EG(exception))) {
        return implodeWithConversions(glue, pieces);
    }
    auto *table = pieces.array();
    if (!HT_IS_PACKED(table) || !HT_IS_WITHOUT_HOLES(table) || table->nNumUsed < 2) {
        return implodeWithConversions(glue, pieces);
    }
    const size_t separator = glue.length();
    size_t length = 0;
    for (uint32_t i = 0; i < table->nNumUsed; ++i) {
        const auto &value = table->arPacked[i];
        const size_t gap = i ? separator : 0;
        if (Z_TYPE(value) != IS_STRING || gap > ZSTR_MAX_LEN - length || Z_STRLEN(value) > ZSTR_MAX_LEN - length - gap) {
            return implodeWithConversions(glue, pieces);
        }
        length += gap + Z_STRLEN(value);
    }
    auto *result = zend_string_alloc(length, false);
    auto *out = ZSTR_VAL(result);
    for (uint32_t i = 0; i < table->nNumUsed; ++i) {
        if (i && separator) {
            if (separator == 1) {
                *out++ = glue.data()[0];
            } else {
                memcpy(out, glue.data(), separator);
                out += separator;
            }
        }
        const auto &value = table->arPacked[i];
        if (Z_STRLEN(value) == 1) {
            *out++ = Z_STRVAL(value)[0];
        } else {
            memcpy(out, Z_STRVAL(value), Z_STRLEN(value));
            out += Z_STRLEN(value);
        }
    }
    *out = '\0';
    return String(result, Ctor::Move);
}

// ========================
// strpos
// ========================

Variant strpos(const String &haystack, const String &needle, Int offset) {
    const char *found = nullptr;
    size_t haystack_len = haystack.length();
    size_t needle_len = needle.length();

    if (offset < 0) {
        offset += (Int) haystack_len;
    }
    if (offset < 0 || (size_t) offset > haystack_len) {
        php::throwException(zend_ce_value_error,
                            "strpos(): Argument #3 ($offset) must be contained in argument #1 ($haystack)");
        return Variant();
    }

    if (needle_len == 0) {
        return Variant(offset);
    }

    found =
        (const char *) php_memnstr(haystack.data() + offset, needle.data(), needle_len, haystack.data() + haystack_len);

    if (!found) {
        return Variant(false);
    }
    return Variant((Int) (found - haystack.data()));
}

// ========================
// stripos
// ========================

Variant stripos(const String &haystack, const String &needle, Int offset) {
    size_t haystack_len = haystack.length();
    size_t needle_len = needle.length();

    if (offset < 0) {
        offset += (Int) haystack_len;
    }
    if (offset < 0 || (size_t) offset > haystack_len) {
        php::throwException(zend_ce_value_error,
                            "stripos(): Argument #3 ($offset) must be contained in argument #1 ($haystack)");
        return Variant();
    }

    if (needle_len == 0) {
        return Variant(offset);
    }

    const char *found = (const char *) php_memnistr(
        haystack.data() + offset, needle.data(), needle_len, haystack.data() + haystack_len);

    if (!found) {
        return Variant(false);
    }
    return Variant((Int) (found - haystack.data()));
}

// ========================
// strrpos
// ========================

Variant strrpos(const String &haystack, const String &needle, Int offset) {
    size_t haystack_len = haystack.length();
    size_t needle_len = needle.length();

    const char *p, *e;

    if (offset >= 0) {
        if ((size_t) offset > haystack_len) {
            php::throwException(zend_ce_value_error,
                                "strrpos(): Argument #3 ($offset) must be contained in argument #1 ($haystack)");
            return Variant();
        }
        p = haystack.data() + (size_t) offset;
        e = haystack.data() + haystack_len;
    } else {
        if (offset < -ZEND_LONG_MAX || (size_t) (-offset) > haystack_len) {
            php::throwException(zend_ce_value_error,
                                "strrpos(): Argument #3 ($offset) must be contained in argument #1 ($haystack)");
            return Variant();
        }
        p = haystack.data();
        if ((size_t) (-offset) < needle_len) {
            e = haystack.data() + haystack_len;
        } else {
            e = haystack.data() + haystack_len + offset + needle_len;
        }
    }

    if (needle_len == 0) {
        return Variant((Int) (e - haystack.data()));
    }

    const char *found = (const char *) zend_memnrstr(p, needle.data(), needle_len, e);

    if (!found) {
        return Variant(false);
    }
    return Variant((Int) (found - haystack.data()));
}

// ========================
// strstr

Variant strstr(const String &haystack, const String &needle, bool before_needle) {
    size_t haystack_len = haystack.length();
    size_t needle_len = needle.length();

    if (needle_len == 0) {
        // Empty needle matches from the start (PHP 8.x behavior)
        if (before_needle) {
            return Variant(String());
        }
        return Variant(haystack);
    }

    const char *found =
        (const char *) php_memnstr(haystack.data(), needle.data(), needle_len, haystack.data() + haystack_len);

    if (!found) {
        return Variant(false);
    }

    if (before_needle) {
        size_t result_len = (size_t) (found - haystack.data());
        return Variant(String(zend_string_init(haystack.data(), result_len, 0), Ctor::Move));
    }

    size_t result_len = haystack_len - (size_t) (found - haystack.data());
    return Variant(String(zend_string_init(found, result_len, 0), Ctor::Move));
}

// ========================
// stristr
// ========================

Variant stristr(const String &haystack, const String &needle, bool before_needle) {
    size_t haystack_len = haystack.length();
    size_t needle_len = needle.length();

    if (needle_len == 0) {
        if (before_needle) {
            return Variant(String());
        }
        return Variant(haystack);
    }

    // php_stristr is PHPAPI — returns pointer to first occurrence
    const char *found =
        (const char *) php_stristr((char *) haystack.data(), (char *) needle.data(), haystack_len, needle_len);

    if (!found) {
        return Variant(false);
    }

    if (before_needle) {
        size_t result_len = (size_t) (found - haystack.data());
        return Variant(String(zend_string_init(haystack.data(), result_len, 0), Ctor::Move));
    }

    size_t result_len = haystack_len - (size_t) (found - haystack.data());
    return Variant(String(zend_string_init(found, result_len, 0), Ctor::Move));
}

// ========================
// substr
// ========================

String substr(const String &s, Int offset, const Variant &length) {
    const size_t slen = s.length();
    size_t start;
    if (offset < 0) {
        // Compute the magnitude without negating ZEND_LONG_MIN.
        const size_t distance = static_cast<size_t>(-(offset + 1)) + 1;
        start = distance > slen ? 0 : slen - distance;
    } else {
        start = static_cast<size_t>(offset);
    }

    if (start >= slen) {
        return String();
    }

    const size_t remaining = slen - start;
    size_t result_len = remaining;
    if (length.isNull()) {
        // No length specified: take the remainder.
    } else {
        const Int length_int = length.toInt();
        if (length_int < 0) {
            const size_t omitted = static_cast<size_t>(-(length_int + 1)) + 1;
            if (omitted >= remaining) {
                return String();
            }
            result_len = remaining - omitted;
        } else {
            const size_t requested = static_cast<size_t>(length_int);
            result_len = requested < remaining ? requested : remaining;
        }
    }

    return String(zend_string_init(s.data() + start, result_len, 0), Ctor::Move);
}

// ========================
// dirname / basename
// ========================

String dirname(const String &path, int levels) {
    if (levels < 1) {
        php::throwException(zend_ce_value_error,
                            "dirname(): Argument #2 ($levels) must be greater than or equal to 1");
        return String();
    }
    size_t len = path.length();
    if (len == 0) {
        return String();
    }
    char *buf = (char *) emalloc(len + 1);
    memcpy(buf, path.data(), len);
    buf[len] = '\0';
    size_t new_len = len;
    for (int i = 0; i < levels; i++) {
        const size_t previous_len = new_len;
        new_len = php_dirname(buf, new_len);
        if (new_len == 0) {
            efree(buf);
            return String(".", 1);
        }
        if (new_len >= previous_len) {
            break;
        }
    }
    String result(buf, new_len);
    efree(buf);
    return result;
}

String basename(const String &path, const String &suffix) {
    const char *suf_ptr = suffix.length() > 0 ? suffix.data() : nullptr;
    size_t suf_len = suffix.length();
    zend_string *result = php_basename(path.data(), path.length(), suf_ptr, suf_len);
    if (!result) {
        return String();
    }
    return String(result, Ctor::Move);
}

}  // namespace php::fn
