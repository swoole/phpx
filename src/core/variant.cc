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

#include "phpx.h"
#include "phpx_fake_scope_guard.h"
#include "phpx_value_assignment.h"

BEGIN_EXTERN_C()
#include "zend_execute.h"
#include "zend_smart_str.h"
END_EXTERN_C()

#include <cmath>

namespace php {
Variant null = {};
Object null_object;
Int zero = 0L;
Variant true_ = true;
Variant false_ = false;

Variant::Variant(const Reference *ref) {
    val = *ref->const_ptr();
    addRef();
}

static void assignTypedReference(zend_reference *reference, const zval *source) {
    // Direct TypePHP calls in Nano can run without a Zend execute frame.
    // In that case use TypePHP's strict types policy.
    const bool strict = !EG(current_execute_data) || ZEND_ARG_USES_STRICT_TYPES();
    zval value;
    zval_copy(&value, source);
    zend_try_assign_typed_ref_ex(reference, &value, strict);
    // A successful replacement can still leave a throwing old destructor.
    throwErrorIfOccurred();
}

static bool initializeArrayForWrite(Variant &value, bool direct_assignment = false) {
    zval *source = value.direct_ptr();
    zval *container = unwrap_zval(source);
    const auto type = Z_TYPE_P(container);
    if (UNEXPECTED(type > IS_FALSE)) {
        throwError("Cannot use a scalar value as an array");
        return false;
    }
    if (Z_ISREF_P(source) && ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(source)) &&
        UNEXPECTED(!zend_verify_ref_array_assignable(Z_REF_P(source)))) {
        throwErrorIfOccurred();
        return false;
    }

    array_init(container);
    // Zend's writable dimension fetch promotes an existing reference without
    // reporting false-to-array. Direct dimension assignment still reports it.
    if (UNEXPECTED(type == IS_FALSE) && (direct_assignment || !Z_ISREF_P(source))) {
        // Zend converts before reporting the deprecation. Keep the array alive
        // across the callback, which may throw or replace the original value.
        Variant converted(container);
        zend_false_to_array_deprecated();
        if (!value.isArray() || value.array() != converted.array()) {
            throwErrorIfOccurred();
            return false;
        }
    }
    return true;
}

void Variant::copyFrom(const zval *src) {
    if (detail::tryAssignPlainValue(ptr(), src)) {
        return;
    }
    if (UNEXPECTED(isByteOfStr())) {
        if (!zval_is_string(src) || Z_STRLEN_P(src) != 1) {
            throwError("Can only be assigned a single-byte string to a string offset");
        } else {
            setByteOfStr(Z_STRVAL_P(src)[0]);
        }
    } else {
        if (UNEXPECTED(isReference() && ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(ptr())))) {
            assignTypedReference(Z_REF_P(ptr()), src);
            return;
        }
        auto zv = unwrap_ptr();
        zval tmp = *zv;
        zval_copy(zv, src);
        if (Z_REFCOUNTED(tmp)) {
            zval_ptr_dtor(&tmp);
        }
        throwErrorIfOccurred();
    }
}

void Variant::copyRef(Variant *v) {
    zval *source = v->direct_ptr();
    zval replacement;
    if (v->isReference()) {
        zval_copy(&replacement, source);
    } else {
        ZVAL_NEW_REF(&replacement, source);
        zval_copy_value(source, &replacement);
        zval_try_add_ref(source);
    }

    // Reference assignment rebinds the destination slot. It must release the
    // old reference wrapper itself rather than destroy only its dereferenced
    // value. ZVAL_COPY_VALUE preserves HashTable bucket metadata when target
    // is an indirect array element and also makes self-rebinding safe.
    zval *target = direct_ptr();
    zval old;
    ZVAL_COPY_VALUE(&old, target);
    ZVAL_COPY_VALUE(target, &replacement);
    zval_ptr_dtor(&old);
    throwErrorIfOccurred();
}

Variant &Variant::operator=(const zval *v) {
    copyFrom(unwrap_zval(v));
    return *this;
}

Variant &Variant::operator=(const Variant &v) {
    if (&v != this) {
        copyFrom(v.unwrap_ptr());
    }
    return *this;
}

Variant &Variant::operator=(Variant &&v) {
    if (&v == this) {
        return *this;
    }

    // PHP assignment must update indirect values and references rather than
    // rebind their wrappers. These cases deliberately retain copy semantics,
    // including typed-reference validation performed by copyFrom().
    if (isIndirect() || isReference() || v.isIndirect() || v.isReference()) {
        copyFrom(v.unwrap_ptr());
        return *this;
    }

    // Both wrappers own ordinary zvals, so ownership can be transferred
    // without changing PHP reference semantics or touching refcounts.
    zval old = val;
    zval_copy_value(&val, &v.val);
    ZVAL_UNDEF(&v.val);
    if (Z_REFCOUNTED(old)) {
        zval_ptr_dtor(&old);
    }
    throwErrorIfOccurred();
    return *this;
}

Variant &Variant::operator=(Variant *v) {
    copyRef(v);
    return *this;
}

void Variant::moveTo(zval *dest) {
    if (dest == &val) {
        return;
    }

    if (isIndirect()) {
        zval *source = direct_ptr();
        if (dest != source) {
            zval_copy(dest, source);
        }
        ZVAL_UNDEF(&val);
        return;
    }

    zval_copy_value(dest, &val);
    ZVAL_UNDEF(&val);
}

void Variant::rebindReference(const Variant &reference) {
    if (UNEXPECTED(!reference.isReference())) {
        throwError("Expected a reference, got %s", reference.typeStr());
        return;
    }
    if (UNEXPECTED(isIndirect())) {
        throwError("Cannot rebind an indirect value");
        return;
    }

    zval old = val;
    zval_copy(&val, reference.const_ptr());
    zval_ptr_dtor(&old);
    throwErrorIfOccurred();
}

std::string Variant::toStdString() const {
    zend_string *str = zval_get_string(NO_CONST_Z(unwrap_ptr()));
    if (UNEXPECTED(EG(exception) != nullptr)) {
        zend_string_release(str);
        throwErrorIfOccurred();
        return {};
    }
    auto retval = std::string(ZSTR_VAL(str), ZSTR_LEN(str));
    zend_string_release(str);
    return retval;
}

String Variant::toString() const {
    zend_string *str = zval_get_string(NO_CONST_Z(unwrap_ptr()));
    if (UNEXPECTED(EG(exception) != nullptr)) {
        zend_string_release(str);
        throwErrorIfOccurred();
        return {};
    }
    return String(str, Ctor::Move);
}

Reference Variant::toReference() {
    if (isReference()) {
        return Reference{direct_ptr(), Ctor::CopyRef};
    } else {
        Variant tmp{this};
        return Reference{tmp.const_ptr()};
    }
}

Array Variant::toArray() const {
    return Array(unwrap_ptr());
}

Object Variant::toObject() const {
    return Object(unwrap_ptr());
}

size_t Variant::length() const {
    auto zv = unwrap_ptr();
    if (zval_is_string(zv)) {
        return Z_STRLEN_P(zv);
    } else if (zval_is_array(zv)) {
        return zend_hash_num_elements(Z_ARRVAL_P(zv));
    } else if (zval_is_object(zv)) {
        Object tmp(zv, Ctor::Indirect);
        return tmp.count();
    } else {
        return 0;
    }
}

void Variant::unset() {
    const bool indirect = isIndirect();
    zval *target = indirect ? Z_INDIRECT(val) : &val;
    zval old;
    ZVAL_COPY_VALUE(&old, target);
    if (indirect) {
        // HashTable buckets store their collision-chain link in zval.u2.
        ZVAL_UNDEF(target);
    }
    val = {};
    if (Z_REFCOUNTED(old)) {
        zval_ptr_dtor(&old);
    }
    throwErrorIfOccurred();
}

bool Variant::isNumeric() const {
    auto zv = unwrap_ptr();
    switch (Z_TYPE_P(zv)) {
    case IS_LONG:
    case IS_DOUBLE:
        return true;
    case IS_STRING:
        return is_numeric_string(Z_STRVAL_P(zv), Z_STRLEN_P(zv), nullptr, nullptr, false);
    default:
        return false;
    }
}

#if ZEND_DEBUG
void Variant::debug() {
    printf("zval=%p, type=%d, refcount=%d, is_ref=%d\n", const_ptr(), type(), getRefCount(), isReference());
    const zval *_val;
    if (isReference()) {
        _val = Z_REFVAL_P(const_ptr());
        printf("ref=%p, rc=%d\n", Z_REF_P(const_ptr()), Z_REFCOUNT_P(const_ptr()));
    } else {
        _val = const_ptr();
    }
    if (Z_TYPE_P(_val) == IS_NULL) {
        printf("value=null\n");
    } else if (Z_TYPE_P(_val) == IS_UNDEF) {
        printf("value=undefined\n");
    } else if (Z_TYPE_P(_val) == IS_FALSE) {
        printf("value=false\n");
    } else if (Z_TYPE_P(_val) == IS_TRUE) {
        printf("value=true\n");
    } else if (Z_TYPE_P(_val) == IS_LONG) {
        printf("value=" ZEND_LONG_FMT "\n", Z_LVAL_P(_val));
    } else if (Z_TYPE_P(_val) == IS_DOUBLE) {
        printf("value=%f\n", Z_DVAL_P(_val));
    } else if (Z_TYPE_P(_val) == IS_STRING) {
        printf("value=\"%.*s\"\n", (int) Z_STRLEN_P(_val), Z_STRVAL_P(_val));
    } else if (Z_TYPE_P(_val) == IS_ARRAY) {
        printf("array[rc=%d]=%p, count=%u\n",
               Z_REFCOUNT_P(_val),
               Z_ARRVAL_P(_val),
               zend_hash_num_elements(Z_ARRVAL_P(_val)));
    } else if (Z_TYPE_P(_val) == IS_OBJECT) {
        printf("object[rc=%d]=%p, class=%s\n", Z_REFCOUNT_P(_val), Z_OBJ_P(_val), ZSTR_VAL(Z_OBJCE_P(_val)->name));
    } else if (Z_TYPE_P(_val) == IS_RESOURCE) {
        printf("resource=%p, type=%d\n", Z_RES_P(_val), Z_RES_P(_val)->type);
    }
}
#else
void Variant::debug() {
    php_debug_zval_dump(unwrap_ptr(), 10);
}
#endif

void Variant::print() const {
    php_var_dump((zval *) unwrap_ptr(), 10);
}

int Variant::getRefCount() const {
    auto zv = const_ptr();
    ZVAL_DEINDIRECT(zv);
    if (Z_REFCOUNTED_P(zv)) {
        return Z_REFCOUNT_P(zv);
    }
    return 0;
}

Variant Variant::getRefValue() const {
    if (!isReference()) {
        return *this;
    }
    zval zv;
    zval_copy_value(&zv, Z_REFVAL_P(const_ptr()));
    return {&zv};
}

Variant Variant::offsetGet(zend_long offset) const {
    auto zvar = unwrap_ptr();

    if (zval_is_array(zvar)) {
        return zend_hash_index_find(Z_ARRVAL_P(zvar), offset);
    } else if (zval_is_string(zvar)) {
        String tmp(zvar, Ctor::Indirect);
        return tmp.offsetGet(offset);
    } else if (zval_is_object(zvar)) {
        Object tmp(zvar);
        return tmp.offsetGet(offset);
    } else {
        return Variant{};
    }
}

Variant Variant::offsetGet(const Variant &key) const {
    if (key.isInt()) {
        return offsetGet(key.toInt());
    }

    auto zvar = unwrap_ptr();
    if (zval_is_string(zvar)) {
        String tmp(zvar, Ctor::Indirect);
        return tmp.offsetGet(key.toInt());
    } else if (zval_is_array(zvar)) {
        if (UNEXPECTED(key.isBool() || key.isFloat() || key.isResource())) {
            const auto offset = key.toInt();
            throwErrorIfOccurred();
            return offsetGet(offset);
        }
        Array tmp(zvar);
        return tmp.get(key);
    } else if (zval_is_object(zvar)) {
        Object tmp(zvar);
        return tmp.offsetGet(key);
    } else {
        return Variant{};
    }
}

bool Variant::offsetExists(zend_long offset) const {
    auto zvar = unwrap_ptr();

    if (zval_is_array(zvar)) {
        return zend_hash_index_exists(Z_ARRVAL_P(zvar), offset);
    } else if (zval_is_string(zvar)) {
        String tmp(zvar, Ctor::Indirect);
        return tmp.offset(offset) != -1;
    } else if (zval_is_object(zvar)) {
        Object tmp(zvar);
        return tmp.offsetExists(offset);
    } else {
        return false;
    }
}

bool Variant::offsetExists(const Variant &key) const {
    if (key.isInt()) {
        return offsetExists(key.toInt());
    }

    auto zvar = unwrap_ptr();
    if (zval_is_string(zvar)) {
        if (!UNEXPECTED(key.isBool()) && !key.isNumeric()) {
            return false;
        }
        String tmp(zvar, Ctor::Indirect);
        return tmp.offset(key.toInt()) != -1;
    } else if (zval_is_array(zvar)) {
        // Normalize bool/float/resource keys only for native arrays.
        if (UNEXPECTED(key.isArray() || key.isObject())) {
            throwExceptionEx(zend_ce_type_error, 0, "Illegal offset type");
        }
        if (UNEXPECTED(key.isBool() || key.isFloat() || key.isResource())) {
            return offsetExists(key.toInt());
        }
        if (EXPECTED(key.isString())) {
            return zend_symtable_exists(Z_ARRVAL_P(zvar), Z_STR_P(key.unwrap_ptr()));
        }
        auto skey = key.toString();
        return zend_symtable_exists(Z_ARRVAL_P(zvar), skey.str());
    } else if (zval_is_object(zvar)) {
        Object tmp(zvar);
        return tmp.offsetExists(key);
    } else {
        return false;
    }
}

void Variant::offsetSet(zend_long offset, const Variant &value) {
    auto zvar = unwrap_ptr();

    if (Z_TYPE_P(zvar) <= IS_FALSE) {
        if (!initializeArrayForWrite(*this, true)) {
            return;
        }
        zvar = unwrap_ptr();
    }

    if (zval_is_array(zvar)) {
        Array tmp(zvar, Ctor::Indirect);
        tmp.set(offset, value);
    } else if (zval_is_object(zvar)) {
        Object tmp(zvar);
        tmp.offsetSet(offset, NO_CONST_V(value));
    } else if (zval_is_string(zvar)) {
        String tmp(zvar, Ctor::Indirect);
        tmp.offsetSet(offset, value);
    } else {
        throwError("Cannot use a scalar value as an array");
    }
    throwErrorIfOccurred();
}

void Variant::offsetSet(const Variant &key, const Variant &value) {
    auto zvar = unwrap_ptr();

    if (Z_TYPE_P(zvar) <= IS_FALSE) {
        if (!initializeArrayForWrite(*this, true)) {
            return;
        }
        zvar = unwrap_ptr();
    }

    if (zval_is_array(zvar)) {
        Array tmp(zvar, Ctor::Indirect);
        if (EXPECTED(key.isString())) {
            tmp.set(Z_STR_P(key.unwrap_ptr()), value);
        } else {
            tmp.set(key, value);
        }
    } else if (zval_is_object(zvar)) {
        Object tmp(zvar);
        tmp.offsetSet(key, value);
    } else if (zval_is_string(zvar)) {
        if (key.isNull()) {
            throwError("[] operator not supported for strings");
        }
        String tmp(zvar, Ctor::Indirect);
        tmp.offsetSet(key.toInt(), value);
    } else {
        throwError("Cannot use a scalar value as an array");
    }
    throwErrorIfOccurred();
}

void Variant::offsetUnset(zend_long offset) {
    auto zvar = unwrap_ptr();

    if (zval_is_array(zvar)) {
        Array tmp(zvar, Ctor::Indirect);
        tmp.del(offset);
    } else if (zval_is_object(zvar)) {
        Object tmp(zvar);
        tmp.offsetUnset(offset);
    } else {
        throwError("Cannot unset offsets");
    }
    throwErrorIfOccurred();
}

void Variant::offsetUnset(const Variant &key) {
    auto zvar = unwrap_ptr();

    if (zval_is_array(zvar)) {
        Array tmp(zvar, Ctor::Indirect);
        tmp.del(key);
    } else if (zval_is_object(zvar)) {
        Object tmp(zvar);
        tmp.offsetUnset(key);
    } else {
        throwError("Cannot unset offsets");
    }
    throwErrorIfOccurred();
}

Variant Variant::getProperty(zend_string *prop_name) const {
    auto obj = checkedObject("Attempt to read property");
    zval rv;
    zval *member_p = zend_read_property_ex(obj->ce, obj, prop_name, false, &rv);
    throwErrorIfOccurred();
    if (member_p == &rv) {
        return Variant{member_p, Ctor::Move};
    } else {
        return Variant{member_p, zval_wrap(member_p)};
    }
}

void Variant::setProperty(zend_string *prop_name, const Variant &value) const {
    auto obj = checkedObject("Attempt to write property");
    zend_update_property_ex(obj->ce, obj, prop_name, NO_CONST_V(value));
    throwErrorIfOccurred();
}

Variant Variant::getProperty(const Variant &name) const {
    if (UNEXPECTED(!isObject())) {
        return {};
    }
    auto zk = NO_CONST_V(name);
    auto prop_name = zval_get_string(zk);
    Variant prop_value;
    PHPX_TRY {
        prop_value = getProperty(prop_name);
    } PHPX_CATCH_ALL {
        zend_string_release(prop_name);
        PHPX_RETHROW();
    }
    zend_string_release(prop_name);
    return prop_value;
}

void Variant::setProperty(const Variant &name, const Variant &value) const {
    checkedObject("Attempt to write property");
    auto zk = NO_CONST_V(name);
    auto prop_name = zval_get_string(zk);
    PHPX_TRY {
        setProperty(prop_name, value);
    } PHPX_CATCH_ALL {
        zend_string_release(prop_name);
        PHPX_RETHROW();
    }
    zend_string_release(prop_name);
}

void Variant::unsetProperty(zend_string *prop_name) {
    auto obj = checkedObject("Attempt to unset property");
    do {
        FakeScopeGuard fake_scope_guard{obj->ce};
        obj->handlers->unset_property(obj, prop_name, 0);
    } while (0);
    throwErrorIfOccurred();
}

void Variant::unsetProperty(const Variant &name) {
    checkedObject("Attempt to unset property");
    auto zk = NO_CONST_V(name);
    auto prop_name = zval_get_string(zk);
    PHPX_TRY {
        unsetProperty(prop_name);
    } PHPX_CATCH_ALL {
        zend_string_release(prop_name);
        PHPX_RETHROW();
    }
    zend_string_release(prop_name);
}

/**
 * The comparison function never returns a failure
 * Including:
 * is_identical_function
 * is_equal_function
 * is_smaller_function
 * is_smaller_or_equal_function
 */
static inline bool compare_op(const binary_op_type op, const zval *op1, const zval *op2) {
    zval result;
    op(&result, NO_CONST_UNWRAP_Z(op1), NO_CONST_UNWRAP_Z(op2));
    throwErrorIfOccurred();
    return Z_TYPE(result) == IS_TRUE;
}

#if PHP_VERSION_ID >= 80600
static inline bool compare_op(
    zend_result (ZEND_FASTCALL *op)(zval *, const zval *, const zval *),
    const zval *op1,
    const zval *op2) {
    zval result;
    op(&result, op1, op2);
    throwErrorIfOccurred();
    return Z_TYPE(result) == IS_TRUE;
}
#endif

static inline Variant calc_op(const binary_op_type op, const zval *op1, const zval *op2) {
    Variant result;
    op(result.ptr(), NO_CONST_UNWRAP_Z(op1), NO_CONST_UNWRAP_Z(op2));
    throwErrorIfOccurred();
    return result;
}

namespace {

template <uint8_t Opcode>
static zend_always_inline Variant floatingIntegerResult(double left, Int right) {
    if constexpr (Opcode == ZEND_ADD) {
        return Variant(left + static_cast<double>(right));
    } else if constexpr (Opcode == ZEND_SUB) {
        return Variant(left - static_cast<double>(right));
    } else {
        return Variant(left * static_cast<double>(right));
    }
}

template <uint8_t Opcode>
static zend_always_inline Variant integerIntegerResult(zend_long left, Int right) {
    zend_long result;
    bool overflow;
    if constexpr (Opcode == ZEND_ADD) {
        overflow = detail::intAddOverflow(left, right, &result);
    } else if constexpr (Opcode == ZEND_SUB) {
        overflow = detail::intSubOverflow(left, right, &result);
    } else {
        overflow = detail::intMulOverflow(left, right, &result);
    }
    if (UNEXPECTED(overflow)) {
        return floatingIntegerResult<Opcode>(static_cast<double>(left), right);
    }
    return Variant(result);
}

template <uint8_t Opcode>
static Variant numericStringArithmetic(const Variant &left, const Variant &right) {
    static_assert(Opcode == ZEND_ADD || Opcode == ZEND_SUB || Opcode == ZEND_MUL);
    const zval *input = left.unwrap_ptr();
    const zval *operand = right.unwrap_ptr();
    if (Z_TYPE_P(input) == IS_STRING && Z_TYPE_P(operand) == IS_LONG) {
        zend_long integer;
        double floating;
        // Strict parsing is side-effect free. Leading-numeric strings must
        // use Zend's warning/coercion path, including throwing error handlers.
        const uint8_t type = is_numeric_string(Z_STRVAL_P(input), Z_STRLEN_P(input), &integer, &floating, false);
        if (type == IS_LONG) {
            return integerIntegerResult<Opcode>(integer, Z_LVAL_P(operand));
        }
        if (type == IS_DOUBLE) {
            return floatingIntegerResult<Opcode>(floating, Z_LVAL_P(operand));
        }
    }
    // Both operands are already native numbers: no coercion, warning or
    // callback is possible, and their PHP result is necessarily a double.
    if ((Z_TYPE_P(input) == IS_DOUBLE && (Z_TYPE_P(operand) == IS_DOUBLE || Z_TYPE_P(operand) == IS_LONG))
        || (Z_TYPE_P(input) == IS_LONG && Z_TYPE_P(operand) == IS_DOUBLE)) {
        const double a = Z_TYPE_P(input) == IS_DOUBLE ? Z_DVAL_P(input) : static_cast<double>(Z_LVAL_P(input));
        const double b = Z_TYPE_P(operand) == IS_DOUBLE ? Z_DVAL_P(operand) : static_cast<double>(Z_LVAL_P(operand));
        if constexpr (Opcode == ZEND_ADD) { return Variant(a + b); }
        if constexpr (Opcode == ZEND_SUB) { return Variant(a - b); }
        return Variant(a * b);
    }
    if constexpr (Opcode == ZEND_ADD) {
        return calc_op(add_function, left.const_ptr(), right.const_ptr());
    } else if constexpr (Opcode == ZEND_SUB) {
        return calc_op(sub_function, left.const_ptr(), right.const_ptr());
    } else {
        return calc_op(mul_function, left.const_ptr(), right.const_ptr());
    }
}

}  // namespace

template <detail::CompareRelation Relation>
static bool compare_fast_impl(const Variant &a, const Variant &b) {
    const zval *left = a.unwrap_ptr();
    const zval *right = b.unwrap_ptr();
    const uint8_t left_type = Z_TYPE_P(left);
    const uint8_t right_type = Z_TYPE_P(right);

    if (EXPECTED(left_type == IS_LONG)) {
        if (EXPECTED(right_type == IS_LONG)) {
            return detail::compareRelation<Relation>(Z_LVAL_P(left), Z_LVAL_P(right));
        }
        if (EXPECTED(right_type == IS_DOUBLE)) {
            return detail::compareRelation<Relation>(static_cast<double>(Z_LVAL_P(left)), Z_DVAL_P(right));
        }
    } else if (EXPECTED(left_type == IS_DOUBLE)) {
        if (EXPECTED(right_type == IS_DOUBLE)) {
            return detail::compareRelation<Relation>(Z_DVAL_P(left), Z_DVAL_P(right));
        }
        if (EXPECTED(right_type == IS_LONG)) {
            return detail::compareRelation<Relation>(Z_DVAL_P(left), static_cast<double>(Z_LVAL_P(right)));
        }
    }

    // Imported DLL function addresses are resolved at runtime on Windows.
    const binary_op_type op =
        detail::compare_relation_is_inclusive_v<Relation> ? is_smaller_or_equal_function : is_smaller_function;
    if constexpr (detail::compare_relation_is_reverse_v<Relation>) {
        return compare_op(op, right, left);
    } else {
        return compare_op(op, left, right);
    }
}

// Fast path for == and ===: skip Zend API when both operands are numeric.
// Strict comparison must not use the mixed int/float paths because PHP requires
// identical zval types for ===.
static bool equals_fast_impl(const Variant &a, const Variant &b, bool strict) {
    const zval *left = a.unwrap_ptr();
    const zval *right = b.unwrap_ptr();
    const uint8_t left_type = Z_TYPE_P(left);
    const uint8_t right_type = Z_TYPE_P(right);

    if (EXPECTED(left_type == IS_LONG)) {
        if (EXPECTED(right_type == IS_LONG)) {
            return Z_LVAL_P(left) == Z_LVAL_P(right);
        }
        if (EXPECTED(right_type == IS_DOUBLE)) {
            return !strict && static_cast<double>(Z_LVAL_P(left)) == Z_DVAL_P(right);
        }
    } else if (EXPECTED(left_type == IS_DOUBLE)) {
        if (EXPECTED(right_type == IS_DOUBLE)) {
            return Z_DVAL_P(left) == Z_DVAL_P(right);
        }
        if (EXPECTED(right_type == IS_LONG)) {
            return !strict && Z_DVAL_P(left) == static_cast<double>(Z_LVAL_P(right));
        }
    }

    if (strict) {
        return compare_op(is_identical_function, left, right);
    }
    return compare_op(is_equal_function, left, right);
}

bool Variant::equals(const Variant &v, bool strict) const {
    return equals_fast_impl(*this, v, strict);
}

Variant Variant::serialize() {
    smart_str serialized_data = {};
    php_serialize_data_t var_hash;
    PHP_VAR_SERIALIZE_INIT(var_hash);
    php_var_serialize(&serialized_data, unwrap_ptr(), &var_hash);
    PHP_VAR_SERIALIZE_DESTROY(var_hash);

    if (UNEXPECTED(EG(exception) != nullptr)) {
        smart_str_free(&serialized_data);
        throwErrorIfOccurred();
        return {};
    }
    if (UNEXPECTED(serialized_data.s == nullptr)) {
        throwError("failed to serialize value");
        return {};
    }

    return Variant(smart_str_extract(&serialized_data), Ctor::Move);
}

static void incDecTypedReference(zval *source, bool increment) {
    // Error handlers may detach the property or replace the caller's slot.
    Variant owner(source, Ctor::CopyRef);
    auto *reference = Z_REF_P(owner.ptr());
    zval *value = Z_REFVAL_P(owner.ptr());
    Variant previous(value);
    const bool strict = !EG(current_execute_data) || ZEND_ARG_USES_STRICT_TYPES();

    if (increment) {
        increment_function(value);
    } else {
        decrement_function(value);
    }

    if (UNEXPECTED(Z_TYPE_P(value) == IS_DOUBLE) && previous.isInt()) {
        // Integer overflow has its own rule: every property must accept a
        // double directly, even when weak assignment could coerce to string.
        zend_property_info *property;
        ZEND_REF_FOREACH_TYPE_SOURCES(reference, property) {
            if (!(ZEND_TYPE_FULL_MASK(property->type) & MAY_BE_DOUBLE)) {
                ZVAL_LONG(value, Z_LVAL_P(previous.const_ptr()));
                String type(zend_type_to_string(property->type), Ctor::Move);
                zend_type_error(
                    "Cannot %s a reference held by property %s::$%s of type %s past its %s value",
                    increment ? "increment" : "decrement",
                    ZSTR_VAL(property->ce->name),
                    zend_get_unmangled_property_name(property->name),
                    type.data(),
                    increment ? "maximal" : "minimal");
                break;
            }
        }
        ZEND_REF_FOREACH_TYPE_SOURCES_END();
    } else if (UNEXPECTED(!zend_verify_ref_assignable_zval(reference, value, strict))) {
        zval rejected;
        ZVAL_COPY_VALUE(&rejected, value);
        ZVAL_COPY_VALUE(value, previous.ptr());
        ZVAL_UNDEF(previous.ptr());
        zval_ptr_dtor(&rejected);
    }
    throwErrorIfOccurred();
}

Variant &Variant::operator++() {
    auto source = direct_ptr();
    if (UNEXPECTED(Z_ISREF_P(source) && ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(source)))) {
        incDecTypedReference(source, true);
        return *this;
    }
    zval *p = unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(p) == IS_LONG)) {
        const zend_long val = Z_LVAL_P(p);
        zend_long result;
        if (UNEXPECTED(detail::intAddOverflow(val, 1, &result))) {
            ZVAL_DOUBLE(p, static_cast<double>(val) + 1.0);
        } else {
            ZVAL_LONG(p, result);
        }
        return *this;
    }
    if (EXPECTED(Z_TYPE_P(p) == IS_DOUBLE)) {
        Z_DVAL_P(p) += 1.0;
        return *this;
    }
    increment_function(p);
    throwErrorIfOccurred();
    return *this;
}

Variant &Variant::operator--() {
    auto source = direct_ptr();
    if (UNEXPECTED(Z_ISREF_P(source) && ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(source)))) {
        incDecTypedReference(source, false);
        return *this;
    }
    zval *p = unwrap_ptr();
    if (EXPECTED(Z_TYPE_P(p) == IS_LONG)) {
        const zend_long val = Z_LVAL_P(p);
        zend_long result;
        if (UNEXPECTED(detail::intSubOverflow(val, 1, &result))) {
            ZVAL_DOUBLE(p, static_cast<double>(val) - 1.0);
        } else {
            ZVAL_LONG(p, result);
        }
        return *this;
    }
    if (EXPECTED(Z_TYPE_P(p) == IS_DOUBLE)) {
        Z_DVAL_P(p) -= 1.0;
        return *this;
    }
    decrement_function(p);
    throwErrorIfOccurred();
    return *this;
}

Variant Variant::operator++(int) {
    auto original = *this;
    ++(*this);
    return original;
}

Variant Variant::operator--(int) {
    auto original = *this;
    --(*this);
    return original;
}

Variant &Variant::compoundAssign(binary_op_type op, const zval *right) {
    if (EXPECTED(!hasTypedReference())) {
        zval *target = unwrap_ptr();
        op(target, target, const_cast<zval *>(right));
        throwErrorIfOccurred();
        return *this;
    }
    // Compute into a temporary so the typed reference validates and coerces
    // the result, as Zend does for compound assignment on typed properties.
    zval result;
    ZVAL_UNDEF(&result);
    op(&result, unwrap_ptr(), const_cast<zval *>(right));
    if (UNEXPECTED(EG(exception))) {
        zval_ptr_dtor(&result);
        throwErrorIfOccurred();
    }
    try {
        assignTypedReference(Z_REF_P(direct_ptr()), &result);
    } catch (...) {
        zval_ptr_dtor(&result);
        throw;
    }
    zval_ptr_dtor(&result);
    return *this;
}

Variant &Variant::operator+=(const Variant &v) {
    return addAssign(v);
}

Variant &Variant::operator-=(const Variant &v) {
    if (isInt() && v.isInt() && !hasTypedReference()) {
        zend_long a = Z_LVAL_P(unwrap_ptr());
        zend_long b = Z_LVAL_P(v.unwrap_ptr());
        zend_long result;
        if (detail::intSubOverflow(a, b, &result)) {
            ZVAL_DOUBLE(unwrap_ptr(), (double) a - (double) b);
        } else {
            ZVAL_LONG(unwrap_ptr(), result);
        }
        return *this;
    }
    return compoundAssign(sub_function, v.unwrap_ptr());
}

Variant &Variant::operator/=(const Variant &v) {
    if (isInt() && v.isInt() && !hasTypedReference()) {
        zend_long a = Z_LVAL_P(unwrap_ptr());
        zend_long b = Z_LVAL_P(v.unwrap_ptr());
        if (EXPECTED(b != 0)) {
            if (UNEXPECTED(a == ZEND_LONG_MIN && b == -1)) {
                ZVAL_DOUBLE(unwrap_ptr(), (double) a / (double) b);
            } else if (a % b == 0) {
                ZVAL_LONG(unwrap_ptr(), a / b);
            } else {
                ZVAL_DOUBLE(unwrap_ptr(), (double) a / (double) b);
            }
            return *this;
        }
    }
    return compoundAssign(div_function, v.unwrap_ptr());
}

Variant &Variant::operator*=(const Variant &v) {
    if (isInt() && v.isInt() && !hasTypedReference()) {
        zend_long a = Z_LVAL_P(unwrap_ptr());
        zend_long b = Z_LVAL_P(v.unwrap_ptr());
        zend_long result;
        if (detail::intMulOverflow(a, b, &result)) {
            ZVAL_DOUBLE(unwrap_ptr(), (double) a * (double) b);
        } else {
            ZVAL_LONG(unwrap_ptr(), result);
        }
        return *this;
    }
    return compoundAssign(mul_function, v.unwrap_ptr());
}

Variant &Variant::operator%=(const Variant &v) {
    if (isInt() && v.isInt() && !hasTypedReference()) {
        zend_long a = Z_LVAL_P(unwrap_ptr());
        zend_long b = Z_LVAL_P(v.unwrap_ptr());
        if (EXPECTED(b != 0)) {
            ZVAL_LONG(unwrap_ptr(), UNEXPECTED(b == -1) ? 0 : a % b);
            return *this;
        }
    }
    return compoundAssign(mod_function, v.unwrap_ptr());
}

Variant &Variant::operator<<=(const Variant &v) {
    return compoundAssign(shift_left_function, v.unwrap_ptr());
}

Variant &Variant::operator>>=(const Variant &v) {
    return compoundAssign(shift_right_function, v.unwrap_ptr());
}

Variant &Variant::operator&=(const Variant &v) {
    return compoundAssign(bitwise_and_function, v.unwrap_ptr());
}

Variant &Variant::operator|=(const Variant &v) {
    return compoundAssign(bitwise_or_function, v.unwrap_ptr());
}

Variant &Variant::operator^=(const Variant &v) {
    return compoundAssign(bitwise_xor_function, v.unwrap_ptr());
}

Variant Variant::operator+(const Variant &v) const {
    if (isInt() && v.isInt()) {
        zend_long a = Z_LVAL_P(unwrap_ptr());
        zend_long b = Z_LVAL_P(v.unwrap_ptr());
        zend_long result;
        if (detail::intAddOverflow(a, b, &result)) {
            return Variant((double) a + (double) b);
        }
        return Variant(result);
    }
    return numericStringArithmetic<ZEND_ADD>(*this, v);
}

Variant Variant::operator-(const Variant &v) const {
    if (isInt() && v.isInt()) {
        zend_long a = Z_LVAL_P(unwrap_ptr());
        zend_long b = Z_LVAL_P(v.unwrap_ptr());
        zend_long result;
        if (detail::intSubOverflow(a, b, &result)) {
            return Variant((double) a - (double) b);
        }
        return Variant(result);
    }
    return numericStringArithmetic<ZEND_SUB>(*this, v);
}

Variant Variant::operator*(const Variant &v) const {
    if (isInt() && v.isInt()) {
        zend_long a = Z_LVAL_P(unwrap_ptr());
        zend_long b = Z_LVAL_P(v.unwrap_ptr());
        zend_long result;
        if (detail::intMulOverflow(a, b, &result)) {
            return Variant((double) a * (double) b);
        }
        return Variant(result);
    }
    return numericStringArithmetic<ZEND_MUL>(*this, v);
}

Variant Variant::operator/(const Variant &v) const {
    if (isInt() && v.isInt()) {
        zend_long a = Z_LVAL_P(unwrap_ptr());
        zend_long b = Z_LVAL_P(v.unwrap_ptr());
        if (UNEXPECTED(b == 0)) {
            return calc_op(div_function, const_ptr(), v.const_ptr());
        }
        if (UNEXPECTED(a == ZEND_LONG_MIN && b == -1)) {
            return Variant((double) a / (double) b);
        }
        if (a % b == 0) {
            // Exact division — return int (PHP 8.0+)
            return Variant(a / b);
        }
        return Variant((double) a / (double) b);
    }
    return calc_op(div_function, const_ptr(), v.const_ptr());
}

Variant Variant::operator%(const Variant &v) const {
    if (isInt() && v.isInt()) {
        zend_long a = Z_LVAL_P(unwrap_ptr());
        zend_long b = Z_LVAL_P(v.unwrap_ptr());
        if (UNEXPECTED(b == 0)) {
            return calc_op(mod_function, const_ptr(), v.const_ptr());
        }
        if (UNEXPECTED(a == ZEND_LONG_MIN && b == -1)) {
            return Variant((zend_long) 0);
        }
        return Variant(a % b);
    }
    return calc_op(mod_function, const_ptr(), v.const_ptr());
}

Variant Variant::operator<<(const Variant &v) const {
    return calc_op(shift_left_function, const_ptr(), v.const_ptr());
}

Variant Variant::operator>>(const Variant &v) const {
    return calc_op(shift_right_function, const_ptr(), v.const_ptr());
}

Variant Variant::operator&(const Variant &v) const {
    return calc_op(bitwise_and_function, const_ptr(), v.const_ptr());
}

Variant Variant::operator|(const Variant &v) const {
    return calc_op(bitwise_or_function, const_ptr(), v.const_ptr());
}

Variant Variant::operator^(const Variant &v) const {
    return calc_op(bitwise_xor_function, const_ptr(), v.const_ptr());
}

Variant Variant::operator~() const {
    Variant result{};
    bitwise_not_function(result.ptr(), NO_CONST_Z(unwrap_ptr()));
    throwErrorIfOccurred();
    return result;
}

Variant Variant::operator-() const {
    zval tmp;
    ZVAL_LONG(&tmp, -1);
    return calc_op(mul_function, const_ptr(), &tmp);
}

Variant Variant::pow(const Variant &v) const {
    return calc_op(pow_function, const_ptr(), v.const_ptr());
}

namespace {

String concatStringPair(zend_string *left, zend_string *right) {
    zend_string *output;
    if (ZSTR_LEN(left) == 0) {
        output = zend_string_copy(right);
    } else if (ZSTR_LEN(right) == 0) {
        output = zend_string_copy(left);
    } else {
        if (UNEXPECTED(ZSTR_LEN(left) > ZSTR_MAX_LEN - ZSTR_LEN(right))) {
            throwError("String size overflow");
            return {};
        }
        output = zend_string_concat2(ZSTR_VAL(left), ZSTR_LEN(left), ZSTR_VAL(right), ZSTR_LEN(right));
        GC_ADD_FLAGS(output, ZSTR_GET_COPYABLE_CONCAT_PROPERTIES_BOTH(left, right));
    }
    String result(output, Ctor::Move);
    throwErrorIfOccurred();
    return result;
}

String concatStringInteger(zend_string *string, zend_long value, bool integer_first) {
    if (ZSTR_LEN(string) == 0) {
        String result(value);
        throwErrorIfOccurred();
        return result;
    }
    char buffer[MAX_LENGTH_OF_LONG + 1];
    char *end = buffer + sizeof(buffer) - 1;
    char *digits = zend_print_long_to_buf(end, value);
    const size_t digit_count = static_cast<size_t>(end - digits);
    const size_t string_length = ZSTR_LEN(string);
    if (UNEXPECTED(string_length > ZSTR_MAX_LEN - digit_count)) {
        throwError("String size overflow");
        return {};
    }
    const size_t length = string_length + digit_count;
    auto *output = zend_string_alloc(length, false);
    char *destination = ZSTR_VAL(output);
    if (integer_first) {
        memcpy(destination, digits, digit_count);
        memcpy(destination + digit_count, ZSTR_VAL(string), string_length);
    } else {
        memcpy(destination, ZSTR_VAL(string), string_length);
        memcpy(destination + string_length, digits, digit_count);
    }
    destination[length] = '\0';
    if (ZSTR_IS_VALID_UTF8(string)) {
        GC_ADD_FLAGS(output, IS_STR_VALID_UTF8);
    }
    String result(output, Ctor::Move);
    throwErrorIfOccurred();
    return result;
}

} // namespace

String Variant::concat(const Variant &v) const {
    const zval *left = unwrap_ptr();
    const zval *right = v.unwrap_ptr();
    if (Z_TYPE_P(left) == IS_STRING) {
        if (Z_TYPE_P(right) == IS_LONG) {
            return concatStringInteger(Z_STR_P(left), Z_LVAL_P(right), false);
        }
        if (Z_TYPE_P(right) == IS_STRING) {
            return concatStringPair(Z_STR_P(left), Z_STR_P(right));
        }
    }
    if (Z_TYPE_P(left) == IS_LONG && Z_TYPE_P(right) == IS_STRING) {
        return concatStringInteger(Z_STR_P(right), Z_LVAL_P(left), true);
    }
    return String(calc_op(concat_function, const_ptr(), v.const_ptr()));
}

void Variant::append(const Variant &v) {
    auto zvalue = NO_CONST_V(v);
    auto zresult = unwrap_ptr();
    if (isArray()) {
        Array tmp(zresult, Ctor::Indirect);
        tmp.append(v);
    } else if (isObject()) {
        Object tmp(zresult);
        tmp.offsetSet(null, v);
    } else if (isString()) {
        concat_function(zresult, zresult, zvalue);
        throwErrorIfOccurred();
    } else {
        throwError("Cannot append element to an `%s`", typeStr());
    }
}

// Primitive callers already ruled out numeric LHS values. Materialize only
// a plain zval here, keeping Variant ownership/cleanup off the inline hot path.
static bool compare_primitive_fallback(const Variant &left, const zval *right, detail::CompareRelation relation) {
    switch (relation) {
    case detail::CompareRelation::Less:
        return compare_op(is_smaller_function, left.unwrap_ptr(), right);
    case detail::CompareRelation::LessOrEqual:
        return compare_op(is_smaller_or_equal_function, left.unwrap_ptr(), right);
    case detail::CompareRelation::Greater:
        return compare_op(is_smaller_function, right, left.unwrap_ptr());
    case detail::CompareRelation::GreaterOrEqual:
        return compare_op(is_smaller_or_equal_function, right, left.unwrap_ptr());
    }
    ZEND_UNREACHABLE();
}

bool Variant::comparePrimitiveFallback(Int right, detail::CompareRelation relation) const {
    zval value;
    ZVAL_LONG(&value, right);
    return compare_primitive_fallback(*this, &value, relation);
}

bool Variant::comparePrimitiveFallback(Float right, detail::CompareRelation relation) const {
    zval value;
    ZVAL_DOUBLE(&value, right);
    return compare_primitive_fallback(*this, &value, relation);
}

bool Variant::operator<(const Variant &v) const {
    return compare_fast_impl<detail::CompareRelation::Less>(*this, v);
}

bool Variant::operator<=(const Variant &v) const {
    return compare_fast_impl<detail::CompareRelation::LessOrEqual>(*this, v);
}

bool Variant::operator>(const Variant &v) const {
    return compare_fast_impl<detail::CompareRelation::Greater>(*this, v);
}

bool Variant::operator>=(const Variant &v) const {
    return compare_fast_impl<detail::CompareRelation::GreaterOrEqual>(*this, v);
}

Variant Variant::operator()() const {
    return call_impl(nullptr, unwrap_ptr());
}

Variant Variant::operator()(const std::initializer_list<Variant> &args) const {
    Args _args;
    for (const auto &arg : args) {
        _args.append(NO_CONST_V(arg));
    }
    return call_impl(nullptr, unwrap_ptr(), _args);
}

namespace {

class UnserializeContext {
    HashTable *previous_classes_;
    zend_long previous_max_depth_;
    zend_long previous_depth_;
    HashTable classes_;
    bool has_classes_ = false;
    bool active_ = true;

  public:
    php_unserialize_data_t data;

    UnserializeContext() {
        PHP_VAR_UNSERIALIZE_INIT(data);
        previous_classes_ = php_var_unserialize_get_allowed_classes(data);
        previous_max_depth_ = php_var_unserialize_get_max_depth(data);
        previous_depth_ = php_var_unserialize_get_cur_depth(data);
    }

    UnserializeContext(const UnserializeContext &) = delete;
    UnserializeContext &operator=(const UnserializeContext &) = delete;

    bool configure(const Array &options) {
        // Class-name conversion can execute __toString(). Keep the options
        // array alive even if that callback replaces the caller's variable.
        Array snapshot(options);
        auto classes = zend_hash_str_find_deref(snapshot.array(), ZEND_STRL("allowed_classes"));
        if (classes && Z_TYPE_P(classes) != IS_ARRAY && Z_TYPE_P(classes) != IS_TRUE && Z_TYPE_P(classes) != IS_FALSE) {
            zend_type_error(
                "php::Variant::unserialize(): Option \"allowed_classes\" must be of type array|bool, %s given",
                zend_zval_value_name(classes));
            return false;
        }
        if (classes && (Z_TYPE_P(classes) == IS_ARRAY || Z_TYPE_P(classes) == IS_FALSE)) {
            zend_hash_init(&classes_,
                           Z_TYPE_P(classes) == IS_ARRAY ? zend_hash_num_elements(Z_ARRVAL_P(classes)) : 0,
                           nullptr,
                           nullptr,
                           0);
            has_classes_ = true;
            if (Z_TYPE_P(classes) == IS_ARRAY) {
                // The option itself may be a reference that __toString()
                // replaces; pin the list independently of the outer array.
                Array names(classes);
                zval *entry;
                ZEND_HASH_FOREACH_VAL(names.array(), entry) {
                    ZVAL_DEREF(entry);
                    if (Z_TYPE_P(entry) != IS_STRING && Z_TYPE_P(entry) != IS_OBJECT) {
                        zend_type_error("php::Variant::unserialize(): Option \"allowed_classes\" must be an array of "
                                        "class names, %s given",
                                        zend_zval_value_name(entry));
                        return false;
                    }
                    zend_string *name = zval_try_get_string(entry);
                    if (!name) {
                        return false;
                    }
                    if (!zend_is_valid_class_name(name)) {
                        zend_value_error("php::Variant::unserialize(): Option \"allowed_classes\" must be an array of "
                                         "class names, \"%s\" given",
                                         ZSTR_VAL(name));
                        zend_string_release(name);
                        return false;
                    }
                    zend_string *lowercase = zend_string_tolower(name);
                    zend_hash_add_empty_element(&classes_, lowercase);
                    zend_string_release(lowercase);
                    zend_string_release(name);
                }
                ZEND_HASH_FOREACH_END();
            }
        }
        php_var_unserialize_set_allowed_classes(data, has_classes_ ? &classes_ : nullptr);

        auto depth = zend_hash_str_find_deref(snapshot.array(), ZEND_STRL("max_depth"));
        if (depth) {
            if (Z_TYPE_P(depth) != IS_LONG) {
                zend_type_error("php::Variant::unserialize(): Option \"max_depth\" must be of type int, %s given",
                                zend_zval_value_name(depth));
                return false;
            }
            if (Z_LVAL_P(depth) < 0) {
                zend_value_error(
                    "php::Variant::unserialize(): Option \"max_depth\" must be greater than or equal to 0");
                return false;
            }
            php_var_unserialize_set_max_depth(data, Z_LVAL_P(depth));
            php_var_unserialize_set_cur_depth(data, 0);
        }
        return true;
    }

    void close() {
        if (!active_) {
            return;
        }
        active_ = false;
        php_var_unserialize_set_allowed_classes(data, previous_classes_);
        php_var_unserialize_set_max_depth(data, previous_max_depth_);
        php_var_unserialize_set_cur_depth(data, previous_depth_);
        if (has_classes_) {
            zend_hash_destroy(&classes_);
        }
        PHP_VAR_UNSERIALIZE_DESTROY(data);
    }

    ~UnserializeContext() {
        close();
    }
};

Variant unserializeValue(const Variant &value, const Array *options) {
    Variant retval;
    auto zv = value.unwrap_ptr();

    if (UNEXPECTED(Z_TYPE_P(zv) != IS_STRING)) {
        zend_type_error("php::Variant::unserialize() expects a string, %s given", zend_zval_type_name(zv));
        throwErrorIfOccurred();
        return {};
    }

    // Options and deserialization hooks may replace the source variable.
    String input(zv);
    if (input.length() == 0) {
        return {};
    }
    UnserializeContext context;
    bool configured = !options || context.configure(*options);
    bool parsed = false;
    const unsigned char *data = reinterpret_cast<const unsigned char *>(input.data());
    size_t length = input.length();
    const unsigned char *end = data + length;
    if (configured && !EG(exception)) {
        // var_tmp_var() is PHPAPI. Its Zend-owned storage keeps nested results
        // alive in the reference table shared with native PHP callers, without
        // accessing basic_globals_id, which Windows PHP does not export.
        zval *target = var_tmp_var(&context.data);
        parsed = php_var_unserialize(target, &data, end, &context.data);
        if (parsed) {
            ZVAL_COPY(retval.ptr(), target);
        }
    }
    // Deferred __wakeup()/__unserialize() callbacks run during destruction.
    context.close();

    if (UNEXPECTED(EG(exception) != nullptr)) {
        throwErrorIfOccurred();
        return {};
    }

    if (!parsed) {
        return {};
    }
    if (Z_ISREF_P(retval.ptr())) {
        zend_unwrap_reference(retval.ptr());
    }
    return retval;
}

}  // namespace

Variant Variant::unserialize() {
    return unserializeValue(*this, nullptr);
}

Variant Variant::unserialize(const Array &options) {
    return unserializeValue(*this, &options);
}

bool Variant::isCallable() {
    return zend_is_callable(unwrap_ptr(), 0, nullptr);
}

Variant Variant::item(zend_long offset, bool update) {
    auto zvar = unwrap_zval(ptr());
    zval *retval;
    zval rv;
    ZVAL_UNDEF(&rv);

    if (zval_is_array(zvar)) {
        if (update) {
            SEPARATE_ARRAY(zvar);
        }
        retval = zend_hash_index_find(Z_ARRVAL_P(zvar), offset);
        if (retval == nullptr) {
            if (update) {
                retval = zend_hash_index_update(Z_ARRVAL_P(zvar), offset, undef());
            } else {
                return Variant{undef()};
            }
        }
    } else if (zval_is_object(zvar)) {
        auto obj = object();
        zval dim;
        ZVAL_LONG(&dim, offset);
        retval = obj->handlers->read_dimension(obj, &dim, update ? BP_VAR_RW : BP_VAR_R, &rv);
        if (UNEXPECTED(EG(exception) != nullptr)) {
            if (!Z_ISUNDEF(rv)) {
                zval_ptr_dtor(&rv);
            }
            throwErrorIfOccurred();
            return {};
        }
        if (UNEXPECTED(retval == &rv)) {
            return Variant{retval, Ctor::Move};
        }
        if (UNEXPECTED(retval == NULL || retval == &EG(uninitialized_zval))) {
            return Variant{retval};
        }
    } else if (zval_is_string(zvar)) {
        if (update) {
            const Int normalized_offset = String::normalizeOffset(offset, Z_STRLEN_P(zvar));
            if (normalized_offset < 0 || normalized_offset >= UINT_MAX) {
                throwError("String offset `" ZEND_LONG_FMT "` out of range", offset);
                return {};
            }
            // Z_FE_POS is uint32_t. Store only the checked, non-negative
            // physical position; casting a PHP negative offset directly here
            // would turn -1 into a far out-of-bounds write in setByteOfStr().
            return Variant{zvar, normalized_offset, Ctor::Indirect};
        } else {
            String tmp(zvar, Ctor::Indirect);
            return tmp.offsetGet(offset);
        }
    } else {
        if (update) {
            if (!initializeArrayForWrite(*this)) {
                return {};
            }
            return item(offset, true);
        } else {
            throwError(
                "Only array/object/string support the item(" ZEND_LONG_FMT ") method, got `%s`", offset, typeStr());
            return Variant{undef()};
        }
    }

    throwErrorIfOccurred();
    return Variant{retval, zval_wrap(retval)};
}

Variant Variant::item(const Variant &key, bool update) {
    auto zvar = unwrap_ptr();
    zval *retval;
    zval rv;
    ZVAL_UNDEF(&rv);

    if (key.isInt() || zval_is_string(zvar)) {
        return item(key.toInt(), update);
    }

    if (zval_is_array(zvar)) {
        if (UNEXPECTED(key.isArray() || key.isObject())) {
            throwExceptionEx(zend_ce_type_error, 0, "Illegal offset type");
        }
        if (UNEXPECTED(key.isBool() || key.isFloat() || key.isResource())) {
            return item(key.toInt(), update);
        }
        if (update) {
            SEPARATE_ARRAY(zvar);
        }
        if (key.isNull() && update) {
            retval = zend_hash_next_index_insert(Z_ARRVAL_P(zvar), undef());
        } else {
            zend_string *string_key;
            String converted_key;
            if (EXPECTED(key.isString())) {
                string_key = Z_STR_P(key.unwrap_ptr());
            } else {
                converted_key = key.toString();
                string_key = converted_key.str();
            }
            retval = zend_symtable_find(Z_ARRVAL_P(zvar), string_key);
            if (retval == nullptr) {
                if (update) {
                    retval = zend_symtable_update(Z_ARRVAL_P(zvar), string_key, undef());
                } else {
                    return Variant{undef()};
                }
            }
        }
    } else if (zval_is_object(zvar)) {
        auto obj = object();
        auto dim = NO_CONST_V(key);
        retval = obj->handlers->read_dimension(obj, dim, update ? BP_VAR_RW : BP_VAR_R, &rv);
        if (UNEXPECTED(EG(exception) != nullptr)) {
            if (!Z_ISUNDEF(rv)) {
                zval_ptr_dtor(&rv);
            }
            throwErrorIfOccurred();
            return {};
        }
        if (UNEXPECTED(retval == &rv)) {
            return Variant{retval, Ctor::Move};
        }
        if (UNEXPECTED(retval == NULL || retval == &EG(uninitialized_zval))) {
            return Variant{retval};
        }
    } else {
        if (update) {
            if (!initializeArrayForWrite(*this)) {
                return {};
            }
            return item(key, true);
        } else {
            throwError("Only array/object/string support the item() method, type `%s` given", typeStr());
            return Variant{undef()};
        }
    }

    throwErrorIfOccurred();
    return Variant{retval, zval_wrap(retval)};
}

Variant Variant::item(const String &key, bool update) {
    auto zvar = unwrap_ptr();
    if (EXPECTED(zval_is_array(zvar))) {
        if (update) {
            SEPARATE_ARRAY(zvar);
        }
        zval *retval = zend_symtable_find(Z_ARRVAL_P(zvar), key.str());
        if (retval == nullptr) {
            if (!update) {
                return Variant{undef()};
            }
            retval = zend_symtable_update(Z_ARRVAL_P(zvar), key.str(), undef());
        }
        return Variant{retval, zval_wrap(retval)};
    }

    return item(static_cast<const Variant &>(key), update);
}

Variant Variant::item(const char *key, bool update) {
    return item(String(key), update);
}

Reference Variant::itemRef(zend_long offset) {
    auto v = item(offset, true);
    if (zval_is_ref(v.const_ptr())) {
        return Reference(v.const_ptr());
    } else if (!v.isIndirect()) {
        return {};
    } else {
        return v.toReference();
    }
}

Reference Variant::itemRef(const Variant &key) {
    auto v = item(key, true);
    if (zval_is_ref(v.const_ptr())) {
        return Reference(v.const_ptr());
    } else if (!v.isIndirect()) {
        return {};
    } else {
        return v.toReference();
    }
}

static Variant readPropertyForUpdate(zend_object *object,
                                     zend_string *name,
                                     const zend_class_entry *scope) {
    zval rv;
    zval *member;
    {
        // BP_VAR_RW lets overloaded properties return a writable reference.
        FakeScopeGuard guard{const_cast<zend_class_entry *>(scope)};
        member = object->handlers->read_property(object, name, BP_VAR_RW, nullptr, &rv);
    }
    throwErrorIfOccurred();

    if (zval_is_null(member)) {
        {
            FakeScopeGuard guard{const_cast<zend_class_entry *>(scope)};
            member = object->handlers->write_property(object, name, undef(), nullptr);
        }
        throwErrorIfOccurred();
        if (member == undef()) {
            throwError("Dynamic property `%s` assignment is not supported", ZSTR_VAL(name));
        }
    }

    if (member == &rv) {
        return Variant{member, Ctor::Move};
    }
    return Variant{member, zval_wrap(member)};
}

Reference Variant::attrRef(const String &prop_name) {
    return referenceFromProperty(attr(prop_name, AttrMode::Update));
}

Reference Variant::attrRef(const String &prop_name, const zend_class_entry *scope) {
    if (UNEXPECTED(!isObject())) {
        throwError("Attempt to read property `%s` on %s", prop_name.toCString(), typeStr());
        return {};
    }
    return referenceFromProperty(readPropertyForUpdate(object(), prop_name.str(), scope));
}

static Reference referencePropertySlot(zval *slot, zend_property_info *info) {
    if (!Z_ISREF_P(slot)) {
        ZVAL_MAKE_REF(slot);
        if (info && ZEND_TYPE_IS_SET(info->type)) {
            ZEND_REF_ADD_TYPE_SOURCE(Z_REF_P(slot), info);
        }
    }
    return Reference(slot);
}

Reference Variant::attrRef(uintptr_t offset, const char *name, const zend_class_entry *scope) {
    if (EXPECTED(isObject() && IS_VALID_PROPERTY_OFFSET(offset))) {
        auto *obj = object();
        auto *ce = obj->ce;
        const auto index = OBJ_PROP_TO_NUM(offset);
        if (EXPECTED(obj->handlers->read_property == zend_std_read_property
                     && !zend_object_is_lazy(obj)
                     && index < static_cast<uintptr_t>(ce->default_properties_count))) {
            auto *slot = OBJ_PROP_NUM(obj, index);
            auto *info = ce->properties_info_table[index];
            if (EXPECTED(info && info->offset == offset && !info->hooks
                         && !(info->flags & (ZEND_ACC_READONLY | ZEND_ACC_PPP_SET_MASK))
                         && !Z_ISUNDEF_P(slot))) {
                return referencePropertySlot(slot, info);
            }
        }
    }
    return attrRef(String(name), scope);
}

Reference Variant::referenceFromProperty(Variant member) {
    if (zval_is_ref(member.const_ptr())) {
        return Reference(member.const_ptr());
    } else if (!member.isIndirect()) {
        return {};
    }

    auto *obj = object();
    auto *slot = member.direct_ptr();
    if (slot >= obj->properties_table && slot < obj->properties_table + obj->ce->default_properties_count) {
        return referencePropertySlot(slot, zend_get_property_info_for_slot(obj, slot));
    }
    return member.toReference();
}

Variant Variant::attr(const String &name, AttrMode mode) const {
    if (UNEXPECTED(!isObject())) {
        throwError("Attempt to read property `%s` on %s", name.toCString(), typeStr());
        return {};
    }
    if (mode == AttrMode::Update) {
        return readPropertyForUpdate(object(), name.str(), ce());
    }

    // BP_VAR_IS is needed by empty() and intermediate reads in an isset() chain.
    zval rv;
    auto member = zend_read_property_ex(ce(), object(), name.str(), mode == AttrMode::Isset, &rv);
    throwErrorIfOccurred();
    if (member == &rv) {
        return Variant{member, Ctor::Move};
    }
    return Variant{member, zval_wrap(member)};
}

static Variant fetchAppendDimension(Variant &value, bool require_slot) {
    auto zvar = value.unwrap_ptr();
    zval *retval;
    zval rv;
    ZVAL_UNDEF(&rv);

    if (Z_TYPE_P(zvar) <= IS_FALSE) {
        if (!initializeArrayForWrite(value)) {
            return {};
        }
        zvar = value.unwrap_ptr();
    }

    if (zval_is_array(zvar)) {
        SEPARATE_ARRAY(zvar);
        retval = zend_hash_next_index_insert(Z_ARRVAL_P(zvar), undef());
        if (UNEXPECTED(retval == nullptr)) {
            throwError("Cannot add element to the array as the next element is already occupied");
            return {};
        }
    } else if (zval_is_object(zvar)) {
        // A getter may change the receiver. Keep it alive while resolving the
        // slot, and use the omitted-offset protocol rather than a count/key.
        Object owner(zvar);
        auto obj = owner.object();
        retval = obj->handlers->read_dimension(obj, nullptr, BP_VAR_W, &rv);
        if (UNEXPECTED(EG(exception) != nullptr)) {
            if (!Z_ISUNDEF(rv)) {
                zval_ptr_dtor(&rv);
            }
            throwErrorIfOccurred();
            return {};
        }
        // Only a reference backed by storage outside rv is writable. A
        // by-value result (even an object) cannot receive replacement writes;
        // an unshared reference returned from a local is equally ineffective.
        if (retval != nullptr && Z_ISREF_P(retval)
            && (retval != &rv || Z_REFCOUNT(rv) > 1)) {
            return Variant{retval, retval == &rv ? Ctor::Move : Ctor::CopyRef};
        }
        // An intermediate dimension may return an object by value: mutating
        // that object's dimensions/properties does not replace the outer slot.
        if (!require_slot && retval != nullptr && Z_TYPE_P(unwrap_zval(retval)) == IS_OBJECT) {
            return Variant{retval, retval == &rv ? Ctor::Move : Ctor::Copy};
        }
        if (!Z_ISUNDEF(rv)) {
            zval_ptr_dtor(&rv);
        }
        throwErrorIfOccurred();
        throwError("Cannot obtain a writable append slot for object of type %s", ZSTR_VAL(obj->ce->name));
        return {};
    } else if (zval_is_string(zvar)) {
        throwError("[] operator not supported for strings");
        return Variant{};
    } else {
        throwError("Cannot use a scalar value as an array");
        return Variant{};
    }

    throwErrorIfOccurred();
    return Variant{retval, Ctor::Indirect};
}

Variant Variant::newItem() {
    return fetchAppendDimension(*this, true);
}

Variant Variant::fetchAppendForWrite() {
    return fetchAppendDimension(*this, false);
}

Variant Variant::call(const Variant &fn, const ArgList &args, zend_array *named_args) {
    if (UNEXPECTED(!isObject())) {
        throwError("call method `%s` on %s", fn.toCString(), typeStr());
        return {};
    }
    Args _args(args);
    return call_impl(unwrap_ptr(), fn.unwrap_ptr(), _args, named_args);
}

Variant Variant::call(const Variant &fn, FixedArgs args, zend_array *named_args) {
    if (UNEXPECTED(!isObject())) {
        throwError("call method `%s` on %s", fn.toCString(), typeStr());
        return {};
    }
    return call_impl(unwrap_ptr(), fn.unwrap_ptr(), args, named_args);
}

Variant Variant::call(const Variant &fn, Array &args, zend_array *named_args) {
    Args _args(args);
    return call(fn, _args, named_args);
}

Variant Variant::call(zend_function *fn) {
    auto obj = checkedObject("Call to a member function");
    Variant retval{};
    zend_call_known_function(fn, obj, obj->ce, retval.ptr(), 0, nullptr, nullptr);
    throwErrorIfOccurred();
    return retval;
}

Variant Variant::call(zend_function *fn, Args &_args, zend_array *named_args) {
    auto obj = checkedObject("Call to a member function");
    Variant retval{};
    zend_call_known_function(fn, obj, obj->ce, retval.ptr(), _args.count(), _args.ptr(), named_args);
    throwErrorIfOccurred();
    return retval;
}

Variant Variant::call(zend_function *fn, FixedArgs args, zend_array *named_args) {
    auto obj = checkedObject("Call to a member function");
    Variant retval{};
    zend_call_known_function(fn, obj, obj->ce, retval.ptr(), args.count(), args.ptr(), named_args);
    throwErrorIfOccurred();
    return retval;
}

Variant Variant::call(zend_function *fn, Array &args, zend_array *named_args) {
    Args _args(args);
    return call(fn, _args, named_args);
}

Variant Variant::call(zend_function *fn, const ArgList &args, zend_array *named_args) {
    Args _args(args);
    return call(fn, _args, named_args);
}

void Reference::copyRef(const zval *zv) {
    zval replacement;
    zval_copy(&replacement, zv);
    zval old = val;
    ZVAL_COPY_VALUE(&val, &replacement);
    zval_ptr_dtor(&old);
    throwErrorIfOccurred();
}

Reference &Reference::operator=(const Reference &v) {
    if (&v != this) {
        zval replacement;
        zval_copy(&replacement, v.const_ptr());
        zval old = val;
        ZVAL_COPY_VALUE(&val, &replacement);
        zval_ptr_dtor(&old);
        throwErrorIfOccurred();
    }
    return *this;
}

Reference &Reference::operator=(Reference &&v) {
    if (&v != this) {
        zval old = val;
        zval_copy_value(&val, &v.val);
        ZVAL_UNDEF(&v.val);
        zval_ptr_dtor(&old);
        throwErrorIfOccurred();
    }
    return *this;
}

Reference &Reference::operator=(Reference *v) {
    if (v != this) {
        copyRef(v->const_ptr());
    }
    return *this;
}

Reference &Reference::operator=(const Variant &v) {
    if (&v != this) {
        if (v.isReference()) {
            // Two wrappers may already point at the same zend_reference (for
            // example, a typed by-reference variadic element normalized from
            // int to float). Destroying the destination value before copying
            // that same reference would turn the shared value into UNDEF.
            if (isReference() && Z_REF_P(ptr()) == Z_REF_P(v.direct_ptr())) {
                return *this;
            }
            destroy();
            copyRef(v.direct_ptr());
        } else {
            // An unset reference degenerates to a normal variable on reassignment.
            if (UNEXPECTED(!isReference())) {
                destroy();
                zval_copy(ptr(), v.direct_ptr());
            } else if (UNEXPECTED(ZEND_REF_HAS_TYPE_SOURCES(Z_REF_P(ptr())))) {
                assignTypedReference(Z_REF_P(ptr()), v.direct_ptr());
            } else {
                zval *target = refval();
                zval old = *target;
                zval_copy(target, v.direct_ptr());
                zval_ptr_dtor(&old);
                throwErrorIfOccurred();
            }
        }
    }
    return *this;
}
}  // namespace php
