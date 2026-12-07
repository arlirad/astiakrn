#include <astia/fs.hpp>
#include <astia/init.hpp>

namespace astia::fs {
    static core::task<void> step_fs(init::context&) {
        // The root is installed by the initrd step before /tmp and /dev are
        // mounted, so those mounts see a real target directory.
        co_return (fs::init(false)) ? astia::error_t::enone : astia::error_t::eio;
    }
} // namespace astia::fs

ASTIA_INIT_STEP(devices, fs, astia::fs::step_fs, "heap")
