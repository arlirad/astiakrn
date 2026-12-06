#include <astia/boot.hpp>
#include <astia/fs/filesystem.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame_allocator.hpp>

#include "boot.hpp"
#include "filesystems/initrd/initrd.hpp"
#include "filesystems/overlay/overlay.hpp"

namespace astia::fs {
    namespace {
        /// This module's log source.
        using logs = astia::log::context<"fs">;

        /// /tmp is a tmpfs mounted on top of the root, not part of it.  The
        /// root archive owns the mount point; the kernel never creates it.
        bool mount_boot_tmpfs() {
            constexpr char path[] = "/tmp";

            const file_type type = node_type(path);

            if (type == directory_unknown) {
                logs::error("initrd: /tmp mount point is missing");

                return false;
            }

            if (type != directory_dir) {
                logs::error("initrd: /tmp is not a directory");

                return false;
            }

            if (mount_type("tmpfs", path) != 0) {
                logs::error("initrd: /tmp mount failed");

                return false;
            }

            return true;
        }

        /// A boot without a ramdisk still needs a namespace: the devfs module
        /// mounts /dev and the self-tests expect /tmp.  Give it a writable
        /// memory root with those mount points instead of leaving the mount
        /// table without a root.  No userspace image ships here, so the boot
        /// remains a kernel self-test rather than an init launch.
        bool mount_fallback_root() {
            const creation_attributes directory_attributes{default_directory_permissions,
                                                           uid_t{}, gid_t{}};

            // Only mount points live here, so ask for the production node
            // budget explicitly instead of the larger test-image default:
            // the root table then stays inside the mount object and does not
            // spend a megabyte of heap the self-tests may need.
            constexpr char root_source[] = "nodes=32";

            if (mount_type("tmpfs", "/", root_source) != 0) {
                logs::error("initrd: fallback root mount failed");

                return false;
            }

            if (make_directory("/dev", directory_attributes) != 0 ||
                make_directory("/tmp", directory_attributes) != 0) {
                logs::error("initrd: fallback root mount points failed");

                return false;
            }

            return mount_boot_tmpfs();
        }
    } // namespace

    static bool step_initrd(init::context& context) {
        if (context.info == nullptr)
            return false;

        // The loader's ramdisk, split out of the module list by the boot step
        // (boot::boot_info::initrd). A boot without one has no root to mount,
        // so install the memory fallback above.
        const boot::module_info& ramdisk = context.info->initrd;

        if (ramdisk.paddr == 0 || ramdisk.size == 0) {
            const bool mounted = mount_fallback_root();

            seal_boot_mounts();

            return mounted;
        }

        // The ramdisk is physical memory where the bootloader left
        // it.  Hand the loader the direct-map view so any decompressed
        // storage and every file payload pointer land in the kernel half —
        // readable under any active address space, not just the kernel's own
        // map (a ring-3 spawnve reads the image through this fs).
        const void* data = mm::kernel_frames().to_virt(ramdisk.paddr);

        if (!initrd::load_boot_archive(data, static_cast<usz>(ramdisk.size))) {
            logs::error("initrd: %s container failed: %s",
                        initrd::container_name(initrd::boot_archive_container()),
                        initrd::decode_error_name(initrd::boot_archive_error()));

            return false;
        }

        initrd::archive archive;

        if (!initrd::open_boot_archive(archive))
            return false;

        logs::info("initrd: %s container, %llu -> %llu bytes",
                   initrd::container_name(initrd::boot_archive_container()),
                   static_cast<unsigned long long>(initrd::boot_archive_source_size()),
                   static_cast<unsigned long long>(initrd::boot_archive_stored_size()));

        if (!filesystems::initrd_type().attach(archive)) {
            logs::error("initrd: namespace attach failed (out of memory or "
                        "malformed entry)");

            return false;
        }

        // A development initrd opts into a writable root by carrying this
        // marker.  The archive stays the immutable lower layer; every change
        // lands in an overlay-owned tmpfs, so the production and test images
        // (which do not ship the marker) keep their read-only root.
        constexpr char dev_root_marker[]     = "etc/astia/dev-root";
        constexpr char dev_root_marker_abs[] = "/etc/astia/dev-root";

        initrd::file marker;

        const bool writable_root = initrd::find(archive, dev_root_marker, marker) ||
                                   initrd::find(archive, dev_root_marker_abs, marker);

        if (writable_root) {
            if (!filesystems::overlay_type().attach(
                    filesystems::initrd_type().mount(nullptr))) {
                logs::error("initrd: overlay lower attach failed");

                return false;
            }

            if (mount_type("overlay", "/") != 0) {
                logs::error("initrd: overlay mount failed");

                return false;
            }

            logs::info("initrd: writable root (overlay on tmpfs)");

            seal_boot_mounts();

            return mount_boot_tmpfs();
        }

        if (mount_type("initrd", "/") != 0) {
            logs::error("initrd: mount failed");

            return false;
        }

        seal_boot_mounts();

        return mount_boot_tmpfs();
    }
} // namespace astia::fs

ASTIA_INIT_STEP(devices, initrd, astia::fs::step_initrd, "fs", "boot_info")
