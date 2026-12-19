// Compiler runtime helpers for the 32-bit SPARC kernel.
//
// Clang lowers 64-bit shifts, 64-bit division and byte/word/halfword atomics
// to libcall names on SPARC V8 because the architecture has no 64-bit
// instructions and no compare-and-swap.  The kernel is freestanding and links
// no compiler-rt or libatomic, so this port supplies the subset the image
// references:
//
//   * 64-bit shifts and unsigned division/modulo (bit-by-bit long division),
//   * leading-zero count,
//   * the __atomic_* entry points, serialized by one test-and-set lock.
//
// The lock masks interrupts to PIL 15 while held, so an IRQ handler on the
// same CPU cannot deadlock on it.  sun4m is a single-CPU target for now.

namespace {
    using u32 = unsigned int;
    using u64 = unsigned long long;
    using u8  = unsigned char;
    using u16 = unsigned short;

    extern "C" u64 __ashldi3(u64 value, int shift);
    extern "C" u64 __lshrdi3(u64 value, int shift);
    extern "C" u64 __ashrdi3(u64 value, int shift);

    union wide {
        u64 value;
        u32 words[2];
    };

    inline u32 high_word(u64 value) {
        wide split;

        split.value = value;

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        return split.words[0];
#else
        return split.words[1];
#endif
    }

    inline u32 low_word(u64 value) {
        wide split;

        split.value = value;

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        return split.words[1];
#else
        return split.words[0];
#endif
    }

    inline u64 join_words(u32 high, u32 low) {
        wide split;

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        split.words[0] = high;
        split.words[1] = low;
#else
        split.words[0] = low;
        split.words[1] = high;
#endif
        return split.value;
    }

    volatile u8 atomic_lock_byte = 0;

    // Live trap nesting (trap.S).  A lock released inside a trap must not
    // restore a PSR recorded before the trap: that PSR can carry a PIL below
    // the device level, and the level-triggered interrupt would then re-enter
    // the dispatcher on top of the active trap chain.
    extern "C" unsigned int trap_nest_depth;

    u32 lock_acquire() {
        u32 psr = 0;

        // Read the interrupted PSR twice: a trap taken at the first RD resumes
        // at the second, so the saved value is always a real one.
        __asm__ volatile("rd %%psr, %0\n\trd %%psr, %0" : "=r"(psr));

        const u32 masked = (psr & ~0xf00u) | 0xf00u;

        /*
         * Raise PIL to 15 and prove it stuck before taking the lock.  A trap
         * taken exactly at the WRPSR resumes after it, so the write can be
         * skipped; acquiring the lock unmasked would let a timer interrupt
         * preempt the holder and then spin forever on the same lock.  The
         * check below retries whenever the mask is not provably in place:
         *   - the RD is preceded by `mov 0`, so a skipped RD reads 0;
         *   - `orcc` forces Z=0, so a skipped SUBCC does not look masked;
         *   - the BNE is duplicated, so one skipped branch still retries.
         */
        __asm__ volatile("mov %0, %%g1\n"
                         "1:\n"
                         "wr %%g1, %%psr\n"
                         "nop\n"
                         "nop\n"
                         "nop\n"
                         "mov 0, %%g2\n"
                         "rd %%psr, %%g2\n"
                         "and %%g2, 0xf00, %%g2\n"
                         "orcc %%g0, 1, %%g0\n"
                         "subcc %%g2, 0xf00, %%g3\n"
                         "bne 1b\n"
                         "nop\n"
                         "bne 1b\n"
                         "nop\n"
                         :
                         : "r"(masked)
                         : "g1", "g2", "g3", "cc", "memory");

        while (true) {
            // Start from "locked": a trap taken at the LDSTUB resumes after
            // it with the destination unchanged, and must retry rather than
            // believe the lock was taken.
            u32 previous = 1;

            __asm__ volatile("ldstub [%1], %0"
                             : "+r"(previous)
                             : "r"(&atomic_lock_byte)
                             : "memory");

            if (previous == 0)
                break;
        }

        __asm__ volatile("stbar" ::: "memory");

        return psr;
    }

    void lock_release(u32 psr) {
        __asm__ volatile("stbar" ::: "memory");

        atomic_lock_byte = 0;

        // Inside a trap the dispatch owns the mask: keep PIL at 15 and let
        // RETT restore the interrupted PSR (same policy as cpu::interrupts).
        if (trap_nest_depth != 0)
            psr |= 0xf00u;

        // Write twice: a trap taken at one WRPSR skips it, and the other
        // still restores the mask.
        __asm__ volatile("wr %0, %%psr\n\tnop\n\tnop\n\tnop\n"
                         "wr %0, %%psr\n\tnop\n\tnop\n\tnop"
                         :
                         : "r"(psr)
                         : "memory");
    }

    void udivmod(u64 numerator, u64 denominator, u64& quotient, u64& remainder) {
        quotient  = 0;
        remainder = 0;

        if (denominator == 0) {
            // Undefined in C++; returning a defined value keeps a caller
            // from trapping forever on the SPARC divide emulation.
            return;
        }

        u64 running = 0;

        for (int bit = 63; bit >= 0; --bit) {
            running = __ashldi3(running, 1) | (__lshrdi3(numerator, bit) & 1u);
            if (running >= denominator) {
                running -= denominator;
                quotient |= __ashldi3(1, bit);
            }
        }

        remainder = running;
    }
} // namespace

extern "C" {
u64 __udivdi3(u64 numerator, u64 denominator) {
    u64 quotient  = 0;
    u64 remainder = 0;

    udivmod(numerator, denominator, quotient, remainder);

    return quotient;
}

u64 __umoddi3(u64 numerator, u64 denominator) {
    u64 quotient  = 0;
    u64 remainder = 0;

    udivmod(numerator, denominator, quotient, remainder);

    return remainder;
}

u64 __ashldi3(u64 value, int shift) {
    if (shift >= 64)
        return 0;

    u32 high = high_word(value);
    u32 low  = low_word(value);

    if (shift >= 32) {
        high = low << (static_cast<u32>(shift) - 32);
        low  = 0;
    }
    else if (shift > 0) {
        const u32 amount = static_cast<u32>(shift);

        high = (high << amount) | (low >> (32 - amount));
        low  = low << amount;
    }

    return join_words(high, low);
}

u64 __lshrdi3(u64 value, int shift) {
    if (shift >= 64)
        return 0;

    u32 high = high_word(value);
    u32 low  = low_word(value);

    if (shift >= 32) {
        low  = high >> (static_cast<u32>(shift) - 32);
        high = 0;
    }
    else if (shift > 0) {
        const u32 amount = static_cast<u32>(shift);

        low  = (low >> amount) | (high << (32 - amount));
        high = high >> amount;
    }

    return join_words(high, low);
}

u64 __ashrdi3(u64 value, int shift) {
    if (shift >= 64)
        return (high_word(value) & 0x80000000u) != 0 ? ~u64{0} : 0;

    u32 high = high_word(value);
    u32 low  = low_word(value);

    const bool negative = (high & 0x80000000u) != 0;

    if (shift >= 32) {
        low  = high >> (static_cast<u32>(shift) - 32);
        high = negative ? 0xffffffffu : 0;
    }
    else if (shift > 0) {
        const u32 amount = static_cast<u32>(shift);

        low  = (low >> amount) | (high << (32 - amount));
        high = high >> amount;

        if (negative)
            high |= ~(0xffffffffu >> amount);
    }

    return join_words(high, low);
}

int __clzsi2(u32 value) {
    int count = 0;

    if (value == 0)
        return 32;

    while ((value & 0x80000000u) == 0) {
        value = value << 1;

        ++count;
    }

    return count;
}

int __clzdi2(u64 value) {
    const u32 high = high_word(value);
    if (high != 0)
        return __clzsi2(high);

    return 32 + __clzsi2(low_word(value));
}

#define ASTIA_ATOMIC_PRIMITIVES(bits, type)                                            \
    type __atomic_load_##bits(const type* pointer, int) {                              \
        const u32  psr   = lock_acquire();                                             \
        const type value = *pointer;                                                   \
        lock_release(psr);                                                             \
        return value;                                                                  \
    }                                                                                  \
    void __atomic_store_##bits(type* pointer, type value, int) {                       \
        const u32 psr = lock_acquire();                                                \
        *pointer      = value;                                                         \
        lock_release(psr);                                                             \
    }                                                                                  \
    type __atomic_exchange_##bits(type* pointer, type value, int) {                    \
        const u32  psr   = lock_acquire();                                             \
        const type prior = *pointer;                                                   \
        *pointer         = value;                                                      \
        lock_release(psr);                                                             \
        return prior;                                                                  \
    }                                                                                  \
    bool __atomic_compare_exchange_##bits(type* pointer, type* expected, type desired, \
                                          bool, int, int) {                            \
        const u32 psr       = lock_acquire();                                          \
        bool      exchanged = false;                                                   \
        if (*pointer == *expected) {                                                   \
            *pointer  = desired;                                                       \
            exchanged = true;                                                          \
        }                                                                              \
        else {                                                                         \
            *expected = *pointer;                                                      \
        }                                                                              \
        lock_release(psr);                                                             \
        return exchanged;                                                              \
    }                                                                                  \
    type __atomic_fetch_add_##bits(type* pointer, type value, int) {                   \
        const u32  psr   = lock_acquire();                                             \
        const type prior = *pointer;                                                   \
        *pointer         = static_cast<type>(prior + value);                           \
        lock_release(psr);                                                             \
        return prior;                                                                  \
    }                                                                                  \
    type __atomic_fetch_sub_##bits(type* pointer, type value, int) {                   \
        const u32  psr   = lock_acquire();                                             \
        const type prior = *pointer;                                                   \
        *pointer         = static_cast<type>(prior - value);                           \
        lock_release(psr);                                                             \
        return prior;                                                                  \
    }                                                                                  \
    type __atomic_fetch_and_##bits(type* pointer, type value, int) {                   \
        const u32  psr   = lock_acquire();                                             \
        const type prior = *pointer;                                                   \
        *pointer         = static_cast<type>(prior & value);                           \
        lock_release(psr);                                                             \
        return prior;                                                                  \
    }                                                                                  \
    type __atomic_fetch_or_##bits(type* pointer, type value, int) {                    \
        const u32  psr   = lock_acquire();                                             \
        const type prior = *pointer;                                                   \
        *pointer         = static_cast<type>(prior | value);                           \
        lock_release(psr);                                                             \
        return prior;                                                                  \
    }                                                                                  \
    type __atomic_fetch_xor_##bits(type* pointer, type value, int) {                   \
        const u32  psr   = lock_acquire();                                             \
        const type prior = *pointer;                                                   \
        *pointer         = static_cast<type>(prior ^ value);                           \
        lock_release(psr);                                                             \
        return prior;                                                                  \
    }                                                                                  \
    type __atomic_add_fetch_##bits(type* pointer, type value, int) {                   \
        const u32 psr     = lock_acquire();                                            \
        *pointer          = static_cast<type>(*pointer + value);                       \
        const type result = *pointer;                                                  \
        lock_release(psr);                                                             \
        return result;                                                                 \
    }                                                                                  \
    type __atomic_sub_fetch_##bits(type* pointer, type value, int) {                   \
        const u32 psr     = lock_acquire();                                            \
        *pointer          = static_cast<type>(*pointer - value);                       \
        const type result = *pointer;                                                  \
        lock_release(psr);                                                             \
        return result;                                                                 \
    }                                                                                  \
    type __atomic_and_fetch_##bits(type* pointer, type value, int) {                   \
        const u32 psr     = lock_acquire();                                            \
        *pointer          = static_cast<type>(*pointer & value);                       \
        const type result = *pointer;                                                  \
        lock_release(psr);                                                             \
        return result;                                                                 \
    }                                                                                  \
    type __atomic_or_fetch_##bits(type* pointer, type value, int) {                    \
        const u32 psr     = lock_acquire();                                            \
        *pointer          = static_cast<type>(*pointer | value);                       \
        const type result = *pointer;                                                  \
        lock_release(psr);                                                             \
        return result;                                                                 \
    }                                                                                  \
    type __atomic_xor_fetch_##bits(type* pointer, type value, int) {                   \
        const u32 psr     = lock_acquire();                                            \
        *pointer          = static_cast<type>(*pointer ^ value);                       \
        const type result = *pointer;                                                  \
        lock_release(psr);                                                             \
        return result;                                                                 \
    }

ASTIA_ATOMIC_PRIMITIVES(1, u8)
ASTIA_ATOMIC_PRIMITIVES(2, u16)
ASTIA_ATOMIC_PRIMITIVES(4, u32)
ASTIA_ATOMIC_PRIMITIVES(8, u64)
} // extern "C"
