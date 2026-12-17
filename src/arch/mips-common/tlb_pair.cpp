#include "tlb_pair.hpp"

namespace astia::arch::mips {
    bool tlb_pair_allocator::initialize(const tlb_backend& backend, u32 wired) {
        if (backend.probe == nullptr || backend.read == nullptr ||
            backend.install == nullptr)
            return false;

        if (backend.entry_count == 0 || backend.entry_count > max_entries)
            return false;

        if (wired >= backend.entry_count)
            return false;

        backend_     = backend;
        wired_       = wired;
        used_        = 0;
        next_victim_ = wired;

        // Adopt whatever is already live: the refill handler may install
        // entries before this allocator exists.
        for (u32 index = wired_; index < backend_.entry_count; ++index) {
            const tlb_entry entry = backend_.read(index);

            if (entry.even_valid || entry.odd_valid)
                used_ |= 1ull << index;
        }

        return true;
    }

    u32 tlb_pair_allocator::allocate_index() {
        for (u32 index = wired_; index < backend_.entry_count; ++index) {
            const u64 bit = 1ull << index;

            if ((used_ & bit) == 0) {
                used_ |= bit;

                return index;
            }
        }

        // Every entry is in use: reuse one round-robin, invalidating it first
        // so no stale translation survives the overwrite.
        const u32 span  = backend_.entry_count - wired_;
        u32       index = next_victim_;

        if (index < wired_ || index >= backend_.entry_count)
            index = wired_;

        next_victim_ = wired_ + (index - wired_ + 1) % span;

        invalidate(index);

        return index;
    }

    void tlb_pair_allocator::free_index(u32 index) {
        if (index < max_entries)
            used_ &= ~(1ull << index);
    }

    void tlb_pair_allocator::invalidate(u32 index) {
        backend_.install(index, tlb_entry{});
    }

    void tlb_pair_allocator::purge_index(u32 index) {
        invalidate(index);
        free_index(index);
    }

    bool tlb_pair_allocator::map_4k(u64 virtual_address, u64 physical_address, u32 asid,
                                    bool global) {
        constexpr u64 pair_mask = 0x1fffull;

        if ((virtual_address & 0xfffull) != 0 || (physical_address & 0xfffull) != 0)
            return false;

        const u64  virtual_page = virtual_address & ~pair_mask;
        const bool even         = ((virtual_address >> 12) & 1) == 0;
        u32        index        = 0;

        if (backend_.probe(virtual_page, asid, index)) {
            // A wired entry belongs to the kernel: never steal it.
            if (index < wired_)
                return false;

            tlb_entry entry = backend_.read(index);

            // Installing the second half must not drop the pair's global bit.
            entry.global = entry.global || global;

            if (even) {
                entry.even_physical = physical_address;
                entry.even_valid    = true;
            }
            else {
                entry.odd_physical = physical_address;
                entry.odd_valid    = true;
            }

            backend_.install(index, entry);

            return true;
        }

        index = allocate_index();

        if (index >= backend_.entry_count)
            return false;

        tlb_entry entry;

        entry.virtual_page = virtual_page;
        entry.asid         = asid;
        entry.global       = global;

        if (even) {
            entry.even_physical = physical_address;
            entry.even_valid    = true;
        }
        else {
            entry.odd_physical = physical_address;
            entry.odd_valid    = true;
        }

        backend_.install(index, entry);

        return true;
    }

    bool tlb_pair_allocator::unmap_4k(u64 virtual_address, u32 asid) {
        constexpr u64 pair_mask = 0x1fffull;

        const u64  virtual_page = virtual_address & ~pair_mask;
        const bool even         = ((virtual_address >> 12) & 1) == 0;
        u32        index        = 0;

        if (!backend_.probe(virtual_page, asid, index) || index < wired_)
            return false;

        tlb_entry entry = backend_.read(index);

        // The probe matched both halves: only report success for the half
        // that was actually mapped.
        if (even ? !entry.even_valid : !entry.odd_valid)
            return false;

        if (even) {
            entry.even_physical = 0;
            entry.even_valid    = false;
        }
        else {
            entry.odd_physical = 0;
            entry.odd_valid    = false;
        }

        if (!entry.even_valid && !entry.odd_valid)
            purge_index(index);
        else
            backend_.install(index, entry);

        return true;
    }

    void tlb_pair_allocator::purge_asid(u32 asid) {
        // Scan every entry, not just the ones this allocator handed out: the
        // refill path installs entries directly and they must be purged too.
        for (u32 index = wired_; index < backend_.entry_count; ++index) {
            if (backend_.read(index).asid == asid)
                purge_index(index);
        }
    }

    void tlb_pair_allocator::purge_all() {
        for (u32 index = wired_; index < backend_.entry_count; ++index) {
            invalidate(index);
        }

        used_        = 0;
        next_victim_ = wired_;
    }
} // namespace astia::arch::mips
