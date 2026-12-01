#include "phpx_test.h"

using namespace php;

namespace {

struct ScalarArrayWrite {
    const char *name;
    void (*apply)(Variant &);
    const char *php;
};

const ScalarArrayWrite scalar_array_writes[] = {
    {"item_int", [](Variant &value) { value.item(0, true) = 7; }, "$ref =& $value[0]; $ref = 7;"},
    {"item_variant_int", [](Variant &value) { value.item(Variant(0), true) = 7; }, "$ref =& $value[0]; $ref = 7;"},
    {"item_variant_string",
     [](Variant &value) { value.item(Variant("key"), true) = 7; },
     "$ref =& $value['key']; $ref = 7;"},
    {"item_string", [](Variant &value) { value.item(String("key"), true) = 7; }, "$ref =& $value['key']; $ref = 7;"},
    {"item_cstring", [](Variant &value) { value.item("key", true) = 7; }, "$ref =& $value['key']; $ref = 7;"},
    {"offset_int", [](Variant &value) { value.offsetSet(0, 7); }, "$value[0] = 7;"},
    {"offset_variant_int", [](Variant &value) { value.offsetSet(Variant(0), 7); }, "$value[0] = 7;"},
    {"offset_variant_string", [](Variant &value) { value.offsetSet("key", 7); }, "$value['key'] = 7;"},
    {"append", [](Variant &value) { value.newItem() = 7; }, "$ref =& $value[]; $ref = 7;"},
    {"reference_int", [](Variant &value) { value.itemRef(0) = 7; }, "$ref =& $value[0]; $ref = 7;"},
    {"reference_string", [](Variant &value) { value.itemRef(Variant("key")) = 7; }, "$ref =& $value['key']; $ref = 7;"},
};

Array captureScalarArrayWrite(const char *setup,
                              const ScalarArrayWrite &write,
                              bool native,
                              const char *handler_mode = "capture") {
    eval(std::string("$GLOBALS['phpx_scalar_write_diagnostics'] = []; ") + "$GLOBALS['phpx_scalar_write_mode'] = '" +
         handler_mode + "'; " + setup);
    eval(R"(
        set_error_handler(static function ($severity, $message) {
            $GLOBALS['phpx_scalar_write_diagnostics'][] = [$severity, $message];
            if ($GLOBALS['phpx_scalar_write_mode'] === 'throw') {
                throw new ErrorException($message, 0, $severity);
            }
            if ($GLOBALS['phpx_scalar_write_mode'] === 'replace') {
                $GLOBALS['phpx_scalar_write_value'] = 42;
            }
            return true;
        }, E_DEPRECATED);
    )");

    Variant exception;
    try {
        if (native) {
            std::string operation = write.php;
            operation.replace(operation.find("$value"), 6, "$GLOBALS['phpx_scalar_write_value']");
            eval(std::string("(function () { ") + operation + "})();");
        } else {
            Variant value = global("phpx_scalar_write_value");
            write.apply(value);
        }
    } catch (zend_object *) {
        auto caught = catchException();
        exception = Array{caught.getClassName(), caught.call("getMessage")};
    }
    eval("restore_error_handler();");
    Array result = eval("return [$GLOBALS['phpx_scalar_write_value'], $GLOBALS['phpx_scalar_write_diagnostics']];");
    result.append(exception);
    eval("unset($GLOBALS['phpx_scalar_write_value'], $GLOBALS['phpx_scalar_write_diagnostics'], "
         "$GLOBALS['phpx_scalar_write_mode'], $GLOBALS['phpx_scalar_write_holder']);");
    return result;
}

}  // namespace

TEST(scalar_array_writes, scalar_values_match_php) {
    for (const auto *initial : {"null", "false", "true", "0", "42", "1.5"}) {
        const auto setup = std::string("$GLOBALS['phpx_scalar_write_value'] = ") + initial + ";";
        for (const auto &write : scalar_array_writes) {
            SCOPED_TRACE(initial);
            SCOPED_TRACE(write.name);
            auto expected = captureScalarArrayWrite(setup.c_str(), write, true);
            auto actual = captureScalarArrayWrite(setup.c_str(), write, false);
            EXPECT_TRUE(actual.equals(expected, true))
                << "Actual: " << call("json_encode", {actual}).toStdString()
                << " Expected: " << call("json_encode", {expected}).toStdString();
        }
    }
}

TEST(scalar_array_writes, undefined_values_become_arrays) {
    for (const auto &write : scalar_array_writes) {
        SCOPED_TRACE(write.name);
        Variant value;
        value.unset();
        ASSERT_TRUE(value.isUndef());
        write.apply(value);
        EXPECT_TRUE(value.isArray());
        EXPECT_EQ(value.length(), 1);
    }
}

TEST(scalar_array_writes, resources_are_preserved_on_error) {
    Variant resource = eval("return fopen('php://memory', 'r+');");
    for (const auto &write : scalar_array_writes) {
        SCOPED_TRACE(write.name);
        Variant value = resource;
        try_call([&]() { write.apply(value); }, "Cannot use a scalar value as an array");
        EXPECT_TRUE(value.isResource());
        EXPECT_TRUE(value.equals(resource, true));
    }
}

TEST(scalar_array_writes, false_deprecation_exception_matches_php) {
    for (const auto &write : scalar_array_writes) {
        SCOPED_TRACE(write.name);
        constexpr const char *setup = "$GLOBALS['phpx_scalar_write_value'] = false;";
        auto expected = captureScalarArrayWrite(setup, write, true, "throw");
        auto actual = captureScalarArrayWrite(setup, write, false, "throw");
        EXPECT_TRUE(actual.equals(expected, true)) << "Actual: " << call("json_encode", {actual}).toStdString()
                                                   << " Expected: " << call("json_encode", {expected}).toStdString();
        EXPECT_TRUE(actual.get(0).isArray());
    }
}

TEST(scalar_array_writes, deprecation_handler_can_replace_the_container) {
    for (const auto &write : scalar_array_writes) {
        SCOPED_TRACE(write.name);
        constexpr const char *setup = "$GLOBALS['phpx_scalar_write_value'] = false;";
        auto expected = captureScalarArrayWrite(setup, write, true, "replace");
        auto actual = captureScalarArrayWrite(setup, write, false, "replace");
        EXPECT_TRUE(actual.equals(expected, true));
        EXPECT_EQ(actual.get(0).toInt(), 42);
    }
}

TEST(scalar_array_writes, typed_property_references_match_php) {
    eval(R"(
        class PhpxScalarWriteNullableInt { public ?int $value = null; }
        class PhpxScalarWriteBool { public bool $value = false; }
        class PhpxScalarWriteNullableArray { public ?array $value = null; }
        class PhpxScalarWriteArrayOrFalse { public array|false $value = false; }
    )");
    for (const auto *class_name : {"PhpxScalarWriteNullableInt",
                                   "PhpxScalarWriteBool",
                                   "PhpxScalarWriteNullableArray",
                                   "PhpxScalarWriteArrayOrFalse"}) {
        const auto setup = std::string("$GLOBALS['phpx_scalar_write_holder'] = new ") + class_name + "; " +
                           "$GLOBALS['phpx_scalar_write_value'] =& $GLOBALS['phpx_scalar_write_holder']->value;";
        for (const auto &write : scalar_array_writes) {
            SCOPED_TRACE(class_name);
            SCOPED_TRACE(write.name);
            auto expected = captureScalarArrayWrite(setup.c_str(), write, true);
            auto actual = captureScalarArrayWrite(setup.c_str(), write, false);
            EXPECT_TRUE(actual.equals(expected, true));
        }
    }
}
