#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/crypto/csprng.hpp>
#include <astia/crypto/random.hpp>

#include "proc.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    static_assert(crypto::csprng::max_request == ASTIA_GETRANDOM_MAX);

    struct getrandom : sys::syscall_handler<getrandom, sys::syscall_id::getrandom,
                                            sys::syscall_mode::sync> {
        static i64 invoke(sys::user_ptr<u8> buffer, u64 length, u32 flags) {
            if (current_process() == nullptr)
                return -ESRCH;

            // Linux getrandom flags: GRND_NONBLOCK may return EAGAIN,
            // GRND_RANDOM selects the blocking pool (both pools block until
            // seeded here), everything else is reserved.
            constexpr u32 grnd_nonblock = 0x0001;
            constexpr u32 grnd_random   = 0x0002;

            if ((flags & ~(grnd_nonblock | grnd_random)) != 0 ||
                length > ASTIA_GETRANDOM_MAX)
                return -EINVAL;

            if (length == 0)
                return 0;

            const auto destination = buffer.validate(static_cast<usz>(length));
            if (!destination)
                return -EFAULT;

            // Stage through kernel memory: the pool must not write through a
            // caller-owned address, even one that just validated.
            constexpr usz chunk_size = 128;
            u8            chunk[chunk_size];
            u64           done = 0;

            while (done < length) {
                const usz count = length - done < chunk_size ? length - done : chunk_size;

                while (!crypto::random_bytes(chunk, count)) {
                    // flags == 0 must block until the CSPRNG is seeded, as on
                    // Linux.  Only GRND_NONBLOCK may surface EAGAIN; the
                    // spin lets interrupts (and later entropy) make progress.
                    if ((flags & grnd_nonblock) != 0)
                        return done == 0 ? -EAGAIN : static_cast<i64>(done);

                    astia::arch::cpu::relax();
                }

                const u64 address = reinterpret_cast<u64>(destination.value.get()) + done;

                if (!sys::copy_out(span<u8>::bytes(address, count), chunk))
                    return done == 0 ? -EFAULT : static_cast<i64>(done);

                done += count;
            }

            return static_cast<i64>(length);
        }
    };
} // namespace astia::proc::syscalls
