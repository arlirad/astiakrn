#pragma once

#include <astia/common.hpp>

// e500 TLB1 management.  Book E on e500 has a software-managed TLB: TLB1 is a
// small fully-associative array of large static mappings loaded through the
// MAS registers.  The early stage uses it to identity-map RAM and to place the
// 36-bit CCSR window at a 32-bit effective address.
namespace astia::arch::ppc::tlb {
    inline constexpr u32 entry_count = 16;

    /// One TLB1 window.  `effective` is the 32-bit EA, `physical` the up to
    /// 36-bit PA.  `size` must be a power of four (4 KiB .. 1 GiB) and both
    /// addresses must be aligned to it.  Permission bits are the MAS3 U/S
    /// pairs; the default is supervisor-only.
    struct window {
        u64  effective = 0;
        u64  physical  = 0;
        u64  size      = 0;
        bool device    = false;
        /// MAS1[TS]: true selects translation space 1 (MSR[IS|DS]=1).
        bool address_space_one = true;
        bool user              = false;
        bool user_write        = false;
        bool user_exec         = false;
    };

    /// Install one window in the next free TLB1 entry.
    bool map(const window& value);

    /// Change the physical frame behind an existing 4 KiB TLB1 window.
    bool remap(u64 effective, u64 physical, bool address_space_one = true);

    /// Install [effective, effective+size) -> [physical, physical+size) as a
    /// sequence of the largest aligned power-of-four windows.  `device`
    /// selects cache-inhibited, guarded WIMGE attributes.
    bool map_region(u64 effective, u64 physical, u64 size, bool device,
                    bool address_space_one = true);

    /// One installed TLB1 window, as recorded when it was written.
    struct mapping {
        u64  effective = 0;
        u64  physical  = 0;
        u64  size      = 0;
        bool device    = false;
        /// MAS1[TS] of the entry: true for translation space 1 (the space the
        /// kernel runs in), false for the space-0 duplicates exception
        /// handlers fetch through.
        bool address_space_one = true;
        bool user              = false;
        bool user_write        = false;
        bool user_exec         = false;
    };

    /// Find the installed TLB1 window covering `effective` in the requested
    /// translation space.  The software registry mirrors the hardware entries
    /// the port wrote itself.
    bool lookup(u64 effective, mapping& result, bool address_space_one = true);

    /// Large-page promotion: install the largest aligned power-of-four TLB1
    /// window that covers the 4 KiB page at `effective` and agrees with the
    /// requested `physical` translation, without overlapping an installed
    /// window.  Returns false when only a 4 KiB entry could cover the page;
    /// the caller then installs that entry itself.
    bool promote(u64 effective, u64 physical, bool device, bool address_space_one,
                 mapping& result);

    /// Invalidate the exact window starting at `effective` in translation
    /// space `address_space_one`.  A window that is only covered by a larger
    /// entry cannot be split here; the caller gets false instead of a
    /// silently wrong translation.
    bool unmap(u64 effective, bool address_space_one = true);

    /// Rewrite the MAS3 permission bits of the exact 4 KiB window at
    /// `effective` (same translation).  Larger windows cannot be split, so
    /// they are refused.
    bool reprotect(u64 effective, bool user, bool user_write, bool user_exec,
                   bool address_space_one = true);

    /// TLB1 entries installed so far.
    u32 used_entries();

    // ---- TLB0: 4 KiB, PID-tagged, set associative ----------------------

    /// Entry count and associativity from TLB0CFG (e500v2: 512 entries,
    /// 4-way -> 128 sets).
    u32 tlb0_entry_count();
    u32 tlb0_ways();

    /// Program the current address-space ID (PID0).  TID 0 in a TLB entry
    /// means global; address spaces use nonzero IDs.
    void set_pid(u32 value);
    u32  current_pid();

    /// Install one 4 KiB TLB0 entry for `pid` (0 = global).  The victim is
    /// round-robin per set.
    bool map_page(u64 effective, u64 physical, u32 pid, bool user, bool write, bool exec,
                  bool device);

    /// Flash-invalidate every TLB0 entry (MMUCSR0[TLB0FI]) and synchronize.
    void flush_tlb0();

    /// Make the TLB updates visible before the next instruction fetch.
    void synchronize();

    /// Turn on instruction and data translation (MSR[IS] and MSR[DS]).
    /// Entries for both translation spaces must already be installed: Book E
    /// clears MSR[IS] on exception entry, so handlers execute in space 0.
    void enable_translation();
} // namespace astia::arch::ppc::tlb
