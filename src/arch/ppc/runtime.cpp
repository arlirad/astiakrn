#include "cpu.hpp"

// Minimal compiler runtime for 32-bit PowerPC.  The e500 core has no integer
// divide instruction, so Clang lowers `/` and `%` to these helpers.  The
// implementations are plain restoring division; they use 64-bit intermediates
// (which PPC32 expands inline) but never divide themselves.

extern "C" {
unsigned int __udivsi3(unsigned int numerator, unsigned int denominator) {
    if (denominator == 0)
        return 0;

    unsigned int       quotient  = 0;
    unsigned long long remainder = 0;

    for (int bit = 31; bit >= 0; --bit) {
        remainder = (remainder << 1) | ((numerator >> bit) & 1u);
        if (remainder >= denominator) {
            remainder -= denominator;
            quotient |= 1u << bit;
        }
    }

    return quotient;
}

unsigned int __umodsi3(unsigned int numerator, unsigned int denominator) {
    if (denominator == 0)
        return 0;

    unsigned long long remainder = 0;

    for (int bit = 31; bit >= 0; --bit) {
        remainder = (remainder << 1) | ((numerator >> bit) & 1u);
        if (remainder >= denominator)
            remainder -= denominator;
    }

    return static_cast<unsigned int>(remainder);
}

int __divsi3(int numerator, int denominator) {
    const bool negative = (numerator < 0) != (denominator < 0);

    unsigned int left  = numerator < 0 ? 0u - static_cast<unsigned int>(numerator)
                                       : static_cast<unsigned int>(numerator);
    unsigned int right = denominator < 0 ? 0u - static_cast<unsigned int>(denominator)
                                         : static_cast<unsigned int>(denominator);

    const unsigned int result = __udivsi3(left, right);

    return negative ? -static_cast<int>(result) : static_cast<int>(result);
}

int __modsi3(int numerator, int denominator) {
    const bool negative = numerator < 0;

    unsigned int left  = numerator < 0 ? 0u - static_cast<unsigned int>(numerator)
                                       : static_cast<unsigned int>(numerator);
    unsigned int right = denominator < 0 ? 0u - static_cast<unsigned int>(denominator)
                                         : static_cast<unsigned int>(denominator);

    const unsigned int result = __umodsi3(left, right);

    return negative ? -static_cast<int>(result) : static_cast<int>(result);
}
}

// The bring-up image has no heap; these weak hooks satisfy the C++ deletion
// paths a virtual destructor may emit.  A real allocator can override them
// once the memory subsystem is linked.
__attribute__((weak)) void operator delete(void* pointer) noexcept {
    (void) pointer;
}

__attribute__((weak)) void operator delete(void* pointer, astia::usz size) noexcept {
    (void) pointer;
    (void) size;
}

__attribute__((weak)) void operator delete[](void* pointer) noexcept {
    (void) pointer;
}

__attribute__((weak)) void operator delete[](void* pointer, astia::usz size) noexcept {
    (void) pointer;
    (void) size;
}

// Both images link this runtime; the generic graph also links the C++ ABI
// runtime, whose strong definition replaces this weak fallback.
extern "C" [[noreturn]] __attribute__((weak)) void __cxa_pure_virtual() {
    astia::arch::ppc::halt();
}

// Static C++ objects with destructors register through atexit.  The bring-up
// image has no teardown to run them; the generic graph links the real one.
extern "C" __attribute__((weak)) int atexit(void (*function)(void)) {
    (void) function;

    return 0;
}

// <assert.h> in the ppc overlay: the vendored zstd headers include it.  A
// failed assertion is unrecoverable; park so the debugger can read SRR0.
extern "C" [[noreturn]] void astia_assert_failed(const char*, const char*, unsigned) {
    astia::arch::ppc::halt();
}

// 64-bit division helpers.  The e500 has no 64-bit divide either, and Clang
// lowers 64-bit `/` and `%` to these libcalls.  Plain restoring division, no
// 64-bit division inside.
extern "C" {
unsigned long long __udivdi3(unsigned long long numerator,
                             unsigned long long denominator) {
    if (denominator == 0)
        return 0;

    unsigned long long quotient  = 0;
    unsigned long long remainder = 0;

    for (int bit = 63; bit >= 0; --bit) {
        remainder = (remainder << 1) | ((numerator >> bit) & 1ull);
        if (remainder >= denominator) {
            remainder -= denominator;
            quotient |= 1ull << bit;
        }
    }

    return quotient;
}

unsigned long long __umoddi3(unsigned long long numerator,
                             unsigned long long denominator) {
    if (denominator == 0)
        return 0;

    unsigned long long remainder = 0;

    for (int bit = 63; bit >= 0; --bit) {
        remainder = (remainder << 1) | ((numerator >> bit) & 1ull);
        if (remainder >= denominator)
            remainder -= denominator;
    }

    return remainder;
}

long long __divdi3(long long numerator, long long denominator) {
    const bool negative = (numerator < 0) != (denominator < 0);

    unsigned long long left  = numerator < 0
                                   ? 0ull - static_cast<unsigned long long>(numerator)
                                   : static_cast<unsigned long long>(numerator);
    unsigned long long right = denominator < 0
                                   ? 0ull - static_cast<unsigned long long>(denominator)
                                   : static_cast<unsigned long long>(denominator);

    const unsigned long long result = __udivdi3(left, right);

    return negative ? -static_cast<long long>(result) : static_cast<long long>(result);
}

long long __moddi3(long long numerator, long long denominator) {
    const bool negative = numerator < 0;

    unsigned long long left  = numerator < 0
                                   ? 0ull - static_cast<unsigned long long>(numerator)
                                   : static_cast<unsigned long long>(numerator);
    unsigned long long right = denominator < 0
                                   ? 0ull - static_cast<unsigned long long>(denominator)
                                   : static_cast<unsigned long long>(denominator);

    const unsigned long long result = __umoddi3(left, right);

    return negative ? -static_cast<long long>(result) : static_cast<long long>(result);
}
}

// 64-bit atomics.  e500 only has 32-bit lwarx/stwcx, so Clang calls these
// libatomic entry points instead of inlining.  A single global lock (with
// interrupts masked) makes them correct on one CPU; an interrupt handler that
// takes a 64-bit atomic while the interrupted context holds the lock would
// still deadlock, which is the documented cost of non-lock-free atomics until
// a TLB-free SMP-safe fallback exists.
namespace {
    astia::u8 atomic_lock = 0;

    class atomic_guard {
        public:
        atomic_guard() : _msr(astia::arch::ppc::read_msr()) {
            astia::arch::ppc::write_msr(_msr & ~astia::arch::ppc::msr_external_interrupt);
            asm volatile("isync" : : : "memory");

            while (__atomic_exchange_n(&atomic_lock, astia::u8{1}, __ATOMIC_ACQUIRE) !=
                   0) {
                asm volatile("nop");
            }

            // The exchange expands to lwsync (load-load ordering); isync
            // additionally stops later loads from being speculated before
            // the lock is observed as held.
            asm volatile("isync" : : : "memory");
        }

        ~atomic_guard() {
            __atomic_store_n(&atomic_lock, astia::u8{0}, __ATOMIC_RELEASE);

            astia::arch::ppc::write_msr(_msr);
            asm volatile("isync" : : : "memory");
        }

        atomic_guard(const atomic_guard&)            = delete;
        atomic_guard& operator=(const atomic_guard&) = delete;

        private:
        astia::u32 _msr;
    };

    unsigned long long load_8(const volatile void* pointer) {
        const auto* words = static_cast<const volatile unsigned int*>(pointer);

        const unsigned int high = words[0];
        const unsigned int low  = words[1];

        return (static_cast<unsigned long long>(high) << 32) | low;
    }

    void store_8(volatile void* pointer, unsigned long long value) {
        auto* words = static_cast<volatile unsigned int*>(pointer);

        words[0] = static_cast<unsigned int>(value >> 32);
        words[1] = static_cast<unsigned int>(value);
    }
} // namespace

extern "C" {
unsigned long long __atomic_load_8(const volatile void* pointer, int) {
    atomic_guard guard;

    return load_8(pointer);
}

void __atomic_store_8(volatile void* pointer, unsigned long long value, int) {
    atomic_guard guard;

    store_8(pointer, value);
}

unsigned long long __atomic_exchange_8(volatile void* pointer, unsigned long long value,
                                       int) {
    atomic_guard guard;

    const unsigned long long previous = load_8(pointer);

    store_8(pointer, value);

    return previous;
}

bool __atomic_compare_exchange_8(volatile void* pointer, void* expected,
                                 unsigned long long desired, bool, int, int) {
    atomic_guard guard;

    auto* expected_value = static_cast<unsigned long long*>(expected);

    const unsigned long long observed = load_8(pointer);

    if (observed != *expected_value) {
        *expected_value = observed;

        return false;
    }

    store_8(pointer, desired);

    return true;
}

unsigned long long __atomic_fetch_add_8(volatile void* pointer, unsigned long long value,
                                        int) {
    atomic_guard guard;

    const unsigned long long previous = load_8(pointer);

    store_8(pointer, previous + value);

    return previous;
}

unsigned long long __atomic_fetch_sub_8(volatile void* pointer, unsigned long long value,
                                        int) {
    atomic_guard guard;

    const unsigned long long previous = load_8(pointer);

    store_8(pointer, previous - value);

    return previous;
}

unsigned long long __atomic_fetch_and_8(volatile void* pointer, unsigned long long value,
                                        int) {
    atomic_guard guard;

    const unsigned long long previous = load_8(pointer);

    store_8(pointer, previous & value);

    return previous;
}

unsigned long long __atomic_fetch_or_8(volatile void* pointer, unsigned long long value,
                                       int) {
    atomic_guard guard;

    const unsigned long long previous = load_8(pointer);

    store_8(pointer, previous | value);

    return previous;
}

unsigned long long __atomic_fetch_xor_8(volatile void* pointer, unsigned long long value,
                                        int) {
    atomic_guard guard;

    const unsigned long long previous = load_8(pointer);

    store_8(pointer, previous ^ value);

    return previous;
}
}
