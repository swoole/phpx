#include "phpx_test.h"
#include "std/string.h"
#include <string>
#include <vector>

using namespace php;

namespace {
std::vector<std::string> trimInputs() {
    const std::string padding(" \t\n\r\v\0", 6);
    std::vector<std::string> inputs{"", " ", padding, "\f", "AbC", "lowercase", "UPPERCASE", "\xc3\xa9\xc3\x89"};
    for (unsigned int byte = 0; byte < 256; ++byte) {
        const std::string c(1, static_cast<char>(byte));
        inputs.push_back(c);
        inputs.push_back(c + "AbC" + c);
        inputs.push_back(padding + c + "AbC" + c + padding);
    }
    for (size_t size : {7, 8, 15, 16, 31, 32, 63, 64, 256, 8192}) {
        inputs.push_back(std::string(size, ' '));
        inputs.push_back(std::string(size, 'a'));
        inputs.push_back(std::string(size, 'A'));
        inputs.push_back(padding + std::string(size, 'a') + "B" + padding);
        inputs.push_back(padding + std::string(size, 'A') + padding);
        inputs.push_back(padding + std::string(size, '\0') + padding);
    }
    return inputs;
}
}  // namespace

TEST(string_trim, consumers_match_php_for_all_bytes_and_vector_boundaries) {
    for (const auto &text : trimInputs()) {
        String source(text);
        auto *storage = source.str();
        const auto refs = GC_REFCOUNT(storage);
        for (int mode : {1, 2, 3}) {
            const char *name = mode == 1 ? "ltrim" : (mode == 2 ? "rtrim" : "trim");
            String trimmed(call(name, {source}));
            EXPECT_EQ(fn::trimLength(source, mode), static_cast<Int>(trimmed.length()));
            for (bool upper : {false, true}) {
                String expected(call(upper ? "strtoupper" : "strtolower", {trimmed}));
                auto actual = fn::trimCase(source, mode, upper);
                EXPECT_EQ(actual.toStdString(), expected.toStdString())
                    << "mode=" << mode << " upper=" << upper << " len=" << text.size();
            }
        }
        EXPECT_EQ(source.str(), storage);
        EXPECT_EQ(GC_REFCOUNT(storage), refs);
        EXPECT_EQ(source.toStdString(), text);
    }
}

TEST(string_trim, identity_and_trimmed_outputs_own_their_storage_and_preserve_cow) {
    for (const auto &text : {"abc", " abc ", "ABC", " ABC "}) {
        String source(text);
        String alias(source);
        auto result = fn::trimCase(source, 3, false);
        EXPECT_TRUE(result.equals("abc"));
        result.offsetSet(0, Variant("Z"));
        EXPECT_TRUE(result.equals("Zbc"));
        EXPECT_EQ(source.toStdString(), text);
        EXPECT_EQ(alias.toStdString(), text);
    }
}

TEST(string_trim, compiled_masks_match_native_php_in_all_three_modes) {
    constexpr fn::TrimMask extremes(UINT64_C(1), 0, 0, UINT64_C(1) << 63);
    static_assert(extremes.bytes[0] == 1 && extremes.bytes[255] == 1 && extremes.bytes[1] == 0);
    const std::vector<std::string> masks{
        "", "[]", "#", "0..9", "a..zA..Z", "...z", std::string("\0..\xff", 4), std::string("\0\xff", 2), "\x80..\xff"};
    for (const auto &characters : masks) {
        String mask_string(characters);
        uint64_t words[4] = {};
        for (unsigned int byte = 0; byte < 256; ++byte) {
            String one(std::string(1, static_cast<char>(byte)));
            if (String(call("trim", {one, mask_string})).empty()) {
                words[byte >> 6] |= UINT64_C(1) << (byte & 63);
            }
        }
        const fn::TrimMask mask(words[0], words[1], words[2], words[3]);
        for (const auto &text : trimInputs()) {
            String source(text);
            auto *storage = source.str();
            const auto refs = GC_REFCOUNT(storage);
            for (int mode : {1, 2, 3}) {
                const char *name = mode == 1 ? "ltrim" : (mode == 2 ? "rtrim" : "trim");
                String trimmed(call(name, {source, mask_string}));
                EXPECT_EQ(fn::trimLength(source, mode, mask), static_cast<Int>(trimmed.length()));
                for (bool upper : {false, true}) {
                    String expected(call(upper ? "strtoupper" : "strtolower", {trimmed}));
                    auto actual = fn::trimCase(source, mode, upper, mask);
                    EXPECT_EQ(actual.toStdString(), expected.toStdString());
                }
            }
            EXPECT_EQ(source.str(), storage);
            EXPECT_EQ(GC_REFCOUNT(storage), refs);
            EXPECT_EQ(source.toStdString(), text);
        }
    }
    constexpr fn::TrimMask brackets(0, (UINT64_C(1) << 27) | (UINT64_C(1) << 29), 0, 0);
    String source("[AbC]"), alias(source);
    auto result = fn::trimCase(source, 3, false, brackets);
    result.offsetSet(0, Variant("Z"));
    EXPECT_TRUE(result.equals("Zbc"));
    EXPECT_TRUE(source.equals("[AbC]"));
    EXPECT_TRUE(alias.equals("[AbC]"));
}
