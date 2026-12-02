#include "phpx_test.h"

using namespace php;

namespace {

struct IncDecOperation {
    const char *name;
    const char *php;
    Variant (*apply)(Variant &);
};

const IncDecOperation operations[] = {
    {"pre_increment", "++$value", [](Variant &value) -> Variant { return ++value; }},
    {"post_increment", "$value++", [](Variant &value) -> Variant { return value++; }},
    {"pre_decrement", "--$value", [](Variant &value) -> Variant { return --value; }},
    {"post_decrement", "$value--", [](Variant &value) -> Variant { return value--; }},
};

void defineFixtures() {
    eval(R"PHP(
        if (!class_exists('PhpxIncDecInt', false)) {
            class PhpxIncDecInt { public int $value; }
            class PhpxIncDecNumber { public int|float $value; }
            class PhpxIncDecIntString { public int|string $value; }
            class PhpxIncDecFloatString { public float|string $value; }
            class PhpxIncDecString { public string $value; }
            class PhpxIncDecNullableInt { public ?int $value; }
            class PhpxIncDecNullableString { public ?string $value; }
            class PhpxIncDecBool { public bool $value; }
        }
    )PHP");
}

Array capture(const std::string &setup,
              const IncDecOperation &operation,
              bool native,
              bool strict,
              bool indirect = false,
              bool throw_diagnostic = false) {
    defineFixtures();
    eval("$GLOBALS['phpx_incdec_result'] = null; $GLOBALS['phpx_incdec_diagnostics'] = []; "
         "$GLOBALS['phpx_incdec_other'] = null; $GLOBALS['phpx_incdec_callback'] = null; " + setup);
    auto callback = newClosure([&](INTERNAL_FUNCTION_PARAMETERS, Object &, Args &) -> Variant {
        auto slot = global("phpx_incdec_value");
        Variant value(slot.direct_ptr(), indirect ? Ctor::Indirect : Ctor::CopyRef);
        return operation.apply(value);
    });
    global("phpx_incdec_callback") = callback;
    eval(std::string("set_error_handler(static function ($severity, $message) { ") +
         "$GLOBALS['phpx_incdec_diagnostics'][] = [$severity, $message]; " +
         (throw_diagnostic ? "throw new RuntimeException('incdec diagnostic'); " : "return true; ") + "});");

    Variant error;
    try {
        eval(std::string("declare(strict_types=") + (strict ? "1" : "0") + "); " +
             "$GLOBALS['phpx_incdec_result'] = (function () { $value =& $GLOBALS['phpx_incdec_value']; return " +
             (native ? operation.php : "($GLOBALS['phpx_incdec_callback'])()") + "; })();");
    } catch (zend_object *) {
        auto exception = catchException();
        error = Array{exception.getClassName(), exception.call("getMessage")};
    }
    eval("restore_error_handler();");
    Array result = eval("return [$GLOBALS['phpx_incdec_result'], $GLOBALS['phpx_incdec_value'], "
                        "$GLOBALS['phpx_incdec_other']?->value, $GLOBALS['phpx_incdec_diagnostics']];");
    result.append(error);
    eval("unset($GLOBALS['phpx_incdec_result'], $GLOBALS['phpx_incdec_value'], $GLOBALS['phpx_incdec_other'], "
         "$GLOBALS['phpx_incdec_holder'], $GLOBALS['phpx_incdec_diagnostics'], $GLOBALS['phpx_incdec_callback']);");
    return result;
}

std::string setupProperty(const char *class_name, const char *initial) {
    return std::string("$GLOBALS['phpx_incdec_holder'] = new ") + class_name + "; " +
           "$GLOBALS['phpx_incdec_holder']->value = " + initial + "; " +
           "$GLOBALS['phpx_incdec_value'] =& $GLOBALS['phpx_incdec_holder']->value;";
}

void expectSame(const std::string &setup,
               const IncDecOperation &operation,
               bool strict,
               bool indirect = false,
               bool throw_diagnostic = false) {
    SCOPED_TRACE(operation.name);
    SCOPED_TRACE(strict ? "strict" : "weak");
    SCOPED_TRACE(setup);
    auto expected = capture(setup, operation, true, strict, indirect, throw_diagnostic);
    auto actual = capture(setup, operation, false, strict, indirect, throw_diagnostic);
    EXPECT_TRUE(actual.same(expected)) << "Actual: " << call("json_encode", {actual}).toStdString()
                                     << " Expected: " << call("json_encode", {expected}).toStdString();
}

}  // namespace

TEST(typed_incdec, integer_boundaries_and_numeric_unions_match_php) {
    for (const char *class_name : {"PhpxIncDecInt", "PhpxIncDecNumber", "PhpxIncDecIntString"}) {
        for (const char *initial : {"41", "PHP_INT_MAX", "PHP_INT_MIN"}) {
            for (const auto &operation : operations) {
                for (bool strict : {false, true}) {
                    expectSame(setupProperty(class_name, initial), operation, strict);
                }
            }
        }
    }
}

TEST(typed_incdec, strings_nullable_values_and_diagnostics_match_php) {
    const struct {
        const char *type;
        const char *initial;
    } cases[] = {
        {"PhpxIncDecString", "'9'"},
        {"PhpxIncDecString", "'z'"},
        {"PhpxIncDecIntString", "(string) PHP_INT_MAX"},
        {"PhpxIncDecNullableInt", "null"},
        {"PhpxIncDecNullableString", "null"},
        {"PhpxIncDecBool", "false"},
        {"PhpxIncDecNumber", "1.5"},
    };
    for (const auto &test : cases) {
        for (const auto &operation : operations) {
            for (bool strict : {false, true}) {
                expectSame(setupProperty(test.type, test.initial), operation, strict);
            }
        }
    }
}

TEST(typed_incdec, shared_property_constraints_match_php_in_both_orders) {
    const struct {
        const char *first;
        const char *second;
        const char *initial;
    } cases[] = {
        {"PhpxIncDecIntString", "PhpxIncDecFloatString", "'9'"},
        {"PhpxIncDecNumber", "PhpxIncDecInt", "PHP_INT_MAX"},
        {"PhpxIncDecNumber", "PhpxIncDecIntString", "PHP_INT_MIN"},
    };
    for (const auto &test : cases) {
        for (bool reverse : {false, true}) {
            const auto setup = setupProperty(reverse ? test.second : test.first, test.initial) +
                               "$GLOBALS['phpx_incdec_other'] = new " + (reverse ? test.first : test.second) + "; " +
                               "$GLOBALS['phpx_incdec_other']->value =& $GLOBALS['phpx_incdec_value'];";
            for (const auto &operation : operations) {
                for (bool strict : {false, true}) {
                    expectSame(setup, operation, strict);
                }
            }
        }
    }
}

TEST(typed_incdec, indirect_slots_keep_typed_reference_checks) {
    for (const auto &operation : operations) {
        for (bool strict : {false, true}) {
            expectSame(setupProperty("PhpxIncDecInt", "PHP_INT_MAX"), operation, strict, true);
            expectSame(setupProperty("PhpxIncDecString", "'9'"), operation, strict, true);
        }
    }
}

TEST(typed_incdec, throwing_diagnostic_handlers_preserve_reference_values) {
    for (const auto &operation : operations) {
        expectSame(setupProperty("PhpxIncDecBool", "false"), operation, false, false, true);
        expectSame(setupProperty("PhpxIncDecNullableInt", "null"), operation, false, false, true);
    }
}

TEST(typed_incdec, untyped_references_still_allow_integer_overflow) {
    for (const auto &operation : operations) {
        for (const char *initial : {"PHP_INT_MAX", "PHP_INT_MIN", "'9'", "1.5"}) {
            expectSame(std::string("$GLOBALS['phpx_incdec_value'] = ") + initial + ";", operation, true);
        }
    }
}

TEST(typed_incdec, calls_without_a_zend_frame_preserve_valid_reference_updates) {
    defineFixtures();
    auto object = newObject("PhpxIncDecNumber");
    object.set("value", ZEND_LONG_MAX);
    auto value = object.attrRef("value");
    {
        struct FrameGuard {
            zend_execute_data *previous = EG(current_execute_data);
            FrameGuard() { EG(current_execute_data) = nullptr; }
            ~FrameGuard() { EG(current_execute_data) = previous; }
        } guard;
        ++value;
        --value;
    }
    ASSERT_TRUE(value.isFloat());
    ASSERT_DOUBLE_EQ(value.toFloat(), static_cast<double>(ZEND_LONG_MAX));
    ASSERT_TRUE(object.attr("value").same(value));
}
