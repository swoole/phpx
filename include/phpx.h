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

#pragma once

#if defined(__APPLE__) && defined(__clang__)
// libc++abi matches pointer exceptions by RTTI identity across dylibs. Hidden
// extension symbols must not give Zend's exception carrier a private typeinfo.
struct __attribute__((type_visibility("default"))) _zend_object;
#endif

/**
 * Do not trust any header files of PHP, its internal implementation is very chaotic,
 * which must be wrapped in extern "C" {}
 */
extern "C" {
#if defined(PHP_WIN32) && defined(__clang__) && !defined(PHP_NANO)
// MSVC-built PHP does not export Clang's constant-size allocator functions.
// Disable them before php.h includes zend_alloc.h. Nano builds its own allocator.
#include "Zend/zend_portability.h"
#undef HAVE_BUILTIN_CONSTANT_P
#endif
#include "php.h"
#include "zend_ini.h"
#include "zend_enum.h"
#include "zend_interfaces.h"
#include "zend_exceptions.h"

#include <ext/standard/php_standard.h>
#include <ext/spl/spl_exceptions.h>
}

#include "phpx_types.h"
#include "phpx_compat.h"

#if PHP_VERSION_ID < 80400
#error "PHPX requires PHP 8.4 or later."
#endif

#include <string>
#include <iterator>
#include <vector>
#include <functional>
#include <map>
#include <memory>
#include <array>
#include <initializer_list>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <tuple>
#include <utility>

/**
 * All API names must be in lowercase camel case.
 */
// CMake defines phpx_EXPORTS only while building the PHPX shared library.
#if defined(PHP_WIN32) && defined(phpx_EXPORTS)
#define PHPX_API __declspec(dllexport)
#else
#define PHPX_API PHPAPI
#endif
#define PHPX_UNSAFE

#include "phpx_native_gc.h"
// All translation units sharing a StdMap must use the same storage layout.
#ifndef PHPX_USE_SWISS_MAP
#define PHPX_USE_SWISS_MAP 1
#endif
#if PHPX_USE_SWISS_MAP
#include "phpx_swiss_map.h"
#else
#include <unordered_map>
#endif
#include "phpx_exception_policy.h"
#include "phpx_cast_policy.h"

/**
 * !!! Unsafe conversion, discarding const modifier. There are many errors in the php src source code.
 * Many function parameters are read-only zvals, and the const modifier should be added.
 * However, the php code does not do this, resulting in C++ code unable to implement safe const functions.
 */
#define NO_CONST_V(_v) const_cast<zval *>(_v.unwrap_ptr())
#define NO_CONST_Z(_z) const_cast<zval *>(_z)
#define NO_CONST_UNWRAP_Z(_z) const_cast<zval *>(unwrap_zval(_z))

namespace php {

enum TrimMode {
    TRIM_LEFT = 1,
    TRIM_RIGHT = 2,
    TRIM_BOTH = 3,
};

#ifndef PHPX_NANO
enum IncludeType {
    INCLUDE = ZEND_INCLUDE,
    INCLUDE_ONCE = ZEND_INCLUDE_ONCE,
    REQUIRE = ZEND_REQUIRE,
    REQUIRE_ONCE = ZEND_REQUIRE_ONCE,
};
#endif

/**
 * Owns a persistent zend_string independently of the request memory pool.
 *
 * Use this type when a Zend string must remain valid while execution may
 * unwind through a request shutdown. It deliberately does not derive from
 * Variant because the regular zval destructor only supports request strings.
 */
class PersistentZendString final {
    struct Deleter final {
        void operator()(zend_string *value) const noexcept {
            zend_string_release(value);
        }
    };

    std::unique_ptr<zend_string, Deleter> value_;

  public:
    explicit PersistentZendString(const std::string &value)
        : value_(zend_string_init(value.data(), value.size(), true)) {}

    PersistentZendString(const PersistentZendString &) = delete;
    PersistentZendString &operator=(const PersistentZendString &) = delete;
    PersistentZendString(PersistentZendString &&) noexcept = default;
    PersistentZendString &operator=(PersistentZendString &&) noexcept = default;

    zend_string *get() const noexcept {
        return value_.get();
    }
};

enum PropertyOperation {
    PROP_ISSET = ZEND_PROPERTY_ISSET,
    PROP_EMPTY = ZEND_PROPERTY_NOT_EMPTY,
    PROP_EXISTS = ZEND_PROPERTY_EXISTS,
};

PHPX_API void error(int level, const char *format, ...);
PHPX_API void echo(const char *format, ...);
PHPX_API void echo(const String &str);
PHPX_API void echo(const Variant &val);
PHPX_API void echo(Int val);
PHPX_API void echo(Float val);
PHPX_API Variant global(const String &name);
enum class ConstantLookup {
    UnqualifiedInNamespace,
};
PHPX_API Variant constant(const String &name);
PHPX_API Variant constant(const String &name, ConstantLookup lookup);
PHPX_API Variant constant(const String &cls, const String &name);
PHPX_API Variant constant(zend_class_entry *ce, const String &name);
PHPX_API Variant classConstant(const Variant &target, const Variant &name, zend_class_entry *scope = nullptr);
PHPX_API Variant classConstant(zend_class_entry *ce, const Variant &name, zend_class_entry *scope = nullptr);
// Privileged TypePHP placeholder initialization/cleanup, not PHP assignment:
// type, visibility and final restrictions are not enforced; null may clear a
// typed placeholder. Shared persistent descriptors cannot be updated directly.
PHPX_API bool updateConstant(const String &cls, const String &name, const Variant &data);
PHPX_API bool updateConstant(zend_class_entry *ce, const String &name, const Variant &data);
PHPX_API void initGlobal(const String &name, Variant &var);
PHPX_API void unsetGlobal(const String &name);
#ifndef PHPX_NANO
PHPX_API Variant include(Variant file, IncludeType type = INCLUDE);
// Uses a private symbol table initialized from scope; explicit references in
// scope still alias their original storage, as with a PHP array value copy.
PHPX_API Variant include(Variant file, IncludeType type, const Array &scope);
PHPX_API Variant eval(const String &script, const char *filename = nullptr);
#endif
PHPX_API Variant call(const Variant &func, Args &args, zend_array *named_args = nullptr);
PHPX_API Variant call(const Variant &func, FixedArgs args, zend_array *named_args = nullptr);
PHPX_API Variant call(const Variant &func, Array &args, zend_array *named_args = nullptr);
PHPX_API Variant call(const Variant &func, const ArgList &args, zend_array *named_args = nullptr);

/**
 * Resolve and invoke a static method without materializing a
 * "Class::method" callable string. The zend_class_entry overload is intended
 * for callers that already know the class. Method handlers are deliberately
 * resolved on every call because this API serves dynamically dispatched call
 * sites and does not assume locality in external class/method inputs.
 */
PHPX_API Variant callStaticMethod(const Variant &class_or_object,
                                  const Variant &method);
PHPX_API Variant callStaticMethod(const Variant &class_or_object,
                                  const Variant &method,
                                  Args &args,
                                  zend_array *named_args = nullptr);
PHPX_API Variant callStaticMethod(const Variant &class_or_object,
                                  const Variant &method,
                                  FixedArgs args,
                                  zend_array *named_args = nullptr);
PHPX_API Variant callStaticMethod(const Variant &class_or_object,
                                  const Variant &method,
                                  Array &args,
                                  zend_array *named_args = nullptr);
PHPX_API Variant callStaticMethod(zend_class_entry *class_entry,
                                  const Variant &method);
PHPX_API Variant callStaticMethod(zend_class_entry *class_entry,
                                  const Variant &method,
                                  Args &args,
                                  zend_array *named_args = nullptr);
PHPX_API Variant callStaticMethod(zend_class_entry *class_entry,
                                  const Variant &method,
                                  FixedArgs args,
                                  zend_array *named_args = nullptr);
PHPX_API Variant callStaticMethod(zend_class_entry *class_entry,
                                  const Variant &method,
                                  Array &args,
                                  zend_array *named_args = nullptr);

/** Reusable lexical and late-bound context used while Zend resolves callables. */
class CallableScope final {
  public:
    // Borrowed for this context's stack lifetime. TypePHP methods are persistent;
    // a Closure's function remains valid while its owning Closure is alive.
    CallableScope(zend_function *caller_function, zend_class_entry *called_scope, zend_object *this_object)
        : caller_function_(caller_function), called_scope_(called_scope), this_object_(this_object) {
        if (caller_function == nullptr) {
            return;
        }

        uint32_t call_info = ZEND_CALL_TOP_FUNCTION;
        void *object_or_called_scope =
            called_scope ? static_cast<void *>(called_scope) : static_cast<void *>(lexicalScope());
        if (this_object != nullptr) {
            call_info |= ZEND_CALL_HAS_THIS;
            object_or_called_scope = this_object;
        }
        zend_vm_init_call_frame(&frame_, call_info, caller_function, 0, object_or_called_scope);
    }

    CallableScope(const CallableScope &) = delete;
    CallableScope &operator=(const CallableScope &) = delete;
    CallableScope(CallableScope &&) = delete;
    CallableScope &operator=(CallableScope &&) = delete;

    bool isValid() const noexcept {
        return caller_function_ != nullptr && lexicalScope() != nullptr;
    }

    zend_class_entry *lexicalScope() const noexcept {
        return caller_function_ ? caller_function_->common.scope : nullptr;
    }

    zend_class_entry *calledScope() const noexcept {
        return called_scope_ ? called_scope_ : lexicalScope();
    }

    zend_object *thisObject() const noexcept {
        return this_object_;
    }

    bool resolve(zval *callable, zend_object *object, zend_fcall_info_cache *cache, char **error) const {
        ZEND_ASSERT(caller_function_ != nullptr);
        ZEND_ASSERT(lexicalScope() != nullptr);
        return zend_is_callable_at_frame(callable, object, &frame_, 0, cache, error);
    }

  private:
    zend_function *caller_function_;
    zend_class_entry *called_scope_;
    zend_object *this_object_;
    mutable zend_execute_data frame_{};
};

PHPX_API Variant callScoped(const Variant &func,
                            const CallableScope &scope,
                            Args &args,
                            zend_array *named_args = nullptr);
PHPX_API Variant callScoped(const Variant &func,
                            const CallableScope &scope,
                            FixedArgs args,
                            zend_array *named_args = nullptr);
PHPX_API Variant callScoped(const Variant &func,
                            const CallableScope &scope,
                            Array &args,
                            zend_array *named_args = nullptr);
PHPX_API Variant callScoped(const Variant &func,
                            const CallableScope &scope,
                            const ArgList &args = {},
                            zend_array *named_args = nullptr);
PHPX_API Variant callScoped(const Variant &object,
                            const Variant &func,
                            const CallableScope &scope,
                            Args &args,
                            zend_array *named_args = nullptr);
PHPX_API Variant callScoped(const Variant &object,
                            const Variant &func,
                            const CallableScope &scope,
                            FixedArgs args,
                            zend_array *named_args = nullptr);
PHPX_API Variant callScoped(const Variant &object,
                            const Variant &func,
                            const CallableScope &scope,
                            Array &args,
                            zend_array *named_args = nullptr);
PHPX_API Variant callScoped(const Variant &object,
                            const Variant &func,
                            const CallableScope &scope,
                            const ArgList &args = {},
                            zend_array *named_args = nullptr);
PHPX_API Variant call(zend_function *func, zend_array *named_args = nullptr);
PHPX_API Variant call(zend_function *func, Args &_args, zend_array *named_args = nullptr);
PHPX_API Variant call(zend_function *func, FixedArgs args, zend_array *named_args = nullptr);
PHPX_API Variant call(zend_function *func, Array &args, zend_array *named_args = nullptr);
PHPX_API Variant call(zend_function *func, const ArgList &args, zend_array *named_args = nullptr);
// Known array-returning calls write directly into owned Array storage.
PHPX_API Array callArray(zend_function *func, zend_array *named_args = nullptr);
PHPX_API Array callArray(zend_function *func, Args &args, zend_array *named_args = nullptr);
PHPX_API Array callArray(zend_function *func, FixedArgs args, zend_array *named_args = nullptr);
PHPX_API Array callArray(zend_function *func, Array &args, zend_array *named_args = nullptr);
PHPX_API Array callArray(zend_function *func, const ArgList &args, zend_array *named_args = nullptr);

PHPX_API Variant call(zend_class_entry *ce, zend_function *func, zend_array *named_args = nullptr);
PHPX_API Variant call(zend_class_entry *ce, zend_function *func, Args &args, zend_array *named_args = nullptr);
PHPX_API Variant call(zend_class_entry *ce,
                      zend_function *func,
                      FixedArgs args,
                      zend_array *named_args = nullptr);
PHPX_API Variant call(zend_class_entry *ce, zend_function *func, const ArgList &args, zend_array *named_args = nullptr);
PHPX_API Variant throwException(const String &class_name, const char *message, int code = 0);
PHPX_API Variant throwException(zend_class_entry *ce, const char *message, int code = 0);
PHPX_API Variant throwException(const Object &e);
PHPX_API bool empty(const Variant &v, const OperationChain &list);
PHPX_API bool empty(const Variant &v, const OperationChain &list, Variant &result);
PHPX_API bool exists(const Variant &v, const OperationChain &list);
PHPX_API bool exists(const Variant &v, const OperationChain &list, Variant &result);
PHPX_API void unset(Variant &v, const OperationChain &list);
PHPX_API void unset(Variant &&v, const OperationChain &list);
PHPX_API Reference toReference(const Variant &v, const OperationChain &list);

PHPX_API void pushDebugFrame(const char *file, int lineno, const char *function = nullptr);
PHPX_API void popDebugFrame();
PHPX_API void traceDebugInfo(const char *file, int lineno);
PHPX_API void enableDebugInfo(bool enable = true);

void augmentException();

inline void throwErrorIfOccurred() {
    if (UNEXPECTED(EG(exception) != nullptr)) {
        augmentException();
        PHPX_THROW(EG(exception));
    }
}

inline void throwError(const char *format) {
    zend_throw_error(NULL, "%s", format);
    throwErrorIfOccurred();
}

template <typename... Args>
inline void throwError(const char *format, Args &&...args) {
    zend_throw_error(NULL, format, std::forward<Args>(args)...);
    throwErrorIfOccurred();
}

inline void throwExceptionEx(zend_class_entry *ce, int code, const char *format) {
    zend_throw_exception_ex(ce, code, "%s", format);
    throwErrorIfOccurred();
}

template <typename... Args>
inline void throwExceptionEx(zend_class_entry *ce, int code, const char *format, Args &&...args) {
    zend_throw_exception_ex(ce, code, format, std::forward<Args>(args)...);
    throwErrorIfOccurred();
}

PHPX_API Object catchException();
PHPX_API String concat(const Variant &a, const Variant &b);
PHPX_API String concat(const ArgList &args);
// Every pointer borrows a live String for the duration of this call.
PHPX_API String concatStrings(std::initializer_list<const String *> parts);
PHPX_API void exit(const Variant &status);
PHPX_API bool same(const Variant &a, const Variant &b);
PHPX_API bool equals(const Variant &a, const Variant &b);
PHPX_API Int compare(const Variant &a, const Variant &b);
PHPX_API Variant getStaticProperty(const Object &object, const String &prop);
PHPX_API Variant getStaticProperty(const String &class_name, const String &prop);
PHPX_API Variant getStaticProperty(zend_class_entry *ce, uint32_t offset);
PHPX_API Variant getStaticProperty(zend_class_entry *ce, const String &prop);
PHPX_API Reference getStaticPropertyRef(const String &class_name, const String &prop);
PHPX_API Reference getStaticPropertyRef(zend_class_entry *ce, const String &prop);
PHPX_API bool setStaticProperty(const String &class_name, const String &prop, const Variant &value);
PHPX_API bool hasStaticProperty(const String &class_name, const String &prop);
PHPX_API uint32_t getPropertyOffset(const String &class_name, const String &prop);
PHPX_API uint32_t getPropertyOffset(zend_class_entry *ce, const String &prop);

PHPX_API Int toSize(const String &str);
PHPX_API Array toArray(const Variant &v);
/**
 * Calls the class-declared keyword method named by `lower` on an object after
 * verifying the keyword contract (public, non-static, no parameters, exact
 * return type mask). Returns false when the class does not declare it.
 */
PHPX_API bool callKeywordMethod(const Variant &object,
                                const String &lower,
                                uint32_t expected_mask,
                                const char *expected,
                                Variant &result);
enum class TypedArrayValueType : uint8_t { Int, Float, Bool, String, Array, Object, Any };
PHPX_API Array toTypedArray(const Array &values,
                            bool string_keys,
                            TypedArrayValueType value_type,
                            zend_class_entry *value_class = nullptr);
PHPX_API Object toObject(const Variant &v);
// Unlike toObject(), a non-object value is a TypeError instead of being wrapped.
PHPX_API Object toExactObject(const Variant &v);
// Strict result checks for PHP functions that return false on failure: any
// value of another type (notably false) throws a TypeError.
PHPX_API String toExactString(const Variant &v);
PHPX_API Int toExactInt(const Variant &v);
PHPX_API Float toExactFloat(const Variant &v);
PHPX_API Array toExactArray(const Variant &v);
PHPX_API Object toObject(const Variant &v, const String &class_name);

Resource *getResource(const std::string &name);

void request_init();
void request_shutdown();
Variant call_impl(const zval *object, const zval *func, Args &args, zend_array *named_args = nullptr);
Variant call_impl(const zval *object, const zval *func, FixedArgs args, zend_array *named_args = nullptr);
Variant call_impl(const zval *object, const zval *func);

#ifdef ZTS
#define THREAD_LOCAL thread_local
#else
#define THREAD_LOCAL
#endif

extern PHPX_API const char *box_res_name;

PHPX_API int getBoxResourceId();

#define PHPX_MAX_DEBUG_DEPTH 64

struct DebugFrame {
    const char *file;
    int line;
    const char *function;
};

struct DebugInfo {
    bool enable;
    DebugFrame frames[PHPX_MAX_DEBUG_DEPTH];
    int depth;
};

extern DebugInfo debug_info;

static inline const zval *unwrap_zval(const zval *val) {
    switch (Z_TYPE_P(val)) {
    case IS_INDIRECT:
        return Z_INDIRECT_P(val);
    case IS_REFERENCE:
        return Z_REFVAL_P(val);
    default:
        return val;
    }
}

static inline zval *unwrap_zval(zval *val) {
    return const_cast<zval *>(unwrap_zval(const_cast<const zval *>(val)));
}

static inline zval *undef() {
    return &EG(uninitialized_zval);
}

static inline bool zval_is_string(const zval *v) {
    return Z_TYPE_P(v) == IS_STRING;
}

static inline bool zval_is_array(const zval *v) {
    return Z_TYPE_P(v) == IS_ARRAY;
}

static inline bool zval_is_object(const zval *v) {
    return Z_TYPE_P(v) == IS_OBJECT;
}

static inline bool zval_is_undef(const zval *v) {
    return Z_TYPE_P(v) == IS_UNDEF;
}

static inline bool zval_is_null(const zval *v) {
    return Z_TYPE_P(v) == IS_NULL;
}

static inline bool zval_is_ref(const zval *v) {
    return Z_TYPE_P(v) == IS_REFERENCE;
}

// Array presence keeps false/zero/empty values and rejects null/undefined.
static inline bool zval_is_set(const zval *value) {
    if (value == nullptr) { return false; }
    ZVAL_DEREF(value);
    return Z_TYPE_P(value) > IS_NULL;
}

static inline bool zval_is_indirect(const zval *v) {
    return Z_TYPE_P(v) == IS_INDIRECT;
}

static inline uint32_t zval_ref_count(const zval *v) {
    return Z_REFCOUNT_P(v);
}

static inline void zval_copy_value(zval *dst, const zval *src) {
    ZVAL_COPY_VALUE(dst, src);
}

static inline void zval_copy(zval *dst, const zval *src) {
    ZVAL_COPY(dst, src);
}

static inline void zval_try_add_ref(zval *v) {
    Z_TRY_ADDREF_P(v);
}

enum class Ctor {
    Copy,
    CopyRef,
    Indirect,
    Move,
};

static inline Ctor zval_wrap(zval *v) {
    return zval_is_ref(v) ? Ctor::CopyRef : Ctor::Indirect;
}

static inline void deref(zval *v) {
    if (UNEXPECTED(zval_is_ref(v))) {
        zend_reference *ref = Z_REF_P(v);
        if (zval_ref_count(v) == 1) {
            zval_copy_value(v, &ref->val);
            efree_size(ref, sizeof(zend_reference));
        } else {
            zval_copy(v, &ref->val);
            GC_DELREF(ref);
        }
    }
}

#ifndef Z_TYPE_EXTRA_P
#define Z_TYPE_EXTRA(zval) (zval).u1.v.u.extra
#define Z_TYPE_EXTRA_P(zval_p) Z_TYPE_EXTRA(*(zval_p))
#endif

static inline Int safeIndex(Int index, Int size) {
    if (UNEXPECTED(index < 0 || index >= size)) {
        throwError("Array index out of bounds: index " ZEND_LONG_FMT ", size " ZEND_LONG_FMT, index, size);
        return -1;
    }
    return index;
}

template <typename T, std::size_t N>
class StdArray {
  private:
    std::array<T, N> data_{};

  public:
    StdArray() = default;
    StdArray(std::initializer_list<T> init) : data_{} {
        if (UNEXPECTED(init.size() > N)) {
            throwError("Too many initializers for std array");
            std::abort();
        }
        std::copy(init.begin(), init.end(), data_.begin());
    }
    void offsetSet(Int index, const T &value) {
        data_[safeIndex(index, N)] = value;
    }
    void offsetSet(Int index, T &&value) {
        data_[safeIndex(index, N)] = std::move(value);
    }
    const T &offsetGet(Int index) const {
        return data_[safeIndex(index, N)];
    }
    T &offsetGet(Int index) {
        return data_[safeIndex(index, N)];
    }
    void offsetUnset(Int index) {
        data_[safeIndex(index, N)] = T{};
    }
    constexpr std::size_t size() const noexcept {
        return N;
    }
    T &operator[](std::size_t index) {
        return data_[index];
    }
    const T &operator[](std::size_t index) const {
        return data_[index];
    }
    T &at(Int index) {
        return offsetGet(index);
    }
    const T &at(Int index) const {
        return offsetGet(index);
    }
    void fill(const T &value) {
        data_.fill(value);
    }
    auto begin() noexcept {
        return data_.begin();
    }
    auto end() noexcept {
        return data_.end();
    }
    auto begin() const noexcept {
        return data_.begin();
    }
    auto end() const noexcept {
        return data_.end();
    }
};

class StdContainerIterationState {
  public:
    class Guard {
      private:
        std::size_t *active_iterators_;

      public:
        explicit Guard(std::size_t &active_iterators) noexcept : active_iterators_(&active_iterators) {
            ++*active_iterators_;
        }
        Guard(const Guard &) = delete;
        Guard &operator=(const Guard &) = delete;
        Guard(Guard &&other) noexcept : active_iterators_(other.active_iterators_) {
            other.active_iterators_ = nullptr;
        }
        Guard &operator=(Guard &&) = delete;
        ~Guard() {
            if (active_iterators_ != nullptr) {
                --*active_iterators_;
            }
        }
    };

  private:
    mutable std::size_t active_iterators_ = 0;

  protected:
    template <typename Storage>
    void reserveStorage(Storage &data, Int count) {
        if (UNEXPECTED(count < 0 || static_cast<uint64_t>(count) > data.max_size())) {
            throwExceptionEx(zend_ce_value_error, 0, "Invalid std container capacity");
        }
        assertStructureMutable();
        data.reserve(static_cast<std::size_t>(count));
    }

    template <typename T, typename Storage>
    void clearContents(Storage &data) {
        assertStructureMutable();
        // A Zend destructor can call back into this same container. Detach
        // its contents before releasing values that can run user code.
        if constexpr (std::is_trivially_destructible_v<T> || std::is_same_v<T, String>) {
            data.clear();
        } else {
            Storage retired;
            data.swap(retired);
        }
    }
    bool isIterating() const noexcept {
        return active_iterators_ != 0;
    }
    void assertStructureMutable() const {
        if (UNEXPECTED(isIterating())) {
            throwError("Cannot structurally modify std container during foreach");
            std::abort();
        }
    }

  public:
    StdContainerIterationState() = default;
    StdContainerIterationState(const StdContainerIterationState &) noexcept {}
    StdContainerIterationState(StdContainerIterationState &&) noexcept {}
    StdContainerIterationState &operator=(const StdContainerIterationState &) noexcept {
        return *this;
    }
    StdContainerIterationState &operator=(StdContainerIterationState &&) noexcept {
        return *this;
    }
    Guard iterationGuard() const noexcept {
        return Guard(active_iterators_);
    }
};

template <typename T>
class StdVector : public StdContainerIterationState {
  private:
    std::vector<T> data_;

  public:
    using StdContainerIterationState::assertStructureMutable;
    StdVector() = default;
    explicit StdVector(std::size_t size) : data_(size) {}
    StdVector(std::initializer_list<T> init) : data_(init) {}
    StdVector(const StdVector &other) : data_(other.data_) {}
    StdVector(StdVector &&other) {
        other.assertStructureMutable();
        data_ = std::move(other.data_);
    }
    StdVector &operator=(const StdVector &other) {
        assertStructureMutable();
        data_ = other.data_;
        return *this;
    }
    StdVector &operator=(StdVector &&other) {
        assertStructureMutable();
        other.assertStructureMutable();
        data_ = std::move(other.data_);
        return *this;
    }
    void reserve(Int count) {
        reserveStorage(data_, count);
    }
    template <typename Source>
    void appendAll(const Source &other) {
        assertStructureMutable();
        const auto count = other.size();
        if (UNEXPECTED(count > data_.max_size() - data_.size())) {
            throwExceptionEx(zend_ce_value_error, 0, "Invalid std::vector size");
        }
        if constexpr (std::is_same_v<Source, StdVector<T>>) {
            if (this == &other) {
                // Range insertion cannot use iterators from its own destination.
                data_.reserve(count * 2);
                for (std::size_t i = 0; i < count; ++i) {
                    data_.push_back(data_[i]);
                }
                return;
            }
        }
        data_.insert(data_.end(), other.begin(), other.end());
    }
    void push_back(const T &value) {
        assertStructureMutable();
        data_.push_back(value);
    }
    void push_back(T &&value) {
        assertStructureMutable();
        data_.push_back(std::move(value));
    }
    void offsetSet(Int index, const T &value) {
        data_[safeIndex(index, data_.size())] = value;
    }
    void offsetSet(Int index, T &&value) {
        data_[safeIndex(index, data_.size())] = std::move(value);
    }
    typename std::vector<T>::const_reference offsetGet(Int index) const {
        return data_[safeIndex(index, data_.size())];
    }
    typename std::vector<T>::reference offsetGet(Int index) {
        return data_[safeIndex(index, data_.size())];
    }
    void offsetUnset(Int index) {
        data_[safeIndex(index, data_.size())] = T{};
    }
    std::size_t capacity() const noexcept {
        return data_.capacity();
    }
    void insert(Int index, T value) {
        assertStructureMutable();
        if (UNEXPECTED(index < 0 || static_cast<std::size_t>(index) > data_.size())) {
            throwExceptionEx(spl_ce_OutOfBoundsException, 0, "std::vector index out of bounds: " ZEND_LONG_FMT, index);
        }
        data_.insert(data_.begin() + index, std::move(value));
    }
    void resize(Int count) {
        assertStructureMutable();
        if (UNEXPECTED(count < 0 || static_cast<uint64_t>(count) > data_.max_size())) {
            throwExceptionEx(zend_ce_value_error, 0, "Invalid std::vector size");
        }
        const auto size = static_cast<std::size_t>(count);
        if constexpr (!std::is_trivially_destructible_v<T> && !std::is_same_v<T, String>) {
            if (size < data_.size()) {
                // Publish the new size before running any reentrant Zend destructors.
                std::vector<T> retired(std::make_move_iterator(data_.begin() + size),
                                       std::make_move_iterator(data_.end()));
                data_.resize(size);
                return;
            }
        }
        data_.resize(size);
    }
    T swapRemove(Int index) {
        assertStructureMutable();
        if (UNEXPECTED(index < 0 || static_cast<std::size_t>(index) >= data_.size())) {
            throwExceptionEx(spl_ce_OutOfBoundsException, 0, "std::vector index out of bounds: " ZEND_LONG_FMT, index);
        }
        T value = std::move(data_[index]);
        if (static_cast<std::size_t>(index) != data_.size() - 1) {
            data_[index] = std::move(data_.back());
        }
        data_.pop_back();
        return value;
    }
    T pop() {
        assertStructureMutable();
        if (UNEXPECTED(data_.empty())) {
            throwExceptionEx(spl_ce_UnderflowException, 0, "Cannot pop an empty std::vector");
        }
        // Materialize T before mutation, including the vector<bool> proxy.
        T value = std::move(data_.back());
        data_.pop_back();
        return value;
    }
    T remove(Int index) {
        assertStructureMutable();
        if (UNEXPECTED(index < 0 || static_cast<std::size_t>(index) >= data_.size())) {
            throwExceptionEx(spl_ce_OutOfBoundsException, 0, "std::vector index out of bounds: " ZEND_LONG_FMT, index);
        }
        T value = std::move(data_[index]);
        data_.erase(data_.begin() + index);
        return value;
    }
    void clear() {
        clearContents<T>(data_);
    }
    void clearForRequestShutdown() noexcept {
        data_.clear();
    }
    std::size_t size() const noexcept {
        return data_.size();
    }
    typename std::vector<T>::reference operator[](Int index) {
        return offsetGet(index);
    }
    typename std::vector<T>::const_reference operator[](Int index) const {
        return offsetGet(index);
    }
    void fill(const T &value) {
        auto guard = iterationGuard();
        std::fill(data_.begin(), data_.end(), value);
    }
    auto begin() noexcept {
        return data_.begin();
    }
    auto end() noexcept {
        return data_.end();
    }
    auto begin() const noexcept {
        return data_.begin();
    }
    auto end() const noexcept {
        return data_.end();
    }
};

struct StdStringLess {
    bool operator()(const String &a, const String &b) const;
};

struct StdStringHash {
    std::size_t operator()(zend_string *key) const {
        return zend_string_hash_val(key);
    }
    std::size_t operator()(const String &key) const;
};

struct StdStringEqual {
    bool operator()(const String &a, const String &b) const;
};

template <typename K, typename T>
class StdOrderedMap : public StdContainerIterationState {
  private:
    using Compare = typename std::conditional<std::is_same<K, String>::value, StdStringLess, std::less<K>>::type;
    std::map<K, T, Compare> data_;

  public:
    using StdContainerIterationState::assertStructureMutable;
    using key_type = K;

    StdOrderedMap() = default;
    StdOrderedMap(const StdOrderedMap &other) : data_(other.data_) {}
    StdOrderedMap(StdOrderedMap &&other) {
        other.assertStructureMutable();
        data_ = std::move(other.data_);
    }
    StdOrderedMap &operator=(const StdOrderedMap &other) {
        assertStructureMutable();
        data_ = other.data_;
        return *this;
    }
    StdOrderedMap &operator=(StdOrderedMap &&other) {
        assertStructureMutable();
        other.assertStructureMutable();
        data_ = std::move(other.data_);
        return *this;
    }
    void offsetSet(const K &key, const T &value) {
        auto iterator = data_.find(key);
        if (iterator != data_.end()) {
            iterator->second = value;
            return;
        }
        assertStructureMutable();
        data_.emplace(key, value);
    }
    void offsetSet(const K &key, T &&value) {
        auto iterator = data_.find(key);
        if (iterator != data_.end()) {
            iterator->second = std::move(value);
            return;
        }
        assertStructureMutable();
        data_.emplace(key, std::move(value));
    }
    const T *findValue(const K &key) const {
        auto iterator = data_.find(key);
        return iterator == data_.end() ? nullptr : &iterator->second;
    }
    const T &offsetGet(const K &key) const {
        auto iterator = data_.find(key);
        if (UNEXPECTED(iterator == data_.end())) {
            throwError("Undefined std container key");
            std::abort();
        }
        return iterator->second;
    }
    T &offsetGet(const K &key) {
        return const_cast<T &>(static_cast<const StdOrderedMap &>(*this).offsetGet(key));
    }
    T &offsetGetForUpdate(const K &key) {
        return offsetGetForUpdate(key, T{});
    }
    T &offsetGetForUpdate(const K &key, const T &default_value) {
        auto iterator = data_.find(key);
        if (iterator != data_.end()) {
            return iterator->second;
        }
        assertStructureMutable();
        return data_.emplace(key, default_value).first->second;
    }
    template <typename Factory>
    T &offsetGetForUpdateLazy(const K &key, Factory &&factory) {
        auto iterator = data_.find(key);
        if (iterator != data_.end()) {
            return iterator->second;
        }
        assertStructureMutable();
        return data_.emplace(key, std::forward<Factory>(factory)()).first->second;
    }
    bool insert(const K &key, T value) {
        assertStructureMutable();
        return data_.try_emplace(key, std::move(value)).second;
    }
    bool remove(const K &key) {
        assertStructureMutable();
        // Unlink the node before releasing a value with a Zend destructor.
        auto retired = data_.extract(key);
        return !retired.empty();
    }
    void offsetUnset(const K &key) {
        if (!isIterating() || data_.find(key) != data_.end()) {
            remove(key);
        }
    }
    void clear() {
        clearContents<T>(data_);
    }
    void clearForRequestShutdown() noexcept {
        data_.clear();
    }
    std::size_t size() const noexcept {
        return data_.size();
    }
    T &operator[](const K &key) {
        return offsetGetForUpdate(key);
    }
    const T &operator[](const K &key) const {
        return offsetGet(key);
    }
    template <typename Visit>
    void forEachEntry(Visit &&visit) const {
        auto guard = iterationGuard();
        for (const auto &entry : data_) {
            visit(entry);
        }
    }
    auto begin() noexcept {
        return data_.begin();
    }
    auto end() noexcept {
        return data_.end();
    }
    auto begin() const noexcept {
        return data_.begin();
    }
    auto end() const noexcept {
        return data_.end();
    }
};

namespace detail {
template <typename Element, typename Container>
inline void fillStdMap(Container &out, zend_array *values, zend_class_entry *ce);

#if PHPX_USE_SWISS_MAP
template <typename K, typename T, typename Hash, typename Equal>
using MapStorage = SwissMap<K, T, Hash, Equal, std::is_same_v<T, Object> || std::is_same_v<T, Variant>>;
#else
template <typename K, typename T, typename Hash, typename Equal>
using MapStorage = std::unordered_map<K, T, Hash, Equal>;
#endif
}  // namespace detail

template <typename K, typename T>
class StdMap : public StdContainerIterationState {
  private:
    using Hash = typename std::conditional<std::is_same<K, String>::value, StdStringHash, std::hash<K>>::type;
    using Equal = typename std::conditional<std::is_same<K, String>::value, StdStringEqual, std::equal_to<K>>::type;
    detail::MapStorage<K, T, Hash, Equal> data_;

    template <typename Element, typename Container>
    friend void detail::fillStdMap(Container &, zend_array *, zend_class_entry *);

    // Existing values remain writable during foreach. Keep the extra lookup
    // off the common path and reject a new key before modifying the table.
    void checkWrite(const K &key) const {
        if (UNEXPECTED(isIterating()) && data_.find(key) == data_.end()) {
            assertStructureMutable();
        }
    }

  public:
    using StdContainerIterationState::assertStructureMutable;
    using key_type = K;

    StdMap() = default;
    StdMap(const StdMap &other) : data_(other.data_) {}
    StdMap(StdMap &&other) {
        other.assertStructureMutable();
        data_ = std::move(other.data_);
    }
    StdMap &operator=(const StdMap &other) {
        assertStructureMutable();
        data_ = other.data_;
        return *this;
    }
    StdMap &operator=(StdMap &&other) {
        assertStructureMutable();
        other.assertStructureMutable();
        data_ = std::move(other.data_);
        return *this;
    }
    void reserve(Int count) {
        reserveStorage(data_, count);
    }
    void reserveEstimate(Int count) {
        if (count <= 0 || count > (1L << 20)) {
            return;
        }
#if PHPX_USE_SWISS_MAP
        assertStructureMutable();
        data_.reserveEstimate(static_cast<std::size_t>(count));
#else
        reserve(count > 1024 ? 1024 : count);
#endif
    }
    void reserveHint(Int count) {
        if (count > 0 && count <= (1L << 20)) {
            reserve(count);
        }
    }
    void offsetSet(const K &key, const T &value) {
        checkWrite(key);
        data_.insert_or_assign(key, value);
    }
    void offsetSet(const K &key, T &&value) {
        checkWrite(key);
        data_.insert_or_assign(key, std::move(value));
    }
    void offsetSet(K &&key, T &&value) {
        checkWrite(key);
        data_.insert_or_assign(std::move(key), std::move(value));
    }
    const T *findValue(const K &key) const {
        auto it = data_.find(key);
        return it == data_.end() ? nullptr : &it->second;
    }
    const T &offsetGet(const K &key) const {
        auto *value = findValue(key);
        if (UNEXPECTED(!value)) {
            throwError("Undefined std container key");
            std::abort();
        }
        return *value;
    }
    T &offsetGet(const K &key) {
        return const_cast<T &>(static_cast<const StdMap &>(*this).offsetGet(key));
    }
    T readValue(const K &key) const {
        return offsetGet(key);
    }
    T &offsetGetForUpdate(const K &key) {
        return offsetGetForUpdate(key, T{});
    }
    T &offsetGetForUpdate(const K &key, const T &default_value) {
        checkWrite(key);
        return data_.try_emplace(key, default_value).first->second;
    }
    template <typename Factory>
    T &offsetGetForUpdateLazy(const K &key, Factory &&factory) {
        auto it = data_.find(key);
        if (it != data_.end()) {
            return it->second;
        }
        assertStructureMutable();
        K snapshot(key);
        T initial = std::forward<Factory>(factory)();
        checkWrite(snapshot);
        return data_.try_emplace(snapshot, std::move(initial)).first->second;
    }
    bool insert(const K &key, T value) {
        assertStructureMutable();
        return data_.try_emplace(key, std::move(value)).second;
    }
    bool remove(const K &key) {
        assertStructureMutable();
#if PHPX_USE_SWISS_MAP
        return data_.erase(key) != 0;
#else
        // Unlink the node before releasing a value with a Zend destructor.
        auto retired = data_.extract(key);
        return !retired.empty();
#endif
    }
    void offsetUnset(const K &key) {
        if (!isIterating() || data_.find(key) != data_.end()) {
            remove(key);
        }
    }
    void clear() {
        clearContents<T>(data_);
    }
    void clearForRequestShutdown() noexcept {
        data_.clear();
    }
    std::size_t size() const noexcept {
        return data_.size();
    }
    T &operator[](const K &key) {
        return offsetGetForUpdate(key);
    }
    const T &operator[](const K &key) const {
        return offsetGet(key);
    }
    template <typename Visit>
    void forEachEntry(Visit &&visit) const {
        auto guard = iterationGuard();
#if PHPX_USE_SWISS_MAP
        data_.forEachEntry(std::forward<Visit>(visit));
#else
        for (const auto &entry : data_) {
            visit(entry);
        }
#endif
    }
    auto begin() noexcept {
        return data_.begin();
    }
    auto end() noexcept {
        return data_.end();
    }
    auto begin() const noexcept {
        return data_.begin();
    }
    auto end() const noexcept {
        return data_.end();
    }
};

template <typename T>
struct is_std_array : std::false_type {};

template <typename T, std::size_t N>
struct is_std_array<StdArray<T, N>> : std::true_type {};

template <typename T>
struct is_std_vector : std::false_type {};

template <typename T>
struct is_std_vector<StdVector<T>> : std::true_type {};

template <typename T>
struct is_std_ordered_map : std::false_type {};

template <typename K, typename T>
struct is_std_ordered_map<StdOrderedMap<K, T>> : std::true_type {};

template <typename T>
struct is_std_map : std::false_type {};

template <typename K, typename T>
struct is_std_map<StdMap<K, T>> : std::true_type {};

template <typename T>
struct is_std_container : std::integral_constant<bool,
                                                 is_std_array<T>::value || is_std_vector<T>::value ||
                                                     is_std_ordered_map<T>::value || is_std_map<T>::value> {};

template <typename T, std::size_t N, typename U>
static inline void initializeStdContainer(StdArray<T, N> &container, const U &value) {
    if constexpr (is_std_array<T>::value) {
        for (auto &item : container) {
            initializeStdContainer(item, value);
        }
    } else {
        container.fill(value);
    }
}

template <typename T, typename U>
static inline void initializeStdContainer(StdVector<T> &container, const U &value) {
    container.fill(value);
}

template <typename T>
inline constexpr bool is_integral_non_bool_v =
    std::is_integral_v<std::decay_t<T>> && !std::is_same_v<std::decay_t<T>, bool>;

template <typename T>
inline constexpr bool is_floating_point_v = std::is_floating_point_v<std::decay_t<T>>;

template <typename T>
inline constexpr bool is_arithmetic_non_bool_v = is_integral_non_bool_v<T> || is_floating_point_v<T>;

template <typename T, typename Ret = int>
using enable_if_integral_non_bool = std::enable_if_t<is_integral_non_bool_v<T>, Ret>;

template <typename T, typename Ret = int>
using enable_if_floating_point = std::enable_if_t<is_floating_point_v<T>, Ret>;

template <typename T, typename Ret = int>
using enable_if_arithmetic_non_bool = std::enable_if_t<is_arithmetic_non_bool_v<T>, Ret>;

namespace detail {

// T& with this constraint leaves rvalue moves and derived wrappers alone.
template <typename T>
using enable_if_variant = std::enable_if_t<std::is_same_v<std::remove_const_t<T>, Variant>, int>;

// Shared by ordinary Variant assignment and iterator assignment. References
// and indirect writable views retain their specialized assignment semantics.
// target must be the raw wrapper slot (ptr()), not the resolved direct_ptr().
static zend_always_inline bool tryAssignPlainValue(zval *target, const zval *source) {
    if (UNEXPECTED(Z_TYPE_P(target) >= IS_REFERENCE)) {
        return false;
    }
    zval previous;
    ZVAL_COPY_VALUE(&previous, target);
    // Acquire the source before releasing the previous value: source can be
    // target itself or a value inside the container currently held by target.
    zval_copy(target, source);
    i_zval_ptr_dtor(&previous);
    throwErrorIfOccurred();
    return true;
}

enum class CompareRelation : uint8_t {
    Less,
    LessOrEqual,
    Greater,
    GreaterOrEqual,
};

template <CompareRelation Relation>
inline constexpr bool compare_relation_is_reverse_v =
    Relation == CompareRelation::Greater || Relation == CompareRelation::GreaterOrEqual;

template <CompareRelation Relation>
inline constexpr bool compare_relation_is_inclusive_v =
    Relation == CompareRelation::LessOrEqual || Relation == CompareRelation::GreaterOrEqual;

template <bool Inclusive, typename L, typename R>
static zend_always_inline bool compareOrdered(L left, R right) {
    if constexpr (Inclusive) {
        return left <= right;
    } else {
        return left < right;
    }
}

template <CompareRelation Relation, typename L, typename R>
static zend_always_inline bool compareRelation(L left, R right) {
    if constexpr (compare_relation_is_reverse_v<Relation>) {
        return compareOrdered<compare_relation_is_inclusive_v<Relation>>(right, left);
    } else {
        return compareOrdered<compare_relation_is_inclusive_v<Relation>>(left, right);
    }
}

// Checked PHP integer arithmetic. GCC/Clang lower these builtins to a native
// arithmetic instruction plus the overflow branch; the portable paths avoid
// signed C++ overflow and are used by MSVC.
static inline bool intAddOverflow(zend_long a, zend_long b, zend_long *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_add_overflow(a, b, result);
#else
    if (UNEXPECTED((b > 0 && a > ZEND_LONG_MAX - b) || (b < 0 && a < ZEND_LONG_MIN - b))) {
        return true;
    }
    *result = a + b;
    return false;
#endif
}

static inline bool intSubOverflow(zend_long a, zend_long b, zend_long *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_sub_overflow(a, b, result);
#else
    if (UNEXPECTED((b < 0 && a > ZEND_LONG_MAX + b) || (b > 0 && a < ZEND_LONG_MIN + b))) {
        return true;
    }
    *result = a - b;
    return false;
#endif
}

static inline bool intMulOverflow(zend_long a, zend_long b, zend_long *result) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_mul_overflow(a, b, result);
#else
    if (a == ZEND_LONG_MIN && b == -1) return true;
    if (b == ZEND_LONG_MIN && a == -1) return true;
    if (a > 0) {
        if (b > 0 && a > ZEND_LONG_MAX / b) return true;
        if (b < 0 && b < ZEND_LONG_MIN / a) return true;
    } else if (a < 0) {
        if (b > 0 && a < ZEND_LONG_MIN / b) return true;
        if (b < 0 && a < ZEND_LONG_MAX / b) return true;
    }
    *result = a * b;
    return false;
#endif
}

// The caller owns value until insertion succeeds, and must release or destroy
// that ownership afterwards. Scalar and Variant append share COW/error rules.
static zend_always_inline void appendArrayValue(zval *array, zval *value) {
    SEPARATE_ARRAY(array);
    if (UNEXPECTED(add_next_index_zval(array, value) == FAILURE)) {
#ifdef PHPX_NANO
        // Direct AOT calls have no Zend frame; zend_throw_error treats that as
        // a startup fatal error instead of producing a catchable Error.
        throwExceptionEx(zend_ce_error, 0, "Cannot add element to the array as the next element is already occupied");
#else
        throwError("Cannot add element to the array as the next element is already occupied");
#endif
    }
}

}  // namespace detail

class Variant {
  protected:
    zval val;
    void destroy() {
        zval *target = unwrap_ptr();
        zval old;
        ZVAL_COPY_VALUE(&old, target);
        if (target == &val) {
            val = {};
        } else {
            // Indirect values may point into a HashTable bucket. Preserve u2,
            // which contains the bucket collision-chain metadata.
            ZVAL_UNDEF(target);
        }
        zval_ptr_dtor(&old);
        throwErrorIfOccurred();
    }
    void addRef() {
        Z_TRY_ADDREF_P(&val);
    }
    // Raw counterpart of addRef(). It only drops a previously acquired
    // reference and does not destroy the zval; normal ownership release must
    // continue to use destroy() or the Variant destructor.
    void delRef() {
        Z_TRY_DELREF_P(&val);
    }
    void setStr(zend_string *s) {
        if (ZSTR_IS_INTERNED(s)) {
            ZVAL_INTERNED_STR(&val, s);
        } else {
            ZVAL_NEW_STR(&val, s);
        }
    }

  public:
    Variant() noexcept {
        ZVAL_NULL(&val);
    }
    Variant(std::nullptr_t) noexcept {
        ZVAL_NULL(&val);
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant(T v) noexcept {
        ZVAL_LONG(&val, static_cast<zend_long>(v));
    }
    template <typename T, enable_if_floating_point<T> = 0>
    Variant(T v) noexcept {
        ZVAL_DOUBLE(&val, static_cast<double>(v));
    }
    Variant(bool v) noexcept {
        ZVAL_BOOL(&val, v);
    }
    Variant(const char *str) {
        setStr(zend_string_init_fast(str, strlen(str)));
    }
    Variant(const char *str, size_t len) {
        setStr(zend_string_init_fast(str, len));
    }
    // Persistent literals have process lifetime, including construction before
    // Zend startup. They are immutable and do not participate in refcounting.
    Variant(const char *str, size_t len, bool persistent) {
        if (persistent) {
            auto *literal = zend_string_init(str, len, true);
            zend_string_hash_val(literal);
            // Do not use Zend's intern pool: static C++ constructors precede
            // its initialization. These private immortal strings deliberately
            // live until process exit, as the persistent constructor promises.
            GC_ADD_FLAGS(literal, IS_STR_INTERNED | IS_STR_PERMANENT);
            ZVAL_INTERNED_STR(&val, literal);
        } else {
            setStr(zend_string_init_fast(str, len));
        }
    }
    Variant(const std::string &str) {
        setStr(zend_string_init_fast(str.c_str(), str.length()));
    }
    Variant(const zval *v, Ctor method = Ctor::Copy) noexcept {
        /**
         * Many ZendAPIs return null-pointer instead of null value, and it is too laborious to carefully
         * discern whether each API will return an empty pointer. Therefore, it is necessary to detect whether the
         * incoming zval pointer is empty in the constructor, and if so, initialize it to null.
         */
        if (UNEXPECTED(v == nullptr)) {
            ZVAL_NULL(&val);
            return;
        }

        ZVAL_DEINDIRECT(v);
        switch (method) {
        case Ctor::Copy:
            ZVAL_DEREF(v);
            zval_copy(&val, v);
            break;
        case Ctor::CopyRef:
            zval_copy(&val, v);
            break;
            /**
             * The value of v must be the address of an array element, or the address of an object property
             */
        case Ctor::Indirect:
            ZVAL_INDIRECT(&val, const_cast<zval *>(v));
            break;
            /**
             * The v must be a new reference, created using `array_init()` or `object_init()`, or `zend_string_init()`,
             * after which the ownership of the zval pointer is transferred to the Variant.
             */
        case Ctor::Move:
        default:
            memcpy(&val, v, sizeof(val));
            break;
        }
    }
    Variant(zend_array *arr, Ctor method = Ctor::Copy) noexcept {
        ZVAL_ARR(&val, arr);
        if (method == Ctor::Copy) {
            addRef();
        }
    }
    Variant(zend_string *s, Ctor method = Ctor::Copy) noexcept {
        ZVAL_STR(&val, s);
        if (method == Ctor::Copy) {
            addRef();
        }
    }
    Variant(const Variant &v) noexcept : Variant(v.unwrap_ptr()) {}
    Variant(Variant &&v) noexcept {
        if (v.isIndirect()) {
            memcpy(&val, v.zv(), sizeof(zval));
            addRef();
        } else {
            memcpy(&val, v.const_ptr(), sizeof(zval));
        }
        v.val = {};
    }
    Variant(Variant *v) : Variant() {
        copyRef(v);
    }
    Variant(const Reference *ref);
    Variant(Box *v) {
        zend_resource *res = zend_register_resource(v, getBoxResourceId());
        ZVAL_RES(&val, res);
    }
    /**
     * !!! [UNSAFE]
     * This constructor is unsafe and should be used with caution.
     * The `res` Must be a new reference passed in from outside;
     * it no longer requires adding application logic and is solely used for the newResource invocation.
     */
    Variant(zend_resource *res) {
        ZVAL_RES(ptr(), res);
    }
    // Keep an exported out-of-line copy for clients built with older headers.
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((used))
#endif
    PHPX_API ~Variant() {
        if (!isIndirect() && Z_REFCOUNTED(val)) {
            zval_ptr_dtor(&val);
        }
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant &operator=(T v) {
        destroy();
        ZVAL_LONG(unwrap_ptr(), static_cast<zend_long>(v));
        return *this;
    }
    template <typename T, enable_if_floating_point<T> = 0>
    Variant &operator=(T v) {
        destroy();
        ZVAL_DOUBLE(unwrap_ptr(), static_cast<double>(v));
        return *this;
    }
    Variant &operator=(bool v) {
        destroy();
        ZVAL_BOOL(unwrap_ptr(), v);
        return *this;
    }
    Variant &operator=(const std::string &str) {
        destroy();
        ZVAL_STRINGL(unwrap_ptr(), str.c_str(), str.length());
        return *this;
    }
    Variant &operator=(const char *str) {
        destroy();
        ZVAL_STRING(unwrap_ptr(), str);
        return *this;
    }
    Variant &operator=(zend_string *v) {
        destroy();
        ZVAL_STR(unwrap_ptr(), zend_string_copy(v));
        return *this;
    }
    void copyFrom(const zval *src);
    /**
     * Calling this method will change the type of src from value type to reference type. It also refers to the same
     * block of zend_reference memory as the current Variant object. Any modifications to the value of zend_reference
     * will affect all Variant objects.
     */
    void copyRef(Variant *v);
    Variant &operator=(const zval *v);
    Variant &operator=(const Variant &v);
    Variant &operator=(Variant &&v);
    Variant &operator=(Variant *v);
    void rebindReference(const Variant &reference);
    Variant &operator=(std::nullptr_t) {
        destroy();
        ZVAL_NULL(unwrap_ptr());
        return *this;
    }
    void unset();
    zval *ptr() noexcept {
        return &val;
    }
    PHPX_UNSAFE zend_array *array() const noexcept {
        return Z_ARRVAL_P(unwrap_ptr());
    }
    PHPX_UNSAFE zend_reference *reference() const noexcept {
        return Z_REF(val);
    }
    PHPX_UNSAFE zval *refval() const noexcept {
        return Z_REFVAL(val);
    }
    PHPX_UNSAFE zend_class_entry *ce() const noexcept {
        return Z_OBJCE_P(unwrap_ptr());
    }
    PHPX_UNSAFE zend_object *object() const noexcept {
        return Z_OBJ_P(unwrap_ptr());
    }

  protected:
    zend_object *checkedObject(const char *operation) const {
        if (UNEXPECTED(!isObject())) {
            throwError("%s on %s", operation, typeStr());
            return nullptr;
        }
        return object();
    }

  public:
    PHPX_UNSAFE zval *zv() const noexcept {
        return Z_INDIRECT(val);
    }
    const zval *const_ptr() const noexcept {
        return &val;
    }
    const zval *unwrap_ptr() const noexcept {
        return unwrap_zval(&val);
    }
    const zval *direct_ptr() const noexcept {
        return isIndirect() ? zv() : &val;
    }
    zval *unwrap_ptr() noexcept {
        return unwrap_zval(&val);
    }
    zval *direct_ptr() noexcept {
        return isIndirect() ? zv() : &val;
    }
    void debug();
    void print() const;
    int getRefCount() const;
    int type() const noexcept {
        return Z_TYPE_P(unwrap_ptr());
    }
    const char *typeStr() const {
        return type() > 0 ? zend_get_type_by_const(type()) : "undef";
    }
    bool isString() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_STRING;
    }
    bool isArray() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_ARRAY;
    }
    bool isObject() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_OBJECT;
    }
    bool isInt() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_LONG;
    }
    bool isFloat() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_DOUBLE;
    }
    bool isBool() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_TRUE || Z_TYPE_P(unwrap_ptr()) == IS_FALSE;
    }
    bool isFalse() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_FALSE;
    }
    bool isTrue() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_TRUE;
    }
    bool isNull() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_NULL;
    }
    bool isUndef() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_UNDEF;
    }
    bool isResource() const {
        return Z_TYPE_P(unwrap_ptr()) == IS_RESOURCE;
    }
    bool isBox() const {
        if (UNEXPECTED(!isResource())) {
            return false;
        }
        auto res = Z_RES_P(unwrap_ptr());
        if (UNEXPECTED(res->type != getBoxResourceId())) {
            return false;
        }
        return true;
    }
    bool isReference() const {
        return Z_TYPE_P(direct_ptr()) == IS_REFERENCE;
    }
    bool isIndirect() const {
        return Z_TYPE_P(const_ptr()) == IS_INDIRECT;
    }
    bool isScalar() const {
        return isBool() || isInt() || isFloat() || isString();
    }
    bool isNumeric() const;
    bool empty() const {
        return toBool() == false;
    }
    std::string toStdString() const;
    String toString() const;
    const char *toCString() const {
        if (!isString()) {
            return "";
        }
        return Z_STRVAL_P(unwrap_ptr());
    }
    Int toInt() const {
        const zval *value = unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(value) == IS_LONG)) {
            return Z_LVAL_P(value);
        }
        const Int result = zval_get_long(const_cast<zval *>(value));
        throwErrorIfOccurred();
        return result;
    }
    double toFloat() const {
        const zval *value = unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(value) == IS_DOUBLE)) {
            return Z_DVAL_P(value);
        }
        const double result = zval_get_double(const_cast<zval *>(value));
        throwErrorIfOccurred();
        return result;
    }
    bool toBool() const {
        return zend_is_true(unwrap_ptr());
    }
    Array toArray() const;
    Object toObject() const;
    size_t length() const;
    template <class T>
    T *toResource(const char *name) {
        if (!isResource()) {
            throwError("This variant is not a resource type.");
            return nullptr;
        }
        void *_ptr = nullptr;
        Resource *_c = getResource(name);
        if (_c == nullptr) {
            return nullptr;
        }
        if ((_ptr = zend_fetch_resource(Z_RES_P(unwrap_ptr()), name, _c->type)) == nullptr) {
            throwError("The `%s` type of resource is undefined.", name);
            return nullptr;
        }
        return static_cast<T *>(_ptr);
    }
    template <class T>
    T *toBox();
    Reference toReference();
    Variant getRefValue() const;
    Variant operator*() const {
        return getRefValue();
    }

    /**
     * Transfers this value into unowned zval storage. The destination must not
     * contain a live value. Indirect values are materialized so the destination
     * never borrows an array element or object property address.
     */
    void moveTo(zval *dest);

    // Write a by-value Zend return into fresh, non-aliasing storage. Keep this
    // operation inline so a native scalar can become a direct ZVAL_* store.
    // Indirect views and reference cells are copied by value, never exported.
    void returnValueTo(zval *dest) noexcept {
        if (UNEXPECTED(isIndirect() || isReference())) {
            ZVAL_COPY_DEREF(dest, direct_ptr());
        } else {
            ZVAL_COPY_VALUE(dest, &val);
            ZVAL_UNDEF(&val);
        }
    }

    void deref() {
        php::deref(direct_ptr());
    }

    Variant offsetGet(zend_long offset) const;
    // For arrays, float keys truncate to integers without a precision-loss deprecation.
    Variant offsetGet(const Variant &key) const;
    bool offsetExists(zend_long offset) const;
    bool offsetExists(const Variant &key) const;
    void offsetSet(zend_long offset, const Variant &value);
    void offsetSet(const Variant &key, const Variant &value);
    void offsetUnset(zend_long offset);
    void offsetUnset(const Variant &key);

    Variant getProperty(const Variant &name) const;
    Variant getProperty(zend_string *prop_name) const;
    void setProperty(const Variant &name, const Variant &value) const;
    void setProperty(zend_string *prop_name, const Variant &value) const;
    void unsetProperty(const Variant &name);
    void unsetProperty(zend_string *prop_name);

    /**
     * These methods are unsafe. They only support arrays or objects, and will use the address of the zval in the
     * These array elements or object properties to return an Indirect object. When assigning a value to this object, it
     * will directly modify the values of the array elements or object properties. These methods are not safe; it is
     * essential to ensure that the zval pointer already exists and has not been unset. Please note that after
     * performing write operations on an array or object, the address of the zend_array or object property table may
     * change, and the zval address pointed to by the Indirect object may become an invalid address.
     */
    Variant item(zend_long offset, bool update = false);
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant item(T offset, bool update = false) {
        return item(static_cast<zend_long>(offset), update);
    }
    Variant item(const char *key, bool update = false);
    Variant item(const String &key, bool update = false);
    Variant item(const Variant &key, bool update = false);
    Reference itemRef(zend_long offset);
    Reference itemRef(const Variant &key);
    // Arrays append a writable bucket. Objects must expose a backed reference
    // from read_dimension(nullptr, BP_VAR_W); otherwise this throws Error.
    // Use offsetSet(null, value) for ordinary object append assignments.
    Variant newItem();
    // Resolve an intermediate [] receiver for a dimension/property write.
    // Also accepts an object returned by value; scalar/array copies still fail.
    Variant fetchAppendForWrite();
    Reference attrRef(const String &name);
    // Use the calling PHP code's visibility scope when acquiring a reference.
    Reference attrRef(const String &name, const zend_class_entry *scope);
    // Use a proven declared slot. The name and scope are for the Zend fallback.
    Reference attrRef(uintptr_t offset, const char *name, const zend_class_entry *scope);
    Variant attr(const char *name, AttrMode mode = AttrMode::Get) const;
    Variant attr(const String &name, AttrMode mode = AttrMode::Get) const;
    Variant attr(const Variant &name, AttrMode mode = AttrMode::Get) const;
    Variant attr(uintptr_t offset, AttrMode mode = AttrMode::Get) const {
        auto member_p = OBJ_PROP(checkedObject("Attempt to read property"), offset);
        return Variant{member_p, zval_wrap(member_p)};
    }
    /**
     * call object methods
     */
    Variant call(const Variant &fn) {
        if (UNEXPECTED(!isObject())) {
            throwError("call method `%s` on %s", fn.toCString(), typeStr());
            return {};
        }
        return call_impl(unwrap_ptr(), fn.unwrap_ptr());
    }
    Variant call(const Variant &fn, Args &args, zend_array *named_args = nullptr) {
        if (UNEXPECTED(!isObject())) {
            throwError("call method `%s` on %s", fn.toCString(), typeStr());
            return {};
        }
        return call_impl(unwrap_ptr(), fn.unwrap_ptr(), args, named_args);
    }
    Variant call(const Variant &fn, FixedArgs args, zend_array *named_args = nullptr);
    Variant call(const Variant &fn, Array &args, zend_array *named_args = nullptr);
    Variant call(const Variant &fn, const ArgList &args, zend_array *named_args = nullptr);
    Variant call(zend_function *fn);
    Variant call(zend_function *fn, Args &args, zend_array *named_args = nullptr);
    Variant call(zend_function *fn, FixedArgs args, zend_array *named_args = nullptr);
    Variant call(zend_function *fn, Array &args, zend_array *named_args = nullptr);
    Variant call(zend_function *fn, const ArgList &args, zend_array *named_args = nullptr);

    bool operator==(const Variant &v) const {
        return equals(v);
    }
    bool operator!=(const Variant &v) const {
        return !equals(v);
    }
    bool operator<(const Variant &v) const;
    bool operator>(const Variant &v) const;
    bool operator<=(const Variant &v) const;
    bool operator>=(const Variant &v) const;

  private:
    Reference referenceFromProperty(Variant member);

    bool comparePrimitiveFallback(Int right, detail::CompareRelation relation) const;
    bool comparePrimitiveFallback(Float right, detail::CompareRelation relation) const;

    template <detail::CompareRelation Relation, typename T>
    bool comparePrimitive(T raw) const {
        using Primitive = std::conditional_t<is_integral_non_bool_v<T>, Int, Float>;
        const Primitive right = static_cast<Primitive>(raw);
        const zval *left = unwrap_ptr();
        const uint8_t left_type = Z_TYPE_P(left);
        if constexpr (is_integral_non_bool_v<T>) {
            if (EXPECTED(left_type == IS_LONG)) {
                return detail::compareRelation<Relation>(Z_LVAL_P(left), right);
            }
            if (EXPECTED(left_type == IS_DOUBLE)) {
                return detail::compareRelation<Relation>(Z_DVAL_P(left), static_cast<double>(right));
            }
        } else {
            if (EXPECTED(left_type == IS_DOUBLE)) {
                return detail::compareRelation<Relation>(Z_DVAL_P(left), right);
            }
            if (EXPECTED(left_type == IS_LONG)) {
                return detail::compareRelation<Relation>(static_cast<double>(Z_LVAL_P(left)), right);
            }
        }
        // PHP compares null/bool with a number as two booleans, including
        // negative numbers and NaN. Undefined values still use Zend.
        if (left_type >= IS_NULL && left_type <= IS_TRUE) {
            return detail::compareRelation<Relation>(left_type == IS_TRUE, static_cast<bool>(right));
        }
        return comparePrimitiveFallback(right, Relation);
    }

    template <typename T, enable_if_arithmetic_non_bool<T> = 0>
    bool equalsPrimitive(T raw) const {
        const zval *left = unwrap_ptr();
        const uint8_t left_type = Z_TYPE_P(left);
        if constexpr (is_integral_non_bool_v<T>) {
            const Int right = static_cast<Int>(raw);
            if (EXPECTED(left_type == IS_LONG)) {
                return Z_LVAL_P(left) == right;
            }
            if (EXPECTED(left_type == IS_DOUBLE)) {
                return Z_DVAL_P(left) == static_cast<double>(right);
            }
            return equals(Variant(right));
        } else {
            const double right = static_cast<double>(raw);
            if (EXPECTED(left_type == IS_DOUBLE)) {
                return Z_DVAL_P(left) == right;
            }
            if (EXPECTED(left_type == IS_LONG)) {
                return static_cast<double>(Z_LVAL_P(left)) == right;
            }
            return equals(Variant(right));
        }
    }

  public:
    template <typename T, enable_if_arithmetic_non_bool<T> = 0>
    bool operator<(T raw) const {
        return comparePrimitive<detail::CompareRelation::Less>(raw);
    }
    template <typename T, enable_if_arithmetic_non_bool<T> = 0>
    bool operator>(T raw) const {
        return comparePrimitive<detail::CompareRelation::Greater>(raw);
    }
    template <typename T, enable_if_arithmetic_non_bool<T> = 0>
    bool operator<=(T raw) const {
        return comparePrimitive<detail::CompareRelation::LessOrEqual>(raw);
    }
    template <typename T, enable_if_arithmetic_non_bool<T> = 0>
    bool operator>=(T raw) const {
        return comparePrimitive<detail::CompareRelation::GreaterOrEqual>(raw);
    }
    template <typename T, enable_if_arithmetic_non_bool<T> = 0>
    bool operator==(T raw) const {
        return equalsPrimitive(raw);
    }
    template <typename T, enable_if_arithmetic_non_bool<T> = 0>
    bool operator!=(T raw) const {
        return !equalsPrimitive(raw);
    }

    bool equals(const Variant &v, bool strict = false) const;
    bool almostEquals(const Variant &v, double eps = 1e-9) const {
        return std::fabs(toFloat() - v.toFloat()) <= eps;
    }

    bool same(const Variant &v) const {
        return equals(v, true);
    }
    Variant serialize();
    // Objects are allowed by default. Parse failures return null, while a
    // serialized boolean false remains false. PHP callback exceptions propagate.
    Variant unserialize();
    // PHP-style allowed_classes (bool or class-name array) and max_depth options.
    Variant unserialize(const Array &options);
    bool isCallable();

    // Incrementing/Decrementing Operators
    Variant &operator++();
    Variant &operator--();
    Variant operator++(int);
    Variant operator--(int);
    // Binary operators
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant &operator+=(T raw) {
        const Int v = static_cast<Int>(raw);
        zval *target = unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(target) == IS_LONG) && EXPECTED(!hasTypedReference())) {
            const zend_long a = Z_LVAL_P(target);
            zend_long result;
            if (UNEXPECTED(detail::intAddOverflow(a, v, &result))) {
                ZVAL_DOUBLE(target, (double) a + (double) v);
            } else {
                ZVAL_LONG(target, result);
            }
            return *this;
        }
        return *this += Variant(v);
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant &operator-=(T raw) {
        const Int v = static_cast<Int>(raw);
        zval *target = unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(target) == IS_LONG) && EXPECTED(!hasTypedReference())) {
            const zend_long a = Z_LVAL_P(target);
            zend_long result;
            if (UNEXPECTED(detail::intSubOverflow(a, v, &result))) {
                ZVAL_DOUBLE(target, (double) a - (double) v);
            } else {
                ZVAL_LONG(target, result);
            }
            return *this;
        }
        return *this -= Variant(v);
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant &operator*=(T raw) {
        const Int v = static_cast<Int>(raw);
        zval *target = unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(target) == IS_LONG) && EXPECTED(!hasTypedReference())) {
            const zend_long a = Z_LVAL_P(target);
            zend_long result;
            if (UNEXPECTED(detail::intMulOverflow(a, v, &result))) {
                ZVAL_DOUBLE(target, (double) a * (double) v);
            } else {
                ZVAL_LONG(target, result);
            }
            return *this;
        }
        return *this *= Variant(v);
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant &operator/=(T raw) {
        const Int v = static_cast<Int>(raw);
        zval *target = unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(target) == IS_LONG) && EXPECTED(v != 0) && EXPECTED(!hasTypedReference())) {
            const zend_long a = Z_LVAL_P(target);
            if (UNEXPECTED(a == ZEND_LONG_MIN && v == -1)) {
                ZVAL_DOUBLE(target, (double) a / (double) v);
            } else if (a % v == 0) {
                ZVAL_LONG(target, a / v);
            } else {
                ZVAL_DOUBLE(target, (double) a / (double) v);
            }
            return *this;
        }
        // Preserve PHP's dynamic coercion and DivisionByZeroError behavior on
        // the uncommon non-integer/zero-divisor path.
        return *this /= Variant(v);
    }
    // True when this is a reference bound to typed properties, whose writes
    // must go through Zend's type check.
    bool hasTypedReference() const noexcept {
        const zval *source = direct_ptr();
        return UNEXPECTED(Z_ISREF_P(source) && ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(source)));
    }
    Variant &compoundAssign(binary_op_type op, const zval *right);
    Variant &addAssign(const Variant &v) {
        zval *target = unwrap_ptr();
        const zval *right = v.unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(target) == IS_LONG && Z_TYPE_P(right) == IS_LONG) && EXPECTED(!hasTypedReference())) {
            const zend_long a = Z_LVAL_P(target);
            const zend_long b = Z_LVAL_P(right);
            zend_long result;
            if (UNEXPECTED(detail::intAddOverflow(a, b, &result))) {
                ZVAL_DOUBLE(target, (double) a + (double) b);
            } else {
                ZVAL_LONG(target, result);
            }
            return *this;
        }
        return compoundAssign(add_function, right);
    }
    Variant &operator+=(const Variant &);
    Variant &operator-=(const Variant &);
    Variant &operator/=(const Variant &);
    Variant &operator*=(const Variant &);
    Variant &operator%=(const Variant &);
    Variant &operator<<=(const Variant &);
    Variant &operator>>=(const Variant &);
    Variant &operator&=(const Variant &);
    Variant &operator|=(const Variant &);
    Variant &operator^=(const Variant &);
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant operator+(T raw) const {
        const Int v = static_cast<Int>(raw);
        const zval *left = unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(left) == IS_LONG)) {
            const zend_long a = Z_LVAL_P(left);
            zend_long result;
            return UNEXPECTED(detail::intAddOverflow(a, v, &result)) ? Variant((double) a + (double) v)
                                                                     : Variant(result);
        }
        if (EXPECTED(Z_TYPE_P(left) == IS_DOUBLE)) {
            return Variant(Z_DVAL_P(left) + static_cast<double>(v));
        }
        return *this + Variant(v);
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant operator-(T raw) const {
        const Int v = static_cast<Int>(raw);
        const zval *left = unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(left) == IS_LONG)) {
            const zend_long a = Z_LVAL_P(left);
            zend_long result;
            return UNEXPECTED(detail::intSubOverflow(a, v, &result)) ? Variant((double) a - (double) v)
                                                                     : Variant(result);
        }
        if (EXPECTED(Z_TYPE_P(left) == IS_DOUBLE)) {
            return Variant(Z_DVAL_P(left) - static_cast<double>(v));
        }
        return *this - Variant(v);
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant operator*(T raw) const {
        const Int v = static_cast<Int>(raw);
        const zval *left = unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(left) == IS_LONG)) {
            const zend_long a = Z_LVAL_P(left);
            zend_long result;
            return UNEXPECTED(detail::intMulOverflow(a, v, &result)) ? Variant((double) a * (double) v)
                                                                     : Variant(result);
        }
        if (EXPECTED(Z_TYPE_P(left) == IS_DOUBLE)) {
            return Variant(Z_DVAL_P(left) * static_cast<double>(v));
        }
        return *this * Variant(v);
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant operator/(T raw) const {
        const Int v = static_cast<Int>(raw);
        const zval *left = unwrap_ptr();
        if (EXPECTED(Z_TYPE_P(left) == IS_LONG) && EXPECTED(v != 0)) {
            const zend_long a = Z_LVAL_P(left);
            if (UNEXPECTED(a == ZEND_LONG_MIN && v == -1)) {
                return Variant((double) a / (double) v);
            }
            return a % v == 0 ? Variant(a / v) : Variant((double) a / (double) v);
        }
        return *this / Variant(v);
    }
    Variant operator+(const Variant &) const;
    Variant operator-(const Variant &) const;
    Variant operator*(const Variant &) const;
    Variant operator/(const Variant &) const;
    Variant operator%(const Variant &) const;
    Variant operator<<(const Variant &) const;
    Variant operator>>(const Variant &) const;
    Variant operator&(const Variant &) const;
    Variant operator|(const Variant &) const;
    Variant operator^(const Variant &) const;
    // Unary operators
    Variant operator~() const;
    Variant operator-() const;
    bool operator!() const noexcept {
        return !toBool();
    }
    // Exponential expression
    Variant pow(const Variant &) const;
    // Concatenates two strings, return new string.
    String concat(const Variant &) const;
    // String: Adding a substring to the end of a string,
    // Array: Appending elements to an array,
    // Object: If there is an offsetSet method, it indicates that elements are being appended.
    // Other type: throw exception
    void append(const Variant &);

    Variant operator()() const;
    explicit operator bool() const noexcept {
        return toBool();
    }
    Variant operator()(const std::initializer_list<Variant> &args) const;
};

template <typename T>
Variant newResource(const char *name, T *v) {
    const auto _c = getResource(name);
    if (!_c) {
        throwError("%s type of resource is undefined.", name);
        return {};
    }
    zend_resource *res = zend_register_resource(static_cast<void *>(v), _c->type);
    return {res};
}

#ifndef ZEND_HASH_ELEMENT
#define ZEND_HASH_ELEMENT(ht, idx) &HT_HASH_TO_BUCKET(ht, idx)->val
#endif

class String : public Variant {
    void checkString();
    void copyFrom(Int v) {
        ZVAL_STR(unwrap_ptr(), zend_long_to_str(v));
    }
    void copyFrom(Float v) {
        ZVAL_STR(unwrap_ptr(), zend_strpprintf(0, "%.*G", (int) EG(precision), v));
    }
    void copyFrom(bool v) {
        if (v) {
            ZVAL_STR(unwrap_ptr(), zend_string_init("1", 1, false));
        } else {
            ZVAL_EMPTY_STRING(unwrap_ptr());
        }
    }

  public:
    String() {
        ZVAL_EMPTY_STRING(&val);
    }
    // An owned string can transfer its reference without the general zval
    // assignment path. References and indirect slots still write through.
    String(const String &) = default;
    String(String &&) noexcept = default;
    String &operator=(const String &other) {
        if (EXPECTED(Z_TYPE(val) == IS_STRING && Z_TYPE(other.val) == IS_STRING && !EG(exception))) {
            if (Z_STR(val) != Z_STR(other.val)) {
                // Before Zend startup a global String holds a non-refcounted
                // empty zval whose zend_empty_string pointer is still null.
                zval old = val;
                ZVAL_COPY(&val, &other.val);
                if (Z_REFCOUNTED(old)) {
                    zend_string_release(Z_STR(old));
                }
            }
        } else {
            Variant::operator=(other);
        }
        return *this;
    }
    String &operator=(String &&other) {
        if (EXPECTED(Z_TYPE(val) == IS_STRING && Z_TYPE(other.val) == IS_STRING && !EG(exception))) {
            if (this != &other) {
                zval old = val;
                ZVAL_COPY_VALUE(&val, &other.val);
                ZVAL_UNDEF(&other.val);
                if (Z_REFCOUNTED(old)) {
                    zend_string_release(Z_STR(old));
                }
            }
        } else {
            Variant::operator=(std::move(other));
        }
        return *this;
    }
    // Fixed String storage preserves its type across unset().
    void unset() {
        destroy();
        ZVAL_EMPTY_STRING(unwrap_ptr());
    }
    String(const zval *v, Ctor method = Ctor::Copy) : Variant(v, method) {
        checkString();
    }
    String(const Variant &v) : String(v.const_ptr()) {}
    template <typename T, detail::enable_if_variant<T> = 0>
    String &operator=(T &source) {
        const zval *value = source.const_ptr();
        if (EXPECTED(Z_TYPE_P(value) == IS_STRING) && detail::tryAssignPlainValue(ptr(), value)) {
            return *this;
        }
        return *this = String(source);
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    explicit String(T v) {
        copyFrom(static_cast<Int>(v));
    }
    template <typename T, enable_if_floating_point<T> = 0>
    explicit String(T v) {
        copyFrom(static_cast<Float>(v));
    }
    explicit String(bool v) {
        copyFrom(v);
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant &operator=(T v) {
        destroy();
        copyFrom(static_cast<Int>(v));
        return *this;
    }
    template <typename T, enable_if_floating_point<T> = 0>
    Variant &operator=(T v) {
        destroy();
        copyFrom(static_cast<Float>(v));
        return *this;
    }
    Variant &operator=(bool v) {
        destroy();
        copyFrom(v);
        return *this;
    }
    String(zend_string *v, Ctor method = Ctor::Copy) {
        if (method == Ctor::Copy) {
            ZVAL_STR(ptr(), zend_string_copy(v));
        } else {
            ZVAL_STR(ptr(), v);
        }
    }
    String(const std::string &v) : Variant(v) {}
    String(const char *v) : Variant(v) {}
    String(const char *str, size_t len) : Variant(str, len) {}
    String(const char *str, size_t len, bool persistent) : Variant(str, len, persistent) {}
    bool isNumeric() const {
        return is_numeric_string(data(), length(), nullptr, nullptr, false) != 0;
    }
    size_t length() const {
        return Z_STRLEN_P(unwrap_ptr());
    }
    bool empty() const {
        return length() == 0;
    }
    const char *data() const {
        return Z_STRVAL_P(unwrap_ptr());
    }
    String offsetGet(Int _offset) const;
    // Integer byte read, including PHP offset diagnostics on the cold path.
    PHPX_API Int byteAt(Int _offset) const;
    String offsetGet(const Variant &_offset) const {
        return offsetGet(_offset.toInt());
    }
    Int hashCode() const {
        return static_cast<Int>(zend_string_hash_val(str()));
    }
    Array match(const String &regx, Int flags = 0, Int start_offset = 0);
    Array matchAll(const String &regx, Int flags = 0, Int start_offset = 0);
    static Int normalizeOffset(Int _offset, size_t len) {
        if (_offset < 0) {
            // Avoid signed overflow for ZEND_LONG_MIN.
            size_t distance = static_cast<size_t>(-(_offset + 1)) + 1;
            if (UNEXPECTED(distance > len)) {
                return -1;
            }
            return static_cast<Int>(len - distance);
        } else {
            if (UNEXPECTED(static_cast<size_t>(_offset) >= len)) {
                return -1;
            }
        }
        return _offset;
    }
    Int offset(Int _offset) const {
        return normalizeOffset(_offset, length());
    }
    bool equals(const char *s, size_t slen) const {
        return length() == slen && memcmp(data(), s, slen) == 0;
    }
    bool equals(const std::string &s) const {
        return equals(s.c_str(), s.length());
    }
    bool equals(const char *s) const {
        return equals(s, strlen(s));
    }
    bool equals(const String &s, bool ci = false) const;
    bool equals(const Variant &v, bool ci = false) const {
        return Variant::equals(v, ci);
    }
    bool operator==(const String &v) const {
        return equals(v);
    }
    static String format(const char *format, ...);
    String trim(const char *what = nullptr, TrimMode mode = TRIM_BOTH) const;
    String lower() const;
    String upper() const;
    String base64Encode() const;
    String base64Decode() const;
    String escape(const int flags = ENT_QUOTES | ENT_SUBSTITUTE, const char *charset = PHP_DEFAULT_CHARSET) const;
    String unescape(const int flags = ENT_QUOTES | ENT_SUBSTITUTE, const char *charset = PHP_DEFAULT_CHARSET) const;
    zend_string *str() const {
        return Z_STR_P(unwrap_ptr());
    }
    Array split(const String &delim, zend_long limit = ZEND_LONG_MAX) const;
    String substr(Int _offset, Int _length = -1) const;
    String stripTags(const String &allow, bool allow_tag_spaces = false) const;
    String addSlashes() const;
    String stripSlashes() const;
    String basename(const String &suffix) const;
    String dirname() const;
    void print() const;
};

inline Variant Variant::attr(const char *name, AttrMode mode) const {
    return attr(String{name}, mode);
}

inline Variant Variant::attr(const Variant &name, AttrMode mode) const {
    if (EXPECTED(name.isString())) {
        // Borrow an already-string property name for this synchronous lookup.
        // The source Variant remains alive for the full attr(String) call, so
        // no zend_string refcount churn is needed on this hot path.
        String string_name(name.unwrap_ptr(), Ctor::Indirect);
        return attr(string_name, mode);
    }
    return attr(name.toString(), mode);
}

inline bool StdStringLess::operator()(const String &a, const String &b) const {
    return zend_binary_strcmp(a.data(), a.length(), b.data(), b.length()) < 0;
}

inline std::size_t StdStringHash::operator()(const String &key) const {
    return zend_string_hash_val(key.str());
}

inline bool StdStringEqual::operator()(const String &a, const String &b) const {
    return zend_string_equals(a.str(), b.str());
}

class ArrayKeyValue {
  public:
    Variant key;
    Variant value;
    ArrayKeyValue(Variant _key, Variant _value) : key(std::move(_key)), value(std::move(_value)) {}
};

/**
 * A non-owning iterator over an Array HashTable.
 *
 * Like standard C++ container iterators, it must not outlive its Array and is
 * invalidated by structural mutation. Use ForeachIterator when PHP foreach
 * mutation and reference semantics are required.
 */
class ArrayIterator {
    zend_array *array_;
    zend_ulong idx_;

  public:
    using iterator_category = std::bidirectional_iterator_tag;
    using value_type = ArrayKeyValue;
    using difference_type = std::ptrdiff_t;
    using reference = value_type;
    using pointer = void;

    ArrayIterator(zend_array *array, zend_ulong idx, bool skip_forward = true) {
        array_ = array;
        idx_ = idx;
        if (skip_forward) {
            skipUndefBucket();
        } else {
            skipUndefBucketBackwards();
        }
    }
    ArrayIterator operator++(int) {
        ArrayIterator tmp = *this;
        next();
        return tmp;
    }
    ArrayIterator &operator++() {
        next();
        return *this;
    }
    ArrayIterator operator--(int) {
        ArrayIterator tmp = *this;
        prev();
        return tmp;
    }
    ArrayIterator &operator--() {
        prev();
        return *this;
    }
    value_type operator*() const {
        return {key(), value()};
    }
    bool operator!=(const ArrayIterator &b) const {
        return b.index() != index();
    }
    bool operator==(const ArrayIterator &b) const {
        return b.index() == index();
    }
    Variant key() const;
    Variant value() const {
        return {current(), Ctor::CopyRef};
    }
    Reference valueRef();
    zend_ulong index() const {
        return idx_;
    }
    void next() {
        ++idx_;
        skipUndefBucket();
    }
    void prev() {
        if (UNEXPECTED(!array_ || idx_ >= array_->nNumUsed)) {
            return;
        }
        if (idx_ == 0) {
            idx_ = array_->nNumUsed;
            return;
        }
        --idx_;
        skipUndefBucketBackwards();
    }
    zval *current() const {
        if (UNEXPECTED(!array_ || idx_ >= array_->nNumUsed)) {
            return nullptr;
        } else {
            return ZEND_HASH_ELEMENT(array_, idx_);
        }
    }

  private:
    void skipUndefBucket();

  public:
    void skipUndefBucketBackwards();
};

class ArrayItem : public Variant {
  private:
    Array &array_;
    zend_ulong index_;
    // nullptr selects index_; otherwise this owns a string key, including "".
    zend_string *key_;

  public:
    ArrayItem(Array &_array, zend_ulong _index);
    ArrayItem(Array &_array, const String &_key);
    ArrayItem(const ArrayItem &other);
    ArrayItem(ArrayItem &&other) noexcept;
    ~ArrayItem();
    ArrayItem &operator=(const Variant &v);
};

class Array : public Variant {
    static Array allocateWithCapacity(size_t capacity);

    struct EmptyValueTag {};
    struct OwnedArrayTag {};

    explicit Array(EmptyValueTag) noexcept { ZVAL_EMPTY_ARRAY(&val); }
    Array(OwnedArrayTag, zend_array *array) noexcept { ZVAL_ARR(&val, array); }

    static void initArray(zval *array, size_t size = 0) {
        if (size == 0) {
            array_init(array);
        } else {
            array_init_size(array, (uint32_t) size);
        }
    }

    void copyFrom(const StrKeyMap &list);
    void copyFrom(const StdStrKeyMap &list);
    void copyFrom(const IntKeyMap &list);

    template <typename T, std::size_t N>
    void copyFrom(const StdArray<T, N> &arr) {
        for (std::size_t i = 0; i < N; ++i) {
            if constexpr (is_std_container<T>::value) {
                set(i, Array(arr[i]));
            } else {
                set(i, Variant(arr[i]));
            }
        }
    }

    template <typename T>
    void copyFrom(const StdVector<T> &arr) {
        for (std::size_t i = 0; i < arr.size(); ++i) {
            if constexpr (is_std_container<T>::value) {
                set(i, Array(arr[i]));
            } else {
                set(i, Variant(arr[i]));
            }
        }
    }

    template <typename K, typename T>
    void copyFrom(const StdOrderedMap<K, T> &map) {
        for (const auto &item : map) {
            if constexpr (is_std_container<T>::value) {
                set(Variant(item.first), Array(item.second));
            } else {
                set(Variant(item.first), Variant(item.second));
            }
        }
    }

    template <typename K, typename T>
    void copyFrom(const StdMap<K, T> &map) {
        for (const auto &item : map) {
            if constexpr (is_std_container<T>::value) {
                set(Variant(item.first), Array(item.second));
            } else {
                set(Variant(item.first), Variant(item.second));
            }
        }
    }

    template <typename Tuple>
    void copyFromTuple(Tuple &&values) {
        std::apply([this](auto &&...value) { (append(Variant(std::forward<decltype(value)>(value))), ...); },
                   std::forward<Tuple>(values));
    }

    void checkArray() {
        if (isNull() || isUndef()) {
            initArray(unwrap_ptr());
        } else if (!isArray()) {
            throwError("parameter 1 must be `array`, got `%s`", typeStr());
        }
    }

  public:
    // Immutable empty values separate on the first mutation, like Array::unset().
    static Array emptyValue() noexcept { return Array(EmptyValueTag{}); }
    // Takes the caller's owned non-null table without incrementing its refcount.
    static Array adoptArray(zend_array *array) noexcept { return Array(OwnedArrayTag{}, array); }

    // Capacity only: leave bucket storage lazy until the first write. Ignore
    // tiny/oversized predictions so empty or unexpectedly short loops stay cheap.
    static Array withCapacityHint(Int capacity) {
        if (capacity <= HT_MIN_SIZE || capacity > (1L << 20)) { return emptyValue(); }
        return allocateWithCapacity(static_cast<size_t>(capacity));
    }

    Array() {
        initArray(&val);
    }
    // Fixed Array storage preserves its type across unset().
    void unset() {
        destroy();
        ZVAL_EMPTY_ARRAY(unwrap_ptr());
    }
    explicit Array(size_t N) {
        initArray(&val, N);
    }
    Array(const zval *v, Ctor method = Ctor::Copy) : Variant(v, method) {
        checkArray();
    }
    Array(const Variant &v) : Array(v.const_ptr()) {}
    template <typename T, detail::enable_if_variant<T> = 0>
    Array &operator=(T &source) {
        const zval *value = source.const_ptr();
        if (EXPECTED(Z_TYPE_P(value) == IS_ARRAY) && detail::tryAssignPlainValue(ptr(), value)) {
            return *this;
        }
        return *this = Array(source);
    }
    Array(Variant &&v)
        : Variant(v.const_ptr(), Z_TYPE_P(v.ptr()) == IS_ARRAY ? Ctor::Move : Ctor::Copy) {
        // Consume only an ordinary owned array. References and indirect views
        // must still capture a dereferenced value for PHP by-value semantics.
        if (Z_TYPE_P(v.ptr()) == IS_ARRAY) { ZVAL_UNDEF(v.ptr()); }
        checkArray();
    }
    Array(const ArrayList &list);
    Array(const StrKeyMap &list);
    Array(const StdStrKeyMap &list);
    Array(const IntKeyMap &list);
    Array(Variant *v) : Variant(v) {}

    template <typename T, std::size_t N>
    Array(const StdArray<T, N> &arr) {
        initArray(&val, N);
        copyFrom(arr);
    }

    template <typename T>
    Array(const StdVector<T> &arr) {
        initArray(&val, arr.size());
        copyFrom(arr);
    }

    template <typename K, typename T>
    Array(const StdOrderedMap<K, T> &map) {
        initArray(&val, map.size());
        copyFrom(map);
    }

    template <typename K, typename T>
    Array(const StdMap<K, T> &map) {
        initArray(&val, map.size());
        copyFrom(map);
    }

    template <typename... Ts>
    Array(const std::tuple<Ts...> &values) {
        initArray(&val, sizeof...(Ts));
        copyFromTuple(values);
    }

    template <typename... Ts>
    Array(std::tuple<Ts...> &&values) {
        initArray(&val, sizeof...(Ts));
        copyFromTuple(std::move(values));
    }

    Array &operator=(const ArrayList &list);
    Array &operator=(const StrKeyMap &list);
    Array &operator=(const StdStrKeyMap &list);
    Array &operator=(const IntKeyMap &list);

    template <typename T, std::size_t N>
    Array &operator=(const StdArray<T, N> &arr) {
        Array replacement(arr);
        Variant::operator=(std::move(replacement));
        return *this;
    }

    template <typename T>
    Array &operator=(const StdVector<T> &arr) {
        Array replacement(arr);
        Variant::operator=(std::move(replacement));
        return *this;
    }

    template <typename K, typename T>
    Array &operator=(const StdOrderedMap<K, T> &map) {
        Array replacement(map);
        Variant::operator=(std::move(replacement));
        return *this;
    }

    template <typename K, typename T>
    Array &operator=(const StdMap<K, T> &map) {
        Array replacement(map);
        Variant::operator=(std::move(replacement));
        return *this;
    }

    template <typename... Ts>
    Array &operator=(const std::tuple<Ts...> &values) {
        Array replacement(values);
        Variant::operator=(std::move(replacement));
        return *this;
    }

    template <typename... Ts>
    Array &operator=(std::tuple<Ts...> &&values) {
        Array replacement(std::move(values));
        Variant::operator=(std::move(replacement));
        return *this;
    }

    void set(zend_ulong i, const Variant &v);
    template <typename T, enable_if_integral_non_bool<T> = 0>
    void set(T i, const Variant &v) {
        set(static_cast<zend_ulong>(i), v);
    }
    void set(const Variant &key, const Variant &v);
    void set(zend_string *str_key, const Variant &v);
    void set(const String &key, const Variant &v) {
        set(key.str(), v);
    }
    void set(const char *key, const Variant &v) {
        set(String(key), v);
    }
    // PHP's ordinary array writes dereference the source zval. The lower-level
    // set()/append() APIs deliberately preserve references for explicit =& use.
    void setValue(const Variant &key, const Variant &v);
    // Ordinary integer assignment updates existing references and validates
    // typed property references; set() instead replaces the bucket itself.
    void assignInteger(Int key, Int value);
    void assignInteger(const String &key, Int value);
    // Presence rejects null/undefined and optionally captures an owned value.
    bool issetValue(Int key) const;
    bool issetValue(const String &key) const;
    bool issetValue(Int key, Variant &result) const;
    bool issetValue(const String &key, Variant &result) const;
    // Exact string-key queries require the caller to rule out numeric keys.
    bool issetStringKey(zend_string *key) const {
        return zval_is_set(zend_hash_find(array(), key));
    }
    bool issetStringKey(zend_string *key, Variant &result) const;
    // Equivalent to (int)($array[$key] ?? $fallback), with a native fallback.
    Int getInteger(Int key, Int fallback) const;
    Int getInteger(const String &key, Int fallback) const;
    Int getIntegerStringKey(zend_string *key, Int fallback) const;
    template <typename T, enable_if_integral_non_bool<T> = 0>
    void appendValue(T value) {
        zval item;
        ZVAL_LONG(&item, static_cast<zend_long>(value));
        detail::appendArrayValue(unwrap_ptr(), &item);
    }
    template <typename T, enable_if_floating_point<T> = 0>
    void appendValue(T value) {
        zval item;
        ZVAL_DOUBLE(&item, static_cast<double>(value));
        detail::appendArrayValue(unwrap_ptr(), &item);
    }
    void appendValue(bool value) {
        zval item;
        ZVAL_BOOL(&item, value);
        detail::appendArrayValue(unwrap_ptr(), &item);
    }
    void appendValue(std::nullptr_t) {
        zval item;
        ZVAL_NULL(&item);
        detail::appendArrayValue(unwrap_ptr(), &item);
    }
    void appendValue(const Variant &v);
    void appendValue(Variant &&v);
    void append(const Variant &v);
    void append(Variant &&v);
    Variant get(const Variant &key) const;
    Variant get(zend_string *str_key) const {
        // PHP array access converts numeric string keys to integer keys.
        // CopyRef materializes an owned read value and enables the generated
        // assignment to transfer it without an indirect-wrapper slow path.
        return {zend_symtable_find(array(), str_key), Ctor::CopyRef};
    }
    Variant get(const String &key) const {
        return get(key.str());
    }
    Variant get(const char *key) const {
        return get(String(key));
    }
    Variant get(zend_ulong i) const {
        return {zend_hash_index_find(array(), i), Ctor::CopyRef};
    }
    template <typename T, enable_if_integral_non_bool<T> = 0>
    Variant get(T i) const {
        return get(static_cast<zend_ulong>(i));
    }
    ArrayItem operator[](zend_ulong i) {
        return {*this, i};
    }
    ArrayItem operator[](const String &key) {
        return {*this, key};
    }
    bool del(zend_ulong index);
    bool del(const Variant &key);
    void clean() {
        auto zarr = unwrap_ptr();
        SEPARATE_ARRAY(zarr);
        zend_hash_clean(Z_ARRVAL_P(zarr));
        throwErrorIfOccurred();
    }
    bool exists(zend_ulong index) const {
        return zend_hash_index_exists(array(), index);
    }
    bool exists(const String &key) const {
        return zend_symtable_exists(array(), key.str());
    }
    ArrayIterator begin() const {
        return {array(), 0};
    }
    ArrayIterator end() const {
        const auto ht = array();
        return {ht, ht->nNumUsed};
    }
    ArrayIterator rbegin() const {
        const auto ht = array();
        if (ht->nNumUsed == 0) {
            return {ht, ht->nNumUsed};
        }
        return {ht, ht->nNumUsed - 1, false};
    }
    ArrayIterator rend() const {
        const auto ht = array();
        return {ht, ht->nNumUsed};
    }
    size_t count() const {
        return zend_hash_num_elements(array());
    }
    bool empty() const {
        return count() == 0;
    }
    bool isList() const {
        return zend_array_is_list(array());
    }
    String join(const String &delim);
    void merge(const Array &source);
    /**
     * Append source elements using PHP argument-unpacking semantics for a
     * by-reference variadic parameter. The source array is separated before
     * its elements are converted to references, so ordinary COW aliases keep
     * their values while assignments in the callee write back to source.
     */
    void mergeReferences(Array &source);
    void mergeReferences(Array &&source) {
        mergeReferences(source);
    }
    void sort(bool renumber = true);
    Array slice(Int offset, Int length = -1, bool preserve_keys = false);
};

namespace detail {
template <typename T>
static inline T captureValue(const zval *value) {
    ZVAL_DEREF(value);
    if constexpr (std::is_same_v<T, Int>) {
        return Z_TYPE_P(value) == IS_LONG ? Z_LVAL_P(value) : Variant(value).toInt();
    } else if constexpr (std::is_same_v<T, Float>) {
        return Z_TYPE_P(value) == IS_DOUBLE ? Z_DVAL_P(value) : Variant(value).toFloat();
    } else if constexpr (std::is_same_v<T, bool>) {
        if (Z_TYPE_P(value) == IS_TRUE) { return true; }
        if (Z_TYPE_P(value) == IS_FALSE) { return false; }
        return Variant(value).toBool();
    } else {
        return T(value, Ctor::Copy);
    }
}
} // namespace detail

class Args {
    // Zend consumes arguments as a real contiguous zval array. Storing
    // Variant wrappers and reinterpret_casting their addresses to zval* relies
    // on non-portable object layout and makes pointer arithmetic formally UB.
    std::vector<zval> params;

    void release() noexcept {
        for (auto &param : params) {
            zval_ptr_dtor(&param);
        }
        params.clear();
    }

  public:
    Args() = default;
    explicit Args(size_t n) {
        params.reserve(n);
    }
    Args(const Args &other) : Args(other.params.size()) {
        PHPX_TRY {
            for (const auto &param : other.params) {
                append(&param);
            }
        } PHPX_CATCH_ALL {
            release();
            PHPX_RETHROW();
        }
    }
    Args(Args &&other) noexcept {
        params.swap(other.params);
    }
    Args &operator=(const Args &other) {
        if (this != &other) {
            Args copy(other);
            params.swap(copy.params);
        }
        return *this;
    }
    Args &operator=(Args &&other) noexcept {
        if (this != &other) {
            release();
            params.swap(other.params);
        }
        return *this;
    }
    ~Args() noexcept {
        release();
    }
    void clear() noexcept {
        release();
    }
    explicit Args(const ArgList &args) : Args(args.size()) {
        for (const auto &arg : args) {
            append(arg.const_ptr());
        }
    }
    explicit Args(Array &args) : Args(args.count()) {
        for (const auto &arg : args) {
            append(arg.value.const_ptr());
        }
    }
    void appendUnpacked(const Array &args) {
        for (const auto &arg : args) {
            append(arg.value.const_ptr());
        }
    }
    void append(const zval *zv) {
        ZVAL_DEINDIRECT(zv);
        params.emplace_back();
        ZVAL_COPY(&params.back(), zv);
    }
    void append(const Variant &v) {
        append(v.const_ptr());
    }
    uint32_t count() const {
        // Zend represents argument counts as uint32_t. A call with more than
        // UINT32_MAX arguments is not practically constructible, so keep the
        // append hot path branch-free and narrow only at this API boundary.
        return static_cast<uint32_t>(params.size());
    }
    bool exists(const size_t i) const {
        return i < count();
    }
    bool empty() const {
        return params.empty();
    }
    zval *ptr() {
        return params.data();
    }
    Variant get(size_t i) const;
    // A typed capture is an invocation-local owning snapshot, never a view
    // into the carrier. In particular arrays must still separate on write.
    template <typename T>
    T getValue(size_t i) const {
        if (UNEXPECTED(i >= params.size())) {
            throwError("Invalid closure capture index");
            return {};
        }
        return detail::captureValue<T>(&params[i]);
    }
    void set(size_t i, const Variant &value) {
        if (i < params.size()) {
            zval *target = &params[i];
            Variant slot(target, Z_ISREF_P(target) ? Ctor::CopyRef : Ctor::Indirect);
            slot = value;
        }
    }
    Array toArray() const;
    Variant operator[](size_t i) const {
        return get(i);
    }
};

/**
 * Fixed-size owning argument storage used by generated TypePHP calls.
 *
 * This must remain an aggregate. C++17 evaluates aggregate initializer
 * elements from left to right, while arguments to a variadic constructor do
 * not have that ordering guarantee. Generated PHP call arguments therefore
 * keep their source evaluation order without allocating php::Args.
 */
template <size_t N>
struct VarList final {
    std::array<Variant, N> values_;
};

template <typename... Values>
VarList(Values &&...) -> VarList<sizeof...(Values)>;

/**
 * Non-owning view over a TypePHP-generated VarList or std::array<Variant, N>.
 *
 * Variant is intentionally ABI-compatible with zval. TypePHP materializes
 * ordinary arguments before constructing the array, while explicit reference
 * arguments remain references. The temporary array stays alive for the full
 * call expression, so PHPX can pass its contiguous storage directly without
 * exposing zval arrays in generated code or allocating php::Args.
 */
class FixedArgs final {
    static constexpr size_t MAX_COUNT = 65'536;

    zval *params_ = nullptr;
    uint32_t count_ = 0;

  public:
    template <size_t N>
    FixedArgs(std::array<Variant, N> &args) noexcept
        : count_(static_cast<uint32_t>(N)) {
        static_assert(N <= MAX_COUNT,
                      "FixedArgs cannot contain more than 65536 arguments");
        static_assert(std::is_standard_layout_v<Variant>);
        static_assert(sizeof(Variant) == sizeof(zval));
        static_assert(alignof(Variant) == alignof(zval));
        if constexpr (N != 0) {
            static_assert(sizeof(std::array<Variant, N>) == sizeof(zval) * N);
            params_ = args.front().ptr();
        }
#if ZEND_DEBUG
        for (const auto &arg : args) {
            ZEND_ASSERT(!arg.isIndirect());
        }
#endif
    }

    template <size_t N>
    FixedArgs(std::array<Variant, N> &&args) noexcept : FixedArgs(args) {}

    template <size_t N>
    FixedArgs(VarList<N> &args) noexcept : FixedArgs(args.values_) {}

    template <size_t N>
    FixedArgs(VarList<N> &&args) noexcept : FixedArgs(args.values_) {}

    uint32_t count() const noexcept {
        return count_;
    }

    PHPX_UNSAFE zval *ptr() const noexcept {
        return params_;
    }
};

static inline Variant callStaticMethod(const Variant &class_or_object,
                                       const Variant &method,
                                       const ArgList &args,
                                       zend_array *named_args = nullptr) {
    Args call_args(args);
    return callStaticMethod(class_or_object, method, call_args, named_args);
}

static inline Variant callStaticMethod(zend_class_entry *class_entry,
                                       const Variant &method,
                                       const ArgList &args,
                                       zend_array *named_args = nullptr) {
    Args call_args(args);
    return callStaticMethod(class_entry, method, call_args, named_args);
}

PHPX_API extern zend_function *getFunction(const String &name);

namespace detail {
enum class Builtin { ArrayFilter, ArrayMerge, Hash, JsonLastErrorMsg, Count };
PHPX_API zend_function *findBuiltin(Builtin id);
PHPX_API Variant callBuiltin(Builtin id, FixedArgs args);
}  // namespace detail
PHPX_API extern zend_function *getMethod(const String &class_name, const String &name);
PHPX_API extern zend_function *getMethod(zend_class_entry *ce, const String &name);

/**
 * Resolve an internal class during module initialization.
 *
 * Internal classes and classes supplied by extension dependencies are stored
 * in CG(class_table). Do not use these APIs for PHP-script classes: those
 * belong to the request class table and may be loaded only after request
 * startup. The Safe variant raises E_CORE_ERROR when the class is missing.
 */
PHPX_API zend_class_entry *getInternalClassEntry(const String &name);
PHPX_API zend_class_entry *getInternalClassEntrySafe(const String &name);

static inline Variant call(const Variant &func) {
    return call_impl(nullptr, func.const_ptr());
}

static inline zend_class_entry *getClassEntry(const String &name) {
    return zend_lookup_class(name.str());
}

static inline zend_class_entry *getClassEntrySafe(const String &name) {
    zend_class_entry *ce = getClassEntry(name);
    if (UNEXPECTED(!ce)) {
        throwError("class '%s' is undefined", name.data());
    }
    return ce;
}

class Object : public Variant {
    void checkObject() const {
        if (!isUndef() && !isNull() && !isObject()) {
            throwError("parameter 1 must be `object`, got `%s`", typeStr());
        }
    }

  public:
    Object(const zval *v, Ctor method = Ctor::Copy) : Variant(v, method) {
        checkObject();
    }
    Object(zend_object *o, Ctor method = Ctor::Copy) {
        ZVAL_OBJ(&val, o);
        if (method == Ctor::Copy) {
            addRef();
        }
    }
    Object(const Variant &v, Ctor method = Ctor::Copy) : Object(v.unwrap_ptr(), method) {}
    Object() = default;
    Int &attrInt(uintptr_t offset) const {
        zval *value = unwrap_zval(OBJ_PROP(checkedObject("Attempt to read property"), offset));
        if (UNEXPECTED(Z_TYPE_P(value) != IS_LONG)) {
            throwExceptionEx(
                zend_ce_type_error,
                0,
                "Object::attrInt() expects an int property, %s given",
                zend_zval_type_name(value));
        }
        return Z_LVAL_P(value);
    }
    Float &attrFloat(uintptr_t offset) const {
        zval *value = unwrap_zval(OBJ_PROP(checkedObject("Attempt to read property"), offset));
        if (UNEXPECTED(Z_TYPE_P(value) != IS_DOUBLE)) {
            throwExceptionEx(
                zend_ce_type_error,
                0,
                "Object::attrFloat() expects a float property, %s given",
                zend_zval_type_name(value));
        }
        return Z_DVAL_P(value);
    }
    zend_class_entry *parent_ce() {
        return checkedObject("Cannot access parent class")->ce->parent;
    }
    Variant callParentMethod(const String &func) {
        return callParentMethod(func, {});
    }
    Variant callParentMethod(const String &func, FixedArgs args);
    Variant callParentMethod(const String &func, const ArgList &args);

    bool offsetExists(const Variant &offset, int check_empty = 0) const;
    bool offsetExists(zend_long offset, int check_empty = 0);
    Variant offsetGet(const Variant &offset, int type = BP_VAR_R);
    Variant offsetGet(zend_long offset, int type = BP_VAR_R);
    void offsetSet(const Variant &offset, const Variant &value);
    void offsetSet(zend_long offset, const Variant &value);
    void offsetUnset(const Variant &offset);
    void offsetUnset(zend_long offset);
    Variant get(const String &name) const;
    void set(const String &name, const Variant &v) const {
        setProperty(name.str(), v);
    }

    template <class T>
    T *oGet(const String &name, const char *resource_name) {
        auto prop = get(name);
        return prop.toResource<T>(resource_name);
    }

    template <class T>
    void oSet(const String &name, const char *resource_name, T *ptr) {
        set(name, newResource<T>(resource_name, ptr));
    }

    Array getProperties() const {
        auto ht = zend_std_get_properties(checkedObject("Cannot get properties"));
        if (UNEXPECTED(!ht)) {
            return Array{};
        }
        return Array(ht);
    }

    String getClassName() const {
        return checkedObject("Cannot get class name")->ce->name;
    }
    uint32_t getId() const {
        return checkedObject("Cannot get object id")->handle;
    }
    String hash() const;
    zend_long count();
    bool methodExists(const String &name) const {
        auto lcname = name.lower();
        return zend_hash_exists(&checkedObject("Cannot inspect object methods")->ce->function_table, lcname.str());
    }
    bool propertyExists(const String &name, PropertyOperation op = PROP_EXISTS) const;
    bool instanceOf(const String &name) const;
    bool instanceOf(const zend_class_entry *ce_) const {
        return instanceof_function(checkedObject("Cannot inspect object class")->ce, ce_);
    }
    Object clone() const;
};

class Reference : public Variant {
    void copyRef(const zval *zv);

    void checkRef() {
        if (zval_is_null(&val) || zval_is_undef(&val)) {
            ref_init(&val);
        } else if (!isReference()) {
            throwError("parameter 1 must be `reference`, got `%s`", typeStr());
        }
    }

    static void ref_init(zval *arg) {
        ZVAL_NEW_EMPTY_REF(arg);
        ZVAL_NULL(Z_REFVAL_P(arg));
    }

  public:
    Reference() noexcept {
        ref_init(&val);
    }
    Reference(std::nullptr_t) noexcept {
        ref_init(&val);
    }
    Reference(const Reference &v) noexcept {
        zval_copy(&val, v.const_ptr());
    }
    Reference(Reference &&v) noexcept = default;
    Reference(const zval *v, Ctor method = Ctor::CopyRef) : Variant(v, method) {
        checkRef();
    }
    Reference &operator=(const Reference &v);
    Reference &operator=(Reference &&v);
    Reference &operator=(Reference *);
    Reference &operator=(const Variant &v);
};

/**
 * Consume an owned PHP value at a proven last-use site.
 *
 * Unlike Variant's move constructor, this helper preserves PHP value
 * semantics for references and indirect zvals by routing through the safe
 * move-assignment operator. It is intentionally unavailable for Reference:
 * callers forwarding a PHP by-reference parameter must preserve its wrapper.
 */
template <typename T,
          std::enable_if_t<std::is_same_v<T, Variant> || std::is_same_v<T, String> || std::is_same_v<T, Array> ||
                               std::is_same_v<T, Object>,
                           int> = 0>
static inline T takeValue(T &source) {
    T result;
    static_cast<Variant &>(result) = std::move(static_cast<Variant &>(source));
    return result;
}

/**
 * Copy a PHP value into independent storage.
 *
 * This is the non-consuming counterpart of takeValue(). In particular, an
 * indirect array item or object property is materialized instead of keeping a
 * writable alias to its storage, and a Reference is copied by value. Keeping
 * this operation explicit avoids accidental aliasing caused by constructing a
 * wrapper directly from an indirect temporary.
 */
static inline Variant copyValue(const Variant &source) {
    // Construct an owned value directly. Ctor::Copy resolves indirect
    // slots and references, including an indirect slot holding a reference.
    return Variant(source.const_ptr());
}

template <typename T, std::enable_if_t<std::is_arithmetic_v<T> || std::is_null_pointer_v<T> ||
                                      std::is_same_v<T, zend_string *>, int> = 0>
static inline Variant copyValue(T source) {
    return Variant(source);
}

namespace detail {
// nextKey() can be followed by a conversion that reenters PHP. Only
// consume the current slot after that conversion has completed.
template <typename Cursor>
static zend_always_inline void assignCurrentValue(const Cursor &cursor, const zval *slot, Variant &target) {
    if (UNEXPECTED(!slot || Z_TYPE_P(slot) >= IS_REFERENCE) || !tryAssignPlainValue(target.ptr(), slot)) {
        target = cursor.value();
    }
}

// Both cursors pin the array. On a hole or reference, retry the same
// position using the cursor's general assignment and dereference rules.
template <typename Cursor>
static zend_always_inline bool nextPackedValue(Cursor &cursor,
                                               zend_array *table,
                                               zend_ulong &position,
                                               zend_ulong &index,
                                               zval *&value,
                                               Variant &target,
                                               Variant *key = nullptr) {
    // Releasing a string cannot invoke user code. Other refcounted
    // keys may run destructors before the value is fetched.
    const bool packed = HT_IS_PACKED(table);
    if (UNEXPECTED(Z_TYPE_P(target.ptr()) >= IS_REFERENCE ||
                   (key && Z_TYPE_P(key->ptr()) > IS_STRING))) {
        return key ? cursor.nextKeyValue(*key, target) : cursor.nextValue(target);
    }
    if (position >= table->nNumUsed) {
        value = nullptr;
        return false;
    }
    auto *slot = packed ? &table->arPacked[position] : &table->arData[position].val;
    if (UNEXPECTED(Z_TYPE_P(slot) == IS_UNDEF || Z_TYPE_P(slot) >= IS_REFERENCE)) {
        return key ? cursor.nextKeyValue(*key, target) : cursor.nextValue(target);
    }
    index = position++;
    value = slot;
    if (key) {
        auto *previous = Z_TYPE_P(key->ptr()) == IS_STRING ? Z_STR_P(key->ptr()) : nullptr;
        if (packed) {
            ZVAL_LONG(key->ptr(), static_cast<zend_long>(index));
        } else {
            const auto &bucket = table->arData[index];
            if (bucket.key) {
                ZVAL_STR_COPY(key->ptr(), bucket.key);
            } else {
                ZVAL_LONG(key->ptr(), static_cast<zend_long>(bucket.h));
            }
        }
        if (previous) {
            zend_string_release(previous);
        }
    }
    if (Z_TYPE_P(slot) <= IS_DOUBLE && Z_TYPE_P(target.ptr()) <= IS_DOUBLE && !EG(exception)) {
        ZVAL_COPY_VALUE(target.ptr(), slot);
    } else if (EXPECTED(Z_TYPE_P(slot) == IS_STRING && Z_TYPE_P(target.ptr()) == IS_STRING && !EG(exception))) {
        auto *previous = Z_STR_P(target.ptr());
        ZVAL_STR(target.ptr(), zend_string_copy(Z_STR_P(slot)));
        zend_string_release(previous);
    } else {
        tryAssignPlainValue(target.ptr(), slot);
    }
    return true;
}
}  // namespace detail

/**
 * A single-pass cursor over PHP arrays and objects.
 *
 * Traversable objects use their Zend iterator implementation. Plain objects
 * traverse their live property table with visibility evaluated in `scope`.
 * Calling next() advances the cursor; keys are resolved lazily by key().
 */
class ForeachIterator {
    enum class Mode : uint8_t {
        None,
        ArraySnapshot,
        HashTable,
        ObjectIterator,
    };

    Variant iterable_;
    Variant array_;
    Variant key_;
    zend_object_iterator *object_iterator_ = nullptr;
    HashTable *hash_table_ = nullptr;
    zend_class_entry *scope_ = nullptr;
    zval *value_ = nullptr;
    uint32_t hash_iterator_ = UINT32_MAX;
    zend_ulong position_ = 0;
    zend_ulong current_position_ = 0;
    Mode mode_ = Mode::None;
    bool started_ = false;
    bool by_ref_ = false;
    bool key_ready_ = false;
    bool plain_object_ = false;
    bool declared_property_ = false;

    bool nextArraySnapshot();
    bool nextHashTable();
    bool nextObject();
    bool isPropertyVisible(const Bucket *bucket, const zval *value) const;
    void assignCurrentKey(Variant &target) const;

    void initObject();

    struct OwnedArrayTag {};
    struct OwnedObjectTag {};
    ForeachIterator(OwnedArrayTag, Variant &&array) : array_(std::move(array)), mode_(Mode::ArraySnapshot) {}
    ForeachIterator(OwnedObjectTag, Variant &&object, zend_class_entry *scope)
        : iterable_(std::move(object)), scope_(scope) {
        initObject();
    }

  public:
    explicit ForeachIterator(const Variant &iterable, bool by_ref = false, zend_class_entry *scope = nullptr);
    ~ForeachIterator();

    ForeachIterator(const ForeachIterator &) = delete;
    ForeachIterator &operator=(const ForeachIterator &) = delete;
    ForeachIterator(ForeachIterator &&) = delete;
    ForeachIterator &operator=(ForeachIterator &&) = delete;

    // A mixed local can hold a reference. Pin its current value, even
    // if an iterator callback later rebinds the source.
    static ForeachIterator byValue(Variant iterable, zend_class_entry *scope = nullptr) {
        // Only owned values can be moved. References and indirect views
        // still need the general constructor to acquire the current value.
        if (EXPECTED(Z_TYPE_P(iterable.const_ptr()) == IS_ARRAY)) {
            return ForeachIterator(OwnedArrayTag{}, std::move(iterable));
        }
        if (Z_TYPE_P(iterable.const_ptr()) == IS_OBJECT) {
            return ForeachIterator(OwnedObjectTag{}, std::move(iterable), scope);
        }
        return ForeachIterator(iterable, false, scope);
    }

    bool next();
    bool nextValue(Variant &value);
    bool nextPackedValue(Variant &target) {
        if (UNEXPECTED(mode_ != Mode::ArraySnapshot)) {
            return nextValue(target);
        }
        key_ready_ = false;
        return detail::nextPackedValue(*this, Z_ARRVAL_P(array_.ptr()), position_, current_position_, value_, target);
    }
    // Allow a typed key write to finish before dereferencing the current value.
    bool nextKey(Variant &key);
    void assignCurrentValue(Variant &target) const {
        detail::assignCurrentValue(*this, value_, target);
    }
    bool nextKeyValue(Variant &key, Variant &value);
    Variant key();
    Variant value() const;
    Reference valueRef();
    void assignValueRef(Variant &target);
    bool nextValueRef(Variant &target) {
        return nextReference(nullptr, target);
    }

    bool nextKeyValueRef(Variant &keyTarget, Variant &valueTarget) {
        return nextReference(&keyTarget, valueTarget);
    }

  private:
    bool nextReference(Variant *keyTarget, Variant &valueTarget) {
        // Only release keys that cannot invoke user code before binding.
        // Consult Zend's live position and array layout on every iteration.
        if (by_ref_ && mode_ == Mode::HashTable && !plain_object_ && (!keyTarget || Z_TYPE_P(keyTarget->ptr()) <= IS_STRING) &&
            hash_iterator_ != UINT32_MAX && EG(ht_iterators)[hash_iterator_].ht == hash_table_ && !EG(exception)) {
            auto &pos = EG(ht_iterators)[hash_iterator_].pos;
            while (pos < hash_table_->nNumUsed) {
                auto *bucket = HT_IS_PACKED(hash_table_) ? nullptr : &hash_table_->arData[pos];
                auto *slot = bucket ? &bucket->val : &hash_table_->arPacked[pos];
                if (UNEXPECTED(Z_ISUNDEF_P(slot))) {
                    ++pos;
                    continue;
                }
                key_ready_ = false;
                current_position_ = pos++;
                value_ = slot;
                if (keyTarget) {
                    auto *key = keyTarget->ptr();
                    i_zval_ptr_dtor(key);
                    if (bucket && bucket->key) {
                        ZVAL_STR_COPY(key, bucket->key);
                    } else {
                        ZVAL_LONG(key, bucket ? static_cast<zend_long>(bucket->h) : current_position_);
                    }
                }
                bindCurrentReference(valueTarget);
                return true;
            }
            value_ = nullptr;
            return false;
        }
        if (!next()) {
            return false;
        }
        if (keyTarget) {
            *keyTarget = key();
        }
        bindCurrentReference(valueTarget);
        return true;
    }

    void bindCurrentReference(Variant &target) {
        // Only a real array slot can be wrapped directly. Dropping the
        // previous binding must not invoke a destructor or a property hook.
        auto *previous = target.ptr();
        const bool safeRelease = Z_TYPE_P(previous) <= IS_DOUBLE ||
            (Z_ISREF_P(previous) && (GC_REFCOUNT(Z_REF_P(previous)) > 1 || Z_TYPE_P(Z_REFVAL_P(previous)) <= IS_DOUBLE));
        if (by_ref_ && mode_ == Mode::HashTable && !plain_object_ && !EG(exception) && safeRelease &&
            Z_TYPE_P(value_) <= IS_REFERENCE && !Z_ISUNDEF_P(value_)) {
            ZVAL_MAKE_REF(value_);
            zval old;
            ZVAL_COPY_VALUE(&old, previous);
            ZVAL_COPY(previous, value_);
            i_zval_ptr_dtor(&old);
        } else {
            assignValueRef(target);
        }
    }
};

/** By-value array snapshot with the general iterator reserved for runtime type changes. */
class ArraySnapshotIterator {
    Variant array_;
    std::unique_ptr<ForeachIterator> fallback_;
    zend_ulong position_ = 0;
    zend_ulong current_position_ = 0;
    zval *value_ = nullptr;

    // A probe may consume a pinned slot without a temporary. It must not
    // call PHP or keep the bucket beyond this call.
    template <int Type, typename Probe>
    bool tryConsume(Probe probe) {
        if (UNEXPECTED(fallback_ || EG(exception))) {
            return false;
        }
        auto *table = Z_ARRVAL_P(array_.ptr());
        if (position_ >= table->nNumUsed) {
            return false;
        }
        auto *slot = HT_IS_PACKED(table) ? &table->arPacked[position_] : &table->arData[position_].val;
        if (Z_TYPE_P(slot) != Type || !probe(slot)) {
            return false;
        }
        current_position_ = position_++;
        value_ = slot;
        return true;
    }

  public:
    explicit ArraySnapshotIterator(const Variant &iterable, zend_class_entry *scope = nullptr);
    ~ArraySnapshotIterator();
    ArraySnapshotIterator(const ArraySnapshotIterator &) = delete;
    ArraySnapshotIterator &operator=(const ArraySnapshotIterator &) = delete;
    bool next();
    template <typename Probe>
    bool tryConsumeArray(Probe probe) {
        return tryConsume<IS_ARRAY>(probe);
    }
    // Only an exact class can skip conversion. Leave the cursor untouched
    // if either prior binding could trigger user code during replacement.
    bool tryBindObject(Object &target, const Variant &previous, zend_class_entry *expected) {
        auto *out = target.ptr();
        if (Z_TYPE_P(previous.const_ptr()) > IS_NULL ||
            (Z_TYPE_P(out) > IS_NULL && (Z_TYPE_P(out) != IS_OBJECT || GC_REFCOUNT(Z_OBJ_P(out)) < 2))) {
            return false;
        }
        return tryConsume<IS_OBJECT>([&](const zval *slot) {
            return Z_OBJCE_P(slot) == expected && detail::tryAssignPlainValue(out, slot);
        });
    }
    bool nextValue(Variant &value);
    bool nextPackedValue(Variant &target) {
        if (UNEXPECTED(fallback_ != nullptr)) {
            return nextValue(target);
        }
        return detail::nextPackedValue(*this, Z_ARRVAL_P(array_.ptr()), position_, current_position_, value_, target);
    }
    // Consume a pure integer reduction up to the first operation that
    // might invoke PHP or promote to double. No intermediate key/value
    // writes are observable while both targets are unaliased scalars.
    void accumulatePackedIntegers(Int &sum, Variant &target, Variant *key = nullptr) {
        if (fallback_ || EG(exception) || Z_TYPE_P(target.ptr()) > IS_DOUBLE ||
            (key && (key == &target || Z_TYPE_P(key->ptr()) > IS_DOUBLE))) {
            return;
        }
        const auto *table = Z_ARRVAL_P(array_.ptr());
        if (!HT_IS_PACKED(table)) {
            return;
        }
        const auto start = position_;
        while (position_ < table->nNumUsed) {
            const auto *slot = &table->arPacked[position_];
            Int next;
            if (Z_TYPE_P(slot) != IS_LONG || detail::intAddOverflow(sum, Z_LVAL_P(slot), &next)) {
                break;
            }
            sum = next;
            ++position_;
        }
        if (position_ != start) {
            current_position_ = position_ - 1;
            value_ = &table->arPacked[current_position_];
            if (key) {
                ZVAL_LONG(key->ptr(), static_cast<zend_long>(current_position_));
            }
            ZVAL_LONG(target.ptr(), Z_LVAL_P(value_));
        }
    }
    bool nextPackedKeyValue(Variant &key, Variant &target) {
        if (UNEXPECTED(fallback_ != nullptr)) {
            return nextKeyValue(key, target);
        }
        return detail::nextPackedValue(*this, Z_ARRVAL_P(array_.ptr()), position_, current_position_, value_, target, &key);
    }
    bool nextKey(Variant &key);
    void assignCurrentValue(Variant &target) const {
        detail::assignCurrentValue(*this, value_, target);
    }
    bool nextKeyValue(Variant &key, Variant &value);
    Variant key();
    Variant value() const;
};

class Box {
  public:
    Box() = default;
    void destroy() const {
        delete this;
    }
    uint32_t getTypeInfo() {
        return type_info;
    }
    uint32_t getExtraInfo() {
        return extra_info;
    }

  protected:
    // Keep metadata as one 8-byte block. extra_info is an ABI/layout reserve
    // for future Box metadata even when a concrete Box only uses type_info.
    uint32_t type_info = 0;
    uint32_t extra_info = 0;
    virtual ~Box() = default;
};

template <class T>
T *Variant::toBox() {
    static_assert(std::is_base_of_v<Box, T>, "T must derive from php::Box");
    if (UNEXPECTED(!isResource())) {
        throwError("This variant is not a resource type.");
        return nullptr;
    }
    auto res = Z_RES_P(unwrap_ptr());
    if (UNEXPECTED(res->type != getBoxResourceId())) {
        throwError("This resource is not type of `%s`.", box_res_name);
        return nullptr;
    }
    auto *typed_box = PHPX_POLYMORPHIC_CAST(T *, static_cast<Box *>(res->ptr));
    if (UNEXPECTED(typed_box == nullptr)) {
        throwError("This box resource has an unexpected concrete type.");
        return nullptr;
    }
    return typed_box;
}

template <typename ContainerType>
class StdContainerBox : public Box {
  public:
    ContainerType container;

    StdContainerBox() = default;
    explicit StdContainerBox(uint32_t type_id) : container{} {
        type_info = type_id;
    }
    template <typename... Args>
    StdContainerBox(uint32_t type_id, Args &&...args) : container(std::forward<Args>(args)...) {
        type_info = type_id;
    }
};

static inline Reference newReference() {
    return Reference{};
}

static inline Reference newReference(const Variant &v) {
    Reference ref;
    zval_copy(ref.refval(), v.const_ptr());
    return ref;
}

static inline Reference getEmptyArrayRef() {
    Reference ref;
    array_init(ref.refval());
    return ref;
}

template <typename T, std::size_t N>
static inline Array toArray(const StdArray<T, N> &arr) {
    Array result(arr);
    return result;
}

template <typename T>
static inline Array toArray(const StdVector<T> &arr) {
    Array result(arr);
    return result;
}

template <typename K, typename T>
static inline Array toArray(const StdOrderedMap<K, T> &map) {
    Array result(map);
    return result;
}

template <typename K, typename T>
static inline Array toArray(const StdMap<K, T> &map) {
    Array result(map);
    return result;
}

static inline Object toObject(const Variant &v, zend_class_entry *ce) {
    if (UNEXPECTED(!v.isObject())) {
        throwExceptionEx(zend_ce_type_error, 0, "The parameter `object` must be `object`, got `%s`", v.typeStr());
        return {};
    }
    if (UNEXPECTED(!instanceof_function(v.ce(), ce))) {
        throwExceptionEx(zend_ce_type_error,
                         0,
                         "The parameter `object` must be instance of class `%s`, object of `%s` given",
                         ZSTR_VAL(ce->name),
                         ZSTR_VAL(v.ce()->name));
        return {};
    }
    return Object{v.unwrap_ptr()};
}

extern PHPX_API Variant null;
extern PHPX_API Object null_object;
// Read-only shared wrapper for Zend's interned empty string, bound by request_init().
extern PHPX_API const String &empty_string;
extern PHPX_API Int zero;
extern PHPX_API Variant true_;
extern PHPX_API Variant false_;

struct ClosureParameter {
    const char *name;
    bool by_ref;
    bool variadic;
    bool required;
    uint32_t type_mask = 0; // Zero means undeclared, distinct from MAY_BE_ANY.
    const char *class_name = nullptr;
};

struct ClosureParameterType {
    uint32_t type_mask;
    bool by_ref;
    const char *class_name = nullptr; // Static signature literal, qualified without a leading backslash.
};

class ClosureSignature {
    uint64_t type_id_;
    uint32_t result_mask_;
    const char *result_class_;
    std::vector<ClosureParameterType> parameters_;

  public:
    PHPX_API ClosureSignature(uint32_t result_mask,
                              std::initializer_list<ClosureParameterType> parameters,
                              const char *result_class = nullptr);
    PHPX_API bool accepts(const zval *value) const;
    PHPX_API Object check(const Variant &value) const;

  private:
    bool matches(const zend_function *function) const;
};

enum class ClosureStrictTypes : uint8_t {
    Disabled,
    Enabled,
};

extern Object newClosure(const ClosureFn &fn,
                         const ArgList &uses = {},
                         const Object &_this = {},
                         zend_class_entry *scope = nullptr,
                         std::initializer_list<const char *> parameter_names = {});
extern Object newClosureWithParameters(const ClosureFn &fn,
                                       const ArgList &uses,
                                       const Object &_this,
                                       zend_class_entry *scope,
                                       std::initializer_list<ClosureParameter> parameters);
extern Object newClosureWithParameters(const ClosureFn &fn,
                                       const ArgList &uses,
                                       const Object &_this,
                                       zend_class_entry *scope,
                                       std::initializer_list<ClosureParameter> parameters,
                                       ClosureStrictTypes strict_types,
                                       uint32_t result_mask = 0);
// A compiled signature has static lifetime. Its immutable Zend arg_info and
// names are shared across instances and requests; captures remain per object.
class CompiledClosureSignature {
    zif_handler handler_;
    std::vector<zend_arg_info> parameters_;
    uint32_t required_count_ = 0;
    uint32_t flags_ = 0;
    bool context_required_;

    friend PHPX_API Object newCompiledClosure(const CompiledClosureSignature &, const ArgList &, const Object &, zend_class_entry *);

  public:
    PHPX_API CompiledClosureSignature(zif_handler handler,
                                      std::initializer_list<ClosureParameter> parameters,
                                      ClosureStrictTypes strict_types = ClosureStrictTypes::Disabled,
                                      bool context_required = true,
                                      uint32_t result_mask = 0,
                                      const char *result_class = nullptr);
    CompiledClosureSignature(const CompiledClosureSignature &) = delete;
    CompiledClosureSignature &operator=(const CompiledClosureSignature &) = delete;
};

// Capture values owned by the carrier, in its trailing contiguous storage.
// Accessors return owning snapshots; this buffer never outlives the carrier.
class CompiledClosureCaptures {
    zval *values_ = nullptr;
    size_t count_ = 0;

    friend struct CompiledClosureContext;
    PHPX_API CompiledClosureCaptures(const ArgList &uses, zval *storage);

  public:
    PHPX_API ~CompiledClosureCaptures() noexcept;
    CompiledClosureCaptures(const CompiledClosureCaptures &) = delete;
    CompiledClosureCaptures &operator=(const CompiledClosureCaptures &) = delete;
    uint32_t count() const noexcept { return static_cast<uint32_t>(count_); }
    zval *ptr() noexcept { return values_; }
    PHPX_API Variant get(size_t index) const;
    template <typename T>
    T getValue(size_t index) const {
        if (UNEXPECTED(index >= count_)) {
            throwError("Invalid closure capture index");
            return {};
        }
        return detail::captureValue<T>(&values_[index]);
    }
};

struct CompiledClosureContext {
    Object this_;
    CompiledClosureCaptures vars_;

  protected:
    CompiledClosureContext(const Object &object, const ArgList &uses, zval *storage)
        : this_(object), vars_(uses, storage) {}
};

extern PHPX_API Object newCompiledClosure(const CompiledClosureSignature &signature,
                                         const ArgList &uses = {},
                                         const Object &object = {},
                                         zend_class_entry *scope = nullptr);
// Include the capture layout in the symbol ABI. Older binaries used Args
// here and must not resolve this entry with a different capture representation.
struct CompiledClosureCaptureLayout {};
// Reject rebound carriers and a carrier from a different compiled entry.
extern PHPX_API CompiledClosureContext &getCompiledClosureContext(zend_execute_data *execute_data,
                                                                const CompiledClosureSignature &signature,
                                                                CompiledClosureCaptureLayout = {});

// A global closure with no captures or bound object needs no carrier at all.
// Its handler still rejects a foreign bound object or changed lexical scope.
static inline void checkUnboundCompiledClosure(zend_execute_data *execute_data) {
    if (UNEXPECTED(Z_TYPE(execute_data->This) == IS_OBJECT ||
                   execute_data->func->common.scope != nullptr)) {
        throwError("Closure::call(), Closure::bind(), and Closure::bindTo() are not supported");
    }
}


extern PHPX_API Variant prepareScopedCallback(const Variant &callable, const CallableScope &scope);
extern PHPX_API Object makeScopedCallable(const Variant &callable, const CallableScope &scope);
extern PHPX_API Variant normalizeCallableClass(const Variant &callable, const CallableScope &scope);
extern PHPX_API void normalizeCallableClass(Args &args, size_t index, const CallableScope &scope);

extern Object newObject(zend_class_entry *ce);
extern Object newObject(zend_class_entry *ce, Args &args, zend_array *named_args = nullptr);
extern Object newObject(zend_class_entry *ce, FixedArgs args, zend_array *named_args = nullptr);
extern Object newObject(zend_class_entry *ce, const ArgList &args, zend_array *named_args = nullptr);
extern Object newObject(zend_class_entry *ce, Array &args, zend_array *named_args = nullptr);

static inline Object newObject(const String &name) {
    return newObject(getClassEntrySafe(name));
}

static inline Object newObject(const String &name, const ArgList &args, zend_array *named_args = nullptr) {
    return newObject(getClassEntrySafe(name), args, named_args);
}

static inline Object newObject(const String &name, Args &args, zend_array *named_args = nullptr) {
    return newObject(getClassEntrySafe(name), args, named_args);
}

static inline Object newObject(const String &name, FixedArgs args, zend_array *named_args = nullptr) {
    return newObject(getClassEntrySafe(name), args, named_args);
}

static inline Object newObject(const String &name, Array &args, zend_array *named_args = nullptr) {
    return newObject(getClassEntrySafe(name), args, named_args);
}

static inline Object newObject(const Variant &name, Args &args, zend_array *named_args = nullptr) {
    return newObject(name.toString(), args, named_args);
}

static inline Object newObject(const Variant &name, FixedArgs args, zend_array *named_args = nullptr) {
    return newObject(name.toString(), args, named_args);
}

static inline Object getEnumCase(zend_class_entry *ce, const String &name) {
    if (UNEXPECTED(ce == nullptr)) {
        throwError("Cannot fetch enum case from null class entry");
        return {};
    }
    if (UNEXPECTED(!(ce->ce_flags & ZEND_ACC_ENUM))) {
        throwError("Class %s is not an enum", ZSTR_VAL(ce->name));
        return {};
    }
    auto *constant = static_cast<zend_class_constant *>(zend_hash_find_ptr(CE_CONSTANTS_TABLE(ce), name.str()));
    if (UNEXPECTED(constant == nullptr)) {
        throwError("Undefined constant %s::%s", ZSTR_VAL(ce->name), name.data());
        return {};
    }
    if (UNEXPECTED(!(ZEND_CLASS_CONST_FLAGS(constant) & ZEND_CLASS_CONST_IS_CASE))) {
        throwError("Constant %s::%s is not an enum case", ZSTR_VAL(ce->name), name.data());
        return {};
    }
    // Unlike zend_enum_get_case(), this path propagates lazy evaluation
    // failures rather than asserting that case initialization cannot fail.
    auto *value = zend_get_class_constant_ex(ce->name, name.str(), ce, ZEND_FETCH_CLASS_EXCEPTION);
    throwErrorIfOccurred();
    if (UNEXPECTED(value == nullptr || Z_TYPE_P(value) != IS_OBJECT || Z_OBJCE_P(value) != ce)) {
        throwError("Invalid enum case %s::%s", ZSTR_VAL(ce->name), name.data());
        return {};
    }
    return {Z_OBJ_P(value)};
}

static inline String getEnumCaseName(Object &obj) {
    if (UNEXPECTED(!obj.isObject() || !(obj.ce()->ce_flags & ZEND_ACC_ENUM))) {
        throwError("Expected an enum case object");
        return {};
    }
    return {zend_enum_fetch_case_name(obj.object()), Ctor::Indirect};
}
}  // namespace php
