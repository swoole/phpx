#include "std/string.h"
#include "std/array.h"

namespace php::fn {
String deleteBytes(const String &source, const TrimMask &mask, const String &characters) {
    const auto size = source.length();
    size_t first = size;
    for (size_t i = 0; i < characters.length(); ++i) {
        const auto *found = static_cast<const char *>(memchr(source.data(), characters.data()[i], first));
        if (found != nullptr) { first = static_cast<size_t>(found - source.data()); }
    }
    if (first == size) { return source; }
    size_t kept = first;
    for (size_t i = first + 1; i < size; ++i) { kept += !mask.bytes[static_cast<unsigned char>(source.data()[i])]; }
    if (kept == 0) { return String(); }
    auto *buffer = zend_string_alloc(kept, false);
    memcpy(ZSTR_VAL(buffer), source.data(), first);
    size_t written = first;
    for (size_t i = first + 1; i < size; ++i) {
        const auto byte = static_cast<unsigned char>(source.data()[i]);
        if (!mask.bytes[byte]) { ZSTR_VAL(buffer)[written++] = static_cast<char>(byte); }
    }
    ZSTR_VAL(buffer)[written] = '\0';
    return String(buffer, Ctor::Move);
}

namespace {
// Check bounded blocks without a data-dependent branch for every scalar.
// An unsafe value still exits after at most one block; no values are converted.
bool scalarPackedPrefix(const zend_array *array) {
    const zval *cursor = array->arPacked;
    const zval *end = cursor + array->nNumUsed;
    while (end - cursor >= 16) {
        unsigned char highest = 0;
        for (unsigned int lane = 0; lane < 16; ++lane) {
            highest = std::max(highest, Z_TYPE(cursor[lane]));
        }
        if (highest >= IS_ARRAY) { return false; }
        cursor += 16;
    }
    while (cursor != end) {
        if (Z_TYPE_P(cursor) >= IS_ARRAY) { return false; }
        ++cursor;
    }
    return true;
}
void validateDelimiter(const String &delimiter) {
    if (UNEXPECTED(delimiter.empty())) {
        throwException(zend_ce_value_error, "explode(): Argument #1 ($separator) must not be empty");
    }
}
const char *nextDelimiter(const char *cursor, const char *end, const String &delimiter) {
    if (delimiter.length() > static_cast<size_t>(end - cursor)) { return nullptr; }
    return php_memnstr(cursor, delimiter.data(), delimiter.length(), end);
}
Variant missingToken(Int index) {
    zend_error(E_WARNING, "Undefined array key " ZEND_LONG_FMT, index);
    throwErrorIfOccurred();
    return nullptr;
}
Variant tokenAt(const String &delimiter, const String &source, Int index, Int limit) {
    const char *start = source.data();
    const char *end = start + source.length();
    if (index < 0) { return missingToken(index); }
    if (limit == 0) { limit = 1; }
    if (limit > 0 && index >= limit) { return missingToken(index); }
    if (limit < 0) {
        size_t tokens = 1;
        const char *cursor = start;
        while (const auto *match = nextDelimiter(cursor, end, delimiter)) {
            ++tokens;
            cursor = match + delimiter.length();
        }
        const auto omitted = static_cast<size_t>(-(limit + 1)) + 1;
        if (omitted >= tokens || static_cast<size_t>(index) >= tokens - omitted) { return missingToken(index); }
    }
    Int remaining = index;
    while (remaining > 0) {
        const auto *match = nextDelimiter(start, end, delimiter);
        if (match == nullptr) { return missingToken(index); }
        start = match + delimiter.length();
        --remaining;
    }
    const char *finish = limit > 0 && index == limit - 1 ? end : nextDelimiter(start, end, delimiter);
    if (finish == nullptr) { finish = end; }
    if (start == source.data() && finish == end) { return source; }
    if (start == finish) { return String(); }
    return String(zend_string_init(start, static_cast<size_t>(finish - start), false), Ctor::Move);
}
}

Variant explodeItem(const String &delimiter, const String &source, Int index, Int limit) {
    validateDelimiter(delimiter);
    return tokenAt(delimiter, source, index, limit);
}
Variant explodeItem(const String &delimiter, const String &source, const Variant &index, Int limit) {
    validateDelimiter(delimiter);
    Variant captured = copyValue(index);
    auto *key = captured.unwrap_ptr();
    zend_long position = 0;
    switch (Z_TYPE_P(key)) {
    case IS_LONG: position = Z_LVAL_P(key); break;
    case IS_STRING: {
        zend_ulong numeric;
        if (ZEND_HANDLE_NUMERIC(Z_STR_P(key), numeric)) { position = static_cast<zend_long>(numeric); break; }
        zend_error(E_WARNING, "Undefined array key \"%s\"", Z_STRVAL_P(key));
        throwErrorIfOccurred();
        return nullptr;
    }
    case IS_DOUBLE:
        position = zend_dval_to_lval_safe(Z_DVAL_P(key));
        throwErrorIfOccurred();
        break;
    case IS_FALSE: position = 0; break;
    case IS_TRUE: position = 1; break;
    case IS_NULL:
    case IS_UNDEF:
#if PHP_VERSION_ID >= 80500
        zend_error(E_DEPRECATED, "Using null as an array offset is deprecated, use an empty string instead");
        throwErrorIfOccurred();
#endif
        zend_error(E_WARNING, "Undefined array key \"\"");
        throwErrorIfOccurred();
        return nullptr;
    case IS_RESOURCE:
        position = Z_RES_HANDLE_P(key);
        zend_use_resource_as_offset(key);
        throwErrorIfOccurred();
        break;
    default:
        zend_illegal_container_offset(ZSTR_KNOWN(ZEND_STR_ARRAY), key, BP_VAR_R);
        throwErrorIfOccurred();
        return nullptr;
    }
    return tokenAt(delimiter, source, position, limit);
}
ExplodeTokens::ExplodeTokens(String delimiter, String source, Int limit)
    : delimiter_(std::move(delimiter)), source_(std::move(source)), limit_(limit) {
    validateDelimiter(delimiter_);
}
Variant ExplodeTokens::item(Int index) const { return tokenAt(delimiter_, source_, index, limit_); }
Variant ExplodeTokens::item(const Variant &index) const { return explodeItem(delimiter_, source_, index, limit_); }

Array arrayMergeAssign(Array &target, const Array &source) {
    auto *table = target.array();
    const auto fallback = [&]() { Array snapshot(source); return array_merge(target, snapshot); };
    if (Z_TYPE_P(target.ptr()) != IS_ARRAY || !zend_may_modify_arg_in_place(target.ptr()) || source.empty()
        || table == source.array()
        || HT_HAS_ITERATORS(table)
        || static_cast<uint64_t>(zend_hash_num_elements(table)) + source.count() > HT_MAX_SIZE) {
        return fallback();
    }
    // Scalar/string prefixes have no references, destructors or GC-root changes.
    // Keep this scan explicit: reuse saves allocation/copying, not its O(n) cost.
    zval *value;
    zend_long next = 0;
    if (HT_IS_PACKED(table)) {
        if (!HT_IS_WITHOUT_HOLES(table)) { return fallback(); }
        if (!scalarPackedPrefix(table)) { return fallback(); }
        next = static_cast<zend_long>(zend_hash_num_elements(table));
    } else {
        zend_ulong index;
        zend_string *key;
        ZEND_HASH_FOREACH_KEY_VAL(table, index, key, value) {
            if (Z_TYPE_P(value) >= IS_ARRAY || (key == nullptr && index != static_cast<zend_ulong>(next))) { return fallback(); }
            if (key == nullptr) { ++next; }
        } ZEND_HASH_FOREACH_END();
    }
    table->nNextFreeElement = next;
    php_array_merge(table, source.array());
    zend_hash_internal_pointer_reset(table);
    throwErrorIfOccurred();
    return target;
}
}  // namespace php::fn
