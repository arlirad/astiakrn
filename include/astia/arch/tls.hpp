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

    /// Compose the hooks into the offset of the thread pointer inside the TLS
    /// payload: `lead + delta`.  This locates the TCB self word and is the
    /// offset exec starts from when it publishes AT_ASTIA_TLS_TP; see
    /// <astia/arch/auxv.hpp> for the contract.
    inline u64 tls_tp_offset(u64 lead, u64 tls_span) {
        return static_cast<u64>(static_cast<i64>(lead) +
                                tls_thread_pointer_delta(lead, tls_span));
    }

    /// Convert the loader's stored thread pointer (`_tls_tcb`, the TCB base)
    /// into the value published as AT_ASTIA_TLS_TP.
    ///
    /// The weak default is the identity: most ports program the TCB base into
    /// the hardware TLS register, so the published value is the stored one.
    /// A port whose context conversion adds the Variant I lead to reach the
    /// architectural register (RISC-V: tp = TCB + lead) overrides this so the
    /// auxv value matches what the hardware actually holds.  Keeping the
    /// conversion here means exec and the context code cannot drift apart.
    u64 tls_auxv_thread_pointer(u64 loader_tp);
} // namespace astia::arch
