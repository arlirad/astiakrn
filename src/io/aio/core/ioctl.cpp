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

        struct request_layout {
            usz  size   = 0;
            bool input  = false;
            bool output = false;
        };

        struct legacy_termios {
            tcflag_t c_iflag;
            tcflag_t c_oflag;
            tcflag_t c_cflag;
            tcflag_t c_lflag;
            cc_t     c_line;
            cc_t     c_cc[11];
            speed_t  c_ispeed;
            speed_t  c_ospeed;
        };

        static_assert(sizeof(legacy_termios) == 36);

        bool is_termios_request(u64 request) {
            return request == TCGETS || request == TCSETS || request == TCSETSW ||
                   request == TCSETSF;
        }

        void expand_legacy_termios(struct termios&       destination,
                                   const legacy_termios& source) {
            destination         = {};
            destination.c_iflag = source.c_iflag;
            destination.c_oflag = source.c_oflag;
            destination.c_cflag = source.c_cflag;
            destination.c_lflag = source.c_lflag;
            destination.c_line  = source.c_line;

            for (usz i = 0; i < sizeof(source.c_cc); ++i) {
                destination.c_cc[i] = source.c_cc[i];
            }

            destination.c_ispeed = source.c_ispeed;
            destination.c_ospeed = source.c_ospeed;
        }

        void shrink_legacy_termios(legacy_termios&       destination,
                                   const struct termios& source) {
            destination         = {};
            destination.c_iflag = source.c_iflag;
            destination.c_oflag = source.c_oflag;
            destination.c_cflag = source.c_cflag;
            destination.c_lflag = source.c_lflag;
            destination.c_line  = source.c_line;

            for (usz i = 0; i < sizeof(destination.c_cc); ++i) {
                destination.c_cc[i] = source.c_cc[i];
            }

            destination.c_ispeed = source.c_ispeed;
            destination.c_ospeed = source.c_ospeed;
        }

        bool builtin_layout(u64 request, request_layout& layout) {
            if (is_termios_request(request)) {
                layout.size   = sizeof(struct termios);
                layout.input  = request != TCGETS;
                layout.output = request == TCGETS;

                return true;
            }

            if (request == TCFLSH) {
                layout.size  = sizeof(int);
                layout.input = true;

                return true;
            }

            if (request == TCSBRK || request == TCXONC) {
                layout.size  = sizeof(int);
                layout.input = true;

                return true;
            }

            if (request == TIOCGWINSZ || request == TIOCSWINSZ) {
                layout.size   = sizeof(struct winsize);
                layout.input  = request == TIOCSWINSZ;
                layout.output = request == TIOCGWINSZ;

                return true;
            }

            if (request == TIOCGPGRP || request == TIOCSPGRP || request == TIOCGPTN ||
                request == TIOCSPTLCK || request == TIOCGPTLCK) {
                layout.size  = sizeof(i32);
                layout.input = request == TIOCSPGRP || request == TIOCSPTLCK;
                layout.output =
                    request == TIOCGPGRP || request == TIOCGPTN || request == TIOCGPTLCK;

                return true;
            }

            if (request == TIOCSCTTY) {
                layout.size = 0;

                return true;
            }

            if (request == TIOCGNAME) {
                layout.size   = sizeof(struct astia_tty_name);
                layout.output = true;

                return true;
            }

            if (request == GFX_IOCTL_IMPORT_DMABUF) {
                layout.size   = sizeof(struct gfx_dmabuf_import);
                layout.input  = true;
                layout.output = true;

                return true;
            }

            if (request < GFX_IOCTL_GET_INFO || request > GFX_IOCTL_DROP_MASTER)
                return false;

            switch (request) {
            case GFX_IOCTL_GET_INFO:
                layout.size   = sizeof(struct gfx_info);
                layout.output = true;

                return true;
            case GFX_IOCTL_ALLOC_BUFFER:
                layout.size   = sizeof(struct gfx_alloc);
                layout.input  = true;
                layout.output = true;

                return true;
            case GFX_IOCTL_FREE_BUFFER:
                layout.size  = sizeof(struct gfx_handle);
                layout.input = true;

                return true;
            case GFX_IOCTL_EXPORT_BUFFER:
                layout.size   = sizeof(struct gfx_fd_export);
                layout.input  = true;
                layout.output = true;

                return true;
            case GFX_IOCTL_IMPORT_BUFFER:
                layout.size   = sizeof(struct gfx_fd_import);
                layout.input  = true;
                layout.output = true;

                return true;
            case GFX_IOCTL_CREATE_SCANOUT:
                layout.size  = sizeof(struct gfx_scanout_desc);
                layout.input = true;

                return true;
            case GFX_IOCTL_PAGE_FLIP:
                layout.size   = sizeof(struct gfx_flip);
                layout.input  = true;
                layout.output = true;

                return true;
            case GFX_IOCTL_WAIT_VBLANK:
                layout.size   = sizeof(struct gfx_vblank);
                layout.input  = true;
                layout.output = true;

                return true;
            case GFX_IOCTL_DESTROY_SCANOUT:
            case GFX_IOCTL_TAKE_MASTER:
            case GFX_IOCTL_DROP_MASTER:
                layout.size = 0;

                return true;
            default:
                return false;
            }
        }

        class ioctl_user_memory final : public fs::ioctl_user_access {
            public:
            explicit ioctl_user_memory(proc::process* owner) : _owner(owner) {}

            bool copy_in(u64 user_address, void* destination, usz bytes) const override {
                if (bytes == 0)
                    return true;

                auto source =
                    memory::user_ptr<u8>(user_address).validate_for(_owner, bytes);
                if (!source)
                    return false;

                return memory::copy_in(_owner, destination, source.value.bytes(bytes));
            }

            bool copy_out(u64 user_address, const void* source,
                          usz bytes) const override {
                if (bytes == 0)
                    return true;

                auto destination =
                    memory::user_ptr<u8>(user_address).validate_for(_owner, bytes);
                if (!destination || !memory::user_span_writable_ok_for(
                                        _owner, destination.value.bytes(bytes)))
                    return false;

                return memory::copy_out_for(_owner, destination.value.bytes(bytes),
                                            source);
            }

            private:
            proc::process* _owner;
        };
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

            auto* current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            request_layout layout{};

            const bool builtin               = builtin_layout(view.request(), layout);
            const bool legacy_termios_layout = is_termios_request(view.request()) &&
                                               view.size() == sizeof(legacy_termios);

            mm::shptr<fs::open_file> handle;

            if (!builtin) {
                handle = file_for(current, view.fd());
                if (!handle)
                    co_return -EBADF;

                fs::ioctl_layout described{};

                if (!handle->ioctl_layout(view.request(), described))
                    co_return -ENOTTY;

                if (described.size > fs::max_ioctl_request_bytes)
                    co_return -EINVAL;

                layout.size   = described.size;
                layout.input  = described.input;
                layout.output = described.output;
            }

            const usz expected = layout.size;
            const usz user_size =
                legacy_termios_layout ? sizeof(legacy_termios) : expected;

            const auto argument =
                memory::user_ptr<u8>(view.argument()).validate_for(current, user_size);

            if (view.size() != user_size || !argument)
                co_return -EFAULT;

            if (!handle) {
                handle = file_for(current, view.fd());
                if (!handle)
                    co_return -EBADF;
            }

            astia::atomic_thread_fence(astia::memory_order::seq_cst);

            alignas(8) u8 ioctl_storage[fs::max_ioctl_request_bytes]{};

            if (layout.input && expected != 0) {
                if (legacy_termios_layout) {
                    legacy_termios legacy{};

                    if (!memory::copy_in(current, &legacy,
                                         argument.value.bytes(sizeof(legacy))))
                        co_return -EFAULT;

                    expand_legacy_termios(
                        *reinterpret_cast<struct termios*>(ioctl_storage), legacy);
                }
                else if (!memory::copy_in(current, ioctl_storage,
                                          argument.value.bytes(expected))) {
                    co_return -EFAULT;
                }
            }

            void* kernel_arg =
                expected == 0 ? nullptr : static_cast<void*>(ioctl_storage);

            long rc = 0;

            if (builtin) {
                rc = handle->ioctl(view.request(), kernel_arg, expected);
            }
            else {
                ioctl_user_memory access{current};

                rc =
                    handle->ioctl_with_user(view.request(), kernel_arg, expected, access);
            }

            if (rc >= 0 && view.request() == TIOCSCTTY)
                rc = proc::acquire_controlling_terminal(handle);

            if (rc >= 0 && layout.output && expected != 0) {
                if (legacy_termios_layout) {
                    legacy_termios legacy{};

                    shrink_legacy_termios(
                        legacy, *reinterpret_cast<const struct termios*>(ioctl_storage));

                    if (!memory::copy_out_for(
                            current, argument.value.bytes(sizeof(legacy)), &legacy))
                        co_return -EFAULT;
                }
                else if (!memory::copy_out_for(current, argument.value.bytes(expected),
                                               ioctl_storage)) {
                    co_return -EFAULT;
                }
            }

            astia::atomic_thread_fence(astia::memory_order::seq_cst);

            co_return static_cast<i32>(rc);
        }
    };

    extern const operation_descriptor ioctl_descriptor = ioctl::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(ioctl);
} // namespace astia::io::aio::operations
