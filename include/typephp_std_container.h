#pragma once

#include "phpx_helper.h"

namespace php {

[[noreturn]] static inline void throwStdContainerTypeMismatch() {
    throwException(zend_ce_type_error, "std container type mismatch");
    std::abort();
}

template <typename T>
static inline T &toStdContainer(Var &var, uint32_t type_id) {
    auto *base_box = var.toBox<Box>();
    if (UNEXPECTED(base_box->getTypeInfo() != type_id)) {
        throwStdContainerTypeMismatch();
    }
    auto *box = dynamic_cast<StdContainerBox<T> *>(base_box);
    if (UNEXPECTED(box == nullptr)) {
        throwStdContainerTypeMismatch();
    }
    return box->container;
}

// Several TypePHP element types share Variant storage. Carry the declared
// type through the reader so a container of Box or stream never accepts any.
struct StdStreamValue {};

template <bool Last, typename Container>
inline auto stdEndpoint(const Container &items) {
    if (UNEXPECTED(items.size() == 0)) {
        throwExceptionEx(spl_ce_UnderflowException, 0, "Cannot read an empty std container");
    }
    return items.offsetGet(Last ? static_cast<Int>(items.size() - 1) : 0);
}

// Evaluate the scalar once and recursively fill the innermost arrays.
template <typename T, typename Container>
inline void stdFill(Container &items, T value) {
    if constexpr (is_std_array<std::decay_t<decltype(*items.begin())>>::value) {
        for (auto &row : items) {
            stdFill<T>(row, value);
        }
    } else {
        items.fill(value);
    }
}

template <typename Vector, bool Keys, typename Map>
inline Vector stdMapProjection(const Map &items) {
    Vector result;
    result.reserve(static_cast<Int>(items.size()));
    for (const auto &entry : items) {
        if constexpr (Keys) {
            result.push_back(entry.first);
        } else {
            result.push_back(entry.second);
        }
    }
    return result;
}

template <typename Container, typename Key>
inline bool stdKeyExists(const Container &items, const Key &key) {
    if constexpr (is_std_array<Container>::value || is_std_vector<Container>::value) {
        return key >= 0 && static_cast<size_t>(key) < items.size();
    } else {
        return items.findValue(key) != nullptr;
    }
}

// Return a value, never a reference into a temporary container or fallback.
template <typename T, typename Container, typename Key>
inline T stdGetOrDefault(const Container &items, const Key &key, const T &fallback) {
    if constexpr (is_std_array<Container>::value || is_std_vector<Container>::value) {
        return stdKeyExists(items, key) ? items.offsetGet(key) : fallback;
    } else {
        const auto *value = items.findValue(key);
        return value ? *value : fallback;
    }
}

template <typename Key>
inline Var typedArrayGetOrDefault(const Array &items, const Key &key, const Var &fallback) {
    return items.exists(key) ? items.get(key) : fallback;
}

namespace detail {
template <typename T>
inline bool sameStdElement(const T &a, const T &b) {
    if constexpr (is_std_array<T>::value) {
        for (size_t i = 0; i < a.size(); ++i) {
            if (!sameStdElement(a[i], b[i])) {
                return false;
            }
        }
        return true;
    } else if constexpr (std::is_base_of_v<Variant, T>) {
        return a.same(b);
    } else {
        return a == b;
    }
}
}  // namespace detail

template <typename T, typename Container>
inline bool stdContains(const Container &items, const T &needle) {
    for (const auto &entry : items) {
        if constexpr (is_std_array<Container>::value || is_std_vector<Container>::value) {
            if (detail::sameStdElement<T>(entry, needle)) {
                return true;
            }
        } else if (detail::sameStdElement<T>(entry.second, needle)) {
            return true;
        }
    }
    return false;
}

namespace detail {

template <typename Element>
inline auto readStdElement(zval *value, zend_class_entry *ce, const char *kind, size_t position) {
    const char *expected;
    if constexpr (std::is_same_v<Element, Int>) {
        if (EXPECTED(Z_TYPE_P(value) == IS_LONG)) {
            return Z_LVAL_P(value);
        }
        expected = "int";
    } else if constexpr (std::is_same_v<Element, Float>) {
        if (EXPECTED(Z_TYPE_P(value) == IS_DOUBLE)) {
            return Z_DVAL_P(value);
        }
        if (Z_TYPE_P(value) == IS_LONG) {
            return static_cast<Float>(Z_LVAL_P(value));
        }
        expected = "float";
    } else if constexpr (std::is_same_v<Element, Bool>) {
        if (EXPECTED(Z_TYPE_P(value) == IS_TRUE || Z_TYPE_P(value) == IS_FALSE)) {
            return Z_TYPE_P(value) == IS_TRUE;
        }
        expected = "bool";
    } else if constexpr (std::is_same_v<Element, Str>) {
        if (EXPECTED(Z_TYPE_P(value) == IS_STRING)) {
            return Str(Z_STR_P(value));
        }
        expected = "string";
    } else if constexpr (std::is_same_v<Element, Array>) {
        if (EXPECTED(Z_TYPE_P(value) == IS_ARRAY)) {
            return Array(value);
        }
        expected = "array";
    } else if constexpr (std::is_same_v<Element, Object>) {
        if (EXPECTED(Z_TYPE_P(value) == IS_OBJECT && (!ce || instanceof_function(Z_OBJCE_P(value), ce)))) {
            return Object(value);
        }
        expected = ce ? ZSTR_VAL(ce->name) : "object";
    } else if constexpr (std::is_same_v<Element, Var>) {
        return Var(value);
#ifndef PHPX_NANO
    } else if constexpr (std::is_same_v<Element, StdStreamValue>) {
        return toStreamExact(Var(value));
#endif
    } else {
        static_assert(std::is_base_of_v<Box, Element>);
        return toBoxExact<Element>(Var(value));
    }
    throwExceptionEx(zend_ce_type_error,
                     0,
                     "std::%s element %zu must be %s, %s given",
                     kind,
                     position,
                     expected,
                     zend_zval_type_name(value));
    std::abort();
}

template <typename Element, typename Container>
inline void fillStdSequence(Container &out, zend_array *values, zend_class_entry *ce, size_t row = 0) {
    constexpr bool fixed = is_std_array<Container>::value;
    constexpr const char *kind = fixed ? "array" : "vector";
    const size_t count = zend_hash_num_elements(values);
    if constexpr (fixed) {
        if (UNEXPECTED(count != out.size())) {
            throwExceptionEx(zend_ce_value_error,
                             0,
                             "std::array at index %zu expects %zu elements, %zu given",
                             row,
                             out.size(),
                             count);
        }
    } else {
        out.reserve(count);
    }

    zend_ulong index;
    zend_string *key;
    zval *value;
    size_t position = 0;
    ZEND_HASH_FOREACH_KEY_VAL_IND(values, index, key, value) {
        if (UNEXPECTED(key || index != position)) {
            throwExceptionEx(
                zend_ce_value_error, 0, "std::%s expects a list, invalid key at position %zu", kind, position);
        }
        ZVAL_DEREF(value);
        if constexpr (!fixed) {
            out.push_back(readStdElement<Element>(value, ce, kind, position));
        } else if constexpr (is_std_array<std::remove_reference_t<decltype(out[0])>>::value) {
            if (UNEXPECTED(Z_TYPE_P(value) != IS_ARRAY)) {
                throwExceptionEx(zend_ce_type_error,
                                 0,
                                 "std::array row %zu must be array, %s given",
                                 position,
                                 zend_zval_type_name(value));
            }
            fillStdSequence<Element>(out[position], Z_ARRVAL_P(value), ce, position);
        } else {
            out.offsetSet(position, readStdElement<Element>(value, ce, kind, position));
        }
        ++position;
    }
    ZEND_HASH_FOREACH_END();
}

template <typename Element, typename Container>
inline void fillStdMap(Container &out, zend_array *values, zend_class_entry *ce) {
    constexpr bool ordered = is_std_ordered_map<Container>::value;
    constexpr bool strings = std::is_same_v<typename Container::key_type, Str>;
    constexpr const char *kind = ordered ? "orderedMap" : "map";
    // Empty PHP arrays are lists. For nonempty inputs the key check in the
    // insertion loop also rejects lists with a string-key target.
    if (UNEXPECTED(strings && zend_hash_num_elements(values) == 0)) {
        throwExceptionEx(zend_ce_type_error, 0, "std::%s requires int keys for a list", kind);
    }
    if constexpr (!ordered) {
        out.reserve(zend_hash_num_elements(values));
    }
    // Only unchanged PHP keys are known to be unique. Fixed-width key
    // conversion can merge distinct indices, so later values must overwrite.
    const auto insert = [&](auto key, auto &&item) {
        using Key = typename Container::key_type;
        if constexpr (is_std_ordered_map<Container>::value || !PHPX_USE_SWISS_MAP ||
                      (!std::is_same_v<Key, Int> && !std::is_same_v<Key, Str>)) {
            out.offsetSet(Key(key), std::move(item));
        } else {
            out.data_.emplaceUnique(key, std::move(item));
        }
    };
    zend_ulong index;
    zend_string *key;
    zval *value;
    size_t position = 0;
    ZEND_HASH_FOREACH_KEY_VAL_IND(values, index, key, value) {
        if (UNEXPECTED((key != nullptr) != strings)) {
            throwExceptionEx(zend_ce_type_error,
                             0,
                             "std::%s key at position %zu must be %s, %s given",
                             kind,
                             position,
                             strings ? "string" : "int",
                             key ? "string" : "int");
        }
        ZVAL_DEREF(value);
        auto item = readStdElement<Element>(value, ce, kind, position);
        if constexpr (strings) {
            insert(key, std::move(item));
        } else {
            insert(static_cast<Int>(index), std::move(item));
        }
        ++position;
    }
    ZEND_HASH_FOREACH_END();
}

}  // namespace detail

// Move a freshly projected vector into the box without copying its elements again.
template <typename T>
inline Var copyStdContainer(uint32_t type_id, StdVector<T> &&source) {
    return Var(new StdContainerBox<StdVector<T>>(type_id, std::move(source)));
}

template <typename Container>
inline Var copyStdContainer(uint32_t type_id, const Container &source) {
    return Var(new StdContainerBox<Container>(type_id, source));
}

template <typename Container>
inline Var copyStdBox(uint32_t type_id, Var source) {
    if (UNEXPECTED(!source.isBox())) {
        throwStdContainerTypeMismatch();
    }
    return copyStdContainer(type_id, toStdContainer<Container>(source, type_id));
}

template <typename Key, typename Element>
inline StdMap<Key, Element> makeLocalStdMap(const Array &source) {
    StdMap<Key, Element> map;
    detail::fillStdMap<Element>(map, Z_ARRVAL_P(source.unwrap_ptr()), nullptr);
    return map;
}

template <typename Container, typename Element>
inline Var stdContainerFromArray(uint32_t type_id, zend_array *values, zend_class_entry *ce) {
    auto *box = new StdContainerBox<Container>(type_id);
    // Own the partial result during validation. No destination reference
    // escapes if reading a key, element or nested row throws.
    Var owner(box);
    if constexpr (is_std_array<Container>::value || is_std_vector<Container>::value) {
        detail::fillStdSequence<Element>(box->container, values, ce);
    } else {
        detail::fillStdMap<Element>(box->container, values, ce);
    }
    return owner;
}

template <typename Container, typename Element>
inline Var makeStdContainer(uint32_t type_id, const Array &source, zend_class_entry *ce = nullptr) {
    return stdContainerFromArray<Container, Element>(type_id, Z_ARRVAL_P(source.unwrap_ptr()), ce);
}

template <typename Container, typename Element>
inline Var makeStdContainer(uint32_t type_id, Var source, zend_class_entry *ce = nullptr) {
    if (source.isArray()) {
        return stdContainerFromArray<Container, Element>(type_id, Z_ARRVAL_P(source.unwrap_ptr()), ce);
    }
    if (source.isBox()) {
        return copyStdContainer(type_id, toStdContainer<Container>(source, type_id));
    }
    throwExceptionEx(zend_ce_type_error, 0, "Expected array or matching std container, %s given", source.typeStr());
    std::abort();
}

}  // namespace php
