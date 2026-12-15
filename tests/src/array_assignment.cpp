#include "phpx_test.h"

using namespace php;

namespace {

Array arrayWithThrowingDestructor() {
    return Array(eval(R"PHP(
        return [new class {
            public function __destruct() { throw new RuntimeException('old array element'); }
        }];
    )PHP"));
}

template <typename Assign>
void checkAssignmentAfterDestructorException(Assign assign, const Variant &key) {
    auto check = [&](Array &target) {
        bool caught = false;
        try {
            assign(target);
        } catch (zend_object *) {
            caught = true;
        }
        EXPECT_TRUE(caught);
        ASSERT_NE(EG(exception), nullptr);
        auto exception = catchException();
        EXPECT_EQ(exception.call("getMessage").toStdString(), "old array element");
        ASSERT_TRUE(target.isArray());
        EXPECT_EQ(target.count(), 1U);
        EXPECT_EQ(target.get(key).toInt(), 42);
    };

    {
        SCOPED_TRACE("owned array");
        auto target = arrayWithThrowingDestructor();
        check(target);
    }
    {
        SCOPED_TRACE("indirect array");
        auto owner = arrayWithThrowingDestructor();
        Array target(owner.ptr(), Ctor::Indirect);
        check(target);
        EXPECT_TRUE(target.isIndirect());
        ASSERT_TRUE(owner.isArray());
        EXPECT_EQ(owner.get(key).toInt(), 42);
    }
    {
        SCOPED_TRACE("typed property reference");
        Variant object = eval(R"PHP(
            return new class {
                public array $items;
                public function __construct() {
                    $this->items = [new class {
                        public function __destruct() { throw new RuntimeException('old array element'); }
                    }];
                }
            };
        )PHP");
        ForeachIterator properties(object, true);
        ASSERT_TRUE(properties.next());
        Variant reference;
        properties.assignValueRef(reference);
        Array target(reference.const_ptr(), Ctor::CopyRef);
        check(target);
        EXPECT_TRUE(target.isReference());
        auto items = object.getProperty("items");
        ASSERT_TRUE(items.isArray());
        EXPECT_EQ(items.offsetGet(key).toInt(), 42);
    }
}

}  // namespace

TEST(array_assignment, array_list_survives_destructor_exception) {
    checkAssignmentAfterDestructorException([](Array &target) { target = ArrayList{42}; }, 0);
}

TEST(array_assignment, string_key_map_survives_destructor_exception) {
    String key("new");
    checkAssignmentAfterDestructorException([&](Array &target) { target = StrKeyMap{{key.str(), 42}}; }, key);
}

TEST(array_assignment, std_string_key_map_survives_destructor_exception) {
    checkAssignmentAfterDestructorException([](Array &target) { target = StdStrKeyMap{{"new", 42}}; }, "new");
}

TEST(array_assignment, int_key_map_survives_destructor_exception) {
    checkAssignmentAfterDestructorException([](Array &target) { target = IntKeyMap{{7, 42}}; }, 7);
}

TEST(array_assignment, std_array_survives_destructor_exception) {
    const StdArray<Int, 1> values{42};
    checkAssignmentAfterDestructorException([&](Array &target) { target = values; }, 0);
}

TEST(array_assignment, std_vector_survives_destructor_exception) {
    const StdVector<Int> values{42};
    checkAssignmentAfterDestructorException([&](Array &target) { target = values; }, 0);
}

TEST(array_assignment, std_ordered_map_survives_destructor_exception) {
    StdOrderedMap<String, Int> values;
    values.offsetSet("new", 42);
    checkAssignmentAfterDestructorException([&](Array &target) { target = values; }, "new");
}

TEST(array_assignment, std_map_survives_destructor_exception) {
    StdMap<Int, Int> values;
    values.offsetSet(7, 42);
    checkAssignmentAfterDestructorException([&](Array &target) { target = values; }, 7);
}

TEST(array_assignment, const_tuple_survives_destructor_exception) {
    const std::tuple<Int> values{42};
    checkAssignmentAfterDestructorException([&](Array &target) { target = values; }, 0);
}

TEST(array_assignment, moved_tuple_survives_destructor_exception) {
    checkAssignmentAfterDestructorException([](Array &target) { target = std::tuple<Int>{42}; }, 0);
}

TEST(array_assignment, empty_containers_replace_previous_array) {
    auto check = [](auto &&source) {
        Array target{1};
        target = std::forward<decltype(source)>(source);
        ASSERT_TRUE(target.isArray());
        EXPECT_TRUE(target.empty());
    };
    check(StdArray<Int, 0>{});
    check(StdVector<Int>{});
    check(StdOrderedMap<String, Int>{});
    check(StdMap<Int, Int>{});
    const std::tuple<> values;
    check(values);
    check(std::tuple<>{});
}

TEST(array_assignment, variant_lvalue_owns_the_array_before_releasing_the_destination) {
    const Variant source = eval("return [42];");
    checkAssignmentAfterDestructorException([&](Array &target) { target = source; }, 0);
    Array target;
    target = source;
    target.set(0, 13);
    EXPECT_EQ(source.offsetGet(0).toInt(), 42);
    EXPECT_EQ(target.get(0).toInt(), 13);

    Variant empty(nullptr);
    target = empty;
    EXPECT_TRUE(target.empty());

    Variant owned = eval("return [9];");
    target = std::move(owned);
    EXPECT_TRUE(owned.isUndef());
    EXPECT_EQ(target.get(0).toInt(), 9);
}
