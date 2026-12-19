#pragma once

#include <astia/arch/ppc64/user_layout.hpp>
#include <astia/common.hpp>

// Pure ppc64 user-image policy.  Kept out of port.cpp so the host unit test
// can exercise it without the kernel's assembly or the live CPU state.
namespace astia::arch::ppc64 {
    /// MSR bits the ppc64 entry/exit paths care about, by value in the
    /// 64-bit MSR (the conventional PowerPC bit numbering counts from the
    /// most significant bit, so PR is bit 49 and EE bit 48).
    inline constexpr u64 msr_ri = 1ull << 1;
    inline constexpr u64 msr_ir = 1ull << 5;
    inline constexpr u64 msr_dr = 1ull << 4;
    inline constexpr u64 msr_pr = 1ull << 14;
    inline constexpr u64 msr_ee = 1ull << 15;

    /// MSR a ppc64 user thread runs with: SF, VEC, VSX, EE, PR, FP, ME, IR,
    /// DR.  This is the same value context_prepare_user_start installs.
    inline constexpr u64 user_msr_image = 0x800000000280f030ull;

    /// What a sigreturn image may carry.  RI is allowed (an exception taken
    /// with RI clear can checkstop the CPU, so first entry may set it) but
    /// not required: a normal sc image reads back without it.  Everything
    /// outside this set would change the execution environment behind the
    /// kernel's back - PR=0 alone resumes in supervisor state.
    inline constexpr u64 user_msr_allowlist = user_msr_image | msr_ri;
    inline constexpr u64 user_msr_required  = user_msr_image;

    constexpr bool in_user_range(u64 address) {
        return address >= user_layout_policy::image_base &&
               address < user_layout_policy::address_limit;
    }

    /// The rfid invariant: problem state exactly when the resume address is
    /// inside the user window.  A user frame carrying a kernel continuation
    /// (PR set, kernel NIP) or a kernel frame jumping into the heap with
    /// supervisor state both violate it.
    constexpr bool valid_return_image(u64 srr0, u64 srr1) {
        const bool user = (srr1 & msr_pr) != 0;

        return user == in_user_range(srr0);
    }

    /// A sigreturn image additionally has to be a legal user MSR, and both
    /// the resume NIP and stack pointer have to land in the user window
    /// with their ABI alignment.
    constexpr bool valid_signal_image(u64 srr0, u64 srr1, u64 sp) {
        if ((srr1 & ~user_msr_allowlist) != 0 ||
            (srr1 & user_msr_required) != user_msr_required)
            return false;

        if (!in_user_range(srr0) || (srr0 & 3u) != 0)
            return false;

        if (!in_user_range(sp) || (sp & 15u) != 0)
            return false;

        return true;
    }
} // namespace astia::arch::ppc64
