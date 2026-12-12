#include "phpx_test.h"
#include "phpx_helper.h"

#include <cmath>
#include <limits>

using namespace php;

namespace {

Variant arithmetic(const Variant &left, Int right, char op, bool direct_zend) {
    if (direct_zend) {
        Variant operand(right), result;
        const auto operation = op == '+' ? add_function : op == '-' ? sub_function : mul_function;
        operation(result.ptr(), NO_CONST_UNWRAP_Z(left.const_ptr()), operand.ptr());
        throwErrorIfOccurred();
        return result;
    }
    if (op == '+') {
        return left + right;
    }
    if (op == '-') {
        return left - right;
    }
    return left * right;
}

struct Outcome {
    Variant value;
    Variant diagnostics;
    std::string error_class;
    std::string error_message;
};

Outcome evaluate(const Variant &left, Int right, char op, bool boxed) {
    eval("$GLOBALS['phpx_integer_diagnostics'] = [];");
    Outcome result;
    try {
        result.value = arithmetic(left, right, op, boxed);
    } catch (zend_object *) {
        auto error = catchException();
        result.error_class = error.getClassName().toStdString();
        result.error_message = error.call("getMessage").toStdString();
    }
    result.diagnostics = eval("return $GLOBALS['phpx_integer_diagnostics'];");
    return result;
}

void expectEquivalent(const Variant &left, Int right, char op) {
    const auto expected = evaluate(left, right, op, true);
    const auto actual = evaluate(left, right, op, false);
    EXPECT_EQ(actual.error_class, expected.error_class);
    EXPECT_EQ(actual.error_message, expected.error_message);
    EXPECT_TRUE(actual.diagnostics.same(expected.diagnostics));
    ASSERT_EQ(actual.value.type(), expected.value.type());
    if (actual.value.isFloat()) {
        const double a = actual.value.toFloat(), b = expected.value.toFloat();
        if (std::isnan(b)) {
            EXPECT_TRUE(std::isnan(a));
        } else {
            EXPECT_EQ(a, b);
            EXPECT_EQ(std::signbit(a), std::signbit(b));
        }
    } else if (actual.value.isObject()) {
        EXPECT_TRUE(actual.value == expected.value);
    } else {
        EXPECT_TRUE(actual.value.same(expected.value));
    }
}

struct Diagnostics {
    Diagnostics() {
        eval(R"PHP(
            set_error_handler(static function ($severity, $message) {
                $GLOBALS['phpx_integer_diagnostics'][] = [$severity, $message];
                return true;
            });
        )PHP");
    }
    ~Diagnostics() {
        eval("restore_error_handler(); unset($GLOBALS['phpx_integer_diagnostics']);");
    }
};

}  // namespace

TEST(integer_arithmetic, numeric_strings_match_boxed_zend_operations) {
    Diagnostics diagnostics;
    const char *strings[] = {"0",
                             "-0",
                             "+0",
                             "1",
                             "-1",
                             "  42\t\n",
                             "01",
                             "+4.5",
                             "-0.0",
                             "0.0",
                             "2e3",
                             "-2E-3",
                             "9223372036854775807",
                             "-9223372036854775808",
                             "9223372036854775808",
                             "-9223372036854775809",
                             "18446744073709551616",
                             "1e309",
                             "-1e309",
                             "1e-999",
                             "-1e-999"};
    const Int integers[] = {0, 1, -1, 5, 12345, ZEND_LONG_MAX, ZEND_LONG_MIN};
    for (const char *text : strings) {
        SCOPED_TRACE(text);
        const Variant left(text);
        for (Int right : integers) {
            SCOPED_TRACE(right);
            for (char op : {'+', '-', '*'}) {
                SCOPED_TRACE(op);
                expectEquivalent(left, right, op);
                EXPECT_EQ(left.toStdString(), text);
            }
        }
    }
}

TEST(integer_arithmetic, invalid_and_leading_numeric_strings_preserve_diagnostics) {
    Diagnostics diagnostics;
    const Variant strings[] = {Variant(""),
                               Variant("  "),
                               Variant("word"),
                               Variant("12tail"),
                               Variant("2.5 tail"),
                               Variant("1e+"),
                               Variant("0x10"),
                               Variant("INF"),
                               Variant("NAN"),
                               Variant(std::string("123\0tail", 8))};
    for (const auto &left : strings) {
        SCOPED_TRACE(left.toStdString());
        for (char op : {'+', '-', '*'}) {
            expectEquivalent(left, 5, op);
        }
    }
}

TEST(integer_arithmetic, scalar_reference_and_indirect_operands_match_zend) {
    Diagnostics diagnostics;
    Variant values[] = {Variant(4),
                        Variant(4.5),
                        Variant(-0.0),
                        Variant(true),
                        Variant(false),
                        Variant(nullptr),
                        Variant("12"),
                        Variant("2.5"),
                        Variant(std::numeric_limits<double>::infinity())};
    for (auto &left : values) {
        for (char op : {'+', '-', '*'}) {
            expectEquivalent(left, 5, op);
            auto reference = left.toReference();
            expectEquivalent(reference, 5, op);
            Variant indirect(reference.ptr(), Ctor::Indirect);
            expectEquivalent(indirect, 5, op);
        }
    }
}

TEST(integer_arithmetic, arrays_objects_and_resources_match_zend) {
    Diagnostics diagnostics;
    Variant values[] = {eval("return [];"),
                        eval("return [1];"),
                        eval("return new stdClass();"),
                        eval("return fopen('php://memory', 'r+');")};
    for (const auto &left : values) {
        for (char op : {'+', '-', '*'}) {
            expectEquivalent(left, 5, op);
        }
    }
}

TEST(integer_arithmetic, throwing_error_handler_is_preserved) {
    Diagnostics diagnostics;
    eval(R"PHP(
        set_error_handler(static function ($severity, $message) {
            $GLOBALS['phpx_integer_diagnostics'][] = [$severity, $message];
            throw new RuntimeException($message);
        });
    )PHP");
    for (char op : {'+', '-', '*'}) {
        expectEquivalent(Variant("12tail"), 5, op);
    }
    eval("restore_error_handler();");
}

TEST(integer_arithmetic, overloaded_object_operations_match_zend) {
    if (!eval("return extension_loaded('gmp');").toBool()) {
        GTEST_SKIP() << "GMP not loaded";
    }
    Diagnostics diagnostics;
    const Variant left = eval("return gmp_init('12345678901234567890');");
    for (char op : {'+', '-', '*'}) {
        expectEquivalent(left, 5, op);
    }
}

TEST(integer_arithmetic, integer_left_add_preserves_overflow_and_object_order) {
    const Variant one(1);
    const Variant minus_one(-1);
    EXPECT_TRUE((Int(4) + one).isInt());
    EXPECT_EQ((Int(4) + one).toInt(), 5);
    EXPECT_TRUE((ZEND_LONG_MAX + one).isFloat());
    EXPECT_TRUE((ZEND_LONG_MIN + minus_one).isFloat());
    auto handlers = std_object_handlers;
    handlers.do_operation = [](zend_uchar opcode, zval *result, zval *left, zval *right) -> zend_result {
        if (opcode != ZEND_ADD || Z_TYPE_P(left) != IS_LONG || Z_TYPE_P(right) != IS_OBJECT) {
            return FAILURE;
        }
        ZVAL_LONG(result, Z_LVAL_P(left));
        return SUCCESS;
    };
    auto object = newObject("stdClass");
    object.object()->handlers = &handlers;
    EXPECT_EQ((Int(17) + static_cast<const Variant &>(object)).toInt(), 17);
}
