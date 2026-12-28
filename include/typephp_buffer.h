#pragma once

#include <phpx.h>
#ifndef PHPX_NANO
#include <phpx_big_int.h>
#endif
#include <std/float16.h>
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
PHPX_API Int readVLQ(const Variant &self);
PHPX_API void writeVLQ(const Variant &self, Int value);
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

#ifndef PHPX_NANO
// A single GMP word spans the entire field, including leading zero bytes.
template <binary::Order Order>
inline constexpr int bigIntEndian = Order == binary::Order::Big ? 1 : (Order == binary::Order::Little ? -1 : 0);

template <size_t Width, bool Signed, binary::Order Order>
inline Variant readBigInt(const Variant &self) {
    static_assert((Width == 8 && !Signed) || Width == 16);
    constexpr size_t bits = Width * CHAR_BIT;
    const char *field = detail::readField(self, Width);
    auto *number = new BigInt();
    mpz_ptr value = number->value.get_mpz_t();
    mpz_import(value, 1, 1, Width, bigIntEndian<Order>, 0, field);
    if constexpr (Signed) {
        if (mpz_tstbit(value, bits - 1)) {
            mpz_class modulus;
            mpz_setbit(modulus.get_mpz_t(), bits);
            mpz_sub(value, value, modulus.get_mpz_t());
        }
    }
    return Variant(number);
}

template <size_t Width, bool Signed, binary::Order Order>
inline void writeBigInt(const Variant &self, Variant number) {
    static_assert((Width == 8 && !Signed) || Width == 16);
    constexpr size_t bits = Width * CHAR_BIT;
    mpz_srcptr value = number.toBox<BigInt>()->value.get_mpz_t();
    const int sign = mpz_sgn(value);
    const size_t magnitude = mpz_sizeinbase(value, 2);
    // The only signed value with a full-width magnitude is -2^(bits - 1).
    const bool minimum = Signed && sign < 0 && magnitude == bits && mpz_divisible_2exp_p(value, bits - 1);
    if (UNEXPECTED((!Signed && sign < 0) || (magnitude > bits - Signed && !minimum))) {
        throwExceptionEx(zend_ce_value_error, 0, "BigInt is out of range for the binary format");
    }

    char *field = detail::writeField(self, Width);
    if (sign == 0) {
        // GMP exports zero words for zero, including when overwriting an existing field.
        memset(field, 0, Width);
        return;
    }
    if constexpr (Signed) {
        if (sign < 0) {
            mpz_class encoded;
            mpz_fdiv_r_2exp(encoded.get_mpz_t(), value, bits);
            mpz_export(field, nullptr, 1, Width, bigIntEndian<Order>, 0, encoded.get_mpz_t());
            return;
        }
    }
    mpz_export(field, nullptr, 1, Width, bigIntEndian<Order>, 0, value);
}
#endif

template <typename T, binary::Order Order>
inline Float readFloat(const Variant &self) {
    if constexpr (std::is_floating_point_v<T>) {
        return binary::readFloat<T, Order>(detail::readField(self, sizeof(T)));
    } else {
        return T::decode(static_cast<uint16_t>(readInt<uint16_t, Order>(self)));
    }
}

template <typename T, binary::Order Order>
inline void writeFloat(const Variant &self, Float value) {
    if constexpr (std::is_floating_point_v<T>) {
        binary::writeFloat<T, Order>(detail::writeField(self, sizeof(T)), value);
    } else {
        binary::writeInteger<uint16_t, Order>(detail::writeField(self, 2), T::encode(value));
    }
}

// Packed BCD stores the tens digit in the high nibble in both byte orders.
template <size_t Width, binary::Order Order>
inline Int readBCD(const Variant &self) {
    static_assert(Width >= 1 && Width <= 8);
    constexpr bool little = (Order == binary::Order::Native ? binary::nativeOrder : Order) == binary::Order::Little;
    const auto *data = reinterpret_cast<const unsigned char *>(detail::readField(self, Width));
    uint64_t result = 0;
    for (size_t i = 0; i < Width; ++i) {
        const auto byte = data[little ? Width - 1 - i : i];
        const unsigned high = byte >> 4;
        const unsigned low = byte & 0xf;
        if (UNEXPECTED(high > 9 || low > 9)) {
            // No user code runs between readField and restoring the original cursor.
            seek(self, -static_cast<Int>(Width), SEEK_CUR);
            throwExceptionEx(zend_ce_value_error, 0, "Invalid packed BCD digit");
        }
        result = result * 100 + high * 10 + low;
    }
    if constexpr (sizeof(Int) < 8) {
        if (UNEXPECTED(result > ZEND_LONG_MAX)) {
            seek(self, -static_cast<Int>(Width), SEEK_CUR);
            throwExceptionEx(zend_ce_value_error, 0, "BCD value exceeds the PHP integer range");
        }
    }
    return static_cast<Int>(result);
}

template <size_t Width, binary::Order Order>
inline void writeBCD(const Variant &self, Int value) {
    static_assert(Width >= 1 && Width <= 8);
    constexpr bool little = (Order == binary::Order::Native ? binary::nativeOrder : Order) == binary::Order::Little;
    if (UNEXPECTED(value < 0)) {
        throwExceptionEx(zend_ce_value_error, 0, "BCD value must be non-negative");
    }
    unsigned char encoded[Width];
    for (size_t i = 0; i < Width; ++i) {
        const auto pair = value % 100;
        encoded[little ? i : Width - 1 - i] = static_cast<unsigned char>((pair / 10) * 16 + pair % 10);
        value /= 100;
    }
    if (UNEXPECTED(value != 0)) {
        throwExceptionEx(zend_ce_value_error, 0, "BCD value exceeds field width");
    }
    memcpy(detail::writeField(self, Width), encoded, Width);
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
