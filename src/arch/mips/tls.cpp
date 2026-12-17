#include <astia/arch/tls.hpp>

// TLS register decision for MIPS O32 is still open with the libc/Porter side.
// Porter uses CP0 UserLocal (hwreg 29), with a variant-I TCB offset of 16.
namespace astia::arch {
    u64 tls_thread_pointer_offset() {
        return 16;
    }
} // namespace astia::arch
