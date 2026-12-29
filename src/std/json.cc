#ifdef PHPX_HAVE_SIMDJSON
#include <simdjson.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#endif
#endif

#include "std/json.h"

namespace php::fn::detail {
#ifdef PHPX_HAVE_SIMDJSON
namespace {
// Reuse small buffers. For medium documents, ordinary heap allocation is
// faster than repeatedly mapping and faulting in fresh pages.
constexpr size_t maxCachedInput = 256 * 1024;
constexpr size_t largeInputThreshold = 2 * 1024 * 1024;
constexpr int maxContainers = 128;

// On success the caller owns dst. On failure destroy every partial container
// here before Zend retries. Only scalars, fresh arrays and stdClass instances
// can be destroyed. None has user-defined destructors.
template <bool Associative>
bool materialize(simdjson::dom::element src, zval *dst, int remaining) {
    using simdjson::dom::element_type;
    switch (src.type()) {
    case element_type::ARRAY: {
        if (remaining == 0) {
            return false;
        }
        const auto list = src.get_array().value_unsafe();
        if (list.size() == 0) {
            ZVAL_EMPTY_ARRAY(dst);
            return true;
        }
        array_init_size(dst, list.size());
        for (auto item : list) {
            zval child;
            if (!materialize<Associative>(item, &child, remaining - 1)) {
                zval_ptr_dtor(dst);
                ZVAL_NULL(dst);
                return false;
            }
            zend_hash_next_index_insert(Z_ARRVAL_P(dst), &child);
        }
        return true;
    }
    case element_type::OBJECT: {
        if (remaining == 0) {
            return false;
        }
        const auto fields = src.get_object().value_unsafe();
        // Duplicate keys overwrite previous values. Avoid reserving an entire
        // large object when it may have only a handful of distinct keys.
        const auto reserve = static_cast<uint32_t>(std::min<size_t>(fields.size(), 4096));
        HashTable *properties;
        if constexpr (Associative) {
            if (!reserve) {
                ZVAL_EMPTY_ARRAY(dst);
                return true;
            }
            array_init_size(dst, reserve);
            properties = Z_ARRVAL_P(dst);
        } else {
            object_init(dst);
            if (!reserve) {
                return true;
            }
            // A fresh stdClass has only dynamic properties and no setter hooks.
            properties = zend_std_get_properties(Z_OBJ_P(dst));
            if (reserve > HT_MIN_SIZE) {
                zend_hash_extend(properties, reserve, false);
            }
        }
        for (auto field : fields) {
            const auto key = field.key;
            // Zend rejects property names starting with NUL, but accepts
            // empty names and embedded NULs. Let Zend report the exact error.
            zval child;
            if ((!Associative && !key.empty() && key.front() == '\0') ||
                !materialize<Associative>(field.value, &child, remaining - 1)) {
                zval_ptr_dtor(dst);
                ZVAL_NULL(dst);
                return false;
            }
            // Only array keys undergo PHP's numeric-string conversion.
            if constexpr (Associative) {
                zend_symtable_str_update(properties, key.data(), key.size(), &child);
            } else {
                zend_hash_str_update(properties, key.data(), key.size(), &child);
            }
        }
        return true;
    }
    case element_type::STRING: {
        auto text = src.get_string().value_unsafe();
        ZVAL_STRINGL(dst, text.data(), text.size());
        return true;
    }
    case element_type::INT64:
        ZVAL_LONG(dst, src.get_int64().value_unsafe());
        return true;
    case element_type::DOUBLE: {
        const double value = src.get_double().value_unsafe();
        if (!std::isfinite(value)) {
            return false;
        }
        ZVAL_DOUBLE(dst, value);
        return true;
    }
    case element_type::BOOL:
        ZVAL_BOOL(dst, src.get_bool().value_unsafe());
        return true;
    case element_type::NULL_VALUE:
        ZVAL_NULL(dst);
        return true;
    default:
        // In particular, integers beyond ZEND_LONG_MAX need Zend's conversion.
        return false;
    }
}
// simdjson reserves space for the worst case even for sparse documents.
// Budget its three large buffers against the remaining PHP memory allowance.
// Use anonymous mappings where available so freeing a document releases its
// pages instead of leaving a large allocation in the system heap.
void *allocateBuffer(void *context, size_t size) noexcept {
    auto &available = *static_cast<size_t *>(context);
    if (size > available) {
        return nullptr;
    }
#ifdef MAP_ANONYMOUS
    void *ptr = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ptr == MAP_FAILED) {
        return nullptr;
    }
#else
    void *ptr = std::malloc(size);
    if (!ptr) {
        return nullptr;
    }
#endif
    available -= size;
    return ptr;
}

void releaseBuffer(void *context, void *ptr, size_t size) noexcept {
#ifdef MAP_ANONYMOUS
    munmap(ptr, size);
#else
    std::free(ptr);
#endif
    *static_cast<size_t *>(context) += size;
}

bool decodeLarge(zval *result, const char *input, size_t length, int remaining, bool associative) {
    size_t available = SIZE_MAX;
    if (PG(memory_limit) >= 0) {
        const size_t limit = static_cast<size_t>(PG(memory_limit));
        const size_t used = zend_memory_usage(true);
        if (used >= limit) {
            return false;
        }
        available = limit - used;
    }

    bool success = false;
    bool bailedOut = false;
    {
        const simdjson::buffer_allocator buffers{allocateBuffer, releaseBuffer, &available};
        simdjson::dom::document document;
        simdjson::dom::element root;
        {
            // Read the exact Zend string span without a padded copy. Destroy
            // the parser and its structural indexes before allocating zvals.
            simdjson::dom::parser parser;
            parser.set_allocator(&buffers);
            const auto *bytes = reinterpret_cast<const uint8_t *>(input);
            if (parser.parse_into_document_unpadded(document, bytes, length).get(root)) {
                return false;
            }
        }

        // A Zend memory-limit bailout skips C++ destructors. Release the
        // document before forwarding it to the enclosing request.
        zend_try {
            success = associative ? materialize<true>(root, result, remaining)
                                  : materialize<false>(root, result, remaining);
        }
        zend_catch {
            bailedOut = true;
        }
        zend_end_try();
    }
    if (bailedOut) {
        zend_bailout();
    }
    return success;
}
}  // namespace
#endif

bool tryDecodeJson(zval *result, const char *input, size_t length, int depth, bool associative) {
#ifdef PHPX_HAVE_SIMDJSON
    // simdjson accepts a leading UTF-8 BOM, while json_decode rejects it.
    if (length == 0 || length > simdjson::SIMDJSON_MAXSIZE_BYTES || depth < 1 ||
        (length >= 3 && memcmp(input, "\xef\xbb\xbf", 3) == 0)) {
        return false;
    }
    const int remaining = std::min<int>(depth - 1, maxContainers);
    if (length >= largeInputThreshold) {
        return decodeLarge(result, input, length, remaining, associative);
    }
    static thread_local simdjson::dom::parser parser(largeInputThreshold);
    simdjson::dom::element root;
    const bool success = !parser.parse(input, length, true).get(root) &&
                         (associative ? materialize<true>(root, result, remaining)
                                      : materialize<false>(root, result, remaining));
    if (length > maxCachedInput) {
        parser = simdjson::dom::parser(largeInputThreshold);
    }
    return success;
#else
    (void) result;
    (void) input;
    (void) length;
    (void) depth;
    (void) associative;
    return false;
#endif
}
}  // namespace php::fn::detail
