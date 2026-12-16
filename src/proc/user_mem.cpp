#include "../sys/user_mem.hpp"

#include <astia/proc/user_mem.hpp>
#include <astia/span.hpp>

#include <new>

namespace astia::proc {
    user_pin::~user_pin() {
        release();
    }

    user_pin::user_pin(user_pin&& other) noexcept
        : _value(static_cast<mm::shptr<mm::iovec>&&>(other._value)) {}

    user_pin& user_pin::operator=(user_pin&& other) noexcept {
        if (this != &other) {
            release();

            _value = static_cast<mm::shptr<mm::iovec>&&>(other._value);
        }

        return *this;
    }

    bool user_pin::acquire(void* address, u32 length, io::direction direction,
                           bool allow_kernel_buffer) {
        release();

        if (address == nullptr || length == 0)
            return false;

        _value = mm::shptr<mm::iovec>(new mm::iovec());
        if (!_value)
            return false;

        if (sys::pin_user_span(span<u8>(static_cast<u8*>(address), length), direction,
                               *_value, allow_kernel_buffer) < 0) {
            _value = {};

            return false;
        }

        return true;
    }

    void user_pin::release() {
        _value = {};
    }

    bool pin_user_write(void* address, u32 length, u64* physical, user_pin** token,
                        bool allow_kernel_buffer) {
        if (physical == nullptr || token == nullptr)
            return false;

        *physical = 0;
        *token    = new user_pin();

        if (*token == nullptr || !(*token)->acquire(address, length, io::direction::input,
                                                    allow_kernel_buffer)) {
            delete *token;

            *token = nullptr;

            return false;
        }

        *physical = (*token)->physical();

        // invalid_frame is not a failure of the pin: a kernel-memory range
        // is recorded without frames at all, and a lazy page that could not
        // be materialized has no address either.  A driver sees the sentinel
        // through physical() and must fall back to a bounce buffer (or fail
        // the operation) rather than program it into a descriptor.
        return true;
    }

    bool pin_user_read(const void* address, u32 length, u64* physical, user_pin** token,
                       bool allow_kernel_buffer) {
        if (!pin_user_write(const_cast<void*>(address), length, physical, token,
                            allow_kernel_buffer))
            return false;

        if ((*token)->acquire(const_cast<void*>(address), length, io::direction::output,
                              allow_kernel_buffer))
            return true;

        unpin(*token);

        *token    = nullptr;
        *physical = 0;

        return false;
    }

    void unpin(user_pin* token) {
        delete token;
    }

    bool copy_out(void* address, u32 length, const void* source,
                  bool allow_kernel_buffer) {
        return address != nullptr && source != nullptr && length != 0 &&
               sys::copy_out(span<u8>(static_cast<u8*>(address), length), source,
                             allow_kernel_buffer);
    }

    bool copy_in(void* destination, u32 length, const void* address) {
        return destination != nullptr && address != nullptr && length != 0 &&
               sys::copy_in(
                   destination,
                   span<u8>(const_cast<u8*>(static_cast<const u8*>(address)), length));
    }
} // namespace astia::proc
