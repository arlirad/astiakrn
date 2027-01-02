#include "tlb.hpp"

#include "cpu.hpp"

namespace astia::arch::ppc::tlb {
    namespace {
        // MAS0: TLBSEL=1 selects TLB1; ESEL is the entry index in bits 16-27.
        constexpr u32 mas0_tlbsel_tlb1 = 1u << 28;
        constexpr u32 mas0_esel_shift  = 16;

        // MAS1: valid, translation space 1 (matches MSR[IS|DS]=1), and a
        // 5-bit TSIZE field at bit 7 where size = 2^(field + 10).
        constexpr u32 mas1_valid             = 0x80000000u;
        constexpr u32 mas1_translation_space = 1u << 12;
        constexpr u32 mas1_tsize_shift       = 7;
        constexpr u32 mas1_size_offset       = 10;

        // MAS2 WIMGE: I = cache inhibited, G = guarded.
        constexpr u32 mas2_device = 0x0a;

        // MAS3 permissions.  The e500 manual numbers them MSB-first
        // (UX SX UW SW UR SR at bits 58..63), so in the 32-bit register the
        // bits are SR=0x1, UR=0x2, SW=0x4, UW=0x8, SX=0x10, UX=0x20.
        constexpr u32 mas3_supervisor_rwx = 0x15; // SR | SW | SX
        constexpr u32 mas3_user_read      = 0x02; // UR
        constexpr u32 mas3_user_write     = 0x08; // UW
        constexpr u32 mas3_user_exec      = 0x20; // UX

        u32 mas3_permissions(bool user, bool user_write, bool user_exec) {
            u32 value = mas3_supervisor_rwx;

            if (user) {
                value |= mas3_user_read;

                if (user_write)
                    value |= mas3_user_write;

                if (user_exec)
                    value |= mas3_user_exec;
            }

            return value;
        }

        constexpr u32 minimum_size_log2 = 12;
        constexpr u32 maximum_size_log2 = 30;
        constexpr u32 mas1_tsize_4k    = 2;

        /// Software mirror of the entries this port wrote.  The e500 TLB has
        /// no portable way to walk it back, so the registry is the authority
        /// for "what did we map" (and the hardware is the authority for what
        /// is live).
        mapping installed[entry_count]{};
        bool    installed_used[entry_count]{};

        u32 log2_of(u64 value) {
            u32 result = 0;

            while ((u64{1} << result) < value) {
                ++result;
            }

            return result;
        }

        bool ranges_overlap(u64 a, u64 a_size, u64 b, u64 b_size) {
            return a < b + b_size && b < a + a_size;
        }

        /// A window may be installed only when it does not overlap an entry in
        /// the same translation space: TLB1 cannot hold two translations for
        /// one effective address.
        bool overlaps_installed(u64 effective, u64 size, bool address_space_one) {
            for (u32 index = 0; index < entry_count; ++index) {
                if (!installed_used[index])
                    continue;

                const mapping& entry = installed[index];

                if (entry.address_space_one == address_space_one &&
                    ranges_overlap(effective, size, entry.effective, entry.size))
                    return true;
            }

            return false;
        }
    } // namespace

    bool map(const window& value) {
        if (value.size == 0)
            return true;

        if (value.effective > 0xffffffffull)
            return false;

        const u32 exponent = log2_of(value.size);

        // TLB1 page sizes are powers of four: an odd log2 cannot be encoded.
        if ((u64{1} << exponent) != value.size || (exponent & 1u) != 0)
            return false;

        if (exponent < minimum_size_log2 || exponent > maximum_size_log2)
            return false;

        if ((value.effective & (value.size - 1)) != 0 ||
            (value.physical & (value.size - 1)) != 0)
            return false;

        if (overlaps_installed(value.effective, value.size, value.address_space_one))
            return false;

        u32 entry = entry_count;

        for (u32 index = 0; index < entry_count; ++index) {
            if (!installed_used[index]) {
                entry = index;

                break;
            }
        }

        if (entry == entry_count)
            return false;

        const u32 tsize = exponent - mas1_size_offset;

        write_spr<624>(mas0_tlbsel_tlb1 | (entry << mas0_esel_shift));
        write_spr<625>(mas1_valid |
                       (value.address_space_one ? mas1_translation_space : 0) |
                       (tsize << mas1_tsize_shift));
        write_spr<626>(static_cast<u32>(value.effective) |
                       (value.device ? mas2_device : 0));
        write_spr<627>(static_cast<u32>(value.physical) |
                       mas3_permissions(value.user, value.user_write, value.user_exec));
        write_spr<944>(static_cast<u32>(value.physical >> 32));

        asm volatile("tlbwe" : : : "memory");

        installed[entry]      = {value.effective,  value.physical,          value.size,
                                 value.device,     value.address_space_one, value.user,
                                 value.user_write, value.user_exec};
        installed_used[entry] = true;

        return true;
    }

    bool remap(u64 effective, u64 physical, bool address_space_one) {
        for (u32 index = 0; index < entry_count; ++index) {
            if (!installed_used[index] || installed[index].effective != effective ||
                installed[index].size != 4096 ||
                installed[index].address_space_one != address_space_one)
                continue;

            const mapping old = installed[index];

            write_spr<624>(mas0_tlbsel_tlb1 | (index << mas0_esel_shift));
            write_spr<625>(mas1_valid |
                           (address_space_one ? mas1_translation_space : 0) |
                           (mas1_tsize_4k << mas1_tsize_shift));
            write_spr<626>(static_cast<u32>(effective) |
                           (old.device ? mas2_device : 0));
            write_spr<627>(static_cast<u32>(physical) |
                           mas3_permissions(old.user, old.user_write, old.user_exec));
            write_spr<944>(static_cast<u32>(physical >> 32));

            asm volatile("tlbwe" : : : "memory");

            installed[index].physical = physical;

            return true;
        }

        return false;
    }

    bool map_region(u64 effective, u64 physical, u64 size, bool device,
                    bool address_space_one) {
        while (size != 0) {
            u64 chunk = 0;

            for (u32 exponent = maximum_size_log2; exponent >= minimum_size_log2;
                 exponent -= 2) {
                const u64 candidate = u64{1} << exponent;

                if (candidate <= size && (effective & (candidate - 1)) == 0 &&
                    (physical & (candidate - 1)) == 0) {
                    chunk = candidate;

                    break;
                }

                if (exponent == minimum_size_log2)
                    break;
            }

            if (chunk == 0)
                return false;

            if (!map({effective, physical, chunk, device, address_space_one}))
                return false;

            effective += chunk;
            physical += chunk;
            size -= chunk;
        }

        return true;
    }

    bool lookup(u64 effective, mapping& result, bool address_space_one) {
        for (u32 index = 0; index < entry_count; ++index) {
            if (!installed_used[index])
                continue;

            const mapping& entry = installed[index];

            if (entry.address_space_one != address_space_one)
                continue;

            if (effective >= entry.effective &&
                effective - entry.effective < entry.size) {
                result = entry;

                return true;
            }
        }

        return false;
    }

    bool promote(u64 effective, u64 physical, bool device, bool address_space_one,
                 mapping& result) {
        if ((effective & 0xfffull) != 0 || (physical & 0xfffull) != 0)
            return false;

        // Only TLB1 windows up to the promotion cap: beyond it the speculative
        // over-mapping is not worth one entry, and 16 MiB already collapses a
        // 32 MiB heap into two windows.
        constexpr u32 maximum_promotion_log2 = 24;

        for (u32 exponent = maximum_promotion_log2; exponent > minimum_size_log2;
             exponent -= 2) {
            const u64 size = u64{1} << exponent;

            // The window must agree with the requested page translation:
            // effective and physical can only differ by a multiple of the
            // window size, otherwise the aligned window would contradict it.
            if (((physical - effective) & (size - 1)) != 0)
                continue;

            const u64 window_effective = effective & ~(size - 1);
            const u64 window_physical  = physical - (effective - window_effective);

            if (overlaps_installed(window_effective, size, address_space_one))
                continue;

            if (!map(
                    {window_effective, window_physical, size, device, address_space_one}))
                continue;

            result = {window_effective, window_physical, size, device, address_space_one};

            return true;
        }

        return false;
    }

    bool unmap(u64 effective, bool address_space_one) {
        for (u32 index = 0; index < entry_count; ++index) {
            if (!installed_used[index] || installed[index].effective != effective ||
                installed[index].address_space_one != address_space_one)
                continue;

            // MAS0 selects the entry, MAS1[V]=0 invalidates it.
            write_spr<624>(mas0_tlbsel_tlb1 | (index << mas0_esel_shift));
            write_spr<625>(0);

            asm volatile("tlbwe" : : : "memory");

            installed[index]      = {};
            installed_used[index] = false;

            return true;
        }

        return false;
    }

    bool reprotect(u64 effective, bool user, bool user_write, bool user_exec,
                   bool address_space_one) {
        for (u32 index = 0; index < entry_count; ++index) {
            if (!installed_used[index] || installed[index].effective != effective ||
                installed[index].address_space_one != address_space_one)
                continue;

            mapping& entry = installed[index];

            if (entry.size != 4096)
                return false;

            write_spr<624>(mas0_tlbsel_tlb1 | (index << mas0_esel_shift));
            write_spr<625>(
                mas1_valid | mas1_translation_space |
                ((log2_of(entry.size) - mas1_size_offset) << mas1_tsize_shift));
            write_spr<626>(static_cast<u32>(entry.effective) |
                           (entry.device ? mas2_device : 0));
            write_spr<627>(static_cast<u32>(entry.physical) |
                           mas3_permissions(user, user_write, user_exec));
            write_spr<944>(static_cast<u32>(entry.physical >> 32));

            asm volatile("tlbwe" : : : "memory");

            entry.user       = user;
            entry.user_write = user_write;
            entry.user_exec  = user_exec;

            return true;
        }

        return false;
    }

    u32 used_entries() {
        u32 count = 0;

        for (bool used : installed_used) {
            if (used)
                ++count;
        }

        return count;
    }

    // ---- TLB0 ------------------------------------------------------------

    namespace {
        constexpr u32 spr_pid0       = 48;
        constexpr u32 spr_mmu0cfg    = 688; // TLB0CFG
        constexpr u32 spr_mmucsr0    = 1012;
        constexpr u32 mmucsr0_tlb0fi = 0x4;

        constexpr u32 mas1_tid_shift = 16;

        /// Round-robin victim per set.  e500v2 has 512 entries / 4 ways.
        constexpr u32 max_tlb0_sets = 128;
        u32           next_way[max_tlb0_sets]{};
    } // namespace

    u32 tlb0_entry_count() {
        return read_spr<spr_mmu0cfg>() & 0xfff;
    }

    u32 tlb0_ways() {
        return read_spr<spr_mmu0cfg>() >> 24;
    }

    void set_pid(u32 value) {
        write_spr<spr_pid0>(value & 0xff);
    }

    u32 current_pid() {
        return read_spr<spr_pid0>() & 0xff;
    }

    bool map_page(u64 effective, u64 physical, u32 pid, bool user, bool write, bool exec,
                  bool device) {
        const u32 ways    = tlb0_ways();
        const u32 entries = tlb0_entry_count();

        if (ways == 0 || entries == 0 || (ways & (ways - 1)) != 0 ||
            (entries % ways) != 0)
            return false;

        const u32 sets = entries / ways;

        if (sets > max_tlb0_sets || (sets & (sets - 1)) != 0)
            return false;

        if ((effective & 0xfffull) != 0 || (physical & 0xfffull) != 0 ||
            physical > 0xffffffffull)
            return false;

        // Set index is EA[12..], way is ESEL[0..1] (MAS0 bits 16-17).
        const u32 set = (static_cast<u32>(effective) >> 12) & (sets - 1);
        const u32 way = next_way[set]++ & (ways - 1);

        write_spr<624>(way << 16); // TLBSEL = TLB0
        write_spr<625>(mas1_valid | ((pid & 0xff) << mas1_tid_shift) |
                       mas1_translation_space | (mas1_tsize_4k << mas1_tsize_shift));
        write_spr<626>(static_cast<u32>(effective) | (device ? mas2_device : 0));
        write_spr<627>(static_cast<u32>(physical) | mas3_permissions(user, write, exec));
        write_spr<944>(static_cast<u32>(physical >> 32));

        asm volatile("tlbwe" : : : "memory");

        memory_sync();
        instruction_sync();

        return true;
    }

    void flush_tlb0() {
        write_spr<spr_mmucsr0>(mmucsr0_tlb0fi);

        while ((read_spr<spr_mmucsr0>() & mmucsr0_tlb0fi) != 0) {
        }

        memory_sync();
        instruction_sync();
    }

    void synchronize() {
        memory_sync();
    }

    void enable_translation() {
        // Book E clears MSR[IS] on exception entry, so handlers fetch in
        // address space 0.  The stage installs TS=1 windows for normal
        // execution and TS=0 duplicates for the handler, then enables both
        // translation bits.
        const u32 msr = read_msr() | msr_instruction_space | msr_data_space;

        write_msr(msr);
        instruction_sync();
    }
} // namespace astia::arch::ppc::tlb
