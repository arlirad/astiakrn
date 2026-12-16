#pragma once

#include <astia/boot/riscv32/virt.hpp>

namespace astia::boot::riscv32::fdt {
    enum class error : u8 {
        none,
        bad_magic,
        too_small,
        bad_version,
        bad_bounds,
        bad_structure,
        bad_token,
        depth_overflow,
        bad_string,
        bad_name,
        bad_cells,
        too_many_regions,
        no_memory,
        bad_memory,
        no_console,
        bad_console,
        no_plic,
        bad_plic,
    };

    const char* describe(error value);

    /// Trusted platform console rule.  The parser only accepts an NS16550A
    /// candidate when its `reg` matches this exact MMIO base and covers at
    /// least this many bytes.  The caller supplies the values from its
    /// platform layer; the DTB never chooses where the stage writes.
    struct console_policy {
        u64 base         = 0;
        u32 minimum_size = 0;
    };

    /// Trusted platform interrupt-controller rule, the same shape as the
    /// console policy: a PLIC node is accepted only when its `reg` matches
    /// this exact MMIO base, covers at least this many bytes and fits the
    /// 32-bit physical address space.
    struct plic_policy {
        u64 base         = 0;
        u32 minimum_size = 0;
    };

    /// Parses an untrusted flattened device tree.  `window_size` bounds every
    /// read; the blob's own totalsize must fit inside it.  On success `info`
    /// carries only supported fields; on failure its contents are unspecified.
    error parse(const u8* blob, u32 window_size, console_policy console, plic_policy plic,
                virt::boot_info& info);
} // namespace astia::boot::riscv32::fdt
