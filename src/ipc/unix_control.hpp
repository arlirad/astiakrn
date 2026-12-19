#pragma once

#include <astia/api/aio.h>
#include <astia/common.hpp>
#include <astia/fs.hpp>
#include <astia/mm/share.hpp>
#include <astia/span.hpp>

namespace astia::proc {
    class process;
}

namespace astia::fs {
    inline constexpr u32 unix_control_max_fds   = 16;
    inline constexpr u32 unix_control_max_bytes = 256;

    struct unix_control {
        u32                  offset{};
        u32                  count{};
        mm::shptr<open_file> files[unix_control_max_fds];
    };

    struct unix_control_installation {
        i32              descriptors[unix_control_max_fds]{};
        const open_file* files[unix_control_max_fds]{};
        u32              count{};
    };

    /// True when the control bytes at `offset` are a well-formed ILP32
    /// `struct cmsghdr` (32-bit cmsg_len, 4-byte alignment) carrying
    /// SCM_RIGHTS.  The kernel ABI is the 64-bit astia_cmsghdr, so this is a
    /// sender built against a pre-fix libc; parse_unix_control reports it
    /// instead of a bare EINVAL.  Exposed for the host tests.
    bool is_legacy_ilp32_cmsg(span<const u8> control, u32 offset);

    long parse_unix_control(proc::process& sender, span<const u8> control,
                            mm::shptr<unix_control>& out);
    long build_unix_control(proc::process& receiver, const unix_control& control,
                            u32 flags, span<u8> destination, u32& used, u32& msg_flags,
                            unix_control_installation& installation);
    void rollback_unix_control(proc::process&                   receiver,
                               const unix_control_installation& installation);
} // namespace astia::fs
