/*
  +----------------------------------------------------------------------+
  | PHP-X                                                                |
  +----------------------------------------------------------------------+
  | This source file is subject to version 2.0 of the Apache license,    |
  | that is bundled with this package in the file LICENSE, and is        |
  | available through the world-wide-web at the following url:           |
  | http://www.apache.org/licenses/LICENSE-2.0.html                      |
  | If you did not receive a copy of the Apache2.0 license and are unable|
  | to obtain it through the world-wide-web, please send a note to       |
  | license@swoole.com so we can mail you a copy immediately.            |
  +----------------------------------------------------------------------+
  | Author: Tianfeng Han  <rango@swoole.com>                             |
  +----------------------------------------------------------------------+
*/

#include "phpx_ext.h"
#include "phpx_helper.h"
#include "runtime_init.h"

#include <mutex>
#include <unordered_map>

namespace php {
#define FUNC_RESERVE_INDEX 3
static_assert(FUNC_RESERVE_INDEX < ZEND_MAX_RESERVED_RESOURCES);

static std::unordered_map<std::string, std::unordered_map<std::string, Method *>> method_handlers;
static std::unordered_map<std::string, Function *> function_handlers;
static std::unordered_map<std::string, Resource *> resource_map;
static std::unordered_map<std::string, Class *> class_map;
static std::unordered_map<std::string, Interface *> interface_map;
static std::unordered_map<std::string, Extension *> _name_to_extension;
static std::unordered_map<int, Extension *> _module_number_to_extension;

namespace {
struct RegistryState {
    std::mutex mutex;
    bool frozen = false;
};

RegistryState &registryState() {
    static RegistryState state;
    return state;
}

thread_local const Extension *starting_extension = nullptr;

Extension *findExtension(int module_number) {
    auto &state = registryState();
    std::lock_guard<std::mutex> lock(state.mutex);
    auto it = _module_number_to_extension.find(module_number);
    return it == _module_number_to_extension.end() ? nullptr : it->second;
}

}  // namespace

bool detail::extensionRegistriesFrozen() {
    auto &state = registryState();
    std::lock_guard<std::mutex> lock(state.mutex);
    return state.frozen;
}

void detail::freezeExtensionRegistries() noexcept {
    auto &state = registryState();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.frozen = true;
}

bool registerFunctionHandler(const char *name, Function *handler) {
    auto &state = registryState();
    std::lock_guard<std::mutex> lock(state.mutex);
    return !state.frozen && name && handler && function_handlers.emplace(name, handler).second;
}

bool registerMethodHandler(const char *class_name, const char *name, Method *handler) {
    auto &state = registryState();
    std::lock_guard<std::mutex> lock(state.mutex);
    return !state.frozen && class_name && name && handler && method_handlers[class_name].emplace(name, handler).second;
}

Function *findFunctionHandler(const char *name) {
    if (!name) {
        return nullptr;
    }
    auto &state = registryState();
    std::lock_guard<std::mutex> lock(state.mutex);
    auto it = function_handlers.find(name);
    return it == function_handlers.end() ? nullptr : it->second;
}

Method *findMethodHandler(const char *class_name, const char *name) {
    if (!class_name || !name) {
        return nullptr;
    }
    auto &state = registryState();
    std::lock_guard<std::mutex> lock(state.mutex);
    auto c = method_handlers.find(class_name);
    if (c == method_handlers.end()) {
        return nullptr;
    }
    auto m = c->second.find(name);
    return m == c->second.end() ? nullptr : m->second;
}

static bool initializeModuleFunctionCaches(zend_module_entry *module) {
    if (!module->functions) {
        return true;
    }
    for (auto entry = module->functions; entry->fname; ++entry) {
        if (entry->handler != _exec_function) {
            continue;
        }
        auto *function = static_cast<zend_function *>(
            zend_hash_str_find_ptr_lc(CG(function_table), entry->fname, strlen(entry->fname)));
        auto *handler = findFunctionHandler(entry->fname);
        if (!function || function->type != ZEND_INTERNAL_FUNCTION || function->internal_function.module != module ||
            function->internal_function.handler != _exec_function || !handler) {
            error(E_WARNING, "Cannot initialize PHPX function cache for %s", entry->fname);
            return false;
        }
        function->internal_function.reserved[FUNC_RESERVE_INDEX] = handler;
    }
    return true;
}

bool detail::initializeClassHandlerCaches(zend_class_entry *ce) {
    if (extensionRegistriesFrozen()) {
        return false;
    }
    void *pointer;
    ZEND_HASH_FOREACH_PTR(&ce->function_table, pointer) {
        auto *function = static_cast<zend_function *>(pointer);
        // Inherited descriptors already carry their declaring class's cache.
        // Do not rewrite a shared parent descriptor while activating a child.
        if (function->type != ZEND_INTERNAL_FUNCTION || function->common.scope != ce ||
            function->internal_function.handler != _exec_method) {
            continue;
        }
        auto *handler = findMethodHandler(ZSTR_VAL(ce->name), ZSTR_VAL(function->common.function_name));
        if (!handler) {
            error(E_WARNING, "Cannot initialize PHPX method cache for %s::%s", ZSTR_VAL(ce->name),
                  ZSTR_VAL(function->common.function_name));
            return false;
        }
        function->internal_function.reserved[FUNC_RESERVE_INDEX] = handler;
    } ZEND_HASH_FOREACH_END();
    return true;
}

Extension::Extension(const char *_name, const char *_version) {
    module.name = _name;
    module.version = _version;
    name = _name;
    version = _version;
    functions = nullptr;
    bool registered;
    {
        auto &state = registryState();
        std::lock_guard<std::mutex> lock(state.mutex);
        registered = !state.frozen && _name_to_extension.emplace(_name, this).second;
    }
    if (!registered) {
        throwError("Cannot register PHPX extension %s: duplicate name or registry already frozen", _name);
    }
}

void Extension::require(const char *name, const char *version) {
    checkStartupStatus(BEFORE_START, __func__);
    if (deps_.size() < deps_count + 2) {
        deps_.resize(deps_.size() + 8);
    }

    module.deps = deps_.data();
    auto *deps_array = const_cast<zend_module_dep *>(module.deps);
    deps_array[deps_count].name = name;
    deps_array[deps_count].rel = nullptr;
    deps_array[deps_count].version = version;
    deps_array[deps_count].type = MODULE_DEP_REQUIRED;

    deps_array[deps_count + 1].name = nullptr;
    deps_array[deps_count + 1].rel = nullptr;
    deps_array[deps_count + 1].version = nullptr;
    deps_array[deps_count + 1].type = 0;

    deps_count++;
}

bool Extension::registerClass(Class *c) const {
    checkStartupStatus(AFTER_START, __func__);
    if (!c->activate()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(registryState().mutex);
    class_map[c->getName()] = c;
    return true;
}

bool Extension::registerInterface(Interface *i) const {
    checkStartupStatus(AFTER_START, __func__);
    if (!i->activate()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(registryState().mutex);
    interface_map[i->getName()] = i;
    return true;
}

bool Extension::registerResource(const char *name, resource_dtor dtor) const {
    checkStartupStatus(AFTER_START, __func__);
    auto *res = new Resource;
    int type = zend_register_list_destructors_ex(dtor, nullptr, name, 0);
    if (type < 0) {
        delete res;
        return false;
    }
    res->type = type;
    res->name = name;
    std::lock_guard<std::mutex> lock(registryState().mutex);
    resource_map[name] = res;
    return true;
}

void Extension::registerConstant(const char *name, bool v) const {
    checkStartupStatus(AFTER_START, __func__);
    zend_register_bool_constant(name, strlen(name), v, CONST_CS | CONST_PERSISTENT, module.module_number);
}

void Extension::registerConstant(const char *name, const char *v) const {
    checkStartupStatus(AFTER_START, __func__);
    zend_register_string_constant(name, strlen(name), v, CONST_CS | CONST_PERSISTENT, module.module_number);
}

void Extension::registerConstant(const char *name, const char *v, size_t len) const {
    checkStartupStatus(AFTER_START, __func__);
    zend_register_stringl_constant(name, strlen(name), v, len, CONST_CS | CONST_PERSISTENT, module.module_number);
}

void Extension::registerConstant(const char *name, const std::string &v) const {
    checkStartupStatus(AFTER_START, __func__);
    zend_register_stringl_constant(
        name, strlen(name), v.c_str(), v.length(), CONST_CS | CONST_PERSISTENT, module.module_number);
}

bool Extension::registerFunctions(const zend_function_entry *_functions) {
    checkStartupStatus(BEFORE_START, __func__);
    functions = copy_function_entries(_functions);
    zend_function_entry *ptr = functions;

    while (ptr->fname) {
        ptr->handler = _exec_function;
        if (!findFunctionHandler(ptr->fname)) {
            error(E_ERROR, "No function named %s", ptr->fname);
            return false;
        }
        ptr++;
    }
    module.functions = functions;
    return true;
}

zend_result Extension::registerIniEntries(int module_number) {
    if (ini_entries.empty()) {
        return SUCCESS;
    }

    auto *entry_defs = new zend_ini_entry_def[ini_entries.size() + 1];

    for (auto i = 0; i < ini_entries.size(); ++i) {
        IniEntry &entry = ini_entries[i];
        zend_ini_entry_def def = {
            entry.name.c_str(),
            nullptr,
            nullptr,
            nullptr,
            nullptr,
            entry.default_value.c_str(),
            nullptr,
            (uint32_t) entry.default_value.size(),
            (uint16_t) entry.name.size(),
            (uint8_t) entry.modifiable,
        };
        entry_defs[i] = def;
    }
    memset(entry_defs + ini_entries.size(), 0, sizeof(*entry_defs));

    auto result = zend_register_ini_entries_ex(entry_defs, module_number, module.type);
    delete[] entry_defs;
    return result;
}

void Extension::unregisterIniEntries(int module_number) const {
    if (!ini_entries.empty()) {
        zend_unregister_ini_entries_ex(module_number, module.type);
    }
}

void Extension::checkStartupStatus(const StartupStatus status, const char *func) const {
    if (detail::extensionRegistriesFrozen() ||
        (status == AFTER_START && (phase != Phase::Starting || starting_extension != this)) ||
        (status == BEFORE_START && phase != Phase::Configured)) {
        throwError("php::%s must be called %s", func,
                   status == BEFORE_START ? "before module startup and the first request"
                                          : "during this extension's onStart callback");
    }
}

#ifndef PHPX_NANO
void Extension::addIniEntry(const char *name, const char *default_value, int modifiable) {
    checkStartupStatus(BEFORE_START, __func__);
    IniEntry entry;
    entry.name = name;
    entry.default_value = default_value;
    entry.modifiable = modifiable;
    ini_entries.push_back(entry);
}
#endif

void Extension::printInfo() const {
    if (!header.empty() && !body.empty()) {
        php_info_print_table_start();
        size_t size = header.size();
        switch (size) {
        case 2:
            php_info_print_table_header(size, header[0].c_str(), header[1].c_str());
            break;
        case 3:
            php_info_print_table_header(size, header[0].c_str(), header[1].c_str(), header[2].c_str());
            break;
        default:
            error(E_WARNING, "invalid info header size.");
            return;
        }
        for (auto row : body) {
            size = row.size();
            switch (size) {
            case 2:
                php_info_print_table_row(size, row[0].c_str(), row[1].c_str());
                break;
            case 3:
                php_info_print_table_row(size, row[0].c_str(), row[1].c_str(), row[2].c_str());
                break;
            default:
                error(E_WARNING, "invalid info row size.");
                return;
            }
        }
        php_info_print_table_end();
    }
}

Interface::Interface(const char *name) {
    this->name = name;
    INIT_CLASS_ENTRY_EX(_ce, name, strlen(name), nullptr);
    ce = nullptr;
    functions = nullptr;
}

bool Interface::activate() {
    if (activated) {
        return false;
    }
    _ce.info.internal.builtin_functions = functions;
    ce = zend_register_internal_interface(&_ce);
    if (ce == nullptr) {
        return false;
    }
    activated = true;
    return true;
}

zend_result extension_startup(int type, int module_number) {
    auto module = EG(current_module);
    Extension *extension = nullptr;
    {
        auto &state = registryState();
        std::lock_guard<std::mutex> lock(state.mutex);
        if (!state.frozen && type == MODULE_PERSISTENT && module && module->name) {
            auto it = _name_to_extension.find(module->name);
            if (it != _name_to_extension.end() && it->second && it->second->phase == Extension::Phase::Configured &&
                _module_number_to_extension.emplace(module_number, it->second).second) {
                extension = it->second;
                extension->phase = Extension::Phase::Starting;
            }
        }
    }
    if (!extension) {
        error(E_WARNING, "Cannot start PHPX module %d: unknown, duplicate, temporary or registry already frozen", module_number);
        return FAILURE;
    }

    // Publish before any user callback. Do not hold the registry lock across
    // Zend APIs or user code: onStart may reenter MINFO or start another module.
    struct StartupGuard {
        Extension *extension;
        int module_number;
        const Extension *previous;
        bool committed = false;
        ~StartupGuard() {
            starting_extension = previous;
            if (!committed) {
                extension->unregisterIniEntries(module_number);
                std::lock_guard<std::mutex> lock(registryState().mutex);
                _module_number_to_extension.erase(module_number);
                extension->phase = Extension::Phase::Configured;
            }
        }
    } guard{extension, module_number, starting_extension};
    starting_extension = extension;
    extension->module.module_number = module_number;
    extension->module.type = type;
    if (!initializeModuleFunctionCaches(module) || extension->registerIniEntries(module_number) == FAILURE) {
        return FAILURE;
    }
    try {
        if (extension->onStart) {
            extension->onStart();
        }
    } catch (zend_object *) {
        return FAILURE;
    }
    if (EG(exception)) {
        return FAILURE;
    }
    guard.committed = true;
    extension->phase = Extension::Phase::Started;
    detail::registerBuiltinCache(type);
    return SUCCESS;
}

void extension_info(zend_module_entry *module) {
    auto extension = module ? findExtension(module->module_number) : nullptr;
    if (!extension) {
        error(E_WARNING, "Cannot query unknown PHPX module %d", module ? module->module_number : -1);
        return;
    }
    extension->printInfo();
}

zend_result extension_shutdown(int type, int module_number) {
    auto extension = findExtension(module_number);
    if (!extension || extension->phase != Extension::Phase::Started) {
        error(E_WARNING, "Cannot shut down unknown or inactive PHPX module %d", module_number);
        return FAILURE;
    }
    extension->phase = Extension::Phase::Stopping;
    zend_result result = SUCCESS;
    try {
        if (extension->onShutdown) {
            extension->onShutdown();
        }
    } catch (zend_object *) {
        result = FAILURE;
    }
    extension->unregisterIniEntries(module_number);
    extension->phase = Extension::Phase::Stopped;
    detail::unregisterBuiltinCache(type);
    return EG(exception) ? FAILURE : result;
}

zend_result extension_before_request(int type, int module_number) {
    auto extension = findExtension(module_number);
    if (!extension || extension->phase != Extension::Phase::Started) {
        error(E_WARNING, "Cannot activate unknown or inactive PHPX module %d", module_number);
        return FAILURE;
    }
    request_init();
    try {
        if (extension->onBeforeRequest) {
            extension->onBeforeRequest();
        }
    } catch (zend_object *) {
        request_shutdown();
        return FAILURE;
    }
    if (EG(exception)) {
        request_shutdown();
        return FAILURE;
    }
    return SUCCESS;
}

zend_result extension_after_request(int type, int module_number) {
    auto extension = findExtension(module_number);
    if (!extension || extension->phase != Extension::Phase::Started) {
        request_shutdown();
        error(E_WARNING, "Cannot deactivate unknown or inactive PHPX module %d", module_number);
        return FAILURE;
    }
    zend_result result = SUCCESS;
    try {
        if (extension->onAfterRequest) {
            extension->onAfterRequest();
        }
    } catch (zend_object *) {
        result = FAILURE;
    }
    request_shutdown();
    return EG(exception) ? FAILURE : result;
}

Resource *getResource(const std::string &name) {
    Resource *resource = nullptr;
    {
        std::lock_guard<std::mutex> lock(registryState().mutex);
        auto iter = resource_map.find(name);
        if (iter != resource_map.end()) {
            resource = iter->second;
        }
    }
    if (!resource) {
        error(E_WARNING, "The `%s` type of resource is undefined.", name.c_str());
    }
    return resource;
}

static zend_result _check_args_num(const zend_execute_data *data, const int num_args) {
    const uint32_t min_num_args = data->func->common.required_num_args;
    const uint32_t max_num_args = data->func->common.num_args;
    const bool variadic = data->func->common.fn_flags & ZEND_ACC_VARIADIC;

    if (num_args < min_num_args || (!variadic && num_args > max_num_args)) {
        zend_wrong_parameters_count_error(min_num_args, max_num_args);
        return FAILURE;
    }

    return SUCCESS;
}

zend_function_entry *copy_function_entries(const zend_function_entry *_functions) {
    const zend_function_entry *ptr = _functions;
    size_t count = 0;
    while (ptr->fname) {
        count++;
        ptr++;
    }

    auto *functions = new zend_function_entry[count + 1]();
    int i = 0;
    ptr = _functions;
    while (ptr->fname) {
        functions[i] = *ptr;
        i++;
        ptr++;
    }
    return functions;
}

void ZEND_FASTCALL _exec_function(zend_execute_data *data, zval *return_value) {
    Function *func = nullptr;
    const auto &fn_reserved = data->func->internal_function.reserved;
    const auto fn_name = data->func->common.function_name->val;
    if (EXPECTED(fn_reserved[FUNC_RESERVE_INDEX])) {
        func = static_cast<Function *>(fn_reserved[FUNC_RESERVE_INDEX]);
    } else {
        func = findFunctionHandler(fn_name);
        if (UNEXPECTED(!func)) {
            error(E_WARNING, "[phpx::_exec_function] function '%s' not found", fn_name);
            return;
        }
        // A missing startup cache may use the registry, but request threads
        // must never publish pointers into the shared function descriptor.
    }

    Args args;
    zval *param_ptr = ZEND_CALL_ARG(EG(current_execute_data), 1);
    int arg_count = ZEND_CALL_NUM_ARGS(EG(current_execute_data));

    if (_check_args_num(data, arg_count) == FAILURE) {
        return;
    }

    while (arg_count-- > 0) {
        args.append(param_ptr);
        param_ptr++;
    }
    try {
        auto retval = func->impl(args);
        retval.moveTo(return_value);
    } catch (zend_object *) {
        // PHP exception stored in EG(exception), Zend VM will handle propagation
    }
}

void ZEND_FASTCALL _exec_method(zend_execute_data *data, zval *return_value) {
    Method *method = nullptr;
    const auto &fn_reserved = data->func->internal_function.reserved;
    const auto class_name = data->func->common.scope->name->val;
    const auto method_name = data->func->common.function_name->val;
    if (EXPECTED(fn_reserved[FUNC_RESERVE_INDEX])) {
        method = static_cast<Method *>(fn_reserved[FUNC_RESERVE_INDEX]);
    } else {
        method = findMethodHandler(class_name, method_name);
        if (UNEXPECTED(!method)) {
            error(E_WARNING, "[phpx::_exec_method] method '%s' not found", method_name);
            return;
        }
    }

    Args args;
    Object _this(&data->This);

    zval *param_ptr = ZEND_CALL_ARG(EG(current_execute_data), 1);
    int arg_count = ZEND_CALL_NUM_ARGS(EG(current_execute_data));

    if (_check_args_num(data, arg_count) == FAILURE) {
        return;
    }

    while (arg_count-- > 0) {
        args.append(param_ptr);
        param_ptr++;
    }
    try {
        auto retval = method->impl(_this, args);
        retval.moveTo(return_value);
    } catch (zend_object *) {
        // PHP exception stored in EG(exception), Zend VM will handle propagation
    }
}

}  // namespace php
