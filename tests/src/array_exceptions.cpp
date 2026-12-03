#include "phpx_test.h"
#include "typephp_helper.h"

#include <stdexcept>

using namespace php;

namespace {

Array throwingArray(bool named = false) {
    auto values = eval(R"PHP(
        return [new class {
            public function __destruct() { throw new RuntimeException('array destructor'); }
        }];
    )PHP");
    if (named) {
        Array result;
        result.set("old", values.offsetGet(0));
        return result;
    }
    return Array(std::move(values));
}

template <typename Operation>
void expectPhpException(Operation operation, const char *message = "array destructor") {
    bool continued = false;
    bool caught = false;
    try {
        operation();
        continued = true;
    } catch (zend_object *) {
        caught = true;
    }
    // Clear even an unbridged exception so a failing test can continue safely.
    const bool pending = EG(exception) != nullptr;
    if (pending) {
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("RuntimeException"));
        EXPECT_EQ(exception.call("getMessage").toStdString(), message);
    }
    EXPECT_TRUE(pending);
    EXPECT_TRUE(caught);
    EXPECT_FALSE(continued);
}

}  // namespace

TEST(array_exceptions, set_rethrows_after_replacing_element) {
    for (bool named : {false, true}) {
        SCOPED_TRACE(named ? "string key" : "integer key");
        auto values = throwingArray(named);
        String key("old");
        expectPhpException([&]() {
            if (named) { values.set(key.str(), 42); }
            else { values.set(zend_ulong{0}, 42); }
        });
        ASSERT_TRUE(values.isArray());
        EXPECT_EQ(values.count(), 1U);
        EXPECT_EQ(values.get(named ? Variant("old") : Variant(0)).toInt(), 42);
    }
}

TEST(array_exceptions, del_rethrows_after_removing_element) {
    for (bool named : {false, true}) {
        SCOPED_TRACE(named ? "string key" : "integer key");
        auto values = throwingArray(named);
        expectPhpException([&]() {
            if (named) { (void) values.del(Variant("old")); }
            else { (void) values.del(zend_ulong{0}); }
        });
        ASSERT_TRUE(values.isArray());
        EXPECT_TRUE(values.empty());
        EXPECT_FALSE(values.del(named ? Variant("old") : Variant(0)));
    }
}

TEST(array_exceptions, clean_rethrows_after_destroying_elements) {
    auto values = throwingArray();
    expectPhpException([&]() { values.clean(); });
    ASSERT_TRUE(values.isArray());
    EXPECT_TRUE(values.empty());
    values.append(42);
    EXPECT_EQ(values.get(0).toInt(), 42);
}

TEST(array_exceptions, offset_unset_rethrows_after_removing_element) {
    for (int mode = 0; mode < 3; ++mode) {
        SCOPED_TRACE(mode);
        Variant values = throwingArray(mode == 2);
        expectPhpException([&]() {
            if (mode == 0) { values.offsetUnset(Int{0}); }
            else { values.offsetUnset(mode == 1 ? Variant(0) : Variant("old")); }
        });
        ASSERT_TRUE(values.isArray());
        EXPECT_TRUE(Array(values).empty());
    }
}

TEST(array_exceptions, offset_set_rethrows_after_replacing_element) {
    for (bool named : {false, true}) {
        Variant values = throwingArray(named);
        Variant key = named ? Variant("old") : Variant(0);
        expectPhpException([&]() { values.offsetSet(key, 42); });
        ASSERT_TRUE(values.isArray());
        EXPECT_EQ(values.offsetGet(key).toInt(), 42);
    }
}

TEST(array_exceptions, merge_rethrows_after_replacing_element) {
    auto values = throwingArray(true);
    Array source;
    source.set("old", 42);
    expectPhpException([&]() { values.merge(source); });
    ASSERT_TRUE(values.isArray());
    EXPECT_EQ(values.get("old").toInt(), 42);
    EXPECT_EQ(source.get("old").toInt(), 42);
}

TEST(array_exceptions, sort_rethrows_comparison_exception_after_zend_returns) {
    Array values{newObject("stdClass"), 0};
    eval("set_error_handler(static function () { throw new RuntimeException('sort comparison'); });");
    expectPhpException([&]() { values.sort(); }, "sort comparison");
    eval("restore_error_handler();");
    ASSERT_TRUE(values.isArray());
    EXPECT_EQ(values.count(), 2U);
}

TEST(array_exceptions, offset_unset_rethrows_after_releasing_detached_array_access) {
    for (bool string_key : {false, true}) {
        SCOPED_TRACE(string_key ? "Variant key" : "integer key");
        eval(R"PHP(
            $GLOBALS['phpx_unset_detached_key'] = null;
            $GLOBALS['phpx_unset_detached'] = new class implements ArrayAccess {
                public function offsetExists(mixed $offset): bool { return true; }
                public function offsetGet(mixed $offset): mixed { return null; }
                public function offsetSet(mixed $offset, mixed $value): void {}
                public function offsetUnset(mixed $offset): void {
                    $GLOBALS['phpx_unset_detached_key'] = $offset;
                    $GLOBALS['phpx_unset_detached'] = null;
                }
                public function __destruct() { throw new RuntimeException('array destructor'); }
            };
        )PHP");
        Variant values = global("phpx_unset_detached");
        expectPhpException([&]() {
            if (string_key) { values.offsetUnset(Variant("old")); }
            else { values.offsetUnset(Int{0}); }
        });
        EXPECT_TRUE(values.isNull());
        EXPECT_TRUE(global("phpx_unset_detached").isNull());
        EXPECT_TRUE(global("phpx_unset_detached_key") == (string_key ? Variant("old") : Variant(0)));
        eval("unset($GLOBALS['phpx_unset_detached'], $GLOBALS['phpx_unset_detached_key']);");
    }
}

TEST(array_exceptions, cleanup_guard_preserves_php_exception_during_unwind) {
    Array values{1, 2};
    bool caught = false;
    try {
        ArrayCleanupGuard guard(values);
        throwException("TypeError", "original argument error");
    } catch (zend_object *original) {
        caught = true;
        EXPECT_EQ(EG(exception), original);
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("TypeError"));
        EXPECT_EQ(exception.call("getMessage").toStdString(), "original argument error");
    }
    EXPECT_TRUE(caught);
    EXPECT_TRUE(values.empty());
}

TEST(array_exceptions, cleanup_guard_preserves_cpp_exception_during_unwind) {
    Array values{1, 2};
    try {
        ArrayCleanupGuard guard(values);
        throw std::runtime_error("original C++ error");
    } catch (const std::runtime_error &error) {
        EXPECT_STREQ(error.what(), "original C++ error");
    }
    EXPECT_EQ(EG(exception), nullptr);
    EXPECT_TRUE(values.empty());
}

TEST(array_exceptions, cleanup_guard_implicit_cleanup_propagates_new_php_exception) {
    auto values = throwingArray();
    expectPhpException([&]() { ArrayCleanupGuard guard(values); });
    EXPECT_TRUE(values.empty());
}

TEST(array_exceptions, cleanup_guard_disarms_before_explicit_cleanup_throws) {
    auto values = throwingArray();
    {
        ArrayCleanupGuard guard(values);
        expectPhpException([&]() { guard.cleanup(); });
        values.append(42);
    }
    EXPECT_EQ(values.count(), 1U);
    EXPECT_EQ(values.get(0).toInt(), 42);
}

TEST(array_exceptions, cleanup_guard_retains_destructor_exception_chaining) {
    auto values = throwingArray();
    bool caught = false;
    try {
        ArrayCleanupGuard guard(values);
        throwException("TypeError", "original argument error");
    } catch (zend_object *) {
        caught = true;
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("RuntimeException"));
        EXPECT_EQ(exception.call("getMessage").toStdString(), "array destructor");
        auto previous = exception.call("getPrevious");
        ASSERT_TRUE(previous.isObject());
        Object previous_exception(previous);
        EXPECT_TRUE(previous_exception.instanceOf("TypeError"));
        EXPECT_EQ(previous_exception.call("getMessage").toStdString(), "original argument error");
    }
    EXPECT_TRUE(caught);
    EXPECT_TRUE(values.empty());
}
