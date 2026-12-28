/*
  +----------------------------------------------------------------------+
  | AOT Stdlib - PHP hash wrappers                                       |
  +----------------------------------------------------------------------+
*/

#pragma once

#include "phpx.h"

extern "C" {
#include "ext/standard/md5.h"
#include "ext/standard/sha1.h"
#include "ext/hash/php_hash.h"
}


namespace php::fn {

inline String bin2hex(const String &input) {
    const size_t size = input.length();
    auto *output = zend_string_safe_alloc(2, size, 0, false);
    const auto *bytes = reinterpret_cast<const unsigned char *>(input.data());
#if PHP_VERSION_ID >= 80600
    zend_bin2hex(ZSTR_VAL(output), bytes, size);
#else
    php_hash_bin2hex(ZSTR_VAL(output), bytes, size);
#endif
    ZSTR_VAL(output)[ZSTR_LEN(output)] = '\0';
    return String(output, Ctor::Move);
}

Variant md5(const String &value, bool raw_output = false);
Variant sha1(const String &value, bool raw_output = false);
Variant hash(const String &algo, const String &data, bool raw_output = false);

PHPX_API String md5Parts(std::initializer_list<const String *> parts, bool raw_output = false);
PHPX_API String sha1Parts(std::initializer_list<const String *> parts, bool raw_output = false);
PHPX_API String hashParts(const String &algorithm, std::initializer_list<String> parts, bool raw_output = false);

}  // namespace php::fn
