#include "std/pack.h"
#include <climits>

namespace php::binary {

String allocate(size_t size, size_t tail) {
    if (UNEXPECTED(size > ZSTR_MAX_LEN || tail > ZSTR_MAX_LEN - size)) {
        zend_error_noreturn(E_ERROR, "Integer overflow in memory allocation");
    }
    auto *result = zend_string_alloc(size + tail, false);
    ZSTR_VAL(result)[size + tail] = '\0';
    return String(result, Ctor::Move);
}

String allocateSegments(std::initializer_list<size_t> sizes) {
    size_t total = 0;
    for (auto size : sizes) {
        if (UNEXPECTED(size > ZSTR_MAX_LEN - total)) {
            zend_error_noreturn(E_ERROR, "Integer overflow in memory allocation");
        }
        total += size;
    }
    return allocate(total);
}

size_t checkedSize(size_t position, size_t amount, char code) {
    if (UNEXPECTED(position > INT_MAX || amount > INT_MAX - position)) {
        throwExceptionEx(zend_ce_value_error, 0, "Type %c: integer overflow in format string", code);
        return 0;
    }
    return position + amount;
}

size_t packBack(size_t position, size_t amount) {
    if (UNEXPECTED(amount > position)) {
        zend_error(E_WARNING, "pack(): Type X: outside of string");
        throwErrorIfOccurred();
        return 0;
    }
    return position - amount;
}

void finish(String &output, size_t length) {
    ZSTR_LEN(output.str()) = length;
    ZSTR_VAL(output.str())[length] = '\0';
}

template <bool High>
static size_t writeHex(char *output, size_t count, const String &input) {
    if (UNEXPECTED(count > input.length())) {
        zend_error(E_WARNING, "pack(): Type %c: not enough characters in string", High ? 'H' : 'h');
        throwErrorIfOccurred();
        count = input.length();
    }
    for (size_t i = 0; i < count; ++i) {
        unsigned char digit = input.data()[i];
        if (digit >= '0' && digit <= '9') { digit -= '0'; }
        else if (digit >= 'a' && digit <= 'f') { digit -= 'a' - 10; }
        else if (digit >= 'A' && digit <= 'F') { digit -= 'A' - 10; }
        else {
            zend_error(E_WARNING, "pack(): Type %c: illegal hex digit %c", High ? 'H' : 'h', digit);
            throwErrorIfOccurred();
            digit = 0;
        }
        if ((i & 1) == 0) { output[i / 2] = 0; }
        output[i / 2] |= digit << (((i & 1) == 0) == High ? 4 : 0);
    }
    return (count + 1) / 2;
}

size_t writeHexHigh(char *output, size_t count, const String &input) { return writeHex<true>(output, count, input); }
size_t writeHexLow(char *output, size_t count, const String &input) { return writeHex<false>(output, count, input); }

String numberedKey(const String &prefix, size_t index) {
    char digits[MAX_LENGTH_OF_LONG + 1];
    char *end = digits + sizeof(digits) - 1;
    char *start = zend_print_ulong_to_buf(end, index);
    return String(zend_string_concat2(prefix.data(), prefix.length(), start, end - start), Ctor::Move);
}

Reader::Reader(const String &input, Int offset) : input_(input), base_(static_cast<size_t>(offset)) {
    if (UNEXPECTED(offset < 0 || base_ > input.length())) {
        throwException(zend_ce_value_error, "unpack(): Argument #3 ($offset) must be contained in argument #2 ($data)");
    }
}

bool Reader::rangeError(char code) const {
    zend_error(E_WARNING, "unpack(): Type %c: integer overflow", code);
    throwErrorIfOccurred();
    return false;
}

bool Reader::need(size_t width, char code, bool bounded) const {
    if (bounded && !range(width, code)) { return false; }
    if (EXPECTED(width <= remaining())) { return true; }
    zend_error(E_WARNING,
               "unpack(): Type %c: not enough input values, need %zu values but only " ZEND_LONG_FMT " %s provided",
               code, width, static_cast<Int>(remaining()), remaining() == 1 ? "was" : "were");
    throwErrorIfOccurred();
    return false;
}

bool Reader::skip(size_t count, bool star) {
    const auto available = std::min(count, remaining());
    if (available && (position_ > INT_MAX || available - 1 > INT_MAX - position_)) { return rangeError('x'); }
    advance(available);
    if (count > available) { return need(1, 'x'); }
    return !star || range(1, 'x');
}

void Reader::seek(size_t offset) {
    if (offset <= input_.length() - base_) { position_ = offset; return; }
    zend_error(E_WARNING, "unpack(): Type @: outside of string");
    throwErrorIfOccurred();
}

String Reader::text(size_t count, char mode) {
    const auto *bytes = current();
    advance(count);
    size_t length = count;
    if (mode == 'A') {
        while (length && (bytes[length - 1] == '\0' || bytes[length - 1] == ' ' || bytes[length - 1] == '\t'
                          || bytes[length - 1] == '\n' || bytes[length - 1] == '\r')) { --length; }
    } else if (mode == 'Z') {
        const auto *zero = static_cast<const char *>(memchr(bytes, '\0', length));
        if (zero) { length = zero - bytes; }
    }
    return String(bytes, length);
}

String Reader::hex(size_t nibbles, bool high) {
    constexpr char digits[] = "0123456789abcdef";
    auto result = allocate(nibbles);
    auto *bytes = ZSTR_VAL(result.str());
    for (size_t i = 0; i < nibbles; ++i) {
        const auto value = static_cast<unsigned char>(current()[i / 2]);
        bytes[i] = digits[(value >> ((((i & 1) == 0) == high) ? 4 : 0)) & 15];
    }
    advance((nibbles + 1) / 2);
    return result;
}

}  // namespace php::binary
