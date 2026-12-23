#include "phpx_test.h"
#include "extension_registry_fixture.h"
#include "phpx_ext.h"
#include "phpx_fake_scope_guard.h"
#include "phpx_func.h"
#include "typephp_helper.h"
#include "typephp_fiber_generator.h"
#include "typephp_buffer.h"

#include <cerrno>
#include <cstring>
#include <string>
#include <system_error>
#include <functional>
#include <iostream>
#include <type_traits>

BEGIN_EXTERN_C()
#include "zend_ast.h"
END_EXTERN_C()

using namespace std;

static string root_path;

static void init_root_path(const char *_exec_file) {
    char buf[PATH_MAX];
    string file;
    if (_exec_file[0] == '/') {
        file = _exec_file;
    } else {
        char *dir = getcwd(buf, sizeof(buf));
        file = string(dir) + "/" + _exec_file;
    }
    string relative_root_path = file.substr(0, file.rfind('/')) + "/../";
    char *_realpath = realpath(relative_root_path.c_str(), buf);
    if (_realpath == nullptr) {
        root_path = relative_root_path;
    } else {
        root_path = string(_realpath);
    }
}

const string &get_root_path() {
    return root_path;
}

string get_tests_dir() {
    return get_root_path() + "/tests";
}

string get_include_dir() {
    return get_root_path() + "/tests/include";
}

php::String get_machine_architecture() {
    return php::eval("return php_uname('m');").toString();
}

void try_call(const std::function<void(void)> &fn, const php::String &msg, bool print) {
    try {
        fn();
    } catch (zend_object *ex) {
        auto e = php::catchException();
        auto s = e.call("getMessage");
        if (print) {
            s.print();
        }
        bool expected = php::str_contains(s, msg).toBool();
        if (!expected) {
            fprintf(stderr, "ERROR: %s\n", s.toCString());
        }
        EXPECT_TRUE(expected);
        return;
    }
    ADD_FAILURE() << "Expected a PHP exception containing: " << msg.toCString();
}

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_void, 0, 0, IS_VOID, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_mixed, 0, 0, IS_MIXED, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_hook_get, 0, 0, IS_STRING, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_hook_set, 0, 1, IS_VOID, 0)
ZEND_ARG_TYPE_INFO(0, value, IS_STRING, 0)
ZEND_END_ARG_INFO()

ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(arginfo_builder_describe, 0, 1, IS_LONG, 0)
ZEND_ARG_TYPE_INFO(0, delta, IS_LONG, 0)
ZEND_END_ARG_INFO()

static zend_class_entry *gtest_hooked_ce = nullptr;
static zend_class_entry *gtest_hooked_child_ce = nullptr;
static zend_class_entry *gtest_hooked_inherited_ce = nullptr;
static zend_class_entry *gtest_hook_interface_ce = nullptr;
static php::Interface *gtest_builder_interface = nullptr;
static php::Class *gtest_builder_base = nullptr;
static php::Class *gtest_builder_child = nullptr;
static php::Class *gtest_builder_direct_child = nullptr;

static ZEND_METHOD(PhpxGtestHooked, readHook) {
    zval rv;
    zval *value = zend_read_property(gtest_hooked_ce, Z_OBJ_P(ZEND_THIS), ZEND_STRL("stored"), false, &rv);
    RETURN_STR(zval_get_string(value));
}

static ZEND_METHOD(PhpxGtestHooked, writeHook) {
    zend_string *value;
    ZEND_PARSE_PARAMETERS_START(1, 1)
    Z_PARAM_STR(value)
    ZEND_PARSE_PARAMETERS_END();

    zend_update_property_str(gtest_hooked_ce, Z_OBJ_P(ZEND_THIS), ZEND_STRL("stored"), value);
}

static ZEND_METHOD(PhpxGtestHookedChild, readHook) {
    RETURN_STRING("child");
}

static const zend_function_entry hooked_object_methods[] = {
    ZEND_ME(PhpxGtestHooked, readHook, arginfo_hook_get, ZEND_ACC_PUBLIC)
        ZEND_ME(PhpxGtestHooked, writeHook, arginfo_hook_set, ZEND_ACC_PUBLIC) ZEND_FE_END};

static const zend_function_entry hooked_child_methods[] = {
    ZEND_ME(PhpxGtestHookedChild, readHook, arginfo_hook_get, ZEND_ACC_PUBLIC) ZEND_FE_END};

static ZEND_METHOD(PhpxGtestBuiltBase, describe) {}

static const zend_function_entry builder_object_methods[] = {
    ZEND_ME(PhpxGtestBuiltBase, describe, arginfo_builder_describe, ZEND_ACC_PUBLIC) ZEND_FE_END};

static const zend_function_entry builder_interface_methods[] = {
    ZEND_ABSTRACT_ME(PhpxGtestBuiltInterface, describe, arginfo_builder_describe) ZEND_FE_END};

class GtestBuilderDescribeMethod final : public php::Method {
  public:
    GtestBuilderDescribeMethod() : Method("PhpxGtestBuiltBase", "describe") {
        php::registerMethodHandler("PhpxGtestBuiltBase", "describe", this);
    }

    php::Variant impl(php::Object &object, php::Args &args) override {
        return object.attr("value").toInt() + args[0].toInt();
    }
};

php::Class *get_gtest_builder_base() {
    return gtest_builder_base;
}

php::Class *get_gtest_builder_child() {
    return gtest_builder_child;
}

php::Class *get_gtest_builder_direct_child() {
    return gtest_builder_direct_child;
}

php::Interface *get_gtest_builder_interface() {
    return gtest_builder_interface;
}

zend_class_entry *get_gtest_hooked_class() {
    return gtest_hooked_ce;
}

zend_class_entry *get_gtest_hooked_child_class() {
    return gtest_hooked_child_ce;
}

zend_class_entry *get_gtest_hooked_inherited_class() {
    return gtest_hooked_inherited_ce;
}

static php::Array generator_payload(const php::Var &value, const php::Var &key = php::null, bool has_key = false) {
    if (has_key) {
        return php::Array(php::StdStrKeyMap{{"key", key}, {"value", value}, {"has_key", true}});
    }
    return php::Array(php::StdStrKeyMap{{"value", value}, {"has_key", false}});
}

static int gtest_exit_status = 0;

static void php_main() {
    gtest_exit_status = RUN_ALL_TESTS();
}

static ZEND_FUNCTION(main) {
    php_main();
}

static ZEND_FUNCTION(phpx_test_generator_sequence) {
    try {
        bool closed = false;
        php::Var sent = typephp_fiber_suspend(generator_payload(10), &closed);
        if (closed) {
            RETURN_NULL();
        }
        typephp_fiber_suspend(generator_payload(sent, 7, true), &closed);
        RETURN_LONG(42);
    } catch (zend_object *exception) {
        ZEND_ASSERT(EG(exception) == exception);
    }
}

static ZEND_FUNCTION(phpx_test_generator_yield_from_array) {
    try {
        php::Array values;
        values.set("first", "A");
        values.set(3, "B");
        bool closed = false;
        typephp_fiber_yield_from(values, &closed);
        RETURN_LONG(21);
    } catch (zend_object *exception) {
        ZEND_ASSERT(EG(exception) == exception);
    }
}

static ZEND_FUNCTION(phpx_test_generator_yield_from_generator) {
    try {
        php::Var iterator = php::eval("return (function () { yield 'nested' => 5; return 77; })();");
        bool closed = false;
        php::Var result = typephp_fiber_yield_from(iterator, &closed);
        ZVAL_COPY(return_value, result.const_ptr());
    } catch (zend_object *exception) {
        ZEND_ASSERT(EG(exception) == exception);
    }
}

static ZEND_FUNCTION(phpx_test_generator_yield_from_iterator_aggregate) {
    try {
        php::Var iterator = php::eval(R"PHP(
            return new class implements IteratorAggregate {
                public function getIterator(): Traversable {
                    return new ArrayIterator(['aggregate' => 12]);
                }
            };
        )PHP");
        bool closed = false;
        typephp_fiber_yield_from(iterator, &closed);
        RETURN_LONG(33);
    } catch (zend_object *exception) {
        ZEND_ASSERT(EG(exception) == exception);
    }
}

static ZEND_FUNCTION(phpx_test_generator_yield_from_send) {
    try {
        php::Var iterator = php::eval(R"PHP(
            return (function () {
                $sent = yield 'initial';
                yield $sent;
                return 99;
            })();
        )PHP");
        bool closed = false;
        php::Var result = typephp_fiber_yield_from(iterator, &closed);
        ZVAL_COPY(return_value, result.const_ptr());
    } catch (zend_object *exception) {
        ZEND_ASSERT(EG(exception) == exception);
    }
}

static ZEND_FUNCTION(phpx_test_generator_yield_from_throw) {
    try {
        php::Var iterator = php::eval(R"PHP(
            return (function () {
                try {
                    yield 'initial';
                } catch (RuntimeException $exception) {
                    yield 'caught' => $exception->getMessage();
                }
                return 91;
            })();
        )PHP");
        bool closed = false;
        php::Var result = typephp_fiber_yield_from(iterator, &closed);
        ZVAL_COPY(return_value, result.const_ptr());
    } catch (zend_object *exception) {
        ZEND_ASSERT(EG(exception) == exception);
    }
}

static ZEND_FUNCTION(phpx_test_generator_returns_immediately) {
    RETURN_LONG(17);
}

static ZEND_FUNCTION(phpx_test_lexical_call_scope) {
    zend_class_entry *scope = php::detail::getLexicalCallScope();
    if (scope == nullptr) {
        RETURN_NULL();
    }
    RETURN_STR_COPY(scope->name);
}

// clang-format off
static const zend_function_entry ext_functions[] = {
    ZEND_NAMED_FE(phpx_registry_handler, php::_exec_function, arginfo_mixed)
    ZEND_FE(main, arginfo_void) ZEND_FE(phpx_test_generator_sequence, arginfo_mixed)
	ZEND_FE(phpx_test_generator_yield_from_array, arginfo_mixed)
	ZEND_FE(phpx_test_generator_yield_from_generator, arginfo_mixed)
	ZEND_FE(phpx_test_generator_yield_from_iterator_aggregate, arginfo_mixed)
	ZEND_FE(phpx_test_generator_yield_from_send, arginfo_mixed)
	ZEND_FE(phpx_test_generator_yield_from_throw, arginfo_mixed)
	ZEND_FE(phpx_test_generator_returns_immediately, arginfo_mixed)
	ZEND_FE(phpx_test_lexical_call_scope, arginfo_mixed)
	ZEND_FE_END
};
// clang-format on


static zend_class_entry *gtest_lifecycle_constants_ce = nullptr;

static void registerLifecycleConstantFixtures() {
    zend_class_entry ce;
    INIT_CLASS_ENTRY(ce, "PhpxGtestLifecycleConstants", nullptr);
    gtest_lifecycle_constants_ce = zend_register_internal_class(&ce);

    // Match the immutable AST placeholder emitted by TypePHP's gen_stub.php.
    auto *ast_ref = static_cast<zend_ast_ref *>(pemalloc(sizeof(zend_ast_ref) + sizeof(zend_ast_zval), 1));
    GC_SET_REFCOUNT(ast_ref, 1);
    GC_TYPE_INFO(ast_ref) = GC_CONSTANT_AST | ((GC_PERSISTENT | GC_IMMUTABLE) << GC_FLAGS_SHIFT);
    auto *ast = reinterpret_cast<zend_ast_zval *>(GC_AST(ast_ref));
    ast->kind = ZEND_AST_ZVAL;
    ast->attr = 0;
    ZVAL_EMPTY_ARRAY(&ast->val);
    Z_LINENO(ast->val) = 0;
    zval value;
    Z_TYPE_INFO(value) = IS_CONSTANT_AST;
    Z_AST(value) = ast_ref;
    zend_string *name = zend_string_init_interned(ZEND_STRL("ITEMS"), true);
    zend_declare_typed_class_constant(gtest_lifecycle_constants_ce, name, &value,
                                      ZEND_ACC_PUBLIC | ZEND_ACC_FINAL, nullptr,
                                      ZEND_TYPE_INIT_CODE(IS_ARRAY, false, 0));
    zend_declare_class_constant_long(gtest_lifecycle_constants_ce, ZEND_STRL("SHARED"), 7);

    zend_class_entry child;
    INIT_CLASS_ENTRY(child, "PhpxGtestLifecycleChild", nullptr);
    auto *child_ce = zend_register_internal_class_ex(&child, gtest_lifecycle_constants_ce);
    // TypePHP also reserves a map-pointer slot for inherited AST constants.
    if ((child_ce->ce_flags & ZEND_ACC_HAS_AST_CONSTANTS) && !ZEND_MAP_PTR(child_ce->mutable_data)) {
        ZEND_MAP_PTR_INIT(child_ce->mutable_data, static_cast<zend_class_mutable_data *>(zend_map_ptr_new()));
    }

    zend_class_entry unprepared;
    INIT_CLASS_ENTRY(unprepared, "PhpxGtestUnpreparedConstantChild", nullptr);
    zend_register_internal_class_ex(&unprepared, gtest_lifecycle_constants_ce);
}

static PHP_MINIT_FUNCTION(phpx_gtest_runtime) {
    if (initializeExtensionRegistryFixture(type, module_number) == FAILURE) {
        return FAILURE;
    }
    registerLifecycleConstantFixtures();
    if (typephp_register_buffer_class() == FAILURE) {
        return FAILURE;
    }
    typephp_register_fiber_generator_class();
    static GtestBuilderDescribeMethod builder_describe_method;

    zend_class_entry hooked_ce;
    INIT_CLASS_ENTRY(hooked_ce, "PhpxGtestHooked", hooked_object_methods);
    gtest_hooked_ce = zend_register_internal_class(&hooked_ce);
    // PHP 8.5 rejects refcounted defaults for internal properties, while
    // zend_declare_property_string() still creates a refcounted zval. Build
    // the default from a permanent interned string instead.
    zval stored_default;
    ZVAL_INTERNED_STR(&stored_default, zend_string_init_interned(ZEND_STRL("initial"), true));
    zend_declare_property(gtest_hooked_ce, ZEND_STRL("stored"), &stored_default, ZEND_ACC_PRIVATE);

    zval plain_default;
    ZVAL_LONG(&plain_default, 5);
    zend_declare_property(gtest_hooked_ce, ZEND_STRL("plain"), &plain_default, ZEND_ACC_PUBLIC);

    zval hooked_default;
    ZVAL_EMPTY_STRING(&hooked_default);
    zend_string *hooked_name = zend_string_init(ZEND_STRL("value"), true);
    zend_property_info *hooked_info = zend_declare_typed_property(gtest_hooked_ce,
                                                                  hooked_name,
                                                                  &hooked_default,
                                                                  ZEND_ACC_PUBLIC,
                                                                  nullptr,
                                                                  ZEND_TYPE_INIT_CODE(IS_STRING, false, 0));
    zend_string_release(hooked_name);
    typephp_register_property_hooks(gtest_hooked_ce, hooked_info, "readhook", "writehook");

    zend_class_entry hooked_child_ce;
    INIT_CLASS_ENTRY(hooked_child_ce, "PhpxGtestHookedChild", hooked_child_methods);
    gtest_hooked_child_ce = zend_register_internal_class_ex(&hooked_child_ce, gtest_hooked_ce);
    zend_string *child_value_name = zend_string_init(ZEND_STRL("value"), true);
    typephp_prepare_property_redeclaration(gtest_hooked_child_ce, child_value_name);
    zval child_value_default;
    ZVAL_EMPTY_STRING(&child_value_default);
    zend_property_info *child_value_info = zend_declare_typed_property(gtest_hooked_child_ce,
                                                                       child_value_name,
                                                                       &child_value_default,
                                                                       ZEND_ACC_PUBLIC,
                                                                       nullptr,
                                                                       ZEND_TYPE_INIT_CODE(IS_STRING, false, 0));
    zend_string_release(child_value_name);
    typephp_register_property_hooks(gtest_hooked_child_ce, child_value_info, "readhook", {});
    typephp_finalize_property_hook_inheritance(gtest_hooked_child_ce);

    zend_class_entry hooked_inherited_ce;
    INIT_CLASS_ENTRY(hooked_inherited_ce, "PhpxGtestHookedInherited", nullptr);
    gtest_hooked_inherited_ce = zend_register_internal_class_ex(&hooked_inherited_ce, gtest_hooked_ce);
    zend_string *inherited_value_name = zend_string_init(ZEND_STRL("value"), true);
    typephp_prepare_property_redeclaration(gtest_hooked_inherited_ce, inherited_value_name);
    zval inherited_value_default;
    ZVAL_EMPTY_STRING(&inherited_value_default);
    zend_declare_typed_property(gtest_hooked_inherited_ce,
                                inherited_value_name,
                                &inherited_value_default,
                                ZEND_ACC_PUBLIC,
                                nullptr,
                                ZEND_TYPE_INIT_CODE(IS_STRING, false, 0));
    zend_string_release(inherited_value_name);
    typephp_finalize_property_hook_inheritance(gtest_hooked_inherited_ce);

    zend_class_entry hook_interface_ce;
    INIT_CLASS_ENTRY(hook_interface_ce, "PhpxGtestHookInterface", nullptr);
    gtest_hook_interface_ce = zend_register_internal_interface(&hook_interface_ce);
    zval interface_default;
    ZVAL_UNDEF(&interface_default);
    zend_string *interface_name = zend_string_init(ZEND_STRL("contractValue"), true);
    zend_property_info *interface_info =
        zend_declare_typed_property(gtest_hook_interface_ce,
                                    interface_name,
                                    &interface_default,
                                    ZEND_ACC_PUBLIC | ZEND_ACC_ABSTRACT | ZEND_ACC_VIRTUAL,
                                    nullptr,
                                    ZEND_TYPE_INIT_CODE(IS_STRING, false, 0));
    zend_string_release(interface_name);
    typephp_register_abstract_property_hooks(gtest_hook_interface_ce, interface_info, true, true);

    gtest_builder_interface = new php::Interface("PhpxGtestBuiltInterface");
    gtest_builder_interface->registerFunctions(builder_interface_methods);
    gtest_builder_interface->activate();

    gtest_builder_base = new php::Class("PhpxGtestBuiltBase");
    gtest_builder_base->registerFunctions(builder_object_methods);
    gtest_builder_base->addProperty("value", 7, php::PUBLIC);
    gtest_builder_base->addProperty("label", "built", php::PUBLIC);
    gtest_builder_base->addStaticProperty("counter", 3, php::PUBLIC);
    gtest_builder_base->addConstant("KIND", 42);
    gtest_builder_base->addConstant("NAME", "builder");
    gtest_builder_base->alias("PhpxGtestBuiltAlias");
    gtest_builder_base->activate();

    gtest_builder_child = new php::Class("PhpxGtestBuiltChild");
    gtest_builder_child->extends(gtest_builder_base);
    gtest_builder_child->implements(gtest_builder_interface);
    gtest_builder_child->activate();

    gtest_builder_direct_child = new php::Class("PhpxGtestBuiltDirectChild");
    gtest_builder_direct_child->extends(gtest_builder_base->ptr());
    gtest_builder_direct_child->implements(gtest_builder_interface->ptr());
    gtest_builder_direct_child->activate();
    return SUCCESS;
}

static PHP_MSHUTDOWN_FUNCTION(phpx_gtest_runtime) {
    // Zend's internal-class AST destructor expects enum initializers. TypePHP
    // frees its own persistent placeholder block before class destruction.
    auto *placeholder = static_cast<zend_class_constant *>(
        zend_hash_str_find_ptr(&gtest_lifecycle_constants_ce->constants_table, ZEND_STRL("ITEMS")));
    pefree(Z_AST(placeholder->value), 1);
    ZVAL_NULL(&placeholder->value);
    gtest_lifecycle_constants_ce = nullptr;
    typephp_unregister_fiber_generator_class();
    typephp_unregister_buffer_class();
    gtest_hooked_ce = nullptr;
    gtest_hooked_child_ce = nullptr;
    gtest_hooked_inherited_ce = nullptr;
    gtest_hook_interface_ce = nullptr;
    gtest_builder_interface = nullptr;
    gtest_builder_base = nullptr;
    gtest_builder_child = nullptr;
    gtest_builder_direct_child = nullptr;
    return shutdownExtensionRegistryFixture(type, module_number);
}

static zend_module_entry phpx_gtest_module = {
    STANDARD_MODULE_HEADER,
    "phpx_gtest_runtime",
    ext_functions,
    PHP_MINIT(phpx_gtest_runtime),
    PHP_MSHUTDOWN(phpx_gtest_runtime),
    nullptr,
    nullptr,
    nullptr,
    "test",
    STANDARD_MODULE_PROPERTIES,
};

static int phpx_gtest_embed_startup(sapi_module_struct *sapi_module) {
    return php_module_startup(sapi_module, &phpx_gtest_module);
}

int main(int argc, char **argv) {
    // php_embed_init() starts a request immediately after MINIT. Register the
    // test module as an additional module so its persistent functions and
    // classes are present before Zend snapshots the persistent-table bounds.
    // Starting it after php_embed_init() makes PHP 8.5 treat those symbols as
    // request-local and destroy their permanent names during request shutdown.
    php_embed_module.startup = phpx_gtest_embed_startup;
    if (php_embed_init(argc, argv) == FAILURE) {
        return 255;
    }

    php::request_init();
    init_root_path(argv[0]);
    ::testing::InitGoogleTest(&argc, argv);

    zend_first_try {
        try {
            php::eval("main();");
        } catch (zend_object *e) {
            gtest_exit_status = EG(exit_status);
            CG(unclean_shutdown) = 1;
            zend_exception_error(e, E_ERROR);
        }
    }
    zend_end_try();

    php::request_shutdown();
    php_embed_shutdown();

    return gtest_exit_status;
}

php::Array create_map() {
    php::Array v1;
    v1.set("c++", 1);
    v1.set("java", 2);
    v1.set("php", 3);
    v1.set("golang", 4);
    v1.set("node.js", 5);
    return v1;
}

php::Array create_list() {
    return {"php", "java", "go", "python", "c++"};
}

ChildResult run_in_child_capture_stdout(const std::function<int(void)> &func) {
    std::fflush(nullptr);
    std::cout.flush();
    std::cerr.flush();

    int pipefd[2];
    if (pipe(pipefd) == -1) {
        throw std::system_error(errno, std::generic_category(), "pipe");
    }

    pid_t pid = fork();
    if (pid == -1) {
        close(pipefd[0]);
        close(pipefd[1]);
        throw std::system_error(errno, std::generic_category(), "fork");
    }

    if (pid == 0) {
        // child
        if (dup2(pipefd[1], STDOUT_FILENO) == -1) {
            _exit(127);
        }
        if (dup2(pipefd[1], STDERR_FILENO) == -1) {
            _exit(127);
        }
        ::close(pipefd[0]);
        ::close(pipefd[1]);

        try {
            int r = func();
            std::fflush(nullptr);
            long code_long = 0;
            code_long = static_cast<long>(r);
            int code = static_cast<int>(code_long & 0xFF);
            _exit(code);
        } catch (...) {
            std::fflush(nullptr);
            _exit(1);
        }
    } else {
        // parent
        ::close(pipefd[1]);

        std::string collected;
        constexpr size_t BUF_SIZE = 4096;
        char buf[BUF_SIZE];

        while (true) {
            ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
            if (n > 0) {
                collected.append(buf, buf + n);
            } else if (n == 0) {
                break;
            } else {  // n == -1
                if (errno == EINTR) continue;
                int saved_errno = errno;
                ::close(pipefd[0]);
                int status_dummy = 0;
                pid_t wdummy;
                do {
                    wdummy = waitpid(pid, &status_dummy, 0);
                } while (wdummy == -1 && errno == EINTR);
                throw std::system_error(saved_errno, std::generic_category(), "read from pipe");
            }
        }

        ::close(pipefd[0]);

        int status = 0;
        pid_t w;
        do {
            w = waitpid(pid, &status, 0);
        } while (w == -1 && errno == EINTR);

        if (w == -1) {
            throw std::system_error(errno, std::generic_category(), "waitpid");
        }

        ChildResult res;
        res.output = std::move(collected);
        if (WIFEXITED(status)) {
            res.exited = true;
            res.exit_code = WEXITSTATUS(status);
            res.term_signal = 0;
        } else if (WIFSIGNALED(status)) {
            res.exited = false;
            res.exit_code = -1;
            res.term_signal = WTERMSIG(status);
        } else {
            res.exited = false;
            res.exit_code = -1;
            res.term_signal = 0;
        }
        return res;
    }
}
