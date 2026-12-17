#pragma once

#include <astia/common.hpp>

namespace astia::arch::armv7 {
    /// Exception frame built by src/arch/armv7/vector.S.
    ///
    /// The stub first saves the return state with SRSDB (the interrupted pc
    /// and cpsr), then pushes the shared registers r0-r12 plus the banked lr.
    /// The pushed lr is the banked SVC link register: for an exception from
    /// user mode it holds the return address, not the interrupted user lr.
    /// r13/r14 are banked per mode, so the interrupted user stack and link
    /// register are not part of this frame - they come back automatically on
    /// RFEIA, and code that must inspect or rewrite them (syscall image,
    /// signal delivery) switches to SYS mode itself.
    struct exception_frame {
        u32 r[13]; ///< r0-r12.
        u32 lr;    ///< Banked SVC lr (return address for a user exception).
        u32 pc;    ///< Return address (SRSDB), adjusted by the entry stub.
        u32 cpsr;  ///< Interrupted CPSR (SPSR).
    };

    inline constexpr u32 exception_frame_gpr_count   = 13;
    inline constexpr u32 exception_frame_r_offset    = 0x00;
    inline constexpr u32 exception_frame_lr_offset   = 0x34;
    inline constexpr u32 exception_frame_pc_offset   = 0x38;
    inline constexpr u32 exception_frame_cpsr_offset = 0x3c;
    inline constexpr u32 exception_frame_size        = 0x40;

    /// Frozen userspace ABI: the SVC call number travels in r7, the six
    /// arguments in r0-r5, and the result comes back in r0.
    inline constexpr u32 exception_frame_syscall_number_offset = 0x1c;
    inline constexpr u32 exception_frame_syscall_arg_offset    = 0x00;
    inline constexpr u32 exception_frame_syscall_arg_count     = 6;

    /// ARMv7-A vector table: eight words, 32-byte aligned, installed via VBAR.
    inline constexpr u32 exception_vector_slot_size       = 0x04;
    inline constexpr u32 exception_vector_table_size      = 0x20;
    inline constexpr u32 exception_vector_table_alignment = 0x20;

    inline constexpr u32 exception_vector_reset          = 0;
    inline constexpr u32 exception_vector_undefined      = 1;
    inline constexpr u32 exception_vector_svc            = 2;
    inline constexpr u32 exception_vector_prefetch_abort = 3;
    inline constexpr u32 exception_vector_data_abort     = 4;
    inline constexpr u32 exception_vector_reserved       = 5;
    inline constexpr u32 exception_vector_irq            = 6;
    inline constexpr u32 exception_vector_fiq            = 7;

    /// CPSR mode field values used by the dispatch.
    inline constexpr u32 armv7_mode_usr = 0x10;
    inline constexpr u32 armv7_mode_svc = 0x13;
    inline constexpr u32 armv7_mode_sys = 0x1f;

    static_assert(sizeof(exception_frame) == exception_frame_size);
    static_assert(alignof(exception_frame) == 4);
    static_assert(exception_frame_size % 8 == 0);

    static_assert(__builtin_offsetof(exception_frame, r[0]) == exception_frame_r_offset);
    static_assert(__builtin_offsetof(exception_frame, lr) == exception_frame_lr_offset);
    static_assert(__builtin_offsetof(exception_frame, pc) == exception_frame_pc_offset);
    static_assert(__builtin_offsetof(exception_frame, cpsr) ==
                  exception_frame_cpsr_offset);
    static_assert(__builtin_offsetof(exception_frame, r[7]) ==
                  exception_frame_syscall_number_offset);
} // namespace astia::arch::armv7
