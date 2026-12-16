#include <astia/arch/ppc64/mmu.hpp>

#include <astia/arch/ppc64/hypercall.hpp>

namespace astia::arch::ppc64 {
    namespace {
        constexpr u64 h_enter          = 0x08;
        constexpr u64 h_success        = 0;
        constexpr u64 h_pteg_full      = static_cast<u64>(-6);

        constexpr u64 hpte_v_valid     = 0x0000000000000001;
        constexpr u64 hpte_v_secondary = 0x0000000000000002;
        constexpr u64 hpte_r_flags     = 0x0000000000000190; // M | R | C, PP=0
        constexpr u64 hpte_rpn_mask    = 0x0ffffffffffff000;

        constexpr u64 segment_size_256m = 0x10000000;
        constexpr u64 segment_pages     = segment_size_256m / base_page_size;
        constexpr u64 esid_mask         = 0xfffffffff0000000;

        // 52-bit VSIDs chosen once for the stage; no other context exists.
        constexpr u64 stage_vsid = 0x0000000000001234;
        constexpr u64 alias_vsid = 0x0000000000005678;
        constexpr u64 ail_vsid   = 0x0000000000009abc;

        constexpr u64 alias_ea = 0x10000000;
        constexpr u64 ail_base      = 0xC000000000000000ULL;
        constexpr u64 ail_vector_ea = 0xC000000000004000ULL;
        constexpr u64 ail_image_ea  = 0xC000000000400000ULL;
        constexpr u64 ail_image_ra  = 0x400000;

        u64 segment_vpn(u64 effective_address, u64 vsid) {
            return (vsid << 16) |
                   ((effective_address >> 12) & (segment_pages - 1));
        }

        u64 primary_hash(u64 vpn, u64 hash_mask) {
            return ((vpn >> 16) ^ (vpn & (segment_pages - 1))) & hash_mask;
        }

        /// Insert one 4 KiB HPTE mapping `effective_address` to `real_address`.
        u64 enter_page(u64 effective_address, u64 real_address, u64 vsid,
                       u64 hash_mask) {
            const u64 vpn  = segment_vpn(effective_address, vsid);
            const u64 hash = primary_hash(vpn, hash_mask);

            u64 hpte_v = ((vpn >> 11) << 7) | hpte_v_valid;
            const u64 hpte_r =
                (real_address & hpte_rpn_mask) | hpte_r_flags;

            u64 group  = hash * 8;
            u64 status = hypercall(h_enter, 0, group, hpte_v, hpte_r);

            if (status == h_pteg_full) {
                hpte_v |= hpte_v_secondary;
                group   = (~hash & hash_mask) * 8;
                status  = hypercall(h_enter, 0, group, hpte_v, hpte_r);
            }

            return status;
        }

        void insert_slb(u64 vsid, u64 esid, u32 index) {
            const u64 vsid_data = (vsid << 12) | slb_vsid_kernel;
            const u64 esid_data = (esid & esid_mask) | slb_esid_valid | index;

            asm volatile("slbmte %0, %1" : : "r"(vsid_data), "r"(esid_data)
                                         : "memory");
            asm volatile("isync" : : : "memory");
        }
    } // namespace

    const char* describe(mmu_error value) {
        switch (value) {
        case mmu_error::none:
            return "none";
        case mmu_error::invalid_htab_shift:
            return "invalid hash-table shift";
        case mmu_error::unaligned_range:
            return "identity range is not page aligned";
        case mmu_error::empty_range:
            return "identity range is empty";
        case mmu_error::map_too_large:
            return "identity range exceeds the bounded map";
        case mmu_error::hpte_enter_failed:
            return "H_ENTER failed";
        }

        return "unknown";
    }

    mmu_error map_identity(u64 base, u64 size, u32 htab_shift,
                           identity_map& result) {
        if (htab_shift < min_htab_shift || htab_shift > max_htab_shift)
            return mmu_error::invalid_htab_shift;

        if (size == 0)
            return mmu_error::empty_range;

        if ((base & (base_page_size - 1)) != 0 ||
            (size & (base_page_size - 1)) != 0)
            return mmu_error::unaligned_range;

        constexpr u64 max_pages = 16384;

        const u64 pages = size / base_page_size;

        if (pages > max_pages)
            return mmu_error::map_too_large;

        result            = identity_map{};
        result.htab_shift = htab_shift;
        result.htab_size  = 1ULL << htab_shift;
        result.hash_mask  = (result.htab_size >> 7) - 1;
        result.vsid       = stage_vsid;
        result.pages      = pages;
        result.bytes      = size;

        // Drop any firmware SLB entries before installing the stage entry.
        asm volatile("slbia" : : : "memory");
        asm volatile("isync" : : : "memory");

        for (u64 page = 0; page < pages; ++page) {
            const u64 effective_address = base + page * base_page_size;
            const u64 status            = enter_page(
                effective_address, effective_address, stage_vsid, result.hash_mask);

            if (status != h_success) {
                result.last_status = status;

                return mmu_error::hpte_enter_failed;
            }
        }

        insert_slb(stage_vsid, 0, 0);

        return mmu_error::none;
    }

    u64 read_msr() {
        u64 value = 0;

        asm volatile("mfmsr %0" : "=r"(value));

        return value;
    }

    translation_state enable_translation() {
        translation_state state{};

        state.before = read_msr();

        u64 value = state.before;

        value |= 0x30; // MSR[IR] | MSR[DR] in the low half of the 64-bit MSR.

        asm volatile("mtmsrd %0" : : "r"(value) : "memory");
        asm volatile("isync" : : : "memory");

        state.after = read_msr();

        return state;
    }

    alias_proof prove_translation_alias(u64 source_ea, u32 htab_shift) {
        alias_proof proof{};

        if (htab_shift < min_htab_shift || htab_shift > max_htab_shift)
            return proof;

        const u64 hash_mask = (1ULL << htab_shift >> 7) - 1;
        const u64 source    = source_ea & ~(base_page_size - 1);

        insert_slb(alias_vsid, alias_ea, 1);

        const u64 status = enter_page(alias_ea, source, alias_vsid, hash_mask);
        if (status != h_success)
            return proof;

        asm volatile("sync" : : : "memory");

        const volatile u64* source_pointer =
            reinterpret_cast<const volatile u64*>(source);
        const volatile u64* alias_pointer =
            reinterpret_cast<const volatile u64*>(alias_ea);

        proof.source_value = *source_pointer;
        proof.alias_value  = *alias_pointer;
        proof.equal        = proof.source_value == proof.alias_value;

        return proof;
    }

    mmu_error map_ail_window(u32 htab_shift, u64 image_end, ail_window& result) {
        if (htab_shift < min_htab_shift || htab_shift > max_htab_shift)
            return mmu_error::invalid_htab_shift;

        if (image_end <= ail_image_ra)
            return mmu_error::empty_range;

        const u64 hash_mask = (1ULL << htab_shift >> 7) - 1;

        insert_slb(ail_vsid, ail_base, static_cast<u32>(result.slb_index));

        // The AIL vector page must land on the real-mode vector page so the
        // same installed branches serve both interrupt locations.
        u64 status = enter_page(ail_vector_ea, result.vector_real, ail_vsid,
                                hash_mask);
        if (status != h_success) {
            result.last_status = status;

            return mmu_error::hpte_enter_failed;
        }

        // The handlers execute at 0xC000... + kernel address under AIL, so
        // the image needs the same alias for code, data and the stack.
        for (u64 real = ail_image_ra; real < image_end; real += base_page_size) {
            const u64 effective = ail_image_ea + (real - ail_image_ra);

            status = enter_page(effective, real, ail_vsid, hash_mask);

            if (status != h_success) {
                result.last_status = status;

                return mmu_error::hpte_enter_failed;
            }

            ++result.pages;
        }

        return mmu_error::none;
    }

    u64 read_slb_esid(u32 index) {
        u64 value = 0;

        asm volatile("slbmfee %0, %1" : "=r"(value) : "r"(index));

        return value;
    }

    u64 read_slb_vsid(u32 index) {
        u64 value = 0;

        asm volatile("slbmfev %0, %1" : "=r"(value) : "r"(index));

        return value;
    }
} // namespace astia::arch::ppc64
