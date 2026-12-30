#pragma once

#include "phpx_helper.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <memory>
#include <numeric>
#include <unordered_set>
#include <utility>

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

// Expression results must keep the owning Box alive across the call boundary.
template <typename T>
static inline Var checkedStdContainerBox(Var owner, uint32_t type_id) {
    if (UNEXPECTED(!owner.isBox())) {
        throwStdContainerTypeMismatch();
    }
    (void) toStdContainer<T>(owner, type_id);
    return owner;
}

[[noreturn]] static ZEND_COLD zend_never_inline void throwUninitializedStdContainer(const char *name) {
    throwError("Uninitialized Std container $%s", name);
    std::abort();
}

// A local Box owns the storage. Its rebindable reference uses its own address
// as the unbound sentinel, so even large fixed arrays need no dummy storage.
template <typename T>
class StdContainerRef {
    void *ptr_ = this;

  public:
    StdContainerRef() = default;
    explicit StdContainerRef(T &container) : ptr_(&container) {}
    StdContainerRef(const StdContainerRef &) = delete;
    StdContainerRef &operator=(const StdContainerRef &) = delete;

    bool isDefined() const noexcept {
        return ptr_ != this;
    }

    T &get(const char *name) const {
        if (UNEXPECTED(!isDefined())) {
            throwUninitializedStdContainer(name);
        }
        return value();
    }

    // Only for paths where the compiler proved a successful binding.
    T &value() const noexcept {
        ZEND_ASSERT(isDefined());
        return *static_cast<T *>(ptr_);
    }

    void reset(Var &owner) {
        // A destructor may throw. Invalidate the borrow before releasing the Box.
        ptr_ = this;
        owner.unset();
    }

    void bind(Var &owner, Var next, uint32_t type_id) {
        if (UNEXPECTED(!next.isBox())) {
            throwStdContainerTypeMismatch();
        }
        // Validate before publishing. Moving into the plain local installs
        // the new Box before destroying the old value (which may throw).
        ptr_ = &toStdContainer<T>(next, type_id);
        owner = std::move(next);
    }
};

// Conditional escapes need a stable address even while an iterator or a
// reference to an element is live. Keep ownership in C++ until the first
// PHP value is requested, then transfer the same allocation to Zend.
template <typename T>
class LazyStdContainerSlot {
    using Storage = StdContainerBox<T>;
    const uint32_t type_id_;
    std::unique_ptr<Storage> local_;
    Var owner_;
    T *items_ = nullptr;

    void install(std::unique_ptr<Storage> next) {
        if (owner_.isResource()) {
            items_ = nullptr;
            owner_.unset();
        }
        items_ = &next->container;
        local_ = std::move(next);
    }

  public:
    explicit LazyStdContainerSlot(uint32_t type_id) : type_id_(type_id) {}
    LazyStdContainerSlot(const LazyStdContainerSlot &) = delete;
    LazyStdContainerSlot &operator=(const LazyStdContainerSlot &) = delete;

    bool isDefined() const noexcept {
        return items_ != nullptr;
    }

    T &value() const noexcept {
        ZEND_ASSERT(isDefined());
        return *items_;
    }

    T &get(const char *name) const {
        if (UNEXPECTED(!isDefined())) {
            throwUninitializedStdContainer(name);
        }
        return value();
    }

    Var owner(const char *name) {
        if (local_) {
            owner_ = Var(local_.release());
        } else if (UNEXPECTED(!isDefined())) {
            throwUninitializedStdContainer(name);
        }
        return owner_;
    }

    void reset() {
        items_ = nullptr;
        if (local_) {
            local_.reset();
        } else if (owner_.isResource()) {
            owner_.unset();
        }
    }

    template <typename... Args>
    void emplace(Args &&...args) {
        install(std::make_unique<Storage>(type_id_, std::forward<Args>(args)...));
    }

    template <typename Populate>
    void replace(Populate populate) {
        // Even the initializer may publish the previous binding or throw.
        auto next = std::make_unique<Storage>(type_id_);
        populate(next->container);
        install(std::move(next));
    }
};

// Keep the container and its GC root at a stable address, even for large
// fixed arrays. An unbound local owns no storage and registers no root.
template <typename T, bool Trace = true, bool Shared = Trace>
class NativeContainerSlot {
    struct NoRoot {
        explicit NoRoot(const T &) noexcept {}
    };

    struct Storage {
        T items;
        // Unregister before destroying the entries. Native enums have no edges.
        std::conditional_t<Trace, NativeContainerRootFrame<T>, NoRoot> root;

        template <typename... Args>
        explicit Storage(Args &&...args) : items(std::forward<Args>(args)...), root(items) {}
    };

    // Private scalar slots keep unique storage. Aliases of a Native slot
    // share the allocation and its single root, even after the source rebinds.
    using Owner = std::conditional_t<Shared, std::shared_ptr<T>, std::unique_ptr<T>>;
    Owner current_;

    template <typename... Args>
    static Owner create(Args &&...args) {
        if constexpr (!Shared) {
            static_assert(!Trace);
            return std::make_unique<T>(std::forward<Args>(args)...);
        } else {
            auto storage = std::make_shared<Storage>(std::forward<Args>(args)...);
            return Owner(storage, &storage->items);
        }
    }

  public:
    NativeContainerSlot() = default;
    explicit NativeContainerSlot(T &items) noexcept {
        borrow(items);
    }

    // A direct local or a caller-owned argument outlives all local bindings.
    void borrow(T &items) noexcept {
        current_ = Owner(Owner{}, &items);
    }

    void share(const NativeContainerSlot &source, const char *name) {
        if (UNEXPECTED(!source.isDefined())) {
            throwUninitializedStdContainer(name);
        }
        current_ = source.current_;
    }

    void returnInto(T &result, const char *name) {
        auto &items = get(name);
        if (current_.use_count() == 1) {
            result = std::move(items);
        } else {
            result = items;
        }
    }

    bool isDefined() const noexcept {
        return static_cast<bool>(current_);
    }

    T &value() const noexcept {
        ZEND_ASSERT(isDefined());
        return *current_;
    }

    T &get(const char *name) const {
        if (UNEXPECTED(!isDefined())) {
            throwUninitializedStdContainer(name);
        }
        return value();
    }

    void reset() noexcept {
        current_.reset();
    }

    template <typename... Args>
    void emplace(Args &&...args) {
        current_ = create(std::forward<Args>(args)...);
    }

    // Only for unaliased Native vectors whose capacity is never observed.
    // Bound retained storage after a large iteration to 64 entries per slot.
    void reuseEmptyVector() {
        static_assert(is_std_vector<T>::value);
        constexpr std::size_t maxRetainedCapacity = 64;
        if (current_ && current_->capacity() <= maxRetainedCapacity) {
            if constexpr (Shared) {
                if (current_.use_count() != 1) {
                    emplace();
                    return;
                }
            }
            current_->clear();
        } else {
            emplace();
        }
    }

    template <typename Populate>
    void replace(Populate populate) {
        // The RHS can read the old binding, trigger GC or throw after a
        // partial write. Only publish a completely initialized result.
        auto next = create();
        populate(*next);
        current_.swap(next);
    }
};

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

// Evaluate the key even for an unbound local. Probe once and only visit a
// present element, so property chains never need a second, throwing lookup.
template <size_t Depth = 0, typename Container, typename Key, typename Test>
inline bool stdTestElement(const Container *items, const Key &key, const Test &test) {
    if (items == nullptr) {
        return false;
    }
    if constexpr (is_std_array<Container>::value) {
        const Int index = key[Depth];
        if (!stdKeyExists(*items, index)) {
            return false;
        }
        const auto &entry = (*items)[static_cast<size_t>(index)];
        if constexpr (Depth + 1 < std::tuple_size_v<Key>) {
            return stdTestElement<Depth + 1>(&entry, key, test);
        } else {
            return test(entry);
        }
    } else if constexpr (is_std_vector<Container>::value) {
        return stdKeyExists(*items, key) && test(items->offsetGet(key));
    } else {
        const auto *entry = items->findValue(key);
        return entry != nullptr && test(*entry);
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

namespace detail {
struct StdSliceBounds {
    Int offset;
    Int length;
};

inline StdSliceBounds stdSliceBounds(Int size, Int offset, Int length) {
    const Int first = offset < 0 ? std::max<Int>(0, size + offset) : std::min(size, offset);
    const Int end = length < 0 ? std::max(first, size + length) : first + std::min(length, size - first);
    return {first, end - first};
}
}  // namespace detail

template <typename T, typename Container>
inline StdVector<T> stdSlice(const Container &items, Int offset, Int length = ZEND_LONG_MAX) {
    const auto bounds = detail::stdSliceBounds(static_cast<Int>(items.size()), offset, length);
    StdVector<T> result;
    result.reserve(bounds.length);
    for (Int i = bounds.offset; i < bounds.offset + bounds.length; ++i) {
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

namespace detail {
template <typename Container, typename Entry>
inline const auto &stdEntryValue(const Entry &entry) {
    if constexpr (is_std_vector<Container>::value || is_std_array<Container>::value) {
        return entry;
    } else {
        return entry.second;
    }
}

inline Int stdCombinedSize(size_t left, size_t right) {
    if (UNEXPECTED(left > static_cast<size_t>(ZEND_LONG_MAX) || right > static_cast<size_t>(ZEND_LONG_MAX) - left)) {
        throwExceptionEx(zend_ce_value_error, 0, "Combined container size exceeds PHP_INT_MAX");
    }
    return static_cast<Int>(left + right);
}

template <typename T>
inline bool stdLess(const T &a, const T &b) {
    if constexpr (std::is_same_v<T, String>) {
        return StdStringLess{}(a, b);
    } else if constexpr (std::is_floating_point_v<T>) {
        // Place NaNs last so the ordering stays transitive.
        return !std::isnan(a) && (std::isnan(b) || a < b);
    } else {
        return a < b;
    }
}
}  // namespace detail

template <typename Container>
inline void stdSort(Container &items) {
    if constexpr (is_std_vector<Container>::value) {
        items.assertStructureMutable();
    }
    // Read through the const API to avoid comparing vector<bool> proxy objects.
    using T = std::decay_t<decltype(std::as_const(items).offsetGet(0))>;
    std::stable_sort(items.begin(), items.end(), [](const T &a, const T &b) { return detail::stdLess(a, b); });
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

// Bounds before the first filter refer directly to source positions. After a
// filter, only elements that reach a slice consume its skip/take counters.
template <typename Container, size_t Windows>
class StdSliceRange {
    const Container &source_;
    Int first_ = 0;
    Int length_;
    Int capacity_;
    std::array<StdSliceBounds, Windows> windows_{};
    bool done_ = false;

    auto seek(Int distance) const {
        auto it = source_.begin();
        if constexpr (is_std_ordered_map<Container>::value) {
            const auto size = static_cast<Int>(source_.size());
            if (distance > size / 2) {
                it = source_.end();
                distance -= size;
            }
        }
        std::advance(it, distance);
        return it;
    }

  public:
    explicit StdSliceRange(const Container &source)
        : source_(source), length_(static_cast<Int>(source.size())), capacity_(length_) {}

    void slice(Int offset, Int length = ZEND_LONG_MAX) {
        const auto bounds = stdSliceBounds(length_, offset, length);
        first_ += bounds.offset;
        length_ = capacity_ = bounds.length;
    }

    // The counters consume normalized, nonnegative bounds. The exact number
    // of survivors may be unknown, so reserve at most the possible output size.
    void window(size_t slot, Int offset, Int length = ZEND_LONG_MAX) {
        windows_[slot] = {offset, length};
        capacity_ = stdSliceBounds(capacity_, offset, length).length;
        done_ = capacity_ == 0;
    }

    // Only pure scalar predicates can be replayed. Locate the boundary
    // first, then let the normal forward traversal produce values in order.
    template <typename Matches>
    void filteredWindow(size_t slot, Matches matches, Int offset, Int length = ZEND_LONG_MAX) {
        if (capacity_ == 0 || length == 0 || (offset < 0 && length <= offset)) {
            return window(slot, 0, 0);
        }
        if (offset >= 0 && length >= 0) {
            return window(slot, offset, length);
        }
        if constexpr (!is_std_map<Container>::value) {
            if (slot == 0) {
                // Walk backwards only as far as the requested tail. Increment
                // the negative bound instead of negating ZEND_LONG_MIN.
                [[maybe_unused]] auto guard = algorithmGuard(source_);
                auto it = seek(first_ + length_);
                Int remaining = offset < 0 ? offset : length;
                Int scanned = 0;
                Int count = 0;
                while (scanned < length_ && remaining < 0) {
                    ++scanned;
                    if (matches(*this, *--it)) {
                        ++remaining;
                        ++count;
                    }
                }
                if (offset < 0) {
                    slice(length_ - scanned);
                    return window(slot, 0, stdSliceBounds(count, 0, length).length);
                }
                // A negative length drops the last matches, not the last
                // source positions. The positive offset still counts from zero.
                slice(0, length_ - scanned);
                return window(slot, offset);
            }
        }
        // Hash maps are forward-only. Earlier windows also require forward
        // counters. Count on a copy so the real traversal starts untouched.
        auto scan = *this;
        Int count = 0;
        scan.template search<false>([&](const auto &item) {
            if (matches(scan, item)) {
                ++count;
            }
            return false;
        });
        const auto bounds = stdSliceBounds(count, offset, length);
        window(slot, bounds.offset, bounds.length);
    }

    Int size() const {
        return capacity_;
    }

    auto offsetGet(Int index) const {
        static_assert(Windows == 0, "filtered windows require sequential lookup");
        return source_.offsetGet(first_ + index);
    }

    // A generated foreach owns the loop so PHP break/continue/return
    // retain their normal targets. Count source positions, not survivors.
    auto firstIterator() const {
        return seek(done_ || length_ == 0 ? 0 : first_);
    }

    bool hasPosition(Int position) const {
        return !done_ && position < length_;
    }

    bool take(size_t slot) {
        auto &window = windows_[slot];
        if (window.offset > 0) {
            --window.offset;
            return false;
        }
        if (--window.length == 0) {
            done_ = true;
        }
        return true;
    }

    template <bool Reverse, typename Visit>
    bool search(Visit visit) const {
        static_assert(!Reverse || Windows == 0, "filtered slices must scan forward");
        if (length_ == 0 || done_) {
            return false;
        }
        [[maybe_unused]] auto guard = algorithmGuard(source_);
        bool found = false;
        if constexpr (is_std_map<Container>::value || is_std_ordered_map<Container>::value) {
            using Value = decltype(source_.begin()->second);
            withStdContainerRoot<std::is_pointer_v<Value>>(source_, [&] {
                // Seek once, then visit only the requested entries in projection order.
                auto it = seek(Reverse ? first_ + length_ : first_);
                for (Int left = length_; left > 0; --left) {
                    if constexpr (Reverse) {
                        --it;
                    }
                    found = visit(*it);
                    if (found || done_ || left == 1) {
                        break;
                    }
                    if constexpr (!Reverse) {
                        ++it;
                    }
                }
            });
        } else {
            using Value = std::decay_t<decltype(*source_.begin())>;
            withStdContainerRoot<std::is_pointer_v<Value>>(source_, [&] {
                auto first = source_.begin() + first_;
                auto end = first + length_;
                while (first != end && !done_) {
                    if (visit(Reverse ? *--end : *first++)) {
                        found = true;
                        break;
                    }
                }
            });
        }
        return found;
    }
};

template <typename Container, size_t Windows, typename Visit>
inline void visitFusedEntries(const StdSliceRange<Container, Windows> &items, Visit visit) {
    items.template search<false>([&](const auto &value) {
        visit(value);
        return false;
    });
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

template <size_t Windows, typename Container>
inline auto stdSliceRange(const Container &items) {
    return detail::StdSliceRange<Container, Windows>(items);
}

// The input storage can be narrower than a PHP integer or float.
template <typename Result, typename Container>
inline Result stdSum(const Container &items) {
    Result total = 0;
    detail::visitFusedEntries(items, [&](const auto &entry) {
        const auto &value = detail::stdEntryValue<Container>(entry);
        if constexpr (std::is_integral_v<Result>) {
            if (UNEXPECTED(detail::intAddOverflow(total, static_cast<Int>(value), &total))) {
                throwExceptionEx(zend_ce_arithmetic_error, 0, "Integer overflow in sum()");
            }
        } else {
            total += value;
        }
    });
    return total;
}

template <typename T, bool Maximum, typename Container>
inline T stdExtremum(const Container &items) {
    if (UNEXPECTED(items.size() == 0)) {
        throwExceptionEx(zend_ce_value_error, 0, "%s() requires a non-empty container", Maximum ? "max" : "min");
    }
    auto it = items.begin();
    T best = detail::stdEntryValue<Container>(*it);
    for (++it; it != items.end(); ++it) {
        const auto &entry = *it;
        const auto &value = detail::stdEntryValue<Container>(entry);
        if (Maximum ? detail::stdLess<T>(best, value) : detail::stdLess<T>(value, best)) {
            best = value;
        }
    }
    return best;
}

template <typename Output, typename T, typename Container>
inline Output stdUnique(const Container &items) {
    using Seen = std::conditional_t<std::is_same_v<T, String>,
                                    std::unordered_set<String, StdStringHash, StdStringEqual>,
                                    std::unordered_set<T>>;
    Seen seen;
    Output result;
    for (const auto &entry : items) {
        const auto &value = detail::stdEntryValue<Container>(entry);
        // NaN is never strictly equal, including to itself.
        if constexpr (std::is_floating_point_v<T>) {
            if (!std::isnan(value) && !seen.insert(value).second) {
                continue;
            }
        } else if (!seen.insert(value).second) {
            continue;
        }
        if constexpr (is_std_vector<Output>::value) {
            result.push_back(value);
        } else {
            result.offsetSet(entry.first, value);
        }
    }
    return result;
}

template <typename Output, typename Left, typename Right>
inline Output stdMerge(const Left &left, const Right &right) {
    Output result;
    if constexpr (is_std_vector<Output>::value || is_std_map<Output>::value) {
        result.reserve(detail::stdCombinedSize(left.size(), right.size()));
    }
    if constexpr (is_std_vector<Output>::value) {
        result.appendAll(left);
        result.appendAll(right);
    } else {
        auto append = [&](const auto &source) {
            for (const auto &entry : source) {
                // Preserve integer keys as well as strings. The right side wins.
                result.offsetSet(entry.first, entry.second);
            }
        };
        append(left);
        append(right);
    }
    return result;
}

// Finish all callbacks before committing any algorithm writes. The callbacks
// themselves can still update individual elements via an alias.
template <typename T, typename Container, typename Predicate>
inline Int stdRemoveIf(Container &items, Predicate predicate) {
    items.assertStructureMutable();
    if constexpr (is_std_vector<Container>::value) {
        std::vector<bool> remove;
        remove.reserve(items.size());
        detail::visitStdValues<T>(items, [&](const T &value, auto) { remove.push_back(predicate(value)); });
        size_t write = 0;
        for (size_t read = 0; read < remove.size(); ++read) {
            if (!remove[read]) {
                if (write != read) {
                    std::iter_swap(items.begin() + write, items.begin() + read);
                }
                ++write;
            }
        }
        if (write != remove.size()) {
            items.resize(static_cast<Int>(write));
        }
        return static_cast<Int>(remove.size() - write);
    } else {
        std::vector<typename Container::key_type> keys;
        detail::visitStdValues<T>(items, [&](const T &value, const auto &key) {
            if (predicate(value)) {
                keys.push_back(key);
            }
        });
        Int removed = 0;
        for (const auto &key : keys) {
            removed += items.remove(key);
        }
        return removed;
    }
}

template <typename T, typename Container, typename Callback>
inline void stdTransformInPlace(Container &items, Callback callback) {
    if constexpr (!is_std_array<Container>::value) {
        items.assertStructureMutable();
    }
    StdVector<T> next;
    next.reserve(static_cast<Int>(items.size()));
    detail::withStdContainerRoot<std::is_pointer_v<T>>(next, [&] {
        detail::visitStdValues<T>(items, [&](const T &value, const auto &) {
            next.push_back(static_cast<T>(callback(value)));
        });
        // Keep the original keys and capacity. Retire old Zend values only
        // after the whole container is consistent again.
        auto replacement = next.begin();
        for (auto it = items.begin(); it != items.end(); ++it, ++replacement) {
            if constexpr (is_std_array<Container>::value && std::is_same_v<T, bool>) {
                *it = *replacement;
            } else if constexpr (is_std_array<Container>::value || is_std_vector<Container>::value) {
                std::iter_swap(it, replacement);
            } else if constexpr (std::is_same_v<T, bool>) {
                it->second = *replacement;
            } else {
                std::swap(it->second, *replacement);
            }
        }
    });
}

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
template <typename Container>
inline constexpr bool forwardEndpoint = is_std_map<Container>::value;

template <typename Container, size_t Windows>
inline constexpr bool forwardEndpoint<StdSliceRange<Container, Windows>> = Windows != 0 || is_std_map<Container>::value;

template <bool Reverse, typename Container, size_t Windows, typename Pipeline, typename Accept>
inline bool findStdValue(const StdSliceRange<Container, Windows> &items, Pipeline &pipeline, Accept accept) {
    return items.template search<Reverse>([&](const auto &value) { return pipeline(value, accept); });
}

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

enum class StdLookup { Index, Sequence, Key };

namespace detail {
// A key-preserving map pipeline can test just the original entry. A
// projection or filter instead numbers only values accepted by the pipeline.
template <StdLookup Mode, bool Checked = false, typename Container, typename Pipeline, typename Key, typename Accept>
inline bool lookupStdValue(const Container &items, Pipeline &pipeline, const Key &key, Accept accept) {
    if constexpr (Mode == StdLookup::Key) {
        const auto *value = items.findValue(key);
        const bool found = value && pipeline(*value, accept);
        if constexpr (Checked) {
            if (UNEXPECTED(!found)) {
                throwError("Undefined std container key");
            }
        }
        return found;
    } else {
        if constexpr (!Checked) {
            // A filtered slice reports an upper bound, sufficient to reject misses.
            if (key < 0 || key >= static_cast<Int>(items.size())) {
                return false;
            }
        }
        if constexpr (Mode == StdLookup::Index) {
            if constexpr (Checked) {
                // A slice must validate against its own length before translating the index.
                safeIndex(key, static_cast<Int>(items.size()));
            }
            return pipeline(items.offsetGet(key), accept);
        } else {
            Int size = 0;
            const bool found = findStdValue<false>(items, pipeline, [&](const auto &value) {
                return size++ == key && accept(value);
            });
            if constexpr (Checked) {
                // On a miss the error reports the exact number of survivors,
                // including for negative indices and empty windows.
                if (UNEXPECTED(!found)) {
                    safeIndex(key, size);
                }
            }
            return found;
        }
    }
}
}  // namespace detail

template <StdLookup Mode, typename Output, typename Container, typename Pipeline, typename Key>
inline Output stdOffsetGetFused(const Container &items, Pipeline pipeline, const Key &key) {
    Output result{};
    detail::lookupStdValue<Mode, true>(items, pipeline, key, [&](const Output &value) {
        result = value;
        return true;
    });
    return result;
}

template <StdLookup Mode, typename Container, typename Pipeline, typename Key>
inline bool stdKeyExistsFused(const Container &items, Pipeline pipeline, const Key &key) {
    if constexpr (Mode == StdLookup::Index) {
        return key >= 0 && key < static_cast<Int>(items.size());
    } else {
        return detail::lookupStdValue<Mode>(items, pipeline, key, [](const auto &) { return true; });
    }
}

template <StdLookup Mode, typename Output, typename Container, typename Pipeline, typename Key>
inline Output stdGetOrDefaultFused(const Container &items, Pipeline pipeline, const Key &key, Output fallback) {
    detail::lookupStdValue<Mode>(items, pipeline, key, [&](const Output &value) {
        fallback = value;
        return true;
    });
    return fallback;
}

template <bool Last, typename Output, typename Container, typename Pipeline>
inline Output stdEndpointFused(const Container &items, Pipeline pipeline) {
    Output result{};
    // Hash maps and filtered slice counters require forward traversal.
    constexpr bool forwardLast = Last && detail::forwardEndpoint<Container>;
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
