#include "gdt.hpp"

#include <astia/arch/x86/descriptor.hpp>

// A 32-bit x86 GDT entry: base[31:16] limit[19:16] access flags ...
// Only the flat ring-0 pair is built here; the full kernel grows this
// table with the TSS and user descriptors (see the x86_64 port's
// gdt.cpp).

namespace astia::arch::i686::gdt {
    namespace {
        // limit 0xFFFFF, granule 4 KiB, 32-bit, present, ring 0:
        //   code: execute/read  (0x9A)
        //   data: read/write    (0x92)
        constexpr u64 code_descriptor =
            x86::descriptor::segment(0, 0xFFFFF, x86::descriptor::access_kernel_code,
                                     x86::descriptor::flags_granularity_4k |
                                         x86::descriptor::flags_operand_32);
        constexpr u64 data_descriptor =
            x86::descriptor::segment(0, 0xFFFFF, x86::descriptor::access_kernel_data,
                                     x86::descriptor::flags_granularity_4k |
                                         x86::descriptor::flags_operand_32);

        static_assert(code_descriptor == 0x00CF9A000000FFFFull);
        static_assert(data_descriptor == 0x00CF92000000FFFFull);

        alignas(8) u64 entries[3]{};
        pointer      descriptor{};

        extern "C" void astia_load_gdt(const pointer*);
    } // namespace

    void install() {
        entries[0] = 0;
        entries[1] = code_descriptor;
        entries[2] = data_descriptor;

        descriptor.limit = sizeof(entries) - 1;
        descriptor.base  = reinterpret_cast<u32>(entries);

        astia_load_gdt(&descriptor);
    }

    u32 base() {
        return descriptor.base;
    }

    u16 limit() {
        return descriptor.limit;
    }
} // namespace astia::arch::i686::gdt
