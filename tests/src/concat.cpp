#include "phpx_test.h"
#include "phpx_helper.h"
#include <limits>
using namespace php;

TEST(concat_fast, integral_conversion_matches_php_and_keeps_other_overloads) {
    for (Int value : {std::numeric_limits<Int>::min(), std::numeric_limits<Int>::max(), Int(-1024), Int(-1), Int(0), Int(1), Int(9), Int(10), Int(1000000)}) {
        auto result = toString(value);
        EXPECT_TRUE(result.equals(call("strval", {value})));
    }
    auto large = std::numeric_limits<unsigned long long>::max();
    EXPECT_TRUE(toString(large).equals(Variant(large).toString()));
    EXPECT_STREQ(toString(true).toCString(), "1");
    EXPECT_STREQ(toString(false).toCString(), "");
    EXPECT_STREQ(toString(1.25).toCString(), "1.25");
    EXPECT_STREQ(toString(-0.0).toCString(), "-0");
    EXPECT_STREQ(toString(std::numeric_limits<double>::infinity()).toCString(), "INF");
    EXPECT_STREQ(toString(nullptr).toCString(), "");
}

TEST(concat_fast, binary_bytes_empty_strings_and_reference_values_keep_ownership) {
    String left("a\0b", 3), right("c\0d", 3);
    auto result = concat({left, right});
    ASSERT_EQ(result.length(), 6u);
    EXPECT_EQ(memcmp(result.data(), "a\0bc\0d", 6), 0);
    result.append("changed");
    EXPECT_EQ(left.length(), 3u);
    EXPECT_EQ(right.length(), 3u);
    auto empty_left = concat({empty_string, right});
    empty_left.append("!");
    EXPECT_EQ(right.length(), 3u);
    EXPECT_EQ(concat({left, empty_string}).length(), 3u);
    EXPECT_TRUE(concat({empty_string, empty_string}).empty());
    Variant value("old");
    auto reference = value.toReference();
    auto snapshot = concat({reference, "tail"});
    value = "new";
    EXPECT_STREQ(snapshot.data(), "oldtail");
    EXPECT_STREQ(value.toCString(), "new");
    EXPECT_STREQ(concat({-23, false}).data(), "-23");
    EXPECT_STREQ(concat({true, 1.25}).data(), "11.25");
}

TEST(concat_fast, conversion_order_exception_cleanup_and_frame_restoration) {
    eval(R"PHP(
        $GLOBALS['concat_fast_events'] = '';
        class ConcatFastFirst { public function __toString(): string {
            $GLOBALS['concat_fast_events'] .= 'a'; return str_repeat('x', 1024);
        }}
        class ConcatFastSecond { public function __toString(): string {
            $GLOBALS['concat_fast_events'] .= 'b'; return 'end';
        }}
        class ConcatFastFailure { public function __toString(): string {
            throw new RuntimeException('concat failure');
        }}
    )PHP");
    auto first = newObject("ConcatFastFirst");
    auto second = newObject("ConcatFastSecond");
    auto failure = newObject("ConcatFastFailure");
    EXPECT_EQ(concat({first, second}).length(), 1027u);
    EXPECT_STREQ(global("concat_fast_events").toCString(), "ab");
    auto *frame = EG(current_execute_data);
    try_call([&]() { concat({failure, second}); }, "concat failure");
    EXPECT_EQ(EG(current_execute_data), frame);
    EXPECT_STREQ(global("concat_fast_events").toCString(), "ab");
    for (int index = 0; index < 100; ++index) {
        try_call([&]() { concat({first, failure}); }, "concat failure");
        EXPECT_EQ(EG(current_execute_data), frame);
    }
}

TEST(concat_fast, integer_conversion_preserves_pending_exception_and_releases_result) {
    zend_throw_exception(zend_ce_exception, "pending conversion", 0);
    try_call([]() { toString(std::numeric_limits<Int>::max()); }, "pending conversion");
    EXPECT_EQ(EG(exception), nullptr);
    EXPECT_STREQ(toString(Int(42)).data(), "42");
}
