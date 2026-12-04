#include "phpx_test.h"
#include "std/misc.h"
#include "std/string.h"

using namespace php;

namespace {
struct DecodeOutcome {
    std::string value, error, warnings;
    bool operator==(const DecodeOutcome &other) const {
        return value == other.value && error == other.error && warnings == other.warnings;
    }
};
template <typename Operation>
DecodeOutcome observeSuffix(Operation operation) {
    eval("$GLOBALS['suffix_warnings'] = []; set_error_handler(static function ($n, $m, $f, $l) { "
         "$GLOBALS['suffix_warnings'][] = [$n, $m]; return true; });");
    DecodeOutcome out;
    Variant value(nullptr);
    try { value = operation(); }
    catch (zend_object *) {
        auto e = catchException();
        out.error = std::string(ZSTR_VAL(e.ce()->name)) + ":" + e.call("getMessage").toStdString();
    }
    call("restore_error_handler", {});
    out.value = call("serialize", {value}).toStdString();
    out.warnings = call("serialize", {global("suffix_warnings")}).toStdString();
    EXPECT_EQ(EG(exception), nullptr);
    return out;
}
}

TEST(unserialize_slice, suffix_bounds_options_and_diagnostics_match_native_php) {
    for (const char *text : {"", "i:42;", "b:0;", "xxa:1:{s:1:\"x\";i:7;}", "xxs:3:\"abc\";", "bad", "xxi:42;trailer"}) {
        String source(text);
        const auto original = source.toStdString();
        auto *storage = source.str();
        const auto refs = GC_REFCOUNT(storage);
        for (Int offset : {ZEND_LONG_MIN, Int{-99}, Int{-4}, Int{0}, Int{2}, ZEND_LONG_MAX}) {
            String selected = fn::substr(source, offset);
            for (const Array &options : {Array::emptyValue(), Array(StdStrKeyMap{{"allowed_classes", false}}),
                    Array(StdStrKeyMap{{"max_depth", 1}}), Array(StdStrKeyMap{{"max_depth", -1}}),
                    Array(StdStrKeyMap{{"allowed_classes", 42}})}) {
                auto native = observeSuffix([&] { return call("unserialize", {selected, options}); });
                auto fused = observeSuffix([&] { return fn::unserialize_substr(source, offset, options); });
                EXPECT_TRUE(native == fused) << text << " offset=" << offset << " native=" << native.error << native.warnings
                    << " fused=" << fused.error << fused.warnings;
            }
        }
        EXPECT_EQ(source.toStdString(), original);
        EXPECT_EQ(source.str(), storage);
        EXPECT_EQ(GC_REFCOUNT(storage), refs);
    }
}

TEST(unserialize_slice, option_conversion_and_hooks_can_replace_borrowed_inputs) {
    eval(R"PHP(
        if (!class_exists('PhpxSuffixValue', false)) {
            class PhpxSuffixValue {
                public int $value = 42;
                public function __wakeup(): void {
                    $GLOBALS['suffix_seen'] = $GLOBALS['suffix_source'];
                    $GLOBALS['suffix_source'] = 'replaced by wakeup';
                }
            }
            class PhpxSuffixClassName {
                public function __toString(): string {
                    $GLOBALS['suffix_source'] = 'replaced by option';
                    $GLOBALS['suffix_options'] = [];
                    return 'PhpxSuffixValue';
                }
            }
        }
        $GLOBALS['suffix_source'] = 'xx' . serialize(new PhpxSuffixValue());
        $GLOBALS['suffix_options'] = ['allowed_classes' => [new PhpxSuffixClassName()]];
    )PHP");
    String source(global("suffix_source").unwrap_ptr(), Ctor::CopyRef);
    Array options(global("suffix_options").unwrap_ptr(), Ctor::CopyRef);
    auto decoded = fn::unserialize_substr(source, 2, options);
    ASSERT_TRUE(decoded.isObject());
    EXPECT_EQ(Object(decoded).attr("value").toInt(), 42);
    EXPECT_TRUE(global("suffix_seen").toString().equals("replaced by option"));
    EXPECT_TRUE(global("suffix_source").toString().equals("replaced by wakeup"));
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(unserialize_slice, throwing_warning_handlers_unwind_without_modifying_source) {
    eval("set_error_handler(static function ($n, $m, $f, $l) { throw new RuntimeException('suffix warning'); });");
    String source("xxbroken");
    auto *storage = source.str();
    const auto refs = GC_REFCOUNT(storage);
    bool caught = false;
    try { fn::unserialize_substr(source, 2); }
    catch (zend_object *) {
        auto error = catchException();
        EXPECT_TRUE(error.instanceOf("RuntimeException"));
        EXPECT_TRUE(error.call("getMessage").toString().equals("suffix warning"));
        caught = true;
    }
    call("restore_error_handler", {});
    EXPECT_TRUE(caught);
    EXPECT_TRUE(source.equals("xxbroken"));
    EXPECT_EQ(source.str(), storage);
    EXPECT_EQ(GC_REFCOUNT(storage), refs);
    EXPECT_EQ(EG(exception), nullptr);
}
