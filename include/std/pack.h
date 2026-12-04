#pragma once

#include "phpx.h"
#include <algorithm>
#include <climits>
#include <cstring>
#include <initializer_list>
#include <type_traits>

namespace php::binary {

enum class Order { Native, Little, Big };

PHPX_API String allocate(size_t size, size_t tail = 0);
PHPX_API String allocateSegments(std::initializer_list<size_t> sizes);
PHPX_API size_t checkedSize(size_t position, size_t amount, char code);
PHPX_API size_t packBack(size_t position, size_t amount);
PHPX_API void finish(String &output, size_t length);
PHPX_API size_t writeHexHigh(char *output, size_t nibbles, const String &input);
PHPX_API size_t writeHexLow(char *output, size_t nibbles, const String &input);
PHPX_API String numberedKey(const String &prefix, size_t index);

// Specialized by the generated C++ compiler, with no format-code dispatch.
template <typename Unsigned, Order Endian>
inline Unsigned ordered(Unsigned value) {
#if defined(WORDS_BIGENDIAN)
    constexpr bool swap = Endian == Order::Little;
#else
    constexpr bool swap = Endian == Order::Big;
#endif
    if constexpr (swap && sizeof(Unsigned) == 2) { return static_cast<Unsigned>((value >> 8) | (value << 8)); }
    if constexpr (swap && sizeof(Unsigned) == 4) { return ZEND_BYTES_SWAP32(value); }
    if constexpr (swap && sizeof(Unsigned) == 8) { return ZEND_BYTES_SWAP64(value); }
    return value;
}

template <typename Unsigned, Order Endian>
inline void writeInteger(char *output, Int value) {
    auto bits = ordered<Unsigned, Endian>(static_cast<Unsigned>(value));
    memcpy(output, &bits, sizeof(bits));
}

template <typename Unsigned, Order Endian, bool Signed>
inline Int readInteger(const char *input) {
    Unsigned bits;
    memcpy(&bits, input, sizeof(bits));
    bits = ordered<Unsigned, Endian>(bits);
    if constexpr (Signed) {
        std::make_signed_t<Unsigned> value;
        memcpy(&value, &bits, sizeof(value));
        return static_cast<Int>(value);
    } else if constexpr (sizeof(Unsigned) == sizeof(Int)) {
        Int value;
        memcpy(&value, &bits, sizeof(value));
        return value;
    }
    return static_cast<Int>(bits);
}

template <typename FloatType, Order Endian>
inline void writeFloat(char *output, Float value) {
    using Bits = std::conditional_t<sizeof(FloatType) == 4, uint32_t, uint64_t>;
    const auto number = static_cast<FloatType>(value);
    Bits bits;
    memcpy(&bits, &number, sizeof(bits));
    bits = ordered<Bits, Endian>(bits);
    memcpy(output, &bits, sizeof(bits));
}

template <typename FloatType, Order Endian>
inline Float readFloat(const char *input) {
    using Bits = std::conditional_t<sizeof(FloatType) == 4, uint32_t, uint64_t>;
    Bits bits;
    memcpy(&bits, input, sizeof(bits));
    bits = ordered<Bits, Endian>(bits);
    FloatType number;
    memcpy(&number, &bits, sizeof(number));
    return static_cast<Float>(number);
}

template <char Code>
inline void writeText(char *output, size_t width, const String &input) {
    const size_t limit = Code == 'Z' ? (width == 0 ? 0 : width - 1) : width;
    const size_t copied = std::min(input.length(), limit);
    memcpy(output, input.data(), copied);
    memset(output + copied, Code == 'A' ? ' ' : '\0', width - copied);
}

class PHPX_API Reader {
    const String &input_;
    size_t base_;
    size_t position_ = 0;

  public:
    Reader(const String &input, Int offset);
    size_t remaining() const { return input_.length() - base_ - position_; }
    const char *current() const { return input_.data() + base_ + position_; }
    void advance(size_t bytes) { position_ += bytes; }
    bool rangeError(char code) const;
    bool range(size_t width, char code) const {
        if (EXPECTED(width == 0 || (width <= INT_MAX && position_ <= INT_MAX - width + 1))) { return true; }
        return rangeError(code);
    }
    bool need(size_t width, char code, bool bounded = true) const;
    bool skip(size_t count, bool star = false);
    void back(size_t count) { position_ = count > position_ ? 0 : position_ - count; }
    void seek(size_t offset);
    String text(size_t count, char mode);
    String hex(size_t nibbles, bool high);
};

// These are only used on the freshly allocated result table. Its values are
// scalar/string snapshots; replacing a duplicate key cannot invoke user code.
template <typename Key>
inline void put(Array &output, Key key, Int value) {
    zval item;
    ZVAL_LONG(&item, value);
    if constexpr (std::is_integral_v<Key>) { zend_hash_index_update(output.array(), key, &item); }
    else { zend_symtable_update(output.array(), key, &item); }
}

template <typename Key>
inline void put(Array &output, Key key, Float value) {
    zval item;
    ZVAL_DOUBLE(&item, value);
    if constexpr (std::is_integral_v<Key>) { zend_hash_index_update(output.array(), key, &item); }
    else { zend_symtable_update(output.array(), key, &item); }
}

template <typename Key>
inline void put(Array &output, Key key, String value) {
    if constexpr (std::is_integral_v<Key>) { zend_hash_index_update(output.array(), key, value.ptr()); }
    else { zend_symtable_update(output.array(), key, value.ptr()); }
    ZVAL_EMPTY_STRING(value.ptr()); // Transfer the owned String into the table.
}

}  // namespace php::binary
