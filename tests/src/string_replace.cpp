#include "phpx_test.h"
#include "typephp_helper.h"

using namespace php;

TEST(string_replace, equal_width_reuses_storage_and_invalidates_cached_metadata) {
    String text("aaaaa");
    auto *buffer = text.str();
    zend_string_hash_val(buffer);
    GC_ADD_FLAGS(buffer, IS_STR_VALID_UTF8);
    ASSERT_TRUE(typephp_try_replace_in_place<2>(text, String("aa"), String("ba")));
    EXPECT_EQ(text.str(), buffer);
    EXPECT_EQ(text.toStdString(), "babaa");
    EXPECT_EQ(text.data()[text.length()], '\0');
    EXPECT_EQ(ZSTR_H(buffer), 0u);
    EXPECT_FALSE(ZSTR_IS_VALID_UTF8(buffer));

    const auto hash = zend_string_hash_val(buffer);
    ASSERT_TRUE(typephp_try_replace_in_place<1>(text, String("z"), String("x")));
    EXPECT_EQ(ZSTR_H(buffer), hash);
    EXPECT_EQ(text.toStdString(), "babaa");
}

TEST(string_replace, runtime_width_matches_php_including_binary_bytes) {
    for (const auto &source : {std::string("a\0a\0a", 5), std::string(4097, 'a'), std::string("abc")}) {
        for (const auto &pattern : {std::string("a"), std::string("a\0", 2), std::string(10, 'a')}) {
            Variant text(source);
            String search(pattern), replacement(std::string(pattern.size(), '\0'));
            const auto expected = call("str_replace", {search, replacement, text}).toStdString();
            auto *buffer = Z_STR_P(text.ptr());
            ASSERT_TRUE(typephp_try_replace_in_place(text, search, replacement));
            EXPECT_EQ(Z_STR_P(text.ptr()), buffer);
            EXPECT_EQ(text.toStdString(), expected);
        }
    }
}

TEST(string_replace, single_byte_blocks_match_php_at_boundaries_and_across_gaps) {
    const String needle("\0", 1), byte("\xff", 1);
    for (size_t length : {1, 15, 16, 17, 255, 256, 257, 260, 261, 262, 4097}) {
        for (size_t gap : {1, 2, 63, 255, 256, 257, 1024}) {
            std::string source(length, 'x');
            for (size_t i = 3; i < length; i += gap) {
                source[i] = '\0';
            }
            source.back() = '\0';
            // zend_string_init_fast interns one-byte strings. Use private storage even at length 1.
            String text(zend_string_init(source.data(), source.size(), false), Ctor::Move);
            const auto expected = call("str_replace", {needle, byte, text}).toStdString();
            auto *buffer = text.str();
            const auto hash = zend_string_hash_val(buffer);
            ASSERT_TRUE(typephp_try_replace_in_place(text, needle, needle));
            EXPECT_EQ(ZSTR_H(buffer), hash);
            ASSERT_TRUE(typephp_try_replace_in_place(text, needle, byte));
            EXPECT_EQ(text.str(), buffer);
            EXPECT_EQ(ZSTR_H(buffer), 0u);
            EXPECT_EQ(text.toStdString(), expected);
            EXPECT_EQ(text.data()[length], '\0');
            ASSERT_TRUE(typephp_try_replace_in_place<1>(text, byte, needle));
            EXPECT_EQ(text.toStdString(), source);
        }
    }
}

TEST(string_replace, rejected_operands_leave_the_original_bytes_and_hash_intact) {
    String text("abcd"), a("a"), b("b"), ab("ab");
    auto *buffer = text.str();
    const auto hash = zend_string_hash_val(buffer);
    EXPECT_FALSE(typephp_try_replace_in_place(text, a, ab));
    EXPECT_FALSE(typephp_try_replace_in_place(text, ab, a));
    EXPECT_FALSE(typephp_try_replace_in_place(text, a, empty_string));
    EXPECT_FALSE(typephp_try_replace_in_place(text, empty_string, empty_string));
    EXPECT_FALSE(typephp_try_replace_in_place<2>(text, a, b));
    EXPECT_FALSE(typephp_try_replace_in_place(text, text, String("efgh")));
    EXPECT_FALSE(typephp_try_replace_in_place(text, String("abcd"), text));
    Variant view(text.ptr(), Ctor::Indirect);
    EXPECT_FALSE(typephp_try_replace_in_place(view, a, b));
    String copy(text);
    EXPECT_FALSE(typephp_try_replace_in_place(text, a, b));
    EXPECT_EQ(copy.str(), buffer);
    EXPECT_EQ(text.str(), buffer);
    EXPECT_EQ(ZSTR_H(buffer), hash);
    EXPECT_EQ(text.toStdString(), "abcd");

    String literal(ZEND_STRL("abcd"), true);
    EXPECT_FALSE(typephp_try_replace_in_place(literal, a, b));
    String single("a");
    EXPECT_FALSE(typephp_try_replace_in_place(single, a, b));
    Variant number(42);
    EXPECT_FALSE(typephp_try_replace_in_place(number, a, b));
    EXPECT_EQ(number.toInt(), 42);
    Variant local("abcd");
    auto reference = local.toReference();
    EXPECT_FALSE(typephp_try_replace_in_place(reference, a, b));
    EXPECT_EQ(local.toStdString(), "abcd");
}
