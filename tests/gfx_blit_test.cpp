#include <astia/gfx/device.hpp>

#include "test.hpp"

namespace {
    using astia::optional;
    using astia::u32;
    using astia::u8;
    using astia::boot::framebuffer_pixel_format;
    using astia::gfx::device;
    using astia::gfx::rect;
    using astia::gfx::scanout;
    using astia::gfx::scanout_desc;
    using astia::gfx::surface;
    using astia::gfx::surface_desc;
    using astia::gfx::surface_info;

    class fake_device final : public device {
        public:
        const char* name() const override {
            return "fake";
        }

        optional<surface> alloc_surface(const surface_desc&) override {
            const u32 index = _next++;

            if (index >= 2)
                return astia::error_t::enospc;

            surface_info info{};

            info.width    = 2;
            info.height   = 2;
            info.pitch    = 8;
            info.format   = framebuffer_pixel_format::bgrx8888;
            info.physical = index + 1;
            info.size     = sizeof(_buffers[index]);
            info.pixels   = _buffers[index];

            return make_surface(index + 1, info);
        }

        bool pan(u32, u32) override {
            return false;
        }

        optional<scanout> create_scanout(const scanout_desc&) override {
            return astia::error_t::enosys;
        }

        bool flush() override {
            return true;
        }

        void release_surface(u32) override {}

        private:
        u8  _buffers[2][2 * 8]{};
        u32 _next = 0;
    };

    u8* pixels(const surface& value) {
        return const_cast<u8*>(static_cast<const volatile u8*>(value.pixels()));
    }
} // namespace

namespace astia::gfx::detail {
    device* probe_amdgpu(const boot::framebuffer_info&) {
        return nullptr;
    }

    device* probe_i915(const boot::framebuffer_info&) {
        return nullptr;
    }

    device* probe_boot(const boot::framebuffer_info&) {
        return nullptr;
    }
} // namespace astia::gfx::detail

ASTIA_TEST(gfx_surface_blit_copies_a_rectangle) {
    fake_device device;
    auto        source      = device.alloc_surface({});
    auto        destination = device.alloc_surface({});

    ASTIA_CHECK(source);
    ASTIA_CHECK(destination);

    for (u32 index = 0; index < 16; ++index) {
        pixels(source.value)[index] = static_cast<u8>(index);
    }

    ASTIA_CHECK(destination.value.blit(source.value, rect{0, 0, 2, 2}, rect{0, 0, 2, 2}));

    for (u32 index = 0; index < 16; ++index) {
        ASTIA_CHECK(pixels(destination.value)[index] == index);
    }

    ASTIA_CHECK(destination.value.blit(source.value, rect{1, 1, 1, 1}, rect{0, 0, 1, 1}));
    ASTIA_CHECK(pixels(destination.value)[0] == 12);
    ASTIA_CHECK(pixels(destination.value)[1] == 13);
    ASTIA_CHECK(pixels(destination.value)[2] == 14);
    ASTIA_CHECK(pixels(destination.value)[3] == 15);

    ASTIA_CHECK(
        !destination.value.blit(source.value, rect{2, 0, 1, 1}, rect{0, 0, 1, 1}));
    ASTIA_CHECK(
        !destination.value.blit(source.value, rect{0, 0, 2, 2}, rect{1, 0, 2, 2}));
}

ASTIA_TEST(gfx_device_default_gpu_ops_are_unavailable) {
    fake_device device;

    const astia::gfx::gpu_adapter_info info = device.gpu_identity();

    ASTIA_CHECK(info.driver == nullptr);

    astia::u64 value = 0;

    ASTIA_CHECK(!device.gpu_query_param(astia::gfx::gpu_param::three_d, value));

    astia::gfx::gpu_capset_info capset{};

    ASTIA_CHECK(!device.gpu_query_capset_info(0, capset));

    astia::usz capset_size = 0;

    ASTIA_CHECK(!device.gpu_query_capset(1, 0, nullptr, 0, capset_size));
    ASTIA_CHECK(!device.sync_surface(1, astia::gfx::gpu_sync_direction::host_to_device));
    ASTIA_CHECK(device.create_gpu_context({}) == 0);

    astia::u32 fence = 0;

    ASTIA_CHECK(!device.submit_gpu({}, fence));
    ASTIA_CHECK(!device.gpu_fence_signaled(1));

    device.destroy_gpu_fence(1);
    device.destroy_gpu_context(1);
}
