#pragma once

#include "phpx.h"

#include <exception>

namespace php::detail {

// Consume one owned reference. Restoring a previously thrown exception must
// not invoke the throw hook again or dispatch an uncaught exception in AOT
// code without a Zend frame. Match Zend's chaining and unwind-exit priority.
inline void restoreOwnedException(zend_object *exception) noexcept {
    ZEND_ASSERT(exception != nullptr);
    if (EG(exception) != nullptr && zend_is_unwind_exit(EG(exception))) {
        OBJ_RELEASE(exception);
        return;
    }
    zend_exception_set_previous(exception, EG(exception));
    EG(exception) = exception;
}

// Transfer the caller's exception references out of executor globals while
// cleanup callbacks run. In particular, zend_clear_exception() inside a
// callback must not release the caller's prev_exception or rewind its opline.
class ExceptionStateGuard final {
  public:
    ExceptionStateGuard() noexcept
        : exception_(EG(exception)),
#ifndef PHP_NANO
          previous_(EG(prev_exception)),
#endif
          frame_(currentUserFrame()),
          opline_(frame_ != nullptr ? frame_->opline : nullptr),
          before_exception_(EG(opline_before_exception)) {
        EG(exception) = nullptr;
#ifndef PHP_NANO
        EG(prev_exception) = nullptr;
#endif
        EG(opline_before_exception) = nullptr;
        if (opline_ != nullptr && opline_->opcode == ZEND_HANDLE_EXCEPTION && before_exception_ != nullptr) {
            frame_->opline = before_exception_;
        }
    }

    ExceptionStateGuard(const ExceptionStateGuard &) = delete;
    ExceptionStateGuard &operator=(const ExceptionStateGuard &) = delete;

    ~ExceptionStateGuard() noexcept {
        restore();
    }

    void restore() noexcept {
        if (!active_) {
            return;
        }
        active_ = false;
        zend_object *inner = EG(exception);
#ifndef PHP_NANO
        zend_object *inner_previous = EG(prev_exception);
        EG(prev_exception) = previous_;
#endif
        EG(exception) = exception_;
        EG(opline_before_exception) = before_exception_;
        if (frame_ != nullptr) {
            frame_->opline = opline_;
        }
#ifndef PHP_NANO
        if (inner_previous != nullptr) {
            if (inner != nullptr) {
                zend_exception_set_previous(inner, inner_previous);
            } else {
                inner = inner_previous;
            }
        }
#endif
        if (inner != nullptr) {
            restoreOwnedException(inner);
        }
    }

  private:
    static zend_execute_data *currentUserFrame() noexcept {
        auto *frame = EG(current_execute_data);
        // Internal call frames need not initialize opline; only bytecode
        // frames have an instruction position that must be preserved.
        return frame != nullptr && frame->func != nullptr && ZEND_USER_CODE(frame->func->type) ? frame : nullptr;
    }

    zend_object *exception_;
#ifndef PHP_NANO
    zend_object *previous_;
#endif
    zend_execute_data *frame_;
    const zend_op *opline_;
    const zend_op *before_exception_;
    bool active_ = true;
};

// Leave zend_try normally even when a callback throws C++, and restore the
// saved state explicitly before forwarding a Zend bailout (longjmp).
template <typename Callback>
void withIsolatedExceptionState(Callback &&callback) {
    ExceptionStateGuard state;
    std::exception_ptr failure;
    bool bailed_out = false;
    zend_try {
        try {
            std::forward<Callback>(callback)();
        } catch (...) {
            failure = std::current_exception();
        }
    }
    zend_catch {
        bailed_out = true;
    }
    zend_end_try();
    state.restore();
    if (bailed_out) {
        zend_bailout();
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
}

}  // namespace php::detail
