#include "phpx_test.h"

using namespace php;

namespace {

Array makeOptions(const StdStrKeyMap &values) {
    return Array(values);
}

bool isInstanceOf(const Variant &value, const char *name) {
    return value.isObject() && Object(value).instanceOf(name);
}

void defineUnserializeFixtures() {
    eval(R"PHP(
        if (!class_exists('PhpxUnserializeData', false)) {
            class PhpxUnserializeData {
                public int $value = 42;
                public function __unserialize(array $data): void {
                    ++$GLOBALS['phpx_unserialize_calls'];
                    $this->value = $data['value'];
                }
            }
            class PhpxUnserializeWakeup {
                public function __wakeup(): void { ++$GLOBALS['phpx_wakeup_calls']; }
            }
            class PhpxUnserializeClassName {
                public function __toString(): string {
                    ($GLOBALS['phpx_unserialize_callback'])();
                    return 'PhpxUnserializeData';
                }
            }
            // Keep the C-format hook to exercise nested calls sharing Zend's
            // reference table; the modern hooks avoid interface deprecation.
            class PhpxNestedUnserialize implements Serializable {
                public function serialize(): string { return ''; }
                public function unserialize(string $data): void {
                    ($GLOBALS['phpx_unserialize_callback'])();
                }
                public function __serialize(): array { return []; }
                public function __unserialize(array $data): void {}
            }
        }
        $GLOBALS['phpx_unserialize_calls'] = 0;
        $GLOBALS['phpx_wakeup_calls'] = 0;
        $GLOBALS['phpx_unserialize_callback'] = null;
    )PHP");
}

Variant objectPayload() {
    return eval("return serialize(['object' => new PhpxUnserializeData(), 'wakeup' => new PhpxUnserializeWakeup(), "
                "'value' => 7]);");
}

std::string optionError(const Array &options, bool native) {
    try {
        var input = "i:1;";
        if (native) {
            call("unserialize", {input, options});
        } else {
            input.unserialize(options);
        }
    } catch (zend_object *) {
        auto exception = catchException();
        std::string message = exception.call("getMessage").toStdString();
        auto option = message.find("Option ");
        if (option != std::string::npos) {
            message.erase(0, option);
        }
        return std::string(ZSTR_VAL(exception.ce()->name)) + ": " + message;
    }
    ADD_FAILURE() << "Expected an invalid-option exception";
    return {};
}

}  // namespace

TEST(unserialize, default_and_explicit_true_preserve_object_hooks) {
    defineUnserializeFixtures();
    var input = objectPayload();
    for (bool explicit_options : {false, true}) {
        var result =
            explicit_options ? input.unserialize(makeOptions({{"allowed_classes", true}})) : input.unserialize();
        ASSERT_TRUE(isInstanceOf(result.offsetGet("object"), "PhpxUnserializeData"));
        ASSERT_EQ(result.offsetGet("object").attr("value"), 42);
        ASSERT_TRUE(isInstanceOf(result.offsetGet("wakeup"), "PhpxUnserializeWakeup"));
        ASSERT_EQ(result.offsetGet("value"), 7);
    }
    ASSERT_EQ(global("phpx_unserialize_calls"), 2);
    ASSERT_EQ(global("phpx_wakeup_calls"), 2);
}

TEST(unserialize, false_and_empty_allowlist_disable_object_hooks) {
    defineUnserializeFixtures();
    var input = objectPayload();
    for (const Variant &classes : {Variant(false), Variant(Array{})}) {
        auto result = input.unserialize(makeOptions({{"allowed_classes", classes}}));
        ASSERT_TRUE(isInstanceOf(result.offsetGet("object"), "__PHP_Incomplete_Class"));
        ASSERT_TRUE(isInstanceOf(result.offsetGet("wakeup"), "__PHP_Incomplete_Class"));
        ASSERT_EQ(result.offsetGet("value"), 7);
    }
    ASSERT_EQ(global("phpx_unserialize_calls"), 0);
    ASSERT_EQ(global("phpx_wakeup_calls"), 0);
}

TEST(unserialize, allowlist_is_case_insensitive_and_exact) {
    defineUnserializeFixtures();
    var input = objectPayload();
    auto result = input.unserialize(makeOptions({{"allowed_classes", Array{"phpxunserializedata"}}}));
    ASSERT_TRUE(isInstanceOf(result.offsetGet("object"), "PhpxUnserializeData"));
    ASSERT_TRUE(isInstanceOf(result.offsetGet("wakeup"), "__PHP_Incomplete_Class"));
    ASSERT_EQ(global("phpx_unserialize_calls"), 1);
    ASSERT_EQ(global("phpx_wakeup_calls"), 0);
}

TEST(unserialize, failed_parse_stays_null_and_valid_false_stays_false) {
    Array options = makeOptions({{"allowed_classes", false}});
    for (auto input : {"", "-----", "a:1:{i:0;", "a:2:{i:0;s:3:\"old\";i:1;"}) {
        SCOPED_TRACE(input);
        ASSERT_TRUE(Variant(input).unserialize().isNull());
        ASSERT_TRUE(Variant(input).unserialize(options).isNull());
    }
    ASSERT_TRUE(Variant("N;").unserialize(options).isNull());
    auto value = Variant("b:0;").unserialize(options);
    ASSERT_TRUE(value.isBool());
    ASSERT_FALSE(value.toBool());
    ASSERT_TRUE(Variant("b:0;").unserialize().isBool());
    try_call([&]() { Variant(42).unserialize(options); }, "unserialize() expects a string");
}

TEST(unserialize, invalid_options_match_php_exception_types_and_messages) {
    for (const Array &options : {
             makeOptions({{"allowed_classes", 42}}),
             makeOptions({{"allowed_classes", null}}),
             makeOptions({{"allowed_classes", Array{42}}}),
             makeOptions({{"allowed_classes", Array{"not a class name"}}}),
             makeOptions({{"allowed_classes", Array{newObject("stdClass")}}}),
             makeOptions({{"max_depth", "2"}}),
             makeOptions({{"max_depth", -1}}),
         }) {
        auto native = optionError(options, true);
        ASSERT_EQ(optionError(options, false), native);
    }
    ASSERT_EQ(Variant("i:1;").unserialize(Array{}), 1);
}

TEST(unserialize, max_depth_limits_and_zero_unlimited_match_php) {
    var input = "a:1:{i:0;a:1:{i:0;i:42;}}";
    eval(R"PHP(
        $GLOBALS['phpx_unserialize_warnings'] = [];
        set_error_handler(static function ($severity, $message) {
            $GLOBALS['phpx_unserialize_warnings'][] = $message;
            return true;
        });
    )PHP");
    auto limited = input.unserialize(makeOptions({{"max_depth", 1}}));
    eval("restore_error_handler();");
    ASSERT_TRUE(limited.isNull());
    ASSERT_EQ(global("phpx_unserialize_warnings").length(), 1);
    ASSERT_NE(global("phpx_unserialize_warnings").offsetGet(0).toStdString().find("Maximum depth of 1 exceeded"),
              std::string::npos);
    for (int depth : {0, 2}) {
        auto actual = input.unserialize(makeOptions({{"max_depth", depth}}));
        auto expected = call("unserialize", {input, makeOptions({{"max_depth", depth}})});
        ASSERT_TRUE(actual.same(expected));
    }
    // A failing limited call must not affect later calls without options.
    ASSERT_TRUE(input.unserialize().isArray());
}

TEST(unserialize, allowed_magic_method_exceptions_propagate_and_release_context) {
    eval(R"PHP(
        class PhpxUnserializeOptionThrow {
            public function __unserialize(array $data): void { throw new RuntimeException('option hook failed'); }
        }
    )PHP");
    var input = newObject("PhpxUnserializeOptionThrow").serialize();
    try_call([&]() { input.unserialize(makeOptions({{"allowed_classes", true}})); }, "option hook failed");
    ASSERT_TRUE(isInstanceOf(input.unserialize(makeOptions({{"allowed_classes", false}})), "__PHP_Incomplete_Class"));
    ASSERT_EQ(Variant("i:42;").unserialize(), 42);
}

TEST(unserialize, nested_calls_restore_outer_class_policy_on_success_and_error) {
    for (bool invalid : {false, true}) {
        defineUnserializeFixtures();
        var inner = newObject("PhpxUnserializeData").serialize();
        bool called = false;
        auto callback = newClosure([&](INTERNAL_FUNCTION_PARAMETERS, Object &, Args &) -> Variant {
            called = true;
            if (invalid) {
                try_call([&]() { inner.unserialize(makeOptions({{"allowed_classes", true}, {"max_depth", -1}})); },
                         "max_depth");
            } else {
                auto nested = inner.unserialize(makeOptions({{"allowed_classes", true}, {"max_depth", 0}}));
                EXPECT_TRUE(isInstanceOf(nested, "PhpxUnserializeData"));
            }
            return {};
        });
        global("phpx_unserialize_callback") = callback;
        var input = eval(R"PHP(
            return 'a:2:{i:0;C:' . strlen('PhpxNestedUnserialize') . ':"PhpxNestedUnserialize":0:{}i:1;'
                . serialize(new PhpxUnserializeData()) . '}';
        )PHP");
        auto result =
            input.unserialize(makeOptions({{"allowed_classes", Array{"PhpxNestedUnserialize"}}, {"max_depth", 2}}));
        eval("unset($GLOBALS['phpx_unserialize_callback']);");
        ASSERT_TRUE(called);
        ASSERT_TRUE(isInstanceOf(result.offsetGet(0), "PhpxNestedUnserialize"));
        ASSERT_TRUE(isInstanceOf(result.offsetGet(1), "__PHP_Incomplete_Class"));
        ASSERT_EQ(global("phpx_unserialize_calls"), invalid ? 0 : 1);
    }
}

TEST(unserialize, nested_result_slots_survive_until_outer_native_or_phpx_parse_finishes) {
    for (bool native_outer : {false, true}) {
        for (bool failed_inner : {false, true}) {
            SCOPED_TRACE(native_outer ? "native outer parse" : "PHPX outer parse");
            SCOPED_TRACE(failed_inner ? "failed inner parse" : "successful inner parse");
            defineUnserializeFixtures();
            bool called = false;
            auto callback = newClosure([&](INTERNAL_FUNCTION_PARAMETERS, Object &, Args &) -> Variant {
                called = true;
                Variant input = failed_inner ? "a:2:{i:0;i:42;i:1;" : "a:1:{i:0;i:42;}";
                auto nested = input.unserialize();
                EXPECT_EQ(nested.isNull(), failed_inner);
                // The outer payload will refer to this parse's root and its
                // first value after this local result has been destroyed.
                return {};
            });
            global("phpx_unserialize_callback") = callback;
            Variant input = "a:3:{i:0;C:21:\"PhpxNestedUnserialize\":0:{}i:1;R:3;i:2;R:4;}";
            auto result = native_outer ? call("unserialize", {input}) : input.unserialize();
            eval("unset($GLOBALS['phpx_unserialize_callback']);");
            ASSERT_TRUE(called);
            if (failed_inner) {
                // Zend invalidates references added by a failed nested parse.
                ASSERT_TRUE(native_outer ? result.isFalse() : result.isNull());
                continue;
            }
            ASSERT_TRUE(result.isArray());
            ASSERT_EQ(result.offsetGet(1).offsetGet(0), 42);
            ASSERT_EQ(result.offsetGet(2), 42);
            result.item(2, true) = 99;
            ASSERT_EQ(result.offsetGet(1).offsetGet(0), 99);
        }
    }
}

TEST(unserialize, result_references_and_cycles_survive_context_cleanup) {
    Variant input = "a:2:{i:0;s:5:\"value\";i:1;R:2;}";
    auto result = input.unserialize();
    result.item(0, true) = "changed";
    ASSERT_EQ(result.offsetGet(1), "changed");

    Variant cyclic_input = "O:8:\"stdClass\":1:{s:4:\"self\";r:1;}";
    auto cyclic = cyclic_input.unserialize();
    ASSERT_TRUE(cyclic.isObject());
    ASSERT_EQ(cyclic.attr("self").object(), cyclic.object());
    auto weak = callStaticMethod("WeakReference", "create", {cyclic});
    cyclic.unset();
    call("gc_collect_cycles");
    ASSERT_TRUE(weak.call("get").isNull());
}

TEST(unserialize, stringable_class_names_cannot_invalidate_source_or_options) {
    defineUnserializeFixtures();
    var input = newObject("PhpxUnserializeData").serialize();
    var names = Array{newObject("PhpxUnserializeClassName")};
    auto names_reference = names.toReference();
    Array options = makeOptions({{"allowed_classes", Variant(&names_reference)}});
    auto callback = newClosure([&](INTERNAL_FUNCTION_PARAMETERS, Object &, Args &) -> Variant {
        input = "replaced";
        names = Array{};
        options = Array{};
        return {};
    });
    global("phpx_unserialize_callback") = callback;
    auto result = input.unserialize(options);
    eval("unset($GLOBALS['phpx_unserialize_callback']);");
    ASSERT_TRUE(isInstanceOf(result, "PhpxUnserializeData"));
    ASSERT_EQ(result.attr("value"), 42);
    ASSERT_EQ(input, "replaced");
    ASSERT_EQ(options.count(), 0);
    ASSERT_EQ(names.length(), 0);
    ASSERT_EQ(global("phpx_unserialize_calls"), 1);
}

TEST(unserialize, nested_unlimited_depth_does_not_remove_outer_limit) {
    defineUnserializeFixtures();
    auto callback = newClosure([](INTERNAL_FUNCTION_PARAMETERS, Object &, Args &) -> Variant {
        return Variant("i:1;").unserialize(makeOptions({{"max_depth", 0}}));
    });
    global("phpx_unserialize_callback") = callback;
    var input = eval(R"PHP(
        set_error_handler(static function () { return true; });
        return 'a:2:{i:0;C:' . strlen('PhpxNestedUnserialize')
            . ':"PhpxNestedUnserialize":0:{}i:1;a:1:{i:0;a:1:{i:0;i:42;}}}';
    )PHP");
    auto result = input.unserialize(makeOptions({{"max_depth", 2}}));
    eval("restore_error_handler();");
    eval("unset($GLOBALS['phpx_unserialize_callback']);");
    ASSERT_TRUE(result.isNull());
}
