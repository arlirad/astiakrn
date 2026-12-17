#include <astia/arch/entropy.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/tls.hpp>
#include <astia/dbg/panic_report.hpp>

// Miscellaneous MIPS64 port hooks: platform identity, entropy sources and the
// panic-report arch accessors.

namespace astia::arch {
    namespace {
        u32 read_count() {
            u32 value = 0;

            __asm__ volatile("mfc0 %0, $9" : "=r"(value));

            return value;
        }
    } // namespace

    const char* machine_name() {
        return "MIPS64 Malta";
    }

    namespace platform {
        u32 online_cpu_count() {
            return 1;
        }
    } // namespace platform

    u32 hardware_random(u64* words, u32 capacity) {
        if (words == nullptr)
            return 0;

        // CP0 Count plus a splitmix64 mixing step.  The counter is the only
        // hardware entropy this stage has; the CSPRNG decides how much it is
        // worth.
        static u64 state = 0x9e3779b97f4a7c15ull;

        for (u32 index = 0; index < capacity; ++index) {
            state += static_cast<u64>(read_count()) + 0x9e3779b97f4a7c15ull;

            u64 value = state;

            value        = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
            value        = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
            words[index] = value ^ (value >> 31);
        }

        return capacity;
    }

    u64 cycle_counter() {
        return read_count();
    }

    bool wall_clock(u64& stamp) {
        (void) stamp;

        return false;
    }

    bool set_wall_clock(u64 stamp) {
        (void) stamp;

        return false;
    }

    const char* panic_arch_name() {
        return "mips64";
    }

    u64 panic_address_space_root() {
        // MIPS has no root-table register: address spaces are TLB ASIDs.
        return 0;
    }

    bool write_combining_supported() {
        // The Malta bring-up maps memory through KSEG0/1 and has no
        // write-combining path yet.
        return false;
    }

    u64 tls_thread_pointer_offset() {
        // Variant I with a 16-byte TCB header: the static TLS image starts at
        // TP + 16 (CP0 UserLocal is the thread pointer).
        return 16;
    }

    u64 interrupt_stack_pointer(const interrupt_frame* frame) {
        return frame != nullptr ? frame->sp : 0;
    }

    namespace {
        [[maybe_unused]] user_fault_handler        fault_handler        = nullptr;
        [[maybe_unused]] user_fault_signal_handler fault_signal_handler = nullptr;
    } // namespace

    bool register_user_fault_handler(user_fault_handler handler) {
        fault_handler = handler;

        return true;
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        fault_signal_handler = handler;

        return true;
    }
} // namespace astia::arch
