#include "std/string.h"
#include <algorithm>
#include <cstring>

namespace php::fn {

Int explodeCount(const String &separator, const String &source, Int limit) {
    // Keep native explode diagnostics, including validation before limit=1.
    if (UNEXPECTED(separator.empty() || source.length() >= static_cast<size_t>(ZEND_LONG_MAX))) {
        return static_cast<Int>(explode(separator, source, limit).count());
    }
    if (limit == 0 || limit == 1) {
        return 1;
    }
    const char *cursor = source.data();
    const char *end = cursor + source.length();
    const size_t width = separator.length();
    Int fields = 1;
    const bool unlimited = limit < 0 || limit >= static_cast<Int>(source.length()) + 1;
    if (width == 1 && unlimited) {
        // A first-match search avoids a counting scan of long unmatched prefixes.
        const auto *first = static_cast<const char *>(memchr(cursor, separator.data()[0], source.length()));
        if (first != nullptr) {
            fields = 2 + std::count(first + 1, end, separator.data()[0]);
        }
    } else {
        while ((limit < 0 || fields < limit) &&
               (cursor = php_memnstr(cursor, separator.data(), width, end)) != nullptr) {
            ++fields;
            cursor += width;
        }
    }
    // fields is in [1, ZEND_LONG_MAX]; adding a negative limit cannot overflow,
    // and handles PHP_INT_MIN without negating it.
    return limit < 0 ? std::max<Int>(fields + limit, 0) : fields;
}

String explodeJoin(const String &glue, const String &separator, const String &source) {
    if (UNEXPECTED(separator.empty())) {
        return implode(glue, explode(separator, source));
    }
    if (zend_string_equals(glue.str(), separator.str()) ||
        php_memnstr(source.data(), separator.data(), separator.length(), source.data() + source.length()) == nullptr) {
        return String(source.str());
    }
    return String(php_str_to_str(
                      source.data(), source.length(), separator.data(), separator.length(), glue.data(), glue.length()),
                  Ctor::Move);
}

}  // namespace php::fn
