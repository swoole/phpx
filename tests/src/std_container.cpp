#include "phpx_test.h"
#include "phpx_func.h"
#include "typephp_helper.h"

#include <cstring>
#include <unordered_map>

using namespace php;

// ============ StdContainerBox ============

TEST(std_container_box, checked_binding) {
    using Pair = StdArray<Int, 2>;
    static_assert(sizeof(StdContainerRef<StdArray<Int, 1000000>>) == sizeof(void *));
    Var owner;
    StdContainerRef<Pair> ref;
    EXPECT_FALSE(ref.isDefined());
    try_call([&]() { (void) ref.get("p"); }, "Uninitialized Std container $p");
    ref.bind(owner, Var(new StdContainerBox<Pair>(42)), 42);
    ASSERT_TRUE(ref.isDefined());
    ref.get("p")[0] = 7;
    Var old = owner;
    try_call([&]() { ref.bind(owner, Var(1), 42); }, "std container type mismatch");
    try_call([&]() { ref.bind(owner, Var(new StdContainerBox<Pair>(43)), 42); }, "std container type mismatch");
    try_call([&]() { ref.bind(owner, Var(new StdContainerBox<StdVector<Int>>(42)), 42); }, "std container type mismatch");
    EXPECT_EQ(&ref.get("p"), &toStdContainer<Pair>(old, 42));
    EXPECT_EQ(&ref.get("p"), &toStdContainer<Pair>(owner, 42));
    ref.bind(owner, Var(new StdContainerBox<Pair>(42)), 42);
    EXPECT_NE(&ref.get("p"), &toStdContainer<Pair>(old, 42));
    EXPECT_EQ(toStdContainer<Pair>(old, 42)[0], 7);
    ref.reset(owner);
    EXPECT_FALSE(ref.isDefined());
    EXPECT_FALSE(owner.isBox());
    ref.reset(owner);
    try_call([&]() { (void) ref.get("p"); }, "Uninitialized Std container $p");
    ref.bind(owner, old, 42);
    EXPECT_EQ(ref.value()[0], 7);
    ref.reset(owner);
    EXPECT_EQ(toStdContainer<Pair>(old, 42)[0], 7);
}

TEST(std_container_box, lazy_binding) {
    using Vector = StdVector<Int>;
    LazyStdContainerSlot<Vector> slot(42);
    try_call([&]() { (void) slot.owner("v"); }, "Uninitialized Std container $v");
    const auto before = zend_hash_num_elements(&EG(regular_list));
    slot.emplace(2);
    auto *original = &slot.get("v");
    original->offsetSet(0, 7);
    EXPECT_EQ(zend_hash_num_elements(&EG(regular_list)), before);

    Var first = slot.owner("v");
    Var second = slot.owner("v");
    EXPECT_EQ(zend_hash_num_elements(&EG(regular_list)), before + 1);
    EXPECT_EQ(Z_RES_P(first.unwrap_ptr()), Z_RES_P(second.unwrap_ptr()));
    EXPECT_EQ(original, &toStdContainer<Vector>(first, 42));
    try_call([&]() { slot.replace([](Vector &next) { next.offsetGet(0); }); }, "out of bounds");
    EXPECT_EQ(original, &slot.value());

    slot.replace([&](Vector &next) { next.push_back(slot.value().offsetGet(0) + 1); });
    EXPECT_EQ(zend_hash_num_elements(&EG(regular_list)), before + 1);
    EXPECT_EQ(slot.value().offsetGet(0), 8);
    EXPECT_EQ(toStdContainer<Vector>(second, 42).offsetGet(0), 7);
    Var current = slot.owner("v");
    EXPECT_NE(Z_RES_P(first.unwrap_ptr()), Z_RES_P(current.unwrap_ptr()));
    slot.reset();
    slot.reset();
    EXPECT_FALSE(slot.isDefined());
    EXPECT_EQ(toStdContainer<Vector>(current, 42).offsetGet(0), 8);
    first.unset();
    second.unset();
    current.unset();
    EXPECT_EQ(zend_hash_num_elements(&EG(regular_list)), before);
}

TEST(std_container_box, construct_default) {
    Var v = Var(new StdContainerBox<StdVector<Int>>(42));
    auto *box = v.toBox<StdContainerBox<StdVector<Int>>>();
    ASSERT_NE(box, nullptr);
    ASSERT_EQ(box->getTypeInfo(), 42u);
    ASSERT_EQ(box->container.size(), 0u);
}

TEST(std_container_box, construct_with_container_args) {
    Var v = Var(new StdContainerBox<StdVector<Int>>(99, (std::size_t) 10));
    auto *box = v.toBox<StdContainerBox<StdVector<Int>>>();
    ASSERT_NE(box, nullptr);
    ASSERT_EQ(box->getTypeInfo(), 99u);
    ASSERT_EQ(box->container.size(), 10u);
}

TEST(std_container_box, destroy_via_unset) {
    // Box cleanup via Var::unset() — no leak, no crash
    Var v = Var(new StdContainerBox<StdVector<Int>>(1, (std::size_t) 5));
    v.unset();
    // After unset(), Var is in undefined state (not null), but cleanup was done
}

TEST(std_container_box, type_info_preserved) {
    Var v = Var(new StdContainerBox<StdVector<Int>>(0xDEAD));
    auto *box = v.toBox<StdContainerBox<StdVector<Int>>>();
    ASSERT_EQ(box->getTypeInfo(), 0xDEADu);
}

// ============ StdArray via StdContainerBox ============

using StdArray5Int = StdArray<Int, 5>;

TEST(std_container_box, stdarray_access) {
    Var v = Var(new StdContainerBox<StdArray5Int>(0));
    auto &arr = v.toBox<StdContainerBox<StdArray5Int>>()->container;

    arr.offsetSet(0, 10);
    arr.offsetSet(1, 20);
    arr.offsetSet(2, 30);

    ASSERT_EQ(arr.offsetGet(0), 10);
    ASSERT_EQ(arr.offsetGet(1), 20);
    ASSERT_EQ(arr.offsetGet(2), 30);
    ASSERT_EQ(arr.size(), 5u);
}

TEST(std_container_box, stdarray_out_of_bounds) {
    Var v = Var(new StdContainerBox<StdArray5Int>(0));
    auto &arr = v.toBox<StdContainerBox<StdArray5Int>>()->container;

    try_call(
        []() {
            Var v2 = Var(new StdContainerBox<StdArray5Int>(0));
            auto &a = v2.toBox<StdContainerBox<StdArray5Int>>()->container;
            a.offsetGet(100);
        },
        "out of bounds");
}

TEST(std_container_box, stdarray_unset) {
    Var v = Var(new StdContainerBox<StdArray5Int>(0));
    auto &arr = v.toBox<StdContainerBox<StdArray5Int>>()->container;

    arr.offsetSet(0, 42);
    ASSERT_EQ(arr.offsetGet(0), 42);
    arr.offsetUnset(0);
    ASSERT_EQ(arr.offsetGet(0), 0);
}

TEST(std_container_box, stdarray_partial_initializer_value_initializes_tail) {
    StdArray<Int, 4> arr{10, 20};
    ASSERT_EQ(arr.offsetGet(0), 10);
    ASSERT_EQ(arr.offsetGet(1), 20);
    ASSERT_EQ(arr.offsetGet(2), 0);
    ASSERT_EQ(arr.offsetGet(3), 0);
}

TEST(std_container_box, stdarray_rejects_too_many_initializers) {
    try_call([]() { (void) StdArray<Int, 1>{1, 2}; }, "Too many initializers");
}

// ============ StdVector via StdContainerBox ============

TEST(std_container_box, stdvector_push_back) {
    Var v = Var(new StdContainerBox<StdVector<Int>>(0));
    auto &vec = v.toBox<StdContainerBox<StdVector<Int>>>()->container;

    vec.push_back(100);
    vec.push_back(200);
    vec.push_back(300);

    ASSERT_EQ(vec.size(), 3u);
    ASSERT_EQ(vec.offsetGet(0), 100);
    ASSERT_EQ(vec.offsetGet(1), 200);
    ASSERT_EQ(vec.offsetGet(2), 300);
}

TEST(std_container_box, stdvector_offset_set) {
    Var v = Var(new StdContainerBox<StdVector<Int>>(0, (std::size_t) 3));
    auto &vec = v.toBox<StdContainerBox<StdVector<Int>>>()->container;

    vec.offsetSet(0, 10);
    vec.offsetSet(1, 20);
    vec.offsetSet(2, 30);

    ASSERT_EQ(vec[0], 10);
    ASSERT_EQ(vec[1], 20);
    ASSERT_EQ(vec[2], 30);
}

TEST(std_container_box, stdvector_default_value) {
    Var v = Var(new StdContainerBox<StdVector<Int>>(0, (std::size_t) 5));
    auto &vec = v.toBox<StdContainerBox<StdVector<Int>>>()->container;

    for (Int i = 0; i < 5; i++) {
        ASSERT_EQ(vec.offsetGet(i), 0);
    }
}

// ============ StdOrderedMap via StdContainerBox ============

TEST(std_container_box, stdordered_map_set_get) {
    Var v = Var(new StdContainerBox<StdOrderedMap<Int, String>>(0));
    auto &map = v.toBox<StdContainerBox<StdOrderedMap<Int, String>>>()->container;

    map.offsetSet(1, String("one"));
    map.offsetSet(2, String("two"));
    map.offsetSet(3, String("three"));

    ASSERT_EQ(map.size(), 3u);
    ASSERT_STREQ(map.offsetGet(1).toCString(), "one");
    ASSERT_STREQ(map.offsetGet(2).toCString(), "two");
    ASSERT_STREQ(map.offsetGet(3).toCString(), "three");
}

TEST(std_container_box, stdordered_map_overwrite) {
    Var v = Var(new StdContainerBox<StdOrderedMap<Int, String>>(0));
    auto &map = v.toBox<StdContainerBox<StdOrderedMap<Int, String>>>()->container;

    map.offsetSet(1, String("first"));
    map.offsetSet(1, String("second"));

    ASSERT_EQ(map.size(), 1u);
    ASSERT_STREQ(map.offsetGet(1).toCString(), "second");
}

TEST(std_container_box, stdordered_map_unset) {
    Var v = Var(new StdContainerBox<StdOrderedMap<Int, String>>(0));
    auto &map = v.toBox<StdContainerBox<StdOrderedMap<Int, String>>>()->container;

    map.offsetSet(1, String("one"));
    map.offsetSet(2, String("two"));
    ASSERT_EQ(map.size(), 2u);

    map.offsetUnset(1);
    ASSERT_EQ(map.size(), 1u);
}

TEST(std_container_box, stdordered_map_string_keys) {
    Var v = Var(new StdContainerBox<StdOrderedMap<String, Int>>(0));
    auto &map = v.toBox<StdContainerBox<StdOrderedMap<String, Int>>>()->container;

    map.offsetSet(String("aaa"), 100);
    map.offsetSet(String("bbb"), 200);

    ASSERT_EQ(map.size(), 2u);
    ASSERT_EQ(map.offsetGet(String("aaa")), 100);
    ASSERT_EQ(map.offsetGet(String("bbb")), 200);
}

TEST(std_container_box, stdordered_map_missing_read_does_not_insert) {
    StdOrderedMap<Int, Int> map;
    try_call([&map]() { (void) map.offsetGet(42); }, "Undefined std container key");
    ASSERT_EQ(map.size(), 0u);
}

TEST(std_container_box, stdordered_map_iteration_guard) {
    StdOrderedMap<Int, Int> map;
    map.offsetSet(1, 10);
    auto guard = map.iterationGuard();
    map.offsetSet(1, 20);
    ASSERT_EQ(map.offsetGet(1), 20);
    try_call([&map]() { map.offsetSet(2, 30); }, "structurally modify");
    try_call([&map]() { map.offsetUnset(1); }, "structurally modify");
    ASSERT_EQ(map.size(), 1u);
}

// ============ StdMap via StdContainerBox ============

TEST(std_container_box, stdordered_map__TMP__set_get) {
    Var v = Var(new StdContainerBox<StdMap<Int, Int>>(0));
    auto &map = v.toBox<StdContainerBox<StdMap<Int, Int>>>()->container;

    map.offsetSet(10, 100);
    map.offsetSet(20, 200);
    map.offsetSet(30, 300);

    ASSERT_EQ(map.size(), 3u);
    ASSERT_EQ(map.offsetGet(10), 100);
    ASSERT_EQ(map.offsetGet(20), 200);
    ASSERT_EQ(map.offsetGet(30), 300);
}

TEST(std_container_box, stdordered_map__TMP__string_keys) {
    Var v = Var(new StdContainerBox<StdMap<String, Int>>(0));
    auto &map = v.toBox<StdContainerBox<StdMap<String, Int>>>()->container;

    map.offsetSet(String("foo"), 1);
    map.offsetSet(String("bar"), 2);

    ASSERT_EQ(map.size(), 2u);
    ASSERT_EQ(map.offsetGet(String("foo")), 1);
    ASSERT_EQ(map.offsetGet(String("bar")), 2);
}

TEST(std_container_box, stdordered_map__TMP__unset) {
    Var v = Var(new StdContainerBox<StdMap<Int, Int>>(0));
    auto &map = v.toBox<StdContainerBox<StdMap<Int, Int>>>()->container;

    map.offsetSet(1, 10);
    map.offsetSet(2, 20);
    map.offsetUnset(1);

    ASSERT_EQ(map.size(), 1u);
    ASSERT_EQ(map.offsetGet(2), 20);
}

TEST(std_container_box, stdmap_missing_read_does_not_insert) {
    StdMap<Int, Int> map;
    try_call([&map]() { (void) map.offsetGet(42); }, "Undefined std container key");
    ASSERT_EQ(map.size(), 0u);
}

TEST(std_container_box, stdmap_lazy_default_only_runs_for_missing_key) {
    StdMap<Int, Int> map;
    map.offsetSet(1, 10);
    int factory_calls = 0;
    ASSERT_EQ(map.offsetGetForUpdateLazy(1,
                                         [&factory_calls]() {
                                             ++factory_calls;
                                             return 20;
                                         }),
              10);
    ASSERT_EQ(factory_calls, 0);
    ASSERT_EQ(map.offsetGetForUpdateLazy(2,
                                         [&factory_calls]() {
                                             ++factory_calls;
                                             return 30;
                                         }),
              30);
    ASSERT_EQ(factory_calls, 1);
}

TEST(std_container_box, clear_preserves_binding_and_obeys_iteration_guards) {
    StdVector<Var> vector;
    vector.push_back(Var(1));
    StdMap<Int, Int> map;
    StdOrderedMap<Int, String> ordered;
    map.offsetSet(1, 2);
    ordered.offsetSet(1, String("first"));
    {
        auto guard = vector.iterationGuard();
        auto map_guard = map.iterationGuard();
        auto ordered_guard = ordered.iterationGuard();
        try_call([&]() { vector.clear(); }, "structurally modify");
        try_call([&]() { map.clear(); }, "structurally modify");
        try_call([&]() { ordered.clear(); }, "structurally modify");
    }
    vector.clear();
    map.clear();
    ordered.clear();
    ASSERT_EQ(vector.size(), 0u);
    ASSERT_EQ(map.size(), 0u);
    ASSERT_EQ(ordered.size(), 0u);
    vector.push_back(Var(3));
    ASSERT_EQ(vector.offsetGet(0).toInt(), 3);
}

TEST(std_container_box, stdvector_iteration_guard) {
    StdVector<Int> vector{1, 2, 3};
    auto guard = vector.iterationGuard();
    vector.offsetSet(0, 10);
    ASSERT_EQ(vector.offsetGet(0), 10);
    try_call([&vector]() { vector.push_back(4); }, "structurally modify");
    ASSERT_EQ(vector.size(), 3u);
}

// ============ php::toStdContainer ============

TEST(std_container_cast, vector_int) {
    Var v = Var(new StdContainerBox<StdVector<Int>>(42, std::initializer_list<Int>{1, 2, 3, 4, 5}));
    auto &vec = php::toStdContainer<StdVector<Int>>(v, 42);

    ASSERT_EQ(vec.size(), 5u);
    ASSERT_EQ(vec[0], 1);
    ASSERT_EQ(vec[4], 5);
}

TEST(std_container_cast, vector_modify) {
    Var v = Var(new StdContainerBox<StdVector<Int>>(100));
    auto &vec = php::toStdContainer<StdVector<Int>>(v, 100);

    vec.push_back(42);
    ASSERT_EQ(vec.size(), 1u);
    ASSERT_EQ(vec[0], 42);
}

TEST(std_container_cast, type_mismatch_throws) {
    try_call(
        []() {
            Var v = Var(new StdContainerBox<StdVector<Int>>(1));
            php::toStdContainer<StdVector<Int>>(v, 999);  // wrong type_id
        },
        "type mismatch");
}

TEST(std_container_cast, array_type) {
    Var v = Var(new StdContainerBox<StdArray<Int, 3>>(7, std::initializer_list<Int>{10, 20, 30}));
    auto &arr = php::toStdContainer<StdArray<Int, 3>>(v, 7);

    ASSERT_EQ(arr.size(), 3u);
    ASSERT_EQ(arr[0], 10);
    ASSERT_EQ(arr[1], 20);
    ASSERT_EQ(arr[2], 30);
}

TEST(std_container_cast, map_type) {
    Var v = Var(new StdContainerBox<StdOrderedMap<Int, String>>(5));
    auto &map = php::toStdContainer<StdOrderedMap<Int, String>>(v, 5);

    map.offsetSet(1, String("alpha"));
    ASSERT_STREQ(map.offsetGet(1).toCString(), "alpha");
}

// ============ toBox recovery ============

TEST(to_box, vector_int) {
    Var v = Var(new StdContainerBox<StdVector<Int>>(42, std::initializer_list<Int>{1, 2, 3, 4, 5}));
    auto &vec = v.toBox<StdContainerBox<StdVector<Int>>>()->container;

    ASSERT_EQ(vec.size(), 5u);
    ASSERT_EQ(vec[0], 1);
    ASSERT_EQ(vec[4], 5);
}

TEST(to_box, vector_modify) {
    Var v = Var(new StdContainerBox<StdVector<Int>>(100));
    auto &vec = v.toBox<StdContainerBox<StdVector<Int>>>()->container;

    vec.push_back(42);
    ASSERT_EQ(vec.size(), 1u);
    ASSERT_EQ(vec[0], 42);
}

TEST(to_box, array_type) {
    Var v = Var(new StdContainerBox<StdArray<Int, 3>>(7, std::initializer_list<Int>{10, 20, 30}));
    auto &arr = v.toBox<StdContainerBox<StdArray<Int, 3>>>()->container;

    ASSERT_EQ(arr.size(), 3u);
    ASSERT_EQ(arr[0], 10);
    ASSERT_EQ(arr[1], 20);
    ASSERT_EQ(arr[2], 30);
}

TEST(to_box, map_type) {
    Var v = Var(new StdContainerBox<StdOrderedMap<Int, String>>(5));
    auto &map = v.toBox<StdContainerBox<StdOrderedMap<Int, String>>>()->container;

    map.offsetSet(1, String("alpha"));
    ASSERT_STREQ(map.offsetGet(1).toCString(), "alpha");
}

// ============ Multiple containers ============

TEST(std_container_box, multiple_independent_containers) {
    Var v1 = Var(new StdContainerBox<StdVector<Int>>(1));
    Var v2 = Var(new StdContainerBox<StdVector<Int>>(2));

    auto &vec1 = v1.toBox<StdContainerBox<StdVector<Int>>>()->container;
    auto &vec2 = v2.toBox<StdContainerBox<StdVector<Int>>>()->container;

    vec1.push_back(100);
    vec2.push_back(200);

    ASSERT_EQ(vec1.size(), 1u);
    ASSERT_EQ(vec2.size(), 1u);
    ASSERT_EQ(vec1[0], 100);
    ASSERT_EQ(vec2[0], 200);
}

TEST(std_container_box, different_container_types) {
    Var v = Var(new StdContainerBox<StdArray<Int, 3>>(10, std::initializer_list<Int>{1, 2, 3}));
    Var v2 = Var(new StdContainerBox<StdVector<Int>>(20, (std::size_t) 3));
    Var v3 = Var(new StdContainerBox<StdOrderedMap<Int, Int>>(30));

    auto &arr = v.toBox<StdContainerBox<StdArray<Int, 3>>>()->container;
    auto &vec = v2.toBox<StdContainerBox<StdVector<Int>>>()->container;
    auto &map = v3.toBox<StdContainerBox<StdOrderedMap<Int, Int>>>()->container;

    ASSERT_EQ(arr.size(), 3u);
    ASSERT_EQ(vec.size(), 3u);
    map.offsetSet(1, 42);
    ASSERT_EQ(map.size(), 1u);
}

TEST(std_container_init, box_copy_is_independent_and_checks_type_and_kind) {
    using Vector = StdVector<Int>;
    Array data;
    data.append(10);
    Var source = makeStdContainer<Vector, Int>(41, data);
    Var copy = copyStdBox<Vector>(41, source);
    auto &original = toStdContainer<Vector>(source, 41);
    auto &result = toStdContainer<Vector>(copy, 41);
    result[0] = 20;
    original.push_back(30);
    EXPECT_EQ(original[0], 10);
    EXPECT_EQ(result.size(), 1u);
    try_call([&]() { copyStdBox<Vector>(42, source); }, "type mismatch");
    try_call([&]() { copyStdBox<StdArray<Int, 1>>(41, source); }, "type mismatch");
}

TEST(std_container_init, sequence_requires_list_and_checks_every_row) {
    using Matrix = StdArray<StdArray<Int, 2>, 2>;
    Array input;
    input.append(Array{1, 2});
    input.append(Array{3, 4});
    Var grid = makeStdContainer<Matrix, Int>(43, input);
    EXPECT_EQ(toStdContainer<Matrix>(grid, 43)[1][1], 4);
    input.set(1, Array{3});
    try_call([&]() { makeStdContainer<Matrix, Int>(43, input); }, "expects 2 elements");
    Array sparse;
    sparse.set(2, 9);
    try_call([&]() { makeStdContainer<StdVector<Int>, Int>(44, sparse); }, "expects a list");
}

TEST(std_container_init, maps_preserve_keys_and_check_mixed_input) {
    using HashMap = StdMap<Int, Int>;
    using SortedMap = StdOrderedMap<String, Int>;
    Array input;
    input.set(-5, 18);
    Var result = makeStdContainer<HashMap, Int>(45, input);
    EXPECT_EQ(toStdContainer<HashMap>(result, 45).offsetGet(-5), 18);
    input.set("k", 19);
    try_call([&]() { makeStdContainer<HashMap, Int>(45, input); }, "must be int");
    try_call([&]() { makeStdContainer<SortedMap, Int>(46, input); }, "must be string");
    try_call([]() { makeStdContainer<SortedMap, Int>(46, Array{}); }, "int keys");
}

TEST(std_container_init, narrowed_keys_overwrite_after_conversion) {
    using Map = StdMap<uint8_t, uint16_t>;
    Array input;
    input.set(1, 7);
    input.set(257, 65539);
    Var result = makeStdContainer<Map, Int>(50, input);
    auto &map = toStdContainer<Map>(result, 50);
    ASSERT_EQ(map.size(), 1u);
    EXPECT_EQ(map.offsetGet(1), 3);
}

TEST(std_container_init, bool_vector_preserves_values_when_copied) {
    using Flags = StdVector<Bool>;
    Array input{true, false};
    Var result = makeStdContainer<Flags, Bool>(47, input);
    auto &flags = toStdContainer<Flags>(result, 47);
    const Flags copy(flags);
    flags[0] = false;
    EXPECT_TRUE(copy.offsetGet(0));
    EXPECT_FALSE(copy[1]);
    EXPECT_FALSE(flags.offsetGet(0));
}

TEST(std_container_map, collisions_deletion_and_copy) {
    struct ConstantHash {
        std::size_t operator()(Int) const noexcept {
            return 19;
        }
    };
    php::detail::MapStorage<Int, std::string, ConstantHash, std::equal_to<Int>> table;
    for (Int i = 0; i < 512; ++i) {
        table.insert_or_assign(i, std::to_string(i));
    }
    for (Int i = 0; i < 512; i += 2) {
        table.erase(i);
    }
    for (Int i = 1; i < 512; i += 2) {
        ASSERT_NE(table.find(i), table.end());
        EXPECT_EQ(table.try_emplace(i, "duplicate").first->second, std::to_string(i));
    }
    EXPECT_EQ(table.size(), 256u);
    auto copy = table;
    table.clear();
    copy.reserve(1024);
    size_t count = 0;
    for (const auto &entry : copy) {
        EXPECT_EQ(entry.first % 2, 1);
        EXPECT_EQ(entry.second, std::to_string(entry.first));
        ++count;
    }
    EXPECT_EQ(count, 256u);
}

TEST(std_container_map, updates_and_churn_match_reference) {
    StdMap<Int, Int> table;
    std::unordered_map<Int, Int> reference;
    uint32_t state = 42;
    for (Int i = 0; i < 50000; ++i) {
        state = state * 1664525u + 1013904223u;
        Int key = (state >> 8) % 257;
        if (state & 1) {
            table.offsetUnset(key);
            reference.erase(key);
        } else {
            table.offsetGetForUpdate(key) += i;
            reference[key] += i;
        }
        if (i % 100 == 0) {
            ASSERT_EQ(reference.size(), table.size());
            size_t visited = 0;
            for (const auto &entry : table) {
                ASSERT_EQ(reference.at(entry.first), entry.second);
                ++visited;
            }
            ASSERT_EQ(visited, reference.size());
        }
    }
}

TEST(std_container_map, aliased_value_survives_growth) {
    StdMap<Int, String> table;
    table.offsetSet(0, String("payload"));
    for (Int i = 1; i < 1024; ++i) {
        table.offsetSet(i, table.offsetGet(i - 1));
    }
    table.reserve(4096);
    EXPECT_STREQ(table.offsetGet(1023).data(), "payload");
    EXPECT_EQ(table.size(), 1024u);
    try_call([&table]() { table.reserve(-1); }, "capacity");
    auto guard = table.iterationGuard();
    try_call([&table]() { table.reserve(8192); }, "during foreach");
}

TEST(std_container_map, object_index_survives_collisions_and_tail_relocation) {
    struct ConstantHash {
        std::size_t operator()(Int) const noexcept {
            return 123;
        }
    };
    using Table = php::detail::MapStorage<Int, Object, ConstantHash, std::equal_to<Int>>;
    Table table;
    std::vector<Object> objects;
    for (Int i = 0; i < 256; ++i) {
        objects.emplace_back(newObject("stdClass"));
        table.insert_or_assign(i, objects.back());
    }
    for (Int i = 0; i < 256; i += 3) {
        auto it = table.find(i);
        ASSERT_NE(it, table.end());
        EXPECT_EQ(table.erase(it->first), 1u);
        EXPECT_EQ(table.erase(i), 0u);
    }
    auto copy = table;
    table.clear();
    copy.reserve(512);
    for (Int i = 0; i < 256; ++i) {
        const auto result = copy.try_emplace(i, objects[i]);
        EXPECT_EQ(result.second, i % 3 == 0);
        ASSERT_EQ(result.first->second.object(), objects[i].object());
    }
    const Table &view = copy;
    ASSERT_EQ(view.size(), objects.size());
    for (const auto &entry : view) {
        ASSERT_NE(view.find(entry.first), view.end());
        EXPECT_EQ(view.find(entry.first)->second.object(), objects[entry.first].object());
    }
}

TEST(std_container_map, object_churn_matches_reference) {
    StdMap<Str, Object> table;
    Object odd = newObject("stdClass");
    Object even = newObject("stdClass");
    std::unordered_map<std::string, zend_object *> reference;
    uint32_t state = 19;
    for (Int i = 0; i < 12000; ++i) {
        state = state * 1664525u + 1013904223u;
        auto key = std::to_string((state >> 10) % 127);
        if (state & 1) {
            table.offsetUnset(Str(key));
            reference.erase(key);
        } else {
            auto &value = (state & 2) ? odd : even;
            table.offsetSet(Str(key), Object(value));
            reference[key] = value.object();
        }
        if (i % 100 == 0) {
            ASSERT_EQ(table.size(), reference.size());
            for (const auto &item : reference) {
                ASSERT_EQ(table.offsetGet(Str(item.first)).object(), item.second);
            }
        }
    }
}

TEST(std_container_map, estimates_follow_moves_and_preserve_mixed_values) {
    StdMap<Int, Var> initial;
    initial.reserveEstimate(65536);
    EXPECT_EQ(initial.size(), 0u);
    StdMap<Int, Var> table(std::move(initial));
    for (Int i = 0; i < 32768; ++i) {
        table.offsetSet(i, i % 2 ? Var(i) : Var(std::to_string(i)));
    }
    for (Int i = 0; i < 32768; i += 3) {
        table.offsetUnset(i);
    }
    auto copy = table;
    table.clear();
    copy.reserve(65536);
    for (const auto &entry : copy) {
        ASSERT_NE(entry.first % 3, 0);
        ASSERT_EQ(entry.second.toInt(), entry.first);
        ASSERT_EQ(copy.offsetGet(entry.first).isString(), entry.first % 2 == 0);
    }
    EXPECT_EQ(copy.size(), 21845u);
    table.reserveEstimate(1000000);
    table.reserve(4);
    table.offsetSet(2, Var(42));
    EXPECT_EQ(table.offsetGet(2).toInt(), 42);
    auto guard = table.iterationGuard();
    try_call([&table]() { table.reserveEstimate(65536); }, "during foreach");
}

TEST(std_container_init, array_import_owns_keys_and_dereferences_values) {
    using Map = StdMap<Str, Int>;
    for (int n : {1, 3, 7, 15, 16, 28, 29, 56, 57, 224, 225, 1024}) {
        Array source;
        for (int i = 0; i < n; ++i) {
            source.set(("k" + std::to_string(i)).c_str(), i);
        }
        auto *first = zend_hash_str_find(Z_ARRVAL_P(source.ptr()), ZEND_STRL("k0"));
        ASSERT_NE(first, nullptr);
        ZVAL_MAKE_REF(first);
        auto local = makeLocalStdMap<Str, Int>(source);
        Var boxed = makeStdContainer<Map, Int>(49, source);
        ZVAL_LONG(Z_REFVAL_P(first), -1);
        source = Array{};
        auto &shared = toStdContainer<Map>(boxed, 49);
        ASSERT_EQ(local.size(), static_cast<size_t>(n));
        ASSERT_EQ(shared.size(), local.size());
        for (int i = 0; i < n; ++i) {
            Str key("k" + std::to_string(i));
            ASSERT_EQ(local.offsetGet(key), i);
            ASSERT_EQ(shared.offsetGet(key), i);
            local.offsetUnset(key);
        }
        ASSERT_EQ(local.size(), 0u);
    }
}

TEST(std_container_algorithms, aggregates_and_merge) {
    StdArray<uint8_t, 3> input{200, 2, 200};
    EXPECT_EQ(stdSum<Int>(input), 402);
    EXPECT_EQ((stdExtremum<uint8_t, false>(input)), 2);
    EXPECT_EQ((stdExtremum<uint8_t, true>(input)), 200);
    using Vector = StdVector<uint8_t>;
    auto unique = stdUnique<Vector, uint8_t>(input);
    auto merged = stdMerge<Vector>(unique, input);
    ASSERT_EQ(merged.size(), 5);
    EXPECT_EQ(merged[1], 2);
    unique.appendAll(unique);
    ASSERT_EQ(unique.size(), 4);
    EXPECT_EQ(unique[2], 200);
    EXPECT_EQ(unique[3], 2);
    try_call([] { stdExtremum<Int, true>(StdVector<Int>{}); }, "non-empty");
    try_call([] { stdSum<Int>(StdVector<Int>{ZEND_LONG_MAX, 1}); }, "overflow");
}

TEST(std_container_algorithms, in_place_callbacks) {
    StdVector<bool> flags{true, false, true};
    stdTransformInPlace<bool>(flags, [](bool b) { return !b; });
    EXPECT_EQ(stdRemoveIf<bool>(flags, [](bool b) { return !b; }), 2);
    ASSERT_EQ(flags.size(), 1);
    EXPECT_TRUE(flags[0]);
    StdOrderedMap<Int, Int> items;
    items.offsetSet(10, 2);
    items.offsetSet(20, 3);
    auto fail = [](Int value) {
        if (value == 3) {
            php::throwError("stop");
        }
        return value + 1;
    };
    try_call([&] { stdTransformInPlace<Int>(items, fail); }, "stop");
    try_call([&] { stdRemoveIf<Int>(items, fail); }, "stop");
    ASSERT_EQ(items.size(), 2);
    EXPECT_EQ(items[10], 2);
    EXPECT_EQ(stdRemoveIf<Int>(items, [](Int n) { return n == 2; }), 1);
    EXPECT_EQ(stdSum<Int>(items), 3);
    auto guard = items.iterationGuard();
    try_call([&] { stdTransformInPlace<Int>(items, fail); }, "structurally modify");
}

TEST(std_container_box, native_shared_bindings) {
    using Vector = StdVector<Int>;
    NativeContainerSlot<Vector, false, true> slot, alias;
    slot.emplace();
    slot.value().push_back(5);
    alias.share(slot, "slot");
    slot.reuseEmptyVector();
    EXPECT_EQ(alias.value()[0], 5);
    EXPECT_EQ(slot.value().size(), 0);
    slot.reset();
    try_call([&] { alias.share(slot, "slot"); }, "Uninitialized Std container $slot");
    EXPECT_EQ(alias.value()[0], 5);
    Vector input{7};
    slot.borrow(input);
    alias.share(slot, "slot");
    alias.value()[0] = 9;
    Vector result;
    alias.returnInto(result, "alias");
    EXPECT_EQ(result[0], 9);
    ASSERT_EQ(input.size(), 1);
    EXPECT_EQ(input[0], 9);
}
