#pragma once

#include <typephp_array_probe.h>
#include <memory>

using TypePhpBuiltinResolver = zend_function *(*)();

// Only borrow the string when the argument already has the required type.
// Let the original builtin handle conversions, diagnostics and exceptions.
static inline php::Int typephp_mixed_strlen(TypePhpBuiltinResolver resolve, const php::Variant &value) {
    const auto *slot = value.unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(slot) == IS_STRING)) {
        return static_cast<php::Int>(Z_STRLEN_P(slot));
    }
    return php::call(resolve(), php::VarList{value}).toInt();
}

enum class TypePhpStringTransform { Trim, Lower, Upper };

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
    } else {
        return php::String(zend_string_toupper(s), php::Ctor::Move);
    }
}

template <TypePhpStringTransform Op>
static inline php::String typephp_transform_string(TypePhpBuiltinResolver resolve, const php::Variant &value) {
    return typephp_transform_string<Op>(resolve, value.unwrap_ptr());
}

enum class TypePhpStringTest { StartsWith, Contains, PositionZero, PositionFalse };

template <TypePhpStringTest Test>
static inline bool typephp_test_string(TypePhpBuiltinResolver resolve, const php::Variant &value, const php::String &needle) {
    const auto *slot = value.unwrap_ptr();
    if (UNEXPECTED(Z_TYPE_P(slot) != IS_STRING)) {
        auto result = php::call(resolve(), php::VarList{value, needle});
        if constexpr (Test == TypePhpStringTest::PositionZero) {
            return php::sameInteger(result, 0);
        } else if constexpr (Test == TypePhpStringTest::PositionFalse) {
            return result.isFalse();
        }
        return result.toBool();
    }
    auto *s = Z_STR_P(slot);
    if constexpr (Test == TypePhpStringTest::StartsWith || Test == TypePhpStringTest::PositionZero) {
        return zend_string_starts_with(s, needle.str());
    }
    const bool found = needle.length() == 0 ||
        php_memnstr(ZSTR_VAL(s), needle.data(), needle.length(), ZSTR_VAL(s) + ZSTR_LEN(s)) != nullptr;
    return Test == TypePhpStringTest::PositionFalse ? !found : found;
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

static zend_always_inline typephp_detail::FieldString typephp_dim_string(php::Variant &base, const php::String &key) {
    const auto *value = php::detail::probeDim(base.unwrap_ptr(), key);
    if (EXPECTED(value)) {
        return typephp_detail::fieldString(value);
    }
    // probeDim only examines array buckets. A miss has not run ArrayAccess.
    return typephp_detail::fieldString(typephp_copy_dim(base, key).unwrap_ptr());
}
