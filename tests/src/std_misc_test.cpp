#include "phpx_test.h"
#include "phpx_std.h"

using namespace php;

// ========================
// Hashing
// ========================

TEST(std_misc, crc32) {
    auto result = fn::crc32("hello");
    ASSERT_EQ(result, 907060870);
    ASSERT_EQ(fn::crc32(""), 0);
}

TEST(std_misc, md5) {
    auto r1 = fn::md5("");
    ASSERT_TRUE(r1.isString());
    ASSERT_STREQ(r1.toString().toCString(), "d41d8cd98f00b204e9800998ecf8427e");

    // raw output
    auto r2 = fn::md5("abc", true);
    ASSERT_TRUE(r2.isString());
    ASSERT_EQ(r2.toString().length(), 16);
}

TEST(std_misc, sha1) {
    auto r1 = fn::sha1("");
    ASSERT_TRUE(r1.isString());
    ASSERT_STREQ(r1.toString().toCString(), "da39a3ee5e6b4b0d3255bfef95601890afd80709");

    // raw output
    auto r2 = fn::sha1("abc", true);
    ASSERT_TRUE(r2.isString());
    ASSERT_EQ(r2.toString().length(), 20);
}

TEST(std_misc, hash) {
    auto r1 = fn::hash("md5", "hello");
    ASSERT_STREQ(r1.toString().toCString(), "5d41402abc4b2a76b9719d911017c592");

    auto r2 = fn::hash("sha256", "hello");
    ASSERT_STREQ(r2.toString().toCString(), "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824");

    // raw output
    auto r3 = fn::hash("md5", "hello", true);
    ASSERT_EQ(r3.toString().length(), 16);

    bool caught = false;
    try {
        (void) fn::hash("not-a-hash", "hello");
    } catch (zend_object *) {
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("ValueError"));
        EXPECT_STREQ(exception.call("getMessage").toString().toCString(),
                     "hash(): Argument #1 ($algo) must be a valid hashing algorithm");
        caught = true;
    }
    ASSERT_TRUE(caught);
    EXPECT_EQ(EG(exception), nullptr);
    EXPECT_STREQ(fn::hash("md5", "hello").toString().toCString(), "5d41402abc4b2a76b9719d911017c592");
}

// ========================
// Base64
// ========================

TEST(std_misc, base64_encode_decode) {
    auto encoded = fn::base64_encode("hello");
    ASSERT_STREQ(encoded.toCString(), "aGVsbG8=");

    auto decoded = fn::base64_decode("aGVsbG8=");
    ASSERT_TRUE(decoded.isString());
    ASSERT_STREQ(decoded.toString().toCString(), "hello");

    // Strict mode
    auto strict = fn::base64_decode("aGVsbG8=", true);
    ASSERT_STREQ(strict.toString().toCString(), "hello");

    // Empty string
    auto empty = fn::base64_encode("");
    ASSERT_STREQ(empty.toCString(), "");
}

// ========================
// URL encode/decode
// ========================

TEST(std_misc, urlencode_decode) {
    auto encoded = fn::urlencode("hello world");
    ASSERT_STREQ(encoded.toCString(), "hello+world");

    auto decoded = fn::urldecode("hello+world");
    ASSERT_STREQ(decoded.toCString(), "hello world");

    auto special = fn::urlencode("a=1&b=2");
    ASSERT_STREQ(special.toCString(), "a%3D1%26b%3D2");
}

TEST(std_misc, rawurlencode_decode) {
    auto encoded = fn::rawurlencode("hello world");
    ASSERT_STREQ(encoded.toCString(), "hello%20world");

    auto decoded = fn::rawurldecode("hello%20world");
    ASSERT_STREQ(decoded.toCString(), "hello world");
}

// ========================
// Random functions
// ========================

TEST(std_misc, random_int) {
    auto result = fn::random_int(1, 10);
    ASSERT_GE(result, 1);
    ASSERT_LE(result, 10);

    auto same = fn::random_int(5, 5);
    ASSERT_EQ(same, 5);

    try_call(
        []() { fn::random_int(10, 1); },
        "random_int(): Argument #1 ($min) must be less than or equal to argument #2 ($max)"
    );
}

TEST(std_misc, random_bytes) {
    auto bytes = fn::random_bytes(16);
    ASSERT_EQ(bytes.length(), 16);
}

TEST(std_misc, random_bytes_exception) {
    try_call([]() { fn::random_bytes(0); }, "random_bytes(): Argument #1 ($length) must be greater than 0");
    try_call([]() { fn::random_bytes(-1); }, "random_bytes(): Argument #1 ($length) must be greater than 0");
}

TEST(std_misc, mt_rand) {
    for (int i = 0; i < 128; i++) {
        auto r1 = fn::mt_rand();
        ASSERT_GE(r1, 0);
        ASSERT_LE(r1, PHP_MT_RAND_MAX);
    }

    auto r2 = fn::mt_rand(1, 100);
    ASSERT_GE(r2, 1);
    ASSERT_LE(r2, 100);

    call(getFunction("mt_srand"), {123456});
    auto direct = fn::mt_rand();
    call(getFunction("mt_srand"), {123456});
    auto zend = call(getFunction("mt_rand"));
    ASSERT_EQ(direct, zend.toInt());

    call(getFunction("mt_srand"), {123456});
    auto directRange = fn::mt_rand(10, 20);
    call(getFunction("mt_srand"), {123456});
    auto zendRange = call(getFunction("mt_rand"), {10, 20});
    ASSERT_EQ(directRange, zendRange.toInt());

    try_call(
        []() { fn::mt_rand(100, 1); },
        "mt_rand(): Argument #2 ($max) must be greater than or equal to argument #1 ($min)"
    );
}

TEST(std_misc, rand_func) {
    auto r1 = fn::rand();
    ASSERT_GE(r1, 0);

    auto r2 = fn::rand(10, 20);
    ASSERT_GE(r2, 10);
    ASSERT_LE(r2, 20);

    auto reversed = fn::rand(20, 10);
    ASSERT_GE(reversed, 10);
    ASSERT_LE(reversed, 20);

    call(getFunction("mt_srand"), {123456});
    auto direct = fn::rand(20, 10);
    call(getFunction("mt_srand"), {123456});
    auto zend = call(getFunction("rand"), {20, 10});
    ASSERT_EQ(direct, zend.toInt());
}

// ========================
// JSON
// ========================

TEST(std_misc, json_encode) {
    Array a{1, 2, 3};
    auto json = fn::json_encode(a);
    ASSERT_TRUE(json.isString());
    ASSERT_STREQ(json.toString().toCString(), "[1,2,3]");

    // Assoc array
    Array obj;
    obj.set(String("key"), "value");
    auto json2 = fn::json_encode(obj);
    ASSERT_STREQ(json2.toString().toCString(), "{\"key\":\"value\"}");

    // Scalar
    auto json3 = fn::json_encode(42);
    ASSERT_STREQ(json3.toString().toCString(), "42");

    auto json4 = fn::json_encode("hello");
    ASSERT_STREQ(json4.toString().toCString(), "\"hello\"");
}

TEST(std_misc, json_encode_owns_output_buffer) {
    constexpr size_t length = 1024 * 1024;
    const String input(std::string(length, 'a'));
    if (is_zend_mm()) {
        zend_memory_reset_peak_usage();
    }
    const size_t before = zend_memory_usage(false);
    auto encoded = fn::json_encode(input);
    const size_t peak = zend_memory_peak_usage(false);
    ASSERT_TRUE(encoded.isString());
    if (is_zend_mm()) {
        // Allow for smart_str growth and allocator rounding, but not a second full copy.
        EXPECT_LT(peak, before + length + length / 2);
    }

    auto saved = encoded;
    encoded = fn::json_encode("");
    EXPECT_EQ(encoded.toStdString(), "\"\"");
    ASSERT_TRUE(saved.isString());
    ASSERT_EQ(saved.toStdString(), "\"" + std::string(length, 'a') + "\"");
    EXPECT_EQ(Z_STRVAL_P(saved.const_ptr())[length + 2], '\0');
}

TEST(std_misc, json_decode) {
    auto r1 = fn::json_decode("[1,2,3]");
    ASSERT_TRUE(r1.isArray());
    ASSERT_EQ(r1.length(), 3);

    // Assoc
    auto r2 = fn::json_decode("{\"key\":\"value\"}", true);
    ASSERT_TRUE(r2.isArray());
    ASSERT_STREQ(r2.toArray().get("key").toString().toCString(), "value");

    // Scalar
    auto r3 = fn::json_decode("42");
    ASSERT_TRUE(r3.isInt());
    ASSERT_EQ(r3.toInt(), 42);
}

TEST(std_misc, json_exceptions_and_options) {
    bool decode_caught = false;
    try {
        (void) fn::json_decode("{broken", true, 512, PHP_JSON_THROW_ON_ERROR);
    } catch (zend_object *) {
        auto exception = catchException();
        decode_caught = exception.instanceOf("JsonException");
    }
    ASSERT_TRUE(decode_caught);

    bool encode_caught = false;
    try {
        (void) fn::json_encode(NAN, PHP_JSON_THROW_ON_ERROR);
    } catch (zend_object *) {
        auto exception = catchException();
        encode_caught = exception.instanceOf("JsonException");
    }
    ASSERT_TRUE(encode_caught);

    auto partial = fn::json_encode(NAN, PHP_JSON_THROW_ON_ERROR | PHP_JSON_PARTIAL_OUTPUT_ON_ERROR);
    ASSERT_STREQ(partial.toCString(), "0");

    ASSERT_TRUE(fn::json_decode("{broken").isNull());
    ASSERT_EQ(JSON_G(error_code), PHP_JSON_ERROR_SYNTAX);
    ASSERT_TRUE(fn::json_decode("{}").isObject());
    ASSERT_EQ(JSON_G(error_code), PHP_JSON_ERROR_NONE);

    auto object = fn::json_decode("{\"value\":1}", false, 512, PHP_JSON_OBJECT_AS_ARRAY);
    ASSERT_TRUE(object.isObject());

    bool depth_caught = false;
    try {
        (void) fn::json_decode("{}", true, 0);
    } catch (zend_object *) {
        auto exception = catchException();
        depth_caught = exception.instanceOf("ValueError");
    }
    ASSERT_TRUE(depth_caught);

#if SIZEOF_ZEND_LONG > 4
    bool oversized_depth_caught = false;
    try {
        (void) fn::json_decode("{}", true, static_cast<zend_long>(INT_MAX) + 1);
    } catch (zend_object *) {
        auto exception = catchException();
        oversized_depth_caught = exception.instanceOf("ValueError");
    }
    ASSERT_TRUE(oversized_depth_caught);
#endif
}

// ========================
// Serialize
// ========================

TEST(std_misc, serialize_propagates_hook_exception) {
    auto input = eval("class PhpxRejectedSerialization { public function __serialize(): array { "
                      "throw new LogicException('serialization rejected'); } } "
                      "return [1, new PhpxRejectedSerialization()];");
    try_call([&]() { fn::serialize(input); }, "serialization rejected");
    ASSERT_EQ(fn::serialize(42), "i:42;");
}

TEST(std_misc, serialize_unserialize) {
    auto serialized = fn::serialize(42);
    ASSERT_GT(serialized.length(), 0);

    auto unserialized = fn::unserialize(serialized);
    ASSERT_TRUE(unserialized.isInt());
    ASSERT_EQ(unserialized.toInt(), 42);

    // Array
    Array a{1, 2, 3};
    auto ser = fn::serialize(a);
    auto unser = fn::unserialize(ser);
    ASSERT_TRUE(unser.isArray());
    ASSERT_EQ(unser.length(), 3);
}

TEST(std_misc, serialize_owns_binary_and_large_results) {
    for (const char *source : {
             "return \"before\\0after\";",
             "return str_repeat('payload', 150000);",
             "$value = ['nested' => 42]; return [&$value, &$value];",
             "return (object) ['value' => \"binary\\0value\"];",
         }) {
        SCOPED_TRACE(source);
        Variant input = eval(source);
        auto expected = call("serialize", {input});
        auto member_result = input.serialize();
        auto standard_result = fn::serialize(input);
        input.unset();
        ASSERT_TRUE(member_result.same(expected));
        ASSERT_TRUE(standard_result.same(expected));
        ASSERT_EQ(member_result.getRefCount(), 1);
        ASSERT_EQ(standard_result.getRefCount(), 1);
        ASSERT_EQ(Z_STRVAL_P(member_result.ptr())[member_result.length()], '\0');
        ASSERT_EQ(standard_result.data()[standard_result.length()], '\0');
    }
}

// ========================
// print_r
// ========================

TEST(std_misc, print_r_func) {
    auto result = fn::print_r(42, true);
    ASSERT_TRUE(result.isString());
    ASSERT_GT(result.toString().length(), 0);
}

// ========================
// uniqid
// ========================

TEST(std_misc, uniqid_func) {
    auto id1 = fn::uniqid();
    ASSERT_GT(id1.length(), 0);

    auto id2 = fn::uniqid("prefix_");
    ASSERT_GT(id2.length(), 8);
    ASSERT_EQ(strncmp(id2.data(), "prefix_", 7), 0);
}

TEST(std_misc, uniqid_more_entropy) {
    auto id1 = fn::uniqid("", true);
    ASSERT_GT(id1.length(), 13);

    auto prefixed = fn::uniqid("entropy_", true);
    ASSERT_EQ(strncmp(prefixed.data(), "entropy_", 8), 0);
}

TEST(std_misc, uniqid_preserves_long_prefix_without_truncation) {
    std::string prefix(4096, 'p');

    auto id = fn::uniqid(prefix);
    ASSERT_EQ(id.length(), prefix.length() + 13);
    ASSERT_EQ(id.toStdString().compare(0, prefix.length(), prefix), 0);

    auto entropy_id = fn::uniqid(prefix, true);
    ASSERT_EQ(entropy_id.length(), prefix.length() + 23);
    ASSERT_EQ(entropy_id.toStdString().compare(0, prefix.length(), prefix), 0);
}

// ========================
// version_compare
// ========================

TEST(std_misc, version_compare) {
    ASSERT_EQ(fn::version_compare("1.0", "1.0").toInt(), 0);
    ASSERT_EQ(fn::version_compare("2.0", "1.0").toInt(), 1);
    ASSERT_EQ(fn::version_compare("1.0", "2.0").toInt(), -1);

    // With operator
    ASSERT_TRUE(fn::version_compare("1.0", "1.0", "=").toBool());
    ASSERT_TRUE(fn::version_compare("2.0", "1.0", ">").toBool());
    ASSERT_TRUE(fn::version_compare("1.0", "2.0", "<").toBool());
    ASSERT_FALSE(fn::version_compare("1.0", "2.0", ">=").toBool());
    ASSERT_TRUE(fn::version_compare("1.0", "2.0", "<=").toBool());
    ASSERT_TRUE(fn::version_compare("1.0", "2.0", "le").toBool());
    ASSERT_TRUE(fn::version_compare("2.0", "1.0", "gt").toBool());
    ASSERT_TRUE(fn::version_compare("2.0", "1.0", "ge").toBool());
    ASSERT_TRUE(fn::version_compare("1.0", "1.0", "==").toBool());
    ASSERT_TRUE(fn::version_compare("1.0", "1.0", "eq").toBool());
    ASSERT_TRUE(fn::version_compare("1.0", "2.0", "!=").toBool());
    ASSERT_TRUE(fn::version_compare("1.0", "2.0", "<>").toBool());
    ASSERT_TRUE(fn::version_compare("1.0", "2.0", "ne").toBool());
    auto equal = fn::version_compare("1.0", "1.0", null);
    ASSERT_TRUE(equal.isInt());
    ASSERT_EQ(equal.toInt(), 0);
    ASSERT_EQ(fn::version_compare("1.0", "2.0", null).toInt(), -1);
    ASSERT_EQ(fn::version_compare("2.0", "1.0", null).toInt(), 1);
}

TEST(std_misc, version_compare_invalid_operator) {
    for (const char *op : {"", "invalid"}) {
        SCOPED_TRACE(op);
        bool caught = false;
        try {
            fn::version_compare("1", "2", op);
        } catch (zend_object *) {
            auto exception = catchException();
            EXPECT_TRUE(exception.instanceOf("ValueError"));
            EXPECT_STREQ(exception.call("getMessage").toCString(),
                         "version_compare(): Argument #3 ($operator) must be a valid comparison operator");
            caught = true;
        }
        EXPECT_TRUE(caught);
    }
}

// ========================
// parse_str
// ========================

TEST(std_misc, parse_str) {
    auto result = fn::parse_str("a=1&b=2");
    ASSERT_TRUE(result.isArray());
    ASSERT_EQ(result.length(), 2);
    ASSERT_STREQ(result.toArray().get("a").toString().toCString(), "1");
    ASSERT_STREQ(result.toArray().get("b").toString().toCString(), "2");
}

// ========================
// DateTime
// ========================

TEST(std_misc, time_func) {
    auto t = fn::time();
    ASSERT_GT(t, 0);
}

TEST(std_misc, date_func) {
    auto d1 = fn::date("Y-m-d");
    ASSERT_GT(d1.length(), 0);

    auto d2 = fn::date("Y-m-d", 0);
    ASSERT_STREQ(d2.toCString(), "1970-01-01");
}

TEST(std_misc, gmdate_func) {
    auto d1 = fn::gmdate("Y-m-d H:i:s", 0);
    ASSERT_STREQ(d1.toCString(), "1970-01-01 00:00:00");

    auto d2 = fn::gmdate("Y-m-d");
    ASSERT_GT(d2.length(), 0);
}

// ========================
// Filesystem (in-memory test, no actual filesystem access needed for exist check)
// ========================

TEST(std_misc, file_exists_func) {
    ASSERT_TRUE(fn::file_exists("/etc/passwd"));
    ASSERT_FALSE(fn::file_exists("/tmp/nonexistent_file_xyz_12345"));
}

TEST(std_misc, is_dir_func) {
    ASSERT_TRUE(fn::is_dir("/etc"));
    ASSERT_FALSE(fn::is_dir("/etc/passwd"));
    ASSERT_FALSE(fn::is_dir("/tmp/nonexistent_dir_xyz"));
}

TEST(std_misc, is_file_func) {
    ASSERT_TRUE(fn::is_file("/etc/passwd"));
    ASSERT_FALSE(fn::is_file("/etc"));
}

TEST(std_misc, parse_str_two_args) {
    Array result;
    fn::parse_str("a=1&b=2&c=3", result);
    ASSERT_EQ(result.length(), 3);
    ASSERT_STREQ(result.get("a").toString().toCString(), "1");
    ASSERT_STREQ(result.get("b").toString().toCString(), "2");
    ASSERT_STREQ(result.get("c").toString().toCString(), "3");
}

TEST(std_misc, shell_exec) {
    auto out = fn::shell_exec("echo hello");
    ASSERT_TRUE(out.isString());
    ASSERT_STREQ(out.toString().toCString(), "hello\n");

    ASSERT_TRUE(fn::shell_exec("true").isNull());
    try_call(
        []() {
            (void) fn::shell_exec("");
            throwErrorIfOccurred();
        },
        "cannot be empty");
}

TEST(std_misc, realpath) {
    auto expected = call(getFunction("realpath"), {"/tmp"});
    ASSERT_TRUE(expected.isString());

    auto path = fn::realpath("/tmp");
    ASSERT_TRUE(path.isString());
    ASSERT_STREQ(path.toString().toCString(), expected.toString().toCString());

    // PHP's realpath requires every path component to exist.
    auto resolved = fn::realpath("/no/such/path/xyz");
    ASSERT_TRUE(resolved.isFalse());
}

TEST(std_misc, realpath_symlinks) {
    auto fixture = call(getFunction("tempnam"), {eval("return sys_get_temp_dir();"), "phpx-realpath-"}).toString();
    auto symlink = fixture.concat(".link");
    auto dangling_symlink = fixture.concat(".dangling");
    ASSERT_TRUE(call(getFunction("symlink"), {fixture, symlink}).toBool());
    ASSERT_TRUE(call(getFunction("symlink"), {fixture.concat("-missing"), dangling_symlink}).toBool());

    auto expected = call(getFunction("realpath"), {fixture});
    ASSERT_TRUE(expected.isString());
    auto real_file = fn::realpath(fixture);
    ASSERT_TRUE(real_file.isString());
    ASSERT_STREQ(real_file.toString().toCString(), expected.toString().toCString());
    auto resolved_symlink = fn::realpath(symlink);
    ASSERT_TRUE(resolved_symlink.isString());
    ASSERT_STREQ(resolved_symlink.toString().toCString(), expected.toString().toCString());
    ASSERT_TRUE(fn::realpath(dangling_symlink).isFalse());

    call(getFunction("unlink"), {dangling_symlink});
    call(getFunction("unlink"), {symlink});
    call(getFunction("unlink"), {fixture});
}

TEST(std_misc, realpath_null_byte) {
    bool caught = false;
    try {
        fn::realpath(String("/tmp\0suffix", sizeof("/tmp\0suffix") - 1));
    } catch (zend_object *) {
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("ValueError"));
        EXPECT_STREQ(exception.call("getMessage").toString().toCString(),
                     "realpath(): Argument #1 ($path) must not contain any null bytes");
        caught = true;
    }
    EXPECT_TRUE(caught);
}

TEST(std_misc, realpath_open_basedir) {
    auto blocked = run_in_child_capture_stdout([]() -> int {
        eval("ini_set('open_basedir', '/phpx-realpath-not-allowed');");
        return fn::realpath("/tmp").isFalse() ? 0 : 1;
    });
    ASSERT_TRUE(blocked.exited) << blocked.output;
    ASSERT_EQ(blocked.exit_code, 0) << blocked.output;
}
