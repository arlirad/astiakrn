#pragma once

#include <astia/common.hpp>
#include <astia/core/task.hpp>
#include <astia/io.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/iovec.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/net.hpp>
#include <astia/net/netdev.hpp>

namespace astia::module {
    using net_device     = net::netdev;
    using netdev         = net::netdev;
    using net_tx_request = net::tx_request;

    class user_pin final {
        public:
        user_pin() = default;
        ~user_pin();
        user_pin(const user_pin&)            = delete;
        user_pin& operator=(const user_pin&) = delete;
        user_pin(user_pin&& other) noexcept;
        user_pin& operator=(user_pin&& other) noexcept;

        bool acquire(void* address, u32 length, io::direction direction);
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
            return _value ? _value->physical() : mm::frame_allocator::invalid_frame;
        }

        private:
        mm::shptr<mm::iovec> _value;
    };

    bool copy_out(void* address, u32 length, const void* source);
    bool copy_in(void* destination, u32 length, const void* address);
    bool pin_user_write(void* address, u32 length, u64* physical, user_pin** token);
    bool pin_user_read(const void* address, u32 length, u64* physical, user_pin** token);
    void unpin(user_pin* token);
    core::task<i64> read_registered(const char* path, void* buffer, u32 length,
                                    u64 offset);
    core::task<i64> write_registered(const char* path, const void* buffer, u32 length,
                                     u64 offset);

    void log(const char* source, const char* message);
    void log_u64(const char* source, const char* label, u64 value);
    int  callback_context();

    /// Permanently mark the calling module non-unloadable. Only valid while
    /// the module owns its entrypoint context.
    bool make_resident();

    /// Spawns a detached kernel thread running `entry(argument)`.  The module
    /// must stay resident for as long as the thread can run.
    bool start_thread(void (*entry)(void*), void* argument);

    /// Yields the current kernel thread to the scheduler.
    void yield();

} // namespace astia::module
