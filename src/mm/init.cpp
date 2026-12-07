#include <astia/boot.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame_allocator.hpp>

#include "init_internal.hpp"

namespace astia::mm {
    namespace {
        using logs = astia::log::context<"mm">;

        void add_boot_range(memory_map& reserved, u64 physical, u64 size) {
            if (size == 0 || physical > ~u64{0} - size)
                return;

            reserved.add(physical, size, memory_type::reserved);
        }

        /// Boot data the loader handed over lives in physical RAM but must
        /// survive the kernel: it has to be known before the frame allocator
        /// places (and writes) its bitmap, so it is collected here rather than
        /// passed to reserve() after init has already clobbered it.
        memory_map boot_reservations(const boot::boot_info& info) {
            memory_map reserved;

            const auto& framebuffer = info.framebuffer;

            if (framebuffer.valid())
                add_boot_range(reserved, framebuffer.physical_address,
                               static_cast<u64>(framebuffer.pitch) * framebuffer.height);

            add_boot_range(reserved, info.boot_data.paddr, info.boot_data.size);
            add_boot_range(reserved, info.initrd.paddr, info.initrd.size);

            for (usz i = 0; i < info.module_count; ++i) {
                add_boot_range(reserved, info.modules[i].paddr, info.modules[i].size);
            }

            return reserved;
        }
    } // namespace

    core::task<void> step_frames(init::context& ctx) {
        if (!ctx.info)
            co_return astia::error_t::eio;

        const auto result =
            kernel_frames().init(ctx.info->memory, boot_reservations(*ctx.info));

        if (!result.ok()) {
            logs::error("frame allocator: %s (range=[0,%llu) bitmap=%llu bytes)",
                        frame_allocator::init_error_text(result.error),
                        static_cast<unsigned long long>(result.usable_end),
                        static_cast<unsigned long long>(result.bitmap_bytes));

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
