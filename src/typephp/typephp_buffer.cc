#include "typephp_buffer.h"

#include <algorithm>
#include <cstring>
#include <ext/spl/spl_exceptions.h>

namespace {
// Both handlers locate Stream at the same offset relative to zend_object.
// Only a writer owns spare capacity.
struct Stream {
    zend_string *data;
    size_t position;
    zend_object object;
};

struct Writer {
    size_t capacity;
    Stream stream;
};

zend_class_entry *reader_ce = nullptr;
zend_class_entry *writer_ce = nullptr;
zend_object_handlers reader_handlers, writer_handlers;
unsigned registrations = 0;
constexpr size_t max_size = ZSTR_MAX_LEN < static_cast<size_t>(ZEND_LONG_MAX) ? ZSTR_MAX_LEN : ZEND_LONG_MAX;

Stream *stream(zend_object *obj) {
    return reinterpret_cast<Stream *>(reinterpret_cast<char *>(obj) - XtOffsetOf(Stream, object));
}

Writer *writer(Stream *b) {
    ZEND_ASSERT(b->object.ce == writer_ce);
    return reinterpret_cast<Writer *>(reinterpret_cast<char *>(b) - XtOffsetOf(Writer, stream));
}

zend_object *allocate(zend_class_entry *ce) {
    Stream *b;
    if (ce == writer_ce) {
        auto *w = static_cast<Writer *>(zend_object_alloc(sizeof(Writer), ce));
        w->capacity = 0;
        b = &w->stream;
    } else {
        b = static_cast<Stream *>(zend_object_alloc(sizeof(Stream), ce));
    }
    zend_object_std_init(&b->object, ce);
    object_properties_init(&b->object, ce);
    b->data = ZSTR_EMPTY_ALLOC();
    b->position = 0;
    return &b->object;
}

void release(zend_object *obj) {
    zend_string_release(stream(obj)->data);
    zend_object_std_dtor(obj);
}

zend_object *duplicate(zend_object *obj) {
    auto *b = stream(obj);
    auto *copy = stream(allocate(obj->ce));
    copy->data = zend_string_copy(b->data);
    copy->position = b->position;
    if (obj->ce == writer_ce) {
        writer(copy)->capacity = writer(b)->capacity;
    }
    zend_objects_clone_members(&copy->object, obj);
    return &copy->object;
}

void moveCursor(Stream *b, zend_long offset, zend_long whence) {
    size_t end = ZSTR_LEN(b->data);
    size_t base;
    switch (whence) {
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = b->position;
        break;
    case SEEK_END:
        base = end;
        break;
    default:
        zend_value_error("Invalid buffer seek origin");
        return;
    }
    const size_t limit = b->object.ce == reader_ce ? end : max_size;
    if (offset < -static_cast<zend_long>(base) || offset > static_cast<zend_long>(limit - base)) {
        zend_value_error("Buffer seek is out of range");
        return;
    }
    b->position = static_cast<size_t>(static_cast<zend_long>(base) + offset);
}

const char *take(Stream *b, size_t count) {
    if (UNEXPECTED(count > ZSTR_LEN(b->data) - b->position)) {
        zend_throw_exception(spl_ce_UnderflowException, "Not enough bytes in ReadBuffer", 0);
        return nullptr;
    }
    const char *p = ZSTR_VAL(b->data) + b->position;
    b->position += count;
    return p;
}

zend_string *readString(Stream *b, zend_long length) {
    if (length < 0) {
        zend_value_error("Buffer read length must be non-negative");
        return nullptr;
    }
    size_t count = static_cast<size_t>(length);
    const char *p = take(b, count);
    if (!p) {
        return nullptr;
    }
    return count == ZSTR_LEN(b->data) ? zend_string_copy(b->data) : zend_string_init(p, count, false);
}

bool shared(zend_string *s) {
    return ZSTR_IS_INTERNED(s) || GC_REFCOUNT(s) != 1 || (GC_FLAGS(s) & IS_STR_PERSISTENT);
}

void commit(Stream *b, size_t length) {
    ZSTR_LEN(b->data) = length;
    ZSTR_VAL(b->data)[length] = '\0';
}

void writable(Stream *b, size_t required, bool exact = false) {
    auto *w = writer(b);
    auto *old = b->data;
    size_t len = ZSTR_LEN(old);
    size_t capacity = w->capacity;
    if (required > capacity) {
        capacity = exact ? required : std::max(required, capacity + std::min(max_size - capacity, capacity / 2 + 16));
    }
    if (shared(old)) {
        b->data = zend_string_alloc(capacity, false);
        memcpy(ZSTR_VAL(b->data), ZSTR_VAL(old), len);
        zend_string_release(old);
    } else if (capacity != w->capacity) {
        b->data = zend_string_realloc(old, capacity, false);
    } else {
        zend_string_forget_hash_val(old);
    }
    w->capacity = capacity;
    commit(b, len);
}

void reserveBytes(Stream *b, zend_long size) {
    if (size < 0 || static_cast<size_t>(size) > max_size) {
        zend_value_error("Buffer capacity is out of range");
    } else if (static_cast<size_t>(size) > writer(b)->capacity) {
        writable(b, size, true);
    }
}

void clearBytes(Stream *b) {
    b->position = 0;
    const size_t capacity = writer(b)->capacity;
    if (capacity == 0) {
        return;
    }
    if (shared(b->data)) {
        // Detach without copying the bytes being discarded.
        auto *old = b->data;
        b->data = zend_string_alloc(capacity, false);
        zend_string_release(old);
    } else {
        zend_string_forget_hash_val(b->data);
    }
    commit(b, 0);
}

// Only a non-empty write materializes a gap left by seek().
char *put(Stream *b, size_t count) {
    size_t start = b->position;
    if (UNEXPECTED(count > max_size - start)) {
        zend_value_error("Buffer write exceeds maximum length");
        return nullptr;
    }
    size_t len = ZSTR_LEN(b->data);
    size_t end = start + count;
    writable(b, end);
    auto *dest = ZSTR_VAL(b->data);
    if (start > len) {
        memset(dest + len, 0, start - len);
    }
    commit(b, std::max(len, end));
    b->position = end;
    return dest + start;
}

void writeString(Stream *b, zend_string *value) {
    size_t count = ZSTR_LEN(value);
    if (!count) {
        return;
    }
    // Keep an aliased snapshot alive across separation and growth.
    bool alias = value == b->data;
    if (alias) {
        zend_string_addref(value);
    }
    if (char *dest = put(b, count)) {
        memcpy(dest, ZSTR_VAL(value), count);
    }
    if (alias) {
        zend_string_release(value);
    }
}

void fillBytes(Stream *b, zend_long value, zend_long length) {
    if (!php::buffer::detail::fits<uint8_t>(value) || length < 0) {
        zend_value_error("Buffer fill requires a byte in 0..255 and a non-negative length");
        return;
    }
    if (length) {
        if (char *dest = put(b, length)) {
            memset(dest, static_cast<int>(value), length);
        }
    }
}

ZEND_BEGIN_ARG_INFO_EX(no_args, 0, 0, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(size_info, 0, 0, IS_LONG, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(string_info, 0, 0, IS_STRING, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(void_info, 0, 0, IS_VOID, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(eof_info, 0, 0, _IS_BOOL, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(seek_info, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, offset, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, whence, IS_LONG, 0, "SEEK_SET")
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(reserve_info, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, size, IS_LONG, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(write_bytes_info, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, data, IS_STRING, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(write_byte_info, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, value, IS_LONG, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(fill_info, 0, 2, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, value, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO(0, length, IS_LONG, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(read_bytes_info, 0, 0, IS_STRING, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, length, IS_LONG, 1, "null")
ZEND_END_ARG_INFO()

PHP_METHOD(TypePhpBuffer, __construct) {
    zend_throw_error(nullptr, "Use std::readBuffer($str) or std::writeBuffer() to create a buffer");
}
PHP_METHOD(TypePhpBuffer, length) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_LONG(ZSTR_LEN(stream(Z_OBJ_P(ZEND_THIS))->data));
}
PHP_METHOD(TypePhpBuffer, tell) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_LONG(stream(Z_OBJ_P(ZEND_THIS))->position);
}
PHP_METHOD(TypePhpBuffer, rewind) {
    ZEND_PARSE_PARAMETERS_NONE();
    stream(Z_OBJ_P(ZEND_THIS))->position = 0;
}
PHP_METHOD(TypePhpBuffer, seek) {
    zend_long offset, whence = SEEK_SET;
    ZEND_PARSE_PARAMETERS_START(1, 2)
        Z_PARAM_LONG(offset)
        Z_PARAM_OPTIONAL
        Z_PARAM_LONG(whence)
    ZEND_PARSE_PARAMETERS_END();
    moveCursor(stream(Z_OBJ_P(ZEND_THIS)), offset, whence);
}
PHP_METHOD(TypePhpBuffer, toString) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_STR_COPY(stream(Z_OBJ_P(ZEND_THIS))->data);
}
PHP_METHOD(TypePhpBuffer, remaining) {
    ZEND_PARSE_PARAMETERS_NONE();
    auto *b = stream(Z_OBJ_P(ZEND_THIS));
    RETURN_LONG(ZSTR_LEN(b->data) - b->position);
}
PHP_METHOD(TypePhpBuffer, eof) {
    ZEND_PARSE_PARAMETERS_NONE();
    auto *b = stream(Z_OBJ_P(ZEND_THIS));
    RETURN_BOOL(b->position == ZSTR_LEN(b->data));
}
PHP_METHOD(TypePhpBuffer, readBytes) {
    zend_long length = 0;
    bool all = true;
    ZEND_PARSE_PARAMETERS_START(0, 1)
        Z_PARAM_OPTIONAL
        Z_PARAM_LONG_OR_NULL(length, all)
    ZEND_PARSE_PARAMETERS_END();
    auto *b = stream(Z_OBJ_P(ZEND_THIS));
    auto *str = readString(b, all ? static_cast<zend_long>(ZSTR_LEN(b->data) - b->position) : length);
    if (str) {
        RETURN_STR(str);
    }
}
PHP_METHOD(TypePhpBuffer, readByte) {
    ZEND_PARSE_PARAMETERS_NONE();
    if (const char *p = take(stream(Z_OBJ_P(ZEND_THIS)), 1)) {
        RETURN_LONG(static_cast<unsigned char>(*p));
    }
}
PHP_METHOD(TypePhpBuffer, capacity) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_LONG(writer(stream(Z_OBJ_P(ZEND_THIS)))->capacity);
}
PHP_METHOD(TypePhpBuffer, clear) {
    ZEND_PARSE_PARAMETERS_NONE();
    clearBytes(stream(Z_OBJ_P(ZEND_THIS)));
}
PHP_METHOD(TypePhpBuffer, reserve) {
    zend_long size;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_LONG(size)
    ZEND_PARSE_PARAMETERS_END();
    reserveBytes(stream(Z_OBJ_P(ZEND_THIS)), size);
}
PHP_METHOD(TypePhpBuffer, writeBytes) {
    zend_string *data;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_STR(data)
    ZEND_PARSE_PARAMETERS_END();
    writeString(stream(Z_OBJ_P(ZEND_THIS)), data);
}
PHP_METHOD(TypePhpBuffer, writeByte) {
    zend_long value;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_LONG(value)
    ZEND_PARSE_PARAMETERS_END();
    fillBytes(stream(Z_OBJ_P(ZEND_THIS)), value, 1);
}
PHP_METHOD(TypePhpBuffer, fill) {
    zend_long value, length;
    ZEND_PARSE_PARAMETERS_START(2, 2)
        Z_PARAM_LONG(value)
        Z_PARAM_LONG(length)
    ZEND_PARSE_PARAMETERS_END();
    fillBytes(stream(Z_OBJ_P(ZEND_THIS)), value, length);
}

const zend_function_entry reader_methods[] = {
    PHP_ME(TypePhpBuffer, __construct, no_args, ZEND_ACC_PRIVATE)
    PHP_ME(TypePhpBuffer, length, size_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, tell, size_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, seek, seek_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, rewind, void_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, toString, string_info, ZEND_ACC_PUBLIC)
    PHP_MALIAS(TypePhpBuffer, __toString, toString, string_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, remaining, size_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, eof, eof_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, readByte, size_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, readBytes, read_bytes_info, ZEND_ACC_PUBLIC)
    PHP_FE_END
};

const zend_function_entry writer_methods[] = {
    PHP_ME(TypePhpBuffer, __construct, no_args, ZEND_ACC_PRIVATE)
    PHP_ME(TypePhpBuffer, length, size_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, tell, size_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, seek, seek_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, rewind, void_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, toString, string_info, ZEND_ACC_PUBLIC)
    PHP_MALIAS(TypePhpBuffer, __toString, toString, string_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, capacity, size_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, clear, void_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, reserve, reserve_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, writeByte, write_byte_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, writeBytes, write_bytes_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, fill, fill_info, ZEND_ACC_PUBLIC)
    PHP_FE_END
};

zend_class_entry *registerStream(const char *name, const zend_function_entry *methods, zend_object_handlers &handlers,
                                 size_t offset) {
    zend_class_entry ce;
    INIT_CLASS_ENTRY_EX(ce, name, strlen(name), methods);
    auto *result = zend_register_internal_class_with_flags(
        &ce, nullptr, ZEND_ACC_FINAL | ZEND_ACC_NO_DYNAMIC_PROPERTIES | ZEND_ACC_NOT_SERIALIZABLE);
    handlers = *zend_get_std_object_handlers();
    handlers.offset = offset;
    handlers.free_obj = release;
    handlers.clone_obj = duplicate;
    handlers.compare = zend_objects_not_comparable;
    result->create_object = allocate;
    result->default_object_handlers = &handlers;
    return result;
}

Stream *checked(const php::Variant &self, zend_class_entry *expected = nullptr) {
    if (!self.isObject() || (expected ? self.ce() != expected : self.ce() != reader_ce && self.ce() != writer_ce)) {
        php::throwError("Invalid buffer receiver");
    }
    return stream(self.object());
}
}  // namespace

zend_result typephp_register_buffer_class() {
    if (registrations) {
        ++registrations;
        return SUCCESS;
    }
    for (const char *name : {"readbuffer", "writebuffer"}) {
        if (zend_hash_str_exists(CG(class_table), name, strlen(name))) {
            zend_error(E_WARNING, "Cannot register %s: class already exists", name);
            return FAILURE;
        }
    }
    reader_ce = registerStream("ReadBuffer", reader_methods, reader_handlers, XtOffsetOf(Stream, object));
    writer_ce = registerStream("WriteBuffer", writer_methods, writer_handlers,
                               XtOffsetOf(Writer, stream) + XtOffsetOf(Stream, object));
    ++registrations;
    return SUCCESS;
}

void typephp_unregister_buffer_class() {
    if (registrations && --registrations == 0) {
        reader_ce = writer_ce = nullptr;
    }
}

namespace php::buffer {
Object createWriter() {
    return Object(allocate(writer_ce), Ctor::Move);
}
Object createWriter(Int capacity) {
    auto result = createWriter();
    reserveBytes(stream(result.object()), capacity);
    throwErrorIfOccurred();
    return result;
}
Object createWriter(const Variant &capacity) {
    if (!capacity.isInt()) {
        throwExceptionEx(zend_ce_type_error, 0, "std::writeBuffer() expects an integer capacity");
    }
    return createWriter(Z_LVAL_P(capacity.unwrap_ptr()));
}
Object createReader(const Variant &value) {
    if (!value.isString()) {
        throwExceptionEx(zend_ce_type_error, 0, "std::readBuffer() expects a string");
    }
    auto *b = stream(allocate(reader_ce));
    b->data = zend_string_copy(Z_STR_P(value.unwrap_ptr()));
    return Object(&b->object, Ctor::Move);
}
Int length(const Variant &self) {
    return ZSTR_LEN(checked(self)->data);
}
Int capacity(const Variant &self) {
    return writer(checked(self, writer_ce))->capacity;
}
String toString(const Variant &self) {
    return String(zend_string_copy(checked(self)->data), Ctor::Move);
}
void clear(const Variant &self) {
    clearBytes(checked(self, writer_ce));
}
void reserve(const Variant &self, Int size) {
    reserveBytes(checked(self, writer_ce), size);
    throwErrorIfOccurred();
}
void seek(const Variant &self, Int offset, Int whence) {
    moveCursor(checked(self), offset, whence);
    throwErrorIfOccurred();
}
Int tell(const Variant &self) {
    return checked(self)->position;
}
void rewind(const Variant &self) {
    checked(self)->position = 0;
}
Int remaining(const Variant &self) {
    auto *b = checked(self, reader_ce);
    return ZSTR_LEN(b->data) - b->position;
}
bool eof(const Variant &self) {
    return remaining(self) == 0;
}
String readBytes(const Variant &self) {
    auto *b = checked(self, reader_ce);
    return String(readString(b, ZSTR_LEN(b->data) - b->position), Ctor::Move);
}
String readBytes(const Variant &self, Int length) {
    auto *str = readString(checked(self, reader_ce), length);
    throwErrorIfOccurred();
    return String(str, Ctor::Move);
}
void writeBytes(const Variant &self, const String &data) {
    writeString(checked(self, writer_ce), data.str());
    throwErrorIfOccurred();
}
void fill(const Variant &self, Int value, Int length) {
    fillBytes(checked(self, writer_ce), value, length);
    throwErrorIfOccurred();
}
const char *detail::readField(const Variant &self, size_t width) {
    auto *p = take(checked(self, reader_ce), width);
    throwErrorIfOccurred();
    return p;
}
char *detail::writeField(const Variant &self, size_t width) {
    auto *p = put(checked(self, writer_ce), width);
    throwErrorIfOccurred();
    return p;
}
}  // namespace php::buffer
