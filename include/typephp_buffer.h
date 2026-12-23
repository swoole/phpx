#pragma once

#include <phpx.h>

PHPX_API zend_result typephp_register_buffer_class();
PHPX_API void typephp_unregister_buffer_class();

namespace php::buffer {
PHPX_API Object create();
PHPX_API Object create(const Variant &value);
PHPX_API Int length(const Variant &self);
PHPX_API Int capacity(const Variant &self);
PHPX_API void reserve(const Variant &self, Int size);
PHPX_API void resize(const Variant &self, Int size);
PHPX_API void clear(const Variant &self);
PHPX_API void append(const Variant &self, const String &value);
PHPX_API void write(const Variant &self, Int offset, const String &value);
PHPX_API void write(const Variant &self, Int offset, const String &value, Int length);
PHPX_API String read(const Variant &self, Int offset, Int length);
PHPX_API String toString(const Variant &self);
}  // namespace php::buffer
