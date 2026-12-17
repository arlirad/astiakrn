#include <astia/boot.hpp>
#include <astia/fs/filesystem.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "boot.hpp"
#include "filesystems/initrd/initrd.hpp"
#include "filesystems/overlay/overlay.hpp"

namespace astia::fs {
    extern "C" void astia_init_trace(const char*, int) __attribute__((weak));

    namespace {
        /// This module's log source.
        using logs = astia::log::context<"fs">::child<"initrd">;
    } // namespace

    static core::task<void> step_initrd(init::context& context) {
        if (context.info == nullptr)
            co_return astia::error_t::eio;

        // The loader's ramdisk, split out of the module list by the boot step
        // (boot::boot_info::initrd). A boot without one has nothing to mount.
        const boot::module_info& ramdisk = context.info->initrd;

        if (ramdisk.paddr == 0 || ramdisk.size == 0) {
            // There is no root filesystem to validate mount points against.
            // Keep the boot window open and give the self-test namespace its
            // /tmp: a headless kernel has no archive to carry the directory.
            (void) co_await mount_type_async("tmpfs", "/tmp");

            co_return astia::error_t::enone;
        }

        // The ramdisk is physical memory where the bootloader left
        // it.  Hand the loader the direct-map view so any decompressed
        // storage and every file payload pointer land in the kernel half —
        // readable under any active address space, not just the kernel's own
        // map (a ring-3 spawnve reads the image through this fs).
        const void* data = mm::kernel_frames().to_virt(ramdisk.paddr);

        if (!initrd::load_boot_archive(data, static_cast<usz>(ramdisk.size))) {
            logs::error("%s container failed: %s",
                        initrd::container_name(initrd::boot_archive_container()),
                        initrd::decode_error_name(initrd::boot_archive_error()));

            if (astia_init_trace != nullptr)
                astia_init_trace("initrd:load",
                                 static_cast<int>(initrd::boot_archive_error()));

            co_return astia::error_t::eio;
        }

        initrd::archive archive;

        if (!initrd::open_boot_archive(archive)) {
            if (astia_init_trace != nullptr)
                astia_init_trace("initrd:open", 0);

            co_return astia::error_t::eio;
        }

        logs::info("%s container, %llu -> %llu bytes",
                   initrd::container_name(initrd::boot_archive_container()),
                   static_cast<unsigned long long>(initrd::boot_archive_source_size()),
                   static_cast<unsigned long long>(initrd::boot_archive_stored_size()));

        if (!filesystems::initrd_type().attach(archive)) {
            if (astia_init_trace != nullptr)
                astia_init_trace("initrd:attach", 0);

            logs::error("namespace attach failed (out of memory or "
                        "malformed entry)");

            co_return astia::error_t::eio;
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
                logs::error("overlay lower attach failed");

                co_return astia::error_t::eio;
            }

            auto mounted = co_await mount_type_async("overlay", "/");

            if (!mounted || mounted.value != 0) {
                logs::error("overlay mount failed");

                co_return astia::error_t::eio;
            }

            logs::info("writable root (overlay on tmpfs)");

            seal_boot_mounts();

            co_return astia::error_t::enone;
        }

        auto root_mount = co_await mount_type_async("initrd", "/");

        if (!root_mount || root_mount.value != 0) {
            if (astia_init_trace != nullptr)
                astia_init_trace("initrd:mount", 0);

            logs::error("mount failed");

            co_return astia::error_t::eio;
        }

        seal_boot_mounts();

        co_return astia::error_t::enone;
    }
} // namespace astia::fs

ASTIA_INIT_STEP(devices, initrd, astia::fs::step_initrd, "fs", "boot_info", "interrupts")
