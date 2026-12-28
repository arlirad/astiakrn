#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

#include "module.hpp"

// Cross-module symbol exports.
//
// Modules are ET_REL objects whose undefined symbols resolve against the
// linked kernel symbol table.  This registry adds the second half: every
// global, default-visibility symbol a loaded module defines is registered so
// that later modules can import it.  Imports are recorded per
// (importer, provider) pair, so a provider that is still imported cannot be
// unloaded.

namespace astia::mod {
    /// One allocated section's runtime placement, as laid out by the ELF
    /// loader.
    struct module_section_address {
        u16 shndx   = 0;
        u64 address = 0;
    };

    /// Register `image`'s exported symbols for `owner` and record the imports
    /// its undefined symbols take from already loaded modules.  `sections`
    /// are the real placements from the loader: a symbol's address is its
    /// section address plus st_value.
    void register_module_symbols(module_id owner, span<const u8> image,
                                 span<const module_section_address> sections);

    /// Drop `owner`'s exports and its import records.  Callers must ensure
    /// nothing imports from `owner` first (see module_symbols_in_use).
    void remove_module_symbols(module_id owner);

    /// Resolve `name` against loaded modules; 0 when no module exports it.
    u64 resolve_module_symbol(const char* name);

    /// True while another loaded module imports from `owner`.
    bool module_symbols_in_use(module_id owner);

    /// True when every undefined symbol of `image` that could come from a
    /// module is already available (used to defer a load instead of failing).
    bool module_symbols_ready(span<const u8> image);

    /// Test seam: forget every registered symbol and import.
    void reset_module_symbols();
} // namespace astia::mod
