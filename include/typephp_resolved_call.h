#pragma once

#include "phpx.h"

namespace typephp_detail {

/** Owns a resolved method and receiver across argument evaluation. */
class ResolvedMethodCall final {
    zend_fcall_info_cache cache_{};
    php::Variant method_;

    php::Variant invoke(uint32_t count, zval *params, zend_array *named_args);
    php::Variant callImpl(uint32_t count, zval *params, zend_array *named_args);

  public:
    PHPX_API ResolvedMethodCall();
    ResolvedMethodCall(const ResolvedMethodCall &) = delete;
    ResolvedMethodCall &operator=(const ResolvedMethodCall &) = delete;
    PHPX_API ResolvedMethodCall(ResolvedMethodCall &&other) noexcept;
    ResolvedMethodCall &operator=(ResolvedMethodCall &&) = delete;
    PHPX_API ~ResolvedMethodCall();

    PHPX_API void reset() noexcept;
    PHPX_API void resolveLateStatic(zend_class_entry *lookup_class,
                                    const php::Variant &method,
                                    zend_function *caller,
                                    const php::Object &this_);

    PHPX_API php::Variant call();
    PHPX_API php::Variant call(php::Args &args, zend_array *named_args = nullptr);
    PHPX_API php::Variant call(php::FixedArgs args, zend_array *named_args = nullptr);
    PHPX_API php::Variant call(php::Array &args, zend_array *named_args = nullptr);
    PHPX_API php::Variant call(const php::ArgList &args, zend_array *named_args = nullptr);
};

}  // namespace typephp_detail

PHPX_API typephp_detail::ResolvedMethodCall typephp_resolve_late_static_method(zend_class_entry *lookup_class,
                                                                               const php::Variant &method,
                                                                               zend_function *caller,
                                                                               const php::Object &this_);
