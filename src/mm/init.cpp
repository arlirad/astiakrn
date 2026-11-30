#include <astia/boot.hpp>
#include <astia/init.hpp>
#include <astia/mm/frame_allocator.hpp>

namespace astia::mm {
    namespace {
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

    static bool step_frames(init::context& ctx) {
        if (!ctx.info)
            return false;

        kernel_frames().init(ctx.info->memory, boot_reservations(*ctx.info));

        return true;
    }
} // namespace astia::mm

ASTIA_INIT_STEP(memory, frames, astia::mm::step_frames, "boot_info")
