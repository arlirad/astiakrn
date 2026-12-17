// 64-bit atomic runtime for RV32.
//
// RV32IMAC has no 64-bit atomics: clang lowers astia::atomic<u64> operations to
// calls of the __atomic_*_8 family.  The port provides them with one global
// lock that also masks interrupts, so a handler on the same hart cannot
// observe (or deadlock on) a half-updated value.  The lock itself is a native
// 32-bit atomic.

#include <astia/arch/cpu.hpp>
#include <astia/atomic.hpp>

#include "csr.hpp"

namespace {
    astia::atomic<astia::u32> lock{0};

    struct lock_guard {
        astia::u32 saved = 0;

        lock_guard() {
            using namespace astia::arch::riscv32;

            saved = csr::read_sstatus() & (astia::u32{1} << 1);

            csr::disable_interrupts();

            while (lock.exchange(1, astia::memory_order::acquire) != 0) {
                astia::arch::cpu::relax();
            }
        }

        ~lock_guard() {
            lock.store(0, astia::memory_order::release);

            if (saved != 0)
                astia::arch::riscv32::csr::enable_interrupts();
        }

        lock_guard(const lock_guard&)            = delete;
        lock_guard& operator=(const lock_guard&) = delete;
    };

    astia::u64 load(const volatile void* pointer) {
        return *static_cast<const volatile astia::u64*>(pointer);
    }

    void store(volatile void* pointer, astia::u64 value) {
        *static_cast<volatile astia::u64*>(pointer) = value;
    }
} // namespace

extern "C" astia::u64 __atomic_load_8(const volatile void* pointer, int) {
    lock_guard guard;

    return load(pointer);
}

extern "C" void __atomic_store_8(volatile void* pointer, astia::u64 value, int) {
    lock_guard guard;

    store(pointer, value);
}

extern "C" astia::u64 __atomic_exchange_8(volatile void* pointer, astia::u64 value, int) {
    lock_guard guard;

    const astia::u64 previous = load(pointer);

    store(pointer, value);

    return previous;
}

extern "C" bool __atomic_compare_exchange_8(volatile void* pointer, void* expected,
                                            astia::u64 desired, bool, int, int) {
    lock_guard guard;

    const astia::u64 current = load(pointer);
    auto*            saved   = static_cast<astia::u64*>(expected);

    if (current == *saved) {
        store(pointer, desired);

        return true;
    }

    *saved = current;

    return false;
}

extern "C" astia::u64 __atomic_fetch_add_8(volatile void* pointer, astia::u64 value,
                                           int) {
    lock_guard guard;

    const astia::u64 previous = load(pointer);

    store(pointer, previous + value);

    return previous;
}

extern "C" astia::u64 __atomic_fetch_sub_8(volatile void* pointer, astia::u64 value,
                                           int) {
    lock_guard guard;

    const astia::u64 previous = load(pointer);

    store(pointer, previous - value);

    return previous;
}

extern "C" astia::u64 __atomic_fetch_and_8(volatile void* pointer, astia::u64 value,
                                           int) {
    lock_guard guard;

    const astia::u64 previous = load(pointer);

    store(pointer, previous & value);

    return previous;
}

extern "C" astia::u64 __atomic_fetch_or_8(volatile void* pointer, astia::u64 value, int) {
    lock_guard guard;

    const astia::u64 previous = load(pointer);

    store(pointer, previous | value);

    return previous;
}

extern "C" astia::u64 __atomic_fetch_xor_8(volatile void* pointer, astia::u64 value,
                                           int) {
    lock_guard guard;

    const astia::u64 previous = load(pointer);

    store(pointer, previous ^ value);

    return previous;
}

extern "C" astia::u64 __atomic_fetch_nand_8(volatile void* pointer, astia::u64 value,
                                            int) {
    lock_guard guard;

    const astia::u64 previous = load(pointer);

    store(pointer, ~(previous & value));

    return previous;
}

extern "C" astia::u64 __atomic_add_fetch_8(volatile void* pointer, astia::u64 value,
                                           int) {
    lock_guard guard;

    const astia::u64 updated = load(pointer) + value;

    store(pointer, updated);

    return updated;
}

extern "C" astia::u64 __atomic_sub_fetch_8(volatile void* pointer, astia::u64 value,
                                           int) {
    lock_guard guard;

    const astia::u64 updated = load(pointer) - value;

    store(pointer, updated);

    return updated;
}

extern "C" astia::u64 __atomic_and_fetch_8(volatile void* pointer, astia::u64 value,
                                           int) {
    lock_guard guard;

    const astia::u64 updated = load(pointer) & value;

    store(pointer, updated);

    return updated;
}

extern "C" astia::u64 __atomic_or_fetch_8(volatile void* pointer, astia::u64 value, int) {
    lock_guard guard;

    const astia::u64 updated = load(pointer) | value;

    store(pointer, updated);

    return updated;
}

extern "C" astia::u64 __atomic_xor_fetch_8(volatile void* pointer, astia::u64 value,
                                           int) {
    lock_guard guard;

    const astia::u64 updated = load(pointer) ^ value;

    store(pointer, updated);

    return updated;
}
