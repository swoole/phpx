#pragma once

#include "phpx.h"
#include <algorithm>
#include <climits>
#include <cstring>
#include <initializer_list>
#include <type_traits>
#include <utility>

namespace php::binary {

enum class Order { Native, Little, Big };

// Already-typed strings need ownership capture, not scalar conversion.
inline String snapshot(const String &input) { return String(input.str()); }
inline String snapshot(const Variant &input) { return input.toString(); }

PHPX_API String allocate(size_t size, size_t tail = 0);
PHPX_API String allocateSegments(std::initializer_list<size_t> sizes);
PHPX_API size_t checkedSize(size_t position, size_t amount, char code);
PHPX_API size_t packBack(size_t position, size_t amount);
PHPX_API void finish(String &output, size_t length);
PHPX_API size_t writeHexHigh(char *output, size_t nibbles, const String &input);
PHPX_API size_t writeHexLow(char *output, size_t nibbles, const String &input);
PHPX_API zend_string *numberedKey(zend_string *prefix, size_t index);
PHPX_API String numberedKey(const String &prefix, size_t index);

#if defined(WORDS_BIGENDIAN)
inline constexpr Order nativeOrder = Order::Big;
#else
inline constexpr Order nativeOrder = Order::Little;
#endif

// Specialized by the generated C++ compiler, with no format-code dispatch.
template <typename Unsigned, Order Endian>
inline Unsigned ordered(Unsigned value) {
    constexpr bool swap = Endian != Order::Native && Endian != nativeOrder;
    if constexpr (swap && sizeof(Unsigned) == 2) { return static_cast<Unsigned>((value >> 8) | (value << 8)); }
    if constexpr (swap && sizeof(Unsigned) == 4) { return ZEND_BYTES_SWAP32(value); }
    if constexpr (swap && sizeof(Unsigned) == 8) { return ZEND_BYTES_SWAP64(value); }
    return value;
}

// After byte ordering, narrow fields occupy the low bytes of the wire representation.
template <typename Unsigned, Order Endian, size_t Width>
constexpr size_t integerOffset() {
    static_assert(Width > 0 && Width <= sizeof(Unsigned));
    constexpr Order wire = Endian == Order::Native ? nativeOrder : Endian;
    return wire == Order::Big ? sizeof(Unsigned) - Width : 0;
}

template <typename Unsigned, Order Endian, size_t Width = sizeof(Unsigned)>
inline void writeInteger(char *output, Int value) {
    auto bits = ordered<Unsigned, Endian>(static_cast<Unsigned>(value));
    constexpr auto offset = integerOffset<Unsigned, Endian, Width>();
    memcpy(output, reinterpret_cast<const char *>(&bits) + offset, Width);
}

template <typename Unsigned, Order Endian, bool Signed, size_t Width = sizeof(Unsigned)>
inline Int readInteger(const char *input) {
    Unsigned bits = 0;
    constexpr auto offset = integerOffset<Unsigned, Endian, Width>();
    memcpy(reinterpret_cast<char *>(&bits) + offset, input, Width);
    bits = ordered<Unsigned, Endian>(bits);
    if constexpr (Signed && Width < sizeof(Unsigned)) {
        // Sign-extend from the field width without shifting a negative integer.
        constexpr int64_t sign = int64_t{1} << (Width * CHAR_BIT - 1);
        return static_cast<Int>((static_cast<int64_t>(bits) ^ sign) - sign);
    } else if constexpr (Signed) {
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
    // The caller keeps an owned, stable String snapshot alive for this reader.
    const char *bytes_;
    size_t length_;
    size_t position_ = 0;
    static void invalidOffset();

  public:
    Reader(const String &input, Int offset) {
        const auto *storage = input.str();
        const auto length = ZSTR_LEN(storage);
        if (UNEXPECTED(offset < 0 || static_cast<size_t>(offset) > length)) { invalidOffset(); }
        bytes_ = ZSTR_VAL(storage) + offset;
        length_ = length - offset;
    }
    size_t remaining() const { return length_ - position_; }
    const char *current() const { return bytes_ + position_; }
    void advance(size_t bytes) { position_ += bytes; }
    static bool rangeError(char code);
    bool range(size_t width, char code) const {
        if (EXPECTED(width == 0 || (width <= INT_MAX && position_ <= INT_MAX - width + 1))) { return true; }
        return rangeError(code);
    }
    static bool shortInput(size_t width, size_t available, char code);
    bool need(size_t width, char code, bool bounded = true) const {
        if (UNEXPECTED(bounded && !range(width, code))) { return false; }
        if (EXPECTED(width <= remaining())) { return true; }
        return shortInput(width, remaining(), code);
    }
    bool skip(size_t count, bool star = false);
    void back(size_t count) { position_ = count > position_ ? 0 : position_ - count; }
    void seek(size_t offset);
    String text(size_t count, char mode);
    String hex(size_t nibbles, bool high);
};

// A decoder's table is private until release(). Partial results are reclaimed
// on short input or a throwing handler without constructing a Variant wrapper.
class Result {
    zend_array *table_;

  public:
    explicit Result(uint32_t capacity, bool stringLayout = false) : table_(zend_new_array(capacity)) {
        if (stringLayout) { zend_hash_real_init_mixed(table_); }
    }
    Result(const Result &) = delete;
    Result &operator=(const Result &) = delete;
    ~Result() { if (table_) { zend_array_destroy(table_); } }
    zend_array *table() const { return table_; }
    Variant release() noexcept {
        ZEND_ASSERT(table_ != nullptr);
        auto *result = table_;
        table_ = nullptr;
        return Variant(result, Ctor::Move);
    }
};

namespace detail {
// The compiler proves that every key is a distinct, non-numeric string and
// reserves enough mixed-table capacity. No lookup, resize or user callback.
inline zval *uniqueSlot(zend_array *table, zend_string *key) {
    ZEND_ASSERT(!HT_IS_PACKED(table) && !(HT_FLAGS(table) & HASH_FLAG_UNINITIALIZED));
    ZEND_ASSERT(table->nNumUsed < table->nTableSize);
    const uint32_t index = table->nNumUsed;
    auto *bucket = table->arData + index;
    const zend_ulong hash = zend_string_hash_val(key);
    const uint32_t slot = static_cast<uint32_t>(hash) | table->nTableMask;
    bucket->h = hash;
    bucket->key = zend_string_copy(key);
    if (!ZSTR_IS_INTERNED(key)) { HT_FLAGS(table) &= ~HASH_FLAG_STATIC_KEYS; }
    Z_NEXT(bucket->val) = HT_HASH(table, slot);
    HT_HASH(table, slot) = HT_IDX_TO_HASH(index);
    table->nNumUsed = index + 1;
    ++table->nNumOfElements;
    return &bucket->val;
}
// The compiler proves unique consecutive integer keys starting at one and
// reserves the extra slot for PHP unpack's missing key zero. Initialize only
// after the first successful read, so short inputs keep the old allocation path.
template <uint32_t Index>
inline zval *packedSlot(zend_array *table) {
    static_assert(Index > 0);
    if constexpr (Index == 1) {
        ZEND_ASSERT(HT_FLAGS(table) & HASH_FLAG_UNINITIALIZED);
        zend_hash_real_init_packed(table);
        ZVAL_UNDEF(&table->arPacked[0]);
    } else {
        ZEND_ASSERT(HT_IS_PACKED(table) && table->nNumUsed == Index);
    }
    ZEND_ASSERT(Index < table->nTableSize && table->nNumOfElements == Index - 1);
    table->nNumUsed = Index + 1;
    table->nNumOfElements = Index;
    table->nNextFreeElement = Index + 1;
    return &table->arPacked[Index];
}
}  // namespace detail

template <uint32_t Index>
inline void putPacked(zend_array *table, Int value) {
    ZVAL_LONG(detail::packedSlot<Index>(table), value);
}
template <uint32_t Index>
inline void putPacked(zend_array *table, Float value) {
    ZVAL_DOUBLE(detail::packedSlot<Index>(table), value);
}
template <uint32_t Index>
inline void putPacked(zend_array *table, String value) {
    ZVAL_STR(detail::packedSlot<Index>(table), value.str());
    ZVAL_EMPTY_STRING(value.ptr());
}

inline void putUnique(zend_array *table, zend_string *key, Int value) {
    ZVAL_LONG(detail::uniqueSlot(table, key), value);
}
inline void putUnique(zend_array *table, zend_string *key, Float value) {
    ZVAL_DOUBLE(detail::uniqueSlot(table, key), value);
}
inline void putUnique(zend_array *table, zend_string *key, String value) {
    ZVAL_STR(detail::uniqueSlot(table, key), value.str());
    ZVAL_EMPTY_STRING(value.ptr());
}

// These are only used on the freshly allocated result table. Its values are
// scalar/string snapshots; replacing a duplicate key cannot invoke user code.
template <typename Key>
inline void put(zend_array *output, Key key, Int value) {
    zval item;
    ZVAL_LONG(&item, value);
    if constexpr (std::is_integral_v<Key>) { zend_hash_index_update(output, key, &item); }
    else { zend_symtable_update(output, key, &item); }
}

template <typename Key>
inline void put(zend_array *output, Key key, Float value) {
    zval item;
    ZVAL_DOUBLE(&item, value);
    if constexpr (std::is_integral_v<Key>) { zend_hash_index_update(output, key, &item); }
    else { zend_symtable_update(output, key, &item); }
}

template <typename Key>
inline void put(zend_array *output, Key key, String value) {
    if constexpr (std::is_integral_v<Key>) { zend_hash_index_update(output, key, value.ptr()); }
    else { zend_symtable_update(output, key, value.ptr()); }
    ZVAL_EMPTY_STRING(value.ptr()); // Transfer the owned String into the table.
}

// Existing callers may keep their owning Array wrapper. Generated decoders
// extract its stable, private table once before writing any fields.
template <typename Key, typename Value>
inline void put(Array &output, Key key, Value &&value) {
    put(output.array(), key, std::forward<Value>(value));
}

}  // namespace php::binary
