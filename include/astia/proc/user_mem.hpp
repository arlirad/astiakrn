#pragma once

#include <astia/common.hpp>
#include <astia/io.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/iovec.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::proc {
    /// RAII pin of one user range for the duration of an asynchronous
    /// operation.  The frames stay allocated and stay the frames the caller
    /// reads until the pin is released, even if another thread of the process
    /// unmaps the range meanwhile.
    class user_pin final {
        public:
        user_pin() = default;
        ~user_pin();
        user_pin(const user_pin&)            = delete;
        user_pin& operator=(const user_pin&) = delete;
        user_pin(user_pin&& other) noexcept;
        user_pin& operator=(user_pin&& other) noexcept;

        bool acquire(void* address, u32 length, io::direction direction,
                     bool allow_kernel_buffer = false);
        void release();

        bool valid() const {
            return static_cast<bool>(_value);
        }

        /// Physical address of the pin's first page.  May materialize a lazy
        /// page, so it is not const.  invalid_frame when the pin holds
        /// nothing, when the range is kernel memory (nothing was pinned),
        /// or when a lazy page could not be materialized.  A driver must not
        /// program DMA with invalid_frame: it must bounce through a DMA
        /// buffer or fail the operation.
        u64 physical() {
            return _value ? _value->physical() : mm::allocator::invalid_frame;
        }

        private:
        mm::shptr<mm::iovec> _value;
    };

    /// `allow_kernel_buffer` lets a kernel caller hand its own memory to an
    /// entry point that normally takes user ranges (a driver's synchronous
    /// path serving a filesystem or block cache).  The range must lie in the
    /// kernel half, so a user address can never take this path.
    bool copy_out(void* address, u32 length, const void* source,
                  bool allow_kernel_buffer = false);
    bool copy_in(void* destination, u32 length, const void* address);
    bool pin_user_write(void* address, u32 length, u64* physical, user_pin** token,
                        bool allow_kernel_buffer = false);
    bool pin_user_read(const void* address, u32 length, u64* physical, user_pin** token,
                       bool allow_kernel_buffer = false);
    void unpin(user_pin* token);
} // namespace astia::proc
