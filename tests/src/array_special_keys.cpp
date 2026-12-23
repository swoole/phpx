#include "phpx_test.h"

using namespace php;

namespace {
void expectArrayKeyTypeError(const std::function<void()> &operation) {
    bool caught = false;
    try {
        operation();
    } catch (zend_object *) {
        caught = true;
        auto error = catchException();
        EXPECT_STREQ(ZSTR_VAL(error.object()->ce->name), "TypeError");
    }
    EXPECT_TRUE(caught);
}
}  // namespace

TEST(array_special_keys, resource_reads_writes_and_references_use_the_handle) {
    Variant resource = php::eval("return fopen('php://memory', 'r+');");
    Variant indirect(resource.ptr(), Ctor::Indirect);
    auto reference = newReference(resource);
    const Variant *keys[] = {&resource, &indirect, &reference};
    const Int handle = resource.toInt();
    const String string_key = resource.toString();
    for (const Variant *key : keys) {
        Array array;
        array.set(string_key, "string-control");
        array.set(*key, 17);
        EXPECT_EQ(array.get(handle), 17);
        EXPECT_EQ(array.get(*key), 17);
        EXPECT_EQ(array.offsetGet(*key), 17);
        EXPECT_TRUE(array.offsetExists(*key));
        EXPECT_TRUE(php::exists(array, {{ArrayDimFetch, *key}}));
        EXPECT_EQ(array.item(*key), 17);
        array.offsetSet(*key, 23);
        EXPECT_EQ(array.get(handle), 23);
        array.item(*key, true) = 29;
        auto writable = array.itemRef(*key);
        writable = 31;
        EXPECT_EQ(array.get(handle), 31);
        EXPECT_TRUE(array.del(*key));
        EXPECT_FALSE(array.offsetExists(handle));
        array.offsetSet(*key, nullptr);
        EXPECT_TRUE(array.offsetExists(*key));
        EXPECT_FALSE(php::exists(array, {{ArrayDimFetch, *key}}));
        array.offsetUnset(*key);
        EXPECT_FALSE(array.offsetExists(*key));
        EXPECT_EQ(array.get(string_key), "string-control");
    }
}

TEST(array_special_keys, resource_nested_unset_uses_the_handle_and_preserves_copies) {
    auto resource = php::eval("return fopen('php://memory', 'r+');");
    Variant array = Array{};
    Array child;
    child.set("leaf", 42);
    array.offsetSet(resource, child);
    Variant copy = array;
    EXPECT_TRUE(php::exists(array, {{ArrayDimFetch, resource}, {ArrayDimFetch, "leaf"}}));
    php::unset(array, {{ArrayDimFetch, resource}, {ArrayDimFetch, "leaf"}});
    EXPECT_FALSE(array.offsetGet(resource.toInt()).offsetExists("leaf"));
    EXPECT_EQ(copy.offsetGet(resource.toInt()).offsetGet("leaf"), 42);
}

TEST(array_special_keys, array_and_object_keys_throw_without_string_conversion) {
    auto invalid_keys = php::eval(R"PHP(
        $GLOBALS['phpx_key_stringify_calls'] = 0;
        return [[], new stdClass,
            new class {
                public function __toString(): string {
                    ++$GLOBALS['phpx_key_stringify_calls'];
                    return 'keep';
                }
            },
            new class {
                public function __toString(): string {
                    ++$GLOBALS['phpx_key_stringify_calls'];
                    throw new LogicException('must not stringify');
                }
            }
        ];
    )PHP");
    for (Int i = 0; i < invalid_keys.length(); ++i) {
        SCOPED_TRACE(i);
        Variant key = invalid_keys.offsetGet(i);
        Variant indirect(key.ptr(), Ctor::Indirect);
        auto reference = newReference(key);
        const Variant *keys[] = {&key, &indirect, &reference};
        Array array;
        array.set("keep", 42);
        const Array original = array;
        for (const Variant *wrapped : keys) {
            const std::function<void()> operations[] = {
                [&] { array.get(*wrapped); },
                [&] { array.set(*wrapped, 1); },
                [&] { array.del(*wrapped); },
                [&] { array.offsetGet(*wrapped); },
                [&] { array.offsetExists(*wrapped); },
                [&] { array.offsetSet(*wrapped, 1); },
                [&] { array.offsetUnset(*wrapped); },
                [&] { array.item(*wrapped); },
                [&] { array.item(*wrapped, true); },
                [&] { array.itemRef(*wrapped); },
                [&] { php::exists(array, {{ArrayDimFetch, *wrapped}}); },
                [&] { php::unset(array, {{ArrayDimFetch, *wrapped}}); },
            };
            for (const auto &operation : operations) {
                expectArrayKeyTypeError(operation);
                EXPECT_TRUE(array.same(original));
            }
        }
    }
    EXPECT_EQ(global("phpx_key_stringify_calls"), 0);
}

TEST(array_special_keys, array_access_still_receives_original_keys) {
    Variant value = php::eval(R"PHP(
        return new class implements ArrayAccess {
            public mixed $key;
            public mixed $slot;
            public function &offsetGet(mixed $key): mixed {
                $this->key = $key;
                $this->slot = $key;
                return $this->slot;
            }
            public function offsetExists(mixed $key): bool { $this->key = $key; return true; }
            public function offsetSet(mixed $key, mixed $value): void { $this->key = $key; }
            public function offsetUnset(mixed $key): void { $this->key = $key; }
        };
    )PHP");
    Object object(value);
    const Variant keys[] = {
        false, true, 1.5, -1.5, 1.0, Int{1}, "1", "01", nullptr,
        php::eval("return fopen('php://memory', 'r+');"), Array{1},
        php::eval("return new stdClass;"),
        php::eval(R"PHP(
            return new class {
                public function __toString(): string { throw new LogicException('must not stringify'); }
            };
        )PHP"),
    };
    for (const auto &key : keys) {
        EXPECT_TRUE(object.offsetGet(key).same(key));
        EXPECT_TRUE(object.offsetExists(key));
        EXPECT_TRUE(object.attr("key").same(key));
        object.offsetSet(key, 42);
        EXPECT_TRUE(object.attr("key").same(key));
        object.offsetUnset(key);
        EXPECT_TRUE(object.attr("key").same(key));
        EXPECT_TRUE(value.offsetGet(key).same(key));
        EXPECT_TRUE(value.offsetExists(key));
        EXPECT_TRUE(value.attr("key").same(key));
        value.offsetSet(key, 42);
        EXPECT_TRUE(value.attr("key").same(key));
        value.offsetUnset(key);
        EXPECT_TRUE(value.attr("key").same(key));
        EXPECT_TRUE(value.item(key).same(key));
        value.item(key, true) = 71;
        EXPECT_TRUE(value.attr("key").same(key));
        EXPECT_EQ(value.attr("slot"), 71);
        auto writable = value.itemRef(key);
        EXPECT_TRUE(value.attr("key").same(key));
        writable = 77;
        EXPECT_EQ(value.attr("slot"), 77);
    }
}

TEST(array_special_keys, item_preserves_wrapped_bool_and_float_keys_for_array_access) {
    Variant value = php::eval(R"PHP(
        return new class implements ArrayAccess {
            public mixed $key;
            public mixed $slot;
            public int $gets = 0;
            public function &offsetGet(mixed $key): mixed {
                $this->key = $key;
                $this->slot = $key;
                ++$this->gets;
                return $this->slot;
            }
            public function offsetExists(mixed $key): bool { return true; }
            public function offsetSet(mixed $key, mixed $value): void {}
            public function offsetUnset(mixed $key): void {}
        };
    )PHP");
    Variant indirect_value(value.ptr(), Ctor::Indirect);
    auto reference_value = newReference(value);
    Variant *receivers[] = {&value, &indirect_value, &reference_value};
    const Variant inputs[] = {false, true, 1.5, -1.5, 1.0};
    Int gets = 0;
    for (const auto &input : inputs) {
        SCOPED_TRACE(input.typeStr());
        Variant key(input);
        Variant indirect_key(key.ptr(), Ctor::Indirect);
        auto reference_key = newReference(key);
        const Variant *keys[] = {&key, &indirect_key, &reference_key};
        for (Variant *receiver : receivers) {
            for (const Variant *wrapped : keys) {
                EXPECT_TRUE(receiver->item(*wrapped).same(input));
                EXPECT_TRUE(value.attr("key").same(input));
                EXPECT_EQ(value.attr("gets"), ++gets);
                receiver->item(*wrapped, true) = 71;
                EXPECT_TRUE(value.attr("key").same(input));
                EXPECT_EQ(value.attr("slot"), 71);
                EXPECT_EQ(value.attr("gets"), ++gets);
                auto reference = receiver->itemRef(*wrapped);
                EXPECT_TRUE(value.attr("key").same(input));
                EXPECT_EQ(value.attr("gets"), ++gets);
                reference = 77;
                EXPECT_EQ(value.attr("slot"), 77);
            }
        }
    }
}

TEST(array_special_keys, item_float_array_keys_keep_integer_buckets_and_copy_on_write) {
    Array original;
    original.set(Int{0}, 100);
    original.set(Int{1}, 101);
    original.set(Int{-1}, 99);
    original.set("1.5", "string-control");
    for (double input : {1.5, -1.5, 0.5, 1.0}) {
        SCOPED_TRACE(input);
        Variant key(input);
        Variant indirect_key(key.ptr(), Ctor::Indirect);
        auto reference_key = newReference(key);
        const Variant *keys[] = {&key, &indirect_key, &reference_key};
        for (const Variant *wrapped : keys) {
            Variant value = original;
            const Int index = key.toInt();
            EXPECT_EQ(value.item(*wrapped), index + 100);
            value.item(*wrapped, true) = 71;
            EXPECT_EQ(value.offsetGet(index), 71);
            auto reference = value.itemRef(*wrapped);
            reference = 77;
            EXPECT_EQ(value.offsetGet(index), 77);
            EXPECT_EQ(value.offsetGet("1.5"), "string-control");
            EXPECT_EQ(original.get(index), index + 100);
        }
    }
    Variant text("abc");
    EXPECT_EQ(text.item(Variant(1.5)), "b");
    try_call([&]() { text.item(Variant(1.5), true); }, "strings are immutable");
    try_call([&]() { text.item(Variant(false), true); }, "strings are immutable");
    EXPECT_EQ(text, "abc");
}

TEST(array_special_keys, offset_exists_preserves_float_keys_for_array_access) {
    Variant value = php::eval(R"PHP(
        return new class implements ArrayAccess {
            public mixed $key;
            public int $calls = 0;
            public function offsetExists(mixed $key): bool {
                $this->key = $key;
                ++$this->calls;
                return is_float($key) && $key === 1.5;
            }
            public function offsetGet(mixed $key): mixed { return null; }
            public function offsetSet(mixed $key, mixed $value): void {}
            public function offsetUnset(mixed $key): void {}
        };
    )PHP");
    Object object(value);
    Variant indirect_value(value.ptr(), Ctor::Indirect);
    auto reference_value = newReference(value);
    const Variant *receivers[] = {&value, &indirect_value, &reference_value};
    Int calls = 0;
    for (double input : {1.5, -1.5, 1.0, -0.0, 2.5}) {
        SCOPED_TRACE(input);
        Variant key(input);
        Variant indirect_key(key.ptr(), Ctor::Indirect);
        auto reference_key = newReference(key);
        const Variant *keys[] = {&key, &indirect_key, &reference_key};
        for (const Variant *receiver : receivers) {
            for (const Variant *wrapped : keys) {
                EXPECT_EQ(receiver->offsetExists(*wrapped), input == 1.5);
                EXPECT_TRUE(object.attr("key").same(key));
                EXPECT_EQ(object.attr("calls"), ++calls);
            }
        }
        EXPECT_EQ(object.offsetExists(key), input == 1.5);
        EXPECT_TRUE(object.attr("key").same(key));
        EXPECT_EQ(object.attr("calls"), ++calls);
    }
}

TEST(array_special_keys, offset_exists_float_keys_still_convert_for_arrays_and_strings) {
    Array array;
    array.set(Int{0}, "zero");
    array.set(Int{1}, nullptr);
    array.set(Int{-1}, "negative");
    array.set("2.5", "string-key");
    const Variant value = array;
    for (double input : {1.5, -1.5, 1.0, -0.0, 2.5}) {
        SCOPED_TRACE(input);
        Variant key(input);
        Variant indirect_key(key.ptr(), Ctor::Indirect);
        auto reference_key = newReference(key);
        const Variant *keys[] = {&key, &indirect_key, &reference_key};
        for (const Variant *wrapped : keys) {
            EXPECT_EQ(value.offsetExists(*wrapped), input != 2.5);
        }
    }
    EXPECT_TRUE(value.offsetExists("2.5"));
    Variant text("abc");
    EXPECT_TRUE(text.offsetExists(Variant(1.5)));
    EXPECT_TRUE(text.offsetExists(Variant(-1.5)));
    EXPECT_FALSE(text.offsetExists(Variant(3.5)));
    EXPECT_FALSE(text.offsetExists(Variant(-4.5)));
}
