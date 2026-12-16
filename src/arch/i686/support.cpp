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

__attribute__((weak)) void* memcpy(void* destination, const void* source, astia::usz count) {
    auto*       to   = static_cast<unsigned char*>(destination);
    const auto* from = static_cast<const unsigned char*>(source);

    for (astia::usz index = 0; index < count; ++index) {
        to[index] = from[index];
    }

    return destination;
}

__attribute__((weak)) void* memmove(void* destination, const void* source, astia::usz count) {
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

__attribute__((weak)) int memcmp(const void* first, const void* second, astia::usz count) {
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
// generic ones are provided here with cmpxchg8b instead of linking
// libatomic, whose lock fallback would pull in pthread.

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
    astia::u64 load_8(const volatile astia::u64* pointer) {
        astia::u64 value = 0;

        asm volatile("lock cmpxchg8b %1"
                     : "+A"(value), "+m"(*const_cast<volatile astia::u64*>(pointer))
                     :
                     : "memory", "cc");

        return value;
    }

    astia::u64 exchange_8(volatile astia::u64* pointer, astia::u64 value);

    bool compare_exchange_8(volatile astia::u64* pointer, astia::u64* expected,
                            astia::u64 desired) {
        astia::u32 low  = static_cast<astia::u32>(*expected);
        astia::u32 high = static_cast<astia::u32>(*expected >> 32);
        unsigned char success = 0;

        asm volatile("lock cmpxchg8b %1; sete %0"
                     : "=q"(success), "+m"(*pointer), "+a"(low), "+d"(high)
                     : "b"(static_cast<astia::u32>(desired)),
                       "c"(static_cast<astia::u32>(desired >> 32))
                     : "memory", "cc");

        if (success == 0)
            *expected = (static_cast<astia::u64>(high) << 32) | low;

        return success != 0;
    }
    astia::u64 exchange_8(volatile astia::u64* pointer, astia::u64 value) {
        // No xchg8b in the integrated assembler: a cmpxchg8b retry loop
        astia::u64 old = load_8(pointer);

        while (!compare_exchange_8(pointer, &old, value)) {
        }

        return old;
    }
} // namespace

// The generic libatomic ABI: a size plus untyped buffers.  The definitions
// carry the public symbol through an asm label, because clang treats the
// __atomic_* names as builtins and rejects a plain redeclaration.
void astia_atomic_load(astia::usz, const void*, void*, int) __asm__("__atomic_load");
void astia_atomic_store(astia::usz, void*, void*, int) __asm__("__atomic_store");
void astia_atomic_exchange(astia::usz, void*, void*, void*, int)
    __asm__("__atomic_exchange");
bool astia_atomic_compare_exchange(astia::usz, void*, void*, void*, bool, int, int)
    __asm__("__atomic_compare_exchange");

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
    case 8:
        *static_cast<astia::u64*>(result) =
            load_8(static_cast<const volatile astia::u64*>(pointer));
        return;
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
    case 8:
        (void) exchange_8(static_cast<volatile astia::u64*>(pointer),
                          *static_cast<astia::u64*>(value));
        return;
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
    case 8:
        *static_cast<astia::u64*>(result) =
            exchange_8(static_cast<volatile astia::u64*>(pointer),
                       *static_cast<astia::u64*>(value));
        return;
    default:
        __builtin_trap();
    }
}

bool astia_atomic_compare_exchange(astia::usz size, void* pointer, void* expected,
                               void* desired, bool weak, int success_memory_order,
                               int failure_memory_order) {
    (void) weak;
    (void) success_memory_order;
    (void) failure_memory_order;

    switch (size) {
    case 1:
        return __atomic_compare_exchange_n(static_cast<astia::u8*>(pointer),
                                           static_cast<astia::u8*>(expected),
                                           *static_cast<astia::u8*>(desired), false,
                                           __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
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
    case 8:
        return compare_exchange_8(static_cast<volatile astia::u64*>(pointer),
                                  static_cast<astia::u64*>(expected),
                                  *static_cast<astia::u64*>(desired));
    default:
        __builtin_trap();
    }
}
}
