#include "phpx_test.h"

using namespace php;

namespace {

Variant mutateScope(const Array &scope) {
    return include(get_include_dir() + "/mutate_scope.php", INCLUDE, scope);
}

zend_class_constant *findConstant(zend_class_entry *ce, const char *name, bool prototype = false) {
    return static_cast<zend_class_constant *>(
        zend_hash_str_find_ptr(prototype ? &ce->constants_table : CE_CONSTANTS_TABLE(ce), name, strlen(name)));
}

}  // namespace

TEST(include_scope, writes_do_not_change_the_input_or_shared_copies) {
    Array nested(StdStrKeyMap{{"value", "original"}});
    Array scope(StdStrKeyMap{{"first", "original"}, {"second", 42}, {"nested", nested}});
    Array copy = scope;
    auto result = mutateScope(scope);
    ASSERT_EQ(result.offsetGet("first"), "changed");
    ASSERT_FALSE(result.offsetGet("second_exists").toBool());
    ASSERT_EQ(result.offsetGet("created").offsetGet(0), "new");
    ASSERT_EQ(result.offsetGet("nested").offsetGet("value"), "changed");
    for (const auto *value : {&scope, &copy}) {
        ASSERT_EQ(value->get("first"), "original");
        ASSERT_EQ(value->get("second"), 42);
        ASSERT_EQ(value->get("nested").offsetGet("value"), "original");
        ASSERT_FALSE(value->exists("created"));
    }
    ASSERT_EQ(nested.get("value"), "original");
}

TEST(include_scope, immutable_empty_and_wrapped_scopes_are_safe) {
    zval empty;
    ZVAL_EMPTY_ARRAY(&empty);
    Array scope(&empty);
    ASSERT_EQ(scope.array(), Z_ARR(empty));
    ASSERT_EQ(mutateScope(scope).offsetGet("first"), "changed");
    ASSERT_EQ(scope.array(), Z_ARR(empty));
    ASSERT_EQ(scope.count(), 0);

    Variant source = Array(StdStrKeyMap{{"first", "original"}, {"second", 42}});
    auto reference = source.toReference();
    Array referenced(reference.const_ptr(), Ctor::CopyRef);
    Array indirect(source.unwrap_ptr(), Ctor::Indirect);
    for (const auto *wrapped : {&referenced, &indirect}) {
        ASSERT_EQ(mutateScope(*wrapped).offsetGet("first"), "changed");
        ASSERT_EQ(wrapped->get("first"), "original");
        ASSERT_EQ(wrapped->get("second"), 42);
    }
}

TEST(include_scope, explicit_references_still_alias_their_original_values) {
    Variant original = "original";
    auto reference = original.toReference();
    Array scope;
    scope.set("shared", reference);
    auto result = mutateScope(scope);
    ASSERT_EQ(result.offsetGet("shared"), "reference changed");
    ASSERT_EQ(reference, "reference changed");
    ASSERT_EQ(scope.get("shared"), "reference changed");
    ASSERT_EQ(scope.count(), 1);
}

TEST(include_scope, exceptions_and_local_destructors_release_private_variables) {
    eval(R"PHP(
        class PhpxScopeTemporary {
            public function __destruct() {
                ++$GLOBALS['phpx_scope_destructors'];
                if ($GLOBALS['phpx_scope_destructor_throws']) {
                    throw new RuntimeException('scope destructor failed');
                }
            }
        }
        $GLOBALS['phpx_scope_destructors'] = 0;
        $GLOBALS['phpx_scope_destructor_throws'] = false;
    )PHP");
    Array scope(StdStrKeyMap{{"make_object", true}});
    ASSERT_TRUE(mutateScope(scope).isArray());
    ASSERT_EQ(global("phpx_scope_destructors"), 1);
    ASSERT_EQ(scope.count(), 1);

    scope.set("throw", true);
    try_call([&]() { mutateScope(scope); }, "included scope failed");
    ASSERT_EQ(global("phpx_scope_destructors"), 2);
    ASSERT_EQ(scope.count(), 2);

    scope.set("throw", false);
    global("phpx_scope_destructor_throws") = true;
    try_call([&]() { mutateScope(scope); }, "scope destructor failed");
    ASSERT_EQ(global("phpx_scope_destructors"), 3);
    eval("unset($GLOBALS['phpx_scope_destructor_throws']);");
    eval("unset($GLOBALS['phpx_scope_destructors']);");
}

TEST(class_constant_update, captures_values_instead_of_indirect_slots_or_references) {
    eval("class PhpxConstantValueCapture { public const VALUE = []; }");
    Array source(StdStrKeyMap{{"key", "borrowed"}});
    ASSERT_TRUE(updateConstant("PhpxConstantValueCapture", "VALUE", source.item("key", false)));
    source.set("key", "replaced");
    ASSERT_EQ(constant("PhpxConstantValueCapture", "VALUE"), "borrowed");

    Variant original = "referenced";
    auto reference = original.toReference();
    ASSERT_TRUE(updateConstant("PhpxConstantValueCapture", "VALUE", reference));
    reference = "changed";
    ASSERT_EQ(constant("PhpxConstantValueCapture", "VALUE"), "referenced");
    auto *slot = findConstant(getClassEntrySafe("PhpxConstantValueCapture"), "VALUE");
    ASSERT_FALSE(Z_ISREF(slot->value));
    ASSERT_NE(Z_TYPE(slot->value), IS_INDIRECT);
    ASSERT_TRUE(updateConstant(slot->ce, "VALUE", Variant(&slot->value, Ctor::Indirect)));
    ASSERT_EQ(constant("PhpxConstantValueCapture", "VALUE"), "referenced");
}

TEST(class_constant_update, replaces_unresolved_initializers_without_evaluating_them) {
    eval(R"PHP(
        class PhpxConstantLazyReplacement {
            public const int VALUE = PHPX_CONSTANT_NOT_DEFINED;
        }
    )PHP");
    auto *ce = getClassEntrySafe("PhpxConstantLazyReplacement");
    ASSERT_EQ(Z_TYPE(findConstant(ce, "VALUE")->value), IS_CONSTANT_AST);
    ASSERT_TRUE(updateConstant(ce, "VALUE", 42));
    ASSERT_EQ(constant(ce, "VALUE"), 42);
    ASSERT_TRUE(updateConstant(ce, "VALUE", null));
    ASSERT_TRUE(constant(ce, "VALUE").isNull());
}

TEST(class_constant_update, rejects_undefined_values_and_ast_inputs) {
    eval(R"PHP(
        class PhpxConstantInvalidInput {
            public const VALUE = 7;
            public const LAZY = PHPX_UNRESOLVED_CONSTANT_INPUT;
        }
    )PHP");
    auto *ce = getClassEntrySafe("PhpxConstantInvalidInput");
    Variant undefined;
    undefined.unset();
    try_call([&]() { updateConstant(ce, "VALUE", undefined); }, "must be a runtime value");
    Variant ast(&findConstant(ce, "LAZY")->value);
    try_call([&]() { updateConstant(ce, "VALUE", ast); }, "must be a runtime value");
    ASSERT_EQ(constant(ce, "VALUE"), 7);
    ASSERT_EQ(Z_TYPE(findConstant(ce, "LAZY")->value), IS_CONSTANT_AST);
}

TEST(class_constant_update, preserves_privileged_flags_and_inherited_aliases) {
    eval(R"PHP(
        class PhpxConstantPrivilegedParent {
            final protected const array VALUE = [];
            private const array PRIVATE_VALUE = [];
        }
        class PhpxConstantPrivilegedChild extends PhpxConstantPrivilegedParent {}
    )PHP");
    auto *parent = getClassEntrySafe("PhpxConstantPrivilegedParent");
    auto *slot = findConstant(parent, "VALUE");
    auto flags = ZEND_CLASS_CONST_FLAGS(slot);
    ASSERT_TRUE(updateConstant(parent, "VALUE", Array{42}));
    ASSERT_EQ(constant(parent, "VALUE").offsetGet(0), 42);
    ASSERT_EQ(ZEND_CLASS_CONST_FLAGS(slot), flags);
    auto *child = getClassEntrySafe("PhpxConstantPrivilegedChild");
    ASSERT_TRUE(updateConstant(child, "VALUE", Array{7}));
    ASSERT_EQ(constant(parent, "VALUE").offsetGet(0), 7);
    ASSERT_TRUE(updateConstant(parent, "PRIVATE_VALUE", null));
    ASSERT_TRUE(constant(parent, "PRIVATE_VALUE").isNull());
    ASSERT_TRUE(updateConstant(parent, "VALUE", null));
    ASSERT_TRUE(constant(parent, "VALUE").isNull());
    ASSERT_FALSE(updateConstant(parent, "MISSING", 1));
    ASSERT_FALSE(updateConstant(static_cast<zend_class_entry *>(nullptr), "VALUE", 1));
}

TEST(class_constant_update, persistent_placeholders_use_request_local_descriptors) {
    auto *ce = getClassEntrySafe("PhpxGtestLifecycleConstants");
    auto *child = getClassEntrySafe("PhpxGtestLifecycleChild");
    auto *prototype = findConstant(ce, "ITEMS", true);
    auto *local = findConstant(ce, "ITEMS");
    ASSERT_NE(local, prototype);
    ASSERT_EQ(Z_TYPE(prototype->value), IS_CONSTANT_AST);
    const auto flags = ZEND_CLASS_CONST_FLAGS(local);
    for (int iteration = 0; iteration < 3; ++iteration) {
        ASSERT_TRUE(updateConstant(ce, "ITEMS", Array{iteration}));
        ASSERT_EQ(constant(ce, "ITEMS").offsetGet(0), iteration);
        ASSERT_TRUE(updateConstant(child, "ITEMS", Array{iteration}));
        ASSERT_EQ(constant(child, "ITEMS").offsetGet(0), iteration);
        ASSERT_TRUE(updateConstant(child, "ITEMS", null));
        ASSERT_TRUE(updateConstant(ce, "ITEMS", null));
        ASSERT_TRUE(constant(ce, "ITEMS").isNull());
        ASSERT_EQ(Z_TYPE(prototype->value), IS_CONSTANT_AST);
        ASSERT_EQ(ZEND_CLASS_CONST_FLAGS(local), flags);
    }
}

TEST(class_constant_update, rejects_shared_descriptors_even_in_a_separated_table) {
    auto *ce = getClassEntrySafe("PhpxGtestLifecycleConstants");
    ASSERT_NE(CE_CONSTANTS_TABLE(ce), &ce->constants_table);
    ASSERT_EQ(findConstant(ce, "SHARED"), findConstant(ce, "SHARED", true));
    try_call([&]() { updateConstant(ce, "SHARED", Array{1}); }, "without request-local storage");
    ASSERT_EQ(constant(ce, "SHARED"), 7);
    auto *child = getClassEntrySafe("PhpxGtestLifecycleChild");
    try_call([&]() { updateConstant(child, "SHARED", 9); }, "without request-local storage");
    eval("class PhpxUserConstantGrandchild extends PhpxGtestLifecycleChild {}");
    auto *grandchild = getClassEntrySafe("PhpxUserConstantGrandchild");
    try_call([&]() { updateConstant(grandchild, "SHARED", 11); }, "without request-local storage");
    auto *unprepared = getClassEntrySafe("PhpxGtestUnpreparedConstantChild");
    try_call([&]() { updateConstant(unprepared, "ITEMS", Array{1}); }, "without request-local storage");
    ASSERT_EQ(constant(ce, "SHARED"), 7);
    ASSERT_EQ(constant(child, "SHARED"), 7);
}

TEST(class_constant_update, opcache_templates_stay_unchanged_while_local_ast_slots_can_be_filled) {
    if (!call("extension_loaded", {"Zend OPcache"}).toBool() || !call("opcache_get_status", {false}).isArray()) {
        GTEST_SKIP() << "OPcache is not enabled for this test process";
    }
    auto path = get_include_dir() + "/cached_constants.php";
    ASSERT_TRUE(call("opcache_compile_file", {path}).toBool());
    include(path, INCLUDE);
    auto *ce = getClassEntrySafe("PhpxCachedConstantValues");
    if (!(ce->ce_flags & ZEND_ACC_IMMUTABLE)) {
        GTEST_SKIP() << "This OPcache configuration did not expose an immutable class";
    }
    auto *prototype = findConstant(ce, "PENDING", true);
    ASSERT_EQ(Z_TYPE(prototype->value), IS_CONSTANT_AST);
    ASSERT_NE(findConstant(ce, "PENDING"), prototype);
    ASSERT_EQ(findConstant(ce, "VALUE"), findConstant(ce, "VALUE", true));
    try_call([&]() { updateConstant(ce, "VALUE", 9); }, "without request-local storage");
    ASSERT_EQ(constant(ce, "VALUE"), 42);
    ASSERT_TRUE(updateConstant(ce, "PENDING", 7));
    ASSERT_EQ(constant(ce, "PENDING"), 7);
    ASSERT_EQ(Z_TYPE(prototype->value), IS_CONSTANT_AST);
    ASSERT_TRUE(updateConstant(ce, "PENDING", null));
}

TEST(class_constant_update, publishes_replacements_before_running_old_value_destructors) {
    eval(R"PHP(
        class PhpxConstantDestructor {
            public const VALUE = null;
            public function __destruct() {
                $GLOBALS['phpx_constant_seen'] = constant(__CLASS__ . '::VALUE');
                throw new RuntimeException('constant destructor failed');
            }
        }
        $GLOBALS['phpx_constant_seen'] = null;
    )PHP");
    ASSERT_TRUE(updateConstant("PhpxConstantDestructor", "VALUE", newObject("PhpxConstantDestructor")));
    try_call([&]() { updateConstant("PhpxConstantDestructor", "VALUE", 42); }, "constant destructor failed");
    ASSERT_EQ(global("phpx_constant_seen"), 42);
    ASSERT_EQ(constant("PhpxConstantDestructor", "VALUE"), 42);
    eval("unset($GLOBALS['phpx_constant_seen']);");
}
