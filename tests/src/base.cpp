#include "phpx_test.h"
#include "phpx_func.h"

#include <limits>
#include <type_traits>

using namespace php;

static_assert(std::is_same_v<decltype(concat(ArgList{})), String>);
static_assert(std::is_same_v<decltype(concat(Variant{}, Variant{})), String>);
static_assert(std::is_same_v<decltype(Variant{}.concat(Variant{})), String>);

TEST(base, error) {
    error(E_WARNING, "php error: %s, ErrorCode: %d", "hello world", 1001);
}

TEST(base, constant) {
    auto c = constant("PHP_VERSION");
    ASSERT_TRUE(c.isString());
    ASSERT_GT(c.length(), 3);
    ASSERT_EQ(c.toString(), get_runtime_php_version());
}

TEST(base, constant2) {
    define("IA", 6492);
    auto c = constant("IA");
    ASSERT_TRUE(c.isInt());
    ASSERT_EQ(c.toInt(), 6492);

    auto c3 = constant("DateTime", "XXTT2");
    ASSERT_TRUE(c3.isNull());

    try_call([]() { auto c4 = constant("XXTT3"); }, "Undefined constant \"XXTT3\"");

    auto c4 = constant("PDO", "PARAM_STMT");
    ASSERT_EQ(c4.toInt(), 4);

    auto c5 = constant("Pdo::PARAM_STMT");
    ASSERT_EQ(c5.toInt(), 4);

    auto ce = getClassEntrySafe("PDO");
    auto c6 = constant(ce, "PARAM_STMT");
    ASSERT_EQ(c6.toInt(), 4);

    auto c7 = constant(nullptr, "PHP_VERSION");
    ASSERT_TRUE(c7.isString());
    ASSERT_GT(c7.length(), 3);

    auto c8 = constant("PDO", "XXTT2");
    ASSERT_TRUE(c8.isNull());
}

TEST(base, constant_internal_enum_case) {
    // An enum case of an internal class is materialised on first access, so
    // reading the constants table directly hands back a value that is not a
    // usable object yet.
    auto *ce = getClassEntrySafe("RoundingMode");
    ASSERT_NE(ce, nullptr);

    auto by_entry = constant(ce, "HalfEven");
    ASSERT_TRUE(by_entry.isObject());
    ASSERT_STREQ(ZSTR_VAL(by_entry.ce()->name), "RoundingMode");
    ASSERT_STREQ(Object(by_entry).get("name").toCString(), "HalfEven");

    auto by_name = constant("RoundingMode", "HalfEven");
    ASSERT_TRUE(by_name.isObject());
    ASSERT_STREQ(ZSTR_VAL(by_name.ce()->name), "RoundingMode");
    ASSERT_EQ(by_entry.object(), by_name.object());

    // The evaluated enum case is cached in the class constants table and
    // remains the same singleton object on subsequent entry-based reads.
    auto repeated = constant(ce, "HalfEven");
    ASSERT_TRUE(repeated.isObject());
    ASSERT_EQ(by_entry.object(), repeated.object());
}

TEST(base, constant_by_entry_missing) {
    auto *ce = getClassEntrySafe("RoundingMode");
    ASSERT_NE(ce, nullptr);

    bool threw = false;
    try {
        (void) constant(ce, "PHPX_MISSING_CASE");
    } catch (zend_object *) {
        threw = true;
        auto exception = catchException();
        ASSERT_STREQ(exception.call("getMessage").toCString(), "Undefined constant RoundingMode::PHPX_MISSING_CASE");
    }
    ASSERT_TRUE(threw);
}

TEST(base, constant_namespace_fallback) {
    define("PHPX_GLOBAL_FALLBACK_ONLY", "global");
    define("PhpX\\Runtime\\PHPX_NAMESPACE_VALUE", "namespaced");
    define("PHPX_NAMESPACE_VALUE", "wrong-global");

    auto global = constant("PhpX\\Runtime\\PHPX_GLOBAL_FALLBACK_ONLY", ConstantLookup::UnqualifiedInNamespace);
    ASSERT_STREQ(global.toCString(), "global");

    auto namespaced = constant("PhpX\\Runtime\\PHPX_NAMESPACE_VALUE", ConstantLookup::UnqualifiedInNamespace);
    ASSERT_STREQ(namespaced.toCString(), "namespaced");
}

TEST(base, echo) {
    echo("php error: %s, ErrorCode: %d\n", "hello world", 1001);

    String s("hello world\n");
    echo(s);

    var b = 2026;
    echo(b);
    echo("\n");
    echo((Int) 1987L);
    echo("\n");
    echo(3.1415926);
    echo("\n");
}

TEST(base, echo_float_matches_php) {
    Variant native_echo = eval("return static function (float $value): void { echo $value; };");
    const Float values[] = {0.0,
                            -0.0,
                            1.0,
                            -42.5,
                            0.1 + 0.2,
                            1.23456789,
                            1.0e20,
                            1.0e-20,
                            std::numeric_limits<Float>::max(),
                            std::numeric_limits<Float>::min(),
                            std::numeric_limits<Float>::denorm_min(),
                            std::numeric_limits<Float>::infinity(),
                            -std::numeric_limits<Float>::infinity(),
                            std::numeric_limits<Float>::quiet_NaN()};

    for (Float value : values) {
        SCOPED_TRACE(value);
        ob_start();
        native_echo({value});
        const auto expected = ob_get_clean().toStdString();

        ob_start();
        echo(value);
        EXPECT_EQ(ob_get_clean().toStdString(), expected);
    }
}

TEST(base, echo_float_honors_precision) {
    Variant native_echo = eval("return static function (float $value): void { echo $value; };");
    const Variant previous_precision = call("ini_get", {"precision"});

    for (const auto *precision : {"3", "14", "17", "-1"}) {
        SCOPED_TRACE(precision);
        call("ini_set", {"precision", precision});
        for (Float value : {1.23456789, 0.1 + 0.2, 1.0e20}) {
            SCOPED_TRACE(value);
            ob_start();
            native_echo({value});
            const auto expected = ob_get_clean().toStdString();

            ob_start();
            echo(value);
            EXPECT_EQ(ob_get_clean().toStdString(), expected);
        }
    }

    call("ini_set", {"precision", previous_precision});
}

TEST(base, define) {
    define("test_var1", PHP_VERSION);
    auto c = constant("test_var1");
    ASSERT_TRUE(c.isString());
    ASSERT_GT(c.length(), 0);
    ASSERT_STREQ(c.toCString(), PHP_VERSION);

    define("test_var2", PHP_VERSION_ID);
    c = constant("test_var2");
    ASSERT_TRUE(c.isInt());
    ASSERT_EQ(c.toInt(), PHP_VERSION_ID);

    Array array;
    array.set("PHP_MAJOR_VERSION", PHP_MAJOR_VERSION);
    array.set("PHP_MINOR_VERSION", PHP_MINOR_VERSION);
    define("test_var3", array);
    c = constant("test_var3");
    ASSERT_TRUE(c.isArray());
    ASSERT_EQ(c.length(), 2);

    Array arr2(c);
    ASSERT_EQ(arr2["PHP_MAJOR_VERSION"].toInt(), PHP_MAJOR_VERSION);
}

TEST(base, include1) {
    std::string tmp_file = "/tmp/include_test.php";
    std::string tmp_file2 = "/tmp/tmp_file.txt";

    file_put_contents(tmp_file,
                      "<?php file_put_contents('" + tmp_file2 + "', 'hello phpx'); return PHP_VERSION_ID; ?>");
    auto retval = include(tmp_file);
    ASSERT_TRUE(retval.isInt());
    ASSERT_EQ(retval.toInt(), get_runtime_php_version_id());
}

TEST(base, include2) {
    auto version = include(get_include_dir() + "/../include/return_const.php", INCLUDE_ONCE);
    ASSERT_EQ(version.toString(), get_runtime_php_version());

    auto rs1 = include(get_include_dir() + "/../include/return_const.php", INCLUDE_ONCE);
    ASSERT_TRUE(rs1.toBool());

    auto rs2 = include(get_include_dir() + "/../include/return_const.php", REQUIRE_ONCE);
    ASSERT_TRUE(rs2.toBool());

    auto rs3 = include(get_include_dir() + "/../include/not_exists.php", INCLUDE_ONCE);
    ASSERT_FALSE(rs3.toBool());
}

TEST(base, include3) {
    auto rs1 = include(get_include_dir() + "/../include/library.php", INCLUDE_ONCE);
    ASSERT_TRUE(rs1.isInt());
    ASSERT_EQ(rs1.toInt(), 1);

    auto rs2 = include(get_include_dir() + "/../include/library.php", INCLUDE_ONCE);
    ASSERT_TRUE(rs2.isTrue());
}

TEST(base, ini_get) {
    auto v = ini_get("post_max_size");
    ASSERT_GE(v.length(), 2);
    ASSERT_GE(v.toInt(), 8);
}

TEST(base, global) {
    auto server = global("_SERVER");
    ASSERT_TRUE(server.isArray());
    Array array(server);
    ASSERT_TRUE(array.exists("SHELL"));

    auto time = array["REQUEST_TIME"];
    ASSERT_TRUE(time.isInt());

    auto v2 = global("global_var_not_exists");
    ASSERT_FALSE(v2.toBool());
}

TEST(base, global2) {
    var gv;
    initGlobal("_SERVER", gv);
    ASSERT_TRUE(gv.isArray());

    auto g = global("_SERVER");
    g.offsetSet("test", 1999);

    auto g2 = global("_SERVER");
    ASSERT_TRUE(g2.isReference());
    ASSERT_EQ(g2.offsetGet("test").toInt(), 1999);

    var a;
    initGlobal("a", a);
    a = 100;
    ASSERT_EQ(global("a").toInt(), 100);

    unsetGlobal("a");
    ASSERT_TRUE(global("a").isNull());

    unsetGlobal("_SERVER");
    ASSERT_TRUE(global("_SERVER").isNull());
}

TEST(base, equals) {
    Variant v1((zend_long) UINT_MAX);
    auto v2 = random_int(1, 1000000);
    ASSERT_FALSE(v1.equals(v2));
    ASSERT_FALSE(v1.equals(v2, true));

    Variant v3 = std::to_string(UINT_MAX);
    ASSERT_TRUE(v3.equals(v1));
    ASSERT_FALSE(v3.equals(v1, true));
}

TEST(base, eval) {
    ob_start();
    eval("print_r(PHP_VERSION);");
    auto rs = ob_get_clean();
    ASSERT_TRUE(rs.isString());
    ASSERT_TRUE(str_contains(rs, get_runtime_php_version()).toBool());
}

TEST(base, eval2) {
    var rs;
    try {
        rs = eval("$array = [1999, rand()]; throw new Exception('phpx error');");
    } catch (zend_object *ex) {
        ASSERT_TRUE(rs.isNull());
        auto e = catchException();
        auto msg = e.call("getMessage");
        ASSERT_STREQ(msg.toCString(), "phpx error");
    }
}

TEST(base, exception) {
    bool done = false;

    try {
        auto e = newObject("RuntimeException", {"phpx exception test", 1999});
        throwException(e);
    } catch (zend_object *ex) {
        auto e = catchException();
        ASSERT_TRUE(e.getClassName().equals("RuntimeException"));
        auto msg = e.call("getMessage");

        ASSERT_TRUE(msg.isString());
        ASSERT_TRUE(str_contains(msg, "phpx exception test").isTrue());
        done = true;
    }

    ASSERT_TRUE(done);
}

TEST(base, exception2) {
    auto e = catchException();
    ASSERT_TRUE(e.isNull());
}

TEST(base, exception3) {
    try_call([]() { throwException("TestClassNotExists", "test"); }, "class 'TestClassNotExists' is undefined");
}

TEST(base, throw_non_throwable_object) {
    auto object = newObject("stdClass");

    try_call([&object]() { throwException(object); }, "Cannot throw objects that do not implement Throwable");
}

TEST(base, throw_object_chains_an_existing_exception_without_leaking) {
    Object original = newObject("RuntimeException", {"original"});
    Object replacement = newObject("RuntimeException", {"replacement"});
    const auto original_refs = original.getRefCount();
    const auto replacement_refs = replacement.getRefCount();

    try {
        throwException(original);
    } catch (zend_object *) {
        // Leave the first exception pending while throwing the replacement.
    }
    Object caught;
    try {
        throwException(replacement);
    } catch (zend_object *) {
        caught = catchException();
    }

    ASSERT_TRUE(caught.isObject());
    EXPECT_EQ(caught.object(), replacement.object());
    {
        Variant previous = caught.call("getPrevious");
        ASSERT_TRUE(previous.isObject());
        EXPECT_EQ(previous.object(), original.object());
    }
    EXPECT_EQ(original.getRefCount(), original_refs + 1);
    EXPECT_EQ(replacement.getRefCount(), replacement_refs + 1);
    caught.unset();
    replacement.unset();
    EXPECT_EQ(original.getRefCount(), original_refs);
}

TEST(base, throw_object_preserves_its_existing_previous_chain) {
    Object original = newObject("RuntimeException", {"original"});
    Object previous = newObject("RuntimeException", {"previous"});
    Object replacement = newObject("RuntimeException", {"replacement", 0, previous});
    try {
        throwException(original);
    } catch (zend_object *) {
    }
    Object caught;
    try {
        throwException(replacement);
    } catch (zend_object *) {
        caught = catchException();
    }

    ASSERT_TRUE(caught.isObject());
    Object first = caught.call("getPrevious");
    ASSERT_TRUE(first.isObject());
    EXPECT_EQ(first.object(), previous.object());
    Variant last = first.call("getPrevious");
    ASSERT_TRUE(last.isObject());
    EXPECT_EQ(last.object(), original.object());
}

TEST(base, throw_object_can_rethrow_the_same_object) {
    Object exception = newObject("RuntimeException", {"same object"});
    const auto refs = exception.getRefCount();
    try {
        throwException(exception);
    } catch (zend_object *) {
    }
    Object caught;
    try {
        throwException(exception);
    } catch (zend_object *) {
        caught = catchException();
    }

    ASSERT_TRUE(caught.isObject());
    EXPECT_EQ(caught.object(), exception.object());
    EXPECT_TRUE(caught.call("getPrevious").isNull());
    EXPECT_EQ(exception.getRefCount(), refs + 1);
    caught.unset();
    EXPECT_EQ(exception.getRefCount(), refs);
}

TEST(base, throw_object_preserves_a_pending_unwind_exit) {
    Object replacement = newObject("RuntimeException", {"replacement"});
    const auto refs = replacement.getRefCount();
    auto *exit = zend_create_unwind_exit();
    EG(exception) = exit;
    zend_object *caught = nullptr;
    try {
        throwException(replacement);
    } catch (zend_object *exception) {
        caught = exception;
    }
    EXPECT_EQ(caught, exit);
    EXPECT_EQ(EG(exception), exit);
    catchException();
    EXPECT_EQ(replacement.getRefCount(), refs);
}

TEST(base, throw_object_without_a_zend_frame) {
    const auto result = run_in_child_capture_stdout([]() {
        Object exception = newObject("RuntimeException", {"without frame"});
        auto *frame = EG(current_execute_data);
        zend_object *caught = nullptr;
        EG(current_execute_data) = nullptr;
        try {
            throwException(exception);
        } catch (zend_object *value) {
            caught = value;
        }
        const bool matched = caught == exception.object() && EG(exception) == caught;
        EG(current_execute_data) = frame;
        catchException();
        return matched ? 0 : 1;
    });
    EXPECT_TRUE(result.exited);
    EXPECT_EQ(result.exit_code, 0) << result.output;
}

TEST(base, throw_object_chains_exceptions_without_a_zend_frame) {
    const auto result = run_in_child_capture_stdout([]() {
        Object original = newObject("RuntimeException", {"original"});
        Object replacement = newObject("RuntimeException", {"replacement"});
        auto *frame = EG(current_execute_data);
        EG(current_execute_data) = nullptr;
        try {
            throwException(original);
        } catch (zend_object *) {
        }
        try {
            throwException(replacement);
        } catch (zend_object *) {
        }
        EG(current_execute_data) = frame;
        Object caught = catchException();
        if (!caught.isObject() || caught.object() != replacement.object()) {
            return 1;
        }
        Variant previous = caught.call("getPrevious");
        return previous.isObject() && previous.object() == original.object() ? 0 : 1;
    });
    EXPECT_TRUE(result.exited);
    EXPECT_EQ(result.exit_code, 0) << result.output;
}

TEST(base, toSize) {
    auto i1 = php::toSize("hello");
    ASSERT_EQ(i1, 0);

    auto i2 = php::toSize("2025");
    ASSERT_EQ(i2, 2025);

    auto i3 = php::toSize("17M");
    ASSERT_EQ(i3, 17 * 1024 * 1024);
}

TEST(base, concat) {
    var a("hello");
    var b("world");
    var c = concat(a, b);
    ASSERT_STREQ(c.toCString(), "helloworld");

    var d = concat({a, " ", b, "\n"});
    ASSERT_STREQ(d.toCString(), "hello world\n");

    auto e = concat(ArgList{});
    ASSERT_TRUE(e.isString());
    ASSERT_TRUE(e.empty());

    auto single = concat(ArgList{42});
    ASSERT_TRUE(single.isString());
    ASSERT_STREQ(single.data(), "42");

    var i = 1990;
    var f = concat({i, " ", 4.04});
    ASSERT_STREQ(f.toCString(), "1990 4.04");
    ASSERT_TRUE(i.isInt());

    auto member = Variant("member").concat(Variant(7));
    ASSERT_TRUE(member.isString());
    ASSERT_STREQ(member.data(), "member7");
}

TEST(base, compare) {
    var a("hello");
    var b("world");
    ASSERT_FALSE(equals(a, b));

    var c("hello");
    ASSERT_TRUE(equals(a, c));

    ASSERT_EQ(compare(1, 1), 0);
    ASSERT_EQ(compare(1, 2), -1);
    ASSERT_EQ(compare(2, 1), 1);

    ASSERT_EQ(compare(1.5, 1.5), 0);
    ASSERT_EQ(compare(1.5, 2.5), -1);
    ASSERT_EQ(compare(2.5, 1.5), 1);

    ASSERT_EQ(compare("a", "a"), 0);
    ASSERT_EQ(compare("a", "b"), -1);
    ASSERT_EQ(compare("b", "a"), 1);
}

TEST(base, exit) {
    int count = 1;
    try {
        ::usleep(100000);
        php::exit(250);
    } catch (zend_object *ex) {
        count++;
        auto e = catchException();
        ASSERT_TRUE(zend_is_graceful_exit(e.object()));
    }
    ASSERT_EQ(EG(exit_status), 250);
    ASSERT_EQ(count, 2);
}

TEST(base, exit2) {
    int count = 1;
    try {
        ::usleep(100000);
        php::exit("hello world\n");
    } catch (zend_object *ex) {
        count++;
        auto e = catchException();
        ASSERT_TRUE(zend_is_graceful_exit(e.object()));
    }
    ASSERT_EQ(EG(exit_status), 0);
    ASSERT_EQ(count, 2);
}

TEST(base, getInternalException) {
    auto ce1 = php::getClassEntry("Iterator");
    ASSERT_NE(ce1, nullptr);
    ASSERT_STREQ(ce1->name->val, "Iterator");

    auto ce2 = php::getClassEntry("IteratorAggregate");
    ASSERT_NE(ce2, nullptr);
    ASSERT_STREQ(ce2->name->val, "IteratorAggregate");
}

TEST(base, call_bad_func) {
    try {
        call("func_not_exists");
    } catch (zend_object *ex) {
        auto e = catchException();
        auto msg = e.call("getMessage");
        ASSERT_TRUE(str_contains(msg, "Invalid callback func_not_exists").toBool());
    }
}

TEST(base, getFunction) {
    auto fn1 = getFunction("var_dump");
    ASSERT_NE(fn1, nullptr);

    try_call([]() { auto fn2 = getFunction("func_not_exists"); }, "function 'func_not_exists' is undefined");

    auto fn3 = getFunction("DateTime::createFromFormat");
    ASSERT_NE(fn3, nullptr);
}

TEST(base, is_callable_ex) {
    var fn1("var_dump");
    var fn2("foo");
    zend_string *fname;
    zend_fcall_info_cache fcc;

    ASSERT_TRUE(zend_is_callable_ex(fn1.ptr(), nullptr, 0, &fname, &fcc, nullptr));
    ASSERT_STREQ(fname->val, "var_dump");
    zend_string_release(fname);

    ASSERT_FALSE(zend_is_callable_ex(fn2.ptr(), nullptr, 0, &fname, &fcc, nullptr));
    ASSERT_STREQ(fname->val, "foo");
    zend_string_release(fname);
}

TEST(base, call) {
    auto fn1 = getFunction("php_uname");
    auto rt1 = call(fn1, {"m"});
    ASSERT_STREQ(rt1.toCString(), get_machine_architecture().toCString());

    auto fn2 = getFunction("posix_getpid");
    auto rt2 = call(fn2);
    ASSERT_EQ(rt2.toInt(), getpid());
}

TEST(base, staticMethod1) {
    auto ce = getClassEntry("DateTime");
    auto fn = getMethod(ce, "createFromFormat");

    try_call([ce]() { auto fn2 = getMethod(ce, "methodNotExists"); },
             "method 'DateTime::methodNotExists' is undefined");

    auto o = call(ce, fn, {"j-M-Y", "15-Feb-2009"}).toObject();
    auto rs = o.call("format", {"Y-m-d"});
    ASSERT_STREQ(rs.toCString(), "2009-02-15");
}

TEST(base, staticMethod2) {
    auto ce = getClassEntry("Phar");
    auto fn = getMethod(ce, "getSupportedCompression");
    auto arr = call(ce, fn).toArray();
    ASSERT_TRUE(in_array("GZ", arr));
}

TEST(base, hasStaticProperty) {
    // Include test library file
    include(get_include_dir() + "/library.php", INCLUDE_ONCE);

    ASSERT_TRUE(hasStaticProperty("TestClass", "propInt"));
    ASSERT_TRUE(hasStaticProperty("TestClass", "propString"));
    ASSERT_TRUE(hasStaticProperty("TestClass2", "propInt"));

    ASSERT_FALSE(hasStaticProperty("TestClass", "propBool"));
    ASSERT_FALSE(hasStaticProperty("TestClass2", "propInt2"));
    ASSERT_FALSE(hasStaticProperty("TestClass2", "propBool"));

    ASSERT_FALSE(hasStaticProperty("TestClass", "nonExistentProp"));

    // Test non-existent class - should throw exception
    try_call([]() { hasStaticProperty("NonExistentClass", "someProp"); }, "class 'NonExistentClass' is undefined.");

    // Test empty class name
    try_call([]() { hasStaticProperty("", "someProp"); }, "class '' is undefined.");

    ASSERT_FALSE(hasStaticProperty("stdClass", "anyProp"));

    // DateTime has no static properties
    ASSERT_FALSE(hasStaticProperty("DateTime", "ATOM"));
    ASSERT_FALSE(hasStaticProperty("DateTime", "NONEXISTENT_CONSTANT"));
}

TEST(base, debugInfo) {
    enableDebugInfo(true);
    traceDebugInfo("test.php", 999);

    try {
        throwError("phpx error");
    } catch (zend_object *ex) {
        auto e = php::catchException();
        auto f = e.call("getFile");
        auto l = e.call("getLine");

        ASSERT_STREQ(f.toCString(), "test.php");
        ASSERT_EQ(l.toInt(), 999);
    }
}

TEST(base, getPropertyOffset) {
    try_call([]() { auto offset1 = getPropertyOffset("TestClassNotExists", "propXt"); },
             "class 'TestClassNotExists' is undefined.");
}

TEST(base, call_array) {
    auto fn = getFunction("substr_compare");
    Array arr({"abcde", "bc", 1, 3});
    auto rs = call(fn, arr);
    ASSERT_EQ(rs.toInt(), 1);
}

TEST(base, toReference1) {
    include(get_include_dir() + "/library.php", INCLUDE_ONCE);

    auto obj = newObject("TestClass2");
    auto v1 = obj.attr("propArray2").item("value");
    ASSERT_STREQ(v1.toCString(), "hello");

    auto ref = toReference(obj,
                           {
                               {PropertyFetch, "propArray2"},
                               {ArrayDimFetch, "value"},
                           });
    ref = "swoole";

    auto v2 = obj.attr("propArray2").item("value");
    ASSERT_STREQ(v2.toCString(), "swoole");
}

TEST(base, toReference2) {
    include(get_include_dir() + "/library.php", INCLUDE_ONCE);

    Array arr;
    auto obj = newObject("TestClass2");
    arr.set("object", obj);

    auto v1 = arr.item("object").attr("propInt2");
    ASSERT_EQ(v1.toInt(), 0);

    auto ref = toReference(arr,
                           {
                               {ArrayDimFetch, "object"},
                               {PropertyFetch, "propInt2"},
                           });
    ref = 2026;
    auto v2 = arr.item("object").attr("propInt2");
    ASSERT_EQ(v2.toInt(), 2026);
}

TEST(base, toReference_creates_missing_array_element) {
    auto object = newObject("stdClass");
    object.set("values", Array{});

    auto ref = toReference(object,
                           {
                               {PropertyFetch, "values"},
                               {ArrayDimFetch, "created"},
                           });
    ref = 42;

    ASSERT_EQ(object.attr("values").offsetGet("created").toInt(), 42);
}

TEST(base, named_args) {
    include(get_include_dir() + "/library.php", INCLUDE_ONCE);
    Array name_args;
    name_args.set("vip", true);
    name_args.set("city", "shanghai");

    auto fn = getFunction("createUser");
    auto rs = call(fn, {"Charlie", 22}, name_args.array());
    ASSERT_TRUE(rs.item("vip").toBool());
}

TEST(base, fixed_args_use_materialized_contiguous_values_without_dynamic_storage) {
    eval("function phpx_fixed_arg_identity(int $value): int { return $value; }");

    Array values{7};
    std::array<Variant, 1> args{
        Variant{values.item(0).const_ptr(), Ctor::CopyRef}};
    ASSERT_FALSE(args[0].isIndirect());

    auto result = call(getFunction("phpx_fixed_arg_identity"), args);
    ASSERT_EQ(result.toInt(), 7);
    values.set(0, 9);
    ASSERT_EQ(args[0].toInt(), 7);
}

TEST(base, call_static_method_resolves_dynamic_class_and_method_without_callable_string) {
    eval(R"PHP(
        class PhpxStaticCallFirst {
            public static function run(int $value): string { return 'first:' . $value; }
            public function instanceMethod(): void {}
            public static function named(int $value, string $suffix = '!'): string {
                return $value . $suffix;
            }
        }
        class PhpxStaticCallSecond {
            public static function run(int $value): string { return 'second:' . $value; }
        }
        class PhpxStaticCallMagic {
            public static function __callStatic(string $name, array $args): string {
                return 'magic-' . $name . ':' . $args[0];
            }
        }
    )PHP");

    String class_name = "PhpxStaticCallFirst";
    String method = "run";
    std::array<Variant, 1> args{1};
    EXPECT_EQ(callStaticMethod(class_name, method, args).toString(), "first:1");

    class_name = String("PhpxStaticCallSecond");
    args[0] = 2;
    EXPECT_EQ(callStaticMethod(class_name, method, args).toString(), "second:2");

    Object object = newObject("PhpxStaticCallFirst");
    args[0] = 3;
    EXPECT_EQ(callStaticMethod(object, method, args).toString(), "first:3");

    auto *class_entry = getClassEntrySafe("PhpxStaticCallFirst");
    Array named_args;
    named_args.set("suffix", "?");
    args[0] = 4;
    EXPECT_EQ(callStaticMethod(class_entry, "named", args, named_args.array()).toString(), "4?");

    args[0] = 5;
    EXPECT_EQ(callStaticMethod(getClassEntrySafe("PhpxStaticCallMagic"), "missing", args).toString(),
              "magic-missing:5");
    args[0] = 6;
    EXPECT_EQ(callStaticMethod(getClassEntrySafe("PhpxStaticCallMagic"), "missing", args).toString(),
              "magic-missing:6");

    try_call(
        [&]() { (void) callStaticMethod(class_entry, "instanceMethod"); },
        "Non-static method PhpxStaticCallFirst::instanceMethod() cannot be called statically");
    try_call(
        [&]() { (void) callStaticMethod(class_entry, "missing"); },
        "Call to undefined method PhpxStaticCallFirst::missing()");
}
