#include <astia/arch/entropy.hpp>

namespace astia::arch {
    namespace {
        // The FDT /chosen/rng-seed, handed over once.  Entropy gathering runs
        // on first use, after the boot code has installed it.
        constexpr u32 boot_seed_words = 8;

        u64 boot_seed[boot_seed_words]{};
        u32 boot_seed_count = 0;

        // PL031 data register, installed once the FDT has been parsed.
        u64 wall_clock_base = 0;
    } // namespace

    // ARMv8.5 RNDR is optional and this port does not probe or use it.  CNTPCT
    // and the timer are mixed as weak material only; the loader seed is the
    // one strong source, so without it the CSPRNG stays unseeded and callers
    // get EAGAIN instead of predictable bytes.
    u32 hardware_random(u64* words, u32 capacity) {
        const u32 count = boot_seed_count < capacity ? boot_seed_count : capacity;

        for (u32 index = 0; index < count; ++index) {
            words[index] = boot_seed[index];
        }

        for (u32 index = 0; index < boot_seed_count; ++index) {
            boot_seed[index] = 0;
        }

        boot_seed_count = 0;

        return count;
    }

    u64 cycle_counter() {
        u64 value = 0;

        asm volatile("mrs %0, cntpct_el0" : "=r"(value));

        return value;
    }

    bool set_wall_clock(u64 stamp) {
        if (wall_clock_base == 0)
            return false;

        // PL031: writing the data register loads the counter.
        *reinterpret_cast<volatile u32*>(wall_clock_base) = static_cast<u32>(stamp);

        return true;
    }

    bool wall_clock(u64& stamp) {
        if (wall_clock_base == 0)
            return false;

        // PL031DR: seconds since the Unix epoch, 32 bits wide.
        const auto* data = reinterpret_cast<volatile const u32*>(wall_clock_base);

        stamp = *data;

        return true;
    }
} // namespace astia::arch

namespace astia::arch::aarch64 {
    void install_wall_clock(u64 base) {
        wall_clock_base = base;
    }

    void install_boot_random_seed(const u8* bytes, usz length) {
        if (bytes == nullptr || length == 0)
            return;

        const usz bytes_per_word = sizeof(u64);

        boot_seed_count = 0;

        for (usz offset = 0;
             offset + bytes_per_word <= length && boot_seed_count < boot_seed_words;
             offset += bytes_per_word) {
            u64 word = 0;

            for (usz byte = 0; byte < bytes_per_word; ++byte) {
                word |= static_cast<u64>(bytes[offset + byte]) << (8 * byte);
            }

            boot_seed[boot_seed_count++] = word;
        }
    }
} // namespace astia::arch::aarch64
