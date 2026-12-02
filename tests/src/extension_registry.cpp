#include "phpx_test.h"
#include "extension_registry_fixture.h"

#include <climits>
#include <atomic>
#include <stdexcept>
#include <thread>

namespace {
php::Extension *extension;
php::Extension *rollback_extension;
int fixture_number;
constexpr int rollback_number = INT_MAX - 10;
bool startup_info_returned = false;
bool rollback_caught = false;
bool rollback_ini_removed = false;
bool missing_startup_rejected = false;
bool retry_succeeded = false;
bool duplicate_rejected = false;
bool registrations_succeeded = false;
bool temporary_rejected = false;
bool premature_callbacks_rejected = false;
bool function_cached_before_callback = false;
bool method_cached_after_activation = false;
php::Class *unactivated_class;

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_registry_method, 0, 0, IS_LONG, 0)
ZEND_END_ARG_INFO()

const zend_function_entry registry_methods[] = {
    ZEND_NAMED_ME(method, php::_exec_method, arginfo_registry_method, ZEND_ACC_PUBLIC)
    ZEND_FE_END
};

class ErrorReportingGuard {
    int previous = EG(error_reporting);

  public:
    ErrorReportingGuard() { EG(error_reporting) = 0; }
    ~ErrorReportingGuard() { EG(error_reporting) = previous; }
};

class Handler : public php::Function {
  public:
    Handler() : Function("phpx_registry_handler") {}
    php::Variant impl(php::Args &) override { return 7; }
} handler;

class MethodHandler : public php::Method {
    int value_;

  public:
    MethodHandler(const char *class_name, int value) : Method(class_name, "method"), value_(value) {}
    php::Variant impl(php::Object &, php::Args &) override { return value_; }
} method_handler("PhpxRegistryClass", 8), override_handler("PhpxRegistryOverride", 9);

bool handlers_registered = php::registerFunctionHandler("phpx_registry_handler", &handler) &&
                           php::registerMethodHandler("PhpxRegistryClass", "method", &method_handler) &&
                           php::registerMethodHandler("PhpxRegistryOverride", "method", &override_handler);
bool duplicate_handlers_rejected = !php::registerFunctionHandler("phpx_registry_handler", &handler) &&
                                   !php::registerMethodHandler("PhpxRegistryClass", "method", &method_handler);

zend_function *registryFunction() {
    return static_cast<zend_function *>(zend_hash_str_find_ptr(CG(function_table), ZEND_STRL("phpx_registry_handler")));
}

zend_function *registryMethod(zend_class_entry *ce) {
    return ce ? static_cast<zend_function *>(zend_hash_str_find_ptr(&ce->function_table, ZEND_STRL("method"))) : nullptr;
}

// Exercise the dispatcher using a zero-argument native frame. The handler
// returns a scalar and does not require a full SAPI request or enter the VM.
bool dispatchScalarFunction(zend_function *function) {
    zend_execute_data frame{};
    frame.func = function;
    auto *previous = EG(current_execute_data);
    EG(current_execute_data) = &frame;
    zval result;
    ZVAL_UNDEF(&result);
    php::_exec_function(&frame, &result);
    EG(current_execute_data) = previous;
    bool valid = Z_TYPE(result) == IS_LONG && Z_LVAL(result) == 7;
    zval_ptr_dtor(&result);
    return valid;
}
}  // namespace

zend_result initializeExtensionRegistryFixture(int type, int module_number) {
    fixture_number = module_number;
    auto *current = EG(current_module);
    extension = new php::Extension(current->name, "test");
#ifndef PHPX_NANO
    extension->addIniEntry("phpx_registry.fixture", "enabled");
#endif
    extension->onStart = [current, module_number]() {
        auto *function = registryFunction();
        function_cached_before_callback = function && function->internal_function.reserved[3] == &handler;
        // Exercise the public PHP API used by ReflectionExtension::info().
        // The module-number mapping must already exist inside onStart.
        auto info_module = *current;
        info_module.info_func = php::extension_info;
        php_info_print_module(&info_module);
        startup_info_returned = true;
        {
            ErrorReportingGuard guard;
            premature_callbacks_rejected =
                php::extension_before_request(MODULE_PERSISTENT, module_number) == FAILURE &&
                php::extension_shutdown(MODULE_PERSISTENT, module_number) == FAILURE;
        }
        static php::Class cls("PhpxRegistryClass");
        static php::Interface iface("PhpxRegistryInterface");
        registrations_succeeded = cls.registerFunctions(registry_methods) && extension->registerClass(&cls) &&
                                  extension->registerInterface(&iface) &&
                                  extension->registerResource("phpx_registry_resource", [](zend_resource *) {});
        auto *method = registryMethod(cls.ptr());
        method_cached_after_activation = method && method->internal_function.reserved[3] == &method_handler;
        static php::Class child("PhpxRegistryChild");
        static php::Class override_class("PhpxRegistryOverride");
        registrations_succeeded = registrations_succeeded && child.extends(&cls) && extension->registerClass(&child) &&
                                  override_class.extends(&cls) && override_class.registerFunctions(registry_methods) &&
                                  extension->registerClass(&override_class);
        unactivated_class = new php::Class("PhpxRegistryLateClass");
        extension->registerConstant("PHPX_REGISTRY_INTEGER", 17);
        extension->registerConstant("PHPX_REGISTRY_FLOAT", 1.5);
        extension->registerConstant("PHPX_REGISTRY_BOOL", true);
        extension->registerConstant("PHPX_REGISTRY_STRING", "ready");
        extension->registerConstant("PHPX_REGISTRY_BYTES", "ab", 2);
        extension->registerConstant("PHPX_REGISTRY_STD_STRING", std::string("text"));
        extension->info({}, {});
    };
    {
        ErrorReportingGuard guard;
        temporary_rejected = php::extension_startup(MODULE_TEMPORARY, module_number) == FAILURE;
    }
    if (php::extension_startup(type, module_number) == FAILURE) {
        return FAILURE;
    }

    // A C++ caller handles its own exception. The framework must unwind its
    // mapping and INI state without translating arbitrary C++ exceptions.
    auto rollback_module = *current;
    rollback_module.name = "phpx_registry_rollback";
    rollback_module.module_number = rollback_number;
    rollback_module.functions = nullptr;
    EG(current_module) = &rollback_module;
    {
        ErrorReportingGuard guard;
        missing_startup_rejected = php::extension_startup(type, rollback_number) == FAILURE;
    }
    rollback_extension = new php::Extension("phpx_registry_rollback", "test");
#ifndef PHPX_NANO
    rollback_extension->addIniEntry("phpx_registry.rollback", "temporary");
#endif
    rollback_extension->onStart = []() { throw std::runtime_error("startup failed"); };
    try {
        php::extension_startup(type, rollback_number);
    } catch (const std::runtime_error &) {
        rollback_caught = true;
    }
#ifndef PHPX_NANO
    rollback_ini_removed = INI_STR("phpx_registry.rollback") == nullptr;
#else
    rollback_ini_removed = true;
#endif
    {
        ErrorReportingGuard guard;
        // A failed MINFO lookup must not insert an entry that blocks retry.
        php::extension_info(&rollback_module);
    }
    rollback_extension->onStart = []() {};
    retry_succeeded = php::extension_startup(type, rollback_number) == SUCCESS;
    {
        ErrorReportingGuard guard;
        duplicate_rejected = php::extension_startup(type, rollback_number) == FAILURE;
    }
    EG(current_module) = current;
    return SUCCESS;
}

zend_result shutdownExtensionRegistryFixture(int type, int module_number) {
    auto first = php::extension_shutdown(type, rollback_number);
    auto second = php::extension_shutdown(type, module_number);
    return first == SUCCESS && second == SUCCESS ? SUCCESS : FAILURE;
}

TEST(extension_registry, startup_publishes_before_callback_and_rolls_back_failures) {
    EXPECT_TRUE(startup_info_returned);
    EXPECT_TRUE(registrations_succeeded);
    EXPECT_TRUE(temporary_rejected);
    EXPECT_TRUE(premature_callbacks_rejected);
    EXPECT_TRUE(rollback_caught);
    EXPECT_TRUE(rollback_ini_removed);
    EXPECT_TRUE(missing_startup_rejected);
    EXPECT_TRUE(retry_succeeded);
    EXPECT_TRUE(duplicate_rejected);
#ifndef PHPX_NANO
    EXPECT_STREQ(INI_STR("phpx_registry.fixture"), "enabled");
#endif
    EXPECT_EQ(php::constant("PHPX_REGISTRY_INTEGER").toInt(), 17);
    EXPECT_DOUBLE_EQ(php::constant("PHPX_REGISTRY_FLOAT").toFloat(), 1.5);
    EXPECT_NE(php::getResource("phpx_registry_resource"), nullptr);
}

TEST(extension_registry, missing_lifecycle_entries_fail_without_inserting_or_dereferencing) {
    // Unknown RSHUTDOWN still tears down SDK request state. Isolate that
    // operation so this test cannot clear roots belonging to other tests.
    auto child = run_in_child_capture_stdout([]() {
        ErrorReportingGuard guard;
        zend_module_entry missing{};
        missing.name = "phpx_registry_missing";
        missing.module_number = INT_MAX;
        for (int i = 0; i < 2; ++i) {
            php::extension_info(nullptr);
            php::extension_info(&missing);
            EXPECT_EQ(php::extension_before_request(MODULE_PERSISTENT, INT_MAX), FAILURE);
            EXPECT_EQ(php::extension_after_request(MODULE_PERSISTENT, INT_MAX), FAILURE);
            EXPECT_EQ(php::extension_shutdown(MODULE_PERSISTENT, INT_MAX), FAILURE);
        }
        auto *previous = EG(current_module);
        EG(current_module) = nullptr;
        EXPECT_EQ(php::extension_startup(MODULE_PERSISTENT, INT_MAX), FAILURE);
        EG(current_module) = &missing;
        EXPECT_EQ(php::extension_startup(MODULE_PERSISTENT, INT_MAX), FAILURE);
        EG(current_module) = previous;
        EXPECT_EQ(php::findFunctionHandler("phpx_registry_missing"), nullptr);
        EXPECT_EQ(php::findMethodHandler("MissingClass", "method"), nullptr);
        php::request_init();
        return ::testing::Test::HasFailure() ? 1 : 0;
    });
    ASSERT_TRUE(child.exited) << child.output;
    EXPECT_EQ(child.exit_code, 0) << child.output;
}

TEST(extension_registry, request_freezes_registration_but_keeps_existing_handlers) {
    ASSERT_TRUE(handlers_registered);
    EXPECT_TRUE(duplicate_handlers_rejected);
    EXPECT_FALSE(unactivated_class->activate());
    EXPECT_EQ(php::findFunctionHandler("phpx_registry_handler"), &handler);
    EXPECT_EQ(php::findMethodHandler("PhpxRegistryClass", "method"), &method_handler);
    EXPECT_FALSE(php::registerFunctionHandler("phpx_registry_late", &handler));
    EXPECT_FALSE(php::registerMethodHandler("LateClass", "method", &method_handler));
    EXPECT_EQ(php::findFunctionHandler("phpx_registry_late"), nullptr);
    EXPECT_EQ(php::findMethodHandler("LateClass", "method"), nullptr);
    try_call([]() { php::Extension late("phpx_registry_late", "test"); }, "registry already frozen");
    try_call([]() { extension->require("late_dependency"); }, "before module startup");
#ifndef PHPX_NANO
    try_call([]() { extension->addIniEntry("phpx_registry.late", "bad"); }, "before module startup");
#endif
    try_call([]() { extension->registerFunctions(nullptr); }, "before module startup");
    try_call([]() { extension->registerClass(nullptr); }, "onStart callback");
    try_call([]() { extension->registerInterface(nullptr); }, "onStart callback");
    try_call([]() { extension->registerResource("late", nullptr); }, "onStart callback");
    try_call([]() { extension->registerConstant("PHPX_REGISTRY_LATE", 1); }, "onStart callback");
    try_call([]() { extension->registerConstant("PHPX_REGISTRY_LATE", 1.5); }, "onStart callback");
    try_call([]() { extension->registerConstant("PHPX_REGISTRY_LATE", true); }, "onStart callback");
    try_call([]() { extension->registerConstant("PHPX_REGISTRY_LATE", "bad"); }, "onStart callback");
    try_call([]() { extension->registerConstant("PHPX_REGISTRY_LATE", "bad", 3); }, "onStart callback");
    try_call([]() { extension->registerConstant("PHPX_REGISTRY_LATE", std::string("bad")); }, "onStart callback");
    try_call([]() { extension->info({"late", "header"}, {}); }, "onStart callback");
    EXPECT_TRUE(php::eval("return !defined('PHPX_REGISTRY_LATE');").toBool());
}

TEST(extension_registry, handler_caches_are_ready_before_requests_and_survive_inheritance) {
    EXPECT_TRUE(function_cached_before_callback);
    EXPECT_TRUE(method_cached_after_activation);
    auto *function = registryFunction();
    ASSERT_NE(function, nullptr);
    EXPECT_EQ(function->internal_function.reserved[3], &handler);
    EXPECT_EQ(php::call("phpx_registry_handler").toInt(), 7);
    EXPECT_EQ(function->internal_function.reserved[3], &handler);

    auto *base = php::getClassEntrySafe("PhpxRegistryClass");
    auto *child = php::getClassEntrySafe("PhpxRegistryChild");
    auto *overriding = php::getClassEntrySafe("PhpxRegistryOverride");
    auto *method = registryMethod(base);
    ASSERT_NE(method, nullptr);
    EXPECT_EQ(method->internal_function.reserved[3], &method_handler);
    ASSERT_NE(registryMethod(child), nullptr);
    EXPECT_EQ(registryMethod(child)->common.scope, base);
    EXPECT_EQ(registryMethod(child)->internal_function.reserved[3], &method_handler);
    EXPECT_EQ(php::newObject(child).call("method").toInt(), 8);
    ASSERT_NE(registryMethod(overriding), nullptr);
    EXPECT_EQ(registryMethod(overriding)->internal_function.reserved[3], &override_handler);
    EXPECT_EQ(php::newObject(overriding).call("method").toInt(), 9);

    auto runtime_child = php::eval("return new class extends PhpxRegistryClass {};").toObject();
    EXPECT_EQ(registryMethod(runtime_child.ce())->internal_function.reserved[3], &method_handler);
    EXPECT_EQ(runtime_child.call("method").toInt(), 8);
    EXPECT_EQ(method->internal_function.reserved[3], &method_handler);
}

TEST(extension_registry, uncached_dispatch_uses_read_only_registry_fallback) {
    auto *function = registryFunction();
    ASSERT_NE(function, nullptr);
    zend_internal_function uncached = function->internal_function;
    uncached.reserved[3] = nullptr;
    EXPECT_TRUE(dispatchScalarFunction(reinterpret_cast<zend_function *>(&uncached)));
    EXPECT_EQ(uncached.reserved[3], nullptr);

    auto object = php::newObject("PhpxRegistryClass");
    auto *method = registryMethod(object.ce());
    ASSERT_NE(method, nullptr);
    zend_internal_function uncached_method = method->internal_function;
    uncached_method.reserved[3] = nullptr;
    zend_execute_data frame{};
    frame.func = reinterpret_cast<zend_function *>(&uncached_method);
    ZVAL_OBJ(&frame.This, object.object());
    auto *previous = EG(current_execute_data);
    EG(current_execute_data) = &frame;
    zval result;
    ZVAL_UNDEF(&result);
    php::_exec_method(&frame, &result);
    EG(current_execute_data) = previous;
    EXPECT_EQ(Z_TYPE(result), IS_LONG);
    if (Z_TYPE(result) == IS_LONG) {
        EXPECT_EQ(Z_LVAL(result), 8);
    }
    zval_ptr_dtor(&result);
    EXPECT_EQ(uncached_method.reserved[3], nullptr);
    EXPECT_EQ(method->internal_function.reserved[3], &method_handler);
}

TEST(extension_registry, zts_concurrent_cached_and_cold_dispatch_do_not_write_shared_slots) {
#ifdef ZTS
    auto child = run_in_child_capture_stdout([]() {
        auto *function = registryFunction();
        if (!function || function->internal_function.reserved[3] != &handler) {
            return 1;
        }
        // Share a cold descriptor between workers without modifying the real
        // persistent descriptor. Any old lazy write is observable afterwards.
        zend_internal_function uncached = function->internal_function;
        uncached.reserved[3] = nullptr;
        std::atomic<int> ready{0};
        std::atomic<bool> start{false};
        std::atomic<int> failures{0};
        std::thread workers[4];
        for (auto &worker : workers) {
            worker = std::thread([&]() {
                ts_resource(0);
                ZEND_TSRMLS_CACHE_UPDATE();
                ready.fetch_add(1, std::memory_order_release);
                while (!start.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                for (int i = 0; i < 128; ++i) {
                    if (!dispatchScalarFunction(function) ||
                        !dispatchScalarFunction(reinterpret_cast<zend_function *>(&uncached))) {
                        failures.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                ts_free_thread();
            });
        }
        while (ready.load(std::memory_order_acquire) != 4) {
            std::this_thread::yield();
        }
        start.store(true, std::memory_order_release);
        for (auto &worker : workers) {
            worker.join();
        }
        return failures.load() == 0 && uncached.reserved[3] == nullptr &&
                       function->internal_function.reserved[3] == &handler ? 0 : 2;
    });
    ASSERT_TRUE(child.exited) << child.output;
    EXPECT_EQ(child.exit_code, 0) << child.output;
#else
    GTEST_SKIP() << "Requires a ZTS PHP runtime";
#endif
}

TEST(extension_registry, request_callback_php_exceptions_return_failure_and_run_cleanup) {
    auto child = run_in_child_capture_stdout([]() {
        extension->onBeforeRequest = []() { php::throwError("before request failed"); };
        if (php::extension_before_request(MODULE_PERSISTENT, fixture_number) != FAILURE || !EG(exception)) {
            return 1;
        }
        php::catchException();
        extension->onBeforeRequest = nullptr;
        if (php::extension_before_request(MODULE_PERSISTENT, fixture_number) != SUCCESS) {
            return 2;
        }
        extension->onAfterRequest = []() { php::throwError("after request failed"); };
        if (php::extension_after_request(MODULE_PERSISTENT, fixture_number) != FAILURE || !EG(exception)) {
            return 3;
        }
        php::catchException();
        php::request_init();
        rollback_extension->onShutdown = []() { php::throwError("shutdown failed"); };
        if (php::extension_shutdown(MODULE_PERSISTENT, rollback_number) != FAILURE || !EG(exception)) {
            return 4;
        }
        php::catchException();
        ErrorReportingGuard guard;
        return php::extension_shutdown(MODULE_PERSISTENT, rollback_number) == FAILURE ? 0 : 5;
    });
    ASSERT_TRUE(child.exited) << child.output;
    EXPECT_EQ(child.exit_code, 0) << child.output;
}
