#include "phpx_test.h"
#include "phpx_func.h"
#include "phpx_helper.h"
#include "std/string.h"

using namespace php;

namespace {
String startup_copy_target;
String startup_move_target;
}  // namespace

TEST(string, first_assignment_to_globals_constructed_before_zend_startup) {
    startup_copy_target = empty_string;
    startup_move_target = String();
    EXPECT_EQ(startup_copy_target.str(), zend_empty_string);
    EXPECT_EQ(startup_move_target.str(), zend_empty_string);
}

TEST(string, persistent_literal_is_immutable_without_refcount_updates) {
    String literal(ZEND_STRL("thread-shared-literal"), true);
    auto *storage = literal.str();
    ASSERT_TRUE(ZSTR_IS_INTERNED(storage));
    ASSERT_TRUE(GC_FLAGS(storage) & IS_STR_PERSISTENT);
    ASSERT_TRUE(GC_FLAGS(storage) & IS_STR_PERMANENT);
    ASSERT_FALSE(Z_REFCOUNTED_P(literal.const_ptr()));
    ASSERT_NE(ZSTR_H(storage), 0u);
    const auto references = GC_REFCOUNT(storage);
    {
        String copy(literal);
        ASSERT_EQ(copy.str(), storage);
        Array values{{storage, copy}};
        ASSERT_TRUE(values.item(literal).equals(literal));
        copy.append("-changed");
        ASSERT_NE(copy.str(), storage);
        ASSERT_STREQ(literal.data(), "thread-shared-literal");
    }
    ASSERT_EQ(GC_REFCOUNT(storage), references);
}

TEST(string, byte_writes_detach_persistent_literals) {
    const String literal(ZEND_STRL("ab\0d"), true);
    const auto hash = ZSTR_H(literal.str());
    String direct(literal);
    Variant indirect(literal);
    direct.offsetSet(0, "X");
    indirect.item(1, true) = "Y";

    ASSERT_TRUE(Z_REFCOUNTED_P(direct.const_ptr()));
    ASSERT_TRUE(Z_REFCOUNTED_P(indirect.const_ptr()));
    EXPECT_NE(direct.str(), literal.str());
    EXPECT_NE(Z_STR_P(indirect.const_ptr()), literal.str());
    EXPECT_TRUE(direct.equals(String("Xb\0d", 4)));
    EXPECT_TRUE(indirect.toString().equals(String("aY\0d", 4)));
    EXPECT_TRUE(literal.equals(String("ab\0d", 4)));
    EXPECT_EQ(ZSTR_H(literal.str()), hash);
}

TEST(string, builtin_empty_string_reuses_zend_storage) {
    static_assert(std::is_const_v<std::remove_reference_t<decltype(empty_string)>>);
    ASSERT_TRUE(empty_string.isString());
    ASSERT_EQ(empty_string.str(), zend_empty_string);
    ASSERT_EQ(empty_string.length(), 0u);
    ASSERT_FALSE(Z_REFCOUNTED_P(empty_string.const_ptr()));

    String copy(empty_string);
    copy.append("changed");
    ASSERT_STREQ(copy.data(), "changed");
    ASSERT_EQ(empty_string.str(), zend_empty_string);
    ASSERT_EQ(empty_string.length(), 0u);
    ASSERT_STREQ(fn::implode(empty_string, Array{"a", "b"}).data(), "ab");
}

TEST(string, trim_default_null_bytes) {
    const char input[] = "\0 \t\n\r\vhello\0world\v\r\n\t \0";
    String value(input, sizeof(input) - 1);
    String expected("hello\0world", 11);
    EXPECT_TRUE(value.trim().equals(expected));
    Array args;
    args.append(value);
    EXPECT_TRUE(value.trim().equals(call("trim", args).toString()));
    EXPECT_TRUE(String("\0\0", 2).trim().empty());
    EXPECT_TRUE(String("").trim().empty());

    // Explicit masks retain their existing C-string semantics.
    EXPECT_TRUE(value.trim("").equals(value));
    EXPECT_TRUE(value.trim(" ").equals(value));
    EXPECT_TRUE(String("/hello/").trim("/").equals("hello"));
    EXPECT_TRUE(String("/hello/").trim("/", TRIM_LEFT).equals("hello/"));
    EXPECT_TRUE(String("/hello/").trim("/", TRIM_RIGHT).equals("/hello"));
}

TEST(string, trim_default_matches_php_for_all_bytes) {
    for (int byte = 0; byte < 256; byte++) {
        SCOPED_TRACE(byte);
        const char input[] = {static_cast<char>(byte), 'x', static_cast<char>(byte)};
        String value(input, sizeof(input));
        Array args;
        args.append(value);
        EXPECT_TRUE(value.trim().equals(call("trim", args).toString()));
        EXPECT_TRUE(value.trim(nullptr, TRIM_LEFT).equals(call("ltrim", args).toString()));
        EXPECT_TRUE(value.trim(nullptr, TRIM_RIGHT).equals(call("rtrim", args).toString()));
    }
}

TEST(string, base) {
    auto s = zend_string_init(ZEND_STRL("hello world"), false);
    String s1{s};
    zend_string_release(s);

    ASSERT_GT(s1.length(), 10);

    String s2("   hello  \n");
    auto s3 = s2.trim();
    ASSERT_STREQ(s3.data(), "hello");

    String s4 = "This is an encoded string";
    auto s5 = s4.base64Encode();

    ASSERT_GT(s5.length(), s4.length());
    ASSERT_TRUE(s5.base64Decode().equals(s4));

    String s6 = "I'll \"walk\" the <b>dog</b> now";
    auto s7 = s6.escape();
    ASSERT_GT(s7.length(), s6.length());
    ASSERT_TRUE(s7.unescape().equals(s6));

    String s8 = "127";
    ASSERT_TRUE(s8.isNumeric());

    String s9 = "hello world";
    ASSERT_FALSE(s9.isNumeric());
}

TEST(string, number) {
    String s0(1990);
    ASSERT_TRUE(s0.equals("1990"));
    ASSERT_EQ(s0.toInt(), 1990);

    String s1(19902019L);
    ASSERT_TRUE(s1.equals("19902019"));

    String s2(1990.2019);
    ASSERT_TRUE(s2.equals("1990.2019"));
    ASSERT_EQ(s2.toFloat(), 1990.2019);

    String s3(true);
    ASSERT_TRUE(s3.equals("1"));

    String s4(false);
    ASSERT_TRUE(s4.equals(""));

    String s5(s1);
    ASSERT_EQ(s5.length(), s1.length());
    ASSERT_STREQ(s1.data(), s5.data());

    ASSERT_NE(s5.hashCode(), 0);

    auto s6 = String::format("str=%s, float=%f, int=%d\n", "hello", 1990.2019, 1990);
    ASSERT_GT(s6.length(), 32);

    String s7("hello");
    auto s8 = s7.upper();
    ASSERT_STREQ(s8.data(), "HELLO");

    auto s9 = s8.lower();
    ASSERT_STREQ(s9.data(), s7.data());
}

TEST(string, equals) {
    auto s = random_bytes(1000);
    String str(s);
    ASSERT_EQ(str.length(), s.length());
    ASSERT_EQ(str.length(), 1000);
    ASSERT_EQ(str.getRefCount(), 2);

    String str2(str.data(), str.length());
    ASSERT_TRUE(str.equals(str2, true));
    ASSERT_EQ(str2.getRefCount(), 1);

    String s3("hello world");
    ASSERT_FALSE(str2.equals(s3, true));
}

TEST(string, substr) {
    String str("Hello, World!");
    ASSERT_EQ(str.substr(0, 5), "Hello");
    ASSERT_EQ(str.substr(7, 5), "World");
    ASSERT_EQ(str.substr(-6, 5), "World");
    ASSERT_EQ(str.substr(7, -1), "World");
    ASSERT_EQ(str.substr(-6, -1), "World");
    ASSERT_EQ(str.substr(0, 20), "Hello, World!");
    ASSERT_EQ(str.substr(20, 5), "");
    ASSERT_EQ(str.substr(-20, 5), "Hello");
    ASSERT_EQ(str.substr(-20, -1), "Hello, World");
    ASSERT_EQ(str.substr(0, -20), "");
}

TEST(string, split) {
    String str("one,two,three,four");
    String dim(",");
    Array result = str.split(dim, 2);
    ASSERT_EQ(result.length(), 2);
    ASSERT_STREQ(result[0].toCString(), "one");
    ASSERT_STREQ(result.get(0).toCString(), "one");
    ASSERT_STREQ(result[1].toCString(), "two,three,four");

    result = str.split(dim);
    ASSERT_EQ(result.length(), 4);
    ASSERT_STREQ(result[0].toCString(), "one");
    ASSERT_STREQ(result[1].toCString(), "two");
    ASSERT_STREQ(result[2].toCString(), "three");
    ASSERT_STREQ(result[3].toCString(), "four");
}

TEST(string, replace) {
    String str("<h1>hello world!</h1>");
    str = str.stripTags("<br>");
    ASSERT_TRUE(str.equals(std::string("hello world!")));

    auto s1 = "'hello world'";
    String s2("'hello world'");
    auto s3 = s2.addSlashes();
    ASSERT_TRUE(s3.equals(std::string("\\'hello world\\'")));

    s3 = s3.stripSlashes();
    ASSERT_TRUE(s3.equals(s1));
}

TEST(string, basename) {
    String path("/path/to/file.txt");
    String suffix(".txt");
    ASSERT_EQ(path.basename(suffix), "file");
    ASSERT_EQ(path.basename(String("")), "file.txt");
    path.print();
}

TEST(string, dirname) {
    String path("/path/to/file.txt");
    ASSERT_EQ(path.dirname(), "/path/to");
    path.print();
}

TEST(string, move_ctor) {
    String s("abc");
    String t(std::move(s));
    EXPECT_STREQ(t.data(), "abc");
    EXPECT_EQ(s.str(), nullptr);
}

TEST(string, empty_str) {
    String empty_str{};
    ASSERT_EQ(empty_str.length(), 0);
    empty_str.append("hello world");
    ASSERT_EQ(empty_str.length(), 11);
}

TEST(string, empty_str_equals_zero) {
    String empty_str;
    empty_str = "";
    var zero_v = 0;
    ASSERT_FALSE(empty_str.equals(zero_v));

    zval result;
    ASSERT_EQ(is_equal_function(&result, empty_str.ptr(), zero_v.ptr()), SUCCESS);
    ASSERT_EQ(Z_TYPE(result), IS_FALSE);
}

TEST(string, unset) {
    String s("hello");
    ASSERT_EQ(s.length(), 5);
    s.unset();
    ASSERT_EQ(s.str(), zend_empty_string);
    ASSERT_EQ(s.length(), 0);

    s.append("next");
    ASSERT_STREQ(s.data(), "next");
}

TEST(string, zval_to_str) {
    zval v;
    ZVAL_LONG(&v, 1999);
    String s(&v);
    ASSERT_STREQ(s.toCString(), "1999");
}

TEST(string, offsetSet) {
    String s("hello world");
    s.offsetSet(0, "H");
    ASSERT_STREQ(s.offsetGet(0).toCString(), "H");

    var sk = "1";
    s.offsetSet(sk, "E");
    ASSERT_STREQ(s.offsetGet(1).toCString(), "E");
    ASSERT_STREQ(s.offsetGet(sk).toCString(), "E");

    ASSERT_STREQ(s.offsetGet(999).toCString(), "");
}

TEST(string, cow) {
    String s("hello");
    auto s2 = s;
    s.offsetSet(0, "X");
    ASSERT_STREQ(s.toCString(), "Xello");
    ASSERT_STREQ(s2.toCString(), "hello");
}

TEST(string, update) {
    Array wordList{"hot", "dog", "dot"};
    var newWordList = array_flip(wordList);

    String s1("hot");
    ASSERT_TRUE(newWordList.offsetExists(s1));

    s1.offsetSet(0, "t");
    ASSERT_FALSE(newWordList.offsetExists(s1));

    String s2("aot");
    s2.offsetSet(0, "d");
    ASSERT_TRUE(newWordList.offsetExists(s2));
}

TEST(string, assign) {
    String s;
    s = php::toInt((php::Int) 100L);
    ASSERT_STREQ(s.toCString(), "100");

    s = 3.0;
    ASSERT_STREQ(s.toCString(), "3");

    s = true;
    ASSERT_STREQ(s.toCString(), "1");

    s = false;
    ASSERT_STREQ(s.toCString(), "");
}

TEST(string, variant_lvalue_preserves_conversion_and_writable_views) {
    Variant source("text");
    String target;
    target = source;
    target.append("!");
    EXPECT_EQ(source.toStdString(), "text");
    EXPECT_EQ(target.toStdString(), "text!");

    String view(target.ptr(), Ctor::Indirect);
    view = source;
    EXPECT_TRUE(view.isIndirect());
    EXPECT_EQ(target.toStdString(), "text");

    const Variant number(123);
    target = number;
    EXPECT_EQ(target.toStdString(), "123");
    Variant other(source.ptr(), Ctor::Indirect);
    target = other;
    source = "replaced";
    EXPECT_EQ(target.toStdString(), "text");
}

TEST(string, copy_assignment_preserves_shared_buffers_and_indirect_slots) {
    const String source("shared");
    String target("previous");
    target = source;
    ASSERT_EQ(target.str(), source.str());
    auto *storage = source.str();
    const auto refs = GC_REFCOUNT(storage);
    target = source;
    const auto &same = target;
    target = same;
    EXPECT_EQ(GC_REFCOUNT(storage), refs);
    target.append("!");
    EXPECT_EQ(source.toStdString(), "shared");
    EXPECT_EQ(target.toStdString(), "shared!");

    String view(target.ptr(), Ctor::Indirect);
    view = source;
    EXPECT_TRUE(view.isIndirect());
    EXPECT_EQ(target.str(), source.str());
    const String literal(ZEND_STRL("persistent"), true);
    target = literal;
    EXPECT_EQ(target.str(), literal.str());
    EXPECT_FALSE(Z_REFCOUNTED_P(target.const_ptr()));
}

TEST(string, move_assignment_keeps_writable_views_and_shared_buffers) {
    String value("shared");
    String alias(value);
    auto *old = value.str();
    value = std::move(alias);
    EXPECT_EQ(value.str(), old);
    EXPECT_TRUE(alias.isUndef());
    auto &same = value;
    value = std::move(same);
    EXPECT_EQ(value.toStdString(), "shared");

    String view(value.ptr(), Ctor::Indirect);
    view = String("updated");
    EXPECT_TRUE(view.isIndirect());
    EXPECT_EQ(value.toStdString(), "updated");
    String copied;
    copied = std::move(view);
    EXPECT_TRUE(view.isIndirect());
    value.append("!");
    EXPECT_EQ(copied.toStdString(), "updated");
}
