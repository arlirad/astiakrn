#include "unix_control.hpp"

#include <astia/api/errno.h>
#if !defined(ASTIA_UNIX_CONTROL_NO_LOG)
#include <astia/atomic.hpp>
#include <astia/log.hpp>
#endif

#include "../proc/process.hpp"

namespace astia::fs {
    namespace {
#if !defined(ASTIA_UNIX_CONTROL_NO_LOG)
        /// This module's log source.
        using logs = astia::log::context<"fs">::child<"unix_control">;

        /// Warn once per boot: a mis-built sender would otherwise spam the
        /// log with one line per rejected message.
        void warn_legacy_ilp32_cmsg() {
            static astia::atomic<bool> warned{false};

            if (warned.exchange(true))
                return;

            logs::warning("SCM_RIGHTS control uses the legacy 32-bit "
                          "cmsghdr layout; the kernel ABI is 64-bit "
                          "(see <astia/api/aio.h>), rebuild the sender "
                          "with a 64-bit cmsg_len");
        }
#endif

        /// CMSG_ALIGN is 8 on every target, ILP32 included: the wire header
        /// carries a 64-bit cmsg_len (see <astia/api/aio.h>).
        constexpr u32 cmsg_alignment = sizeof(u64);

        constexpr u32 align_cmsg(u32 value) {
            return (value + cmsg_alignment - 1) & ~(cmsg_alignment - 1);
        }
    } // namespace

    bool is_legacy_ilp32_cmsg(span<const u8> control, u32 offset) {
        if (offset > control.length() || control.length() - offset < 3 * sizeof(i32))
            return false;

        const u8* data = control.data() + offset;

        u32 length = 0;
        i32 level  = 0;
        i32 type   = 0;

        __builtin_memcpy(&length, data, sizeof length);
        __builtin_memcpy(&level, data + sizeof length, sizeof level);
        __builtin_memcpy(&type, data + sizeof length + sizeof level, sizeof type);

        return length >= 3 * sizeof(i32) && length <= control.length() - offset &&
               length % sizeof(i32) == 0 && level == SOL_SOCKET &&
               type == ASTIA_SCM_RIGHTS;
    }

    long parse_unix_control(proc::process& sender, span<const u8> control,
                            mm::shptr<unix_control>& out) {
        if (control.empty()) {
            out = {};

            return 0;
        }

        if (control.length() > unix_control_max_bytes)
            return -EINVAL;

        auto result = mm::share<unix_control>();
        if (!result)
            return -ENOMEM;

        u32 offset = 0;

        while (offset < control.length()) {
            if (control.length() - offset < sizeof(astia_cmsghdr)) {
                // A pre-fix ILP32 sender writes a 12-byte header; report it
                // instead of a bare EINVAL before rejecting the message.
                if (is_legacy_ilp32_cmsg(control, offset)) {
#if !defined(ASTIA_UNIX_CONTROL_NO_LOG)
                    warn_legacy_ilp32_cmsg();
#endif
                }

                return -EINVAL;
            }

            astia_cmsghdr header{};

            __builtin_memcpy(&header, control.data() + offset, sizeof header);

            if (header.cmsg_len < sizeof(astia_cmsghdr) ||
                header.cmsg_len > control.length() - offset) {
                if (is_legacy_ilp32_cmsg(control, offset)) {
#if !defined(ASTIA_UNIX_CONTROL_NO_LOG)
                    warn_legacy_ilp32_cmsg();
#endif
                }

                return -EINVAL;
            }

            if (header.cmsg_level != SOL_SOCKET || header.cmsg_type != ASTIA_SCM_RIGHTS)
                return -EINVAL;

            const u32 payload = static_cast<u32>(header.cmsg_len - sizeof header);

            if (payload == 0 || payload % sizeof(i32) != 0)
                return -EINVAL;

            const u32 count = payload / sizeof(i32);

            if (count > unix_control_max_fds - result->count)
                return -EINVAL;

            for (u32 i = 0; i < count; ++i) {
                i32 raw_fd = 0;

                __builtin_memcpy(
                    &raw_fd, control.data() + offset + sizeof header + i * sizeof(i32),
                    sizeof raw_fd);

                auto file = sender.descriptor(fd_t{raw_fd});
                if (!file)
                    return -EBADF;

                result->files[result->count++] = file;
            }

            const u32 next = offset + align_cmsg(static_cast<u32>(header.cmsg_len));

            if (next > control.length()) {
                if (offset + header.cmsg_len != control.length())
                    return -EINVAL;

                offset = control.length();
            }
            else {
                offset = next;
            }
        }

        out = result;

        return 0;
    }

    long build_unix_control(proc::process& receiver, const unix_control& control,
                            u32 flags, span<u8> destination, u32& used, u32& msg_flags,
                            unix_control_installation& installation) {
        used         = 0;
        msg_flags    = 0;
        installation = {};

        if (control.count == 0)
            return 0;

        const u32 payload  = control.count * sizeof(i32);
        const u32 cmsg_len = align_cmsg(sizeof(astia_cmsghdr)) + payload;
        const u32 total    = align_cmsg(cmsg_len);

        // The receive direction never sees the legacy layout: this builds the
        // one 64-bit wire header, and a destination too small for it is
        // reported with ASTIA_MSG_CTRUNC instead.
        if (destination.length() < total) {
            msg_flags |= ASTIA_MSG_CTRUNC;

            return 0;
        }

        const u32 descriptor_flags =
            (flags & ASTIA_MSG_CMSG_CLOEXEC) != 0 ? ASTIA_FD_CLOEXEC : 0;

        for (u32 i = 0; i < control.count; ++i) {
            bool placed = false;

            for (i32 raw = 3; raw < static_cast<i32>(proc::max_process_fds); ++raw) {
                const fd_t fd{raw};

                if (receiver.descriptor(fd))
                    continue;

                if (!receiver.set_descriptor(fd, control.files[i], descriptor_flags))
                    break;

                installation.descriptors[installation.count] = raw;
                installation.files[installation.count]       = control.files[i].get();

                ++installation.count;

                placed = true;

                break;
            }

            if (!placed) {
                rollback_unix_control(receiver, installation);

                installation = {};

                return -EMFILE;
            }
        }

        astia_cmsghdr header{cmsg_len, SOL_SOCKET, ASTIA_SCM_RIGHTS};

        __builtin_memcpy(destination.data(), &header, sizeof header);
        __builtin_memcpy(destination.data() + sizeof header, installation.descriptors,
                         payload);

        for (u32 i = sizeof header + payload; i < total; ++i) {
            destination[i] = 0;
        }

        used = total;

        return 0;
    }

    void rollback_unix_control(proc::process&                   receiver,
                               const unix_control_installation& installation) {
        for (u32 i = 0; i < installation.count; ++i) {
            const fd_t fd{installation.descriptors[i]};

            if (receiver.descriptor(fd).get() == installation.files[i])
                (void) receiver.clear_descriptor(fd);
        }
    }
} // namespace astia::fs
