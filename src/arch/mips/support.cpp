// Freestanding runtime support for the MIPS bring-up stage.
//
// With -ffreestanding the compiler may still emit calls to the standard
// memory routines (struct zero-initialization becomes memset, copies become
// memcpy/memmove).  The kernel's normal libc provides them in the full graph;
// the self-contained bring-up image links this minimal version instead.
#include <astia/common.hpp>

extern "C" {
// Weak: the generic kernel graph also links libcore, whose strong versions
// win.  The bring-up image links no libc and keeps these.
__attribute__((weak)) void* memset(void* destination, int value, astia::usz count) {
    auto* bytes = static_cast<unsigned char*>(destination);

    for (astia::usz index = 0; index < count; ++index) {
        bytes[index] = static_cast<unsigned char>(value);
    }

    return destination;
}

__attribute__((weak)) void* memcpy(void* destination, const void* source,
                                   astia::usz count) {
    auto*       to   = static_cast<unsigned char*>(destination);
    const auto* from = static_cast<const unsigned char*>(source);

    for (astia::usz index = 0; index < count; ++index) {
        to[index] = from[index];
    }

    return destination;
}

__attribute__((weak)) void* memmove(void* destination, const void* source,
                                    astia::usz count) {
    auto*       to   = static_cast<unsigned char*>(destination);
    const auto* from = static_cast<const unsigned char*>(source);

    if (to < from) {
        for (astia::usz index = 0; index < count; ++index) {
            to[index] = from[index];
        }
    }
    else if (to > from) {
        for (astia::usz index = count; index > 0; --index) {
            to[index - 1] = from[index - 1];
        }
    }

    return destination;
}

__attribute__((weak)) int memcmp(const void* first, const void* second,
                                 astia::usz count) {
    const auto* left  = static_cast<const unsigned char*>(first);
    const auto* right = static_cast<const unsigned char*>(second);

    for (astia::usz index = 0; index < count; ++index) {
        if (left[index] != right[index])
            return left[index] < right[index] ? -1 : 1;
    }

    return 0;
}

// MIPS32 has no 64-bit divide instruction, so clang lowers 64-bit / and %
// to these compiler-runtime helpers.  The kernel links -nostdlib with no
// compiler-rt, and log formatting divides u64 values, so the port provides
// them here.
namespace {
    unsigned long long udivmod64(unsigned long long  numerator,
                                 unsigned long long  denominator,
                                 unsigned long long* remainder) {
        if (denominator == 0) {
            if (remainder != nullptr)
                *remainder = 0;

            return 0;
        }

        unsigned long long quotient = 0;
        unsigned long long rest     = 0;

        for (int bit = 63; bit >= 0; --bit) {
            const unsigned long long carry = rest >> 63;

            rest = (rest << 1) | ((numerator >> bit) & 1ull);

            if (carry != 0 || rest >= denominator) {
                rest -= denominator;
                quotient |= 1ull << bit;
            }
        }

        if (remainder != nullptr)
            *remainder = rest;

        return quotient;
    }

    unsigned long long magnitude(long long value) {
        return value < 0 ? ~static_cast<unsigned long long>(value) + 1ull
                         : static_cast<unsigned long long>(value);
    }
} // namespace

unsigned long long __udivdi3(unsigned long long numerator,
                             unsigned long long denominator) {
    return udivmod64(numerator, denominator, nullptr);
}

unsigned long long __umoddi3(unsigned long long numerator,
                             unsigned long long denominator) {
    unsigned long long remainder = 0;

    (void) udivmod64(numerator, denominator, &remainder);

    return remainder;
}

long long __divdi3(long long numerator, long long denominator) {
    const bool negative = (numerator < 0) != (denominator < 0);

    const unsigned long long quotient =
        udivmod64(magnitude(numerator), magnitude(denominator), nullptr);

    return negative ? -static_cast<long long>(quotient)
                    : static_cast<long long>(quotient);
}

long long __moddi3(long long numerator, long long denominator) {
    unsigned long long remainder = 0;

    (void) udivmod64(magnitude(numerator), magnitude(denominator), &remainder);

    return numerator < 0 ? -static_cast<long long>(remainder)
                         : static_cast<long long>(remainder);
}

// MIPS32 has no 64-bit atomic instruction, so clang lowers 8-byte atomics to
// the libatomic entry points below.  The kernel is uniprocessor: masking
// interrupts makes a read-modify-write indivisible against every other
// execution context on this CPU.
//
// Limitation: this is a uniprocessor runtime.  Interrupt masking does not
// order the access against DMA or another CPU - an SMP MIPS port needs ll/sc
// (or a lock) instead.  Each operation is bracketed by MIPS sync barriers so
// it satisfies the full memory-model contract the compiler assumes, which is
// stronger than any single __ATOMIC_* order the callers pass.
namespace {
    unsigned int irq_save() {
        unsigned int status = 0;

        __asm__ volatile(".set push\n\t.set mips32r2\n\tmfc0 %0, $12, 0\n\t.set pop"
                         : "=r"(status)
                         :
                         : "memory");

        const unsigned int masked = status & ~1u;

        __asm__ volatile(
            ".set push\n\t.set mips32r2\n\tmtc0 %0, $12, 0\n\tehb\n\t.set pop"
            :
            : "r"(masked)
            : "memory");

        return status;
    }

    void irq_restore(unsigned int status) {
        __asm__ volatile(
            ".set push\n\t.set mips32r2\n\tmtc0 %0, $12, 0\n\tehb\n\t.set pop"
            :
            : "r"(status)
            : "memory");
    }

    /// MIPS memory barrier: order the surrounding accesses for the memory
    /// model (and drain buffered stores before interrupts are reopened).
    void fence() {
        __asm__ volatile("sync" ::: "memory");
    }

    using word64 = unsigned long long;

    word64 load64(const volatile void* pointer) {
        return *static_cast<const volatile word64*>(pointer);
    }

    void store64(volatile void* pointer, word64 value) {
        *static_cast<volatile word64*>(pointer) = value;
    }
} // namespace

word64 __atomic_load_8(const volatile void* pointer, int) {
    const unsigned int status = irq_save();

    fence();

    const word64 value = load64(pointer);

    fence();
    irq_restore(status);

    return value;
}

void __atomic_store_8(volatile void* pointer, word64 value, int) {
    const unsigned int status = irq_save();

    fence();

    store64(pointer, value);
    fence();
    irq_restore(status);
}

word64 __atomic_exchange_8(volatile void* pointer, word64 value, int) {
    const unsigned int status = irq_save();

    fence();

    const word64 previous = load64(pointer);

    store64(pointer, value);
    fence();
    irq_restore(status);

    return previous;
}

bool __atomic_compare_exchange_8(volatile void* pointer, void* expected, word64 desired,
                                 bool, int, int) {
    const unsigned int status = irq_save();

    fence();

    auto*        slot    = static_cast<word64*>(expected);
    const word64 current = load64(pointer);

    bool exchanged = false;

    if (current == *slot) {
        store64(pointer, desired);

        exchanged = true;
    }
    else {
        *slot = current;
    }

    fence();
    irq_restore(status);

    return exchanged;
}

#define ASTIA_ATOMIC_FETCH_8(name, expression)               \
    word64 name(volatile void* pointer, word64 value, int) { \
        const unsigned int status = irq_save();              \
                                                             \
        fence();                                             \
                                                             \
        const word64 current = load64(pointer);              \
        const word64 updated = (expression);                 \
                                                             \
        store64(pointer, updated);                           \
        fence();                                             \
        irq_restore(status);                                 \
                                                             \
        return current;                                      \
    }

ASTIA_ATOMIC_FETCH_8(__atomic_fetch_add_8, current + value)
ASTIA_ATOMIC_FETCH_8(__atomic_fetch_sub_8, current - value)
ASTIA_ATOMIC_FETCH_8(__atomic_fetch_and_8, current& value)
ASTIA_ATOMIC_FETCH_8(__atomic_fetch_or_8, current | value)
ASTIA_ATOMIC_FETCH_8(__atomic_fetch_xor_8, current ^ value)
ASTIA_ATOMIC_FETCH_8(__atomic_fetch_nand_8, ~(current& value))

#undef ASTIA_ATOMIC_FETCH_8
}
