#include <astia/arch/tls.hpp>

// TLS register decision for MIPS O32 is still open with the libc/Porter side.
// The thread pointer on O32 is conventionally $29 (sp) or a kernel-managed
// register such as $3; M1 does not enter user mode, so this port reports a
// variant-I offset of 0 (the TCB sits at the thread pointer and the image
// follows it) until that ABI decision is made.
namespace astia::arch {
    u64 tls_thread_pointer_offset() {
        return 0;
    }
} // namespace astia::arch
