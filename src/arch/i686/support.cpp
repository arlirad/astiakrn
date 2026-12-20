// Freestanding runtime support for the i686 stage.
//
// With -ffreestanding the compiler may still emit calls to the standard
// memory routines (struct zero-initialization becomes memset, copies become
// memcpy/memmove).  The kernel's normal libc provides them in the full
// graph; the self-contained bring-up image links this minimal version
// instead, exactly as the other 32-bit port does.
//
// The definitions are weak: the generic kernel graph links libcore's strong
// ones, while the bring-up image (no libc) resolves to these.

#include <astia/common.hpp>

extern "C" {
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
}

// ---- compiler runtime the 32-bit target lowers to -------------------------
//
// i386 has no 64-bit atomic instruction beyond cmpxchg8b/xchg8b, so clang
// emits calls to libatomic's generic entry points for 8-byte atomics.  The
// generic ones are provided here instead of linking libatomic, whose lock
// fallback would pull in pthread.
//
// 8-byte accesses use the uniprocessor approach the MIPS port also uses:
// mask interrupts around a plain (two 32-bit) load/store.  That is atomic
// against interrupt handlers, which is the only concurrency the kernel has
// before SMP; a locked cmpxchg8b emulation is both harder to get right and
// needs 8-byte alignment the ABI does not guarantee on i386.  SMP will
// replace this with a per-word spinlock or the hardware locked path.

extern "C" {
void* __memcpy_chk(void* destination, const void* source, astia::usz count,
                   astia::usz destination_size) {
    (void) destination_size;

    return memcpy(destination, source, count);
}

void* __memset_chk(void* destination, int value, astia::usz count,
                   astia::usz destination_size) {
    (void) destination_size;

    return memset(destination, value, count);
}

void* __memmove_chk(void* destination, const void* source, astia::usz count,
                    astia::usz destination_size) {
    (void) destination_size;

    return memmove(destination, source, count);
}

namespace {
#if defined(ASTIA_HOST_TEST)
    // The host repro runs in user mode: there is no interrupt gate to mask
    // and the allocator exercise is single-threaded.
    astia::u32 interrupt_save() {
        return 0;
    }

    void interrupt_restore(astia::u32) {}
#else
    astia::u32 interrupt_save() {
        astia::u32 flags = 0;

        __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");

        return flags;
    }

    void interrupt_restore(astia::u32 flags) {
        __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
    }
#endif

    astia::u64 load_64(const volatile astia::u64* pointer) {
        const auto*      words = reinterpret_cast<const volatile astia::u32*>(pointer);
        const astia::u64 low   = words[0];
        const astia::u64 high  = words[1];

        return (high << 32) | low;
    }

    void store_64(volatile astia::u64* pointer, astia::u64 value) {
        auto* words = reinterpret_cast<volatile astia::u32*>(pointer);

        words[0] = static_cast<astia::u32>(value);
        words[1] = static_cast<astia::u32>(value >> 32);
    }
} // namespace

// The generic libatomic ABI: a size plus untyped buffers.  The definitions
// carry the public symbol through an asm label, because clang treats the
// __atomic_* names as builtins and rejects a plain redeclaration.
void astia_atomic_load(astia::usz, const void*, void*, int) __asm__("__atomic_load");
void astia_atomic_store(astia::usz, void*, void*, int) __asm__("__atomic_store");
void astia_atomic_exchange(astia::usz, void*, void*, void*,
                           int) __asm__("__atomic_exchange");
bool astia_atomic_compare_exchange(astia::usz, void*, void*, void*, int,
                                   int) __asm__("__atomic_compare_exchange");

void astia_atomic_load(astia::usz size, const void* pointer, void* result,
                       int memory_order) {
    (void) memory_order;

    switch (size) {
    case 1:
        *static_cast<astia::u8*>(result) =
            __atomic_load_n(static_cast<const astia::u8*>(pointer), __ATOMIC_SEQ_CST);

        return;
    case 2:
        *static_cast<astia::u16*>(result) =
            __atomic_load_n(static_cast<const astia::u16*>(pointer), __ATOMIC_SEQ_CST);

        return;
    case 4:
        *static_cast<astia::u32*>(result) =
            __atomic_load_n(static_cast<const astia::u32*>(pointer), __ATOMIC_SEQ_CST);

        return;
    case 8: {
        const astia::u32 flags = interrupt_save();

        *static_cast<astia::u64*>(result) =
            load_64(static_cast<const volatile astia::u64*>(pointer));

        interrupt_restore(flags);

        return;
    }
    default:
        __builtin_trap();
    }
}

void astia_atomic_store(astia::usz size, void* pointer, void* value, int memory_order) {
    (void) memory_order;

    switch (size) {
    case 1:
        __atomic_store_n(static_cast<astia::u8*>(pointer),
                         *static_cast<astia::u8*>(value), __ATOMIC_SEQ_CST);

        return;
    case 2:
        __atomic_store_n(static_cast<astia::u16*>(pointer),
                         *static_cast<astia::u16*>(value), __ATOMIC_SEQ_CST);

        return;
    case 4:
        __atomic_store_n(static_cast<astia::u32*>(pointer),
                         *static_cast<astia::u32*>(value), __ATOMIC_SEQ_CST);

        return;
    case 8: {
        const astia::u32 flags = interrupt_save();

        store_64(static_cast<volatile astia::u64*>(pointer),
                 *static_cast<astia::u64*>(value));

        interrupt_restore(flags);

        return;
    }
    default:
        __builtin_trap();
    }
}

void astia_atomic_exchange(astia::usz size, void* pointer, void* value, void* result,
                           int memory_order) {
    (void) memory_order;

    switch (size) {
    case 1:
        *static_cast<astia::u8*>(result) =
            __atomic_exchange_n(static_cast<astia::u8*>(pointer),
                                *static_cast<astia::u8*>(value), __ATOMIC_SEQ_CST);

        return;
    case 2:
        *static_cast<astia::u16*>(result) =
            __atomic_exchange_n(static_cast<astia::u16*>(pointer),
                                *static_cast<astia::u16*>(value), __ATOMIC_SEQ_CST);

        return;
    case 4:
        *static_cast<astia::u32*>(result) =
            __atomic_exchange_n(static_cast<astia::u32*>(pointer),
                                *static_cast<astia::u32*>(value), __ATOMIC_SEQ_CST);

        return;
    case 8: {
        auto*            slot     = static_cast<volatile astia::u64*>(pointer);
        const astia::u32 flags    = interrupt_save();
        const astia::u64 previous = load_64(slot);

        store_64(slot, *static_cast<astia::u64*>(value));

        interrupt_restore(flags);

        *static_cast<astia::u64*>(result) = previous;

        return;
    }
    default:
        __builtin_trap();
    }
}

bool astia_atomic_compare_exchange(astia::usz size, void* pointer, void* expected,
                                   void* desired, int success_memory_order,
                                   int failure_memory_order) {
    (void) success_memory_order;
    (void) failure_memory_order;

    switch (size) {
    case 1:
        return __atomic_compare_exchange_n(
            static_cast<astia::u8*>(pointer), static_cast<astia::u8*>(expected),
            *static_cast<astia::u8*>(desired), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    case 2:
        return __atomic_compare_exchange_n(static_cast<astia::u16*>(pointer),
                                           static_cast<astia::u16*>(expected),
                                           *static_cast<astia::u16*>(desired), false,
                                           __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    case 4:
        return __atomic_compare_exchange_n(static_cast<astia::u32*>(pointer),
                                           static_cast<astia::u32*>(expected),
                                           *static_cast<astia::u32*>(desired), false,
                                           __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    case 8: {
        auto*            slot           = static_cast<volatile astia::u64*>(pointer);
        auto*            expected_value = static_cast<astia::u64*>(expected);
        const astia::u32 flags          = interrupt_save();
        const astia::u64 current        = load_64(slot);

        bool exchanged = false;

        if (current == *expected_value) {
            store_64(slot, *static_cast<astia::u64*>(desired));

            exchanged = true;
        }
        else {
            *expected_value = current;
        }

        interrupt_restore(flags);

        return exchanged;
    }
    default:
        __builtin_trap();
    }
}

// The size-specific 8-byte entry points clang emits for a known-width
// atomic: 32-bit libgcc does not carry them all, and linking libatomic for
// them would drag in pthread.  Same interrupt-masked approach as the generic
// ABI above (see the note there), so every form goes through two helpers.
namespace {
    using binary_op = astia::u64 (*)(astia::u64, astia::u64);

    astia::u64 masked_rmw_8(volatile void* pointer, astia::u64 value, binary_op op) {
        auto* slot = static_cast<volatile astia::u64*>(pointer);

        const astia::u32 flags    = interrupt_save();
        const astia::u64 previous = load_64(slot);

        store_64(slot, op(previous, value));
        interrupt_restore(flags);

        return previous;
    }

    astia::u64 masked_update_8(volatile void* pointer, astia::u64 value, binary_op op) {
        auto* slot = static_cast<volatile astia::u64*>(pointer);

        const astia::u32 flags   = interrupt_save();
        const astia::u64 updated = op(load_64(slot), value);

        store_64(slot, updated);
        interrupt_restore(flags);

        return updated;
    }
} // namespace

extern "C" astia::u64 __atomic_load_8(const volatile void* pointer, int) {
    const astia::u32 flags = interrupt_save();
    const astia::u64 value = load_64(static_cast<const volatile astia::u64*>(pointer));

    interrupt_restore(flags);

    return value;
}

extern "C" void __atomic_store_8(volatile void* pointer, astia::u64 value, int) {
    const astia::u32 flags = interrupt_save();

    store_64(static_cast<volatile astia::u64*>(pointer), value);
    interrupt_restore(flags);
}

extern "C" astia::u64 __atomic_exchange_8(volatile void* pointer, astia::u64 value, int) {
    return masked_rmw_8(pointer, value,
                        [](astia::u64, astia::u64 operand) { return operand; });
}

extern "C" bool __atomic_compare_exchange_8(volatile void* pointer, void* expected,
                                            void* desired, bool, int, int) {
    auto* slot  = static_cast<volatile astia::u64*>(pointer);
    auto* saved = static_cast<astia::u64*>(expected);

    const astia::u32 flags   = interrupt_save();
    const astia::u64 current = load_64(slot);

    bool exchanged = false;

    if (current == *saved) {
        store_64(slot, *static_cast<astia::u64*>(desired));

        exchanged = true;
    }
    else {
        *saved = current;
    }

    interrupt_restore(flags);

    return exchanged;
}

extern "C" astia::u64 __atomic_fetch_add_8(volatile void* pointer, astia::u64 value,
                                           int) {
    return masked_rmw_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return previous + operand;
    });
}

extern "C" astia::u64 __atomic_fetch_sub_8(volatile void* pointer, astia::u64 value,
                                           int) {
    return masked_rmw_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return previous - operand;
    });
}

extern "C" astia::u64 __atomic_fetch_and_8(volatile void* pointer, astia::u64 value,
                                           int) {
    return masked_rmw_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return previous & operand;
    });
}

extern "C" astia::u64 __atomic_fetch_or_8(volatile void* pointer, astia::u64 value, int) {
    return masked_rmw_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return previous | operand;
    });
}

extern "C" astia::u64 __atomic_fetch_xor_8(volatile void* pointer, astia::u64 value,
                                           int) {
    return masked_rmw_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return previous ^ operand;
    });
}

extern "C" astia::u64 __atomic_fetch_nand_8(volatile void* pointer, astia::u64 value,
                                            int) {
    return masked_rmw_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return ~(previous & operand);
    });
}

extern "C" astia::u64 __atomic_add_fetch_8(volatile void* pointer, astia::u64 value,
                                           int) {
    return masked_update_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return previous + operand;
    });
}

extern "C" astia::u64 __atomic_sub_fetch_8(volatile void* pointer, astia::u64 value,
                                           int) {
    return masked_update_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return previous - operand;
    });
}

extern "C" astia::u64 __atomic_and_fetch_8(volatile void* pointer, astia::u64 value,
                                           int) {
    return masked_update_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return previous & operand;
    });
}

extern "C" astia::u64 __atomic_or_fetch_8(volatile void* pointer, astia::u64 value, int) {
    return masked_update_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return previous | operand;
    });
}

extern "C" astia::u64 __atomic_xor_fetch_8(volatile void* pointer, astia::u64 value,
                                           int) {
    return masked_update_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return previous ^ operand;
    });
}

extern "C" astia::u64 __atomic_nand_fetch_8(volatile void* pointer, astia::u64 value,
                                            int) {
    return masked_update_8(pointer, value, [](astia::u64 previous, astia::u64 operand) {
        return ~(previous & operand);
    });
}
}
