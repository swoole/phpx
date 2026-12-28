#include "std/hash.h"
#include <cstring>

namespace php::fn {
namespace {
// Put the digest in the upper half of its final hex buffer. Forward expansion
// writes through at most N+i after reading byte N+i; no unread byte is touched.
void finishDigest(zend_string *output, size_t digest_size, bool raw) {
    if (!raw) {
        php_hash_bin2hex(
            ZSTR_VAL(output), reinterpret_cast<const unsigned char *>(ZSTR_VAL(output) + digest_size), digest_size);
    }
    ZSTR_VAL(output)[ZSTR_LEN(output)] = '\0';
}

template <size_t N, typename Context, auto Init, auto Update, auto Final>
String fixedDigest(std::initializer_list<const String *> parts, bool raw) {
    Context context;
    Init(&context, nullptr);
    for (const auto *part : parts) {
        Update(&context, reinterpret_cast<const unsigned char *>(part->data()), part->length());
    }
    unsigned char digest[N];
    Final(digest, &context);
    auto *result = zend_string_alloc(raw ? N : 2 * N, false);
    if (raw) {
        memcpy(ZSTR_VAL(result), digest, N);
    } else {
        php_hash_bin2hex(ZSTR_VAL(result), digest, N);
    }
    ZSTR_VAL(result)[ZSTR_LEN(result)] = '\0';
    return String(result, Ctor::Move);
}
}  // namespace

String md5Parts(std::initializer_list<const String *> parts, bool raw) {
    return fixedDigest<16, PHP_MD5_CTX, PHP_MD5InitArgs, PHP_MD5Update, PHP_MD5Final>(parts, raw);
}
String sha1Parts(std::initializer_list<const String *> parts, bool raw) {
    return fixedDigest<20, PHP_SHA1_CTX, PHP_SHA1InitArgs, PHP_SHA1Update, PHP_SHA1Final>(parts, raw);
}
String hashParts(const String &algorithm, std::initializer_list<String> parts, bool raw) {
    const auto *ops = php_hash_fetch_ops(algorithm.str());
    if (UNEXPECTED(ops == nullptr)) {
        String joined;
        for (const auto &part : parts) {
            joined = concat(joined, part);
        }
        return String(php::detail::callBuiltin(php::detail::Builtin::Hash, VarList{algorithm, joined, Variant(raw)}));
    }
    void *context = php_hash_alloc_context(ops);
    ops->hash_init(context, nullptr);
    for (const auto &part : parts) {
        ops->hash_update(context, reinterpret_cast<const unsigned char *>(part.data()), part.length());
    }
    auto *result = zend_string_safe_alloc(raw ? 1 : 2, ops->digest_size, 0, false);
    ops->hash_final(reinterpret_cast<unsigned char *>(ZSTR_VAL(result) + (raw ? 0 : ops->digest_size)), context);
#if PHP_VERSION_ID >= 80600
    php_hash_free_context(ops, context);
#else
    efree(context);
#endif
    auto output = String(result, Ctor::Move);
    finishDigest(result, ops->digest_size, raw);
    throwErrorIfOccurred();
    return output;
}
}  // namespace php::fn
