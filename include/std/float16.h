#pragma once

#include <cstdint>
#include <cstring>
#include <limits>

namespace php::binary {

// Convert directly between binary64 and a 16-bit float. Going through float
// would round twice for values very close to a midpoint.
template <unsigned FractionBits>
struct ShortFloat {
    static_assert(FractionBits == 10 || FractionBits == 7);
    static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
    static constexpr int maxExponent = (1 << (15 - FractionBits)) - 1;
    static constexpr int bias = maxExponent >> 1;
    static constexpr int unit = 1 << FractionBits;
    static constexpr uint64_t hidden = uint64_t{1} << 52;

    static uint16_t encode(double value) {
        uint64_t bits;
        memcpy(&bits, &value, sizeof(bits));
        const uint16_t sign = (bits >> 48) & 0x8000;
        const int exponent = static_cast<int>((bits >> 52) & 0x7ff);
        const uint64_t fraction = bits & (hidden - 1);
        const int target = exponent - 1023 + bias;
        if (target >= maxExponent) {
            const bool nan = exponent == 0x7ff && fraction != 0;
            return static_cast<uint16_t>(sign | (maxExponent << FractionBits) | (nan ? unit / 2 : 0));
        }
        if (target < -static_cast<int>(FractionBits)) {
            return sign;
        }

        // Subnormals share the smallest normal exponent. Include the hidden
        // bit so a rounding carry into the next exponent works at both edges.
        const unsigned shift = 52 - FractionBits + (target > 0 ? 0 : 1 - target);
        const uint64_t significand = hidden | fraction;
        const uint64_t half = uint64_t{1} << (shift - 1);
        const uint64_t retained = significand >> shift;
        const uint64_t remainder = significand & ((half << 1) - 1);
        const bool up = remainder > half || (remainder == half && (retained & 1));
        const int base = target > 0 ? (target - 1) * unit : 0;
        return static_cast<uint16_t>(sign | (base + retained + up));
    }

    static double decode(uint16_t raw) {
        uint64_t bits = static_cast<uint64_t>(raw & 0x8000) << 48;
        int exponent = (raw & 0x7fff) >> FractionBits;
        unsigned fraction = raw & (unit - 1);
        if (exponent == maxExponent) {
            bits |= uint64_t{0x7ff} << 52;
            if (fraction != 0) {
                bits |= hidden >> 1;  // quiet NaN
            }
        } else if (exponent != 0 || fraction != 0) {
            if (exponent == 0) {
                exponent = 1;
                while (fraction < unit) {
                    fraction <<= 1;
                    --exponent;
                }
                fraction -= unit;
            }
            bits |= static_cast<uint64_t>(exponent - bias + 1023) << 52;
            bits |= static_cast<uint64_t>(fraction) << (52 - FractionBits);
        }
        double value;
        memcpy(&value, &bits, sizeof(value));
        return value;
    }
};

using Float16 = ShortFloat<10>;
using BFloat16 = ShortFloat<7>;
}  // namespace php::binary
