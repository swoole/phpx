#include "std/string.h"
#include <cstring>
#include <charconv>
#include <new>

namespace php::fn {
String implodeKeys(const String &glue, Array source) {
    auto *table = source.array();
    const size_t count = zend_hash_num_elements(table);
    if (count == 0) {
        source.unset();
        throwErrorIfOccurred();
        return String();
    }
    struct KeyPart {
        zend_string *string;
        char integer[MAX_LENGTH_OF_LONG + 1];
        unsigned char integer_length;
    };
    if (UNEXPECTED(count > SIZE_MAX / sizeof(KeyPart))) {
        zend_error_noreturn(E_ERROR, "Array size overflow");
    }
    ALLOCA_FLAG(use_heap)
    void *storage = do_alloca(sizeof(KeyPart) * count, use_heap);
    auto *parts = new (storage) KeyPart[count];
    auto *next = parts;
    size_t size = 0;
    zend_ulong index;
    zend_string *key;

    ZEND_HASH_FOREACH_KEY(table, index, key) {
        next->string = key;
        size_t length;
        if (key) {
            length = ZSTR_LEN(key);
        } else {
            const auto written =
                std::to_chars(next->integer, next->integer + sizeof(next->integer), static_cast<Int>(index));
            ZEND_ASSERT(written.ec == std::errc{});
            length = static_cast<size_t>(written.ptr - next->integer);
            next->integer_length = static_cast<unsigned char>(length);
        }
        if (UNEXPECTED(length > ZSTR_MAX_LEN - size)) {
            zend_error_noreturn(E_ERROR, "String size overflow");
        }
        size += length;
        ++next;
    }
    ZEND_HASH_FOREACH_END();
    auto *buffer = zend_string_safe_alloc(count - 1, glue.length(), size, false);
    auto result = String(buffer, Ctor::Move);
    char *output = ZSTR_VAL(buffer) + ZSTR_LEN(buffer);
    *output = '\0';
    size_t remaining = count;
    while (remaining) {
        --next;
        if (next->string) {
            output -= ZSTR_LEN(next->string);
            memcpy(output, ZSTR_VAL(next->string), ZSTR_LEN(next->string));
        } else {
            output -= next->integer_length;
            memcpy(output, next->integer, next->integer_length);
        }
        if (--remaining == 0) {
            break;
        }
        output -= glue.length();
        if (glue.length() == 1) {
            *output = glue.data()[0];
        } else {
            memcpy(output, glue.data(), glue.length());
        }
    }
    free_alloca(storage, use_heap);
    // array_keys drops its source before implode returns. Keep the result
    // unpublished through destructors and propagate their pending exceptions.
    source.unset();
    throwErrorIfOccurred();
    return result;
}
}  // namespace php::fn
