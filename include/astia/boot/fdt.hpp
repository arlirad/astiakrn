#pragma once

#include <astia/common.hpp>

// Bounded flattened-device-tree walker shared by the architecture ports.
//
// The walker owns everything that is independent of the machine: header and
// bounds validation, token traversal, node-name checks, nesting limits, path
// tracking, and the inherited bus cell counts that `reg` decoding needs.  A
// visitor supplied by the platform interprets the nodes it cares about.
namespace astia::boot::fdt {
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
        rejected, ///< A visitor callback stopped the walk.
    };

    const char* describe(error value);

    /// One node as seen by the visitor.  `path` is an absolute path such as
    /// "/soc/uart@10000000"; it is only valid for the duration of the
    /// callback.
    struct node {
        const char* path          = "";
        const char* name          = "";
        u32         depth         = 0; ///< 0 for the root node.
        u32         address_cells = 2; ///< Inherited #address-cells for this node's reg.
        u32         size_cells    = 1; ///< Inherited #size-cells for this node's reg.
    };

    struct property {
        const char* name   = "";
        const u8*   value  = nullptr;
        u32         length = 0; ///< Length in bytes, excluding padding.
    };

    struct address_range {
        u64 base = 0;
        u64 size = 0;
    };

    /// Node/property sink.  Returning false aborts the walk; `walk` then
    /// returns error::rejected and the visitor keeps its own diagnostic.
    class visitor {
        public:
        virtual ~visitor() = default;

        virtual bool begin_node(const node& value)   = 0;
        virtual bool property(const property& value) = 0;
        virtual bool end_node(const node& value)     = 0;
    };

    /// Walk an untrusted FDT.  `window_size` bounds every read; the blob's
    /// own totalsize must fit inside it.
    error walk(const u8* blob, u32 window_size, visitor& sink);

    /// Decode a node's `reg` property with the bus cells inherited at the
    /// node.  Fails when the length is not a whole number of entries, an
    /// entry needs more than two cells in either dimension, or the entry
    /// count exceeds `capacity`.
    bool decode_reg(const node& owner, const property& reg, address_range* ranges,
                    u32 capacity, u32& count);

    /// True when the NUL-separated compatible list contains `expected`.
    bool compatible_contains(const property& compatible, const char* expected);
} // namespace astia::boot::fdt
