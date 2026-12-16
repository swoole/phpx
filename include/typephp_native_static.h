#pragma once

#include <phpx.h>
#include <memory>
#include <optional>

namespace php {

// The container belongs to the worker thread. Only its contents and its
// registration with the Native heap belong to a particular request.
template <typename Container>
class NativeStaticContainer final {
  public:
    void requestInit() {
        if (!storage_) {
            // A fixed-size array can be too large for the thread-local segment.
            storage_ = std::make_unique<Container>();
        }
        root_.emplace(*storage_);
    }

    Container &get() {
        if (UNEXPECTED(!root_ || !root_->isActive())) {
            throwError("Native static container is unavailable outside an active request");
            std::abort();
        }
        return *storage_;
    }

    void requestShutdown() noexcept {
        if (root_) {
            root_.reset();
            // The heap is gone. Drop keys while the Zend allocator is still
            // available and never dereference the old Native pointers.
            clear(*storage_);
        }
    }

  private:
    template <typename T>
    static void clear(T &container) noexcept {
        container.clearForRequestShutdown();
    }

    template <typename T, std::size_t N>
    static void clear(StdArray<T, N> &array) noexcept {
        // Avoid an array-sized temporary for multidimensional fixed arrays.
        if constexpr (std::is_pointer_v<T>) {
            array.fill(nullptr);
        } else {
            for (auto &row : array) {
                clear(row);
            }
        }
    }

    std::unique_ptr<Container> storage_;
    std::optional<NativeContainerRootFrame<Container>> root_;
};

}  // namespace php
