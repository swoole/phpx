/*
  +----------------------------------------------------------------------+
  | PHP-X                                                                |
  +----------------------------------------------------------------------+
  | This source file is subject to version 2.0 of the Apache license,    |
  | that is bundled with this package in the file LICENSE, and is        |
  | available through the world-wide-web at the following url:           |
  | http://www.apache.org/licenses/LICENSE-2.0.html                      |
  | If you did not receive a copy of the Apache2.0 license and are unable|
  | to obtain it through the world-wide-web, please send a note to       |
  | license@swoole.com so we can mail you a copy immediately.            |
  +----------------------------------------------------------------------+
  | Author: Tianfeng Han  <rango@swoole.com>                             |
  +----------------------------------------------------------------------+
*/

#pragma once

#include "phpx_types.h"

namespace php {
template <typename T>
static inline Variant operator+(T a, const Variant &b) {
    if constexpr (is_integral_non_bool_v<T>) {
        // Only two integers can reuse the checked RHS overload in reverse.
        // Keep the original operand order for conversions and object handlers.
        if (EXPECTED(b.isInt())) {
            return b + a;
        }
    }
    return Variant(a) + b;
}

template <typename T>
static inline Variant operator-(T a, const Variant &b) {
    return Variant(a) - b;
}

template <typename T>
static inline Variant operator*(T a, const Variant &b) {
    return Variant(a) * b;
}

template <typename T>
static inline Variant operator/(T a, const Variant &b) {
    return Variant(a) / b;
}

template <typename T>
static inline Variant operator%(T a, const Variant &b) {
    return Variant(a) % b;
}

static inline Variant operator%(Float a, const Variant &b) {
    return Variant(a) % b;
}

template <typename T>
static inline Variant operator<<(T a, const Variant &b) {
    return Variant(a) << b;
}

template <typename T>
static inline Variant operator>>(T a, const Variant &b) {
    return Variant(a) >> b;
}

template <typename T>
static inline Variant operator&(T a, const Variant &b) {
    return Variant(a) & b;
}

template <typename T>
static inline Variant operator|(T a, const Variant &b) {
    return Variant(a) | b;
}

template <typename T>
static inline Variant operator^(T a, const Variant &b) {
    return Variant(a) ^ b;
}

template <typename T>
static inline Variant operator<=(T a, const Variant &b) {
    return Variant(b >= a);
}

template <typename T>
static inline Variant operator<(T a, const Variant &b) {
    return Variant(b > a);
}

template <typename T>
static inline Variant operator>=(T a, const Variant &b) {
    return Variant(b <= a);
}

template <typename T>
static inline Variant operator>(T a, const Variant &b) {
    return Variant(b < a);
}

template <typename T>
static inline bool operator==(T a, const Variant &b) {
    return b == a;
}

template <typename T>
static inline bool operator!=(T a, const Variant &b) {
    return b != a;
}
}  // namespace php
