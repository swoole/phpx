#include "phpx_test.h"
#include "typephp_native_static.h"

#include <stdexcept>

extern "C" {
#include "wren_gc.h"
}

namespace {
struct NativeGcCounters {
    int finalized = 0;
    int destroyed = 0;
    int phpCalls = 0;
};

struct NativeGcNode {
    NativeGcNode *child = nullptr;
    NativeGcNode **resurrectionRoot = nullptr;
    NativeGcCounters *counters = nullptr;
};

void traceNativeNode(void *object, php::NativeMarker &marker) {
    marker.mark(static_cast<NativeGcNode *>(object)->child);
}

void finalizeNativeNode(void *object) {
    static_cast<NativeGcNode *>(object)->counters->finalized++;
}

void destroyNativeNode(void *object) noexcept {
    auto *node = static_cast<NativeGcNode *>(object);
    node->counters->destroyed++;
    node->~NativeGcNode();
}

const php::NativeTypeDescriptor nativeNodeType = {
    "NativeGcNode",
    sizeof(NativeGcNode),
    alignof(NativeGcNode),
    traceNativeNode,
    finalizeNativeNode,
    nullptr,
    destroyNativeNode,
};

const php::NativeTypeDescriptor stackNativeNodeType = {
    "StackNativeGcNode",
    sizeof(NativeGcNode),
    alignof(NativeGcNode),
    traceNativeNode,
    nullptr,
    nullptr,
    destroyNativeNode,
};

NativeGcNode *shutdownResurrectionRoot = nullptr;

void finalizeAndResurrectAtShutdown(void *object) {
    auto *node = static_cast<NativeGcNode *>(object);
    node->counters->finalized++;
    shutdownResurrectionRoot = node;
}

const php::NativeTypeDescriptor shutdownResurrectionType = {
    "ShutdownResurrectionNode",
    sizeof(NativeGcNode),
    alignof(NativeGcNode),
    traceNativeNode,
    finalizeAndResurrectAtShutdown,
    nullptr,
    destroyNativeNode,
};

void finalizeAndResurrect(void *object) {
    auto *node = static_cast<NativeGcNode *>(object);
    node->counters->finalized++;
    *node->resurrectionRoot = node;
}

const php::NativeTypeDescriptor resurrectionType = {
    "ResurrectionNode",
    sizeof(NativeGcNode),
    alignof(NativeGcNode),
    traceNativeNode,
    finalizeAndResurrect,
    nullptr,
    destroyNativeNode,
};

void finalizeAndThrow(void *object) {
    static_cast<NativeGcNode *>(object)->counters->finalized++;
    throw std::runtime_error("native finalizer failure");
}

const php::NativeTypeDescriptor throwingFinalizerType = {
    "ThrowingFinalizerNode",
    sizeof(NativeGcNode),
    alignof(NativeGcNode),
    traceNativeNode,
    finalizeAndThrow,
    nullptr,
    destroyNativeNode,
};

void finalizeAndThrowZend(void *object) {
    static_cast<NativeGcNode *>(object)->counters->finalized++;
    php::throwError("native Zend finalizer failure");
}

const php::NativeTypeDescriptor throwingZendFinalizerType = {
    "ThrowingZendFinalizerNode",
    sizeof(NativeGcNode),
    alignof(NativeGcNode),
    traceNativeNode,
    finalizeAndThrowZend,
    nullptr,
    destroyNativeNode,
};

void finalizeAndCallPhp(void *object) {
    auto *counters = static_cast<NativeGcNode *>(object)->counters;
    counters->finalized++;
    if (php::call("strlen", {"cleanup"}).toInt() == 7) {
        counters->phpCalls++;
    }
}

const php::NativeTypeDescriptor phpCallingFinalizerType = {
    "PhpCallingFinalizerNode",
    sizeof(NativeGcNode),
    alignof(NativeGcNode),
    traceNativeNode,
    finalizeAndCallPhp,
    nullptr,
    destroyNativeNode,
};

void setPendingException(const php::Object &exception) {
    zval value;
    ZVAL_OBJ_COPY(&value, exception.object());
    zend_throw_exception_object(&value);
}
}  // namespace

TEST(wren_gc, uses_stable_native_heap_defaults) {
    WrenGcConfig config;
    wren_gc_config_init(&config);

    EXPECT_EQ(16u * 1024u * 1024u, config.initial_heap_size);
    EXPECT_EQ(1024u * 1024u, config.minimum_heap_size);
    EXPECT_EQ(50u, config.heap_growth_percent);

    WrenGcHeap *heap = wren_gc_heap_new(&config);
    ASSERT_NE(nullptr, heap);
    EXPECT_EQ(config.initial_heap_size, wren_gc_stats(heap).next_collection);
    wren_gc_heap_free(heap);
}

TEST(wren_gc, startup_probe_distinguishes_short_lived_allocations_from_live_graphs) {
    for (bool keep : {false, true}) {
        WrenGcConfig config;
        wren_gc_config_init(&config);
        config.probe_initial_heap = true;
        const size_t slot = wren_gc_header_size() + sizeof(void *);
        config.minimum_heap_size = slot * 32;
        config.initial_heap_size = slot * 512;
        config.object_size = [](const void *) -> size_t { return sizeof(void *); };
        config.destroy = [](void *) {};
        void *root = nullptr;
        config.roots_context = &root;
        config.mark_roots = [](WrenGcVisitFn visit, void *context, void *roots) {
            visit(*static_cast<void **>(roots), context);
        };
        config.trace = [](void *p, WrenGcVisitFn visit, void *context) {
            visit(*static_cast<void **>(p), context);
        };
        WrenGcHeap *heap = wren_gc_heap_new(&config);
        ASSERT_NE(heap, nullptr);
        EXPECT_EQ(wren_gc_stats(heap).next_collection, config.minimum_heap_size);
        size_t allocations = 0;
        while (wren_gc_stats(heap).collection_count == 0) {
            ASSERT_LT(allocations++, 64u);
            auto *object = static_cast<void **>(wren_gc_allocate(heap, alignof(void *), nullptr));
            ASSERT_NE(object, nullptr);
            *object = root;
            if (keep) {
                root = object;
            }
        }
        auto stats = wren_gc_stats(heap);
        EXPECT_EQ(stats.collection_count, 1u);
        EXPECT_EQ(stats.object_count, keep ? allocations : 1u);
        EXPECT_EQ(stats.next_collection, keep ? config.initial_heap_size : config.minimum_heap_size);
        root = nullptr;
        wren_gc_collect(heap);
        EXPECT_EQ(wren_gc_stats(heap).next_collection, config.minimum_heap_size);
        EXPECT_EQ(wren_gc_stats(heap).object_count, 0u);
        wren_gc_heap_free(heap);
    }
}

namespace {
struct ScalarPoint {
    int x;
    int y = 7;
    explicit ScalarPoint(int value) noexcept : x(value) {}
};

struct GuardedPoint {
    explicit GuardedPoint(int) noexcept {
        try {
            throw std::runtime_error("constructor failed");
        } catch (...) {
            php::nativeConstructorFailed();
        }
    }
};
}  // namespace

template <>
struct php::NativeScalarObject<ScalarPoint> : std::true_type {};

TEST(native_gc, scalar_constructor_preserves_defaults_and_heap_lifetime) {
    static_assert(php::detail::directNativeConstruction<ScalarPoint, int>);
    static const php::NativeTypeDescriptor type = {
        "ScalarPoint", sizeof(ScalarPoint), alignof(ScalarPoint), nullptr, nullptr, nullptr, nullptr};
    const auto count = php::nativeGcStats().objectCount;
    php::NativeStackSlot<ScalarPoint> slot(type);
    auto *local = slot.constructObject(23);
    EXPECT_EQ(count, php::nativeGcStats().objectCount);
    auto *object = php::nativeConstructObject<ScalarPoint>(type, 42);
    EXPECT_EQ(count + 1, php::nativeGcStats().objectCount);
    EXPECT_EQ(42, object->x);
    EXPECT_EQ(7, object->y);
    php::nativeGcCollect();
    EXPECT_EQ(count, php::nativeGcStats().objectCount);
    EXPECT_EQ(23, local->x);
    EXPECT_EQ(7, local->y);
}

TEST(native_gc, noexcept_alone_does_not_bypass_the_constructor_guard) {
    static_assert(!php::detail::directNativeConstruction<GuardedPoint, int>);
    static const php::NativeTypeDescriptor type = {
        "GuardedPoint", sizeof(GuardedPoint), alignof(GuardedPoint), nullptr, nullptr, nullptr, nullptr};
    const auto count = php::nativeGcStats().objectCount;
    php::NativeConstructorGuard outer;
    php::NativeStackSlot<GuardedPoint> slot(type);
    EXPECT_THROW(slot.constructObject(0), std::runtime_error);
    EXPECT_EQ(nullptr, slot.get());
    EXPECT_THROW(php::nativeConstructObject<GuardedPoint>(type, 0), std::runtime_error);
    EXPECT_FALSE(outer.failed());
    EXPECT_EQ(count, php::nativeGcStats().objectCount);
}

TEST(native_gc, constructor_guard_preserves_the_first_exception) {
    php::NativeConstructorGuard guard;
    EXPECT_FALSE(guard.failed());
    for (const char *message : {"first constructor failure", "second constructor failure"}) {
        try {
            throw std::runtime_error(message);
        } catch (...) {
            php::nativeConstructorFailed();
        }
    }
    ASSERT_TRUE(guard.failed());
    try {
        guard.rethrow();
        FAIL() << "Expected the captured constructor exception";
    } catch (const std::runtime_error &error) {
        EXPECT_STREQ(error.what(), "first constructor failure");
    }
}

TEST(native_gc, nested_constructor_guard_restores_the_outer_guard) {
    php::NativeConstructorGuard outer;
    {
        php::NativeConstructorGuard inner;
        try {
            throw std::runtime_error("inner constructor failure");
        } catch (...) {
            php::nativeConstructorFailed();
        }
        EXPECT_TRUE(inner.failed());
        EXPECT_FALSE(outer.failed());
        EXPECT_THROW(inner.rethrow(), std::runtime_error);
    }
    try {
        throw std::logic_error("outer constructor failure");
    } catch (...) {
        php::nativeConstructorFailed();
    }
    EXPECT_TRUE(outer.failed());
    EXPECT_THROW(outer.rethrow(), std::logic_error);
}

TEST(native_gc, root_frame_traces_native_graph) {
    NativeGcCounters counters;
    NativeGcNode *root = php::nativeNew<NativeGcNode>(nativeNodeType);
    root->counters = &counters;
    root->child = php::nativeNew<NativeGcNode>(nativeNodeType);
    root->child->counters = &counters;

    php::NativeRootSlot slots[] = {&root};
    {
        php::NativeRootFrame frame(slots, 1);
        php::nativeGcCollect();
        EXPECT_EQ(2u, php::nativeGcStats().objectCount);
        EXPECT_EQ(0, counters.finalized);
    }

    root = nullptr;
    php::nativeGcCollect();
    EXPECT_EQ(0u, php::nativeGcStats().objectCount);
    EXPECT_EQ(2, counters.finalized);
    EXPECT_EQ(2, counters.destroyed);
}

TEST(native_gc, stack_slot_avoids_heap_allocation_and_traces_children) {
    NativeGcCounters counters;
    const size_t objectCountBefore = php::nativeGcStats().objectCount;

    {
        php::NativeStackSlot<NativeGcNode> slot(stackNativeNodeType);
        NativeGcNode *root = slot.construct([&](NativeGcNode &node) {
            node.counters = &counters;
            node.child = php::nativeNew<NativeGcNode>(nativeNodeType);
            node.child->counters = &counters;
        });

        EXPECT_EQ(root, slot.get());
        EXPECT_EQ(objectCountBefore + 1, php::nativeGcStats().objectCount);
        php::nativeGcCollect();
        EXPECT_EQ(objectCountBefore + 1, php::nativeGcStats().objectCount);
        EXPECT_EQ(0, counters.destroyed);
    }

    php::nativeGcCollect();
    EXPECT_EQ(objectCountBefore, php::nativeGcStats().objectCount);
    EXPECT_EQ(1, counters.finalized);
    EXPECT_EQ(1, counters.destroyed);
}

TEST(native_gc, stack_slot_releases_failed_construction_immediately) {
    NativeGcCounters counters;
    const size_t objectCountBefore = php::nativeGcStats().objectCount;
    php::NativeStackSlot<NativeGcNode> slot(stackNativeNodeType);

    EXPECT_THROW(slot.construct([&](NativeGcNode &node) {
        node.counters = &counters;
        node.child = php::nativeNew<NativeGcNode>(nativeNodeType);
        node.child->counters = &counters;
        throw std::runtime_error("stack construction failure");
    }),
                 std::runtime_error);

    EXPECT_EQ(nullptr, slot.get());
    EXPECT_EQ(objectCountBefore + 1, php::nativeGcStats().objectCount);
    php::nativeGcCollect();
    EXPECT_EQ(objectCountBefore, php::nativeGcStats().objectCount);
    EXPECT_EQ(1, counters.finalized);
    EXPECT_EQ(1, counters.destroyed);
}

TEST(native_gc, root_frames_survive_non_lifo_fiber_lifetimes) {
    NativeGcCounters counters;
    NativeGcNode *first = php::nativeNew<NativeGcNode>(nativeNodeType);
    NativeGcNode *second = php::nativeNew<NativeGcNode>(nativeNodeType);
    first->counters = &counters;
    second->counters = &counters;
    php::NativeRootSlot firstSlots[] = {&first};
    php::NativeRootSlot secondSlots[] = {&second};

    // A Fiber can suspend the older C++ stack, create a newer root frame on
    // another stack, then resume and destroy the older frame first.
    auto *older = new php::NativeRootFrame(firstSlots, 1);
    auto *newer = new php::NativeRootFrame(secondSlots, 1);
    delete older;
    first = nullptr;

    php::nativeGcCollect();
    EXPECT_EQ(1u, php::nativeGcStats().objectCount);
    EXPECT_EQ(1, counters.finalized);

    delete newer;
    second = nullptr;
    php::nativeGcCollect();
    EXPECT_EQ(0u, php::nativeGcStats().objectCount);
    EXPECT_EQ(2, counters.finalized);
    EXPECT_EQ(2, counters.destroyed);
}

TEST(native_gc, request_root_keeps_global_slot_alive) {
    static NativeGcNode *requestRoot = nullptr;
    NativeGcCounters counters;
    requestRoot = php::nativeNew<NativeGcNode>(nativeNodeType);
    requestRoot->counters = &counters;
    php::nativeGcRegisterRequestRoot(&requestRoot);

    php::nativeGcCollect();
    EXPECT_EQ(1u, php::nativeGcStats().objectCount);
    EXPECT_EQ(0, counters.finalized);

    requestRoot = nullptr;
    php::nativeGcCollect();
    EXPECT_EQ(0u, php::nativeGcStats().objectCount);
    EXPECT_EQ(1, counters.finalized);
    EXPECT_EQ(1, counters.destroyed);
}

TEST(native_gc, static_containers_reuse_storage_but_not_request_contents) {
    using Node = NativeGcNode *;
    php::NativeStaticContainer<php::StdMap<php::Str, Node>> map;
    php::NativeStaticContainer<php::StdVector<Node>> vector;
    php::NativeStaticContainer<php::StdOrderedMap<php::Int, Node>> ordered;
    php::NativeStaticContainer<php::StdArray<php::StdArray<Node, 3>, 2>> grid;
    NativeGcCounters counters;
    Node *buffer = nullptr;
    for (int request = 0; request < 2; ++request) {
        map.requestInit();
        vector.requestInit();
        ordered.requestInit();
        grid.requestInit();
        EXPECT_EQ(0u, map.get().size());
        EXPECT_EQ(0u, vector.get().size());
        EXPECT_EQ(0u, ordered.get().size());
        EXPECT_EQ(nullptr, grid.get()[1][2]);
        auto makeNode = [&]() {
            auto *node = php::nativeNew<NativeGcNode>(nativeNodeType);
            node->counters = &counters;
            return node;
        };
        map.get().offsetSet(php::Str("key"), makeNode());
        vector.get().push_back(makeNode());
        ordered.get().offsetSet(7, makeNode());
        grid.get()[1][2] = makeNode();
        if (request == 0) {
            buffer = &vector.get().offsetGet(0);
        } else {
            EXPECT_EQ(buffer, &vector.get().offsetGet(0));
        }
        php::nativeGcCollect();
        EXPECT_EQ(4 * request, counters.destroyed);
        php::request_shutdown();
        EXPECT_EQ(4 * (request + 1), counters.destroyed);
        // Another module can shut the heap down before this module cleans up.
        try_call([&]() { map.get(); }, "outside an active request");
        map.requestShutdown();
        vector.requestShutdown();
        ordered.requestShutdown();
        grid.requestShutdown();
        php::request_init();
    }
}

TEST(native_gc, container_root_frames_follow_sequence_and_map_elements) {
    NativeGcCounters counters;
    php::StdVector<NativeGcNode *> sequence;
    php::StdMap<php::Int, NativeGcNode *> map;

    auto *first = php::nativeNew<NativeGcNode>(nativeNodeType);
    first->counters = &counters;
    auto *second = php::nativeNew<NativeGcNode>(nativeNodeType);
    second->counters = &counters;
    sequence.push_back(first);
    map.offsetSet(1, second);
    first = nullptr;
    second = nullptr;

    {
        php::NativeContainerRootFrame sequenceRoots(sequence);
        php::NativeContainerRootFrame mapRoots(map);
        php::nativeGcCollect();
        EXPECT_EQ(2u, php::nativeGcStats().objectCount);
        EXPECT_EQ(0, counters.finalized);

        // Root enumeration follows the container's current storage rather
        // than retaining addresses invalidated by mutation or reallocation.
        sequence.offsetUnset(0);
        map.offsetUnset(1);
        php::nativeGcCollect();
        EXPECT_EQ(0u, php::nativeGcStats().objectCount);
    }
    EXPECT_EQ(2, counters.finalized);
    EXPECT_EQ(2, counters.destroyed);
}

TEST(native_gc, container_root_frames_survive_non_lifo_fiber_lifetimes) {
    NativeGcCounters counters;
    php::StdVector<NativeGcNode *> olderContainer;
    php::StdVector<NativeGcNode *> newerContainer;
    auto *olderValue = php::nativeNew<NativeGcNode>(nativeNodeType);
    auto *newerValue = php::nativeNew<NativeGcNode>(nativeNodeType);
    olderValue->counters = &counters;
    newerValue->counters = &counters;
    olderContainer.push_back(olderValue);
    newerContainer.push_back(newerValue);
    olderValue = nullptr;
    newerValue = nullptr;

    auto *older = new php::NativeContainerRootFrame(olderContainer);
    auto *newer = new php::NativeContainerRootFrame(newerContainer);
    delete older;
    olderContainer.offsetUnset(0);

    php::nativeGcCollect();
    EXPECT_EQ(1u, php::nativeGcStats().objectCount);
    EXPECT_EQ(1, counters.finalized);

    delete newer;
    newerContainer.offsetUnset(0);
    php::nativeGcCollect();
    EXPECT_EQ(0u, php::nativeGcStats().objectCount);
    EXPECT_EQ(2, counters.finalized);
    EXPECT_EQ(2, counters.destroyed);
}

TEST(native_gc, shutdown_clears_roots_written_by_finalizers) {
    NativeGcCounters counters;
    shutdownResurrectionRoot = php::nativeNew<NativeGcNode>(shutdownResurrectionType);
    shutdownResurrectionRoot->counters = &counters;
    php::nativeGcRegisterRequestRoot(&shutdownResurrectionRoot);

    php::request_shutdown();

    EXPECT_EQ(nullptr, shutdownResurrectionRoot);
    EXPECT_EQ(1, counters.finalized);
    EXPECT_EQ(1, counters.destroyed);

    // The test runner owns the surrounding request and expects subsequent
    // tests, plus its final shutdown, to see an active PHPX request.
    php::request_init();
}

TEST(native_gc, shutdown_detaches_frames_owned_by_suspended_fibers) {
    NativeGcCounters counters;
    NativeGcNode *value = php::nativeNew<NativeGcNode>(nativeNodeType);
    value->counters = &counters;
    php::NativeRootSlot slots[] = {&value};
    auto *suspendedFrame = new php::NativeRootFrame(slots, 1);

    php::nativeGcRequestShutdown();
    EXPECT_EQ(1, counters.finalized);
    EXPECT_EQ(1, counters.destroyed);

    // Simulate destruction of the suspended Fiber stack after RSHUTDOWN and
    // prove that the stale frame cannot reattach itself to the next request.
    php::nativeGcRequestInit();
    delete suspendedFrame;

    NativeGcNode *nextRequestValue = php::nativeNew<NativeGcNode>(nativeNodeType);
    nextRequestValue->counters = &counters;
    php::nativeGcCollect();
    EXPECT_EQ(0u, php::nativeGcStats().objectCount);
    EXPECT_EQ(2, counters.finalized);
    EXPECT_EQ(2, counters.destroyed);
}

TEST(native_gc, finalizer_can_resurrect_into_request_root_once) {
    static NativeGcNode *requestRoot = nullptr;
    NativeGcCounters counters;
    requestRoot = php::nativeNew<NativeGcNode>(resurrectionType);
    requestRoot->counters = &counters;
    requestRoot->resurrectionRoot = &requestRoot;
    php::nativeGcRegisterRequestRoot(&requestRoot);

    requestRoot = nullptr;
    php::nativeGcCollect();
    ASSERT_NE(nullptr, requestRoot);
    EXPECT_EQ(1, counters.finalized);
    EXPECT_EQ(0, counters.destroyed);

    requestRoot = nullptr;
    php::nativeGcCollect();
    EXPECT_EQ(1, counters.finalized);
    EXPECT_EQ(1, counters.destroyed);
}

TEST(native_gc, finalizer_exception_is_rethrown_after_object_is_destroyed) {
    NativeGcCounters counters;
    NativeGcNode *node = php::nativeNew<NativeGcNode>(throwingFinalizerType);
    node->counters = &counters;

    EXPECT_THROW(php::nativeGcCollect(), std::runtime_error);
    EXPECT_EQ(1, counters.finalized);
    EXPECT_EQ(1, counters.destroyed);
    EXPECT_EQ(0u, php::nativeGcStats().objectCount);

    // The remembered exception must be consumed exactly once.
    EXPECT_NO_THROW(php::nativeGcCollect());
}

TEST(native_gc, zend_finalizer_exception_is_rethrown_after_object_is_destroyed) {
    NativeGcCounters counters;
    NativeGcNode *node = php::nativeNew<NativeGcNode>(throwingZendFinalizerType);
    node->counters = &counters;

    try {
        php::nativeGcCollect();
        FAIL() << "Expected the Zend finalizer exception";
    } catch (zend_object *) {
        php::Object exception = php::catchException();
        EXPECT_EQ("native Zend finalizer failure", exception.call("getMessage").toStdString());
    }
    EXPECT_EQ(1, counters.finalized);
    EXPECT_EQ(1, counters.destroyed);
    EXPECT_EQ(0u, php::nativeGcStats().objectCount);
}

TEST(native_gc, require_object_rejects_null_and_accepts_live_pointer) {
    NativeGcCounters counters;
    NativeGcNode *node = php::nativeNew<NativeGcNode>(nativeNodeType);
    node->counters = &counters;

    EXPECT_EQ(node, php::nativeGcRequireObject(node, "NativeGcNode"));
    try_call([]() { php::nativeGcRequireObject(nullptr, "NativeGcNode"); },
             "Call on null native object of type NativeGcNode");

    php::nativeGcCollect();
    EXPECT_EQ(1, counters.destroyed);
}

TEST(native_gc, failed_construction_abandons_unpublished_storage) {
    NativeGcCounters counters;
    const size_t before = php::nativeGcStats().objectCount;

    EXPECT_THROW(php::nativeConstruct<NativeGcNode>(nativeNodeType,
                                                    [&](NativeGcNode &node) {
                                                        node.counters = &counters;
                                                        throw std::runtime_error("constructor failure");
                                                    }),
                 std::runtime_error);

    EXPECT_EQ(before, php::nativeGcStats().objectCount);
    EXPECT_EQ(0, counters.finalized);
    EXPECT_EQ(0, counters.destroyed);
}

TEST(native_gc, failed_published_construction_survives_without_finalizer) {
    static NativeGcNode *published = nullptr;
    NativeGcCounters counters;
    php::nativeGcRegisterRequestRoot(&published);

    EXPECT_THROW(php::nativeConstruct<NativeGcNode>(nativeNodeType,
                                                    [&](NativeGcNode &node) {
                                                        node.counters = &counters;
                                                        published = &node;
                                                        throw std::runtime_error("published constructor failure");
                                                    }),
                 std::runtime_error);

    ASSERT_NE(nullptr, published);
    php::nativeGcCollect();
    EXPECT_EQ(0, counters.finalized);
    EXPECT_EQ(0, counters.destroyed);

    published = nullptr;
    php::nativeGcCollect();
    EXPECT_EQ(0, counters.finalized);
    EXPECT_EQ(1, counters.destroyed);
}

TEST(native_gc, copied_destructor_state_starts_unfinalized) {
    php::NativeDestructorState source;
    EXPECT_TRUE(source.beginFinalize());
    EXPECT_FALSE(source.beginFinalize());

    php::NativeDestructorState copy(source);
    EXPECT_TRUE(copy.beginFinalize());
    EXPECT_FALSE(copy.beginFinalize());
}

TEST(native_gc, finalizer_chain_runs_all_callbacks_and_preserves_first_cpp_exception) {
    php::NativeFinalizerChain chain;
    int callbacks = 0;

    chain.run([&] {
        callbacks++;
        throw std::runtime_error("first finalizer");
    });
    chain.run([&] { callbacks++; });

    EXPECT_EQ(2, callbacks);
    try {
        chain.rethrow();
        FAIL() << "Expected the first finalizer exception";
    } catch (const std::runtime_error &exception) {
        EXPECT_STREQ("first finalizer", exception.what());
    }
}

TEST(native_gc, finalizer_chain_clears_zend_state_between_callbacks) {
    php::NativeFinalizerChain chain;
    int callbacks = 0;

    chain.run([&] {
        callbacks++;
        php::throwError("first Zend finalizer");
    });
    EXPECT_EQ(nullptr, EG(exception));
    chain.run([&] { callbacks++; });

    EXPECT_EQ(2, callbacks);
    try {
        chain.rethrow();
        FAIL() << "Expected the preserved Zend exception";
    } catch (zend_object *) {
        php::Object exception = php::catchException();
        EXPECT_EQ("first Zend finalizer", exception.call("getMessage").toStdString());
    }
    EXPECT_EQ(nullptr, EG(exception));
}

TEST(native_gc, collection_preserves_an_existing_exception_and_runs_php_callbacks) {
    NativeGcCounters counters;
    auto *node = php::nativeNew<NativeGcNode>(phpCallingFinalizerType);
    node->counters = &counters;
    php::Object original = php::newObject("RuntimeException", {"outer"});
    setPendingException(original);
    auto *frame = EG(current_execute_data);
    const bool user_frame = ZEND_USER_CODE(frame->func->type);
    const auto *opline = user_frame ? frame->opline : nullptr;
    const auto *before = EG(opline_before_exception);
    zend_object *unexpected = nullptr;
    try {
        php::nativeGcCollect();
    } catch (zend_object *exception) {
        unexpected = exception;
    }
    EXPECT_EQ(unexpected, nullptr);
    EXPECT_EQ(EG(exception), original.object());
    if (user_frame) {
        EXPECT_EQ(frame->opline, opline);
    }
    EXPECT_EQ(EG(opline_before_exception), before);
    php::catchException();
    EXPECT_EQ(counters.phpCalls, 1);
    EXPECT_EQ(counters.finalized, 1);
    EXPECT_EQ(counters.destroyed, 1);
}

TEST(native_gc, collection_chains_a_finalizer_exception_to_the_outer_exception) {
    NativeGcCounters counters;
    auto *node = php::nativeNew<NativeGcNode>(throwingZendFinalizerType);
    node->counters = &counters;
    php::Object original = php::newObject("RuntimeException", {"outer"});
    setPendingException(original);
    php::Object caught;
    try {
        php::nativeGcCollect();
    } catch (zend_object *) {
        caught = php::catchException();
    }
    ASSERT_TRUE(caught.isObject());
    EXPECT_EQ(caught.call("getMessage").toStdString(), "native Zend finalizer failure");
    EXPECT_EQ(caught.call("getPrevious").object(), original.object());
    EXPECT_EQ(counters.finalized, 1);
    EXPECT_EQ(counters.destroyed, 1);
    EXPECT_NO_THROW(php::nativeGcCollect());
}

TEST(native_gc, collection_from_php_finally_keeps_the_php_exception_chain) {
    NativeGcCounters counters;
    auto *node = php::nativeNew<NativeGcNode>(throwingZendFinalizerType);
    node->counters = &counters;
    auto collect = php::newClosure([](INTERNAL_FUNCTION_PARAMETERS, php::Object &, php::Args &) -> php::Variant {
        php::nativeGcCollect();
        return {};
    });
    php::Variant wrapper = php::eval(R"(
        return static function ($collect) {
            try {
                try { throw new RuntimeException('outer'); }
                finally { $collect(); }
            } catch (Throwable $exception) {
                return [$exception->getMessage(), $exception->getPrevious()?->getMessage()];
            }
        };
    )");
    php::Array result = php::call(wrapper, {collect});
    EXPECT_EQ(result.get(0).toStdString(), "native Zend finalizer failure");
    EXPECT_EQ(result.get(1).toStdString(), "outer");
    EXPECT_EQ(counters.finalized, 1);
    EXPECT_EQ(counters.destroyed, 1);
    EXPECT_EQ(php::call("strlen", {"after exception"}).toInt(), 15);
}

#ifndef PHP_NANO
TEST(native_gc, finalizer_chain_preserves_outer_state_and_the_first_exception) {
    php::NativeFinalizerChain chain;
    php::Object original = php::newObject("RuntimeException", {"outer"});
    php::Object first = php::newObject("RuntimeException", {"first"});
    php::Object second = php::newObject("RuntimeException", {"second"});
    php::Object saved = php::newObject("RuntimeException", {"saved"});
    setPendingException(original);
    GC_ADDREF(saved.object());
    EG(prev_exception) = saved.object();
    auto *frame = EG(current_execute_data);
    const bool user_frame = ZEND_USER_CODE(frame->func->type);
    const auto *opline = user_frame ? frame->opline : nullptr;
    const auto *before = EG(opline_before_exception);
    int callbacks = 0;
    chain.run([&]() {
        EXPECT_EQ(EG(exception), nullptr);
        EXPECT_EQ(EG(prev_exception), nullptr);
        EXPECT_EQ(php::call("strlen", {"cleanup"}).toInt(), 7);
        callbacks++;
        php::throwException(first);
    });
    EXPECT_EQ(EG(exception), original.object());
    EXPECT_EQ(EG(prev_exception), saved.object());
    if (user_frame) {
        EXPECT_EQ(frame->opline, opline);
    }
    EXPECT_EQ(EG(opline_before_exception), before);
    chain.run([&]() {
        callbacks++;
        php::throwException(second);
    });
    php::Object caught;
    try {
        chain.rethrow();
    } catch (zend_object *) {
        EXPECT_EQ(EG(prev_exception), saved.object());
        caught = php::catchException();
    }
    EXPECT_EQ(callbacks, 2);
    ASSERT_TRUE(caught.isObject());
    EXPECT_EQ(caught.object(), first.object());
    EXPECT_EQ(caught.call("getPrevious").object(), original.object());
    EXPECT_EQ(saved.getRefCount(), 1);
    EXPECT_EQ(second.getRefCount(), 1);
}

TEST(native_gc, shutdown_discards_its_errors_and_preserves_the_callers_exception) {
    NativeGcCounters counters;
    auto *node = php::nativeNew<NativeGcNode>(throwingZendFinalizerType);
    node->counters = &counters;
    php::Object original = php::newObject("RuntimeException", {"outer"});
    php::Object saved = php::newObject("RuntimeException", {"saved"});
    setPendingException(original);
    GC_ADDREF(saved.object());
    EG(prev_exception) = saved.object();
    php::request_shutdown();
    EXPECT_EQ(EG(exception), original.object());
    EXPECT_EQ(EG(prev_exception), saved.object());
    php::request_init();
    EXPECT_EQ(EG(exception), original.object());
    EXPECT_EQ(EG(prev_exception), saved.object());
    php::catchException();
    EXPECT_EQ(counters.finalized, 1);
    EXPECT_EQ(counters.destroyed, 1);
    EXPECT_EQ(saved.getRefCount(), 1);
}
#endif

TEST(native_gc, finalizer_chain_restores_outer_state_before_a_bailout) {
    const auto result = run_in_child_capture_stdout([]() {
        php::Object original = php::newObject("RuntimeException", {"outer"});
        setPendingException(original);
        auto *frame = EG(current_execute_data);
        const bool user_frame = ZEND_USER_CODE(frame->func->type);
        const auto *opline = user_frame ? frame->opline : nullptr;
        const auto *before = EG(opline_before_exception);
        bool bailed_out = false;
        zend_try {
            php::NativeFinalizerChain chain;
            chain.run([]() { zend_bailout(); });
        }
        zend_catch {
            bailed_out = true;
        }
        zend_end_try();
        const bool restored = EG(exception) == original.object() && (!user_frame || frame->opline == opline) &&
                              EG(opline_before_exception) == before;
        php::catchException();
        return bailed_out && restored ? 0 : 1;
    });
    EXPECT_TRUE(result.exited);
    EXPECT_EQ(result.exit_code, 0) << result.output;
}

TEST(native_gc, finalizer_chain_rethrow_does_not_repeat_the_throw_hook) {
    php::NativeFinalizerChain chain;
    php::Object exception = php::newObject("RuntimeException", {"finalizer"});
    static int hook_calls = 0;
    hook_calls = 0;
    auto *previous_hook = zend_throw_exception_hook;
    zend_throw_exception_hook = [](zend_object *) { hook_calls++; };
    chain.run([&]() { php::throwException(exception); });
    php::Object caught;
    try {
        chain.rethrow();
    } catch (zend_object *) {
        caught = php::catchException();
    }
    zend_throw_exception_hook = previous_hook;
    EXPECT_EQ(hook_calls, 1);
    ASSERT_TRUE(caught.isObject());
    EXPECT_EQ(caught.object(), exception.object());
}

TEST(native_gc, finalizer_rethrow_preserves_a_pending_unwind_exit) {
    php::NativeFinalizerChain chain;
    php::Object exception = php::newObject("RuntimeException", {"finalizer"});
    auto *exit = zend_create_unwind_exit();
    EG(exception) = exit;
    chain.run([&]() { php::throwException(exception); });
    zend_object *caught = nullptr;
    try {
        chain.rethrow();
    } catch (zend_object *value) {
        caught = value;
    }
    EXPECT_EQ(caught, exit);
    EXPECT_EQ(EG(exception), exit);
    php::catchException();
    EXPECT_EQ(exception.getRefCount(), 1);
}

TEST(native_gc, finalizer_chain_restores_a_user_frames_exception_instruction) {
    php::eval("function phpx_finalizer_frame_anchor(): void {}");
    auto *function = php::getFunction("phpx_finalizer_frame_anchor");
    php::Object original = php::newObject("RuntimeException", {"outer"});
    php::Object replacement = php::newObject("RuntimeException", {"finalizer"});
    setPendingException(original);
    auto *caller = EG(current_execute_data);
    const auto *caller_before = EG(opline_before_exception);
    zend_execute_data frame{};
    frame.func = function;
    frame.prev_execute_data = caller;
    frame.opline = EG(exception_op);
    EG(current_execute_data) = &frame;
    EG(opline_before_exception) = function->op_array.opcodes;
    php::NativeFinalizerChain chain;
    chain.run([&]() {
        EXPECT_EQ(frame.opline, function->op_array.opcodes);
        EXPECT_EQ(php::call("strlen", {"cleanup"}).toInt(), 7);
        php::throwException(replacement);
    });
    EXPECT_EQ(frame.opline, EG(exception_op));
    EXPECT_EQ(EG(opline_before_exception), function->op_array.opcodes);
    EXPECT_EQ(EG(exception), original.object());
    zend_object *caught = nullptr;
    try {
        chain.rethrow();
    } catch (zend_object *exception) {
        caught = exception;
    }
    EG(current_execute_data) = caller;
    EG(opline_before_exception) = caller_before;
    php::Object exception = php::catchException();
    EXPECT_EQ(caught, replacement.object());
    ASSERT_TRUE(exception.isObject());
    EXPECT_EQ(exception.call("getPrevious").object(), original.object());
}

TEST(native_gc, finalizer_cpp_exception_does_not_replace_the_outer_php_exception) {
    php::NativeFinalizerChain chain;
    php::Object original = php::newObject("RuntimeException", {"outer"});
    setPendingException(original);
    chain.run([]() { throw std::runtime_error("native failure"); });
    EXPECT_EQ(EG(exception), original.object());
    bool caught = false;
    try {
        chain.rethrow();
    } catch (const std::runtime_error &exception) {
        caught = true;
        EXPECT_STREQ(exception.what(), "native failure");
    }
    EXPECT_TRUE(caught);
    EXPECT_EQ(EG(exception), original.object());
    php::catchException();
}
