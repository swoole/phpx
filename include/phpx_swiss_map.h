// Copyright 2018 The Abseil Authors.
// Copyright 2025 The Abseil Authors
// Copyright 2026 The PHP-X Authors.
// SPDX-License-Identifier: Apache-2.0
//
// Adapted from Abseil's raw_hash_set and hashtable_control_bytes at
// 0421b82fcd8b16d3a581785f9e140188ab8a3197. This version implements the
// PHPX map operations only, with its own storage, hash mixer and iterators.
// The Apache License, Version 2.0 is in the project's LICENSE file.
#pragma once

#include "phpx_exception_policy.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace php::detail {

class SwissGroup {
  public:
    static constexpr unsigned width = 16;
    static constexpr unsigned char empty = 0x80;
    static constexpr unsigned char deleted = 0xfe;
    static constexpr unsigned char sentinel = 0xff;

    explicit SwissGroup(const unsigned char *ctrl) noexcept {
#if defined(__SSE2__) || defined(_M_X64)
        bytes_ = _mm_loadu_si128(reinterpret_cast<const __m128i *>(ctrl));
#elif defined(__aarch64__) && defined(__ARM_NEON)
        bytes_ = vld1q_u8(ctrl);
#else
        bytes_ = ctrl;
#endif
    }

    unsigned match(unsigned char byte) const noexcept {
#if defined(__SSE2__) || defined(_M_X64)
        return _mm_movemask_epi8(_mm_cmpeq_epi8(bytes_, _mm_set1_epi8(static_cast<char>(byte))));
#elif defined(__aarch64__) && defined(__ARM_NEON)
        const uint8x16_t bits = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
        auto mask = vandq_u8(vceqq_u8(bytes_, vdupq_n_u8(byte)), bits);
        return vaddv_u8(vget_low_u8(mask)) | (vaddv_u8(vget_high_u8(mask)) << 8);
#else
        unsigned mask = 0;
        for (unsigned i = 0; i < width; ++i) {
            mask |= unsigned(bytes_[i] == byte) << i;
        }
        return mask;
#endif
    }

    unsigned full() const noexcept {
#if defined(__SSE2__) || defined(_M_X64)
        return static_cast<unsigned>(~_mm_movemask_epi8(bytes_)) & 0xffff;
#else
        unsigned mask = 0;
        for (unsigned i = 0; i < width; ++i) {
            mask |= unsigned(bytes_[i] < empty) << i;
        }
        return mask;
#endif
    }

    // Both bit scans require a nonzero group mask.
    static unsigned first(unsigned mask) noexcept {
#if defined(_MSC_VER)
        unsigned long index;
        _BitScanForward(&index, mask);
        return index;
#else
        return __builtin_ctz(mask);
#endif
    }
    static unsigned last(unsigned mask) noexcept {
#if defined(_MSC_VER)
        unsigned long index;
        _BitScanReverse(&index, mask);
        return index;
#else
        return 31 - __builtin_clz(mask);
#endif
    }

  private:
#if defined(__SSE2__) || defined(_M_X64)
    __m128i bytes_;
#elif defined(__aarch64__) && defined(__ARM_NEON)
    uint8x16_t bytes_;
#else
    const unsigned char *bytes_;
#endif
};

// The storage belongs to a single map. Rehash invalidates all slot addresses.
// PHPX callers must consume borrowed values before any structural operation.
template <typename K, typename T, typename Hash, typename Equal, bool Dense = false>
class SwissMap {
    using Group = SwissGroup;
    using Entry = std::pair<const K, T>;
    using Index = std::size_t;
    using Byte = unsigned char;
    using Alloc = std::allocator<Entry>;

    Entry *slots_ = nullptr;
    Byte *ctrl_ = nullptr;
    Index mask_ = 0;
    Index size_ = 0;
    Index growth_left_ = 0;
    // A forecast is only consulted when the table actually needs to grow.
    Index growth_hint_ = 0;

    // Store entries, controls (including sentinel and clones), and an
    // optional slot-to-entry index together. Dense iteration and destruction
    // walk adjacent entries. Erasing a key fills its hole with the last entry.
    // Only occupied slots have a valid index. The unused eighth of the flat
    // table pays for most of the index.
    // Use memcpy for the potentially unaligned index following the controls.
    static Index slotCount(Index mask) noexcept {
        return Dense ? limit(mask) : mask;
    }
    static Index allocationSize(Index mask) noexcept {
        const Index bytes = mask + Group::width + (Dense ? mask * sizeof(uint32_t) : 0);
        return slotCount(mask) + (bytes + sizeof(Entry) - 1) / sizeof(Entry);
    }
    Index position(Index slot) const noexcept {
        if constexpr (Dense) {
            uint32_t index;
            std::memcpy(&index, ctrl_ + mask_ + Group::width + slot * sizeof(index), sizeof(index));
            return index;
        }
        return slot;
    }
    void setPosition(Index slot, Index index) noexcept {
        if constexpr (Dense) {
            const auto value = static_cast<uint32_t>(index);
            std::memcpy(ctrl_ + mask_ + Group::width + slot * sizeof(value), &value, sizeof(value));
        }
    }
    Index endIndex() const noexcept {
        return Dense ? size_ : mask_;
    }
    Index findPosition(const K &key) const {
        Index slot = size_ ? probe<false>(key, hashKey(key)) : mask_;
        return slot == mask_ ? endIndex() : position(slot);
    }
    static constexpr Index limit(Index mask) noexcept {
        return mask < Group::width ? mask : mask - mask / 8;
    }
    void resetControls() noexcept {
        std::memset(ctrl_, Group::empty, mask_);
        std::memset(ctrl_ + mask_, Group::sentinel, Group::width);
        if (mask_ >= Group::width) {
            std::memset(ctrl_ + mask_ + 1, Group::empty, Group::width - 1);
        }
        size_ = 0;
        growth_left_ = limit(mask_);
    }
    void setControl(Index i, Byte byte) noexcept {
        ctrl_[i] = byte;
        if (i < Group::width - 1 && mask_ >= Group::width) {
            ctrl_[mask_ + 1 + i] = byte;
        }
    }

    // Zend caches the string hash. Mix the cached word (or integer key)
    // before splitting it into H1 for probing and H2 for SIMD filtering.
    template <typename Key>
    static uint64_t hashKey(const Key &key) {
        uint64_t x = Hash{}(key);
        x ^= x >> 30;
        x *= UINT64_C(0xbf58476d1ce4e5b9);
        x ^= x >> 27;
        x *= UINT64_C(0x94d049bb133111eb);
        return x ^ (x >> 31);
    }
    static Byte h2(uint64_t hash) noexcept {
        return static_cast<Byte>(hash & 0x7f);
    }
    Index start(uint64_t hash) const noexcept {
        // Use table-local salt so different DSOs see the same probe sequence.
        return mask_ < Group::width ? 0 : ((hash >> 7) ^ (reinterpret_cast<uintptr_t>(ctrl_) >> 12)) & mask_;
    }

    struct Probe {
        Index offset;
        Index stride = 0;

        void next(Index mask) noexcept {
            stride += Group::width;
            offset = (offset + stride) & mask;
        }
    };

    // A DELETED slot may precede an equal key. Remember it for insertion
    // but stop searching only at EMPTY (or the end of a single group).
    template <bool Insert>
    Index probe(const K &key, uint64_t hash, Index *available = nullptr) const {
        for (Probe p{start(hash)};; p.next(mask_)) {
            Group group(ctrl_ + p.offset);
            for (unsigned matches = group.match(h2(hash)); matches; matches &= matches - 1) {
                Index i = (p.offset + Group::first(matches)) & mask_;
                if (Equal{}(slots_[position(i)].first, key)) {
                    return i;
                }
            }
            unsigned empty = group.match(Group::empty);
            if constexpr (Insert) {
                if (*available == mask_) {
                    unsigned free = empty | group.match(Group::deleted);
                    if (free) {
                        *available = (p.offset + Group::first(free)) & mask_;
                    }
                }
            }
            if (empty || mask_ < Group::width) {
                return mask_;
            }
        }
    }

    Index firstFree(uint64_t hash) const noexcept {
        for (Probe p{start(hash)};; p.next(mask_)) {
            Group group(ctrl_ + p.offset);
            unsigned free = group.match(Group::empty) | group.match(Group::deleted);
            if (free) {
                return (p.offset + Group::first(free)) & mask_;
            }
        }
    }

    template <typename... Args>
    void place(Index i, uint64_t hash, Args &&...args) {
        const Index index = Dense ? size_ : i;
        ::new (static_cast<void *>(slots_ + index)) Entry(std::forward<Args>(args)...);
        setPosition(i, index);
        growth_left_ -= ctrl_[i] == Group::empty;
        ++size_;
        setControl(i, h2(hash));
    }

    void rehash(Index mask) {
        SwissMap fresh;
        fresh.slots_ = Alloc{}.allocate(allocationSize(mask));
        fresh.ctrl_ = reinterpret_cast<Byte *>(fresh.slots_ + slotCount(mask));
        fresh.mask_ = mask;
        fresh.resetControls();
        for (auto &entry : *this) {
            auto hash = hashKey(entry.first);
            fresh.place(fresh.firstFree(hash), hash, std::move_if_noexcept(entry));
        }
        swap(fresh);
    }

    // During cleanup DELETED denotes a live entry awaiting placement.
    // A displaced entry takes over the current slot and is examined next.
    void dropDeletes() {
        for (Index i = 0; i < mask_; ++i) {
            setControl(i, ctrl_[i] < Group::empty ? Group::deleted : Group::empty);
        }
        for (Index i = 0; i < mask_; ++i) {
            while (ctrl_[i] == Group::deleted) {
                auto hash = hashKey(slots_[i].first);
                Index j = firstFree(hash);
                if (((i - start(hash)) & mask_) / Group::width == ((j - start(hash)) & mask_) / Group::width) {
                    setControl(i, h2(hash));
                    break;
                }
                if (ctrl_[j] == Group::empty) {
                    relocate(j, i);
                    setControl(i, Group::empty);
                } else {
                    Entry tmp(std::move(slots_[j]));
                    slots_[j].~Entry();
                    relocate(j, i);
                    ::new (static_cast<void *>(slots_ + i)) Entry(std::move(tmp));
                }
                setControl(j, h2(hash));
            }
        }
        growth_left_ = limit(mask_) - size_;
    }

    void relocate(Index to, Index from) {
        ::new (static_cast<void *>(slots_ + to)) Entry(std::move(slots_[from]));
        slots_[from].~Entry();
    }

    void prepareInsert() {
        if (mask_ >= Group::width &&
            (size_ <= mask_ / 4 * 3 || (mask_ > max_size() && size_ < limit(mask_)))) {
            if constexpr (Dense) {
                const Index count = size_;
                resetControls();
                for (Index index = 0; index < count; ++index) {
                    const auto hash = hashKey(slots_[index].first);
                    const auto slot = firstFree(hash);
                    setPosition(slot, index);
                    setControl(slot, h2(hash));
                }
                size_ = count;
                growth_left_ -= count;
            } else if constexpr (std::is_nothrow_move_constructible_v<Entry>) {
                dropDeletes();
            } else {
                rehash(mask_);
            }
        } else {
            if (mask_ > max_size()) {
                PHPX_THROW(std::length_error("Swiss table capacity overflow"));
            }
            Index next = mask_ ? mask_ * 2 + 1 : 3;
            const auto hint = growth_hint_;
            if (!mask_) {
                // Allocate only on the first insertion. A filtered loop may
                // never write, and the number of input rows can overcount keys.
                constexpr Index initialEstimate = 1024;
                while (limit(next) < hint && limit(next) < initialEstimate) {
                    next = next * 2 + 1;
                }
            } else {
                // Skip at most two intermediate sizes per actual growth.
                for (unsigned step = 0; step < 2 && limit(next) < hint; ++step) {
                    next = next * 2 + 1;
                }
            }
            rehash(next);
            if (limit(next) < hint) {
                growth_hint_ = hint;
            }
        }
    }

    // An erased slot can end a probe only if no full window crossed it.
    bool wasNeverFull(Index i) const noexcept {
        if (mask_ < Group::width) {
            return true;
        }
        unsigned before = Group(ctrl_ + ((i - Group::width) & mask_)).match(Group::empty);
        unsigned after = Group(ctrl_ + i).match(Group::empty);
        return before && after && Group::first(after) < Group::last(before) + 1;
    }

  public:
    SwissMap() = default;
    SwissMap(const SwissMap &other) {
        SwissMap copy;
        copy.reserve(other.size_);
        for (const auto &entry : other) {
            auto hash = hashKey(entry.first);
            copy.place(copy.firstFree(hash), hash, entry);
        }
        swap(copy);
    }
    SwissMap(SwissMap &&other) noexcept {
        swap(other);
    }
    SwissMap &operator=(SwissMap other) {
        swap(other);
        return *this;
    }
    ~SwissMap() {
        if (slots_) {
            destroyEntries();
            Alloc{}.deallocate(slots_, allocationSize(mask_));
        }
    }
    void swap(SwissMap &other) noexcept {
        std::swap(slots_, other.slots_);
        std::swap(ctrl_, other.ctrl_);
        std::swap(mask_, other.mask_);
        std::swap(size_, other.size_);
        std::swap(growth_left_, other.growth_left_);
        std::swap(growth_hint_, other.growth_hint_);
    }
    static constexpr Index max_size() noexcept {
        constexpr Index bytes = sizeof(Entry) + 1 + (Dense ? sizeof(uint32_t) : 0);
        constexpr auto bound = (std::numeric_limits<std::ptrdiff_t>::max)() / bytes / 4;
        return Dense && bound > limit(UINT32_MAX) ? limit(UINT32_MAX) : bound;
    }
    void reserveEstimate(Index count) noexcept {
        if (!mask_ && count <= max_size()) {
            growth_hint_ = count;
        }
    }
    void reserve(Index count) {
        growth_hint_ = 0;
        if (count <= size_ + growth_left_) {
            return;
        }
        if (count > max_size()) {
            PHPX_THROW(std::length_error("Swiss table capacity overflow"));
        }
        Index mask = mask_ ? mask_ : 3;
        while (limit(mask) < count) {
            mask = mask * 2 + 1;
        }
        rehash(mask);
    }
    Index size() const noexcept {
        return size_;
    }
    void clear() noexcept {
        growth_hint_ = 0;
        if (size_) {
            destroyEntries();
            resetControls();
        }
    }

    template <typename Table, typename Value>
    class Iterator {
        Table *map_ = nullptr;
        Index index_ = 0;
        unsigned remaining_ = 0;

        // Lookups already know their slot. Load control groups only when
        // scanning, and reuse the remaining bits until the group is spent.
        void seek() noexcept {
            while (index_ < map_->mask_) {
                Index base = index_ & ~Index(Group::width - 1);
                remaining_ = Group(map_->ctrl_ + base).full() & (~0u << (index_ - base));
                if (remaining_) {
                    index_ = base + Group::first(remaining_);
                    return;
                }
                index_ = base + Group::width;
            }
            index_ = map_->mask_;
        }

      public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = Entry;
        using difference_type = std::ptrdiff_t;
        using pointer = Value *;
        using reference = Value &;

        Iterator() = default;
        Iterator(Table *map, Index index) : map_(map), index_(index) {}
        static Iterator begin(Table *map) {
            Iterator it(map, 0);
            if constexpr (!Dense) {
                it.seek();
            }
            return it;
        }
        reference operator*() const {
            return map_->slots_[index_];
        }
        pointer operator->() const {
            return &**this;
        }
        Iterator &operator++() {
            if constexpr (Dense) {
                ++index_;
            } else if (!remaining_) {
                ++index_;
                seek();
            } else {
                remaining_ &= remaining_ - 1;
                Index base = index_ & ~Index(Group::width - 1);
                if (remaining_) {
                    index_ = base + Group::first(remaining_);
                } else {
                    index_ = base + Group::width;
                    seek();
                }
            }
            return *this;
        }
        Iterator operator++(int) {
            auto previous = *this;
            ++*this;
            return previous;
        }
        bool operator==(const Iterator &other) const {
            return index_ == other.index_ && map_ == other.map_;
        }
        bool operator!=(const Iterator &other) const {
            return !(*this == other);
        }
    };

    using iterator = Iterator<SwissMap, Entry>;
    using const_iterator = Iterator<const SwissMap, const Entry>;

    auto begin() noexcept {
        return iterator::begin(this);
    }
    auto end() noexcept {
        return iterator(this, endIndex());
    }
    auto begin() const noexcept {
        return const_iterator::begin(this);
    }
    auto end() const noexcept {
        return const_iterator(this, endIndex());
    }

    // A full scan can consume every live bit of each group in one loop.
    // Keep the same slot order as Iterator, including after erasures.
    template <typename Visit>
    void forEachEntry(Visit &&visit) const {
        if constexpr (Dense) {
            for (Index i = 0; i < size_; ++i) {
                visit(std::as_const(slots_[i]));
            }
        } else {
            for (Index base = 0; base < mask_; base += Group::width) {
                for (unsigned live = Group(ctrl_ + base).full(); live; live &= live - 1) {
                    visit(std::as_const(slots_[base + Group::first(live)]));
                }
            }
        }
    }

    iterator find(const K &key) {
        return iterator(this, findPosition(key));
    }
    const_iterator find(const K &key) const {
        return const_iterator(this, findPosition(key));
    }
    template <typename Key, typename U>
    std::pair<iterator, bool> insert_or_assign(Key &&key, U &&value) {
        auto result = insertValue(std::forward<Key>(key), std::forward<U>(value));
        if (!result.second) {
            // A Zend destructor may resize the table. Never touch the slot
            // after releasing the old value.
            result.first->second = std::forward<U>(value);
        }
        return result;
    }
    template <typename U>
    std::pair<iterator, bool> try_emplace(const K &key, U &&value) {
        return insertValue(key, std::forward<U>(value));
    }
    // Only for an empty, pre-sized table built from a source with unique
    // keys. Construct the key in place after locating its destination.
    template <typename Key, typename U>
    void emplaceUnique(Key key, U &&value) {
        if (!growth_left_) {
            PHPX_THROW(std::length_error("Swiss table import exceeds reserved capacity"));
        }
        const auto hash = hashKey(key);
        place(firstFree(hash), hash, key, std::forward<U>(value));
    }
    Index erase(const K &key) {
        Index i = size_ ? probe<false>(key, hashKey(key)) : mask_;
        if (i == mask_) {
            return 0;
        }
        bool empty = wasNeverFull(i);
        const Index index = position(i);
        // Locate the tail before destroying any entry, including an aliased
        // erase key. Publish the new layout before releasing the old value.
        Index tail = mask_;
        if constexpr (Dense) {
            static_assert(std::is_nothrow_move_constructible_v<Entry>);
            if (index != size_ - 1) {
                const auto &last = slots_[size_ - 1].first;
                tail = probe<false>(last, hashKey(last));
            }
        }
        [[maybe_unused]] T retired(std::move(slots_[index].second));
        slots_[index].~Entry();
        if constexpr (Dense) {
            if (tail != mask_) {
                relocate(index, size_ - 1);
                setPosition(tail, index);
            }
        }
        setControl(i, empty ? Group::empty : Group::deleted);
        growth_left_ += empty;
        --size_;
        return 1;
    }

  private:
    template <typename Key, typename U>
    std::pair<iterator, bool> insertValue(Key &&key, U &&value) {
        auto hash = hashKey(key);
        Index vacancy = mask_;
        Index i = mask_ ? probe<true>(key, hash, &vacancy) : 0;
        if (i != mask_) {
            return {iterator(this, position(i)), false};
        }
        i = vacancy;
        if (i == mask_ || (growth_left_ == 0 && ctrl_[i] == Group::empty)) {
            // Both arguments can refer to the old table.
            Entry pending(std::forward<Key>(key), std::forward<U>(value));
            prepareInsert();
            i = firstFree(hash);
            place(i, hash, std::move(pending));
        } else {
            place(i, hash, std::forward<Key>(key), std::forward<U>(value));
        }
        return {iterator(this, position(i)), true};
    }

    void destroyEntries() noexcept {
        if constexpr (!std::is_trivially_destructible_v<Entry>) {
            if constexpr (Dense) {
                std::destroy_n(slots_, size_);
            } else {
                // The sentinel (and padding for small tables) never sets a
                // live bit. Visit each control group only once.
                for (Index base = 0; base < mask_; base += Group::width) {
                    for (unsigned live = Group(ctrl_ + base).full(); live; live &= live - 1) {
                        slots_[base + Group::first(live)].~Entry();
                    }
                }
            }
        }
    }
};

}  // namespace php::detail
