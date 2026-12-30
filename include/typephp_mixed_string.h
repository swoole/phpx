#pragma once

#include <phpx_helper.h>
#include <typephp_array_probe.h>
#include <std/array.h>
#include <std/string.h>
#include <std/string_span.h>
#include <algorithm>
#include <cstring>
#include <iterator>
#include <memory>
#include <string_view>
#include <type_traits>

extern "C" {
#include <ext/standard/basic_functions.h>
#include <ext/standard/php_string.h>
#include <ext/standard/url.h>
}

template <bool Reverse>
static zend_always_inline php::Variant typephp_find_string(const zend_string *source, const zend_string *needle,
                                                          size_t start = 0) {
    const std::string_view text(ZSTR_VAL(source), ZSTR_LEN(source));
    const std::string_view search(ZSTR_VAL(needle), ZSTR_LEN(needle));
    const auto pos = search.size() == 1 ? (Reverse ? text.rfind(search.front()) : text.find(search.front(), start))
                                        : (Reverse ? text.rfind(search) : text.find(search, start));
    return pos == std::string_view::npos ? php::Variant(false) : php::Variant(static_cast<php::Int>(pos));
}

// strlen(strstr(...) ?: literal) must also reject the falsey suffix "0".
static inline php::Int typephp_suffix_length(const zend_string *source, const zend_string *needle, php::Int missing) {
    const std::string_view text(ZSTR_VAL(source), ZSTR_LEN(source));
    const auto pos = text.find(std::string_view(ZSTR_VAL(needle), ZSTR_LEN(needle)));
    if (pos == std::string_view::npos || pos == text.size() || (text.size() - pos == 1 && text[pos] == '0')) {
        return missing;
    }
    return static_cast<php::Int>(text.size() - pos);
}

// strrchr uses only the first byte. An empty needle denotes NUL.
template <bool LastByte>
static inline php::Variant typephp_search_suffix(zend_string *source, const zend_string *needle) {
    const std::string_view text(ZSTR_VAL(source), ZSTR_LEN(source));
    const auto pos = LastByte ? text.rfind(ZSTR_VAL(needle)[0])
                              : text.find(std::string_view(ZSTR_VAL(needle), ZSTR_LEN(needle)));
    if (pos == std::string_view::npos) {
        return php::Variant(false);
    }
    return pos ? php::Variant(text.data() + pos, text.size() - pos) : php::Variant(source);
}

template <typename Fallback>
static zend_always_inline php::Variant typephp_find_string_at(const zend_string *source, const zend_string *needle,
                                                            php::Int offset, Fallback fallback) {
    const auto length = static_cast<php::Int>(ZSTR_LEN(source));
    const auto start = offset < 0 ? length + offset : offset;
    return start < 0 || start > length ? fallback() : typephp_find_string<false>(source, needle, start);
}

template <bool Reverse>
static zend_always_inline php::Variant typephp_find_ascii_byte(const zend_string *source, unsigned char byte) {
    const auto lower = zend_tolower_ascii(byte);
    const size_t size = ZSTR_LEN(source);
    for (size_t i = 0; i < size; ++i) {
        const size_t index = Reverse ? size - 1 - i : i;
        if (zend_tolower_ascii(ZSTR_VAL(source)[index]) == lower) {
            return php::Variant(static_cast<php::Int>(index));
        }
    }
    return php::Variant(false);
}

// The compiler has proved a one-byte needle. Keep offset diagnostics in strpos.
static zend_always_inline php::Variant typephp_strpos_strings(zend_string *source, zend_string *needle) {
    if (!ZSTR_LEN(needle)) {
        return php::Int{0};
    }
    const char *begin = ZSTR_VAL(source);
    const char *hit = php_memnstr(begin, ZSTR_VAL(needle), ZSTR_LEN(needle), begin + ZSTR_LEN(source));
    return hit ? php::Variant(static_cast<php::Int>(hit - begin)) : php::Variant(false);
}

static zend_always_inline php::Variant typephp_strpos_byte(
    const php::String &source, const php::String &needle, php::Int offset) {
    const auto length = source.length();
    const auto start = offset < 0 ? static_cast<php::Int>(length) + offset : offset;
    if (UNEXPECTED(static_cast<size_t>(start) > length)) {
        return php::fn::strpos(source, needle, offset);
    }
    const auto *data = source.data();
    const auto *hit = static_cast<const char *>(std::memchr(data + start, needle.data()[0], length - start));
    return hit ? php::Variant(static_cast<php::Int>(hit - data)) : php::Variant(false);
}

static zend_always_inline bool typephp_byte_equals(const php::String &source, php::Int offset, unsigned char byte) {
    auto index = php::String::normalizeOffset(offset, source.length());
    if (UNEXPECTED(index < 0)) {
        zend_error(E_WARNING, "Uninitialized string offset " ZEND_LONG_FMT, offset);
        php::throwErrorIfOccurred();
        return false;
    }
    return static_cast<unsigned char>(source.data()[index]) == byte;
}

// The compiler only borrows from stable string storage for one concat.
static zend_always_inline php::detail::ConcatPart typephp_substr_part(
    const php::String &source, php::Int offset, std::optional<php::Int> length = std::nullopt) {
    auto span = php::detail::substringSpan(source.str(), offset, length);
    return {span.data, span.length};
}

using TypePhpBuiltinResolver = zend_function *(*)();

// Use the request's own tokenizer cursor. Calls through a Closure, dynamic
// calls and changes of delimiter must be able to resume the same string.
static inline php::Variant typephp_strtok(TypePhpBuiltinResolver resolve, const php::String &first,
                                          const php::String *second = nullptr) {
    const auto *separator = (second ? *second : first).str();
    if (UNEXPECTED(ZSTR_LEN(separator) != 1 || (!second && !BG(strtok_string)))) {
        return second ? php::call(resolve(), php::VarList{first, *second})
                      : php::call(resolve(), php::VarList{first});
    }
    if (second) {
        auto *input = zend_string_copy(first.str());
        if (BG(strtok_string)) {
            zend_string_release(BG(strtok_string));
        }
        BG(strtok_string) = input;
        BG(strtok_len) = ZSTR_LEN(input);
        BG(strtok_last) = ZSTR_VAL(input);
    }
    auto *start = BG(strtok_last);
    auto *end = ZSTR_VAL(BG(strtok_string)) + BG(strtok_len);
    if (start >= end) {
        return false;
    }
    const char delimiter = ZSTR_VAL(separator)[0];
    while (*start == delimiter) {
        if (++start == end) {
            // Zend clears the cursor only if skipping delimiters exhausted it.
            zend_string_release(BG(strtok_string));
            BG(strtok_string) = nullptr;
            return false;
        }
    }
    auto *stop = start + 1;
    while (stop < end && *stop != delimiter) {
        ++stop;
    }
    php::Variant result;
    ZVAL_STRINGL(result.ptr(), start, stop - start);
    BG(strtok_last) = stop + 1;
    return result;
}

static inline php::Variant typephp_strtok(TypePhpBuiltinResolver resolve, const php::String &input,
                                          const php::String &separator) {
    return typephp_strtok(resolve, input, &separator);
}

// Invalid parts retain ConcatPart's SIZE_MAX sentinel. A miss must not
// convert an operand: sprintf may call __toString() more than once.
struct TypePhpFormatPart : php::detail::ConcatPart {
    using ConcatPart::ConcatPart;

    size_t size() const { return length; }

    template <size_t N>
    static constexpr std::string_view literal(const char (&bytes)[N]) {
        return {bytes, N - 1};
    }

    static TypePhpFormatPart text(const php::Variant &value) {
        const auto *slot = value.unwrap_ptr();
        if (Z_TYPE_P(slot) == IS_STRING) {
            return Z_STR_P(slot);
        }
        if (Z_TYPE_P(slot) == IS_LONG) {
            return Z_LVAL_P(slot);
        }
        return {};
    }

    static TypePhpFormatPart decimal(const php::Variant &value, size_t width) {
        const auto *slot = value.unwrap_ptr();
        if (UNEXPECTED(Z_TYPE_P(slot) != IS_LONG || width > MAX_LENGTH_OF_LONG)) {
            return {};
        }
        const auto number = Z_LVAL_P(slot);
        TypePhpFormatPart part(number);
        if (width > part.length) {
            auto *start = part.digits + sizeof(part.digits) - 1 - width;
            memset(start, '0', width - part.length + (number < 0));
            if (number < 0) {
                *start = '-';
            }
            part.length = width;
        }
        return part;
    }
};

// Keep literal lengths visible to the C++ optimizer. Invalid substitutions
// fail the same bound check as an oversized PHP formatted_print result.
template <typename... Parts>
static zend_always_inline zend_string *typephp_try_format(const Parts &...parts) {
    size_t total = 0;
    auto measure = [&](size_t length) {
        if (UNEXPECTED(length > INT_MAX - 1 - total)) {
            return false;
        }
        total += length;
        return true;
    };
    if (UNEXPECTED(!(measure(parts.size()) && ...))) {
        return nullptr;
    }
    auto *result = zend_string_alloc(total, false);
    auto *out = ZSTR_VAL(result);
    auto write = [&](const auto &part) {
        memcpy(out, part.data(), part.size());
        out += part.size();
    };
    (write(parts), ...);
    *out = '\0';
    return result;
}

template <typename Format, typename... Args>
static zend_always_inline php::String typephp_sprintf(TypePhpBuiltinResolver resolve, const php::String &format,
                                                      Format render, const Args &...args) {
    if (auto *result = render(args...)) {
        return php::String(result, php::Ctor::Move);
    }
    return php::call(resolve(), php::VarList{format, args...}).toString();
}

// On success write the exact int|false result to a fresh slot. On a miss the caller must invoke PHP.
PHPX_API bool typephp_try_preg_match(zend_function *function, const php::String &pattern, zend_string *subject,
                                     zval *result, php::Reference *matches = nullptr);
PHPX_API php::Variant typephp_preg_match(zend_function *function, const php::String &pattern,
                                         const php::Variant &subject);
PHPX_API php::Variant typephp_preg_match(zend_function *function, const php::String &pattern,
                                         const php::Variant &subject, php::Reference *matches);
PHPX_API php::Variant typephp_preg_match(zend_function *function, const php::String &pattern,
                                         const php::Variant &subject, php::Array &matches);

// Keep large allocations, invalid counts and overflow on the ordinary path.
// The small-result limit matches the compiler's literal repeat folding budget.
static inline php::Int typephp_repeat_length(const php::String &source, php::Int times) {
    if (times >= 0 && (source.empty() || static_cast<size_t>(times) <= 4096 / source.length())) {
        return static_cast<php::Int>(source.length() * static_cast<size_t>(times));
    }
    return php::fn::str_repeat(source, times).length();
}

// For scalar substr_replace the removed byte range follows substr's bounds,
// including negative offsets, negative lengths and an omitted length.
template <typename... Length>
static inline php::Int typephp_substr_replace_length(const php::String &source, const php::String &replacement,
                                                    php::Int offset, Length... length) {
    const auto span = php::detail::substringSpan(source.str(), offset, std::optional<php::Int>{length...});
    const size_t retained = source.length() - span.length;
    if (UNEXPECTED(replacement.length() > ZSTR_MAX_LEN - retained)) {
        zend_error_noreturn(E_ERROR, "String size overflow");
    }
    return static_cast<php::Int>(retained + replacement.length());
}

static inline php::String typephp_substr_replace(const php::String &source, const php::String &replacement,
                                                 php::Int offset, std::optional<php::Int> length = std::nullopt) {
    const auto span = php::detail::substringSpan(source.str(), offset, length);
    const size_t prefix = span.data - source.data();
    const size_t retained = source.length() - span.length;
    if (UNEXPECTED(replacement.length() > ZSTR_MAX_LEN - retained)) {
        zend_error_noreturn(E_ERROR, "String size overflow");
    }
    auto *result = zend_string_alloc(retained + replacement.length(), false);
    auto *out = ZSTR_VAL(result);
    memcpy(out, source.data(), prefix);
    memcpy(out + prefix, replacement.data(), replacement.length());
    memcpy(out + prefix + replacement.length(), span.data + span.length, retained - prefix);
    out[ZSTR_LEN(result)] = '\0';
    return php::String(result, php::Ctor::Move);
}

// Only borrow the string when the argument already has the required type.
// Let the original builtin handle conversions, diagnostics and exceptions.
static inline php::Int typephp_mixed_strlen(TypePhpBuiltinResolver resolve, const php::Variant &value) {
    const auto *slot = value.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(slot) == IS_STRING)) {
        return static_cast<php::Int>(Z_STRLEN_P(slot));
    }
    return php::call(resolve(), php::VarList{value}).toInt();
}

// No decoded bytes escape a length consumer. Invalid input must still
// produce hex2bin's warning and pass its result to the original strlen.
static inline php::Int typephp_hex2bin_length(TypePhpBuiltinResolver decode, TypePhpBuiltinResolver length,
                                              const php::String &input) {
    const size_t size = input.length();
    if ((size & 1) == 0) {
        const auto *bytes = reinterpret_cast<const unsigned char *>(input.data());
        size_t i = 0;
        for (; i < size; ++i) {
            const unsigned c = bytes[i];
            if (c - '0' > 9 && (c | 32u) - 'a' > 5) {
                break;
            }
        }
        if (i == size) {
            return static_cast<php::Int>(size / 2);
        }
    }
    return typephp_mixed_strlen(length, php::call(decode(), php::VarList{input}));
}

// The compiler supplies a nonempty literal byte set. A match starts a
// suffix, while a miss must preserve the original strlen(false) behavior.
static inline php::Int typephp_strpbrk_length(TypePhpBuiltinResolver resolve, const php::String &subject,
                                              const php::String &characters) {
    const auto *text = subject.str();
    const auto *set = characters.str();
    const size_t shift = php_strcspn(ZSTR_VAL(text), ZSTR_VAL(set), ZSTR_VAL(text) + ZSTR_LEN(text),
                                    ZSTR_VAL(set) + ZSTR_LEN(set));
    if (shift < ZSTR_LEN(text)) {
        return static_cast<php::Int>(ZSTR_LEN(text) - shift);
    }
    return typephp_mixed_strlen(resolve, php::Variant(false));
}

// Only a plain string read can finish without running user code. Take the
// normal snapshot before conversions or overloaded offsets can mutate base.
template <typename Key>
static inline php::Int typephp_dim_strlen(TypePhpBuiltinResolver resolve, php::Variant &base, const Key &key) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), key);
    if (EXPECTED(value && Z_TYPE_P(value) == IS_STRING)) {
        if constexpr (php::is_integral_non_bool_v<Key>) {
            php::throwErrorIfOccurred();
        }
        return static_cast<php::Int>(Z_STRLEN_P(value));
    }
    return typephp_mixed_strlen(resolve, php::copyValue(typephp_read_dim(base, key)));
}

// Preserve the original argument count and let Zend handle coercions,
// diagnostics and calls into user code on the slow path.
template <typename... Args>
static inline php::String typephp_string_fallback(TypePhpBuiltinResolver resolve, const php::Variant &source,
                                                  const Args &...args) {
    return php::call(resolve(), php::VarList{source, args...}).toString();
}

static inline php::String typephp_mixed_str_repeat(TypePhpBuiltinResolver resolve, const php::Variant &source,
                                                   php::Int times) {
    if (UNEXPECTED(!source.isString() || times < 0)) {
        return typephp_string_fallback(resolve, source, times);
    }
    return php::fn::str_repeat(php::String(Z_STR_P(source.unwrap_ptr())), times);
}

static inline php::String typephp_mixed_str_repeat(TypePhpBuiltinResolver resolve, const php::Variant &source,
                                                   const php::Variant &times) {
    if (UNEXPECTED(!times.isInt())) {
        return typephp_string_fallback(resolve, source, times);
    }
    return typephp_mixed_str_repeat(resolve, source, Z_LVAL_P(times.unwrap_ptr()));
}

static inline php::String typephp_mixed_strtr(TypePhpBuiltinResolver resolve, const php::Variant &source,
                                              const php::String &from, const php::String &to) {
    if (UNEXPECTED(!source.isString())) {
        return typephp_string_fallback(resolve, source, from, to);
    }
    const auto count = (std::min)(from.length(), to.length());
    auto *input = Z_STR_P(source.unwrap_ptr());
    if (!count || !ZSTR_LEN(input)) {
        return php::String(input);
    }
    // php_strtr mutates its buffer. Never write through a borrowed string.
    auto *result = zend_string_init(ZSTR_VAL(input), ZSTR_LEN(input), false);
    php_strtr(ZSTR_VAL(result), ZSTR_LEN(result), from.data(), to.data(), count);
    return php::String(result, php::Ctor::Move);
}

template <typename... Options>
static inline php::String typephp_mixed_str_pad(TypePhpBuiltinResolver resolve, const php::Variant &source,
                                                php::Int width, const Options &...options) {
    if (UNEXPECTED(!source.isString())) {
        return typephp_string_fallback(resolve, source, width, options...);
    }
    auto *input = Z_STR_P(source.unwrap_ptr());
    if (width <= 0 || static_cast<size_t>(width) <= ZSTR_LEN(input)) {
        return php::String(input);
    }
    if constexpr (sizeof...(Options) == 0) {
        return php::detail::padString(input, width, " ", 1, PHP_STR_PAD_RIGHT);
    } else {
        auto pad = [&](const php::String &pattern, php::Int side = PHP_STR_PAD_RIGHT) {
            if (UNEXPECTED(pattern.empty() || side < PHP_STR_PAD_LEFT || side > PHP_STR_PAD_BOTH)) {
                return typephp_string_fallback(resolve, source, width, options...);
            }
            return php::detail::padString(input, width, pattern.data(), pattern.length(), side);
        };
        return pad(options...);
    }
}

template <typename... Options>
static inline php::String typephp_mixed_htmlspecialchars(TypePhpBuiltinResolver resolve, const php::Variant &source,
                                                         const Options &...options) {
    auto encode = [&](php::Int flags = ENT_QUOTES | ENT_SUBSTITUTE,
                      const php::String &encoding = php::empty_string, bool double_encode = true) {
        // Unknown charsets warn in the builtin's frame. Check the effective
        // charset on each call since user code can change the INI settings.
        const char *charset = encoding.empty() ? php_get_internal_encoding() : encoding.data();
        if (UNEXPECTED(!source.isString() || strcmp(charset, "UTF-8") != 0)) {
            return typephp_string_fallback(resolve, source, options...);
        }
        auto *input = Z_STR_P(source.unwrap_ptr());
        if (ZSTR_LEN(input) == 0) {
            return php::String();
        }
        auto *result = php_escape_html_entities_ex(reinterpret_cast<const unsigned char *>(ZSTR_VAL(input)),
                                                  ZSTR_LEN(input), 0, static_cast<int>(flags), charset,
                                                  double_encode, false);
        return php::String(result, php::Ctor::Move);
    };
    return encode(options...);
}

template <typename... Length>
static inline php::String typephp_mixed_substr_trim(TypePhpBuiltinResolver resolve, const php::Variant &source,
                                                    int mode, const php::fn::TrimMask *mask, php::Int offset,
                                                    Length... length) {
    if (EXPECTED(source.isString())) {
        return php::fn::substrTrim(php::String(Z_STR_P(source.unwrap_ptr())), offset, std::optional<php::Int>{length...}, mode, mask);
    }
    auto slice = typephp_string_fallback(resolve, source, offset, length...);
    return php::fn::substrTrim(slice, 0, std::nullopt, mode, mask);
}

// Keep the original arity on the slow path. The compiler has proved that
// optional length/limit operands are native integers without side effects.
template <typename... Length>
static inline php::String typephp_mixed_substr(TypePhpBuiltinResolver resolve, const php::Variant &source,
                                              php::Int offset, Length... length) {
    const auto *slot = source.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(slot) == IS_STRING)) {
        return php::fn::substr(php::String(Z_STR_P(slot)), offset, length...);
    }
    return php::call(resolve(), php::VarList{source, offset, length...}).toString();
}

// On a successful probe both strings remain live until php_explode returns.
static inline php::Array typephp_explode_strings(zend_string *separator, zend_string *source,
                                                  php::Int limit = ZEND_LONG_MAX) {
    if (UNEXPECTED(!ZSTR_LEN(separator) || limit <= 1 || !ZSTR_LEN(source))) {
        return php::fn::explode(php::String(separator), php::String(source), limit);
    }
    php::Array result;
    php_explode(separator, source, result.ptr(), limit);
    return result;
}

static inline php::Array typephp_explode_strings(zend_string *separator, const php::String &source,
                                                  php::Int limit = ZEND_LONG_MAX) {
    return typephp_explode_strings(separator, source.str(), limit);
}

template <typename... Limit>
static inline php::Array typephp_mixed_explode(TypePhpBuiltinResolver resolve, const php::String &delimiter,
                                              const php::Variant &source, Limit... limit) {
    const auto *slot = source.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(slot) == IS_STRING)) {
        return php::fn::explode(delimiter, php::String(Z_STR_P(slot)), limit...);
    }
    return php::callArray(resolve(), php::VarList{delimiter, source, limit...});
}

template <typename... Limit>
static inline php::Variant typephp_mixed_explode_item(TypePhpBuiltinResolver resolve, const php::String &delimiter,
                                                     const php::Variant &source, const php::Int &index, Limit... limit) {
    const auto *slot = source.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(slot) == IS_STRING)) {
        return php::fn::explodeItem(delimiter, php::String(Z_STR_P(slot)), index, limit...);
    }
    auto tokens = php::callArray(resolve(), php::VarList{delimiter, source, limit...});
    return php::copyValue(tokens.item(index, false));
}

// strlen((string) array_key_first/last(...)) does not need to materialize
// a string key. Zend's external cursor skips holes without moving the array.
template <bool Last>
static inline php::Int typephp_array_key_length(const php::Array &array) {
    auto *table = array.array();
    HashPosition pos;
    if constexpr (Last) {
        zend_hash_internal_pointer_end_ex(table, &pos);
    } else {
        zend_hash_internal_pointer_reset_ex(table, &pos);
    }
    zend_string *key;
    zend_ulong index;
    switch (zend_hash_get_current_key_ex(table, &key, &index, &pos)) {
    case HASH_KEY_IS_STRING:
        return ZSTR_LEN(key);
    case HASH_KEY_IS_LONG:
        return php::toString(static_cast<php::Int>(index)).length();
    default:
        return 0;
    }
}

// Only borrow actual strings. Conversion of any other value can produce a
// warning, throw or mutate the original array, so let implode handle it once.
static inline php::Int typephp_implode_length(const php::String &glue, const php::Array &pieces) {
    size_t length = 0;
    size_t separator = 0;
    zval *value;
    ZEND_HASH_FOREACH_VAL(pieces.array(), value) {
        if (UNEXPECTED(Z_TYPE_P(value) != IS_STRING || separator > ZSTR_MAX_LEN - length
                       || Z_STRLEN_P(value) > ZSTR_MAX_LEN - length - separator)) {
            return php::fn::implode(glue, pieces).length();
        }
        length += separator + Z_STRLEN_P(value);
        separator = glue.length();
    } ZEND_HASH_FOREACH_END();
    return static_cast<php::Int>(length);
}

// A translation preserves byte length if every possible match does.
// Empty keys can warn, and conversions of replacement values can call PHP.
template <typename Fallback>
static inline php::Int typephp_translation_length(zend_string *source, const zval *map, Fallback fallback) {
    if (!map || Z_TYPE_P(map) != IS_ARRAY) {
        return fallback();
    }
    zend_string *key;
    zval *value;
    ZEND_HASH_FOREACH_STR_KEY_VAL(Z_ARRVAL_P(map), key, value) {
        if (!key || !ZSTR_LEN(key) || Z_TYPE_P(value) != IS_STRING || Z_STRLEN_P(value) != ZSTR_LEN(key)) {
            return fallback();
        }
    } ZEND_HASH_FOREACH_END();
    return static_cast<php::Int>(ZSTR_LEN(source));
}

// Short character lists need no mask. Leave ranges and malformed masks
// to the ordinary trim implementation, including its diagnostics.
template <typename Fallback>
static inline php::Int typephp_trim_length(zend_string *source, zend_string *chars, int mode, Fallback fallback) {
    const auto size = ZSTR_LEN(chars);
    const auto *bytes = ZSTR_VAL(chars);
    if (size > 16 || (size > 1 && php_memnstr(bytes, "..", 2, bytes + size))) {
        return fallback();
    }
    auto span = php::detail::trimSpan({ZSTR_VAL(source), ZSTR_LEN(source)}, mode, [=](unsigned char byte) {
        return size == 1 ? static_cast<unsigned char>(*bytes) == byte : std::memchr(bytes, byte, size) != nullptr;
    });
    return static_cast<php::Int>(span.length);
}

// Scalar replacements consume non-overlapping matches, including embedded NUL bytes.
static inline php::Int typephp_replace_length(const php::String &search, const php::String &replacement,
                                              const php::String &subject, bool insensitive = false) {
    const size_t from = search.length(), to = replacement.length();
    size_t length = subject.length();
    if (from == 0 || from == to || from > length) {
        return static_cast<php::Int>(length);
    }
    const char *cursor = subject.data();
    const char *end = cursor + length;
    while (static_cast<size_t>(end - cursor) >= from) {
        const auto *match = insensitive ? zend_memnistr(cursor, search.data(), from, end)
                                        : php_memnstr(cursor, search.data(), from, end);
        if (!match) {
            break;
        }
        length -= from;
        if (UNEXPECTED(to > ZSTR_MAX_LEN - length)) {
            zend_error_noreturn(E_ERROR, "String size overflow");
        }
        length += to;
        cursor = match + from;
    }
    return static_cast<php::Int>(length);
}

// The glue is a literal. Capture the array by value so element conversions
// can reassign the source without invalidating php_implode's iterator.
static inline php::String typephp_mixed_implode(TypePhpBuiltinResolver resolve, const php::String &glue,
                                               php::Variant pieces) {
    if (UNEXPECTED(!pieces.isArray())) {
        return php::call(resolve(), php::VarList{glue, pieces}).toString();
    }
    php::String result;
    php_implode(glue.str(), pieces.array(), result.ptr());
    pieces.unset();
    php::throwErrorIfOccurred();
    return result;
}

static inline php::Array typephp_mixed_array_keys(TypePhpBuiltinResolver resolve, const php::Variant &input) {
    if (EXPECTED(input.isArray())) {
        return php::fn::array_keys(php::Array(input.unwrap_ptr()));
    }
    return php::callArray(resolve(), php::VarList{input});
}

static inline php::Array typephp_mixed_array_values(TypePhpBuiltinResolver resolve, const php::Variant &input) {
    if (EXPECTED(input.isArray())) {
        return php::fn::array_values(php::Array(input.unwrap_ptr()));
    }
    return php::callArray(resolve(), php::VarList{input});
}

static inline bool typephp_mixed_array_is_list(TypePhpBuiltinResolver resolve, const php::Variant &input) {
    if (EXPECTED(input.isArray())) {
        return zend_array_is_list(input.array());
    }
    return php::call(resolve(), php::VarList{input}).toBool();
}

// Keep omitted arguments omitted on the Zend path. The PHPX search functions
// all have a third parameter with a zero (or false) default.
template <auto Search, typename... Option>
static inline php::Variant typephp_mixed_search(TypePhpBuiltinResolver resolve, const zval *slot,
                                              const php::String &needle, Option... option) {
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_STRING)) {
        return php::call(resolve(), php::VarList{php::copyValue(*slot), needle, option...});
    }
    if constexpr (sizeof...(Option) == 0) {
        return Search(php::String(Z_STR_P(slot)), needle, 0);
    } else {
        return Search(php::String(Z_STR_P(slot)), needle, option...);
    }
}

template <auto Search, typename... Option>
static inline php::Variant typephp_mixed_search(TypePhpBuiltinResolver resolve, const php::Variant &input,
                                              const php::String &needle, Option... option) {
    return typephp_mixed_search<Search>(resolve, input.unwrap_ptr(), needle, option...);
}

static inline php::Int typephp_substr_count(TypePhpBuiltinResolver resolve, const php::Variant &input,
                                            const php::String &needle) {
    const auto *slot = input.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_STRING || needle.empty())) {
        return php::call(resolve(), php::VarList{input, needle}).toInt();
    }
    return php::detail::countSubstring(Z_STR_P(slot), needle);
}

// Share the vectorizable loop across call sites and both width specializations.
static zend_never_inline char *typephp_replace_byte_block(char *hit, size_t count, char needle, char byte) {
    for (size_t i = 0; i < count; ++i) {
        hit[i] = hit[i] == needle ? byte : hit[i];
    }
    return hit + count;
}

// Only assignment back to the same local may consume its original buffer.
// Inspect the raw slot so references and indirect views cannot become writable.
static inline zend_string *typephp_try_writable_string(php::Variant &subject) {
    auto *slot = subject.ptr();
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_STRING)) {
        return nullptr;
    }
    auto *s = Z_STR_P(slot);
    if ((GC_FLAGS(s) & (IS_STR_INTERNED | IS_STR_PERSISTENT)) || GC_REFCOUNT(s) != 1) {
        return nullptr;
    }
    return s;
}

static inline bool typephp_borrows_distinct_string(const php::String &operand, const zend_string *subject) {
    const auto *slot = operand.const_ptr();
    return Z_TYPE_P(slot) == IS_STRING && Z_STR_P(slot) != subject;
}

static inline void typephp_replace_byte_in_place(zend_string *s, char *cursor, const char *end, char needle, char byte) {
    if (needle == byte) {
        return;
    }
    auto *first = static_cast<char *>(std::memchr(cursor, needle, end - cursor));
    if (!first) {
        return;
    }
    zend_string_forget_hash_val(s);
    *first = byte;
    cursor = first + 1;
    // Keep sparse writes local. A nearby second hit starts a vectorizable block.
    constexpr size_t block = 256;
    while (auto *hit = static_cast<char *>(std::memchr(cursor, needle, end - cursor))) {
        if (static_cast<size_t>(hit - cursor) >= block) {
            *hit = byte;
            cursor = hit + 1;
            continue;
        }
        const size_t count = (std::min)(block, static_cast<size_t>(end - hit));
        cursor = typephp_replace_byte_block(hit, count, needle, byte);
    }
}

// The span is always a subrange of the exclusive buffer checked by the caller.
static inline char *typephp_span_start(zend_string *s, php::detail::StringSpan span) {
    return ZSTR_VAL(s) + (span.data - ZSTR_VAL(s));
}

template <size_t Width, bool IgnoreCase>
static inline void typephp_replace_span(zend_string *s, php::detail::StringSpan span, const zval *from,
                                        const zval *to) {
    const size_t width = Width ? Width : Z_STRLEN_P(from);
    if (width > span.length) {
        return;
    }
    char *cursor = typephp_span_start(s, span);
    const char *end = cursor + span.length;
    if constexpr (IgnoreCase) {
        const char *needle = Z_STRVAL_P(from);
        const auto lower = zend_tolower_ascii(*needle);
        const auto upper = zend_toupper_ascii(*needle);
        const auto last = zend_tolower_ascii(needle[width - 1]);
        char *stop = cursor + (span.length - width + 1);
        char *nextLower = cursor, *nextUpper = lower == upper ? stop : cursor;
        // Keep both searches monotonic, even if one case never occurs.
        // A write can only change cached hits behind the new cursor.
        auto advance = [&](char *&hit, unsigned char byte) {
            if (hit < cursor) {
                hit = static_cast<char *>(std::memchr(cursor, byte, stop - cursor));
                if (!hit) {
                    hit = stop;
                }
            }
        };
        bool changed = false;
        while (cursor < stop) {
            if (zend_tolower_ascii(*cursor) != lower) {
                // A single separator between adjacent hits needs no search.
                ++cursor;
                if (cursor < stop && zend_tolower_ascii(*cursor) != lower) {
                    advance(nextLower, lower);
                    advance(nextUpper, upper);
                    cursor = (std::min)(nextLower, nextUpper);
                }
                continue;
            }
            if (width > 1 && (zend_tolower_ascii(cursor[width - 1]) != last
                              || !zend_strnieq(cursor + 1, needle + 1, width - 2))) {
                ++cursor;
                continue;
            }
            std::memcpy(cursor, Z_STRVAL_P(to), width);
            cursor += width;
            changed = true;
        }
        if (changed) {
            zend_string_forget_hash_val(s);
        }
        return;
    }
    if (width == 1) {
        typephp_replace_byte_in_place(s, cursor, end, *Z_STRVAL_P(from), *Z_STRVAL_P(to));
        return;
    }
    const char *match = zend_memnstr(cursor, Z_STRVAL_P(from), width, end);
    if (!match) {
        return;
    }
    zend_string_forget_hash_val(s);
    do {
        cursor += match - cursor;
        std::memcpy(cursor, Z_STRVAL_P(to), width);
        cursor += width;
        // Adjacent short literals can be checked inline without another memchr.
        if constexpr (Width >= 2 && Width <= 8) {
            while (static_cast<size_t>(end - cursor) >= Width && std::memcmp(cursor, Z_STRVAL_P(from), Width) == 0) {
                std::memcpy(cursor, Z_STRVAL_P(to), Width);
                cursor += Width;
            }
        }
        match = zend_memnstr(cursor, Z_STRVAL_P(from), width, end);
    } while (match);
}

template <size_t Width = 0, bool IgnoreCase = false>
struct TypePhpReplaceSpan {
    const php::String &search;
    const php::String &replacement;

    bool valid(const zend_string *s) const {
        if (!typephp_borrows_distinct_string(search, s) || !typephp_borrows_distinct_string(replacement, s)) {
            return false;
        }
        const size_t width = Z_STRLEN_P(search.const_ptr());
        return width && (!Width || width == Width) && width == Z_STRLEN_P(replacement.const_ptr());
    }

    php::detail::StringSpan operator()(zend_string *s, php::detail::StringSpan span) const {
        typephp_replace_span<Width, IgnoreCase>(s, span, search.const_ptr(), replacement.const_ptr());
        return span;
    }
};

template <size_t Width = 0, bool IgnoreCase = false>
static inline bool typephp_try_replace_in_place(php::Variant &subject, const php::String &search,
                                                const php::String &replacement) {
    auto *s = typephp_try_writable_string(subject);
    const TypePhpReplaceSpan<Width, IgnoreCase> step{search, replacement};
    if (!s || !step.valid(s)) {
        return false;
    }
    step(s, {ZSTR_VAL(s), ZSTR_LEN(s)});
    return true;
}

// Release large unused tails even after a series of small truncations.
// zend_string_truncate may move the allocation, so update the owning slot.
static inline void typephp_finish_string_write(php::Variant &subject, zend_string *s, size_t original, size_t length) {
    ZSTR_VAL(s)[length] = '\0';
    if ((_ZSTR_HEADER_SIZE + original) / ZEND_MM_PAGE_SIZE != (_ZSTR_HEADER_SIZE + length) / ZEND_MM_PAGE_SIZE) {
        Z_STR_P(subject.ptr()) = zend_string_truncate(s, length, false);
    } else {
        ZSTR_LEN(s) = length;
        zend_string_forget_hash_val(s);
    }
}

static inline bool typephp_keep_string_span(php::Variant &subject, zend_string *s, php::detail::StringSpan span) {
    if (span.length != ZSTR_LEN(s)) {
        if (span.length && span.data != ZSTR_VAL(s)) {
            std::memmove(ZSTR_VAL(s), span.data, span.length);
        }
        typephp_finish_string_write(subject, s, ZSTR_LEN(s), span.length);
    }
    return true;
}

static inline bool typephp_try_substr_in_place(php::Variant &subject, php::Int offset,
                                              std::optional<php::Int> length = std::nullopt) {
    auto *s = typephp_try_writable_string(subject);
    return s && typephp_keep_string_span(subject, s, php::detail::substringSpan(s, offset, length));
}

struct TypePhpTrimSpan {
    int mode;
    const php::fn::TrimMask *mask = nullptr;

    bool valid(const zend_string *) const { return true; }

    php::detail::StringSpan operator()(zend_string *, php::detail::StringSpan input) const {
        return php::detail::trimSpan(input, mode, [this](unsigned char byte) {
            return mask ? mask->bytes[byte] != 0 : php::detail::defaultTrimByte(byte);
        });
    }
};

struct TypePhpSubstrSpan {
    php::Int offset;
    std::optional<php::Int> length = std::nullopt;

    bool valid(const zend_string *) const { return true; }

    php::detail::StringSpan operator()(zend_string *, php::detail::StringSpan input) const {
        return php::detail::substringSpan(input, offset, length);
    }
};

static inline bool typephp_try_trim_in_place(php::Variant &subject, int mode, const php::fn::TrimMask *mask = nullptr) {
    auto *s = typephp_try_writable_string(subject);
    return s && typephp_keep_string_span(subject, s, TypePhpTrimSpan{mode, mask}(s, {ZSTR_VAL(s), ZSTR_LEN(s)}));
}

// A small map can use the existing case conversion and sparse byte search.
// Verify the decomposition over the full byte domain at compile time.
struct TypePhpByteMap {
    enum class Base { Identity, Lower, Upper, Table };
    const char (&bytes)[257];
    Base base = Base::Table;
    unsigned char keys[8] = {};
    size_t count = 0;

    explicit constexpr TypePhpByteMap(const char (&map)[257]) : bytes(map) {
        for (Base candidate : {Base::Identity, Base::Lower, Base::Upper}) {
            count = 0;
            size_t i = 0;
            for (; i < 256; ++i) {
                size_t key = i;
                if (candidate == Base::Lower && i >= 'A' && i <= 'Z') {
                    key += 'a' - 'A';
                } else if (candidate == Base::Upper && i >= 'a' && i <= 'z') {
                    key -= 'a' - 'A';
                }
                if (map[i] != map[key]) {
                    break;
                }
                if (i == key && static_cast<unsigned char>(map[i]) != i) {
                    if (count == 2) {
                        break;
                    }
                    keys[count++] = static_cast<unsigned char>(i);
                }
            }
            if (i != 256) {
                continue;
            }
            // Apply a dependent pair in reverse order. A swap needs the table.
            if (count == 2 && static_cast<unsigned char>(map[keys[0]]) == keys[1]) {
                if (static_cast<unsigned char>(map[keys[1]]) == keys[0]) {
                    continue;
                }
                const auto first = keys[0];
                keys[0] = keys[1];
                keys[1] = first;
            }
            base = candidate;
            return;
        }
        // For a small table, remember all bytes whose final value differs.
        // Unlike the decomposed case these keys must not be applied in sequence.
        count = 0;
        for (size_t i = 0; i < 256; ++i) {
            if (static_cast<unsigned char>(map[i]) == i) {
                continue;
            }
            if (count == sizeof(keys)) {
                count = 0;
                return;
            }
            keys[count++] = static_cast<unsigned char>(i);
        }
    }
};

// Collect hits before writing so that one output cannot become another
// key. A dense block is left untouched for the ordinary table loop.
static inline bool typephp_try_sparse_map(zend_string *s, char *data, size_t length, const TypePhpByteMap &map) {
    char *hits[16];
    size_t count = 0;
    char *end = data + length;
    for (size_t i = 0; i < map.count; ++i) {
        char *cursor = data;
        while (auto *hit = static_cast<char *>(std::memchr(cursor, map.keys[i], end - cursor))) {
            if (count == std::size(hits)) {
                return false;
            }
            hits[count++] = hit;
            cursor = hit + 1;
        }
    }
    if (count) {
        zend_string_forget_hash_val(s);
        for (size_t i = 0; i < count; ++i) {
            *hits[i] = map.bytes[static_cast<unsigned char>(*hits[i])];
        }
    }
    return true;
}

static inline void typephp_apply_map_keys(zend_string *s, char *out, size_t length, const TypePhpByteMap &map) {
    for (size_t i = 0; i < map.count; ++i) {
        const auto key = map.keys[i];
        typephp_replace_byte_in_place(s, out, out + length, static_cast<char>(key), map.bytes[key]);
    }
}

// Intermediate maps stay at the current offset. Only the last map may
// compact the result to the beginning of the string.
static inline void typephp_map_span(zend_string *s, php::detail::StringSpan span, const TypePhpByteMap &map, char *out) {
    if (map.base != TypePhpByteMap::Base::Table) {
        if (!span.length) {
            return;
        }
        if (span.data != out) {
            std::memmove(out, span.data, span.length);
        }
        if (map.base != TypePhpByteMap::Base::Identity) {
            zend_string_forget_hash_val(s);
            if (map.base == TypePhpByteMap::Base::Lower) {
                zend_str_tolower(out, span.length);
            } else {
                zend_str_toupper(out, span.length);
            }
        }
        typephp_apply_map_keys(s, out, span.length, map);
        return;
    }
    if (out == span.data && span.length >= 512 && map.count) {
        constexpr size_t block = 4096;
        while (span.length) {
            const size_t size = (std::min)(block, span.length);
            if (!typephp_try_sparse_map(s, out, size, map)) {
                break;
            }
            span.data += size;
            span.length -= size;
            out += size;
        }
        if (!span.length) {
            return;
        }
    }
    // The source starts at or after the destination, so forward writes are safe.
    for (size_t i = 0; i < span.length; ++i) {
        out[i] = map.bytes[static_cast<unsigned char>(span.data[i])];
    }
    zend_string_forget_hash_val(s);
}

struct TypePhpMapSpan {
    const TypePhpByteMap &map;

    bool valid(const zend_string *) const { return true; }

    php::detail::StringSpan operator()(zend_string *s, php::detail::StringSpan span) const {
        typephp_map_span(s, span, map, typephp_span_start(s, span));
        return span;
    }
};

static inline bool typephp_finish_string_chain(php::Variant &subject, zend_string *s, php::detail::StringSpan span,
                                              const TypePhpByteMap *mapping) {
    if (!mapping) {
        return typephp_keep_string_span(subject, s, span);
    }
    typephp_map_span(s, span, *mapping, ZSTR_VAL(s));
    if (span.length != ZSTR_LEN(s)) {
        typephp_finish_string_write(subject, s, ZSTR_LEN(s), span.length);
    }
    return true;
}

// Validate the complete chain before writing any byte. A late rejection
// must still see the original input on the ordinary PHP path.
template <typename... Steps>
static inline bool typephp_try_string_chain_in_place(php::Variant &subject, const TypePhpByteMap *mapping,
                                                    const Steps &...steps) {
    auto *s = typephp_try_writable_string(subject);
    if (!s || !(steps.valid(s) && ...)) {
        return false;
    }
    php::detail::StringSpan span{ZSTR_VAL(s), ZSTR_LEN(s)};
    ((span = steps(s, span)), ...);
    return typephp_finish_string_chain(subject, s, span, mapping);
}

// Materialize only the surviving input. Even a one-byte result must use
// private storage when another replacement can still write to it.
static inline zend_string *typephp_copy_string_span(php::detail::StringSpan span, const TypePhpByteMap *mapping) {
    if (!mapping) {
        return zend_string_init(span.data, span.length, false);
    }
    auto *s = zend_string_alloc(span.length, false);
    if (mapping->base == TypePhpByteMap::Base::Lower || mapping->base == TypePhpByteMap::Base::Upper) {
        if (mapping->base == TypePhpByteMap::Base::Lower) {
            zend_str_tolower_copy(ZSTR_VAL(s), span.data, span.length);
        } else {
            zend_str_toupper_copy(ZSTR_VAL(s), span.data, span.length);
        }
        typephp_apply_map_keys(s, ZSTR_VAL(s), span.length, *mapping);
    } else {
        typephp_map_span(s, span, *mapping, ZSTR_VAL(s));
    }
    ZSTR_VAL(s)[span.length] = '\0';
    return s;
}

// Zend can return the original string when case is unchanged. Keep that
// shared result until a remaining byte replacement actually needs to write.
static inline php::String typephp_map_whole_string(zend_string *input, const TypePhpByteMap &map) {
    using Base = TypePhpByteMap::Base;
    auto *s = map.base == Base::Lower ? zend_string_tolower(input)
              : map.base == Base::Upper ? zend_string_toupper(input) : zend_string_copy(input);
    if (map.count && (ZSTR_IS_INTERNED(s) || GC_REFCOUNT(s) > 1)) {
        size_t i = 0;
        while (i < map.count && !std::memchr(ZSTR_VAL(s), map.keys[i], ZSTR_LEN(s))) {
            ++i;
        }
        if (i == map.count) {
            return php::String(s, php::Ctor::Move);
        }
        s = zend_string_separate(s, false);
    }
    typephp_apply_map_keys(s, ZSTR_VAL(s), ZSTR_LEN(s), map);
    return php::String(s, php::Ctor::Move);
}

// A value expression never consumes its source. Literal widths are proven by
// the compiler. For dynamic widths, a null subject allows read-only aliases.
template <typename Fallback, typename... Steps>
static inline php::String typephp_string_chain(const php::String &source, Fallback fallback,
                                              const TypePhpByteMap *mapping, const Steps &...steps) {
    if constexpr (!std::is_same_v<Fallback, std::nullptr_t>) {
        if (!(steps.valid(nullptr) && ...)) {
            return fallback();
        }
    } else {
        ZEND_ASSERT((steps.valid(nullptr) && ...));
    }
    auto *input = source.str();
    php::detail::StringSpan span{ZSTR_VAL(input), ZSTR_LEN(input)};
    zend_string *owned = nullptr;
    [[maybe_unused]] auto apply = [&](const auto &step) {
        using Step = std::decay_t<decltype(step)>;
        if constexpr (std::is_same_v<Step, TypePhpMapSpan>) {
            if (!owned) {
                owned = typephp_copy_string_span(span, &step.map);
                span.data = ZSTR_VAL(owned);
                return;
            }
        } else if constexpr (!std::is_same_v<Step, TypePhpTrimSpan> && !std::is_same_v<Step, TypePhpSubstrSpan>) {
            if (!owned) {
                owned = typephp_copy_string_span(span, nullptr);
                span.data = ZSTR_VAL(owned);
            }
        }
        span = step(owned, span);
    };
    (apply(steps), ...);
    if (owned) {
        php::String result(owned, php::Ctor::Move);
        typephp_finish_string_chain(result, owned, span, mapping);
        return result;
    }
    if (!span.length) {
        return php::empty_string;
    }
    if (span.length == ZSTR_LEN(input)) {
        if (!mapping) {
            return php::String(input);
        }
        if (mapping->base != TypePhpByteMap::Base::Table) {
            return typephp_map_whole_string(input, *mapping);
        }
    }
    return php::String(typephp_copy_string_span(span, mapping), php::Ctor::Move);
}

static inline bool typephp_try_map_in_place(php::Variant &subject, const TypePhpByteMap &map, int mode,
                                           const php::fn::TrimMask *mask = nullptr) {
    return typephp_try_string_chain_in_place(subject, &map, TypePhpTrimSpan{mode, mask});
}

static inline bool typephp_try_urldecode_in_place(php::Variant &subject) {
    auto *s = typephp_try_writable_string(subject);
    if (!s) {
        return false;
    }
    const size_t size = ZSTR_LEN(s);
    if (std::memchr(ZSTR_VAL(s), '%', size) || std::memchr(ZSTR_VAL(s), '+', size)) {
        typephp_finish_string_write(subject, s, size, php_url_decode(ZSTR_VAL(s), size));
    }
    return true;
}

static inline bool typephp_try_stripslashes_in_place(php::Variant &subject) {
    auto *s = typephp_try_writable_string(subject);
    if (!s) {
        return false;
    }
    const size_t size = ZSTR_LEN(s);
    if (std::memchr(ZSTR_VAL(s), '\\', size)) {
        php_stripslashes(s);
        typephp_finish_string_write(subject, s, size, ZSTR_LEN(s));
    }
    return true;
}

static inline bool typephp_try_strrev_in_place(php::Variant &subject) {
    auto *s = typephp_try_writable_string(subject);
    if (!s) {
        return false;
    }
    if (ZSTR_LEN(s) > 1) {
        std::reverse(ZSTR_VAL(s), ZSTR_VAL(s) + ZSTR_LEN(s));
        zend_string_forget_hash_val(s);
    }
    return true;
}

static inline php::Variant typephp_mixed_replace(TypePhpBuiltinResolver resolve, const php::String &search,
                                                const php::String &replacement, const php::Variant &subject) {
    const auto *slot = subject.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_STRING)) {
        // Array subjects return arrays and retain their keys.
        return php::call(resolve(), php::VarList{search, replacement, subject});
    }
    if (search.empty()) {
        return php::copyValue(*slot);
    }
    if (search.length() == 1 && replacement.length() > 1) {
        return php::detail::expandByte(Z_STR_P(slot), *search.data(), replacement);
    }
    return php::String(php_str_to_str(Z_STRVAL_P(slot), Z_STRLEN_P(slot), search.data(), search.length(),
                                      replacement.data(), replacement.length()), php::Ctor::Move);
}

template <typename Fallback>
static inline php::Variant typephp_replace_needle(TypePhpBuiltinResolver resolve, const zval *needle,
                                                 const php::String &replacement, const php::String &subject,
                                                 Fallback fallback) {
    if (!needle || Z_TYPE_P(needle) != IS_STRING) {
        return fallback();
    }
    return typephp_mixed_replace(resolve, php::String(Z_STR_P(needle)), replacement, subject);
}

static inline bool typephp_try_substr_replace_in_place(php::Variant &subject, const php::String &replacement,
                                                       php::Int offset, std::optional<php::Int> length = std::nullopt) {
    auto *s = typephp_try_writable_string(subject);
    if (!s || !typephp_borrows_distinct_string(replacement, s)) {
        return false;
    }
    const auto span = php::detail::substringSpan(s, offset, length);
    if (span.length != replacement.length()) {
        return false;
    }
    if (span.length) {
        zend_string_forget_hash_val(s);
        const size_t start = span.data - ZSTR_VAL(s);
        std::memcpy(ZSTR_VAL(s) + start, replacement.data(), span.length);
    }
    return true;
}

static inline bool typephp_try_strtr_in_place(php::Variant &subject, const php::String &from, const php::String &to) {
    auto *s = typephp_try_writable_string(subject);
    if (!s || !typephp_borrows_distinct_string(from, s) || !typephp_borrows_distinct_string(to, s)) {
        return false;
    }
    const auto count = (std::min)(from.length(), to.length());
    if (count && ZSTR_LEN(s)) {
        zend_string_forget_hash_val(s);
        php_strtr(ZSTR_VAL(s), ZSTR_LEN(s), from.data(), to.data(), count);
    }
    return true;
}

enum class TypePhpStringTransform { Trim, Lower, Upper, LowerFirst, UpperFirst };

template <TypePhpStringTransform Op>
static inline bool typephp_try_case_in_place(php::Variant &subject) {
    auto *s = typephp_try_writable_string(subject);
    if (!s) {
        return false;
    }
    if (!ZSTR_LEN(s)) {
        return true;
    }
    if constexpr (Op == TypePhpStringTransform::UpperFirst || Op == TypePhpStringTransform::LowerFirst) {
        char &first = ZSTR_VAL(s)[0];
        const char converted = static_cast<char>(Op == TypePhpStringTransform::UpperFirst
                                                     ? zend_toupper_ascii(first) : zend_tolower_ascii(first));
        if (first != converted) {
            zend_string_forget_hash_val(s);
            first = converted;
        }
    } else {
        static_assert(Op == TypePhpStringTransform::Lower || Op == TypePhpStringTransform::Upper);
        zend_string_forget_hash_val(s);
        if constexpr (Op == TypePhpStringTransform::Lower) {
            zend_str_tolower(ZSTR_VAL(s), ZSTR_LEN(s));
        } else {
            zend_str_toupper(ZSTR_VAL(s), ZSTR_LEN(s));
        }
    }
    return true;
}

template <TypePhpStringTransform Op>
static inline php::String typephp_transform_string(TypePhpBuiltinResolver resolve, const zval *slot) {
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_STRING)) {
        return php::call(resolve(), php::VarList{php::copyValue(*slot)}).toString();
    }
    auto *s = Z_STR_P(slot);
    if constexpr (Op == TypePhpStringTransform::Trim) {
        return php::String(php_trim(s, nullptr, 0, 3), php::Ctor::Move);
    } else if constexpr (Op == TypePhpStringTransform::Lower) {
        return php::String(zend_string_tolower(s), php::Ctor::Move);
    } else if constexpr (Op == TypePhpStringTransform::LowerFirst) {
        return php::fn::lcfirst(php::String(s));
    } else if constexpr (Op == TypePhpStringTransform::UpperFirst) {
        return php::fn::ucfirst(php::String(s));
    } else {
        return php::String(zend_string_toupper(s), php::Ctor::Move);
    }
}

template <TypePhpStringTransform Op>
static inline php::String typephp_transform_string(TypePhpBuiltinResolver resolve, const php::Variant &value) {
    return typephp_transform_string<Op>(resolve, value.unwrap_ptr());
}

// The literal is compared bytewise. Keep the original builtin and its arity
// for invalid operands so that strict parameter errors retain their context.
template <typename... Args>
static inline bool typephp_compare_string_fallback(TypePhpBuiltinResolver resolve, const php::Variant &value,
                                                   std::string_view literal, Args... args) {
    auto result = php::call(resolve(), php::VarList{value, args...}).toString();
    return std::string_view(result.data(), result.length()) == literal;
}

template <typename... Length>
static inline bool typephp_substr_equals(TypePhpBuiltinResolver resolve, const php::Variant &value,
                                         std::string_view literal, php::Int offset, Length... length) {
    const auto *slot = value.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_STRING)) {
        return typephp_compare_string_fallback(resolve, value, literal, offset, length...);
    }
    const auto span = php::detail::substringSpan(Z_STR_P(slot), offset, std::optional<php::Int>{length...});
    return std::string_view(span.data, span.length) == literal;
}

static inline bool typephp_trim_equals(TypePhpBuiltinResolver resolve, const php::Variant &value, std::string_view literal) {
    const auto *slot = value.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_STRING)) {
        return typephp_compare_string_fallback(resolve, value, literal);
    }
    const auto span = php::detail::trimSpan({Z_STRVAL_P(slot), Z_STRLEN_P(slot)}, 3, php::detail::defaultTrimByte);
    return std::string_view(span.data, span.length) == literal;
}

// strtolower/strtoupper only change ASCII. The compiler has checked that
// the literal is already in the requested case, including for binary strings.
static inline bool typephp_case_equals(TypePhpBuiltinResolver resolve, const php::Variant &value, std::string_view literal) {
    const auto *slot = value.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_STRING)) {
        return typephp_compare_string_fallback(resolve, value, literal);
    }
    return Z_STRLEN_P(slot) == literal.size() &&
           zend_binary_strcasecmp(Z_STRVAL_P(slot), Z_STRLEN_P(slot), literal.data(), literal.size()) == 0;
}

enum class TypePhpStringTest {
    StartsWith, EndsWith, Contains, PositionZero, PositionFalse, InsensitivePositionZero, InsensitivePositionFalse
};

template <TypePhpStringTest Test>
static inline bool typephp_test_string(TypePhpBuiltinResolver resolve, const php::Variant &value, const php::String &needle) {
    const auto *slot = value.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_STRING)) {
        auto result = php::call(resolve(), php::VarList{value, needle});
        if constexpr (Test == TypePhpStringTest::PositionZero || Test == TypePhpStringTest::InsensitivePositionZero) {
            return php::sameInteger(result, 0);
        } else if constexpr (Test == TypePhpStringTest::PositionFalse || Test == TypePhpStringTest::InsensitivePositionFalse) {
            return result.isFalse();
        }
        return result.toBool();
    }
    auto *s = Z_STR_P(slot);
    if constexpr (Test == TypePhpStringTest::InsensitivePositionZero) {
        return ZSTR_LEN(s) >= needle.length() &&
               zend_binary_strcasecmp(ZSTR_VAL(s), needle.length(), needle.data(), needle.length()) == 0;
    }
    if constexpr (Test == TypePhpStringTest::InsensitivePositionFalse) {
        return php_memnistr(ZSTR_VAL(s), needle.data(), needle.length(), ZSTR_VAL(s) + ZSTR_LEN(s)) == nullptr;
    }
    if constexpr (Test == TypePhpStringTest::StartsWith || Test == TypePhpStringTest::PositionZero) {
        return zend_string_starts_with(s, needle.str());
    }
    if constexpr (Test == TypePhpStringTest::EndsWith) {
        return php::fn::str_ends_with(php::String(s), needle);
    }
    const bool found = needle.length() == 0 ||
        php_memnstr(ZSTR_VAL(s), needle.data(), needle.length(), ZSTR_VAL(s) + ZSTR_LEN(s)) != nullptr;
    return Test == TypePhpStringTest::PositionFalse ? !found : found;
}

template <TypePhpStringTest Test, typename Fallback>
static zend_always_inline bool typephp_test_needle(TypePhpBuiltinResolver resolve, const php::String &source,
                                                     const zval *needle, Fallback fallback) {
    if (needle && Z_TYPE_P(needle) == IS_STRING) {
        return typephp_test_string<Test>(resolve, source, php::String(Z_STR_P(needle)));
    }
    auto result = fallback();
    if constexpr (Test == TypePhpStringTest::PositionZero || Test == TypePhpStringTest::InsensitivePositionZero) {
        return php::sameInteger(result, 0);
    } else if constexpr (Test == TypePhpStringTest::PositionFalse || Test == TypePhpStringTest::InsensitivePositionFalse) {
        return result.isFalse();
    }
    return result.toBool();
}

// Two ordered argument snapshots. Keep the builtin's coercions and
// parameter diagnostics when either value is not a string.
template <TypePhpStringTest Test>
static inline bool typephp_test_string(TypePhpBuiltinResolver resolve, const php::Variant &value,
                                       const php::Variant &needle) {
    static_assert(Test == TypePhpStringTest::StartsWith || Test == TypePhpStringTest::EndsWith ||
                  Test == TypePhpStringTest::Contains);
    if (UNEXPECTED(!needle.isString())) {
        return php::call(resolve(), php::VarList{value, needle}).toBool();
    }
    return typephp_test_string<Test>(resolve, value, php::String(Z_STR_P(needle.unwrap_ptr())));
}

// The compiler proves that the literal is nonnumeric for loose comparisons.
static inline bool typephp_equals_literal(const php::Variant &field, const php::String &literal) {
    return field.isString() ? php::sameString(field, literal) : php::equals(field, literal);
}

namespace typephp_detail {

// The next field may run a getter and replace this slot. Keep one owned
// string until the final copy, including during exception unwinding.
struct ReleaseString {
    void operator()(zend_string *s) const noexcept {
        zend_string_release(s);
    }
};
using FieldString = std::unique_ptr<zend_string, ReleaseString>;

static inline FieldString fieldString(const zval *value) {
    if (EXPECTED(Z_TYPE_P(value) == IS_STRING)) {
        return FieldString(zend_string_copy(Z_STR_P(value)));
    }
    auto copy = php::copyValue(*value);
    FieldString result(zval_get_string(copy.unwrap_ptr()));
    php::throwErrorIfOccurred();
    return result;
}
} // namespace typephp_detail

static zend_always_inline typephp_detail::FieldString typephp_dim_string(const php::Array &base, php::Int key) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), key);
    if (EXPECTED(value && Z_TYPE_P(value) == IS_STRING)) {
        return typephp_detail::fieldString(value);
    }
    return typephp_detail::fieldString(base.get(key).unwrap_ptr());
}

static zend_always_inline typephp_detail::FieldString typephp_dim_string(php::Variant &base, const php::String &key) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), key);
    if (EXPECTED(value)) {
        return typephp_detail::fieldString(value);
    }
    // probeDim only examines array buckets. A miss has not run ArrayAccess.
    return typephp_detail::fieldString(typephp_copy_dim(base, key).unwrap_ptr());
}
