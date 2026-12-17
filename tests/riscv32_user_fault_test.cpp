#include <astia/arch/interrupt_frame.hpp>
#include <astia/arch/interrupts.hpp>

#include "../src/arch/riscv32/fault.hpp"
#include "support/test.hpp"

// Host coverage for the riscv32 user-fault dispatch: the resolver is offered
// first, the signal path second, and only the real page-fault causes count.
namespace {
    using namespace astia;
    using astia::arch::interrupt_frame;

    u64  resolver_calls  = 0;
    u64  signal_calls    = 0;
    u64  signal_cause    = 0;
    u64  last_address    = 0;
    bool last_write      = false;
    bool resolver_result = false;

    bool resolver(u64 address, bool write) {
        ++resolver_calls;

        last_address = address;
        last_write   = write;

        return resolver_result;
    }

    bool signal_handler(interrupt_frame*, u64 address, u64 cause) {
        ++signal_calls;

        signal_cause = cause;
        last_address = address;

        return true;
    }

    ASTIA_TEST(riscv32_user_fault_offers_resolver_then_signal) {
        ASTIA_CHECK(arch::register_user_fault_handler(resolver));
        ASTIA_CHECK(arch::register_user_fault_signal_handler(signal_handler));

        interrupt_frame frame{};
        auto*           raw = reinterpret_cast<u32*>(&frame);

        resolver_result = true;

        ASTIA_CHECK(arch::riscv32::handle_user_fault(15, 0x1234, raw));
        ASTIA_CHECK(resolver_calls == 1);
        ASTIA_CHECK(signal_calls == 0);
        ASTIA_CHECK(last_address == 0x1234);
        ASTIA_CHECK(last_write);

        resolver_result = false;

        ASTIA_CHECK(arch::riscv32::handle_user_fault(13, 0x5678, raw));
        ASTIA_CHECK(resolver_calls == 2);
        ASTIA_CHECK(signal_calls == 1);
        ASTIA_CHECK(signal_cause == 13);
        ASTIA_CHECK(last_address == 0x5678);
        ASTIA_CHECK(!last_write);
    }

    ASTIA_TEST(riscv32_user_fault_signals_non_memory_exceptions) {
        ASTIA_CHECK(arch::register_user_fault_handler(resolver));
        ASTIA_CHECK(arch::register_user_fault_signal_handler(signal_handler));

        interrupt_frame frame{};
        auto*           raw = reinterpret_cast<u32*>(&frame);

        const u64 resolver_before = resolver_calls;
        const u64 signal_before   = signal_calls;

        // Illegal instruction: the resolver must not see it, the signal
        // path must.
        ASTIA_CHECK(arch::riscv32::handle_user_fault(2, 0x400020, raw));
        ASTIA_CHECK(resolver_calls == resolver_before);
        ASTIA_CHECK(signal_calls == signal_before + 1);
        ASTIA_CHECK(signal_cause == 2);
    }

    ASTIA_TEST(riscv32_user_fault_cause_classification) {
        ASTIA_CHECK(arch::riscv32::is_user_fault_cause(12));  // instruction
        ASTIA_CHECK(arch::riscv32::is_user_fault_cause(13));  // load
        ASTIA_CHECK(arch::riscv32::is_user_fault_cause(15));  // store
        ASTIA_CHECK(!arch::riscv32::is_user_fault_cause(14)); // reserved
        ASTIA_CHECK(!arch::riscv32::is_user_fault_cause(8));  // ecall from U
        ASTIA_CHECK(!arch::riscv32::is_user_fault_cause(11));

        // stval carries the address for page faults and the load/store
        // misaligned/access faults, but not for illegal instruction or
        // breakpoint.
        ASTIA_CHECK(arch::riscv32::fault_carries_address(4));
        ASTIA_CHECK(arch::riscv32::fault_carries_address(5));
        ASTIA_CHECK(arch::riscv32::fault_carries_address(6));
        ASTIA_CHECK(arch::riscv32::fault_carries_address(7));
        ASTIA_CHECK(arch::riscv32::fault_carries_address(13));
        ASTIA_CHECK(!arch::riscv32::fault_carries_address(2));
        ASTIA_CHECK(!arch::riscv32::fault_carries_address(3));
        ASTIA_CHECK(!arch::riscv32::fault_carries_address(8));
    }
} // namespace
