#include "phpx_test.h"
#include "std/math.h"

using namespace php;

namespace {
template <typename Operation>
void expectConversionException(Operation operation, const char *type, const char *message) {
    bool continued = false, caught = false;
    try {
        operation();
        continued = true;
    } catch (zend_object *) {
        caught = true;
    }
    const bool pending = EG(exception) != nullptr;
    if (pending) {
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf(type));
        EXPECT_TRUE(exception.call("getMessage").toString().equals(message));
    }
    EXPECT_TRUE(pending);
    EXPECT_TRUE(caught);
    EXPECT_FALSE(continued);
}
}  // namespace

TEST(base_conversion, invalid_digits_preserve_values_and_deprecations) {
    eval(R"PHP(
        $GLOBALS['base_conversion_diagnostics'] = [];
        set_error_handler(static function ($severity, $message, $file, $line) {
            $GLOBALS['base_conversion_diagnostics'][] = [$severity, $message];
            return true;
        });
    )PHP");
    EXPECT_EQ(fn::bindec("").toInt(), 0);
    EXPECT_EQ(fn::hexdec("").toInt(), 0);
    EXPECT_EQ(fn::octdec("").toInt(), 0);
    EXPECT_EQ(Array(global("base_conversion_diagnostics")).count(), 0U);
    EXPECT_EQ(fn::bindec("2").toInt(), 0);
    EXPECT_EQ(fn::hexdec("G").toInt(), 0);
    EXPECT_EQ(fn::octdec("8").toInt(), 0);
    EXPECT_TRUE(fn::base_convert("2", 2, 10).equals("0"));
    call("restore_error_handler", VarList{});
    Array diagnostics(global("base_conversion_diagnostics"));
    ASSERT_EQ(diagnostics.count(), 4U);
    for (Int i = 0; i < 4; ++i) {
        Array event(diagnostics.get(i));
        EXPECT_EQ(event.get(0).toInt(), E_DEPRECATED);
        EXPECT_TRUE(event.get(1).toString().equals(
            "Invalid characters passed for attempted conversion, these have been ignored"));
    }
    eval("unset($GLOBALS['base_conversion_diagnostics']);");
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(base_conversion, diagnostics_throw_before_native_call_returns) {
    eval("set_error_handler(static function ($severity, $message, $file, $line) { throw new RuntimeException('conversion handler'); });");
    expectConversionException([] { (void) fn::bindec("2"); }, "RuntimeException", "conversion handler");
    expectConversionException([] { (void) fn::hexdec("G"); }, "RuntimeException", "conversion handler");
    expectConversionException([] { (void) fn::octdec("8"); }, "RuntimeException", "conversion handler");
    expectConversionException([] { (void) fn::base_convert("2", 2, 10); }, "RuntimeException", "conversion handler");
    call("restore_error_handler", VarList{});
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(base_conversion, infinite_result_throws_instead_of_returning_empty_string) {
    String input(std::string(2048, '1'));
    expectConversionException([&] { (void) fn::base_convert(input, 2, 10); },
                              "ValueError", "An infinite value cannot be converted to base 10");
    EXPECT_TRUE(fn::base_convert("1010", 2, 10).equals("10"));
    EXPECT_EQ(EG(exception), nullptr);
}
