#include "phpx_test.h"
#include "phpx_std.h"

using namespace php;

#ifdef PHPX_HAVE_SIMDJSON
TEST(json_decode, simdjson_hits_and_clean_misses) {
    zval result;
    ZVAL_NULL(&result);
    auto decode = [&](const std::string &input, int depth = 512) {
        return fn::detail::tryDecodeJson(&result, input.data(), input.size(), depth, true);
    };
    ASSERT_TRUE(decode(R"({"rows":[1,-2,0.25,null,false,true,"abc",{}]})", 4));
    ASSERT_EQ(Z_TYPE(result), IS_ARRAY);
    zval_ptr_dtor(&result);
    ZVAL_NULL(&result);
    EXPECT_FALSE(decode(R"({"rows":["abc",{"a":1}]})", 3));
    EXPECT_TRUE(Z_ISNULL(result));
    EXPECT_FALSE(decode(R"(["abc",{"key":"value","n":9223372036854775808}])"));
    EXPECT_TRUE(Z_ISNULL(result));
    EXPECT_FALSE(decode("\xef\xbb\xbf{}"));
    EXPECT_FALSE(decode("[1,]"));
    EXPECT_FALSE(decode(std::string(129, '[') + std::string(129, ']')));
    EXPECT_TRUE(Z_ISNULL(result));
    ASSERT_TRUE(decode(std::string(300000, ' ') + R"({"key":"large"})"));
    EXPECT_STREQ(Z_STRVAL_P(zend_hash_str_find(Z_ARRVAL(result), ZEND_STRL("key"))), "large");
    zval_ptr_dtor(&result);
    ZVAL_NULL(&result);
    EXPECT_FALSE(decode(std::string(300000, ' ') + "[1,]"));
    ASSERT_TRUE(decode("42", 1));
    EXPECT_EQ(Z_LVAL(result), 42);
}

TEST(json_decode, large_documents_and_parser_reuse) {
    const std::string prefix(2 * 1024 * 1024, ' ');
    zval result;
    ZVAL_NULL(&result);
    for (bool associative : {false, true}) {
        auto decode = [&](const std::string &input, int depth = 512) {
            return fn::detail::tryDecodeJson(&result, input.data(), input.size(), depth, associative);
        };
        ASSERT_TRUE(decode(prefix + R"({"k":"copied","n":[1.25,true,null]})"));
        ASSERT_EQ(Z_TYPE(result), associative ? IS_ARRAY : IS_OBJECT);
        auto *fields = associative ? Z_ARRVAL(result) : Z_OBJPROP(result);
        auto *value = zend_hash_str_find(fields, ZEND_STRL("k"));
        ASSERT_NE(value, nullptr);
        EXPECT_STREQ(Z_STRVAL_P(value), "copied");
        zval_ptr_dtor(&result);
        ZVAL_NULL(&result);
        EXPECT_FALSE(decode(prefix + R"([{"x":1},])"));
        EXPECT_FALSE(decode(prefix + R"([{"x":1},9223372036854775808])"));
        EXPECT_FALSE(decode(prefix + R"([{},[[]]])", 3));
        EXPECT_TRUE(Z_ISNULL(result));
        ASSERT_TRUE(decode("42"));
        EXPECT_EQ(Z_LVAL(result), 42);
        ZVAL_NULL(&result);
    }
}

TEST(json_decode, simdjson_object_hits_and_clean_misses) {
    zval result;
    ZVAL_NULL(&result);
    auto decode = [&](const std::string &input, int depth = 512) {
        return fn::detail::tryDecodeJson(&result, input.data(), input.size(), depth, false);
    };
    ASSERT_TRUE(decode(R"({"0":{},"-1":null,"":1,"rows":[{"a":true}]})", 4));
    ASSERT_EQ(Z_TYPE(result), IS_OBJECT);
    EXPECT_EQ(Z_OBJCE(result), zend_standard_class_def);
    EXPECT_TRUE(zend_hash_str_exists(Z_OBJPROP(result), ZEND_STRL("0")));
    EXPECT_FALSE(zend_hash_index_exists(Z_OBJPROP(result), 0));
    zval_ptr_dtor(&result);
    ZVAL_NULL(&result);
    EXPECT_FALSE(decode(R"({"x":[{"a":{}},{"\u0000bad":1}]})"));
    EXPECT_TRUE(Z_ISNULL(result));
    EXPECT_FALSE(decode(R"({"a":{},"b":[{}]})", 3));
    EXPECT_TRUE(Z_ISNULL(result));
    EXPECT_FALSE(decode(R"({"a":{},"b":9223372036854775808})"));
    EXPECT_TRUE(Z_ISNULL(result));
    ASSERT_TRUE(decode(std::string(300000, ' ') + R"({"key":"value"})"));
    EXPECT_STREQ(Z_STRVAL_P(zend_hash_str_find(Z_OBJPROP(result), ZEND_STRL("key"))), "value");
    zval_ptr_dtor(&result);
}
#endif

TEST(json_decode, both_modes_match_zend) {
    for (const std::string input : {
             R"({"0":"a","-3":true,"01":false,"0":null,"x":{"1":[],"x":{}}})",
             R"({"a\u0000b":"\u0000","emoji":"\ud83d\ude00","x":{},"x":[1,2]})",
             R"({"":{"name":1},"0":{},"-1":"s","01":{},"n":[{},[]],"a":1,"b":2,"c":3,"z":0})",
             R"({"x":[{},{"\u0000bad":42}]})",
             "[-0,-0.0,2.2250738585072014e-308,5e-324,1.7976931348623157e308]",
             "[-9223372036854775808,9223372036854775807]",
             "[9223372036854775808,-9223372036854775809,18446744073709551617,1e999]",
             "null", "true", "[]", "{}", "", "[", "\xef\xbb\xbf{}", "\"\xff\"", R"("\ud800")"}) {
        SCOPED_TRACE(input);
        for (bool associative : {false, true}) {
            SCOPED_TRACE(associative);
            auto expected = php::call("json_decode", {String(input), associative});
            auto error = fn::detail::jsonLastErrorCode();
            auto actual = fn::json_decode(String(input), associative);
            EXPECT_EQ(fn::detail::jsonLastErrorCode(), error);
            EXPECT_EQ(fn::serialize(actual).toStdString(), fn::serialize(expected).toStdString());
        }
    }
}

TEST(json_decode, parser_reuse_and_error_state) {
    ASSERT_TRUE(fn::json_decode("{", true).isNull());
    auto saved = fn::json_decode(R"({"item":["before"]})", true, 512, PHP_JSON_THROW_ON_ERROR);
    ASSERT_EQ(fn::detail::jsonLastErrorCode(), PHP_JSON_ERROR_SYNTAX);
    auto next = fn::json_decode(R"({"item":["after"]})", nullptr, 512, PHP_JSON_OBJECT_AS_ARRAY);
    ASSERT_EQ(fn::detail::jsonLastErrorCode(), PHP_JSON_ERROR_NONE);
    EXPECT_EQ(fn::json_encode(saved).toStdString(), R"({"item":["before"]})");
    EXPECT_EQ(fn::json_encode(next).toStdString(), R"({"item":["after"]})");
    ASSERT_TRUE(fn::json_decode("[[]]", true, 2).isNull());
    ASSERT_EQ(fn::detail::jsonLastErrorCode(), PHP_JSON_ERROR_DEPTH);
    ASSERT_TRUE(fn::json_decode("[[]]", true, 3).isArray());
    EXPECT_TRUE(fn::json_decode("9223372036854775808", true, 512, PHP_JSON_BIGINT_AS_STRING).isString());
    EXPECT_EQ(fn::json_decode("\"a\xff\"", true, 512, PHP_JSON_INVALID_UTF8_IGNORE).toStdString(), "a");
}
