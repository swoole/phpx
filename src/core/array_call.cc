#include "phpx.h"

namespace php {

namespace {
Array callArrayImpl(zend_function *func, uint32_t count, zval *params, zend_array *named_args) {
    auto result = Array::emptyValue();
    zend_call_known_function(func, nullptr, func->common.scope, result.ptr(), count, params, named_args);
    throwErrorIfOccurred();
    if (UNEXPECTED(Z_TYPE_P(result.ptr()) != IS_ARRAY)) {
        // Preserve by-value capture of references and legacy conversions for
        // a callable whose actual result disagrees with its static metadata.
        return toArray(static_cast<const Variant &>(result));
    }
    return result;
}
}  // namespace

Array callArray(zend_function *func, zend_array *named_args) {
    return callArrayImpl(func, 0, nullptr, named_args);
}

Array callArray(zend_function *func, Args &args, zend_array *named_args) {
    return callArrayImpl(func, args.count(), args.ptr(), named_args);
}

Array callArray(zend_function *func, FixedArgs args, zend_array *named_args) {
    return callArrayImpl(func, args.count(), args.ptr(), named_args);
}

Array callArray(zend_function *func, Array &args, zend_array *named_args) {
    Args owned(args);
    return callArray(func, owned, named_args);
}

Array callArray(zend_function *func, const ArgList &args, zend_array *named_args) {
    Args owned(args);
    return callArray(func, owned, named_args);
}

}  // namespace php
