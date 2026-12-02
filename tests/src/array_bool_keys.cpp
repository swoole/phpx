#include "phpx_test.h"

using namespace php;

namespace {
Array makeBoolKeyArray(unsigned mask = 7) {
    Array array;
    if (mask & 1) {
        array.set(Int{0}, 17);
    }
    if (mask & 2) {
        array.set(Int{1}, 23);
    }
    if (mask & 4) {
        array.set("", 99);
    }
    return array;
}

void checkBoolKeyRead(Variant &array, const Variant &key, bool present, Int expected) {
    EXPECT_EQ(array.offsetExists(key), present);
    auto value = array.offsetGet(key);
    if (present) {
        ASSERT_TRUE(value.isInt());
        EXPECT_EQ(value.toInt(), expected);
    } else {
        EXPECT_TRUE(value.isNull());
    }
    EXPECT_TRUE(value.equals(Array(array).get(key), true));
    EXPECT_TRUE(value.equals(array.item(key), true));
}
}  // namespace

TEST(array_bool_keys, reads_and_presence_normalize_boxed_and_wrapped_keys) {
    for (unsigned mask = 0; mask < 8; ++mask) {
        for (bool flag : {false, true}) {
            SCOPED_TRACE(::testing::Message() << "mask=" << mask << " key=" << flag);
            Variant array = makeBoolKeyArray(mask);
            Variant key(flag);
            const bool present = (mask & (flag ? 2 : 1)) != 0;
            const Int expected = flag ? 23 : 17;
            checkBoolKeyRead(array, key, present, expected);

            Variant indirect_key(key.ptr(), Ctor::Indirect);
            checkBoolKeyRead(array, indirect_key, present, expected);
            auto reference_key = key.toReference();
            checkBoolKeyRead(array, reference_key, present, expected);

            Variant indirect_array(array.ptr(), Ctor::Indirect);
            checkBoolKeyRead(indirect_array, reference_key, present, expected);
            auto reference_array = array.toReference();
            checkBoolKeyRead(reference_array, reference_key, present, expected);

            // A native C++ bool selects the integer overload; testing only
            // this call would not catch the boxed-false regression.
            EXPECT_EQ(array.offsetExists(flag), present);
            EXPECT_TRUE(array.offsetGet(flag).equals(array.offsetGet(reference_key), true));
        }
    }
}

TEST(array_bool_keys, reads_writes_references_and_unsets_address_the_same_bucket) {
    for (bool flag : {false, true}) {
        SCOPED_TRACE(flag);
        Array original = makeBoolKeyArray();
        Variant array(original);
        Variant key(flag);
        const Int index = flag ? 1 : 0;

        array.offsetSet(key, 100);
        EXPECT_EQ(array.offsetGet(key).toInt(), 100);
        EXPECT_EQ(array.offsetGet(index).toInt(), 100);
        EXPECT_EQ(array.offsetGet("").toInt(), 99);

        array.item(key, true) = 200;
        EXPECT_EQ(array.offsetGet(key).toInt(), 200);
        auto reference = array.itemRef(key);
        reference = 300;
        EXPECT_EQ(array.offsetGet(key).toInt(), 300);
        EXPECT_EQ(Array(array).get(key).toInt(), 300);

        array.offsetUnset(key);
        EXPECT_FALSE(array.offsetExists(key));
        EXPECT_FALSE(array.offsetExists(index));
        EXPECT_TRUE(array.offsetGet(key).isNull());
        EXPECT_EQ(array.offsetGet("").toInt(), 99);
        EXPECT_EQ(array.offsetGet(flag ? Int{0} : Int{1}).toInt(), flag ? 17 : 23);
        EXPECT_EQ(original.get(Int{0}).toInt(), 17);
        EXPECT_EQ(original.get(Int{1}).toInt(), 23);
    }
}

TEST(array_bool_keys, null_payload_is_present_and_does_not_select_the_empty_key) {
    for (bool flag : {false, true}) {
        SCOPED_TRACE(flag);
        Variant array = makeBoolKeyArray();
        Variant key(flag);
        array.offsetSet(key, nullptr);
        EXPECT_TRUE(array.offsetExists(key));
        EXPECT_TRUE(array.offsetGet(key).isNull());
        EXPECT_EQ(array.offsetGet("").toInt(), 99);
        array.offsetUnset(key);
        EXPECT_FALSE(array.offsetExists(key));
        EXPECT_TRUE(array.offsetGet(key).isNull());
    }
}

TEST(array_bool_keys, array_access_receives_original_boolean_keys) {
    for (bool flag : {false, true}) {
        SCOPED_TRACE(flag);
        Variant object = php::eval(R"PHP(
            return new class implements ArrayAccess {
                public array $calls = [];
                public function offsetGet(mixed $key): mixed {
                    $this->calls[] = ['get', $key];
                    return $key;
                }
                public function offsetExists(mixed $key): bool {
                    $this->calls[] = ['exists', $key];
                    return true;
                }
                public function offsetSet(mixed $key, mixed $value): void {
                    $this->calls[] = ['set', $key];
                }
                public function offsetUnset(mixed $key): void {
                    $this->calls[] = ['unset', $key];
                }
            };
        )PHP");
        Variant key(flag);
        auto value = object.offsetGet(key);
        ASSERT_TRUE(value.isBool());
        EXPECT_EQ(value.toBool(), flag);
        EXPECT_TRUE(object.offsetExists(key));
        object.offsetSet(key, 100);
        object.offsetUnset(key);
        object.offsetSet(Variant(nullptr), 200);

        Array calls(object.attr("calls"));
        ASSERT_EQ(calls.count(), 5u);
        for (Int i = 0; i < 4; ++i) {
            auto observed_key = calls.get(i).offsetGet(Int{1});
            ASSERT_TRUE(observed_key.isBool());
            EXPECT_EQ(observed_key.toBool(), flag);
        }
        EXPECT_TRUE(calls.get(Int{4}).offsetGet(Int{1}).isNull());
    }
}

TEST(array_bool_keys, null_append_and_string_offsets_keep_their_existing_behavior) {
    Variant array = makeBoolKeyArray();
    array.offsetSet(Variant(nullptr), 42);
    EXPECT_EQ(array.length(), 4);
    EXPECT_EQ(array.offsetGet(Int{0}).toInt(), 17);
    EXPECT_EQ(array.offsetGet("").toInt(), 99);
    EXPECT_EQ(array.offsetGet(Int{2}).toInt(), 42);
    EXPECT_EQ(array.offsetGet(Variant(nullptr)).toInt(), 99);

    array.offsetSet(Variant(false), 43);
    EXPECT_EQ(array.length(), 4);
    EXPECT_EQ(array.offsetGet(Variant(false)).toInt(), 43);
    EXPECT_EQ(array.offsetGet(Int{2}).toInt(), 42);
    EXPECT_EQ(array.offsetGet("").toInt(), 99);

    Variant text("ab");
    EXPECT_STREQ(text.offsetGet(Variant(false)).toCString(), "a");
    EXPECT_STREQ(text.offsetGet(Variant(true)).toCString(), "b");
    EXPECT_TRUE(text.offsetExists(Variant(false)));
    EXPECT_TRUE(text.offsetExists(Variant(true)));
}
