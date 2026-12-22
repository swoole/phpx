#pragma once

#include <phpx.h>

extern PHPX_API zend_class_entry *typephp_fiber_generator_ce;

PHPX_API php::Object typephp_new_fiber_generator(const php::Var &callback);
PHPX_API php::Var typephp_fiber_suspend(const php::Var &value, bool *closed);
PHPX_API bool typephp_fiber_yield(const php::Var &value);
PHPX_API php::Var typephp_fiber_yield_from(const php::Var &iterable, bool *closed);
PHPX_API void typephp_fiber_rethrow(const php::Var &exception);
PHPX_API void typephp_register_fiber_generator_class();
PHPX_API void typephp_unregister_fiber_generator_class();

#ifndef __wasi__
#include <utility>

namespace php {

// Each generated subclass owns its suspended locals. A return with position
// zero completes the generator; only yieldAt publishes a continuation.
struct GeneratorFrame {
    uint32_t position = 0;
    bool keyed = false;
    Var yielded_key;

    virtual ~GeneratorFrame() = default;
    virtual Var resume() = 0;
    virtual void trace(zend_get_gc_buffer *buffer) noexcept = 0;

    Var yieldAt(uint32_t next, const Var &value) {
        position = next;
        keyed = false;
        return copyValue(value);
    }

    Var yieldAt(uint32_t next, const Var &value, const Var &key) {
        position = next;
        keyed = true;
        // The driver consumes and clears this slot before the next resume.
        ZEND_ASSERT(Z_TYPE_P(yielded_key.ptr()) == IS_NULL);
        zval_copy(yielded_key.ptr(), key.unwrap_ptr());
        return copyValue(value);
    }
};

// Keep the array alive by value. Only the position survives a suspension,
// never a borrowed bucket or the address of a foreach target.
class GeneratorArrayCursor {
    Var snapshot_;
    zend_ulong position_ = 0;

  public:
    void begin(const Var &array) {
        snapshot_ = copyValue(array);
        if (UNEXPECTED(!snapshot_.isArray())) {
            throwException(zend_ce_type_error, "Expected an array in generator foreach");
        }
        position_ = 0;
    }

    bool next(Var &target, Var *key = nullptr) {
        zend_ulong index;
        zval *slot;
        return detail::nextPackedValue(*this, Z_ARRVAL_P(snapshot_.ptr()), position_, index, slot, target, key);
    }

    // Fallbacks used by nextPackedValue for holes, references and complex targets.
    bool nextValue(Var &target) {
        return advance(target, nullptr);
    }

    bool nextKeyValue(Var &key, Var &target) {
        return advance(target, &key);
    }

    void reset() {
        snapshot_.unset();
    }

    void trace(zend_get_gc_buffer *buffer) noexcept {
        zend_get_gc_buffer_add_zval(buffer, snapshot_.ptr());
    }

  private:
    bool advance(Var &target, Var *key) {
        auto *ht = Z_ARRVAL_P(snapshot_.ptr());
        HashPosition index = static_cast<HashPosition>(position_);
        auto *item = zend_hash_get_current_data_ex(ht, &index);
        if (item == nullptr) {
            return false;
        }
        Var value(item);
        if (key != nullptr) {
            Var current;
            zend_hash_get_current_key_zval_ex(ht, current.ptr(), &index);
            *key = std::move(current);
        }
        zend_hash_move_forward_ex(ht, &index);
        position_ = index;
        target = std::move(value);
        return true;
    }
};

namespace detail {
using ConstructGeneratorFrame = GeneratorFrame *(*)(void *);
PHPX_API Object allocateGenerator(size_t size, ConstructGeneratorFrame construct, GeneratorFrame *&frame);
}  // namespace detail

template <typename Frame, typename Init>
Object newStacklessGenerator(Init init) {
    static_assert(alignof(Frame) <= alignof(zval), "Over-aligned generator frame");
    GeneratorFrame *frame;
    auto object = detail::allocateGenerator(sizeof(Frame), [](void *p) -> GeneratorFrame * {
        return new (p) Frame();
    }, frame);
    init(*static_cast<Frame *>(frame));
    return object;
}
}  // namespace php
#endif
