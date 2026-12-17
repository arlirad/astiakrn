#include <astia/boot.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>

#include "init_internal.hpp"

namespace astia::mm {
    namespace {
        using logs = astia::log::context<"mm">;

        /// Reservation map consumed by the frame allocator's init.  It cannot
        /// live on step_frames' coroutine frame: a full memory_map is larger
        /// than one frame-pool slot (2 KiB), and an allocation that does not
        /// fit silently fails the coroutine.  step_frames runs once on the
        /// boot CPU before any heap exists, so boot-static storage is the only
        /// option; boot_reservations() clears it on every call.
        memory_map boot_reserved;

        /// True when `reserved` already holds one region covering
        /// [base, base + size).
        bool already_reserved(const memory_map& reserved, u64 base, u64 size) {
            u64 end = 0;

            if (!range_end(base, size, end))
                return false;

            for (const auto& region : reserved) {
                u64 region_stop = 0;

                if (!region_end(region, region_stop))
                    continue;

                if (region.base <= base && end <= region_stop)
                    return true;
            }

            return false;
        }

        /// Add a boot-owned range unless an earlier reservation already
        /// covers it.  Overlapping entries are legal but each one costs a
        /// slot of the fixed-capacity map, and loaders commonly describe the
        /// same range both in the memory map and in a dedicated field.
        bool add_boot_range(memory_map& reserved, u64 physical, u64 size) {
            if (size == 0 || physical > ~u64{0} - size)
                return true;

            if (already_reserved(reserved, physical, size))
                return true;

            return reserved.try_add(physical, size, memory_type::reserved);
        }
    } // namespace

    bool boot_reservations(const boot::boot_info& info, memory_map& reserved) {
        reserved.clear();

        // Firmware and loader reservations in the memory map: kernel image,
        // device tree, initrd, module window and the platform scanout all
        // live here.  They go in first so the loader-owned fields below do
        // not duplicate them.
        for (const auto& region : info.memory) {
            if (region.type == memory_type::reserved &&
                !add_boot_range(reserved, region.base, region.size))
                return false;
        }

        // Boot data the loader handed over lives in physical RAM but must
        // survive the kernel: it has to be known before the frame allocator
        // places (and writes) its bitmap, so it is collected here rather than
        // passed to reserve() after init has already clobbered it.
        const auto& framebuffer = info.framebuffer;

        if (framebuffer.valid() &&
            !add_boot_range(reserved, framebuffer.physical_address,
                            static_cast<u64>(framebuffer.pitch) * framebuffer.height))
            return false;

        if (!add_boot_range(reserved, info.boot_data.paddr, info.boot_data.size) ||
            !add_boot_range(reserved, info.initrd.paddr, info.initrd.size))
            return false;

        for (usz i = 0; i < info.module_count; ++i) {
            if (!add_boot_range(reserved, info.modules[i].paddr, info.modules[i].size))
                return false;
        }

        return true;
    }

    core::task<void> step_frames(init::context& ctx) {
        if (!ctx.info)
            co_return astia::error_t::eio;

        if (!boot_reservations(*ctx.info, boot_reserved)) {
            logs::error("frame allocator: boot reservation map is full");

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        const auto result = kernel_frames().init(ctx.info->memory, boot_reserved);

        if (!result.ok()) {
            logs::error("frame allocator: %s (range=[0,%llu) metadata=%llu bytes)",
                        allocator::init_error_text(result.error),
                        static_cast<unsigned long long>(result.usable_end),
                        static_cast<unsigned long long>(result.metadata_bytes));

            astia::log::flush();

            co_return astia::error_t::eio;
        }

        if (result.dropped_regions != 0)
            logs::warning("frame allocator: dropped %llu usable region(s) with no "
                          "whole frame",
                          static_cast<unsigned long long>(result.dropped_regions));

        co_return astia::error_t::enone;
    }
} // namespace astia::mm

ASTIA_INIT_STEP(memory, frames, astia::mm::step_frames, "boot_info")
