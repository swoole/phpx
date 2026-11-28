#include "phpx_test.h"
#include "typephp_helper.h"

using namespace php;

namespace {

class ResolvedLateStaticTest : public testing::Test {
  protected:
    static void SetUpTestSuite() {
        eval(R"PHP(
            class ResolvedLateBase {
                public string $tag = 'receiver';
                public function context(): void {}
                public static function staticContext(): void {}
                protected function value(int $n = 1): string { return static::class . ':' . $this->tag . ':' . $n; }
                protected static function label(int $n = 1): string { return static::class . ':' . $n; }
                private function secret(): string { return 'base-private'; }
                public function __destruct() { $GLOBALS['resolved_destroyed'] = ($GLOBALS['resolved_destroyed'] ?? 0) + 1; }
            }
            class ResolvedLateInherited extends ResolvedLateBase {}
            class ResolvedLateChild extends ResolvedLateBase {
                protected function value(int $n = 1): string { return 'override:' . static::class . ':' . $n; }
                private function secret(): string { return 'child-private'; }
            }
            class ResolvedLateMagic extends ResolvedLateChild {
                public function __call(string $name, array $args): string {
                    $args[0] = ($args[0] ?? 0) + 1;
                    if (isset($args['named'])) { $args['named']++; }
                    return static::class . ':' . $name . ':' . json_encode($args);
                }
                public static function __callStatic(string $name, array $args): string {
                    return 'static:' . static::class . ':' . $name;
                }
            }
            set_error_handler(static function (int $severity, string $message): bool {
                if ($severity === E_DEPRECATED) { throw new ErrorException($message, 0, $severity); }
                return false;
            });
        )PHP");
    }

    static void TearDownTestSuite() {
        eval("restore_error_handler();");
    }

    static zend_function *caller() {
        return getMethod(getClassEntrySafe("ResolvedLateBase"), "context");
    }
    static zend_function *staticCaller() {
        return getMethod(getClassEntrySafe("ResolvedLateBase"), "staticContext");
    }

    static void expectError(const std::function<void()> &call, const char *message) {
        try {
            call();
            ADD_FAILURE() << "Expected error containing " << message;
        } catch (zend_object *) {
            auto exception = catchException();
            EXPECT_NE(std::string(exception.call("getMessage").toCString()).find(message), std::string::npos);
        }
    }
};

TEST_F(ResolvedLateStaticTest, retains_receiver_overrides_and_called_class_without_deprecations) {
    for (const char *name : {"ResolvedLateInherited", "ResolvedLateChild"}) {
        auto object = newObject(name);
        auto instance = typephp_resolve_late_static_method(object.ce(), "value", caller(), object);
        EXPECT_EQ(instance.call(VarList{7}).toString(),
                  std::string(name) == "ResolvedLateChild" ? "override:ResolvedLateChild:7"
                                                           : "ResolvedLateInherited:receiver:7");
        auto inherited_static = typephp_resolve_late_static_method(object.ce(), "label", caller(), object);
        EXPECT_EQ(inherited_static.call(VarList{8}).toString(), std::string(name) + ":8");
        auto from_static = typephp_resolve_late_static_method(object.ce(), "label", staticCaller(), object);
        EXPECT_EQ(from_static.call().toString(), std::string(name) + ":1");
    }
}

TEST_F(ResolvedLateStaticTest, private_redeclaration_uses_static_lookup_instead_of_this_lookup) {
    auto inherited = newObject("ResolvedLateInherited");
    auto parent_private = typephp_resolve_late_static_method(inherited.ce(), "secret", caller(), inherited);
    EXPECT_EQ(parent_private.call().toString(), "base-private");

    auto child = newObject("ResolvedLateChild");
    expectError([&]() { (void) typephp_resolve_late_static_method(child.ce(), "secret", caller(), child); },
                "private method");
    auto magic = newObject("ResolvedLateMagic");
    auto inaccessible = typephp_resolve_late_static_method(magic.ce(), "secret", caller(), magic);
    EXPECT_EQ(inaccessible.call().toString(), "ResolvedLateMagic:secret:[1]");
}

TEST_F(ResolvedLateStaticTest, reports_lookup_errors_before_arguments_and_restores_scope) {
    auto object = newObject("ResolvedLateInherited");
    auto *previous = EG(current_execute_data);
    int evaluated = 0;
    expectError(
        [&]() {
            auto target = typephp_resolve_late_static_method(object.ce(), "missing", caller(), object);
            ++evaluated;
            (void) target.call();
        },
        "undefined method");
    EXPECT_EQ(evaluated, 0);
    EXPECT_EQ(EG(current_execute_data), previous);
    expectError(
        [&]() {
            auto target = typephp_resolve_late_static_method(object.ce(), "value", staticCaller(), object);
            ++evaluated;
            (void) target.call();
        },
        "cannot be called statically");
    expectError([&]() { (void) typephp_resolve_late_static_method(object.ce(), 42, caller(), object); },
                "Method name must be a string");
    EXPECT_EQ(evaluated, 0);
    EXPECT_EQ(EG(current_execute_data), previous);
}

TEST_F(ResolvedLateStaticTest, owns_receiver_across_argument_evaluation_and_cancellation) {
    eval("$GLOBALS['resolved_destroyed'] = 0;");
    auto object = newObject("ResolvedLateInherited");
    auto target = typephp_resolve_late_static_method(object.ce(), "value", caller(), object);
    object.unset();
    EXPECT_EQ(eval("return $GLOBALS['resolved_destroyed'];").toInt(), 0);
    EXPECT_EQ(target.call().toString(), "ResolvedLateInherited:receiver:1");
    target.reset();
    EXPECT_EQ(eval("return $GLOBALS['resolved_destroyed'];").toInt(), 1);

    object = newObject("ResolvedLateInherited");
    auto references = GC_REFCOUNT(object.object());
    EXPECT_THROW(([&]() {
                     auto pending = typephp_resolve_late_static_method(object.ce(), "value", caller(), object);
                     throw std::runtime_error("argument failure");
                 })(),
                 std::runtime_error);
    EXPECT_EQ(GC_REFCOUNT(object.object()), references);
}

TEST_F(ResolvedLateStaticTest, snapshots_names_and_owns_magic_trampolines_across_reentry) {
    auto object = newObject("ResolvedLateMagic");
    Variant name = "first";
    auto first = typephp_resolve_late_static_method(object.ce(), name, caller(), object);
    name = "second";
    auto second = typephp_resolve_late_static_method(object.ce(), name, caller(), object);
    Variant value = 10;
    Reference reference = value.toReference();
    EXPECT_EQ(second.call().toString(), "ResolvedLateMagic:second:[1]");
    EXPECT_EQ(first.call(VarList{&reference}).toString(), "ResolvedLateMagic:first:[11]");
    EXPECT_EQ(value.toInt(), 10);
    expectError([&]() { (void) first.call(); }, "already been consumed");

    auto static_magic = typephp_resolve_late_static_method(object.ce(), "missingStatic", staticCaller(), object);
    EXPECT_EQ(static_magic.call().toString(), "static:ResolvedLateMagic:missingStatic");
}

TEST_F(ResolvedLateStaticTest, supports_named_arguments_and_value_semantics_for_magic_methods) {
    auto object = newObject("ResolvedLateInherited");
    auto target = typephp_resolve_late_static_method(object.ce(), "label", caller(), object);
    Array names;
    names.set("n", 9);
    EXPECT_EQ(target.call(VarList{}, names.array()).toString(), "ResolvedLateInherited:9");

    auto magic = newObject("ResolvedLateMagic");
    auto target_magic = typephp_resolve_late_static_method(magic.ce(), "namedMagic", caller(), magic);
    Variant value = 4;
    Reference reference = value.toReference();
    Array named_refs;
    named_refs.set("named", &reference);
    EXPECT_EQ(target_magic.call(VarList{}, named_refs.array()).toString(),
              "ResolvedLateMagic:namedMagic:{\"named\":5,\"0\":1}");
    EXPECT_EQ(value.toInt(), 4);
}

TEST_F(ResolvedLateStaticTest, moving_a_pending_magic_target_transfers_ownership) {
    auto object = newObject("ResolvedLateMagic");
    const auto references = GC_REFCOUNT(object.object());
    auto pending = typephp_resolve_late_static_method(object.ce(), "movedMagic", caller(), object);
    auto moved = std::move(pending);
    expectError([&]() { (void) pending.call(); }, "empty");
    EXPECT_EQ(moved.call().toString(), "ResolvedLateMagic:movedMagic:[1]");
    moved.reset();
    EXPECT_EQ(GC_REFCOUNT(object.object()), references);
}

TEST_F(ResolvedLateStaticTest, restores_execution_and_bailout_pointers_after_custom_handler_throws) {
    auto object = newObject("ResolvedLateInherited");
    auto custom = *object.ce();
    custom.get_static_method = [](zend_class_entry *, zend_string *) -> zend_function * {
        throw std::runtime_error("custom lookup failure");
    };
    auto *previous = EG(current_execute_data);
    auto *bailout = EG(bailout);
    String method = "label";
    EXPECT_THROW(typephp_resolve_late_static_method(&custom, method, caller(), object),
                 std::runtime_error);
    EXPECT_EQ(EG(current_execute_data), previous);
    EXPECT_EQ(EG(bailout), bailout);
}

}  // namespace
