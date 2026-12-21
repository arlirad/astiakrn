#pragma once

#include <astia/common.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::fs {
    class file;
}

namespace astia::gfx {
    /// Descriptor-table bridge.  gfx cannot depend on proc, so the device
    /// layer - which links both - installs these hooks.  install() puts
    /// `file` in the current process's descriptor table and returns the fd
    /// (or a negative errno); resolve() returns the file behind an fd, or an
    /// empty pointer.
    struct descriptor_ops {
        void* context                                         = nullptr;
        i32 (*install)(void* context, const mm::shptr<fs::file>& file,
                       u32 status_flags)                      = nullptr;
        mm::shptr<fs::file> (*resolve)(void* context, i32 fd) = nullptr;
    };

    void set_descriptor_ops(const descriptor_ops& ops);
} // namespace astia::gfx
