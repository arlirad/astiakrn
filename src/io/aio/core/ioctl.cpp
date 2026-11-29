#include <astia/api/netif.h>
#include <astia/api/termios.h>
#include <astia/atomic.hpp>
#include <astia/net/ioctl.hpp>

#include "../memory.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    namespace {
        bool has_parked(const ring_slot& slot) {
            for (u32 i = 0; i < parked_operation_slots; ++i) {
                if (slot.park[i].used && !slot.park[i].done)
                    return true;
            }

            return false;
        }
    } // namespace

    struct ioctl : handler<ioctl, opcode::ioctl> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               astia_sqe sqe, [[maybe_unused]] core::cltoken token) noexcept {
            /* ioctl is a control-plane fence.  Do not consume this SQE
               while an older read/write is parked: otherwise a batch
               containing READ, IOCTL, READ could observe tty state out
               of order.  Returning false leaves SQ head at IOCTL; the
               wake-up path retries it after the parked operation posts. */
            if (has_parked(slot))
                co_return aio_result::retry;

            // ioctl implementations expect a stable kernel object and
            // may both read and write it.  Decode the ABI'sqe typed
            // requests here instead of passing a caller pointer into a
            // device (which was both a TOCTOU and kernel-pointer bug).
            usz  expected = 0;
            bool input = false, output = false;

            if (sqe.offset == TCGETS || sqe.offset == TCSETS || sqe.offset == TCSETSW ||
                sqe.offset == TCSETSF) {
                expected = sizeof(struct termios);
                input    = sqe.offset != TCGETS;
                output   = sqe.offset == TCGETS;
            }
            else if (sqe.offset == TCFLSH) {
                expected = sizeof(int);
                input    = true;
            }
            else if (sqe.offset == TCSBRK || sqe.offset == TCXONC) {
                expected = sizeof(int);
                input    = true;
            }
            else if (sqe.offset == TIOCGWINSZ || sqe.offset == TIOCSWINSZ) {
                expected = sizeof(struct winsize);
                input    = sqe.offset == TIOCSWINSZ;
                output   = sqe.offset == TIOCGWINSZ;
            }
            else if (sqe.offset == TIOCGPGRP || sqe.offset == TIOCSPGRP ||
                     sqe.offset == TIOCGPTN || sqe.offset == TIOCSPTLCK ||
                     sqe.offset == TIOCGPTLCK) {
                expected = sizeof(i32);
                input    = sqe.offset == TIOCSPGRP || sqe.offset == TIOCSPTLCK;
                output   = sqe.offset == TIOCGPGRP || sqe.offset == TIOCGPTN ||
                         sqe.offset == TIOCGPTLCK;
            }
            else if (sqe.offset == TIOCSCTTY) {
                expected = 0;
            }
            else if (sqe.offset == TIOCGNAME) {
                expected = sizeof(struct astia_tty_name);
                output   = true;
            }
            else if (astia::net::is_legacy_ioctl(sqe.offset)) {
                expected = sizeof(astia_ifreq);
                input    = astia::net::legacy_ioctl_input(sqe.offset);
                output   = astia::net::legacy_ioctl_output(sqe.offset);
            }
            else {
                co_return -ENOTTY;
            }

            const auto argument = memory::user_ptr<u8>(sqe.address).validate(expected);

            if (sqe.length != expected || !argument)
                co_return -EFAULT;

            mm::shptr<fs::open_file> handle = file_for(sqe.fd);
            if (!handle)
                co_return -EBADF;

            astia::atomic_thread_fence(astia::memory_order::seq_cst);

            constexpr usz termios_size  = sizeof(struct termios);
            constexpr usz tty_name_size = sizeof(struct astia_tty_name);
            constexpr usz net_size      = sizeof(astia_ifreq);
            constexpr usz ioctl_storage_size =
                termios_size > tty_name_size
                    ? (termios_size > net_size ? termios_size : net_size)
                    : (tty_name_size > net_size ? tty_name_size : net_size);

            alignas(8) u8 ioctl_storage[ioctl_storage_size]{};

            if (input && !memory::copy_in(ioctl_storage, argument.value.bytes(expected)))
                co_return -EFAULT;

            void* kernel_arg =
                expected == 0 ? nullptr : static_cast<void*>(ioctl_storage);

            long rc = 0;

            if (astia::net::is_legacy_ioctl(sqe.offset)) {
                proc::process* current = proc::current_process();
                if (current == nullptr)
                    co_return -ESRCH;

                if (input && current->euid() != 0 &&
                    astia::net::legacy_ioctl_change(sqe.offset))
                    co_return -EPERM;

                auto* request = reinterpret_cast<astia_ifreq*>(ioctl_storage);

                rc = astia::net::legacy_ioctl(sqe.offset, *request);
            }
            else {
                rc = handle->ioctl(sqe.offset, kernel_arg, expected);
            }

            if (rc >= 0 && sqe.offset == TIOCSCTTY)
                rc = proc::acquire_controlling_terminal(handle);

            if (rc >= 0 && output &&
                !memory::copy_out(argument.value.bytes(expected), ioctl_storage))
                co_return -EFAULT;

            astia::atomic_thread_fence(astia::memory_order::seq_cst);

            co_return static_cast<i32>(rc);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor ioctl_descriptor = ioctl::descriptor;
} // namespace astia::io::aio::operations
