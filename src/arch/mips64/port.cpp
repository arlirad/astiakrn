#include <astia/arch/cpu.hpp>
#include <astia/arch/entropy.hpp>
#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/tls.hpp>
#include <astia/common.hpp>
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

        void debug_exit(u32 status) {
            (void) status;

            // Malta FPGA SOFTRES: writing 0x42 requests a system reset.  The
            // smoke runs with -no-reboot, so QEMU exits instead of rebooting.
            *reinterpret_cast<volatile u32*>(0xffffffffbf000500ull) = 0x42;

            while (true) {
                __asm__ volatile("wait");
            }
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

    namespace {
        void emit_hex(dbg::sink_fn sink, void* context, const char* name, u64 value) {
            char buffer[40];
            usz  used = 0;

            while (name[used] != '\0' && used < 24) {
                buffer[used] = name[used];

                ++used;
            }

            buffer[used++] = '=';
            buffer[used++] = '0';
            buffer[used++] = 'x';

            for (u32 index = 0; index < 16; ++index) {
                const u32 shift = (15 - index) * 4;
                const u32 digit = static_cast<u32>((value >> shift) & 0xfu);

                buffer[used++] =
                    static_cast<char>(digit < 10 ? '0' + digit : 'a' + (digit - 10));
            }

            sink(context, buffer, static_cast<u32>(used));
        }
    } // namespace

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        if (sink == nullptr)
            return;

        if (frame == nullptr) {
            u64 epc = 0;

            __asm__ volatile("dmfc0 %0, $14" : "=r"(epc));

            emit_hex(sink, context, "epc", epc);

            return;
        }

        const auto& registers = *static_cast<const interrupt_frame*>(frame);

        emit_hex(sink, context, "epc", registers.epc);
        emit_hex(sink, context, "status", registers.status);
        emit_hex(sink, context, "badvaddr", registers.badvaddr);
        emit_hex(sink, context, "sp", registers.sp);
        emit_hex(sink, context, "ra", registers.ra);
        emit_hex(sink, context, "a0", registers.a0);
        emit_hex(sink, context, "a1", registers.a1);
        emit_hex(sink, context, "a2", registers.a2);
        emit_hex(sink, context, "a3", registers.a3);
    }

    void sync_instruction_cache(void* base, usz size) {
        if (base == nullptr || size == 0)
            return;

        // Canonical instruction-modification sequence: write back and
        // invalidate every data line covering the range, sync, invalidate
        // every instruction line, then ehb.  The range is a KSEG0 alias, so
        // the virtual addresses the caches index are the ones code executes
        // from.  `cache` is MIPS III, available on every MIPS64 CPU (synci
        // would need MIPS64r2).
        auto* bytes = static_cast<u8*>(base);

        for (usz offset = 0; offset < size; offset += astia::cache_line_bytes) {
            __asm__ volatile("cache 0x15, 0(%0)" : : "r"(bytes + offset) : "memory");
        }

        __asm__ volatile("sync" ::: "memory");

        for (usz offset = 0; offset < size; offset += astia::cache_line_bytes) {
            __asm__ volatile("cache 0x10, 0(%0)" : : "r"(bytes + offset) : "memory");
        }

        __asm__ volatile("ehb" ::: "memory");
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

    namespace {
        [[maybe_unused]] user_fault_handler fault_handler        = nullptr;
        user_fault_signal_handler           fault_signal_handler = nullptr;
    } // namespace

    bool register_user_fault_handler(user_fault_handler handler) {
        fault_handler = handler;

        return true;
    }

    /// Refill helper: let the process layer materialize a lazy page before
    /// the TLB entry is installed.  True when the handler resolved it.
    bool offer_user_fault(u64 address, bool write) {
        return fault_handler != nullptr && fault_handler(address, write);
    }

    bool register_user_fault_signal_handler(user_fault_signal_handler handler) {
        fault_signal_handler = handler;

        return true;
    }

    /// Exception entry helper: offer an unrepairable user fault to the process
    /// layer, which may redirect the frame at a signal handler.
    bool offer_user_fault_signal(interrupt_frame* frame, u64 address, u64 error) {
        return fault_signal_handler != nullptr &&
               fault_signal_handler(frame, address, error);
    }
} // namespace astia::arch
