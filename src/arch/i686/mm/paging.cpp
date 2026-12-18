#include "paging.hpp"

#include <astia/arch/x86/paging.hpp>

// 32-bit paging (Intel SDM Vol. 3A, "32-Bit Paging"):
//   linear address = PD[31:22] | PT[21:12] | offset[11:0]
// With CR4.PSE set a directory entry with PS=1 maps a 4 MiB page directly,
// so the early stage needs only the 4 KiB page directory - no page tables.
//
// The directory lives in .bss and maps the image, the stack, the Multiboot
// structures and the low device window identity, which is all the stage
// touches.

namespace astia::arch::i686::paging {
    namespace {
        constexpr u32 table_entries   = 1024;
        constexpr u32 page_size_4m    = 1u << 22;
        constexpr u32 address_mask_4m = 0xFFC00000u;

        constexpr u32 entry_present   = x86::paging::entry_present;
        constexpr u32 entry_writable  = x86::paging::entry_writable;
        constexpr u32 entry_page_size = x86::paging::entry_huge;

        constexpr u32 cr0_write_protect = 1u << 16;
        constexpr u32 cr0_paging        = 1u << 31;
        constexpr u32 cr4_page_size_ext = 1u << 4;

        alignas(4096) u32 directory[table_entries]{};
        u64 mapped = 0;

        u32 read_cr4() {
            u32 value = 0;

            asm volatile("movl %%cr4, %0" : "=r"(value));

            return value;
        }

        void write_cr4(u32 value) {
            asm volatile("movl %0, %%cr4" : : "r"(value) : "memory");
        }
    } // namespace

    bool enable_identity(u64 limit) {
        constexpr u64 address_space = u64{1} << 32;

        if (limit == 0)
            return false;

        if (limit > address_space)
            limit = address_space;

        // Round up to whole 4 MiB pages with masks: 32-bit targets have no
        // hardware 64-bit divide and the compiler would emit a libgcc call.
        constexpr u64 page_mask = page_size_4m - 1;
        const u32     pages = static_cast<u32>(((limit + page_mask) & ~page_mask) >> 22);

        for (u32 index = 0; index < pages; ++index) {
            directory[index] = (index * page_size_4m & address_mask_4m) | entry_present |
                               entry_writable | entry_page_size;
        }

        mapped = static_cast<u64>(pages) * page_size_4m;

        asm volatile("movl %0, %%cr3" : : "r"(directory) : "memory");

        write_cr4(read_cr4() | cr4_page_size_ext);

        asm volatile("movl %0, %%cr0"
                     :
                     : "r"(read_cr0() | cr0_paging | cr0_write_protect)
                     : "memory");

        return true;
    }

    u64 mapped_bytes() {
        return mapped;
    }

    u32 read_cr0() {
        u32 value = 0;

        asm volatile("movl %%cr0, %0" : "=r"(value));

        return value;
    }

    void enable() {
        asm volatile("movl %0, %%cr0"
                     :
                     : "r"(read_cr0() | cr0_paging | cr0_write_protect)
                     : "memory");
    }

    u32 read_cr3() {
        u32 value = 0;

        asm volatile("movl %%cr3, %0" : "=r"(value));

        return value;
    }
} // namespace astia::arch::i686::paging
