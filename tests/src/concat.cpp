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

TEST(integer_concat, both_orders_match_php_formatting_with_binary_and_empty_strings) {
    for (Int value : {std::numeric_limits<Int>::min(), std::numeric_limits<Int>::max(), Int(-1024), Int(-1), Int(0), Int(1), Int(9), Int(10), Int(1000000)}) {
        auto digits = call("strval", {value}).toStdString();
        for (const std::string prefix : {std::string(), std::string("head"), std::string("a\0b", 3), std::string("\xff\xfe", 2)}) {
            String string(prefix);
            EXPECT_EQ(concat({string, value}).toStdString(), prefix + digits);
            EXPECT_EQ(concat({value, string}).toStdString(), digits + prefix);
            EXPECT_EQ(Variant(string).concat(Variant(value)).toStdString(), prefix + digits);
            EXPECT_EQ(Variant(value).concat(Variant(string)).toStdString(), digits + prefix);
        }
    }
}

TEST(integer_concat, ownership_references_and_utf8_flags_are_preserved) {
    String prefix("prefix");
    GC_ADD_FLAGS(prefix.str(), IS_STR_VALID_UTF8);
    Variant value(23);
    auto reference = value.toReference();
    auto result = concat({prefix, &reference});
    ASSERT_TRUE(ZSTR_IS_VALID_UTF8(result.str()));
    EXPECT_STREQ(result.data(), "prefix23");
    prefix.append("changed");
    value = 99;
    EXPECT_STREQ(result.data(), "prefix23");
    EXPECT_EQ(value.toInt(), 99);
    for (Int digit = 0; digit <= 9; ++digit) {
        EXPECT_EQ(concat({empty_string, digit}).str(), String(digit).str());
        EXPECT_EQ(concat({digit, empty_string}).str(), String(digit).str());
    }
    String invalid("\xff", 1);
    EXPECT_FALSE(ZSTR_IS_VALID_UTF8(concat({invalid, 7}).str()));
}

TEST(integer_concat, pending_exceptions_and_other_scalar_conversions_are_preserved) {
    zend_throw_exception(zend_ce_exception, "pending concatenation", 0);
    try_call([]() { concat({"prefix", std::numeric_limits<Int>::max()}); }, "pending concatenation");
    EXPECT_EQ(EG(exception), nullptr);
    EXPECT_STREQ(concat({"prefix", 1.25}).data(), "prefix1.25");
    EXPECT_STREQ(concat({"prefix", true}).data(), "prefix1");
    EXPECT_STREQ(concat({"prefix", nullptr}).data(), "prefix");
    EXPECT_STREQ(concat({-12, "suffix"}).data(), "-12suffix");
}

TEST(integer_concat, string_pair_flags_empty_sharing_and_pending_exception_are_preserved) {
    String left("left"), right("right");
    GC_ADD_FLAGS(left.str(), IS_STR_VALID_UTF8);
    EXPECT_FALSE(ZSTR_IS_VALID_UTF8(concat({left, right}).str()));
    GC_ADD_FLAGS(right.str(), IS_STR_VALID_UTF8);
    EXPECT_TRUE(ZSTR_IS_VALID_UTF8(concat({left, right}).str()));
    EXPECT_EQ(concat({empty_string, left}).str(), left.str());
    EXPECT_EQ(concat({left, empty_string}).str(), left.str());
    zend_throw_exception(zend_ce_exception, "pending pair", 0);
    try_call([&]() { concat({left, right}); }, "pending pair");
    EXPECT_EQ(EG(exception), nullptr);
    EXPECT_STREQ(left.data(), "left");
    EXPECT_STREQ(right.data(), "right");
}

TEST(integer_concat, object_operator_fallback_keeps_string_result_contract) {
    auto handlers = std_object_handlers;
    handlers.do_operation = [](zend_uchar opcode, zval *result, zval *, zval *) -> zend_result {
        if (opcode != ZEND_CONCAT) { return FAILURE; }
        ZVAL_LONG(result, 17);
        return SUCCESS;
    };
    auto object = newObject("stdClass");
    object.object()->handlers = &handlers;
    EXPECT_STREQ(concat({object, "suffix"}).data(), "17");
    EXPECT_STREQ(concat({empty_string, object}).data(), "17");
}
