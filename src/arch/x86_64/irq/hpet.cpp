#include <astia/arch/hpet.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/log.hpp>
#include <astia/mm/kernel_mapping.hpp>

// ACPI HPET block: a free-running main counter with a femtosecond period in
// its capabilities register.  The counter is used as a calibration source
// for the LAPIC timer and as a high-resolution clock read; it does not
// replace the per-CPU tick.

using logs = astia::log::context<"arch">::child<"hpet">;

namespace astia::arch::hpet {
    namespace {
        constexpr u64 reg_capabilities = 0x000 / 8;
        constexpr u64 reg_config       = 0x010 / 8;
        constexpr u64 reg_main_counter = 0x0F0 / 8;

        constexpr u64 config_enable    = 1ull << 0;
        constexpr u64 config_legacy_rt = 1ull << 1;

        volatile u64*       regs             = nullptr;
        u64                 hz               = 0;
        u64                 period_fs        = 0;
        u32                 comparator_count = 0;
        bool                wide_counter     = false;
        u64                 start_counter    = 0;
        mm::kernel_mapping* mapping          = nullptr;
    } // namespace

    bool initialize(u64 physical_base) {
        if (regs != nullptr)
            return true;

        if (physical_base == 0)
            return false;

        auto* owned_mapping = new mm::kernel_mapping{};

        if (owned_mapping == nullptr ||
            !owned_mapping->map(physical_base, mm::page_size,
                                mm::mapping_flags::present | mm::mapping_flags::writable |
                                    mm::mapping_flags::cache_disable |
                                    mm::mapping_flags::no_execute)) {
            delete owned_mapping;

            return false;
        }

        auto* block = static_cast<volatile u64*>(owned_mapping->mapped_address());

        const u64 capabilities = block[reg_capabilities];

        period_fs = capabilities >> 32;

        if (period_fs == 0 || period_fs > 1'000'000'000'000'000ull) {
            delete owned_mapping;

            return false;
        }

        hz = 1'000'000'000'000'000ull / period_fs;
        if (hz == 0) {
            delete owned_mapping;

            return false;
        }

        comparator_count = static_cast<u32>(((capabilities >> 8) & 0x1F) + 1);
        wide_counter     = ((capabilities >> 13) & 1) != 0;

        u64 config = block[reg_config];

        config |= config_enable;
        config &= ~config_legacy_rt;
        block[reg_config] = config;

        asm volatile("mfence" ::: "memory");

        mapping       = owned_mapping;
        regs          = block;
        start_counter = read_counter();

        logs::info("base=%llx hz=%llu period=%llu comps=%u wide=%u",
                   static_cast<unsigned long long>(physical_base),
                   static_cast<unsigned long long>(hz),
                   static_cast<unsigned long long>(period_fs), comparator_count,
                   wide_counter ? 1u : 0u);

        return true;
    }

    bool available() {
        return regs != nullptr;
    }

    u64 read_counter() {
        if (regs == nullptr)
            return 0;

        const u64 value = regs[reg_main_counter];

        return wide_counter ? value : (value & 0xFFFFFFFFull);
    }

    u64 frequency_hz() {
        return hz;
    }

    u64 uptime_ns() {
        return elapsed_ns(start_counter);
    }

    u64 elapsed_ns(u64 start_counter) {
        if (regs == nullptr || hz == 0)
            return 0;

        u64 delta = read_counter() - start_counter;

        if (!wide_counter)
            delta &= 0xFFFFFFFFull;

        return (delta / hz) * 1'000'000'000ull + ((delta % hz) * 1'000'000'000ull) / hz;
    }

    u32 comparators() {
        return comparator_count;
    }

    bool counter_64() {
        return wide_counter;
    }
} // namespace astia::arch::hpet
