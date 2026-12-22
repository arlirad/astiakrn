#include <astia/arch/armv7/entropy.hpp>
#include <astia/arch/entropy.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

#include "timer.hpp"

namespace astia::arch {
    namespace {
        // The FDT /chosen/rng-seed, handed over once by the boot stage.
        constexpr u32 boot_seed_words = 8;

        u64 boot_seed[boot_seed_words]{};
        u32 boot_seed_count = 0;

        /// Guards the seed words and the count: hardware_random() consumes
        /// them on first use from any context, and install_boot_random_seed()
        /// may run beside it on this SMP port.
        core::spinlock boot_seed_lock;

        // PL031 data register (seconds since the Unix epoch), installed from
        // the FDT when the machine carries the RTC.
        u64 wall_clock_base = 0;

        /// splitmix64 finalizer: spreads one seed word over all bits.
        u64 mix(u64 value) {
            value += 0x9e3779b97f4a7c15ull;
            value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
            value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;

            return value ^ (value >> 31);
        }

        /// Wipe seed slots through a volatile pointer so the stores are not
        /// dead-store eliminated.
        void wipe_seed(u32 from) {
            for (u32 index = from; index < boot_seed_words; ++index) {
                volatile u64* slot = &boot_seed[index];

                *slot = 0;
            }
        }
    } // namespace

    u32 hardware_random(u64* words, u32 capacity) {
        if (words == nullptr || capacity == 0)
            return 0;

        astia::arch::interrupt_spinlock_guard guard(boot_seed_lock);

        // The loader seed is the one source an observer cannot model; the
        // timer reading only decorrelates identical seeds between machines.
        const u64 stamp = astia::arch::armv7::timer::count();

        const u32 count = boot_seed_count < capacity ? boot_seed_count : capacity;

        for (u32 index = 0; index < count; ++index) {
            words[index] =
                mix(boot_seed[index] ^ stamp ^ (static_cast<u64>(index) << 32));
        }

        // Keep the seed words the caller had no room for: they are still
        // unguessable, so only the consumed ones leave the buffer.
        const u32 remaining = boot_seed_count - count;

        for (u32 index = 0; index < remaining; ++index) {
            boot_seed[index] = boot_seed[index + count];
        }

        wipe_seed(remaining);

        boot_seed_count = remaining;

        // Without a loader seed the port has no unmodellable source: the
        // cycle counter and timer ticks are already mixed as weak material
        // by crypto::gather(), and the entropy contract forbids promoting
        // jitter to strong.  Reporting nothing keeps the pool unseeded
        // (EAGAIN) instead of minting predictable keys.
        return count;
    }

    bool wall_clock(u64& stamp) {
        if (wall_clock_base == 0)
            return false;

        // PL031DR: seconds since the Unix epoch, 32 bits wide.
        stamp = *reinterpret_cast<volatile const u32*>(wall_clock_base);

        return true;
    }

    bool set_wall_clock(u64 stamp) {
        if (wall_clock_base == 0)
            return false;

        // PL031: writing the data register loads the counter.
        *reinterpret_cast<volatile u32*>(wall_clock_base) = static_cast<u32>(stamp);

        return true;
    }
} // namespace astia::arch

namespace astia::arch::armv7 {
    bool boot_random_seed_available() {
        astia::arch::interrupt_spinlock_guard guard(boot_seed_lock);

        return boot_seed_count != 0;
    }

    void install_boot_random_seed(const u8* bytes, usz length) {
        if (bytes == nullptr || length == 0)
            return;

        astia::arch::interrupt_spinlock_guard guard(boot_seed_lock);

        constexpr usz bytes_per_word = sizeof(u64);

        wipe_seed(0);

        boot_seed_count = 0;

        // A trailing partial word is kept too: it is zero-padded, not
        // dropped.
        for (usz offset = 0; offset < length && boot_seed_count < boot_seed_words;) {
            const usz available = length - offset;
            const usz take      = available < bytes_per_word ? available : bytes_per_word;

            u64 word = 0;

            for (usz byte = 0; byte < take; ++byte) {
                word |= static_cast<u64>(bytes[offset + byte]) << (8 * byte);
            }

            boot_seed[boot_seed_count++] = word;
            offset += take;
        }
    }

    void install_wall_clock(u64 base) {
        wall_clock_base = base;
    }
} // namespace astia::arch::armv7
