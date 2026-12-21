#include <astia/boot.hpp>
#include <astia/boot/virt/efi.hpp>
#include <astia/boot/virt/multiboot2.hpp>
#include <astia/boot/virt/pvh.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>

using logs = astia::log::context<"boot">::child<"virt">;

namespace astia::boot::virt {
    namespace {
        constexpr u64 identity_map_limit = 1_gib;

        bool identity_span(const void* address, span<const u8>& result) {
            const u64 physical = reinterpret_cast<u64>(address);
            if (physical >= identity_map_limit)
                return false;

            result = span<const u8>(static_cast<const u8*>(address),
                                    static_cast<usz>(identity_map_limit - physical));

            return true;
        }
    } // namespace

    static core::task<void> step_boot(init::context& ctx) {
        static astia::boot::boot_info info{};
        span<const u8>                start_info;

        if (!identity_span(ctx.start_info, start_info))
            co_return astia::error_t::eio;

        const span<const u8> physical_memory =
            span<const u8>::bytes(0, static_cast<usz>(identity_map_limit));
        const span<const u8> pvh_start(start_info.data(), 56);

        if (is_efi_handoff(start_info)) {
            if (!parse_efi_handoff(start_info, physical_memory, info))
                co_return astia::error_t::eio;
        }
        else if (!parse_start_info(pvh_start, physical_memory, info) &&
                 !parse_multiboot2_info(start_info, info)) {
            co_return astia::error_t::eio;
        }

        if (info.framebuffer.valid())
            logs::info("framebuffer: paddr=%llx %ux%u pitch=%u format=%u",
                       info.framebuffer.physical_address, info.framebuffer.width,
                       info.framebuffer.height, info.framebuffer.pitch,
                       static_cast<u32>(info.framebuffer.pixel_format));
        else
            logs::info("framebuffer: absent");

        ctx.info = &info;

        co_return astia::error_t::enone;
    }
} // namespace astia::boot::virt

ASTIA_INIT_STEP(early, boot_info, astia::boot::virt::step_boot)
