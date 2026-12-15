#include "phpx_test.h"
#include "std/string.h"
#include "std/hash.h"
#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace php;
namespace {
Variant lengthValue(std::optional<Int> length) {
    return length ? Variant(*length) : Variant(nullptr);
}
String sliced(const String &source, Int offset, std::optional<Int> length) {
    return String(call("substr", {source, Variant(offset), lengthValue(length)}));
}
}  // namespace

TEST(string_contexts, slice_trim_and_case_match_php_at_all_bounds_and_bytes) {
    std::string bytes;
    for (int i = 0; i < 256; ++i) {
        bytes.push_back(static_cast<char>(i));
    }
    const std::vector<std::string> sources{"", "  AbC ", std::string("\0AbC\0", 5), "[]AbC[]", bytes};
    const std::vector<Int> offsets{std::numeric_limits<Int>::min(), -7, -1, 0, 1, 7, std::numeric_limits<Int>::max()};
    const std::vector<std::optional<Int>> lengths{
        std::nullopt, std::numeric_limits<Int>::min(), -2, 0, 1, 7, std::numeric_limits<Int>::max()};
    for (const auto &text : sources) {
        String source(text);
        for (auto offset : offsets) {
            for (auto length : lengths) {
                const auto part = sliced(source, offset, length);
                for (int mode : {1, 2, 3}) {
                    const char *name = mode == 1 ? "ltrim" : mode == 2 ? "rtrim" : "trim";
                    EXPECT_EQ(fn::substrTrim(source, offset, length, mode).toStdString(),
                              call(name, {part}).toStdString());
                    fn::TrimMask mask(0, 0, 0, 0);
                    mask.bytes['['] = mask.bytes[']'] = 1;
                    EXPECT_EQ(fn::substrTrim(source, offset, length, mode, &mask).toStdString(),
                              call(name, {part, Variant("[]")}).toStdString());
                    fn::TrimMask empty(0, 0, 0, 0);
                    EXPECT_EQ(fn::substrTrim(source, offset, length, mode, &empty).toStdString(),
                              call(name, {part, Variant("")}).toStdString());
                }
                for (bool upper : {false, true}) {
                    EXPECT_EQ(fn::substrCase(source, offset, length, upper).toStdString(),
                              call(upper ? "strtoupper" : "strtolower", {part}).toStdString());
                }
                EXPECT_EQ(source.toStdString(), text);
            }
        }
    }
}

TEST(string_contexts, slice_replace_matches_php_for_empty_binary_and_overlapping_patterns) {
    const std::vector<std::string> sources{"", "aaaab", std::string("a\0b\0c", 5), "\"a\"\"b\""};
    for (const auto &text : sources) {
        for (const auto &find : std::vector<std::string>{"", "a", "aa", std::string("\0", 1), "\"\""}) {
            for (const auto &replace : std::vector<std::string>{"", "X", "XYZ"}) {
                String source(text), search(find), replacement(replace);
                for (Int offset : {Int{-99}, Int{-2}, Int{0}, Int{2}, Int{99}}) {
                    for (auto length : std::vector<std::optional<Int>>{std::nullopt, -1, 0, 2, 99}) {
                        const auto part = sliced(source, offset, length);
                        EXPECT_EQ(fn::substrReplace(search, replacement, source, offset, length).toStdString(),
                                  call("str_replace", {search, replacement, part}).toStdString());
                    }
                }
            }
        }
    }
}

TEST(string_contexts, byte_counts_and_expansion_match_php_across_block_boundaries) {
    std::string bytes;
    for (int i = 0; i < 256; ++i) {
        bytes.push_back(static_cast<char>(i));
    }
    const String replacement(std::string("x\0y", 3));
    for (int length : {0, 1, 15, 16, 17, 31, 32, 33, 255, 256, 257, 4097}) {
        const auto text = bytes.substr(0, length) + std::string(length, '\xff');
        String source(text);
        for (int i = 0; i < 256; ++i) {
            const char byte = static_cast<char>(i);
            const String needle(std::string(1, byte));
            EXPECT_EQ(php::detail::countSubstring(source.str(), needle),
                      call("substr_count", {source, needle}).toInt());
            EXPECT_EQ(php::detail::expandByte(source.str(), byte, replacement).toStdString(),
                      call("str_replace", {needle, replacement, source}).toStdString());
        }
        EXPECT_EQ(source.toStdString(), text);
    }
}

TEST(string_contexts, key_join_preserves_integer_string_order_holes_and_input) {
    const std::vector<const char *> sources{"return [];",
                                            "return [1,2,3];",
                                            "return ['x'=>1,'y'=>2];",
                                            "return [-7=>1,PHP_INT_MIN=>2,PHP_INT_MAX=>3,'key'=>4];",
                                            "return (function(){ $a=[1,2,3];unset($a[1]);return $a;})();",
                                            "return get_mangled_object_vars((object)['0'=>1,'1'=>2]);"};
    for (auto code : sources) {
        for (auto glue : std::vector<std::string>{"", ", ", std::string("\0", 1)}) {
            Array source(eval(code));
            String separator(glue);
            const auto before = call("serialize", {source}).toStdString();
            Array keys(call("array_keys", {source}));
            EXPECT_EQ(fn::implodeKeys(separator, source).toStdString(),
                      call("implode", {separator, keys}).toStdString());
            EXPECT_EQ(call("serialize", {source}).toStdString(), before);
        }
    }
}

TEST(string_contexts, segmented_digests_match_every_available_algorithm_in_binary_and_hex) {
    const std::vector<std::string> inputs{"", "abc", std::string("a\0b", 3), std::string(4097, 'x')};
    Array algorithms(call("hash_algos"));
    for (const auto &text : inputs) {
        String a(text), b("tail"), c(std::string("\0x", 2));
        String joined(text + "tail" + std::string("\0x", 2));
        for (bool raw : {false, true}) {
            EXPECT_EQ(fn::md5Parts({&a, &b, &c}, raw).toStdString(), call("md5", {joined, Variant(raw)}).toStdString());
            EXPECT_EQ(fn::sha1Parts({&a, &b, &c}, raw).toStdString(),
                      call("sha1", {joined, Variant(raw)}).toStdString());
            for (const auto &entry : algorithms) {
                String algorithm(entry.value);
                EXPECT_EQ(fn::hashParts(algorithm, {a, b, c}, raw).toStdString(),
                          call("hash", {algorithm, joined, Variant(raw)}).toStdString())
                    << algorithm.toStdString();
            }
        }
    }
}
