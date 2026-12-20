#pragma once

#include <astia/common.hpp>

namespace astia::boot::pseries {
    /// Where the flattened device tree came from.
    enum class dtb_source : u8 {
        handoff_register, ///< r3 pointed at a valid FDT.
        client_interface, ///< Fetched with the OF "fdt-fetch" service through r5.
    };

    /// SLOF hands over r3/r4 = initrd start/end, r5 = OF client-interface
    /// entry, and r6/r7 = client-interface data.  A few pseries paths also
    /// pass a DTB in r3; that is accepted only after FDT header validation.
    struct handoff {
        u64 initrd_start = 0;
        u64 initrd_end   = 0;
        u64 of_entry     = 0;
        u64 of_data      = 0;
        u64 of_data2     = 0;
    };

    struct device_tree {
        const u8*  blob   = nullptr;
        u32        size   = 0;
        dtb_source source = dtb_source::client_interface;
    };

    /// Validate an FDT header inside `window` bytes: magic, a totalsize that
    /// fits the window, and a version the shared walker accepts.
    bool looks_like_fdt(const u8* blob, u32 window);

    /// Locate the DTB.  Prefers a valid FDT in the r3 handoff register and
    /// otherwise fetches it through the SLOF OF client interface into
    /// `buffer`.  Returns false (with `tree` untouched) on failure.
    bool fetch_device_tree(const handoff& registers, u8* buffer, u32 capacity,
                           device_tree& tree);

    /// Copy the RTAS firmware image into `buffer` through the OF
    /// "instantiate-rtas" method and report its entry point.  `rtas_size` is
    /// the firmware image size from the device tree ("rtas-size").  `buffer`
    /// must stay resident: RTAS runs from it.
    bool instantiate_rtas(const handoff& registers, u8* buffer, u32 capacity,
                          u32 rtas_size, u64& base, u64& entry);
} // namespace astia::boot::pseries
