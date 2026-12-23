#include "typephp_buffer.h"

#include <algorithm>
#include <cstring>

namespace {
struct Buffer {
    zend_string *data;
    size_t capacity;
    zend_object object;
};

zend_class_entry *buffer_ce = nullptr;
zend_object_handlers handlers;
unsigned registrations = 0;
constexpr size_t max_size = ZSTR_MAX_LEN < static_cast<size_t>(ZEND_LONG_MAX) ? ZSTR_MAX_LEN : ZEND_LONG_MAX;

Buffer *buffer(zend_object *obj) {
    return reinterpret_cast<Buffer *>(reinterpret_cast<char *>(obj) - XtOffsetOf(Buffer, object));
}

zend_object *allocate(zend_class_entry *ce) {
    auto *b = static_cast<Buffer *>(zend_object_alloc(sizeof(Buffer), ce));
    zend_object_std_init(&b->object, ce);
    object_properties_init(&b->object, ce);
    b->data = ZSTR_EMPTY_ALLOC();
    b->capacity = 0;
    return &b->object;
}

void release(zend_object *obj) {
    zend_string_release(buffer(obj)->data);
    zend_object_std_dtor(obj);
}

zend_object *duplicate(zend_object *obj) {
    auto *copy = buffer(allocate(obj->ce));
    copy->data = zend_string_copy(buffer(obj)->data);
    copy->capacity = buffer(obj)->capacity;
    zend_objects_clone_members(&copy->object, obj);
    return &copy->object;
}

bool shared(zend_string *s) {
    return ZSTR_IS_INTERNED(s) || GC_REFCOUNT(s) != 1 || (GC_FLAGS(s) & IS_STR_PERSISTENT);
}

// Only the initialized prefix is visible to Zend. Never publish spare capacity
// as a string length, even when reserving or shrinking a shared snapshot.
void commit(Buffer *b, size_t length) {
    ZSTR_LEN(b->data) = length;
    ZSTR_VAL(b->data)[length] = '\0';
}

void writable(Buffer *b, size_t required, size_t keep, bool exact = false) {
    auto *old = b->data;
    size_t capacity = b->capacity;
    if (required > capacity) {
        capacity = exact ? required : std::max(required, capacity + std::min(max_size - capacity, capacity / 2 + 16));
    }
    if (shared(old)) {
        b->data = zend_string_alloc(capacity, false);
        memcpy(ZSTR_VAL(b->data), ZSTR_VAL(old), keep);
        zend_string_release(old);
    } else if (capacity != b->capacity) {
        b->data = zend_string_realloc(old, capacity, false);
    } else {
        zend_string_forget_hash_val(old);
    }
    b->capacity = capacity;
    commit(b, keep);
}

bool validSize(zend_long size) {
    if (UNEXPECTED(size < 0 || static_cast<size_t>(size) > max_size)) {
        zend_value_error("Buffer size is out of range");
        return false;
    }
    return true;
}

void reserveBytes(Buffer *b, zend_long size) {
    if (validSize(size) && static_cast<size_t>(size) > b->capacity) {
        writable(b, size, ZSTR_LEN(b->data), true);
    }
}

void resizeBytes(Buffer *b, zend_long size) {
    if (!validSize(size)) {
        return;
    }
    size_t n = size;
    size_t len = ZSTR_LEN(b->data);
    if (len == n) {
        return;
    }
    if (!n && shared(b->data)) {
        zend_string_release(b->data);
        b->data = ZSTR_EMPTY_ALLOC();
        b->capacity = 0;
        return;
    }
    writable(b, n, std::min(n, len));
    if (n > len) {
        memset(ZSTR_VAL(b->data) + len, 0, n - len);
        commit(b, n);
    }
}

void put(Buffer *b, zend_long offset, zend_string *value, size_t count) {
    size_t len = ZSTR_LEN(b->data);
    if (!validSize(offset)) {
        return;
    }
    size_t start = offset;
    if (UNEXPECTED(count > ZSTR_LEN(value))) {
        zend_value_error("Buffer write length must be between zero and the source length");
        return;
    }
    if (UNEXPECTED(count > max_size - start)) {
        zend_value_error("Buffer write exceeds maximum length");
        return;
    }
    if (!count) {
        return;
    }
    // A snapshot of this buffer can itself be the source of the write.
    bool alias = value == b->data;
    if (alias) {
        zend_string_addref(value);
    }
    size_t end = start + count;
    writable(b, end, len);
    auto *dest = ZSTR_VAL(b->data);
    if (start > len) {
        memset(dest + len, 0, start - len);
    }
    memcpy(dest + start, ZSTR_VAL(value), count);
    commit(b, std::max(len, end));
    if (alias) {
        zend_string_release(value);
    }
}

zend_string *slice(Buffer *b, zend_long offset, zend_long length) {
    size_t len = ZSTR_LEN(b->data);
    if (UNEXPECTED(offset < 0 || length < 0 || static_cast<size_t>(offset) > len
                   || static_cast<size_t>(length) > len - static_cast<size_t>(offset))) {
        zend_value_error("Buffer read is out of range");
        return nullptr;
    }
    if (static_cast<size_t>(length) == len) {
        return zend_string_copy(b->data);
    }
    return zend_string_init(ZSTR_VAL(b->data) + offset, length, false);
}

bool indexOf(Buffer *b, zval *key, zend_long &index, bool quiet) {
    if (key) {
        ZVAL_DEREF(key);
    }
    if (!key || Z_TYPE_P(key) != IS_LONG) {
        if (!quiet) {
            zend_type_error("Buffer offset must be an integer");
        }
        return false;
    }
    index = Z_LVAL_P(key);
    if (index < 0) {
        index += static_cast<zend_long>(ZSTR_LEN(b->data));
    }
    if (index < 0) {
        if (!quiet) {
            zend_value_error("Buffer offset is out of range");
        }
        return false;
    }
    return true;
}

zval *readByte(zend_object *obj, zval *key, int type, zval *rv) {
    auto *b = buffer(obj);
    zend_long index;
    if (type != BP_VAR_R && type != BP_VAR_IS) {
        zend_throw_error(nullptr, "Cannot take a writable reference to a Buffer byte");
        return &EG(uninitialized_zval);
    }
    if (!indexOf(b, key, index, type == BP_VAR_IS)) {
        return &EG(uninitialized_zval);
    }
    if (static_cast<size_t>(index) >= ZSTR_LEN(b->data)) {
        if (type != BP_VAR_IS) {
            zend_value_error("Buffer offset is out of range");
        }
        return &EG(uninitialized_zval);
    }
    ZVAL_CHAR(rv, ZSTR_VAL(b->data)[index]);
    return rv;
}

void writeByte(zend_object *obj, zval *key, zval *value) {
    auto *b = buffer(obj);
    zend_long index;
    if (!indexOf(b, key, index, false)) {
        return;
    }
    ZVAL_DEREF(value);
    if (Z_TYPE_P(value) != IS_STRING) {
        zend_type_error("Buffer byte must be a string");
    } else if (Z_STRLEN_P(value) != 1) {
        zend_value_error("Buffer offset assignment requires exactly one byte");
    } else {
        put(b, index, Z_STR_P(value), 1);
    }
}

int hasByte(zend_object *obj, zval *key, int check_empty) {
    auto *b = buffer(obj);
    zend_long index;
    return indexOf(b, key, index, true) && static_cast<size_t>(index) < ZSTR_LEN(b->data)
        && (!check_empty || ZSTR_VAL(b->data)[index] != '0');
}

void unsetByte(zend_object *, zval *) {
    zend_throw_error(nullptr, "Cannot unset a Buffer byte");
}

ZEND_BEGIN_ARG_INFO_EX(no_args, 0, 0, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(size_info, 0, 0, IS_LONG, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(string_info, 0, 0, IS_STRING, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(clear_info, 0, 0, IS_VOID, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(resize_info, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, size, IS_LONG, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(append_info, 0, 1, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, data, IS_STRING, 0)
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(write_info, 0, 2, IS_VOID, 0)
    ZEND_ARG_TYPE_INFO(0, offset, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO(0, data, IS_STRING, 0)
    ZEND_ARG_TYPE_INFO_WITH_DEFAULT_VALUE(0, length, IS_LONG, 1, "null")
ZEND_END_ARG_INFO()
ZEND_BEGIN_ARG_WITH_RETURN_TYPE_INFO_EX(read_info, 0, 2, IS_STRING, 0)
    ZEND_ARG_TYPE_INFO(0, offset, IS_LONG, 0)
    ZEND_ARG_TYPE_INFO(0, length, IS_LONG, 0)
ZEND_END_ARG_INFO()

// Zend entry points never throw C++ exceptions through the VM.
PHP_METHOD(TypePhpBuffer, __construct) {
    zend_throw_error(nullptr, "Use std::buffer() to create a Buffer");
}
PHP_METHOD(TypePhpBuffer, length) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_LONG(ZSTR_LEN(buffer(Z_OBJ_P(ZEND_THIS))->data));
}
PHP_METHOD(TypePhpBuffer, capacity) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_LONG(buffer(Z_OBJ_P(ZEND_THIS))->capacity);
}
PHP_METHOD(TypePhpBuffer, toString) {
    ZEND_PARSE_PARAMETERS_NONE();
    RETURN_STR_COPY(buffer(Z_OBJ_P(ZEND_THIS))->data);
}
PHP_METHOD(TypePhpBuffer, clear) {
    ZEND_PARSE_PARAMETERS_NONE();
    resizeBytes(buffer(Z_OBJ_P(ZEND_THIS)), 0);
}
PHP_METHOD(TypePhpBuffer, reserve) {
    zend_long size;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_LONG(size)
    ZEND_PARSE_PARAMETERS_END();
    reserveBytes(buffer(Z_OBJ_P(ZEND_THIS)), size);
}
PHP_METHOD(TypePhpBuffer, resize) {
    zend_long size;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_LONG(size)
    ZEND_PARSE_PARAMETERS_END();
    resizeBytes(buffer(Z_OBJ_P(ZEND_THIS)), size);
}
PHP_METHOD(TypePhpBuffer, append) {
    zend_string *data;
    ZEND_PARSE_PARAMETERS_START(1, 1)
        Z_PARAM_STR(data)
    ZEND_PARSE_PARAMETERS_END();
    auto *b = buffer(Z_OBJ_P(ZEND_THIS));
    put(b, ZSTR_LEN(b->data), data, ZSTR_LEN(data));
}
PHP_METHOD(TypePhpBuffer, write) {
    zend_long offset;
    zend_string *data;
    zend_long length = 0;
    bool all = true;
    ZEND_PARSE_PARAMETERS_START(2, 3)
        Z_PARAM_LONG(offset)
        Z_PARAM_STR(data)
        Z_PARAM_OPTIONAL
        Z_PARAM_LONG_OR_NULL(length, all)
    ZEND_PARSE_PARAMETERS_END();
    put(buffer(Z_OBJ_P(ZEND_THIS)), offset, data, all ? ZSTR_LEN(data) : static_cast<size_t>(length));
}
PHP_METHOD(TypePhpBuffer, read) {
    zend_long offset, length;
    ZEND_PARSE_PARAMETERS_START(2, 2)
        Z_PARAM_LONG(offset)
        Z_PARAM_LONG(length)
    ZEND_PARSE_PARAMETERS_END();
    auto *str = slice(buffer(Z_OBJ_P(ZEND_THIS)), offset, length);
    if (str) {
        RETURN_STR(str);
    }
}

const zend_function_entry methods[] = {
    PHP_ME(TypePhpBuffer, __construct, no_args, ZEND_ACC_PRIVATE)
    PHP_ME(TypePhpBuffer, length, size_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, capacity, size_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, toString, string_info, ZEND_ACC_PUBLIC)
    PHP_MALIAS(TypePhpBuffer, __toString, toString, string_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, clear, clear_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, reserve, resize_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, resize, resize_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, append, append_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, write, write_info, ZEND_ACC_PUBLIC)
    PHP_ME(TypePhpBuffer, read, read_info, ZEND_ACC_PUBLIC)
    PHP_FE_END
};

Buffer *checked(const php::Variant &self) {
    if (UNEXPECTED(!self.isObject() || self.ce() != buffer_ce)) {
        php::throwError("Expected an instance of buffer");
    }
    return buffer(self.object());
}
}  // namespace

zend_result typephp_register_buffer_class() {
    if (registrations) {
        ++registrations;
        return SUCCESS;
    }
    if (zend_hash_str_exists(CG(class_table), ZEND_STRL("buffer"))) {
        zend_error(E_WARNING, "Cannot register buffer: class already exists");
        return FAILURE;
    }
    zend_class_entry ce;
    INIT_CLASS_ENTRY(ce, "buffer", methods);
    buffer_ce = zend_register_internal_class_with_flags(
        &ce, nullptr, ZEND_ACC_FINAL | ZEND_ACC_NO_DYNAMIC_PROPERTIES | ZEND_ACC_NOT_SERIALIZABLE);
    handlers = *zend_get_std_object_handlers();
    handlers.offset = XtOffsetOf(Buffer, object);
    handlers.free_obj = release;
    handlers.clone_obj = duplicate;
    handlers.read_dimension = readByte;
    handlers.write_dimension = writeByte;
    handlers.has_dimension = hasByte;
    handlers.unset_dimension = unsetByte;
    handlers.compare = zend_objects_not_comparable;
    buffer_ce->create_object = allocate;
    buffer_ce->default_object_handlers = &handlers;
    ++registrations;
    return SUCCESS;
}

void typephp_unregister_buffer_class() {
    if (registrations && --registrations == 0) {
        buffer_ce = nullptr;
    }
}

namespace php::buffer {
Object create() {
    return Object(allocate(buffer_ce), Ctor::Move);
}

Object create(const Variant &value) {
    if (!value.isString()) {
        throwExceptionEx(zend_ce_type_error, 0, "std::buffer() expects a string");
    }
    auto *b = ::buffer(allocate(buffer_ce));
    b->data = zend_string_copy(Z_STR_P(value.unwrap_ptr()));
    b->capacity = ZSTR_LEN(b->data);
    return Object(&b->object, Ctor::Move);
}

Int length(const Variant &self) {
    return ZSTR_LEN(checked(self)->data);
}
Int capacity(const Variant &self) {
    return checked(self)->capacity;
}
String toString(const Variant &self) {
    return String(zend_string_copy(checked(self)->data), Ctor::Move);
}
void clear(const Variant &self) {
    resizeBytes(checked(self), 0);
}
void reserve(const Variant &self, Int size) {
    reserveBytes(checked(self), size);
    throwErrorIfOccurred();
}
void resize(const Variant &self, Int size) {
    resizeBytes(checked(self), size);
    throwErrorIfOccurred();
}
void append(const Variant &self, const String &value) {
    auto *b = checked(self);
    put(b, ZSTR_LEN(b->data), value.str(), ZSTR_LEN(value.str()));
    throwErrorIfOccurred();
}
void write(const Variant &self, Int offset, const String &value) {
    write(self, offset, value, ZSTR_LEN(value.str()));
}
void write(const Variant &self, Int offset, const String &value, Int length) {
    put(checked(self), offset, value.str(), static_cast<size_t>(length));
    throwErrorIfOccurred();
}
String read(const Variant &self, Int offset, Int length) {
    auto *str = slice(checked(self), offset, length);
    throwErrorIfOccurred();
    return String(str, Ctor::Move);
}
}  // namespace php::buffer
