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

    /// Install an anonymous file into the current process's descriptor table
    /// and return its fd, or a negative errno.  This is the module-facing
    /// entry point for DRM PRIME/fence descriptors.
    i32 install_descriptor(const mm::shptr<fs::file>& file, u32 status_flags);

    /// Resolve an fd in the current process to its backing file, or an empty
    /// pointer when the fd is not valid for the current process.
    mm::shptr<fs::file> resolve_descriptor(i32 fd);
} // namespace astia::gfx
