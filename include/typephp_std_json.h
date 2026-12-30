#pragma once

#include <std/json.h>
#include <typephp_std_container.h>
#include <zend_call_stack.h>

namespace php {

// One writer per top-level call. Nested encoders append to the same buffer.
// Only scalar zvals reach ext/json, so no user code runs while storage is borrowed.
class StdJsonWriter {
    struct Path {
        const void *identity;
        const Path *parent;
    };
    const Path *path_ = nullptr;
    smart_str buffer_{};
    int options_;
    Int limit_;
    Int depth_ = 0;
    php_json_error_code error_ = PHP_JSON_ERROR_NONE;
#if PHP_VERSION_ID >= 80600
    php_json_error_details previous_ = JSON_G(error_details);
#else
    php_json_error_code previous_ = fn::detail::jsonLastErrorCode();
#endif

    bool partial() const {
        return options_ & PHP_JSON_PARTIAL_OUTPUT_ON_ERROR;
    }
    void publishError() const {
        fn::detail::clearJsonLastError();
#if PHP_VERSION_ID >= 80600
        JSON_G(error_details).code = error_;
#else
        JSON_G(error_code) = error_;
#endif
    }
    void fail(php_json_error_code error) {
        error_ = error;
        if (partial()) {
            smart_str_appends(&buffer_, "null");
        }
    }
    void indent() {
        if (options_ & PHP_JSON_PRETTY_PRINT) {
            smart_str_appendc(&buffer_, '\n');
            for (Int i = 0; i < depth_; ++i) {
                smart_str_appends(&buffer_, "    ");
            }
        }
    }
    void separator(bool &first) {
        if (!first) {
            smart_str_appendc(&buffer_, ',');
        }
        first = false;
        indent();
    }
    bool open(bool object) {
#ifdef ZEND_CHECK_STACK_LIMIT
        if (UNEXPECTED(zend_call_stack_overflowed(EG(stack_limit)))) {
            fail(PHP_JSON_ERROR_DEPTH);
            return false;
        }
#endif
        if (UNEXPECTED(depth_ >= limit_ && !partial())) {
            fail(PHP_JSON_ERROR_DEPTH);
            return false;
        }
        ++depth_;
        smart_str_appendc(&buffer_, object ? '{' : '[');
        return true;
    }
    void close(bool object, bool empty) {
        if (depth_ > limit_ && partial()) {
            error_ = PHP_JSON_ERROR_DEPTH;
        }
        --depth_;
        if (!empty) {
            indent();
        }
        smart_str_appendc(&buffer_, object ? '}' : ']');
    }
    void scalar(const zval *value, bool key = false) {
        const auto start = smart_str_get_len(&buffer_);
        php_json_encode_ex(&buffer_, const_cast<zval *>(value),
                           key ? options_ & ~PHP_JSON_NUMERIC_CHECK : options_, limit_);
        const auto error = fn::detail::jsonLastErrorCode();
        if (UNEXPECTED(error != PHP_JSON_ERROR_NONE)) {
            error_ = error;
            if (key && partial()) {
                ZSTR_LEN(buffer_.s) = start;
                smart_str_appends(&buffer_, "\"\"");
            }
        }
    }
    void colon() {
        smart_str_appendc(&buffer_, ':');
        if (options_ & PHP_JSON_PRETTY_PRINT) {
            smart_str_appendc(&buffer_, ' ');
        }
    }
    template <class K>
    void key(const K &k) {
        if constexpr (std::is_same_v<K, Str>) {
            scalar(k.unwrap_ptr(), true);
        } else {
            smart_str_appendc(&buffer_, '"');
            smart_str_append_long(&buffer_, static_cast<Int>(k));
            smart_str_appendc(&buffer_, '"');
        }
        colon();
    }
    // Array::copyFrom uses zend_symtable_update, which normalizes numeric keys.
    template <class C>
    static bool isList(const C &items) {
        zend_ulong expected = 0;
        for (const auto &entry : items) {
            zend_ulong index;
            if constexpr (std::is_same_v<typename C::key_type, Str>) {
                if (!ZEND_HANDLE_NUMERIC(entry.first.str(), index)) {
                    return false;
                }
            } else {
                index = static_cast<zend_ulong>(entry.first);
            }
            if (index != expected++) {
                return false;
            }
        }
        return true;
    }
    template <auto Emit, class T>
    void item(const T &value) {
        if constexpr (std::is_same_v<decltype(Emit), std::nullptr_t>) {
            write(value);
        } else {
            Emit(*this, value);
        }
    }

  public:
    StdJsonWriter(Int options, Int depth) : options_(static_cast<int>(options)), limit_(depth) {}
    StdJsonWriter(const StdJsonWriter &) = delete;
    StdJsonWriter &operator=(const StdJsonWriter &) = delete;
    ~StdJsonWriter() {
        smart_str_free(&buffer_);
        if ((options_ & PHP_JSON_THROW_ON_ERROR) && !partial()) {
#if PHP_VERSION_ID >= 80600
            JSON_G(error_details) = previous_;
#else
            JSON_G(error_code) = previous_;
#endif
        }
    }
    bool active() const {
        return error_ == PHP_JSON_ERROR_NONE || partial();
    }
    Str finish() {
        publishError();
        if (UNEXPECTED(!active())) {
            if (options_ & PHP_JSON_THROW_ON_ERROR) {
                fn::detail::throwJsonException(error_);
            }
            return toExactString(Var(false));
        }
        return Str(smart_str_extract(&buffer_), Ctor::Move);
    }
    void nullValue() {
        smart_str_appends(&buffer_, "null");
    }
    template <class T>
    void write(const T &value) {
        if constexpr (std::is_same_v<T, Str>) {
            scalar(value.unwrap_ptr());
        } else if constexpr (std::is_floating_point_v<T>) {
            zval number;
            ZVAL_DOUBLE(&number, value);
            scalar(&number);
        } else if constexpr (std::is_same_v<T, bool>) {
            if (value) {
                smart_str_appends(&buffer_, "true");
            } else {
                smart_str_appends(&buffer_, "false");
            }
        } else {
            static_assert(std::is_integral_v<T>);
            smart_str_append_long(&buffer_, static_cast<Int>(value));
        }
    }
    template <size_t BytesPerItem, auto Emit = nullptr, class C>
    void container(const C &items) {
        // Reserve only once. The shape is known, but digit counts, escaping and
        // the lengths of nested vectors are not. Never multiply an unchecked size.
        if (!buffer_.s && items.size() > 0) {
            constexpr size_t cap = 1 << 20;
            const auto count = std::min<size_t>(items.size(), cap / BytesPerItem);
            const auto hint = count * BytesPerItem + 1;
            if (hint >= 256) {
                smart_str_alloc(&buffer_, hint, false);
            }
        }
        constexpr bool map = is_std_map<C>::value || is_std_ordered_map<C>::value;
        bool object = options_ & PHP_JSON_FORCE_OBJECT;
        if constexpr (map) {
            object = object || !isList(items);
        }
        if (!open(object)) {
            return;
        }
        bool first = true;
        Int index = 0;
        for (const auto &entry : items) {
            separator(first);
            if constexpr (map) {
                if (object) {
                    key(entry.first);
                }
                if (active()) {
                    item<Emit>(entry.second);
                }
            } else {
                if (object) {
                    key(index++);
                }
                item<Emit>(entry);
            }
            if (UNEXPECTED(!active())) {
                break;
            }
        }
        close(object, first);
    }

    template <class Body>
    void object(const void *identity, Body body) {
        if (!identity) {
            nullValue();
            return;
        }
        for (auto p = path_; p; p = p->parent) {
            if (UNEXPECTED(p->identity == identity)) {
                fail(PHP_JSON_ERROR_RECURSION);
                return;
            }
        }
        if (!open(true)) {
            return;
        }
        Path frame{identity, path_};
        path_ = &frame;
        bool first = true;
        body(first);
        path_ = frame.parent;
        close(true, first);
    }
    void field(bool &first, const Str &name) {
        separator(first);
        key(name);
    }
    zval *property(zend_object *object, uint32_t offset, bool &first, const Str &name) {
        auto *slot = OBJ_PROP(object, offset);
        ZVAL_DEREF(slot);
        if (Z_ISUNDEF_P(slot)) {
            return nullptr;
        }
        field(first, name);
        if (Z_TYPE_P(slot) == IS_NULL) {
            nullValue();
            return nullptr;
        }
        return slot;
    }
    zend_object *checkedObject(const Object &value, zend_class_entry *expected) {
        auto *zv = value.unwrap_ptr();
        if (Z_TYPE_P(zv) == IS_NULL || Z_TYPE_P(zv) == IS_UNDEF) {
            return nullptr;
        }
        if (UNEXPECTED(Z_TYPE_P(zv) != IS_OBJECT || Z_OBJCE_P(zv) != expected)) {
            throwExceptionEx(zend_ce_type_error, 0, "jsonEncode() requires an exact object type");
            return nullptr;
        }
        auto *object = Z_OBJ_P(zv);
        // A Zend caller can still attach undeclared fields without the attribute.
        if (UNEXPECTED(object->properties != nullptr)) {
            zval *entry;
            ZEND_HASH_FOREACH_VAL(object->properties, entry) {
                if (Z_TYPE_P(entry) != IS_INDIRECT) {
                    throwExceptionEx(zend_ce_type_error, 0, "jsonEncode() cannot encode dynamic properties");
                    return nullptr;
                }
            } ZEND_HASH_FOREACH_END();
        }
        return object;
    }
    void propertyScalar(zval *slot) {
        scalar(slot);
    }
};

template <auto Encode, class C>
inline Str encodeStdJson(const C &items, Int options = 0, Int depth = 512) {
    StdJsonWriter writer(options, depth);
    Encode(writer, items);
    return writer.finish();
}

}  // namespace php
