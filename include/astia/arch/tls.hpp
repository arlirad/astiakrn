#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// Offset from the thread pointer to the first byte of the static TLS
    /// image (ELF TLS variant I: the TCB sits at the thread pointer and the
    /// image follows it).  Variant II ports return 0: the image ends at the
    /// thread pointer and the TCB follows it.
    ///
    /// The ELF loader and the thread-cloning path size and place the TLS
    /// payload from this value; the compiler and linker already baked the
    /// matching TP-relative offsets into the executable.
    u64 tls_thread_pointer_offset();

    /// Signed distance from the start of the static TLS image to the thread
    /// pointer.  The default keeps Variant I (`-lead`) and the Variant II
    /// end-of-image layout (`tls_span`); ppc64 overrides it because the
    /// PowerPC ABI puts TP a fixed 0x7000 bytes into the block.
    i64 tls_thread_pointer_delta(u64 lead, u64 tls_span);
} // namespace astia::arch
