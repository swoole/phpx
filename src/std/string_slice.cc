#include "std/string.h"
#include "std/string_span.h"

namespace php::fn {
String substrReplace(
    const String &search, const String &replacement, const String &source, Int offset, std::optional<Int> length) {
    const auto span = detail::substringSpan(source.str(), offset, length);
    if (search.empty()) {
        if (span.length == source.length()) {
            return source;
        }
        return String(zend_string_init(span.data, span.length, false), Ctor::Move);
    }
    return String(php_str_to_str(
                      span.data, span.length, search.data(), search.length(), replacement.data(), replacement.length()),
                  Ctor::Move);
}
}  // namespace php::fn
