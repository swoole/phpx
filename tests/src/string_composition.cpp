#include "phpx_test.h"
#include "std/string.h"
#include <limits>
#include <string>
#include <vector>

using namespace php;

namespace {
struct CompositionOutcome {
    std::string value, error;
    bool operator==(const CompositionOutcome &other) const {
        return value == other.value && error == other.error;
    }
};
template <typename Operation>
CompositionOutcome observeComposition(Operation operation) {
    CompositionOutcome result;
    Variant value;
    try {
        value = operation();
    } catch (zend_object *) {
        auto error = catchException();
        result.error = std::string(ZSTR_VAL(error.ce()->name)) + ":" + error.call("getMessage").toStdString();
    }
    result.value = call("serialize", {value}).toStdString();
    EXPECT_EQ(EG(exception), nullptr);
    return result;
}
std::vector<std::string> shortInputs() {
    std::vector<std::string> all{std::string{}};
    std::vector<std::string> previous{std::string{}};
    for (int length = 1; length <= 4; ++length) {
        std::vector<std::string> next;
        for (const auto &prefix : previous) {
            for (char byte : {'a', 'b', '\0'}) {
                next.push_back(prefix + byte);
            }
        }
        all.insert(all.end(), next.begin(), next.end());
        previous = std::move(next);
    }
    all.push_back(std::string(8192, 'a') + "b");
    all.push_back(std::string(8192, 'a'));
    all.push_back("\xc3\xa9::\xc3\xa9");
    return all;
}
}  // namespace

TEST(string_composition, counts_match_native_explode_for_binary_overlaps_and_extreme_limits) {
    const std::vector<std::string> separators{
        "", "a", "b", std::string(1, '\0'), "aa", "ab", "aba", std::string("\0a", 2), "missing"};
    for (const auto &text : shortInputs()) {
        String source(text);
        for (const auto &delimiter : separators) {
            String separator(delimiter);
            for (Int limit :
                 {ZEND_LONG_MIN, Int{-99}, Int{-3}, Int{-1}, Int{0}, Int{1}, Int{2}, Int{4}, ZEND_LONG_MAX}) {
                auto native = observeComposition(
                    [&]() -> Variant { return Variant(Array(call("explode", {separator, source, limit})).count()); });
                auto fused = observeComposition(
                    [&]() -> Variant { return Variant(fn::explodeCount(separator, source, limit)); });
                EXPECT_TRUE(native == fused)
                    << "len=" << text.size() << " delimiter=" << delimiter.size() << " limit=" << limit;
            }
        }
    }
}

TEST(string_composition, joins_match_native_split_then_join_and_preserve_cow) {
    const std::vector<std::string> separators{
        "", "a", "b", std::string(1, '\0'), "aa", "ab", "aba", std::string("\0a", 2), "missing"};
    const std::vector<std::string> glues{"", ",", "ab", std::string(1, '\0'), "long replacement"};
    for (const auto &text : shortInputs()) {
        String source(text);
        auto *storage = source.str();
        const auto refs = GC_REFCOUNT(storage);
        for (const auto &delimiter : separators) {
            String separator(delimiter);
            for (const auto &replacement : glues) {
                String glue(replacement);
                const auto glue_refs = GC_REFCOUNT(glue.str());
                // Keep the reference call's arguments in separate full expressions:
                // GCC can leak a partially initialized nested ArgList on exceptions.
                auto native = observeComposition([&] {
                    auto parts = call("explode", {separator, source});
                    return call("implode", {glue, parts});
                });
                EXPECT_EQ(GC_REFCOUNT(glue.str()), glue_refs);
                auto fused = observeComposition([&]() -> Variant { return fn::explodeJoin(glue, separator, source); });
                EXPECT_EQ(GC_REFCOUNT(glue.str()), glue_refs);
                EXPECT_TRUE(native == fused)
                    << "len=" << text.size() << " delimiter=" << delimiter.size() << " glue=" << replacement.size();
            }
        }
        EXPECT_EQ(source.str(), storage);
        EXPECT_EQ(GC_REFCOUNT(storage), refs);
        EXPECT_EQ(source.toStdString(), text);
    }
    String source("a/b/c"), separator("/"), identical("/");
    auto joined = fn::explodeJoin(identical, separator, source);
    joined.offsetSet(0, Variant("Z"));
    EXPECT_TRUE(source.equals("a/b/c"));
    EXPECT_TRUE(joined.equals("Z/b/c"));
}
