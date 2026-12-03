#include <astia/arch/cpu.hpp>

// Kept out of interrupts_host.cpp: targets that compile resume_queue.cpp but
// supply their own CPU stubs would otherwise pull in that translation unit and
// clash on every stub it defines.
namespace astia::arch {
    void cpu::request_reschedule() {
        request_local_reschedule();
    }
} // namespace astia::arch
