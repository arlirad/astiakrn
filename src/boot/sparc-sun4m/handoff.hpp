#pragma once

#include <astia/boot/sparc/sun4m.hpp>
#include <astia/common.hpp>

// Parser for the Sun style romvec handoff OpenBIOS passes to a SPARC client.
//
// The romvec is the firmware's v0 compatibility vector (arch/sparc32/
// openprom.h in OpenBIOS): version words, a memory list, node operations,
// the console entry points, and device operations.  Only the fields this
// stage acts on are translated: the magic cookie and version, the blocking
// putchar entry, the device-tree root, /memory ranges, the ttya ESCC, the
// Slavio counter and interrupt controller windows, and the CPU clock.
namespace astia::boot::sparc::sun4m::handoff {
    enum class error {
        none,
        null_pointer,
        misaligned,
        outside_prom,
        bad_magic,
        bad_nodeops,
        no_root,
        no_address_cells,
        bad_address_cells,
        no_memory,
        bad_memory_range,
        memory_overflow,
        no_console,
        no_timer,
        no_interrupt_controller,
        no_cpu_clock,
        bad_cpu_clock,
        node_budget_exhausted,
        tree_too_deep,
    };

    /// Parse the romvec at `romvec_pointer` into typed boot information.
    error parse(u32 romvec_pointer, boot_info& info);

    /// Human-readable name of an error, for the early console.
    const char* describe(error value);
} // namespace astia::boot::sparc::sun4m::handoff
