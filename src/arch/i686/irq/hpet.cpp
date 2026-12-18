#include <astia/arch/hpet.hpp>

// The HPET block is optional on QEMU `pc` and the M1 i686 port runs from the
// PIT tick, so this is the "no HPET" implementation the timer contract
// allows.  M3 brings the real MMIO HPET once the APIC/ACPI path exists.

namespace astia::arch::hpet {
    bool initialize(u64 physical_base) {
        (void) physical_base;

        return false;
    }

    bool available() {
        return false;
    }

    u64 read_counter() {
        return 0;
    }

    u64 frequency_hz() {
        return 0;
    }

    u64 elapsed_ns(u64 start_counter) {
        (void) start_counter;

        return 0;
    }

    u64 uptime_ns() {
        return 0;
    }

    u32 comparators() {
        return 0;
    }

    bool counter_64() {
        return false;
    }
} // namespace astia::arch::hpet
