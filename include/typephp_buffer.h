#pragma once

#include <phpx.h>
#include <std/pack.h>
#include <limits>

PHPX_API zend_result typephp_register_buffer_class();
PHPX_API void typephp_unregister_buffer_class();

namespace php::buffer {
PHPX_API Object createWriter();
PHPX_API Object createWriter(Int capacity);
PHPX_API Object createWriter(const Variant &capacity);
PHPX_API Object createReader(const Variant &value);
PHPX_API Int length(const Variant &self);
PHPX_API Int capacity(const Variant &self);
PHPX_API void reserve(const Variant &self, Int size);
PHPX_API void clear(const Variant &self);
PHPX_API void truncate(const Variant &self, Int length);
PHPX_API void seek(const Variant &self, Int offset, Int whence = SEEK_SET);
PHPX_API Int tell(const Variant &self);
PHPX_API void rewind(const Variant &self);
PHPX_API Int remaining(const Variant &self);
PHPX_API bool eof(const Variant &self);
PHPX_API String toString(const Variant &self);
PHPX_API String readBytes(const Variant &self);
PHPX_API String readBytes(const Variant &self, Int length);
PHPX_API Object slice(const Variant &self, Int length);
PHPX_API void transfer(const Variant &dst, const Variant &src);
PHPX_API void transfer(const Variant &dst, const Variant &src, Int length);
PHPX_API Int readUVarInt(const Variant &self);
PHPX_API void writeUVarInt(const Variant &self, Int value);
PHPX_API void writeBytes(const Variant &self, const String &data);
PHPX_API void fill(const Variant &self, Int value, Int length);

namespace detail {
// Validate the receiver and range, then advance once. The codec must consume
// the returned address immediately, without calling back into user code.
PHPX_API const char *readField(const Variant &self, size_t width);
PHPX_API char *writeField(const Variant &self, size_t width);

template <typename T, size_t Width = sizeof(T)>
inline bool fits(Int value) {
    if constexpr (Width < sizeof(T)) {
        constexpr int64_t limit = int64_t{1} << (Width * CHAR_BIT - std::is_signed_v<T>);
        return value >= (std::is_signed_v<T> ? -limit : 0) && value < limit;
    } else if constexpr (sizeof(T) == sizeof(Int)) {
        // Both 64-bit formats transport the complete bit pattern of a PHP int.
        return true;
    } else {
        return value >= static_cast<Int>((std::numeric_limits<T>::min)()) &&
               value <= static_cast<Int>((std::numeric_limits<T>::max)());
    }
}
}  // namespace detail

template <typename T, binary::Order Order, size_t Width = sizeof(T)>
inline Int readInt(const Variant &self) {
    return binary::readInteger<std::make_unsigned_t<T>, Order, std::is_signed_v<T>, Width>(
        detail::readField(self, Width));
}

template <typename T, binary::Order Order, size_t Width = sizeof(T)>
inline void writeInt(const Variant &self, Int value) {
    if (UNEXPECTED((!detail::fits<T, Width>(value)))) {
        throwExceptionEx(zend_ce_value_error, 0, "Integer is out of range for the binary format");
    }
    binary::writeInteger<std::make_unsigned_t<T>, Order, Width>(detail::writeField(self, Width), value);
}

template <typename T, binary::Order Order>
inline Float readFloat(const Variant &self) {
    return binary::readFloat<T, Order>(detail::readField(self, sizeof(T)));
}

template <typename T, binary::Order Order>
inline void writeFloat(const Variant &self, Float value) {
    binary::writeFloat<T, Order>(detail::writeField(self, sizeof(T)), value);
}

inline Int readVarInt(const Variant &self) {
    const auto bits = static_cast<uint64_t>(readUVarInt(self));
    const Int magnitude = static_cast<Int>(bits >> 1);
    return (bits & 1) ? -1 - magnitude : magnitude;
}

inline void writeVarInt(const Variant &self, Int value) {
    // Shift unsigned bits so that INT64_MIN is well defined.
    const uint64_t bits = (static_cast<uint64_t>(value) << 1) ^ (uint64_t{0} - (value < 0));
    Int encoded;
    memcpy(&encoded, &bits, sizeof(encoded));
    writeUVarInt(self, encoded);
}

inline Int readByte(const Variant &self) {
    return readInt<uint8_t, binary::Order::Native>(self);
}
inline void writeByte(const Variant &self, Int value) {
    writeInt<uint8_t, binary::Order::Native>(self, value);
}
}  // namespace php::buffer
