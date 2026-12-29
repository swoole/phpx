#include "phpx_test.h"
#include "typephp_helper.h"
#include <limits>

using namespace php;

namespace {
using Op = TypePhpStringTransform;

template <Op Transform>
void checkCase(const char *function, const std::string &source) {
    String text(zend_string_init(source.data(), source.size(), false), Ctor::Move);
    const auto expected = call(function, {text}).toStdString();
    auto *buffer = text.str();
    zend_string_hash_val(buffer);
    ASSERT_TRUE(typephp_try_case_in_place<Transform>(text));
    EXPECT_EQ(text.str(), buffer);
    EXPECT_EQ(text.toStdString(), expected);
    EXPECT_EQ(text.data()[text.length()], '\0');
    if (expected != source) {
        EXPECT_EQ(ZSTR_H(buffer), 0u);
    }
}
} // namespace

TEST(string_assignment, case_matches_zend_for_all_initial_bytes_and_binary_tails) {
    std::string bytes;
    for (int i = 0; i < 256; ++i) {
        bytes.push_back(static_cast<char>(i));
    }
    for (int i = -1; i < 256; ++i) {
        const auto input = i < 0 ? std::string() : static_cast<char>(i) + bytes;
        checkCase<Op::UpperFirst>("ucfirst", input);
        checkCase<Op::LowerFirst>("lcfirst", input);
        checkCase<Op::Upper>("strtoupper", input);
        checkCase<Op::Lower>("strtolower", input);
    }
}

TEST(string_assignment, substring_uses_the_actual_span_and_preserves_failed_writes) {
    const std::vector<Int> offsets{std::numeric_limits<Int>::min(), -7, -2, 0, 2, 6, 9, std::numeric_limits<Int>::max()};
    const std::vector<std::optional<Int>> lengths{std::nullopt, std::numeric_limits<Int>::min(), -2, 0, 2, 7,
                                                   std::numeric_limits<Int>::max()};
    for (Int offset : offsets) {
        for (auto length : lengths) {
            for (const auto &bytes : {std::string(), std::string("\0X", 2), std::string("123456")}) {
                String text("abcdef"), replacement(bytes);
                auto *buffer = text.str();
                const auto hash = zend_string_hash_val(buffer);
                const auto expected = call("substr_replace", {text, replacement, Variant(offset),
                                                               length ? Variant(*length) : Variant(nullptr)}).toStdString();
                const bool sameSize = expected.size() == 6;
                ASSERT_EQ(typephp_try_substr_replace_in_place(text, replacement, offset, length), sameSize);
                EXPECT_EQ(text.str(), buffer);
                EXPECT_EQ(text.toStdString(), sameSize ? expected : "abcdef");
                EXPECT_EQ(ZSTR_H(buffer), sameSize && !bytes.empty() ? 0u : hash);
                EXPECT_EQ(text.data()[6], '\0');
            }
        }
    }
    String text("abcdef");
    ASSERT_TRUE(typephp_try_substr_replace_in_place(text, String("xy"), -2));
    EXPECT_EQ(text.toStdString(), "abcdxy");
}

TEST(string_assignment, translate_bytes_matches_php_with_duplicates_and_unequal_maps) {
    for (const auto &from : {std::string(), std::string("aba"), std::string("b\0a", 3)}) {
        for (const auto &to : {std::string("x"), std::string("yxz"), std::string("xy\0z", 4)}) {
            String text("abba\0a", 6), source(from), target(to);
            const auto expected = call("strtr", {text, source, target}).toStdString();
            auto *buffer = text.str();
            const auto hash = zend_string_hash_val(buffer);
            GC_ADD_FLAGS(buffer, IS_STR_VALID_UTF8);
            ASSERT_TRUE(typephp_try_strtr_in_place(text, source, target));
            EXPECT_EQ(text.str(), buffer);
            EXPECT_EQ(text.toStdString(), expected);
            EXPECT_EQ(ZSTR_H(buffer), from.empty() ? hash : 0u);
            EXPECT_EQ(bool(ZSTR_IS_VALID_UTF8(buffer)), from.empty());
        }
    }
}

TEST(string_assignment, shared_referenced_and_aliased_operands_are_never_overwritten) {
    String text("abcd"), a("a"), b("b");
    const auto hash = zend_string_hash_val(text.str());
    EXPECT_FALSE(typephp_try_substr_replace_in_place(text, text, 0));
    EXPECT_FALSE(typephp_try_strtr_in_place(text, text, b));
    EXPECT_FALSE(typephp_try_strtr_in_place(text, a, text));
    String copy(text);
    EXPECT_FALSE(typephp_try_case_in_place<Op::UpperFirst>(text));
    EXPECT_FALSE(typephp_try_case_in_place<Op::Upper>(text));
    EXPECT_FALSE(typephp_try_substr_replace_in_place(text, b, 0, 1));
    EXPECT_FALSE(typephp_try_strtr_in_place(text, a, b));
    EXPECT_EQ(text.str(), copy.str());
    EXPECT_EQ(ZSTR_H(text.str()), hash);
    EXPECT_EQ(copy.toStdString(), "abcd");

    Variant local("abcd");
    Variant view(local.ptr(), Ctor::Indirect);
    EXPECT_FALSE(typephp_try_case_in_place<Op::Upper>(view));
    auto reference = local.toReference();
    EXPECT_FALSE(typephp_try_case_in_place<Op::Upper>(reference));
    EXPECT_EQ(local.toStdString(), "abcd");
    String literal("a");
    EXPECT_FALSE(typephp_try_case_in_place<Op::UpperFirst>(literal));
    Variant number(42);
    EXPECT_FALSE(typephp_try_strtr_in_place(number, a, b));
    EXPECT_EQ(number.toInt(), 42);
}

TEST(string_assignment, case_insensitive_matches_are_binary_safe_and_non_overlapping) {
    for (const auto &input : {std::string(), std::string("AaAaA"), std::string("a\0A\0a", 5),
                              std::string("\xc0\xe0" "Aa", 4), std::string(8193, 'A')}) {
        for (const auto &pattern : {std::string("a"), std::string("aa"), std::string("a\0", 2),
                                    std::string("\xe0"), std::string("aAa")}) {
            String text(zend_string_init(input.data(), input.size(), false), Ctor::Move);
            String search(pattern), replacement(std::string(pattern.size(), '\0'));
            const auto expected = call("str_ireplace", {search, replacement, text}).toStdString();
            auto *buffer = text.str();
            const auto hash = zend_string_hash_val(buffer);
            ASSERT_TRUE((typephp_try_replace_in_place<0, true>(text, search, replacement)));
            EXPECT_EQ(text.str(), buffer);
            EXPECT_EQ(text.toStdString(), expected);
            EXPECT_EQ(text.data()[text.length()], '\0');
            EXPECT_EQ(ZSTR_H(buffer), expected == input ? hash : 0u);
        }
    }
    String text("AAAaa"), search("aa");
    ASSERT_TRUE((typephp_try_replace_in_place<2, true>(text, search, search)));
    EXPECT_EQ(text.toStdString(), "aaaaa");
    EXPECT_FALSE((typephp_try_replace_in_place<0, true>(text, search, String("x"))));
    EXPECT_FALSE((typephp_try_replace_in_place<0, true>(text, text, String("12345"))));
    EXPECT_EQ(text.toStdString(), "aaaaa");
}

TEST(string_assignment, case_insensitive_search_handles_both_cases_and_gaps) {
    for (size_t start : {0, 1, 1022, 1023, 1024, 1025, 2047}) {
        for (size_t gap : {0, 1, 15, 16, 17, 1023, 1024, 1025}) {
            std::string input(start, 'x');
            for (int i = 0; i < 8; ++i) {
                input += i % 3 == 0 ? "AbC" : "abc";
                input.append(gap, 'x');
            }
            String text(input), search("aBc"), replacement("a\0b", 3);
            const auto expected = call("str_ireplace", {search, replacement, text}).toStdString();
            ASSERT_TRUE((typephp_try_replace_in_place<3, true>(text, search, replacement)));
            EXPECT_EQ(text.toStdString(), expected);
        }
    }
}

TEST(string_assignment, slices_match_zend_even_at_integer_limits) {
    const std::vector<Int> bounds{std::numeric_limits<Int>::min(), -9, -2, 0, 3, 7, std::numeric_limits<Int>::max()};
    for (Int offset : bounds) {
        for (Int length : bounds) {
            String text("a\0bcde", 6);
            const auto expected = call("substr", {text, Variant(offset), Variant(length)}).toStdString();
            auto *buffer = text.str();
            const auto hash = zend_string_hash_val(buffer);
            ASSERT_TRUE(typephp_try_substr_in_place(text, offset, length));
            EXPECT_EQ(text.str(), buffer);
            EXPECT_EQ(text.toStdString(), expected);
            EXPECT_EQ(text.data()[text.length()], '\0');
            EXPECT_EQ(ZSTR_H(buffer), expected.size() == 6 ? hash : 0u);
        }
    }
    String large(std::string(1024 * 1024, 'a') + "tail");
    zend_string_hash_val(large.str());
    ASSERT_TRUE(typephp_try_substr_in_place(large, -4));
    EXPECT_EQ(large.toStdString(), "tail");
    EXPECT_EQ(large.data()[4], '\0');
    EXPECT_EQ(ZSTR_H(large.str()), 0u);
    ASSERT_TRUE(typephp_try_strrev_in_place(large));
    EXPECT_EQ(large.toStdString(), "liat");
}

TEST(string_assignment, trim_handles_default_and_literal_byte_sets) {
    const char *names[] = {"ltrim", "rtrim", "trim"};
    constexpr fn::TrimMask digits(UINT64_C(0x03ff000000000000), 0, 0, 0);
    for (int mode = 1; mode <= 3; ++mode) {
        for (const auto &input : {std::string(), std::string("  \t\n"), std::string("\0\v\fabc \r", 8),
                                  std::string("123abc42"), std::string(8200, ' ') + "abc"}) {
            for (bool custom : {false, true}) {
                String text(zend_string_init(input.data(), input.size(), false), Ctor::Move);
                const auto expected = custom ? call(names[mode - 1], {text, String("0..9")}).toStdString()
                                             : call(names[mode - 1], {text}).toStdString();
                const auto hash = zend_string_hash_val(text.str());
                ASSERT_TRUE(typephp_try_trim_in_place(text, mode, custom ? &digits : nullptr));
                EXPECT_EQ(text.toStdString(), expected);
                EXPECT_EQ(text.data()[text.length()], '\0');
                EXPECT_EQ(ZSTR_H(text.str()), expected == input ? hash : 0u);
            }
        }
    }
}

TEST(string_assignment, decode_unescape_and_reverse_match_zend_bytes) {
    const char *names[] = {"urldecode", "stripslashes", "strrev"};
    const auto operations = {typephp_try_urldecode_in_place, typephp_try_stripslashes_in_place,
                             typephp_try_strrev_in_place};
    int index = 0;
    for (auto operation : operations) {
        for (const auto &input : {std::string(), std::string("+"), std::string("%00+%fF%g1%2"), std::string("a\\"),
                                  std::string("a\0b\\0\\q\\\\", 9), std::string(4100, '\\'),
                                  std::string(ZEND_MM_PAGE_SIZE - 2 - _ZSTR_HEADER_SIZE, 'x') + "%21"}) {
            String text(zend_string_init(input.data(), input.size(), false), Ctor::Move);
            const auto expected = call(names[index], {text}).toStdString();
            zend_string_hash_val(text.str());
            GC_ADD_FLAGS(text.str(), IS_STR_VALID_UTF8);
            ASSERT_TRUE(operation(text));
            EXPECT_EQ(text.toStdString(), expected);
            EXPECT_EQ(text.data()[text.length()], '\0');
            if (expected != input) {
                EXPECT_EQ(ZSTR_H(text.str()), 0u);
                EXPECT_FALSE(ZSTR_IS_VALID_UTF8(text.str()));
            }
        }
        ++index;
    }
}

TEST(string_assignment, rejected_writes_preserve_shared_and_indirect_values) {
    auto reject = [](Variant &subject) {
        EXPECT_FALSE(typephp_try_substr_in_place(subject, 2));
        EXPECT_FALSE(typephp_try_trim_in_place(subject, 3));
        EXPECT_FALSE(typephp_try_urldecode_in_place(subject));
        EXPECT_FALSE(typephp_try_stripslashes_in_place(subject));
        EXPECT_FALSE(typephp_try_strrev_in_place(subject));
        EXPECT_FALSE((typephp_try_replace_in_place<1, true>(subject, String("a"), String("b"))));
    };
    String text(" A\\0+ "), copy(text);
    reject(text);
    EXPECT_EQ(copy.toStdString(), " A\\0+ ");
    Variant local(" A\\0+ "), view(local.ptr(), Ctor::Indirect), number(42);
    reject(view);
    auto ref = local.toReference();
    reject(ref);
    reject(number);
    String literal("a");
    reject(literal);
    EXPECT_EQ(local.toStdString(), " A\\0+ ");
}

TEST(string_assignment, fused_map_reads_original_bytes_before_overlapping_writes) {
    char table[257] = {};
    std::string bytes;
    for (int i = 0; i < 256; ++i) {
        bytes.push_back(static_cast<char>(i));
        table[i] = static_cast<char>(zend_tolower_ascii(i));
    }
    table['-'] = '_';
    table[0] = static_cast<char>(0xff);
    table[255] = '\0';
    const TypePhpByteMap map(table);
    ASSERT_EQ(map.base, TypePhpByteMap::Base::Table);
    const char *names[] = {"", "ltrim", "rtrim", "trim"};
    for (int mode = 0; mode <= 3; ++mode) {
        for (const auto &input : {std::string(), std::string(" \t\n"), " " + bytes + " -A ",
                                  std::string(8200, ' ') + "ABC-DE"}) {
            String text(zend_string_init(input.data(), input.size(), false), Ctor::Move);
            const auto trimmed = mode ? call(names[mode], {text}).toStdString() : input;
            const auto lowered = call("strtolower", {String(trimmed)});
            const auto expected = call("strtr", {lowered, String("-\0\xff", 3), String("_\xff\0", 3)}).toStdString();
            auto *buffer = text.str();
            zend_string_hash_val(buffer);
            GC_ADD_FLAGS(buffer, IS_STR_VALID_UTF8);
            ASSERT_TRUE(typephp_try_map_in_place(text, map, mode));
            EXPECT_EQ(text.toStdString(), expected);
            EXPECT_EQ(text.data()[text.length()], '\0');
            EXPECT_EQ(ZSTR_H(text.str()), 0u);
            EXPECT_FALSE(ZSTR_IS_VALID_UTF8(text.str()));
            if (input.size() < ZEND_MM_PAGE_SIZE) {
                EXPECT_EQ(text.str(), buffer);
            }
        }
    }
}

TEST(string_assignment, fused_map_trims_before_mapping_and_rejects_shared_input) {
    char table[257] = {};
    for (int i = 0; i < 256; ++i) {
        table[i] = static_cast<char>(i);
    }
    table['a'] = table['b'] = '0';
    const TypePhpByteMap map(table);
    constexpr fn::TrimMask digits(UINT64_C(0x03ff000000000000), 0, 0, 0);
    String text("123abc456");
    const auto hash = zend_string_hash_val(text.str());
    {
        String copy(text);
        EXPECT_FALSE(typephp_try_map_in_place(text, map, 3, &digits));
        EXPECT_EQ(copy.toStdString(), "123abc456");
        EXPECT_EQ(ZSTR_H(text.str()), hash);
    }
    ASSERT_TRUE(typephp_try_map_in_place(text, map, 3, &digits));
    EXPECT_EQ(text.toStdString(), "00c");
    Variant number(123);
    EXPECT_FALSE(typephp_try_map_in_place(number, map, 0));
    Variant view(text.ptr(), Ctor::Indirect);
    EXPECT_FALSE(typephp_try_map_in_place(view, map, 0));
    String literal("a");
    EXPECT_FALSE(typephp_try_map_in_place(literal, map, 0));
}

TEST(string_assignment, map_decomposition_preserves_dependencies_and_all_byte_values) {
    using Base = TypePhpByteMap::Base;
    for (auto base : {Base::Identity, Base::Lower, Base::Upper}) {
        for (bool swap : {false, true}) {
            char table[257] = {};
            std::string bytes;
            for (int i = 0; i < 256; ++i) {
                bytes.push_back(static_cast<char>(i));
                table[i] = static_cast<char>(base == Base::Lower ? zend_tolower_ascii(i)
                                         : base == Base::Upper ? zend_toupper_ascii(i) : i);
            }
            table[0] = static_cast<char>(255);
            table[255] = swap ? '\0' : '!';
            const TypePhpByteMap map(table);
            ASSERT_EQ(map.base, swap ? Base::Table : base);
            String text(std::string(8200, ' ') + bytes);
            constexpr fn::TrimMask spaces(UINT64_C(1) << 32, 0, 0, 0);
            ASSERT_TRUE(typephp_try_map_in_place(text, map, 1, &spaces));
            EXPECT_EQ(text.toStdString(), std::string(table, 256));
        }
    }
}

TEST(string_assignment, ordered_spans_use_each_slice_as_the_next_input) {
    const std::vector<Int> bounds{std::numeric_limits<Int>::min(), -7, -1, 0, 1, 5, 10, std::numeric_limits<Int>::max()};
    for (Int offset : bounds) {
        for (Int length : bounds) {
            String text(" \0 12 abc \0d  \t", 15);
            auto *buffer = text.str();
            const auto hash = zend_string_hash_val(buffer);
            const auto trimmed = call("trim", {text});
            const auto slice = call("substr", {trimmed, Variant(offset), Variant(length)});
            const auto tail = call("substr", {slice, Variant(-5)});
            const auto expected = call("rtrim", {tail}).toStdString();
            ASSERT_TRUE(typephp_try_string_chain_in_place(text, nullptr, TypePhpTrimSpan{3},
                TypePhpSubstrSpan{offset, length}, TypePhpSubstrSpan{-5}, TypePhpTrimSpan{2}));
            EXPECT_EQ(text.str(), buffer);
            EXPECT_EQ(text.toStdString(), expected);
            EXPECT_EQ(text.data()[text.length()], '\0');
            EXPECT_NE(hash, 0u);
            EXPECT_EQ(ZSTR_H(text.str()), 0u);
        }
    }
    String text("abcde");
    const auto hash = zend_string_hash_val(text.str());
    ASSERT_TRUE(typephp_try_string_chain_in_place(text, nullptr, TypePhpTrimSpan{3}, TypePhpSubstrSpan{0}));
    EXPECT_EQ(ZSTR_H(text.str()), hash);
    String shared(text);
    EXPECT_FALSE(typephp_try_string_chain_in_place(text, nullptr, TypePhpSubstrSpan{1}, TypePhpSubstrSpan{1}));
    EXPECT_EQ(shared.toStdString(), "abcde");
    EXPECT_EQ(text.str(), shared.str());
}

TEST(string_assignment, mapped_trim_and_slice_compact_only_the_final_span) {
    // '-' is mapped to space before trim. The later 'x' to '-' replacement
    // must not make the original 'x' trimmable.
    constexpr fn::TrimMask edges((UINT64_C(1) << 32) | (UINT64_C(1) << 45), 0, 0, 0);
    for (bool general : {false, true}) {
        char table[257] = {};
        for (int i = 0; i < 256; ++i) {
            table[i] = static_cast<char>(i);
        }
        table['-'] = ' ';
        table['x'] = '-';
        if (general) {
            table['a'] = '!';
        }
        const TypePhpByteMap map(table);
        for (const auto &input : {std::string("----"), std::string(" x-a-x "), std::string(8200, '-') + "xy-ax--"}) {
            String text(input);
            const auto mapped = call("str_replace", {String("-"), String(" "), text});
            const auto trimmed = call("trim", {mapped, String(" ")});
            const auto sliced = call("substr", {trimmed, Variant(0), Variant(-1)});
            const auto expected = call("strtr", {sliced, String("xa"), String(general ? "-!" : "-a")}).toStdString();
            zend_string_hash_val(text.str());
            GC_ADD_FLAGS(text.str(), IS_STR_VALID_UTF8);
            ASSERT_TRUE(typephp_try_string_chain_in_place(text, &map, TypePhpTrimSpan{3, &edges}, TypePhpSubstrSpan{0, -1}));
            EXPECT_EQ(text.toStdString(), expected);
            EXPECT_EQ(text.data()[text.length()], '\0');
            EXPECT_EQ(ZSTR_H(text.str()), 0u);
            EXPECT_FALSE(ZSTR_IS_VALID_UTF8(text.str()));
        }
    }
}

TEST(string_assignment, chained_replacements_validate_all_inputs_before_any_write) {
    String text("  old-old  "), from("old"), to("new"), shortValue("x"), empty("");
    auto *original = text.str();
    const auto hash = zend_string_hash_val(original);
    GC_ADD_FLAGS(original, IS_STR_VALID_UTF8);
    const auto first = TypePhpReplaceSpan<3>{from, to};
    auto reject = [&](const auto &last) {
        EXPECT_FALSE(typephp_try_string_chain_in_place(text, nullptr, TypePhpTrimSpan{3}, first, last));
        EXPECT_EQ(text.str(), original);
        EXPECT_EQ(text.toStdString(), "  old-old  ");
        EXPECT_EQ(ZSTR_H(original), hash);
        EXPECT_TRUE(ZSTR_IS_VALID_UTF8(original));
    };
    reject(TypePhpReplaceSpan<0>{to, shortValue});
    reject(TypePhpReplaceSpan<0, true>{empty, empty});
    reject(TypePhpReplaceSpan<2>{to, from});
    reject(TypePhpReplaceSpan<0>{text, text});
    String other("01234567890");
    reject(TypePhpReplaceSpan<0>{text, other});
    reject(TypePhpReplaceSpan<0>{other, text});
    String shared(text);
    reject(TypePhpReplaceSpan<3>{to, from});
    EXPECT_EQ(shared.toStdString(), "  old-old  ");
}

TEST(string_assignment, replacements_search_only_the_current_span_and_observe_previous_writes) {
    String aa("aa"), ab("ab"), target("XY"), binary("A\0", 2), bytes("\0b", 2);
    for (const auto &source : {std::string("aaaaaaa"), std::string(" aAABaA "), std::string(" A\0a\0A\0 ", 8),
                               std::string(8200, ' ') + "aaaaaa"}) {
        for (Int length : {-1, 0, 1, 2, 3, 5, 20}) {
            String text(source);
            const auto trimmed = call("ltrim", {text}).toStdString();
            const auto slice = call("substr", {String(trimmed), Variant(1), Variant(length)});
            const auto first = call("str_replace", {aa, ab, slice});
            const auto second = call("str_ireplace", {ab, target, first});
            const auto expected = call("str_ireplace", {binary, bytes, second}).toStdString();
            ASSERT_TRUE(typephp_try_string_chain_in_place(text, nullptr, TypePhpTrimSpan{1},
                TypePhpSubstrSpan{1, length}, TypePhpReplaceSpan<2>{aa, ab},
                TypePhpReplaceSpan<0, true>{ab, target}, TypePhpReplaceSpan<2, true>{binary, bytes}));
            EXPECT_EQ(text.toStdString(), expected);
            EXPECT_EQ(text.data()[text.length()], '\0');
        }
    }
}

TEST(string_assignment, maps_and_dynamic_replacements_run_in_order_on_the_same_buffer) {
    char lower[257] = {}, translate[257] = {};
    for (int i = 0; i < 256; ++i) {
        lower[i] = static_cast<char>(zend_tolower_ascii(i));
        translate[i] = static_cast<char>(i);
    }
    translate['X'] = 'Y';
    translate['Y'] = 'X';
    const TypePhpByteMap before(lower), after(translate);
    String text("!ABab!"), from("ab"), to("XY");
    auto *buffer = text.str();
    zend_string_hash_val(buffer);
    GC_ADD_FLAGS(buffer, IS_STR_VALID_UTF8);
    ASSERT_TRUE(typephp_try_string_chain_in_place(text, &after, TypePhpSubstrSpan{1, -1},
        TypePhpMapSpan{before}, TypePhpReplaceSpan<0>{from, to}));
    EXPECT_EQ(text.str(), buffer);
    EXPECT_EQ(text.toStdString(), "YXYX");
    EXPECT_EQ(ZSTR_H(buffer), 0u);
    EXPECT_FALSE(ZSTR_IS_VALID_UTF8(buffer));

    String padded("aaOKaa"), edges("aa"), spaces("  ");
    ASSERT_TRUE(typephp_try_string_chain_in_place(padded, nullptr, TypePhpReplaceSpan<2>{edges, spaces},
        TypePhpTrimSpan{3}));
    EXPECT_EQ(padded.toStdString(), "OK");
}

TEST(string_assignment, adjacent_matches_stop_at_the_slice_end_and_resume_after_gaps) {
    String from("aaa"), to("baa");
    for (Int tail = 0; tail <= 5; ++tail) {
        String text("!aaaaaaXaaaaaaaa");
        const auto slice = call("substr", {text, Variant(1), Variant(15 - tail)});
        const auto expected = call("str_replace", {from, to, slice}).toStdString();
        ASSERT_TRUE(typephp_try_string_chain_in_place(text, nullptr, TypePhpSubstrSpan{1, 15 - tail},
            TypePhpReplaceSpan<3>{from, to}));
        EXPECT_EQ(text.toStdString(), expected);
    }
}

TEST(string_assignment, small_tables_handle_sparse_hits_without_cascading_writes) {
    char table[257] = {};
    for (size_t i = 0; i < 256; ++i) {
        table[i] = static_cast<char>(i);
    }
    const std::string keys("ab\0\xff-:?!", 8), values("bc\xff\0____", 8);
    for (size_t i = 0; i < keys.size(); ++i) {
        table[static_cast<unsigned char>(keys[i])] = values[i];
    }
    const TypePhpByteMap map(table);
    ASSERT_EQ(map.base, TypePhpByteMap::Base::Table);
    ASSERT_EQ(map.count, 8u);
    for (size_t size : {511, 512, 513, 8192}) {
        for (const auto &hits : {std::string(), std::string("a"), std::string("\xff", 1), std::string("\0", 1),
                                 std::string("aa"), std::string("ba"), keys}) {
            std::string input(size, 'x');
            input.replace(size - hits.size(), hits.size(), hits);
            String text(input);
            const auto expected = call("strtr", {text, String(keys), String(values)}).toStdString();
            auto *original = text.str();
            const auto hash = zend_string_hash_val(original);
            GC_ADD_FLAGS(original, IS_STR_VALID_UTF8);
            ASSERT_TRUE(typephp_try_string_chain_in_place(text, &map));
            EXPECT_EQ(text.str(), original);
            EXPECT_EQ(text.toStdString(), expected);
            EXPECT_EQ(text.data()[size], '\0');
            if (hits.empty() && size >= 512) {
                EXPECT_EQ(ZSTR_H(original), hash);
                EXPECT_TRUE(ZSTR_IS_VALID_UTF8(original));
            } else {
                EXPECT_EQ(ZSTR_H(original), 0u);
                EXPECT_FALSE(ZSTR_IS_VALID_UTF8(original));
            }
        }
    }
    // A sparse first block must not be mapped twice if the next block
    // switches to the dense loop. The first 'a' must remain 'b'.
    for (size_t count : {15, 16, 17, 256}) {
        std::string input(8193, 'x');
        input[4095] = 'a';
        input.replace(4096, count, count, 'a');
        input.back() = 'b';
        String text(input);
        const auto expected = call("strtr", {text, String(keys), String(values)}).toStdString();
        ASSERT_TRUE(typephp_try_string_chain_in_place(text, &map));
        EXPECT_EQ(text.toStdString(), expected);
    }
}

TEST(string_assignment, table_maps_respect_trim_offsets_and_the_ninth_changed_byte) {
    char table[257] = {};
    for (size_t i = 0; i < 256; ++i) {
        table[i] = static_cast<char>(i);
    }
    for (char key = 'a'; key <= 'h'; ++key) {
        table[static_cast<unsigned char>(key)] = '_';
    }
    const TypePhpByteMap map(table);
    const std::string padding(1024, 'x');
    String text(" a" + padding + " ");
    ASSERT_TRUE(typephp_try_string_chain_in_place(text, &map, TypePhpTrimSpan{3}));
    EXPECT_EQ(text.toStdString(), "_" + padding);
    String sliced("a" + padding + "ba");
    ASSERT_TRUE(typephp_try_string_chain_in_place(sliced, nullptr, TypePhpSubstrSpan{1, -1}, TypePhpMapSpan{map}));
    EXPECT_EQ(sliced.toStdString(), padding + "_");
    table['i'] = '_';
    const TypePhpByteMap larger(table);
    ASSERT_EQ(larger.count, 0u);
    String ninth(padding + "i");
    ASSERT_TRUE(typephp_try_string_chain_in_place(ninth, &larger));
    EXPECT_EQ(ninth.toStdString(), padding + "_");
}

TEST(string_assignment, value_chain_preserves_shared_and_exclusive_input) {
    char table[257] = {};
    for (int i = 0; i < 256; ++i) {
        table[i] = static_cast<char>(zend_tolower_ascii(i));
    }
    table['-'] = '_';
    const TypePhpByteMap map(table);
    for (const std::string &bytes : {std::string(" A-B "), std::string(" A\0-B ", 6), std::string("  "),
                                     std::string(" A "), std::string(16384, ' ') + "B-X"}) {
        String input(bytes);
        auto *buffer = input.str();
        const auto hash = zend_string_hash_val(buffer);
        GC_ADD_FLAGS(buffer, IS_STR_VALID_UTF8);
        const auto expected = call("str_replace", {String("-"), String("_"),
            call("strtolower", {call("trim", {input})})}).toStdString();
        auto check = [&]() {
            auto output = typephp_string_chain(input, nullptr, &map, TypePhpTrimSpan{3});
            EXPECT_EQ(output.toStdString(), expected);
            EXPECT_EQ(output.data()[output.length()], '\0');
            EXPECT_EQ(input.str(), buffer);
            EXPECT_EQ(input.toStdString(), bytes);
            EXPECT_EQ(ZSTR_H(buffer), hash);
            EXPECT_TRUE(ZSTR_IS_VALID_UTF8(buffer));
        };
        check();
        String saved(input);
        check();
        EXPECT_EQ(saved.toStdString(), bytes);
    }
    for (const auto &bytes : {"lower", "lower-case", "ABC", "ABC-DEF", "-", " "}) {
        String input(bytes);
        const auto hash = zend_string_hash_val(input.str());
        auto output = typephp_string_chain(input, nullptr, &map);
        auto expected = call("str_replace", {String("-"), String("_"), call("strtolower", {input})});
        EXPECT_EQ(output.toStdString(), expected.toStdString());
        EXPECT_EQ(output.str() == input.str(), output.toStdString() == bytes);
        EXPECT_EQ(input.toStdString(), bytes);
        EXPECT_EQ(ZSTR_H(input.str()), hash);
    }
    String interned("x-y", 3, true);
    auto result = typephp_string_chain(interned, nullptr, &map);
    EXPECT_EQ(result.toStdString(), "x_y");
    EXPECT_EQ(interned.toStdString(), "x-y");
}

TEST(string_assignment, value_chain_slices_before_writing_and_preserves_read_only_aliases) {
    String input("abba"), from("ab"), to("XY"), letter("b"), upper("B");
    int calls = 0;
    auto fallback = [&]() { ++calls; return String("fallback"); };
    const auto copy = typephp_string_chain(input, nullptr, nullptr, TypePhpSubstrSpan{0}, TypePhpTrimSpan{3});
    EXPECT_EQ(copy.str(), input.str());
    const auto aliased = typephp_string_chain(input, fallback, nullptr,
        TypePhpReplaceSpan<2>{from, to}, TypePhpReplaceSpan<0>{String("XYba"), input});
    EXPECT_EQ(aliased.toStdString(), "abba");
    const auto one = typephp_string_chain(input, fallback, nullptr,
        TypePhpSubstrSpan{1, 1}, TypePhpReplaceSpan<0>{letter, upper});
    EXPECT_EQ(one.toStdString(), "B");
    EXPECT_EQ(letter.toStdString(), "b");
    const auto empty = typephp_string_chain(input, fallback, nullptr,
        TypePhpSubstrSpan{99}, TypePhpReplaceSpan<0>{letter, upper});
    EXPECT_TRUE(empty.empty());
    EXPECT_EQ(calls, 0);
    const auto mismatch = typephp_string_chain(input, fallback, nullptr,
        TypePhpReplaceSpan<2>{from, to}, TypePhpReplaceSpan<0>{from, letter});
    EXPECT_EQ(mismatch.toStdString(), "fallback");
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(input.toStdString(), "abba");
}

TEST(string_assignment, value_chain_applies_maps_before_and_after_multi_byte_matches) {
    char lower[257] = {}, swap[257] = {};
    for (int i = 0; i < 256; ++i) {
        lower[i] = static_cast<char>(zend_tolower_ascii(i));
        swap[i] = static_cast<char>(i);
    }
    swap['X'] = 'Y';
    swap['Y'] = 'X';
    const TypePhpByteMap before(lower), after(swap);
    String input("!ABaB!"), from("ab"), to("XY");
    auto output = typephp_string_chain(input, nullptr, &after, TypePhpSubstrSpan{1, -1}, TypePhpMapSpan{before},
        TypePhpReplaceSpan<2>{from, to}, TypePhpSubstrSpan{1, -1});
    EXPECT_EQ(output.toStdString(), "XY");
    EXPECT_EQ(input.toStdString(), "!ABaB!");
    auto direct = typephp_string_chain(to, nullptr, &after);
    EXPECT_EQ(direct.toStdString(), "YX");
    EXPECT_EQ(to.toStdString(), "XY");
    const std::string bytes = std::string(8192, 'a') + "END";
    String longInput(bytes), spaces("  ");
    auto trimmed = typephp_string_chain(longInput, nullptr, nullptr, TypePhpReplaceSpan<2>{String("aa"), spaces},
        TypePhpTrimSpan{3});
    EXPECT_EQ(trimmed.toStdString(), "END");
    EXPECT_EQ(trimmed.data()[3], '\0');
    EXPECT_EQ(longInput.toStdString(), bytes);
}
