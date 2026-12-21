#include <astia/api/gfx.h>
#include <astia/api/termios.h>
#include <astia/atomic.hpp>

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

    struct ioctl_view : op_view {
        using op_view::op_view;

        u64 request() const {
            return offset();
        }

        u64 argument() const {
            return address();
        }

        u32 size() const {
            return length();
        }
    };

    struct ioctl : handler<ioctl, opcode::ioctl, ioctl_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               ioctl_view view, [[maybe_unused]] core::cltoken token) noexcept {
            /* ioctl is a control-plane fence.  Do not consume this SQE
               while an older read/write is parked: otherwise a batch
               containing READ, IOCTL, READ could observe tty state out
               of order.  Returning false leaves SQ head at IOCTL; the
               wake-up path retries it after the parked operation posts. */
            if (has_parked(slot))
                co_return aio_result::retry;

            // ioctl implementations expect a stable kernel object and
            // may both read and write it.  Decode the ABI'view.raw typed
            // requests here instead of passing a caller pointer into a
            // device (which was both a TOCTOU and kernel-pointer bug).
            usz  expected = 0;
            bool input = false, output = false;

            if (view.request() == TCGETS || view.request() == TCSETS ||
                view.request() == TCSETSW || view.request() == TCSETSF) {
                expected = sizeof(struct termios);
                input    = view.request() != TCGETS;
                output   = view.request() == TCGETS;
            }
            else if (view.request() == TCFLSH) {
                expected = sizeof(int);
                input    = true;
            }
            else if (view.request() == TCSBRK || view.request() == TCXONC) {
                expected = sizeof(int);
                input    = true;
            }
            else if (view.request() == TIOCGWINSZ || view.request() == TIOCSWINSZ) {
                expected = sizeof(struct winsize);
                input    = view.request() == TIOCSWINSZ;
                output   = view.request() == TIOCGWINSZ;
            }
            else if (view.request() == TIOCGPGRP || view.request() == TIOCSPGRP ||
                     view.request() == TIOCGPTN || view.request() == TIOCSPTLCK ||
                     view.request() == TIOCGPTLCK) {
                expected = sizeof(i32);
                input    = view.request() == TIOCSPGRP || view.request() == TIOCSPTLCK;
                output   = view.request() == TIOCGPGRP || view.request() == TIOCGPTN ||
                         view.request() == TIOCGPTLCK;
            }
            else if (view.request() == TIOCSCTTY) {
                expected = 0;
            }
            else if (view.request() == TIOCGNAME) {
                expected = sizeof(struct astia_tty_name);
                output   = true;
            }
            else if (view.request() >= GFX_IOCTL_GET_INFO &&
                     view.request() <= GFX_IOCTL_DROP_MASTER) {
                switch (view.request()) {
                case GFX_IOCTL_GET_INFO:
                    expected = sizeof(struct gfx_info);
                    output   = true;

                    break;
                case GFX_IOCTL_ALLOC_BUFFER:
                    expected = sizeof(struct gfx_alloc);
                    input    = true;
                    output   = true;

                    break;
                case GFX_IOCTL_FREE_BUFFER:
                    expected = sizeof(struct gfx_handle);
                    input    = true;

                    break;
                case GFX_IOCTL_EXPORT_BUFFER:
                    expected = sizeof(struct gfx_fd_export);
                    input    = true;
                    output   = true;

                    break;
                case GFX_IOCTL_IMPORT_BUFFER:
                    expected = sizeof(struct gfx_fd_import);
                    input    = true;
                    output   = true;

                    break;
                case GFX_IOCTL_CREATE_SCANOUT:
                    expected = sizeof(struct gfx_scanout_desc);
                    input    = true;

                    break;
                case GFX_IOCTL_PAGE_FLIP:
                    expected = sizeof(struct gfx_flip);
                    input    = true;
                    output   = true;

                    break;
                case GFX_IOCTL_WAIT_VBLANK:
                    expected = sizeof(struct gfx_vblank);
                    input    = true;
                    output   = true;

                    break;
                case GFX_IOCTL_DESTROY_SCANOUT:
                case GFX_IOCTL_TAKE_MASTER:
                case GFX_IOCTL_DROP_MASTER:
                    expected = 0;

                    break;
                default:
                    co_return -ENOTTY;
                }
            }
            else {
                co_return -ENOTTY;
            }

            const auto argument =
                memory::user_ptr<u8>(view.argument()).validate(expected);

            if (view.size() != expected || !argument)
                co_return -EFAULT;

            mm::shptr<fs::open_file> handle = file_for(view.fd());
            if (!handle)
                co_return -EBADF;

            astia::atomic_thread_fence(astia::memory_order::seq_cst);

            constexpr usz termios_size  = sizeof(struct termios);
            constexpr usz tty_name_size = sizeof(struct astia_tty_name);
            constexpr usz gfx_size      = sizeof(struct gfx_alloc);
            constexpr usz ioctl_storage_size =
                termios_size > tty_name_size
                    ? (termios_size > gfx_size ? termios_size : gfx_size)
                    : (tty_name_size > gfx_size ? tty_name_size : gfx_size);

            alignas(8) u8 ioctl_storage[ioctl_storage_size]{};

            if (input && !memory::copy_in(ioctl_storage, argument.value.bytes(expected)))
                co_return -EFAULT;

            void* kernel_arg =
                expected == 0 ? nullptr : static_cast<void*>(ioctl_storage);

            long rc = 0;

            rc = handle->ioctl(view.request(), kernel_arg, expected);

            if (rc >= 0 && view.request() == TIOCSCTTY)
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
