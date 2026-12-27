#pragma once

#include "phpx_helper.h"
#include <algorithm>
#include <cmath>
#include <iterator>
#include <numeric>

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

template <typename T, typename Container>
inline Int stdIndexOf(const Container &items, const T &needle) {
    Int index = 0;
    for (const auto &item : items) {
        if (detail::sameStdElement<T>(item, needle)) {
            return index;
        }
        ++index;
    }
    return -1;
}

template <typename T, typename Container>
inline StdVector<T> stdSlice(const Container &items, Int offset, Int length = ZEND_LONG_MAX) {
    const auto size = static_cast<Int>(items.size());
    const Int first = offset < 0 ? std::max<Int>(0, size + offset) : std::min(size, offset);
    const Int end = length < 0 ? std::max(first, size + length) : first + std::min(length, size - first);
    StdVector<T> result;
    result.reserve(end - first);
    for (Int i = first; i < end; ++i) {
        result.push_back(items.offsetGet(i));
    }
    return result;
}

template <typename Container>
inline void stdReverse(Container &items) {
    if constexpr (is_std_vector<Container>::value) {
        items.assertStructureMutable();
    }
    std::reverse(items.begin(), items.end());
}

template <typename Container>
inline void stdSort(Container &items) {
    if constexpr (is_std_vector<Container>::value) {
        items.assertStructureMutable();
    }
    // Read through the const API to avoid comparing vector<bool> proxy objects.
    using T = std::decay_t<decltype(std::as_const(items).offsetGet(0))>;
    std::stable_sort(items.begin(), items.end(), [](const T &a, const T &b) {
        if constexpr (std::is_same_v<T, String>) {
            return StdStringLess{}(a, b);
        } else if constexpr (std::is_floating_point_v<T>) {
            // Place NaNs last so the ordering stays transitive.
            return !std::isnan(a) && (std::isnan(b) || a < b);
        } else {
            return a < b;
        }
    });
}

namespace detail {
template <typename Container>
inline auto algorithmGuard(const Container &items) {
    if constexpr (is_std_array<Container>::value) {
        return nullptr;
    } else {
        return items.iterationGuard();
    }
}

// A callback can replace a slot or trigger collection. Keep the old pointer
// alive independently of its source until we have consumed the result.
template <typename T, typename Action>
inline void withStdValueRoot(T &value, Action action) {
    if constexpr (std::is_pointer_v<T>) {
        NativeRootSlot slots[] = {&value};
        NativeRootFrame root(slots, 1);
        action();
    } else {
        action();
    }
}

template <bool Native, typename Container, typename Action>
inline void withStdContainerRoot(const Container &items, Action action) {
    if constexpr (Native) {
        NativeContainerRootFrame<Container> root(items);
        action();
    } else {
        action();
    }
}

// Only the compiler's read-only pipelines may borrow entries for the full
// traversal. No callback can replace a slot, so rooting the source once keeps
// every original pointer live. Mutable callbacks still use visitStdValues.
template <typename Container, typename Visit>
inline void visitFusedEntries(const Container &items, Visit visit) {
    if constexpr (is_std_map<Container>::value || is_std_ordered_map<Container>::value) {
        using Value = decltype(items.begin()->second);
        withStdContainerRoot<std::is_pointer_v<Value>>(items, [&] { items.forEachEntry(visit); });
    } else {
        using Value = std::decay_t<decltype(*items.begin())>;
        [[maybe_unused]] auto guard = algorithmGuard(items);
        withStdContainerRoot<std::is_pointer_v<Value>>(items, [&] {
            for (const auto &entry : items) {
                visit(entry);
            }
        });
    }
}

template <typename T, typename Container, typename Visit>
inline void visitStdValues(const Container &items, Visit visit) {
    [[maybe_unused]] auto guard = algorithmGuard(items);
    for (const auto &entry : items) {
        if constexpr (is_std_vector<Container>::value || is_std_array<Container>::value) {
            T value = entry;
            withStdValueRoot(value, [&] { visit(value, 0); });
        } else {
            T value = entry.second;
            withStdValueRoot(value, [&] { visit(value, entry.first); });
        }
    }
}
}  // namespace detail

// Merge indices instead of exposing the backing storage to a user comparator.
// A throwing callback leaves the order intact. Even an inconsistent comparator
// cannot advance either cursor past its run.
template <typename T, typename Container, typename Compare>
inline void stdSort(Container &items, Compare compare) {
    if constexpr (is_std_vector<Container>::value) {
        items.assertStructureMutable();
    }
    [[maybe_unused]] auto guard = detail::algorithmGuard(items);
    const auto size = items.size();
    if (size < 2) {
        return;
    }
    std::vector<size_t> order(size), buffer(size);
    std::iota(order.begin(), order.end(), 0);
    for (size_t width = 1; width < size; width *= 2) {
        for (size_t first = 0; first < size; first += 2 * width) {
            const size_t mid = std::min(first + width, size);
            const size_t end = std::min(mid + width, size);
            size_t left = first, right = mid;
            for (size_t i = first; i < end; ++i) {
                bool takeRight = left == mid;
                if (!takeRight && right < end) {
                    T a = items[order[right]], b = items[order[left]];
                    detail::withStdValueRoot(a, [&] {
                        detail::withStdValueRoot(b, [&] { takeRight = compare(a, b) < 0; });
                    });
                }
                buffer[i] = takeRight ? order[right++] : order[left++];
            }
        }
        order.swap(buffer);
    }
    for (size_t i = 0; i < size; ++i) {
        size_t current = i;
        while (order[current] != i) {
            const size_t next = order[current];
            std::iter_swap(items.begin() + current, items.begin() + next);
            order[current] = current;
            current = next;
        }
        order[current] = current;
    }
}

template <typename Output, typename T, bool Filter, bool NativeOutput, typename Container, typename Callback>
inline Output stdTransform(const Container &items, Callback callback) {
    Output result;
    if constexpr (is_std_vector<Output>::value || is_std_map<Output>::value) {
        result.reserve(static_cast<Int>(items.size()));
    }
    auto build = [&] {
        detail::visitStdValues<T>(items, [&](const T &value, const auto &key) {
            auto append = [&](auto &&item) {
                if constexpr (is_std_vector<Output>::value) {
                    result.push_back(std::forward<decltype(item)>(item));
                } else {
                    result.offsetSet(key, std::forward<decltype(item)>(item));
                }
            };
            if constexpr (Filter) {
                if (callback(value)) {
                    append(value);
                }
            } else {
                append(callback(value));
            }
        });
    };
    detail::withStdContainerRoot<NativeOutput>(result, build);
    return result;
}

// The compiler supplies a non-escaping pipeline. An early return
// rejects just this element. Keep the same source guard as stdTransform.
template <typename Output, typename T, bool Reserve, bool NativeOutput = false, typename Container, typename Pipeline>
inline Output stdTransformFused(const Container &items, Pipeline pipeline) {
    Output result;
    if constexpr (Reserve) {
        result.reserve(static_cast<Int>(items.size()));
    }
    detail::withStdContainerRoot<NativeOutput>(result, [&] {
        detail::visitFusedEntries(items, [&](const T &value) { pipeline(value, result); });
    });
    return result;
}

// A map pipeline borrows the entire entry. It can project either
// component or keep the key when constructing an OrderedMap.
template <typename Output, bool Reserve, bool NativeOutput = false, typename Map, typename Pipeline>
inline Output stdTransformEntries(const Map &items, Pipeline pipeline) {
    Output result;
    if constexpr (Reserve) {
        result.reserve(static_cast<Int>(items.size()));
    }
    detail::withStdContainerRoot<NativeOutput>(result, [&] {
        detail::visitFusedEntries(items, [&](const auto &entry) { pipeline(entry, result); });
    });
    return result;
}

template <typename Accumulator, typename Container, typename Pipeline>
inline Accumulator stdReduceEntries(const Container &items, Pipeline pipeline, Accumulator initial) {
    static_assert(!std::is_pointer_v<Accumulator>, "fused reductions require scalar accumulators");
    detail::visitFusedEntries(items, [&](const auto &entry) { initial = pipeline(initial, entry); });
    return initial;
}

namespace detail {
// Only pure scalar pipelines may skip elements or visit them in reverse.
// A filter returns false without calling accept, so rejected elements never
// advance the index of the transformed sequence.
template <bool Reverse, typename Container, typename Pipeline, typename Accept>
inline bool findStdValue(const Container &items, Pipeline &pipeline, Accept accept) {
    [[maybe_unused]] auto guard = algorithmGuard(items);
    auto matches = [&](const auto &value) { return pipeline(value, accept); };
    if constexpr (Reverse) {
        return std::any_of(std::make_reverse_iterator(items.end()), std::make_reverse_iterator(items.begin()), matches);
    } else {
        return std::any_of(items.begin(), items.end(), matches);
    }
}
}  // namespace detail

template <bool Last, typename Output, typename Container, typename Pipeline>
inline Output stdEndpointFused(const Container &items, Pipeline pipeline) {
    Output result{};
    // A hash map only has forward iterators. Retain the last accepted
    // projection in the same order as keys() or values() would produce.
    constexpr bool forwardLast = Last && is_std_map<Container>::value;
    bool found = false;
    detail::findStdValue<Last && !forwardLast>(items, pipeline, [&](const Output &value) {
        result = value;
        found = true;
        return !forwardLast;
    });
    if (UNEXPECTED(!found)) {
        throwExceptionEx(spl_ce_UnderflowException, 0, "Cannot read an empty std container");
    }
    return result;
}

template <typename Container, typename Pipeline>
inline bool stdEmptyFused(const Container &items, Pipeline pipeline) {
    return !detail::findStdValue<false>(items, pipeline, [](const auto &) { return true; });
}

template <typename Output, typename Container, typename Pipeline>
inline Int stdIndexOfFused(const Container &items, Pipeline pipeline, const Output &needle) {
    Int index = 0;
    const bool found = detail::findStdValue<false>(items, pipeline, [&](const Output &value) {
        if (detail::sameStdElement<Output>(value, needle)) {
            return true;
        }
        ++index;
        return false;
    });
    return found ? index : -1;
}

template <typename T, typename Accumulator, typename Container, typename Callback>
inline Accumulator stdReduce(const Container &items, Callback callback, Accumulator initial) {
    detail::withStdValueRoot(initial, [&] {
        detail::visitStdValues<T>(items, [&](const T &value, const auto &) { initial = callback(initial, value); });
    });
    return initial;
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

// Move a fresh algorithm result into its box without copying the elements again.
template <typename Container, std::enable_if_t<!std::is_lvalue_reference_v<Container>, int> = 0>
inline Var copyStdContainer(uint32_t type_id, Container &&source) {
    return Var(new StdContainerBox<Container>(type_id, std::move(source)));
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
