#include "kernel_tlb.hpp"

namespace astia::arch::mips {
    namespace {
        page_table         kernel_table;
        tlb_pair_allocator kernel_pairs;
        bool               initialized = false;

        constexpr u32 reverse_capacity = 8192;

        struct reverse_entry {
            u64 physical        = 0;
            u64 virtual_address = 0;
        };

        reverse_entry reverse_map[reverse_capacity];
        u32           reverse_count = 0;
    } // namespace

    bool kernel_tlb_initialize(const page_allocator& allocator,
                               const tlb_backend&    backend) {
        if (initialized)
            return true;

        if (!kernel_table.create(allocator))
            return false;

        if (!kernel_pairs.initialize(backend, 0))
            return false;

        initialized = true;

        return true;
    }

    bool kernel_tlb_ready() {
        return initialized;
    }

    u64 kernel_tlb_duplicate_physical = 0;
    u64 kernel_tlb_duplicate_virtual  = 0;

    bool kernel_tlb_map(u64 virtual_address, u64 physical_address, u64 flags) {
        if (!initialized)
            return false;

        // Debug reverse map: one physical page must never back two VAs.
        for (u32 index = 0; index < reverse_count; ++index) {
            if (reverse_map[index].physical == physical_address &&
                reverse_map[index].virtual_address != virtual_address) {
                kernel_tlb_duplicate_physical = physical_address;
                kernel_tlb_duplicate_virtual  = virtual_address;

                return false;
            }
        }

        if (!kernel_table.map_4k(virtual_address, physical_address, flags))
            return false;

        // The TLB is a cache: a full TLB only means refill will install it.
        (void) kernel_pairs.map_4k(virtual_address, physical_address, 0, true);

        if (reverse_count < reverse_capacity)
            reverse_map[reverse_count++] = {physical_address, virtual_address};

        return true;
    }

    bool kernel_tlb_unmap(u64 virtual_address) {
        if (!initialized)
            return false;

        (void) kernel_pairs.unmap_4k(virtual_address, 0);

        return kernel_table.unmap(virtual_address);
    }

    bool kernel_tlb_translate(u64 virtual_address, u64& physical_address) {
        u64 flags = 0;

        return initialized &&
               kernel_table.translate(virtual_address, physical_address, flags);
    }

    bool kernel_tlb_refill(u64 virtual_address) {
        constexpr u64 offset_mask = 0xfffull;

        const u64 page = virtual_address & ~offset_mask;

        u64 physical_address = 0;

        if (!kernel_tlb_translate(page, physical_address))
            return false;

        return kernel_pairs.map_4k(page, physical_address & ~offset_mask, 0, true);
    }
} // namespace astia::arch::mips
