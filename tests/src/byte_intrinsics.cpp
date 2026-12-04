#include "phpx_test.h"
#include "std/string.h"

#include <string>

using namespace php;

namespace {
struct ErrorHandlerGuard {
    explicit ErrorHandlerGuard(const char *body) {
        eval(String("set_error_handler(static function ($severity, $message, $file, $line) {")
                 .concat(body).concat("});"));
    }
    ~ErrorHandlerGuard() { call("restore_error_handler", VarList{}); }
};

template <typename Operation>
void expectHandlerException(Operation operation) {
    bool caught = false;
    try {
        operation();
    } catch (zend_object *) {
        caught = true;
    }
    EXPECT_TRUE(caught);
    if (EG(exception) != nullptr) {
        auto exception = catchException();
        EXPECT_TRUE(exception.instanceOf("RuntimeException"));
        EXPECT_TRUE(exception.call("getMessage").toString().equals("byte handler"));
    } else {
        ADD_FAILURE() << "Missing pending PHP handler exception";
    }
}
}  // namespace

TEST(byte_intrinsics, all_bytes_and_negative_offsets_preserve_storage) {
    std::string input;
    for (int i = 0; i < 256; ++i) { input.push_back(static_cast<char>(i)); }
    String bytes(input);
    String snapshot(bytes);
    auto *storage = bytes.str();
    const auto refs = GC_REFCOUNT(storage);
    for (Int i = 0; i < 256; ++i) {
        SCOPED_TRACE(i);
        EXPECT_EQ(bytes.byteAt(i), i);
        EXPECT_EQ(bytes.byteAt(i - 256), i);
        EXPECT_EQ(fn::ord(bytes.offsetGet(i)), i);
        EXPECT_EQ(fn::chr(i).str(), zend_one_char_string[i]);
        EXPECT_EQ(fn::chrChecked(Variant(i)).str(), zend_one_char_string[i]);
    }
    EXPECT_EQ(bytes.str(), storage);
    EXPECT_EQ(GC_REFCOUNT(storage), refs);
    EXPECT_TRUE(bytes.equals(snapshot));
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(byte_intrinsics, extreme_offsets_and_chr_values_keep_results) {
    ErrorHandlerGuard handler("return true;");
    String byte("A"), empty("");
    for (Int i : {ZEND_LONG_MIN, Int{-1000}, Int{-2}, Int{1}, Int{1000}, ZEND_LONG_MAX}) {
        EXPECT_EQ(byte.byteAt(i), 0);
        EXPECT_EQ(empty.byteAt(i), 0);
    }
    for (Int i : {ZEND_LONG_MIN, Int{-513}, Int{-1}, Int{0}, Int{255}, Int{256}, ZEND_LONG_MAX}) {
        auto result = fn::chr(i);
        EXPECT_EQ(result.length(), 1U);
        EXPECT_EQ(static_cast<unsigned char>(result.data()[0]), static_cast<unsigned char>(i));
        EXPECT_TRUE(fn::chrChecked(Variant(i)).equals(result));
    }
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(byte_intrinsics, mixed_inputs_use_strict_native_validation) {
    for (Variant input : {Variant(true), Variant(false), Variant(65.0), Variant("65"),
                          Variant(nullptr), Variant(Array{}), Variant(newObject("stdClass"))}) {
        const std::string expected = std::string("chr(): Argument #1 ($codepoint) must be of type int, ")
            + zend_zval_value_name(input.unwrap_ptr()) + " given";
        bool caught = false;
        try { (void) fn::chrChecked(input); }
        catch (zend_object *) { caught = true; }
        EXPECT_TRUE(caught);
        ASSERT_NE(EG(exception), nullptr);
        auto error = catchException();
        EXPECT_TRUE(error.instanceOf("TypeError"));
        EXPECT_EQ(error.call("getMessage").toStdString(), expected);
    }
}

TEST(byte_intrinsics, pending_handler_exceptions_cross_the_native_boundary_once) {
    ErrorHandlerGuard handler("throw new RuntimeException('byte handler');");
    expectHandlerException([] { (void) String("").byteAt(0); });
#if PHP_VERSION_ID >= 80500
    expectHandlerException([] { (void) fn::chr(-1); });
    expectHandlerException([] { (void) fn::chrChecked(Variant(256)); });
    expectHandlerException([] { (void) fn::ord(String("")); });
    expectHandlerException([] { (void) fn::ord(String("AB")); });
#endif
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(byte_intrinsics, diagnostics_capture_values_before_reentrant_replacement) {
    eval("$GLOBALS['byte_intrinsic_source'] = 'AB';");
    {
        ErrorHandlerGuard handler("$GLOBALS['byte_intrinsic_source'] = 'Z'; return true;");
        auto source = global("byte_intrinsic_source");
        String borrowed(source.ptr(), Ctor::Indirect);
        EXPECT_EQ(fn::ord(borrowed), 65);
#if PHP_VERSION_ID >= 80500
        EXPECT_TRUE(global("byte_intrinsic_source").toString().equals("Z"));
#endif
    }
    eval("$GLOBALS['byte_intrinsic_source'] = 'A';");
    {
        ErrorHandlerGuard handler("$GLOBALS['byte_intrinsic_source'] = 'changed'; return true;");
        auto source = global("byte_intrinsic_source");
        String borrowed(source.ptr(), Ctor::Indirect);
        EXPECT_EQ(borrowed.byteAt(ZEND_LONG_MIN), 0);
        EXPECT_TRUE(global("byte_intrinsic_source").toString().equals("changed"));
    }
    EXPECT_EQ(EG(exception), nullptr);
}
