#pragma once

#include <astia/common.hpp>

// Slavio interrupt controller on the sun4m SS-5.
//
// The master controller at 0x71e10000 collects the 32 system interrupt
// sources and routes them to per-CPU interrupt levels; each CPU also has a
// slave controller window at 0x71e00000.  Registers per QEMU
// hw/intc/slavio_intctl.c:
//
//   master + 0x00  pending sources (read)
//   master + 0x04  disabled sources (read)
//   master + 0x08  clear/enable sources (write one bits)
//   master + 0x0c  set/disable sources (write one bits)
//   master + 0x10  target CPU
//   cpu    + 0x00  pending levels (read)
//   cpu    + 0x04  clear pending soft interrupt (write)
//   cpu    + 0x08  set soft interrupt (write)
namespace astia::plat::sparc_sun4m::intc {
    inline constexpr u32 pending_offset  = 0x00;
    inline constexpr u32 disabled_offset = 0x04;
    inline constexpr u32 enable_offset   = 0x08;
    inline constexpr u32 disable_offset  = 0x0c;
    inline constexpr u32 target_offset   = 0x10;

    u32 pending(u32 master_base);
    u32 disabled(u32 master_base);

    /// Unmask one system interrupt source in the master controller.
    void enable(u32 master_base, u32 source);

    /// Mask one system interrupt source in the master controller.
    void disable(u32 master_base, u32 source);

    /// Route master interrupts to one CPU.
    void set_target_cpu(u32 master_base, u32 cpu);

    /// Pending interrupt levels of one CPU (bit n = level n).
    u32 cpu_pending(u32 cpu_base);

    using source_handler = void (*)(void* context);

    /// Attach one handler to a master interrupt source.  Called from the
    /// boot-CPU trap dispatcher with interrupts disabled, so the handler
    /// stays shallow and must acknowledge its device before returning.
    bool register_source(u32 source, source_handler handler, void* context);

    void unregister_source(u32 source);

    /// Run the handlers of every pending, enabled source whose Slavio
    /// level is `level`.  True when at least one handler ran.
    bool dispatch_level(u32 level);
} // namespace astia::plat::sparc_sun4m::intc
