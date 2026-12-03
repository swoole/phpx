#include "phpx_test.h"
#include "typephp_array_literal.h"

#include <stdexcept>

using namespace php;
template <size_t Count>
static Array capturedEntries(php::detail::StringKeyValueCapture (&&entries)[Count]) {
    return php::detail::arrayFromStringEntries(entries, Count);
}

TEST(array_literal_capture, all_payloads_match_existing_array_constructor) {
    String key("value");
    Variant values[] = {Variant(nullptr),
                        Variant(false),
                        Variant(true),
                        Variant(42),
                        Variant(2.5),
                        Variant(String("dynamic payload")),
                        Variant(Array{1, 2}),
                        eval("return (object)['id'=>7];"),
                        eval("return fopen('php://memory', 'r+');")};
    for (const auto &value : values) {
        const auto references = value.getRefCount();
        {
            Array expected(StrKeyMap{{key.str(), Variant(value)}});
            Array actual = capturedEntries({{key.str(), value}});
            EXPECT_TRUE(actual.same(expected));
            EXPECT_FALSE(actual.get(key).isReference());
        }
        EXPECT_EQ(value.getRefCount(), references);
    }
}

TEST(array_literal_capture, native_values_construct_without_boxed_arguments) {
    String a("integer"), b("float"), c("bool"), d("null");
    auto result = capturedEntries({{a.str(), 42L}, {b.str(), 2.5}, {c.str(), false}, {d.str(), nullptr}});
    EXPECT_TRUE(result.get(a).same(Variant(42)));
    EXPECT_TRUE(result.get(b).same(Variant(2.5)));
    EXPECT_TRUE(result.get(c).same(Variant(false)));
    EXPECT_TRUE(result.get(d).isNull());
}

TEST(array_literal_capture, indirect_prvalue_is_owned_before_next_entry) {
    String a("before"), b("after");
    Variant source("old payload");
    auto replace = [&]() {
        source = "new payload";
        return 9L;
    };
    auto result = capturedEntries({{a.str(), Variant(source.ptr(), Ctor::Indirect)}, {b.str(), replace()}});
    EXPECT_EQ(result.get(a).toStdString(), "old payload");
    EXPECT_EQ(source.toStdString(), "new payload");
    EXPECT_EQ(result.get(b).toInt(), 9);
}

TEST(array_literal_capture, lvalue_reference_is_snapshotted_and_explicit_prvalue_reference_is_preserved) {
    String a("snapshot"), b("explicit");
    Variant source("old");
    auto reference = source.toReference();
    auto result = capturedEntries({{a.str(), source}, {b.str(), Variant(reference.const_ptr(), Ctor::CopyRef)}});
    source = "new";
    EXPECT_EQ(result.get(a).toStdString(), "old");
    EXPECT_FALSE(result.get(a).isReference());
    EXPECT_EQ(result.get(b).toStdString(), "new");
    EXPECT_TRUE(result.get(b).isReference());
}

TEST(array_literal_capture, keys_keep_zend_normalization_order_and_binary_data) {
    String a("0"), b("01"), c("-1"), d(""), e(std::string("key\0tail", 8));
    Array expected(StrKeyMap{{a.str(), 1}, {b.str(), 2}, {c.str(), 3}, {d.str(), 4}, {e.str(), 5}});
    auto actual = capturedEntries({{a.str(), 1}, {b.str(), 2}, {c.str(), 3}, {d.str(), 4}, {e.str(), 5}});
    EXPECT_TRUE(actual.same(expected));
    EXPECT_EQ(actual.get(0).toInt(), 1);
    EXPECT_EQ(actual.get(-1).toInt(), 3);
}

TEST(array_literal_capture, arrays_keep_copy_on_write_and_duplicate_key_updates) {
    String a("value");
    Variant source(Array{1, 2});
    auto result = capturedEntries({{a.str(), source}});
    Array copy(result.get(a));
    copy.appendValue(3L);
    EXPECT_EQ(Array(source).count(), 2U);
    EXPECT_EQ(Array(result.get(a)).count(), 2U);
    auto replaced = capturedEntries({{a.str(), 1}, {a.str(), 2}});
    EXPECT_EQ(replaced.count(), 1U);
    EXPECT_EQ(replaced.get(a).toInt(), 2);
}

TEST(array_literal_capture, php_exception_releases_named_partial_initializer) {
    eval("class PhpxLiteralCaptureProbe { public static int $drops=0; public function __destruct(){++self::$drops;} }");
    String a("first"), b("second");
    try_call(
        [&]() {
            php::detail::StringKeyValueCapture entries[] = {
                {a.str(), eval("return new PhpxLiteralCaptureProbe();")},
                {b.str(), throwException("RuntimeException", "later entry")}};
            auto result = php::detail::arrayFromStringEntries(entries, 2);
            (void) result;
        },
        "later entry");
    EXPECT_EQ(eval("return PhpxLiteralCaptureProbe::$drops;").toInt(), 1);
}

TEST(array_literal_capture, cpp_exception_releases_named_partial_initializer) {
    eval("class PhpxLiteralCppCaptureProbe { public static int $drops=0; public function __destruct(){++self::$drops;} "
         "}");
    String a("first"), b("second");
    auto fail = []() -> Variant { throw std::runtime_error("later entry"); };
    auto construct = [&]() {
        php::detail::StringKeyValueCapture entries[] = {
            {a.str(), eval("return new PhpxLiteralCppCaptureProbe();")}, {b.str(), fail()}};
        auto result = php::detail::arrayFromStringEntries(entries, 2);
        (void) result;
    };
    EXPECT_THROW(construct(), std::runtime_error);
    EXPECT_EQ(eval("return PhpxLiteralCppCaptureProbe::$drops;").toInt(), 1);
}

TEST(array_literal_capture, factory_consumes_captures_and_preserves_temporary_keys) {
    const String &a = String("dynamic temporary key");
    const String &b = String(std::string("binary\0key", 10));
    Variant source(String("dynamic payload"));
    const auto references = source.getRefCount();
    {
        php::detail::StringKeyValueCapture entries[] = {{a.str(), source}, {b.str(), source}};
        EXPECT_EQ(source.getRefCount(), references + 2);
        auto result = php::detail::arrayFromStringEntries(entries, 2);
        EXPECT_TRUE(entries[0].value.get().isNull());
        EXPECT_TRUE(entries[1].value.get().isNull());
        EXPECT_EQ(source.getRefCount(), references + 2);
        EXPECT_TRUE(result.get(a).same(source));
        EXPECT_TRUE(result.get(b).same(source));
    }
    EXPECT_EQ(source.getRefCount(), references);
}
