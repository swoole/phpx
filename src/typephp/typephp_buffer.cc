#include "typephp_buffer.h"

#include <algorithm>
#include <cstring>
#include <ext/spl/spl_exceptions.h>

namespace {
// Both handlers locate Stream at the same offset relative to zend_object.
struct Stream {
    zend_string *data;
    size_t position;
    zend_object object;
};

struct Reader {
    size_t offset;
    size_t length;
    Stream stream;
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

Reader *reader(Stream *b) {
    ZEND_ASSERT(b->object.ce == reader_ce);
    return reinterpret_cast<Reader *>(reinterpret_cast<char *>(b) - XtOffsetOf(Reader, stream));
}

size_t lengthOf(Stream *b) {
    return b->object.ce == reader_ce ? reader(b)->length : ZSTR_LEN(b->data);
}

zend_string *snapshot(Stream *b) {
    size_t length = lengthOf(b);
    if (length == ZSTR_LEN(b->data)) {
        return zend_string_copy(b->data);
    }
    return zend_string_init(ZSTR_VAL(b->data) + reader(b)->offset, length, false);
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
        auto *r = static_cast<Reader *>(zend_object_alloc(sizeof(Reader), ce));
        r->offset = r->length = 0;
        b = &r->stream;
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
    } else {
        reader(copy)->offset = reader(b)->offset;
        reader(copy)->length = reader(b)->length;
    }
    zend_objects_clone_members(&copy->object, obj);
    return &copy->object;
}

void moveCursor(Stream *b, zend_long offset, zend_long whence) {
    size_t end = lengthOf(b);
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
    if (UNEXPECTED(count > reader(b)->length - b->position)) {
        zend_throw_exception(spl_ce_UnderflowException, "Not enough bytes in Std\\ReadBuffer", 0);
        return nullptr;
    }
    const char *p = ZSTR_VAL(b->data) + reader(b)->offset + b->position;
    b->position += count;
    return p;
}

const char *takeBytes(Stream *b, zend_long length) {
    if (length < 0) {
        zend_value_error("Buffer read length must be non-negative");
        return nullptr;
    }
    return take(b, static_cast<size_t>(length));
}

zend_object *sliceBytes(Stream *b, zend_long length) {
    const size_t start = reader(b)->offset + b->position;
    if (!takeBytes(b, length)) {
        return nullptr;
    }
    auto *view = stream(allocate(reader_ce));
    view->data = zend_string_copy(b->data);
    reader(view)->offset = start;
    reader(view)->length = length;
    return &view->object;
}

zend_string *readString(Stream *b, zend_long length) {
    const char *p = takeBytes(b, length);
    if (!p) {
        return nullptr;
    }
    const size_t count = static_cast<size_t>(length);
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

void truncateBytes(Stream *b, zend_long length) {
    if (length < 0 || static_cast<size_t>(length) > ZSTR_LEN(b->data)) {
        zend_value_error("Buffer truncation length is out of range");
        return;
    }
    const size_t keep = static_cast<size_t>(length);
    b->position = std::min(b->position, keep);
    const size_t capacity = writer(b)->capacity;
    if (capacity == 0 || (keep && keep == ZSTR_LEN(b->data))) {
        return;
    }
    if (shared(b->data)) {
        // Only the retained prefix needs to survive separation.
        auto *old = b->data;
        b->data = zend_string_alloc(capacity, false);
        if (keep) {
            memcpy(ZSTR_VAL(b->data), ZSTR_VAL(old), keep);
        }
        zend_string_release(old);
    } else {
        zend_string_forget_hash_val(b->data);
    }
    commit(b, keep);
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
ZEND_BEGIN_ARG_WITH_RETURN_OBJ_INFO_EX(slice_info, 0, 1, Std\\ReadBuffer, 0)
    ZEND_ARG_TYPE_INFO(0, length, IS_LONG, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(truncate_info, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, length, IS_LONG, 0)
ZEND_END_ARG_INFO()

PHP_METHOD(TypePhpBuffer, __construct) {
    zend_throw_error(nullptr, "Use std::readBuffer($str) or std::writeBuffer() to create a buffer");
}
PHP_METHOD(TypePhpBuffer, length) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_LONG(lengthOf(stream(Z_OBJ_P(ZEND_THIS))));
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
    RETURN_STR(snapshot(stream(Z_OBJ_P(ZEND_THIS))));
}
PHP_METHOD(TypePhpBuffer, remaining) {
    ZEND_PARSE_PARAMETERS_NONE();
    auto *b = stream(Z_OBJ_P(ZEND_THIS));
    RETURN_LONG(reader(b)->length - b->position);
}
PHP_METHOD(TypePhpBuffer, eof) {
    ZEND_PARSE_PARAMETERS_NONE();
    auto *b = stream(Z_OBJ_P(ZEND_THIS));
    RETURN_BOOL(b->position == reader(b)->length);
}
PHP_METHOD(TypePhpBuffer, readBytes) {
    zend_long length = 0;
    bool all = true;
    ZEND_PARSE_PARAMETERS_START(0, 1)
        Z_PARAM_OPTIONAL
        Z_PARAM_LONG_OR_NULL(length, all)
    ZEND_PARSE_PARAMETERS_END();
    auto *b = stream(Z_OBJ_P(ZEND_THIS));
    auto *str = readString(b, all ? static_cast<zend_long>(reader(b)->length - b->position) : length);
    if (str) {
        RETURN_STR(str);
    }
}
PHP_METHOD(TypePhpBuffer, slice) {
    zend_long length;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_LONG(length)
    ZEND_PARSE_PARAMETERS_END();
    if (auto *view = sliceBytes(stream(Z_OBJ_P(ZEND_THIS)), length)) {
        RETURN_OBJ(view);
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
    truncateBytes(stream(Z_OBJ_P(ZEND_THIS)), 0);
}
PHP_METHOD(TypePhpBuffer, truncate) {
    zend_long length;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_LONG(length)
    ZEND_PARSE_PARAMETERS_END();
    truncateBytes(stream(Z_OBJ_P(ZEND_THIS)), length);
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
    PHP_ME(TypePhpBuffer, slice, slice_info, ZEND_ACC_PUBLIC)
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
    PHP_ME(TypePhpBuffer, truncate, truncate_info, ZEND_ACC_PUBLIC)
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
    for (const char *name : {"std\\readbuffer", "std\\writebuffer"}) {
        if (zend_hash_str_exists(CG(class_table), name, strlen(name))) {
            zend_error(E_WARNING, "Cannot register %s: class already exists", name);
            return FAILURE;
        }
    }
    reader_ce = registerStream("Std\\ReadBuffer", reader_methods, reader_handlers,
                               XtOffsetOf(Reader, stream) + XtOffsetOf(Stream, object));
    writer_ce = registerStream("Std\\WriteBuffer", writer_methods, writer_handlers,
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
    reader(b)->length = ZSTR_LEN(b->data);
    return Object(&b->object, Ctor::Move);
}
Int length(const Variant &self) {
    return lengthOf(checked(self));
}
Int capacity(const Variant &self) {
    return writer(checked(self, writer_ce))->capacity;
}
String toString(const Variant &self) {
    return String(snapshot(checked(self)), Ctor::Move);
}
void clear(const Variant &self) {
    truncateBytes(checked(self, writer_ce), 0);
}
void truncate(const Variant &self, Int length) {
    truncateBytes(checked(self, writer_ce), length);
    throwErrorIfOccurred();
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
    return reader(b)->length - b->position;
}
bool eof(const Variant &self) {
    return remaining(self) == 0;
}
String readBytes(const Variant &self) {
    auto *b = checked(self, reader_ce);
    return String(readString(b, reader(b)->length - b->position), Ctor::Move);
}
String readBytes(const Variant &self, Int length) {
    auto *str = readString(checked(self, reader_ce), length);
    throwErrorIfOccurred();
    return String(str, Ctor::Move);
}
Object slice(const Variant &self, Int length) {
    auto *view = sliceBytes(checked(self, reader_ce), length);
    throwErrorIfOccurred();
    return Object(view, Ctor::Move);
}
void transfer(const Variant &dst, const Variant &src) {
    transfer(dst, src, remaining(src));
}
void transfer(const Variant &dst, const Variant &src, Int length) {
    // Match writeBytes(readBytes(n)): consume the read even if the write fails.
    const char *data = takeBytes(checked(src, reader_ce), length);
    throwErrorIfOccurred();
    auto *out = checked(dst, writer_ce);
    if (length) {
        // The reader owns the source string even when put() separates an alias.
        char *dest = put(out, length);
        throwErrorIfOccurred();
        memcpy(dest, data, length);
    }
}
Int readVLQ(const Variant &self) {
    auto *b = checked(self, reader_ce);
    const auto *r = reader(b);
    const auto *data = reinterpret_cast<const unsigned char *>(ZSTR_VAL(b->data) + r->offset + b->position);
    const size_t available = r->length - b->position;
    uint64_t bits = 0;
    for (size_t i = 0; i < 10 && i < available; ++i) {
        const uint8_t byte = data[i];
        if (i == 9 && ((byte & 0x80) || bits > (UINT64_MAX >> 7))) {
            throwExceptionEx(zend_ce_value_error, 0, "VLQ exceeds 64 bits");
        }
        bits = (bits << 7) | (byte & 0x7f);
        if (!(byte & 0x80)) {
            b->position += i + 1;
            Int result;
            memcpy(&result, &bits, sizeof(result));
            return result;
        }
    }
    throwExceptionEx(spl_ce_UnderflowException, 0, "Incomplete VLQ");
    return 0;
}
void writeVLQ(const Variant &self, Int value) {
    auto bits = static_cast<uint64_t>(value);
    unsigned char encoded[10];
    size_t start = sizeof(encoded);
    encoded[--start] = static_cast<unsigned char>(bits & 0x7f);
    while ((bits >>= 7) != 0) {
        encoded[--start] = static_cast<unsigned char>(bits | 0x80);
    }
    const size_t count = sizeof(encoded) - start;
    memcpy(detail::writeField(self, count), encoded + start, count);
}
Int readUVarInt(const Variant &self) {
    auto *b = checked(self, reader_ce);
    const auto *r = reader(b);
    const auto *data = reinterpret_cast<const unsigned char *>(ZSTR_VAL(b->data) + r->offset + b->position);
    const size_t available = r->length - b->position;
    uint64_t bits = 0;
    // Commit the cursor only after the terminator and the 64-bit bound are checked.
    for (size_t i = 0; i < 10 && i < available; ++i) {
        const uint8_t byte = data[i];
        if (i == 9 && byte > 1) {
            throwExceptionEx(zend_ce_value_error, 0, "Variable-length integer exceeds 64 bits");
        }
        bits |= static_cast<uint64_t>(byte & 0x7f) << (i * 7);
        if (!(byte & 0x80)) {
            b->position += i + 1;
            Int result;
            memcpy(&result, &bits, sizeof(result));
            return result;
        }
    }
    throwExceptionEx(spl_ce_UnderflowException, 0, "Incomplete variable-length integer");
    return 0;
}
void writeUVarInt(const Variant &self, Int value) {
    auto bits = static_cast<uint64_t>(value);
    unsigned char encoded[10];
    size_t count = 0;
    while (bits >= 0x80) {
        encoded[count++] = static_cast<unsigned char>(bits | 0x80);
        bits >>= 7;
    }
    encoded[count++] = static_cast<unsigned char>(bits);
    memcpy(detail::writeField(self, count), encoded, count);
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
