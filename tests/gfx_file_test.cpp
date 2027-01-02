#include <astia/api/gfx.h>
#include <astia/arch/cpu.hpp>
#include <astia/core/resume_queue.hpp>
#include <astia/core/timer.hpp>
#include <astia/log.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/phys_window.hpp>
#include <astia/mm/share.hpp>

#include "gfx_file.hpp"
#include "mm_arena.hpp"
#include "test.hpp"

namespace astia::gfx::detail {
    device* probe_i915(const boot::framebuffer_info&) {
        return nullptr;
    }

    device* probe_amdgpu(const boot::framebuffer_info&) {
        return nullptr;
    }

    device* probe_boot(const boot::framebuffer_info&) {
        return nullptr;
    }
} // namespace astia::gfx::detail

// gfx_file.cpp reports unpark failures; host tests have no console writer.
namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, astia::u32) {}

    void emit(level, const char*, astia::u32) {}
} // namespace astia::log::detail

// gfx_file.cpp notifies AIO poll waiters; the host test has no AIO ring.
namespace astia::sys {
    void io_device_ready_context(const astia::fs::file*) {}
} // namespace astia::sys

namespace {
    struct fake_timer {
        void* owner             = nullptr;
        void (*callback)(void*) = nullptr;
        astia::u64 delay        = 0;
        astia::u32 arms         = 0;
        astia::u32 disarms      = 0;
        bool       accept       = true;
    };

    fake_timer host_timer;

    void fire_host_timer() {
        if (host_timer.callback == nullptr)
            return;

        void (*callback)(void*) = host_timer.callback;
        void* owner             = host_timer.owner;

        host_timer.callback = nullptr;
        host_timer.owner    = nullptr;

        callback(owner);
    }
} // namespace

namespace astia::core::detail {
    bool arm_timer_callback(void*      owner, void (*callback)(void*),
                            astia::u64 nanoseconds) {
        if (!host_timer.accept)
            return false;

        host_timer.owner    = owner;
        host_timer.callback = callback;
        host_timer.delay    = nanoseconds;

        ++host_timer.arms;

        return true;
    }

    bool disarm_timer(void* owner) {
        if (host_timer.owner != owner || host_timer.callback == nullptr)
            return false;

        host_timer.owner    = nullptr;
        host_timer.callback = nullptr;

        ++host_timer.disarms;

        return true;
    }
} // namespace astia::core::detail

namespace {
    using astia::u32;
    using astia::u64;
    using astia::u8;

    constexpr u32 test_width  = 4;
    constexpr u32 test_height = 2;
    constexpr u32 test_pitch  = test_width * 4;

    class fake_device final : public astia::gfx::device {
        public:
        static constexpr u32 slot_count = 8;

        const char* name() const override {
            return "fake-gfx";
        }

        astia::gfx::mode_info display_mode() const override {
            return astia::gfx::mode_info{mode_width, mode_height, mode_pitch,
                                         astia::boot::framebuffer_pixel_format::bgrx8888};
        }

        astia::optional<astia::gfx::surface>
        alloc_surface(const astia::gfx::surface_desc& desc) override {
            u32 index = 0;

            while (index < slot_count && _slots[index].used)
                ++index;

            if (index == slot_count)
                return astia::error_t::enospc;

            slot& entry = _slots[index];

            const u32        pitch = desc.pitch != 0 ? desc.pitch : desc.width * 4;
            const astia::usz bytes = static_cast<astia::usz>(pitch) * desc.height;
            const astia::usz pages =
                (bytes + astia::mm::page_size - 1) / astia::mm::page_size;
            const astia::u64 frame = astia::mm::kernel_frames().alloc(pages);

            if (frame == astia::mm::allocator::invalid_frame)
                return astia::error_t::enomem;

            astia::mm::phys_region* const region =
                astia::mm::phys_region::adopt(frame, pages);

            if (region == nullptr) {
                astia::mm::kernel_frames().release(frame, pages);

                return astia::error_t::enomem;
            }

            entry.used          = true;
            entry.handle        = ++_next_handle;
            entry.region        = region;
            entry.info          = {};
            entry.info.width    = desc.width;
            entry.info.height   = desc.height;
            entry.info.pitch    = pitch;
            entry.info.format   = desc.format;
            entry.info.physical = frame;
            entry.info.size     = bytes;
            entry.info.pixels   = astia::mm::kernel_frames().to_virt(frame);

            ++_live;

            return make_surface(entry.handle, entry.info);
        }

        astia::optional<astia::gfx::scanout>
        create_scanout(const astia::gfx::scanout_desc& desc) override {
            if (fail_create_scanout)
                return astia::error_t::enospc;

            if (desc.width == 0 || desc.visible_height == 0 || desc.pitch == 0)
                return astia::error_t::einval;

            astia::gfx::surface_info info{};

            info.width       = desc.width;
            info.height      = desc.visible_height;
            info.pitch       = desc.pitch;
            info.format      = desc.format;
            info.physical    = 0x100;
            info.gpu_address = 0x100;
            info.size        = sizeof _scanout_pixels;
            info.pixels      = _scanout_pixels;

            astia::gfx::canvas view{};

            view.pixels = _scanout_pixels;
            view.width  = desc.width;
            view.height = desc.visible_height;
            view.pitch  = desc.pitch;
            view.format = desc.format;

            return make_scanout(make_surface(0, info), view, desc.ring_rows, 0);
        }

        bool pan(u32, u32) override {
            return false;
        }

        bool flush() override {
            ++flushes;

            return true;
        }

        bool wait_vblank(u32) override {
            ++vblank_calls;

            if (wait_hook != nullptr)
                wait_hook(wait_context);

            return true;
        }

        bool set_vblank_handler(vblank_handler handler, void* context) override {
            if (!accepts_vblank_handler)
                return false;

            registered         = handler;
            registered_context = context;
            ++set_calls;

            return true;
        }

        void clear_vblank_handler() override {
            registered         = nullptr;
            registered_context = nullptr;
            ++clear_calls;
        }

        void notify_vblank() override {
            if (registered != nullptr)
                registered(registered_context);
        }

        bool present_surface(astia::gfx::surface&) override {
            ++presents;

            return present_supported;
        }

        bool blit(astia::gfx::surface& destination, const astia::gfx::surface& source,
                  const astia::gfx::rect& source_rect,
                  const astia::gfx::rect& destination_rect) override {
            ++blit_calls;

            const bool result = astia::gfx::device::blit(destination, source, source_rect,
                                                         destination_rect);

            if (blit_hook != nullptr)
                blit_hook(blit_context);

            return result;
        }

        void release_surface(u32 handle) override {
            if (handle == 0)
                return;

            for (slot& entry : _slots) {
                if (entry.used && entry.handle == handle) {
                    entry.region->release();

                    entry.used = false;

                    --_live;

                    return;
                }
            }
        }

        astia::mm::phys_region* surface_region(u32 handle) override {
            if (handle == 0)
                return nullptr;

            for (slot& entry : _slots) {
                if (entry.used && entry.handle == handle)
                    return entry.region;
            }

            return nullptr;
        }

        u32 live_surfaces() const {
            return _live;
        }

        const u8* scanout_pixels() const {
            return _scanout_pixels;
        }

        u32 mode_width  = test_width;
        u32 mode_height = test_height;
        u32 mode_pitch  = test_pitch;

        bool accepts_vblank_handler = true;
        bool fail_create_scanout    = false;

        void (*wait_hook)(void*)          = nullptr;
        void* wait_context                = nullptr;
        void (*blit_hook)(void*)          = nullptr;
        void*          blit_context       = nullptr;
        u32            vblank_calls       = 0;
        u32            blit_calls         = 0;
        u32            flushes            = 0;
        u32            set_calls          = 0;
        u32            clear_calls        = 0;
        u32            presents           = 0;
        bool           present_supported  = false;
        vblank_handler registered         = nullptr;
        void*          registered_context = nullptr;

        private:
        struct slot {
            bool                     used   = false;
            u32                      handle = 0;
            astia::mm::phys_region*  region = nullptr;
            astia::gfx::surface_info info{};
        };

        slot _slots[slot_count]{};
        u32  _next_handle = 0;
        u32  _live        = 0;
        alignas(16) u8 _scanout_pixels[64]{};
    };

    class fake_console final : public astia::gfx::console_owner {
        public:
        bool suspend_graphics() override {
            ++suspends;

            if (suspend_hook != nullptr)
                suspend_hook(suspend_context);

            return allow;
        }

        void resume_graphics() override {
            ++resumes;
        }

        bool allow    = true;
        u32  suspends = 0;
        u32  resumes  = 0;

        void (*suspend_hook)(void*) = nullptr;
        void* suspend_context       = nullptr;
    };

    struct fixture {
        fixture() {
            astia_test::init_mm_world();

            display.attach_console(&console);

            file = astia::mm::share<astia::gfx::gfx_file>(display);

            ASTIA_CHECK(file);

            // The VFS binds this in open_file; a directly-created file binds
            // itself so flip events can hold a weak owner reference.
            file->bind_self(file);
        }

        astia::gfx::gfx_file& target() {
            return *file;
        }

        fake_device                            device;
        astia::gfx::display                    display{device};
        fake_console                           console;
        astia::mm::shptr<astia::gfx::gfx_file> file;
    };

    template <typename T>
    long ioctl(fixture& f, u64 request, T& argument) {
        auto task = f.file->ioctl(request, &argument, sizeof argument, {});

        while (!task.done()) {
            task.resume();
        }

        if (task.failed())
            return static_cast<long>(astia::error_errno(task.error()));

        return static_cast<long>(*task.value());
    }

    long ioctl_none(fixture& f, u64 request) {
        auto task = f.file->ioctl(request, nullptr, 0, {});

        while (!task.done()) {
            task.resume();
        }

        if (task.failed())
            return static_cast<long>(astia::error_errno(task.error()));

        return static_cast<long>(*task.value());
    }

    astia::i64 read_events(fixture& f, gfx_event* events, astia::usz capacity) {
        astia::fs::buffer entry{events, capacity * sizeof(gfx_event)};

        const astia::span<const astia::fs::buffer> buffers(&entry, 1);

        auto task = f.file->readv(buffers, 0, {}, true);

        while (!task.done()) {
            task.resume();
        }

        if (task.failed())
            return astia::error_errno(task.error());

        return *task.value();
    }

    gfx_buffer_info alloc(fixture& f, u32 width = test_width, u32 height = test_height,
                          u32 usage = GFX_USAGE_CPU_WRITE | GFX_USAGE_SCANOUT) {
        gfx_alloc request{};

        request.desc.width  = width;
        request.desc.height = height;
        request.desc.format = GFX_FORMAT_XRGB8888;
        request.desc.usage  = usage;

        ASTIA_CHECK(ioctl(f, GFX_IOCTL_ALLOC_BUFFER, request) == 0);

        return request.info;
    }

    long create_scanout(fixture& f, const gfx_buffer_info& info) {
        gfx_scanout_desc request{};

        request.buffer.handle  = info.handle;
        request.width          = info.width;
        request.visible_height = info.height;
        request.pitch          = info.pitch;
        request.format         = info.format;

        return ioctl(f, GFX_IOCTL_CREATE_SCANOUT, request);
    }

    long flip(fixture& f, u32 handle, u32 flags, u64 user_data = 0,
              u64* sequence = nullptr) {
        gfx_flip request{};

        request.buffer.handle = handle;
        request.flags         = flags;
        request.user_data     = user_data;

        const long result = ioctl(f, GFX_IOCTL_PAGE_FLIP, request);

        if (sequence != nullptr)
            *sequence = request.sequence;

        return result;
    }

    void take_master(fixture& f) {
        ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_TAKE_MASTER) == 0);
    }

    class test_mappable_file final : public astia::fs::file, public astia::fs::mappable {
        public:
        explicit test_mappable_file(astia::mm::phys_region* region) : _region(region) {}

        ~test_mappable_file() override {
            if (_region != nullptr)
                _region->release();
        }

        astia::optional<astia::fs::mappable&> as_mappable() override {
            return *this;
        }

        astia::mm::phys_region* memory_region() override {
            if (_region == nullptr || !_region->retain_ref())
                return nullptr;

            return _region;
        }

        astia::core::task<astia::i64> sync_mapping(astia::mm::phys_region*, astia::u64,
                                                   astia::u64, astia::u32,
                                                   astia::core::cltoken) override {
            co_return 0;
        }

        long size() const override {
            return _region == nullptr
                       ? 0
                       : static_cast<long>(_region->pages() *
                                           astia::mm::phys_region::frame_size);
        }

        private:
        astia::mm::phys_region* _region = nullptr;
    };

    /// memory_region() hands out a retained reference; a test that only
    /// inspects it must give it back or the frames leak.
    void check_scanout_region(fixture& f, bool present) {
        astia::mm::phys_region* region = f.file->memory_region();

        ASTIA_CHECK((region != nullptr) == present);

        if (region != nullptr)
            region->release_ref();
    }
} // namespace

ASTIA_TEST(gfx_get_info_reports_the_display) {
    fixture  f;
    gfx_info info{};

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_GET_INFO, info) == 0);
    ASTIA_CHECK(info.abi_version == GFX_ABI_VERSION);
    ASTIA_CHECK(info.display_count == 1);
    ASTIA_CHECK(info.width == test_width);
    ASTIA_CHECK(info.height == test_height);
    ASTIA_CHECK(info.pitch == test_pitch);
    ASTIA_CHECK(info.format == GFX_FORMAT_XRGB8888);
    ASTIA_CHECK(info.max_buffers == astia::gfx::gfx_max_buffers);
    ASTIA_CHECK(info.vblank_sequence == 0);
}

ASTIA_TEST(gfx_alloc_assigns_unique_handles) {
    fixture f;

    const gfx_buffer_info first  = alloc(f);
    const gfx_buffer_info second = alloc(f);

    ASTIA_CHECK(first.handle != 0);
    ASTIA_CHECK(second.handle != 0);
    ASTIA_CHECK(first.handle != second.handle);
    ASTIA_CHECK(first.width == test_width);
    ASTIA_CHECK(first.height == test_height);
    ASTIA_CHECK(first.format == GFX_FORMAT_XRGB8888);
    ASTIA_CHECK(f.device.live_surfaces() == 2);
}

ASTIA_TEST(gfx_free_releases_the_surface) {
    fixture f;

    const gfx_buffer_info info = alloc(f);

    gfx_handle request{};

    request.handle = info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, request) == 0);
    ASTIA_CHECK(f.device.live_surfaces() == 0);
    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, request) == -EINVAL);
}

ASTIA_TEST(gfx_scanout_keeps_a_freed_buffer_alive) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    gfx_handle request{};

    request.handle = info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, request) == 0);
    ASTIA_CHECK(f.device.live_surfaces() == 1);
    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DESTROY_SCANOUT) == 0);
    ASTIA_CHECK(f.device.live_surfaces() == 0);
}

ASTIA_TEST(gfx_master_suspends_and_resumes_the_console) {
    fixture f;

    take_master(f);

    ASTIA_CHECK(f.console.suspends == 1);
    ASTIA_CHECK(f.console.resumes == 0);

    auto second = astia::mm::share<astia::gfx::gfx_file>(f.display);

    ASTIA_CHECK(second);

    auto task = second->ioctl(GFX_IOCTL_TAKE_MASTER, nullptr, 0, {});

    while (!task.done()) {
        task.resume();
    }

    ASTIA_CHECK(!task.failed());
    ASTIA_CHECK(*task.value() == -EBUSY);

    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DROP_MASTER) == 0);
    ASTIA_CHECK(f.console.resumes == 1);
}

ASTIA_TEST(gfx_vt_switch_parks_and_unparks_the_master) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    check_scanout_region(f, true);

    // Leaving the master's VT gives the display back to the console.
    ASTIA_CHECK(f.display.vt_switch(0, 1));
    ASTIA_CHECK(f.console.resumes == 1);
    ASTIA_CHECK(f.device.clear_calls == 1);
    check_scanout_region(f, false);
    ASTIA_CHECK(f.display.master_is(*f.file));

    // Master-only operations wait for the VT to come back.
    ASTIA_CHECK(create_scanout(f, info) == -EAGAIN);
    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT) == -EAGAIN);

    gfx_vblank vblank{};

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_WAIT_VBLANK, vblank) == -EAGAIN);

    // Switching between console VTs keeps it parked.
    ASTIA_CHECK(f.display.vt_switch(1, 2));
    ASTIA_CHECK(f.console.suspends == 1);

    // Entering the master's VT hands the display back.
    ASTIA_CHECK(f.display.vt_switch(2, 0));
    ASTIA_CHECK(f.console.suspends == 2);
    ASTIA_CHECK(f.device.set_calls == 2);
    check_scanout_region(f, true);

    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT) == 0);

    f.display.vblank();
}

ASTIA_TEST(gfx_vt_switch_restores_a_master_without_a_scanout) {
    fixture f;

    take_master(f);

    ASTIA_CHECK(f.display.vt_switch(0, 1));
    ASTIA_CHECK(f.console.resumes == 1);

    // With nothing to restore the console stays in charge and no vblank
    // handler is registered for an empty scanout.
    ASTIA_CHECK(f.display.vt_switch(1, 0));
    ASTIA_CHECK(f.console.suspends == 1);
    ASTIA_CHECK(f.device.set_calls == 1);

    const gfx_buffer_info info = alloc(f);

    // Creating a scanout takes the display from the console.
    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(f.console.suspends == 2);
    ASTIA_CHECK(f.device.set_calls == 2);
}

ASTIA_TEST(gfx_vt_switch_defers_while_a_flip_is_pending) {
    fixture f;

    take_master(f);

    const gfx_buffer_info first = alloc(f);

    ASTIA_CHECK(create_scanout(f, first) == 0);

    const gfx_buffer_info second = alloc(f);

    ASTIA_CHECK(flip(f, second.handle, GFX_FLIP_EVENT) == 0);

    // Parking now would strand the flip's completion event.
    ASTIA_CHECK(!f.display.vt_switch(0, 1));

    f.display.vblank();

    ASTIA_CHECK(f.display.vt_switch(0, 1));
    ASTIA_CHECK(f.console.resumes == 1);
}

ASTIA_TEST(gfx_vt_switch_defers_while_a_flip_is_armed) {
    fixture f;

    take_master(f);

    const gfx_buffer_info first = alloc(f);

    ASTIA_CHECK(create_scanout(f, first) == 0);

    const gfx_buffer_info second = alloc(f);

    f.device.present_supported = true;

    ASTIA_CHECK(flip(f, second.handle, GFX_FLIP_EVENT) == 0);

    // First vblank retires the flip; the plane latches at the next one.
    f.display.vblank();

    ASTIA_CHECK(f.device.presents == 1);
    ASTIA_CHECK(!f.display.vt_switch(0, 1));

    f.display.vblank();

    ASTIA_CHECK(f.display.vt_switch(0, 1));
}

ASTIA_TEST(gfx_vt_switch_from_interrupt_queues_the_handoff) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    // The hotkey path runs in interrupt context: the VT switch is accepted
    // but the console handoff waits for task context.
    astia::arch::cpu::interrupt_enter();

    ASTIA_CHECK(f.display.vt_switch(0, 1));
    ASTIA_CHECK(f.console.resumes == 0);

    astia::arch::cpu::interrupt_exit();

    f.display.vblank();

    ASTIA_CHECK(f.console.resumes == 1);
    check_scanout_region(f, false);
}

ASTIA_TEST(gfx_vt_switch_reconciles_rapid_interrupt_switches) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    // Two hotkeys arrive before the service runs: away and back.  The
    // queued handoff must follow the latest VT, not park for the first one.
    astia::arch::cpu::interrupt_enter();

    ASTIA_CHECK(f.display.vt_switch(0, 1));
    ASTIA_CHECK(f.display.vt_switch(1, 0));

    astia::arch::cpu::interrupt_exit();

    f.display.vblank();

    ASTIA_CHECK(f.console.resumes == 0);
    check_scanout_region(f, true);
}

ASTIA_TEST(gfx_vt_switch_drops_a_pending_request_when_master_changes) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    astia::arch::cpu::interrupt_enter();

    ASTIA_CHECK(f.display.vt_switch(0, 1));

    astia::arch::cpu::interrupt_exit();

    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DROP_MASTER) == 0);
    ASTIA_CHECK(f.console.resumes == 1);

    take_master(f);

    // The queued away-switch belonged to the old master; running it now
    // would park the new one.
    f.display.vblank();

    ASTIA_CHECK(f.console.resumes == 1);

    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DROP_MASTER) == 0);
}

ASTIA_TEST(gfx_vt_switch_drops_a_stale_generation) {
    fixture f;

    take_master(f);

    const u32 generation = f.display.master_generation_for_test();

    // A request dequeued for an older master must not park this one.
    ASTIA_CHECK(f.display.vt_switch_for_test(0, 1, generation ^ 1));
    ASTIA_CHECK(f.console.resumes == 0);

    ASTIA_CHECK(f.display.vt_switch_for_test(0, 1, generation));
    ASTIA_CHECK(f.console.resumes == 1);
}

ASTIA_TEST(gfx_vt_switch_parks_after_a_software_flip) {
    fixture f;

    f.device.accepts_vblank_handler = false;

    take_master(f);

    const gfx_buffer_info first = alloc(f);

    ASTIA_CHECK(create_scanout(f, first) == 0);

    const gfx_buffer_info second = alloc(f);

    f.device.present_supported = true;

    // The software output completes the flip in the ioctl, so the switch has
    // nothing to wait for and needs no retry timer.
    ASTIA_CHECK(flip(f, second.handle, GFX_FLIP_EVENT) == 0);

    astia::arch::cpu::interrupt_enter();

    ASTIA_CHECK(f.display.vt_switch(0, 1));

    astia::arch::cpu::interrupt_exit();

    host_timer = {};

    f.display.vblank();

    ASTIA_CHECK(host_timer.arms == 0);
    ASTIA_CHECK(!f.display.vt_timer_armed_for_test());
    ASTIA_CHECK(f.console.resumes == 1);
}

ASTIA_TEST(gfx_vt_switch_reports_a_failed_scanout_restore) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(f.display.vt_switch(0, 1));

    f.device.fail_create_scanout = true;

    ASTIA_CHECK(!f.display.vt_switch(1, 0));
    ASTIA_CHECK(f.console.resumes == 2);
    check_scanout_region(f, false);
    ASTIA_CHECK(f.display.master_is(*f.file));

    f.device.fail_create_scanout = false;

    ASTIA_CHECK(f.display.vt_switch(1, 0));
    check_scanout_region(f, true);
}

ASTIA_TEST(gfx_vt_switch_is_serialized) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(f.display.vt_switch(0, 1));

    struct context {
        fixture* f;
        bool     reentered = false;
    } state{&f};

    f.console.suspend_hook = [](void* raw) {
        auto* state = static_cast<context*>(raw);

        state->reentered = !state->f->display.vt_switch(1, 0);
    };
    f.console.suspend_context = &state;

    ASTIA_CHECK(f.display.vt_switch(1, 0));
    ASTIA_CHECK(state.reentered);

    f.console.suspend_hook = nullptr;
}

ASTIA_TEST(gfx_vt_switch_revalidates_the_parked_buffer) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(f.display.vt_switch(0, 1));

    const u32 suspends = f.console.suspends;

    // The display mode changes while the master is parked.
    f.device.mode_width = test_width + 4;
    f.device.mode_pitch = f.device.mode_width * 4;

    ASTIA_CHECK(f.display.vt_switch(1, 0));
    ASTIA_CHECK(f.console.suspends == suspends);
    check_scanout_region(f, false);

    // The old buffer no longer matches, a fresh one does.
    ASTIA_CHECK(create_scanout(f, info) == -EINVAL);

    const gfx_buffer_info fresh = alloc(f, f.device.mode_width);

    ASTIA_CHECK(create_scanout(f, fresh) == 0);
    ASTIA_CHECK(f.console.suspends == suspends + 1);
}

ASTIA_TEST(gfx_vt_switch_rolls_back_when_the_vblank_handler_fails) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(f.display.vt_switch(0, 1));

    f.device.accepts_vblank_handler = false;

    ASTIA_CHECK(!f.display.vt_switch(1, 0));
    ASTIA_CHECK(f.console.resumes == 2);
    check_scanout_region(f, false);
    ASTIA_CHECK(f.display.master_is(*f.file));

    f.device.accepts_vblank_handler = true;

    ASTIA_CHECK(f.display.vt_switch(1, 0));
    check_scanout_region(f, true);
}

ASTIA_TEST(gfx_vt_switch_without_a_master_is_a_no_op) {
    fixture f;

    ASTIA_CHECK(f.display.vt_switch(0, 1));
    ASTIA_CHECK(f.console.suspends == 0);
    ASTIA_CHECK(f.console.resumes == 0);
}

ASTIA_TEST(gfx_vt_switch_defers_while_a_flip_latches) {
    fixture f;

    take_master(f);

    const gfx_buffer_info first = alloc(f);

    ASTIA_CHECK(create_scanout(f, first) == 0);

    const gfx_buffer_info second = alloc(f);

    struct context {
        fixture* f;
        bool     deferred = false;
    } state{&f};

    f.device.blit_hook = [](void* raw) {
        auto* state = static_cast<context*>(raw);

        state->deferred = !state->f->display.vt_switch(0, 1);
    };
    f.device.blit_context = &state;

    ASTIA_CHECK(flip(f, second.handle, GFX_FLIP_EVENT) == 0);

    f.display.vblank();

    ASTIA_CHECK(state.deferred);
    ASTIA_CHECK(f.console.resumes == 0);
    check_scanout_region(f, true);

    // Once the latch finished the switch goes through.
    ASTIA_CHECK(f.display.vt_switch(0, 1));
    ASTIA_CHECK(f.console.resumes == 1);
}

ASTIA_TEST(gfx_vt_switch_defers_when_the_console_refuses_to_suspend) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(f.display.vt_switch(0, 1));

    const u32 suspends = f.console.suspends;

    f.console.allow = false;

    ASTIA_CHECK(!f.display.vt_switch(1, 0));
    ASTIA_CHECK(f.console.suspends == suspends + 1);
    ASTIA_CHECK(f.console.resumes == 1);
    check_scanout_region(f, false);

    f.console.allow = true;

    ASTIA_CHECK(f.display.vt_switch(1, 0));
    check_scanout_region(f, true);
}

ASTIA_TEST(gfx_drop_master_while_parked_does_not_resume_twice) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(f.display.vt_switch(0, 1));
    ASTIA_CHECK(f.console.resumes == 1);

    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DROP_MASTER) == 0);
    ASTIA_CHECK(f.console.resumes == 1);

    // The display is masterable again.
    take_master(f);
    ASTIA_CHECK(f.console.suspends == 2);
    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DROP_MASTER) == 0);
    ASTIA_CHECK(f.console.resumes == 2);
}

ASTIA_TEST(gfx_console_can_refuse_the_takeover) {
    fixture f;

    f.console.allow = false;

    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_TAKE_MASTER) == -EBUSY);
    ASTIA_CHECK(f.console.suspends == 1);
    ASTIA_CHECK(f.console.resumes == 0);
}

ASTIA_TEST(gfx_non_master_cannot_control_the_display) {
    fixture f;

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == -EPERM);
    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT) == -EPERM);
    check_scanout_region(f, false);

    gfx_vblank vblank{};

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_WAIT_VBLANK, vblank) == -EPERM);
}

ASTIA_TEST(gfx_flip_requires_a_scanout) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT) == -ENODEV);
}

ASTIA_TEST(gfx_async_flip_completes_on_vblank) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT, 7) == 0);

    gfx_event events[4]{};

    ASTIA_CHECK(read_events(f, events, 4) == -EAGAIN);

    f.display.vblank();

    const astia::i64 bytes = read_events(f, events, 4);

    ASTIA_CHECK(bytes == static_cast<astia::i64>(sizeof(gfx_event)));
    ASTIA_CHECK(events[0].type == GFX_EVENT_FLIP_COMPLETE);
    ASTIA_CHECK(events[0].user_data == 7);
    ASTIA_CHECK(events[0].sequence == 1);
}

ASTIA_TEST(gfx_software_flip_completes_without_a_vblank) {
    fixture f;

    // No vblank interrupt, as on the boot framebuffer: the flip must still be
    // serviced and deliver its event.
    f.device.accepts_vblank_handler = false;

    take_master(f);

    const gfx_buffer_info first = alloc(f);

    ASTIA_CHECK(create_scanout(f, first) == 0);

    const gfx_buffer_info second = alloc(f);

    ASTIA_CHECK(flip(f, second.handle, GFX_FLIP_EVENT, 9) == 0);

    gfx_event events[2]{};

    const astia::i64 bytes = read_events(f, events, 2);

    ASTIA_CHECK(bytes == static_cast<astia::i64>(sizeof(gfx_event)));
    ASTIA_CHECK(events[0].type == GFX_EVENT_FLIP_COMPLETE);
    ASTIA_CHECK(events[0].user_data == 9);
}

ASTIA_TEST(gfx_pending_flip_makes_the_scanout_busy) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT) == 0);
    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT) == -EBUSY);

    f.display.vblank();

    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT) == 0);
}

ASTIA_TEST(gfx_same_buffer_flip_paces_on_the_next_vblank) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    const u32 blits_before = f.device.blit_calls;

    u64 sequence = 0;

    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_BLOCK, 0, &sequence) == 0);
    ASTIA_CHECK(sequence == 1);
    ASTIA_CHECK(f.device.vblank_calls == 1);
    ASTIA_CHECK(f.device.blit_calls == blits_before + 1);
}

ASTIA_TEST(gfx_same_buffer_flip_refreshes_scanout_pixels) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    astia::mm::phys_region* region = f.device.surface_region(info.handle);

    ASTIA_CHECK(region != nullptr);

    astia::mm::phys_window window;

    ASTIA_CHECK(region->map_page(window, 0));

    auto* pixels = static_cast<u8*>(window.address());

    ASTIA_CHECK(pixels != nullptr);

    constexpr u32 bytes = test_pitch * test_height;

    for (u32 index = 0; index < bytes; ++index) {
        pixels[index] = static_cast<u8>(index + 1);

        ASTIA_CHECK(f.device.scanout_pixels()[index] == 0);
    }

    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT) == 0);

    const u32 blits_before = f.device.blit_calls;

    f.display.vblank();

    ASTIA_CHECK(f.device.blit_calls == blits_before + 1);

    for (u32 index = 0; index < bytes; ++index) {
        ASTIA_CHECK(f.device.scanout_pixels()[index] == static_cast<u8>(index + 1));
    }

    // Consume the completion event so it does not linger in the queue.
    gfx_event events[2]{};

    ASTIA_CHECK(read_events(f, events, 2) == static_cast<astia::i64>(sizeof(gfx_event)));
}

ASTIA_TEST(gfx_vblank_interrupt_defers_work_to_service) {
    fixture f;

    take_master(f);

    const gfx_buffer_info first = alloc(f);

    ASTIA_CHECK(create_scanout(f, first) == 0);

    const gfx_buffer_info second = alloc(f);

    ASTIA_CHECK(flip(f, second.handle, GFX_FLIP_EVENT, 9) == 0);

    const u32 blits_before = f.device.blit_calls;

    f.display.vblank_interrupt();

    // The IRQ half only retires state: no blit, no console callback, and no
    // event until service() runs in task context.
    ASTIA_CHECK(f.device.blit_calls == blits_before);
    ASTIA_CHECK(f.console.resumes == 0);

    gfx_event events[2]{};

    ASTIA_CHECK(read_events(f, events, 2) == -EAGAIN);

    f.display.service();

    ASTIA_CHECK(f.device.blit_calls == blits_before + 1);

    const astia::i64 bytes = read_events(f, events, 2);

    ASTIA_CHECK(bytes == static_cast<astia::i64>(sizeof(gfx_event)));
    ASTIA_CHECK(events[0].type == GFX_EVENT_FLIP_COMPLETE);
    ASTIA_CHECK(events[0].user_data == 9);
    ASTIA_CHECK(events[0].sequence == 1);

    // Clear the wake the interrupt half scheduled before the manual service.
    astia::core::drain_resumes();
}

ASTIA_TEST(gfx_vblank_interrupt_wakes_the_service_task) {
    fixture f;

    take_master(f);

    const gfx_buffer_info first = alloc(f);

    ASTIA_CHECK(create_scanout(f, first) == 0);

    const gfx_buffer_info second = alloc(f);

    ASTIA_CHECK(flip(f, second.handle, GFX_FLIP_EVENT, 11) == 0);

    const u32 blits_before = f.device.blit_calls;

    f.display.vblank_interrupt();

    ASTIA_CHECK(f.device.blit_calls == blits_before);

    astia::core::drain_resumes();

    ASTIA_CHECK(f.device.blit_calls == blits_before + 1);

    gfx_event events[2]{};

    ASTIA_CHECK(read_events(f, events, 2) == static_cast<astia::i64>(sizeof(gfx_event)));
    ASTIA_CHECK(events[0].type == GFX_EVENT_FLIP_COMPLETE);
    ASTIA_CHECK(events[0].user_data == 11);
    ASTIA_CHECK(events[0].sequence == 1);
}

ASTIA_TEST(gfx_vblank_sequence_is_monotonic) {
    fixture f;

    take_master(f);

    gfx_vblank first{};
    gfx_vblank second{};

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_WAIT_VBLANK, first) == 0);
    ASTIA_CHECK(ioctl(f, GFX_IOCTL_WAIT_VBLANK, second) == 0);
    ASTIA_CHECK(first.sequence == 1);
    ASTIA_CHECK(second.sequence == 2);

    gfx_vblank ahead{};

    ahead.sequence = 5;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_WAIT_VBLANK, ahead) == -EINVAL);
}

ASTIA_TEST(gfx_master_loss_cancels_a_pending_flip) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT) == 0);

    gfx_handle request{};

    request.handle = info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, request) == 0);
    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DROP_MASTER) == 0);
    ASTIA_CHECK(f.device.live_surfaces() == 0);
    ASTIA_CHECK(f.console.resumes == 1);

    gfx_event        events[4]{};
    const astia::i64 bytes = read_events(f, events, 4);

    ASTIA_CHECK(bytes == static_cast<astia::i64>(sizeof(gfx_event)));
    ASTIA_CHECK(events[0].type == GFX_EVENT_MASTER_LOST);

    // The context is at end of events after master loss.
    ASTIA_CHECK(read_events(f, events, 4) == 0);

    // Taking master again revives the event stream instead of staying at EOF.
    take_master(f);
    ASTIA_CHECK(read_events(f, events, 4) == -EAGAIN);
}

ASTIA_TEST(gfx_blocking_flip_fails_when_master_drops) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    f.device.wait_hook = [](void* context) {
        auto* value = static_cast<fixture*>(context);

        (void) value->display.drop_master(*value->file);
    };
    f.device.wait_context = &f;

    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_BLOCK) == -ENODEV);
}

ASTIA_TEST(gfx_event_queue_reports_overflow) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    for (u32 index = 0; index < 70; ++index) {
        ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT, index) == 0);
        f.display.vblank();
    }

    gfx_event        events[80]{};
    const astia::i64 bytes = read_events(f, events, 80);

    ASTIA_CHECK(bytes == static_cast<astia::i64>(65 * sizeof(gfx_event)));
    ASTIA_CHECK(events[0].type == GFX_EVENT_OVERFLOW);
    ASTIA_CHECK(events[0].user_data == 6);
    ASTIA_CHECK(events[1].type == GFX_EVENT_FLIP_COMPLETE);
    ASTIA_CHECK(events[1].sequence == 7);
    ASTIA_CHECK(events[1].user_data == 6);
    ASTIA_CHECK(events[64].sequence == 70);
    ASTIA_CHECK(events[64].user_data == 69);
}

ASTIA_TEST(gfx_ioctl_rejects_a_short_argument) {
    fixture  f;
    gfx_info info{};

    auto task = f.file->ioctl(GFX_IOCTL_GET_INFO, &info, sizeof info - 1, {});

    while (!task.done()) {
        task.resume();
    }

    ASTIA_CHECK(!task.failed());
    ASTIA_CHECK(*task.value() == -EINVAL);
}

ASTIA_TEST(gfx_alloc_rejects_unsupported_requests) {
    fixture   f;
    gfx_alloc request{};

    request.desc.width  = test_width;
    request.desc.height = test_height;
    request.desc.format = 99;
    request.desc.usage  = GFX_USAGE_CPU_WRITE;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_ALLOC_BUFFER, request) == -EINVAL);

    request.desc.format = GFX_FORMAT_XRGB8888;
    request.desc.usage  = 1u << 31;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_ALLOC_BUFFER, request) == -EINVAL);

    request.desc.usage = GFX_USAGE_CPU_WRITE;
    request.desc.pitch = 4;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_ALLOC_BUFFER, request) == -EINVAL);

    request.desc.pitch    = 0;
    request.desc.reserved = 1;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_ALLOC_BUFFER, request) == -EINVAL);

    // A width whose byte size overflows 32 bits is still rejected.
    request.desc.width    = 0x40000000;
    request.desc.pitch    = 0x10;
    request.desc.reserved = 0;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_ALLOC_BUFFER, request) == -EINVAL);
}

ASTIA_TEST(gfx_flip_rejects_a_mismatched_buffer) {
    fixture f;

    take_master(f);

    const gfx_buffer_info scanout_buffer = alloc(f);

    ASTIA_CHECK(create_scanout(f, scanout_buffer) == 0);

    const gfx_buffer_info small = alloc(f, 2, 2);

    ASTIA_CHECK(flip(f, small.handle, GFX_FLIP_EVENT) == -EINVAL);

    gfx_flip request{};

    request.buffer.handle = scanout_buffer.handle;
    request.flags         = GFX_FLIP_EVENT;
    request.reserved      = 1;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_PAGE_FLIP, request) == -EINVAL);
}

ASTIA_TEST(gfx_scanout_rejects_wrong_geometry) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f, 2, 2);

    ASTIA_CHECK(create_scanout(f, info) == -EINVAL);

    gfx_scanout_desc request{};

    request.buffer.handle  = info.handle;
    request.width          = 2;
    request.visible_height = 3;
    request.pitch          = info.pitch;
    request.format         = info.format;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_CREATE_SCANOUT, request) == -EINVAL);

    request.visible_height = 2;
    request.reserved       = 1;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_CREATE_SCANOUT, request) == -EINVAL);
}

ASTIA_TEST(gfx_master_release_is_deferred_while_latching) {
    fixture f;

    take_master(f);

    const gfx_buffer_info first = alloc(f);

    ASTIA_CHECK(create_scanout(f, first) == 0);

    gfx_handle release{};

    release.handle = first.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, release) == 0);

    const gfx_buffer_info second = alloc(f);

    ASTIA_CHECK(flip(f, second.handle, GFX_FLIP_EVENT) == 0);

    struct context {
        fixture*              f;
        astia::gfx::gfx_file* other     = nullptr;
        bool                  busy      = false;
        bool                  abandoned = false;
        bool                  rejected  = false;
    } state{&f};

    auto other = astia::mm::share<astia::gfx::gfx_file>(f.display);

    ASTIA_CHECK(other);

    state.other = other.get();

    f.device.blit_hook = [](void* raw) {
        auto* state = static_cast<context*>(raw);

        state->busy = state->f->display.drop_master(*state->f->file) == -EBUSY;

        if (state->busy) {
            state->f->display.abandon_master(*state->f->file);

            state->abandoned = true;
            state->rejected  = state->f->display.take_master(*state->other) == -EBUSY;
        }
    };
    f.device.blit_context = &state;

    f.display.vblank();

    ASTIA_CHECK(state.busy);
    ASTIA_CHECK(state.abandoned);
    ASTIA_CHECK(state.rejected);
    ASTIA_CHECK(!f.display.master_is(*f.file));
    ASTIA_CHECK(f.console.resumes == 1);

    // Once the deferred release finished, another master can take over.
    ASTIA_CHECK(f.display.take_master(*other) == 0);
    ASTIA_CHECK(f.display.drop_master(*other) == 0);

    release.handle = second.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, release) == 0);
    ASTIA_CHECK(f.device.live_surfaces() == 0);

    // The display is masterable again; it did not stay owned by a dead file.
    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_TAKE_MASTER) == 0);
}

ASTIA_TEST(gfx_abandon_master_releases_when_the_latch_already_finished) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    gfx_handle release{};

    release.handle = info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, release) == 0);
    f.display.abandon_master(*f.file);

    ASTIA_CHECK(!f.display.master_is(*f.file));
    ASTIA_CHECK(f.console.resumes == 1);
    ASTIA_CHECK(f.device.live_surfaces() == 0);
    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_TAKE_MASTER) == 0);
}

ASTIA_TEST(gfx_scanout_buffer_is_mappable) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(f.file->as_mappable());
    check_scanout_region(f, false);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    astia::mm::phys_region* region = f.file->memory_region();

    ASTIA_CHECK(region != nullptr);

    const u32 flushes = f.device.flushes;

    auto synced = f.file->sync_mapping(region, 0, info.size, 0, {});

    while (!synced.done()) {
        synced.resume();
    }

    ASTIA_CHECK(!synced.failed());
    ASTIA_CHECK(f.device.flushes == flushes + 1);

    region->release_ref();

    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DESTROY_SCANOUT) == 0);
    check_scanout_region(f, false);
}

ASTIA_TEST(gfx_mapping_reference_outlives_the_scanout) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);

    astia::mm::phys_region* region = f.file->memory_region();

    ASTIA_CHECK(region != nullptr);

    gfx_handle release{};

    release.handle = info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, release) == 0);

    // The VMA-equivalent reference keeps the frames alive after the display
    // drops its buffer.
    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DESTROY_SCANOUT) == 0);
    ASTIA_CHECK(region->references() >= 1);

    astia::mm::phys_window window;

    ASTIA_CHECK(region->map_page(window, 0));

    region->release_ref();

    ASTIA_CHECK(f.device.live_surfaces() == 0);
}

ASTIA_TEST(gfx_sync_mapping_rejects_a_missing_region) {
    fixture f;

    auto task = f.file->sync_mapping(nullptr, 0, 0, 0, {});

    while (!task.done()) {
        task.resume();
    }

    ASTIA_CHECK(!task.failed());
    ASTIA_CHECK(*task.value() == -EINVAL);
}

ASTIA_TEST(gfx_export_installs_a_mappable_descriptor) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    gfx_fd_export request{};

    request.buffer.handle = info.handle;

    // Without an installer the request is refused, not silently dropped.
    astia::gfx::set_descriptor_ops({});
    ASTIA_CHECK(ioctl(f, GFX_IOCTL_EXPORT_BUFFER, request) == -ENOSYS);

    struct captured_descriptor {
        astia::mm::shptr<astia::fs::file> file{};
        astia::u32                        status = 0;
    } captured;

    astia::gfx::descriptor_ops ops{};

    ops.context = &captured;
    ops.install = [](void* context, const astia::mm::shptr<astia::fs::file>& file,
                     astia::u32 status) {
        auto* state = static_cast<captured_descriptor*>(context);

        state->file   = file;
        state->status = status;

        return 42;
    };

    astia::gfx::set_descriptor_ops(ops);

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_EXPORT_BUFFER, request) == 0);
    ASTIA_CHECK(request.fd == 42);
    ASTIA_CHECK(captured.file.get() != nullptr);
    ASTIA_CHECK(captured.status ==
                static_cast<astia::u32>(astia::fs::open_file_status_flags::readwrite));

    auto contract = captured.file->as_mappable();

    ASTIA_CHECK(contract);

    astia::mm::phys_region* region = contract->memory_region();

    ASTIA_CHECK(region != nullptr);
    ASTIA_CHECK(captured.file->size() > 0);
    ASTIA_CHECK(captured.file->mode().is_character_device());
    ASTIA_CHECK(captured.file->mode().permissions().raw() == 0600);

    region->release_ref();

    captured.file = {};

    astia::gfx::set_descriptor_ops({});
}

ASTIA_TEST(gfx_master_registers_the_vblank_handler) {
    fixture f;

    take_master(f);

    ASTIA_CHECK(f.device.set_calls == 1);
    ASTIA_CHECK(f.device.registered != nullptr);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT, 4) == 0);

    // Simulate the display interrupt: the handler retires the flip and wakes
    // the service task, which does the heavy work.
    f.device.notify_vblank();
    astia::core::drain_resumes();

    gfx_event events[2]{};

    ASTIA_CHECK(read_events(f, events, 2) == static_cast<astia::i64>(sizeof(gfx_event)));
    ASTIA_CHECK(events[0].type == GFX_EVENT_FLIP_COMPLETE);
    ASTIA_CHECK(events[0].user_data == 4);

    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DROP_MASTER) == 0);
    ASTIA_CHECK(f.device.clear_calls == 1);
    ASTIA_CHECK(f.device.registered == nullptr);
}

ASTIA_TEST(gfx_hardware_flip_completes_on_the_next_vblank) {
    fixture f;

    take_master(f);

    const gfx_buffer_info first = alloc(f);

    ASTIA_CHECK(create_scanout(f, first) == 0);

    const gfx_buffer_info second = alloc(f);
    const gfx_buffer_info third  = alloc(f);

    f.device.present_supported = true;

    ASTIA_CHECK(flip(f, second.handle, GFX_FLIP_EVENT, 6) == 0);

    // The plane is programmed on this vblank but latches on the next, so the
    // completion must not be reported yet.
    f.display.vblank();
    ASTIA_CHECK(f.device.presents == 1);

    gfx_event events[2]{};

    ASTIA_CHECK(read_events(f, events, 2) == -EAGAIN);

    f.display.vblank();
    ASTIA_CHECK(read_events(f, events, 2) == static_cast<astia::i64>(sizeof(gfx_event)));
    ASTIA_CHECK(events[0].type == GFX_EVENT_FLIP_COMPLETE);
    ASTIA_CHECK(events[0].user_data == 6);
    ASTIA_CHECK(events[0].sequence == 2);

    // A blocking flip waits for the latch too, and reports its sequence.
    u64 sequence = 0;

    ASTIA_CHECK(flip(f, third.handle, GFX_FLIP_BLOCK, 0, &sequence) == 0);
    ASTIA_CHECK(sequence == 4);
    ASTIA_CHECK(f.device.presents == 2);
}

ASTIA_TEST(gfx_import_returns_a_handle_for_the_shared_buffer) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    struct bridge {
        astia::mm::shptr<astia::fs::file> exported{};
        astia::mm::shptr<astia::fs::file> other{};
    } state;

    astia::gfx::descriptor_ops ops{};

    ops.context = &state;
    ops.install = [](void* context, const astia::mm::shptr<astia::fs::file>& file,
                     astia::u32) {
        static_cast<bridge*>(context)->exported = file;

        return 9;
    };
    ops.resolve = [](void* context, astia::i32 fd) -> astia::mm::shptr<astia::fs::file> {
        auto* shared = static_cast<bridge*>(context);

        if (fd == 9)
            return shared->exported;

        if (fd == 10)
            return shared->other;

        return {};
    };

    astia::gfx::set_descriptor_ops(ops);

    gfx_fd_export request{};

    request.buffer.handle = info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_EXPORT_BUFFER, request) == 0);
    ASTIA_CHECK(request.fd == 9);

    gfx_fd_import imported{};

    imported.fd = 9;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_IMPORT_BUFFER, imported) == 0);
    ASTIA_CHECK(imported.info.handle != info.handle);
    ASTIA_CHECK(imported.info.width == info.width);
    ASTIA_CHECK(imported.info.format == info.format);

    // The imported handle is a full buffer: it can back a scanout.
    ASTIA_CHECK(create_scanout(f, imported.info) == 0);

    // Unknown descriptor.
    imported.fd = 11;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_IMPORT_BUFFER, imported) == -EBADF);

    // A descriptor that is not a gfx buffer.
    state.other = astia::mm::shptr<astia::fs::file>::borrowed(f.file.get());
    imported.fd = 10;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_IMPORT_BUFFER, imported) == -EINVAL);

    // Reference counting: the exported file, both handles and the scanout
    // keep the buffer alive; it dies with the last of them.
    ASTIA_CHECK(ioctl_none(f, GFX_IOCTL_DESTROY_SCANOUT) == 0);

    gfx_handle release{};

    release.handle = info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, release) == 0);

    release.handle = imported.info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, release) == 0);
    ASTIA_CHECK(f.device.live_surfaces() == 1);

    state.exported = {};

    ASTIA_CHECK(f.device.live_surfaces() == 0);

    astia::gfx::set_descriptor_ops({});
}

ASTIA_TEST(gfx_import_dmabuf_flips_external_pixels) {
    fixture f;

    take_master(f);

    const gfx_buffer_info scanout = alloc(f);

    ASTIA_CHECK(create_scanout(f, scanout) == 0);

    auto* region = astia::mm::phys_region::create(1, true);

    ASTIA_CHECK(region != nullptr);

    auto file = astia::mm::share<test_mappable_file>(region);

    ASTIA_CHECK(file);

    struct bridge {
        astia::mm::shptr<astia::fs::file> file{};
    } state;

    state.file = file;

    astia::gfx::descriptor_ops ops{};

    ops.context = &state;
    ops.resolve = [](void* context, astia::i32 fd) -> astia::mm::shptr<astia::fs::file> {
        auto* shared = static_cast<bridge*>(context);

        return fd == 77 ? shared->file : astia::mm::shptr<astia::fs::file>{};
    };

    astia::gfx::set_descriptor_ops(ops);

    astia::mm::phys_window window;

    ASTIA_CHECK(region->map_page(window, 0));

    auto* pixels = static_cast<u8*>(window.address());

    ASTIA_CHECK(pixels != nullptr);

    constexpr u32 offset = 8;
    constexpr u32 bytes  = test_pitch * test_height;

    for (u32 index = 0; index < bytes; ++index) {
        pixels[offset + index] = static_cast<u8>(index + 1);
    }

    gfx_dmabuf_import request{};

    request.fd     = 77;
    request.offset = offset;
    request.width  = test_width;
    request.height = test_height;
    request.stride = test_pitch;
    request.format = GFX_FORMAT_XRGB8888;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_IMPORT_DMABUF, request) == 0);
    ASTIA_CHECK(request.info.handle != 0);
    ASTIA_CHECK(request.info.width == test_width);
    ASTIA_CHECK(request.info.height == test_height);
    ASTIA_CHECK(request.info.pitch == test_pitch);
    ASTIA_CHECK(request.info.format == GFX_FORMAT_XRGB8888);
    ASTIA_CHECK(request.info.size == offset + bytes);

    // Imported handles are read-only sources, not scanout targets.
    ASTIA_CHECK(create_scanout(f, request.info) == -EINVAL);

    ASTIA_CHECK(flip(f, request.info.handle, GFX_FLIP_EVENT) == 0);

    f.display.vblank();

    const u8* scanout_pixels = f.device.scanout_pixels();

    for (u32 index = 0; index < bytes; ++index) {
        ASTIA_CHECK(scanout_pixels[index] == static_cast<u8>(index + 1));
    }

    gfx_handle release{};

    release.handle = request.info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, release) == 0);

    // Invalid geometry, format, flags and non-mappable descriptors.
    request = {};

    request.fd     = 77;
    request.width  = test_width;
    request.height = test_height;
    request.stride = test_width * 4;
    request.format = GFX_FORMAT_XRGB8888;
    request.flags  = 1;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_IMPORT_DMABUF, request) == -EINVAL);

    request.flags  = 0;
    request.format = GFX_FORMAT_ARGB8888;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_IMPORT_DMABUF, request) == -EINVAL);

    request.format = GFX_FORMAT_XRGB8888;
    request.stride = test_width * 4 - 4;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_IMPORT_DMABUF, request) == -EINVAL);

    request.stride = test_width * 4;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_IMPORT_DMABUF, request) == 0);

    release.handle = request.info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, release) == 0);

    // Any mappable descriptor works; the gfx node itself exposes its
    // current scanout mapping.
    state.file = astia::mm::shptr<astia::fs::file>::borrowed(f.file.get());
    request.fd = 77;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_IMPORT_DMABUF, request) == 0);

    release.handle = request.info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, release) == 0);

    request.fd = 78;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_IMPORT_DMABUF, request) == -EBADF);

    state.file = {};
    file       = {};

    astia::gfx::set_descriptor_ops({});
}

ASTIA_TEST(gfx_export_reports_identity_table_exhaustion) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    astia::mm::shptr<astia::fs::file> files[astia::gfx::gfx_max_exported]{};

    for (astia::u32 index = 0; index < astia::gfx::gfx_max_exported; ++index) {
        ASTIA_CHECK(f.file->export_buffer(info.handle, files[index]) == 0);
    }

    astia::mm::shptr<astia::fs::file> extra{};

    // A descriptor that could never be imported is refused up front.
    ASTIA_CHECK(f.file->export_buffer(info.handle, extra) == -ENFILE);

    for (auto& file : files) {
        file = {};
    }

    ASTIA_CHECK(f.file->export_buffer(info.handle, extra) == 0);
}

ASTIA_TEST(gfx_node_registers_as_root_only_character_device) {
    fixture f;

    if (!astia::fs::device_namespace_ready())
        ASTIA_CHECK(astia::fs::activate_device_namespace() == 0);

    astia::fs::device_node_handle handle{};

    ASTIA_CHECK(astia::gfx::register_gfx_node(*f.file, "gfx", &handle) == 0);
    ASTIA_CHECK(handle.valid());

    astia::fs::device_node_info info{};

    ASTIA_CHECK(astia::fs::lookup_device_node("gfx", info) == 0);
    ASTIA_CHECK(info.type == astia::fs::file_type::character);
    ASTIA_CHECK(info.permissions.raw() == 0600);
    ASTIA_CHECK((info.capabilities &
                 static_cast<astia::u32>(astia::fs::device_node_capability::readable)) !=
                0);
    ASTIA_CHECK((info.capabilities &
                 static_cast<astia::u32>(astia::fs::device_node_capability::pollable)) !=
                0);
    ASTIA_CHECK((info.capabilities &
                 static_cast<astia::u32>(astia::fs::device_node_capability::ioctlable)) !=
                0);
    ASTIA_CHECK((info.capabilities &
                 static_cast<astia::u32>(astia::fs::device_node_capability::mappable)) !=
                0);
    ASTIA_CHECK(astia::fs::unregister_device_node(handle) == 0);
}

ASTIA_TEST(gfx_close_with_pending_flip_releases_everything) {
    fixture f;

    take_master(f);

    const gfx_buffer_info info = alloc(f);

    ASTIA_CHECK(create_scanout(f, info) == 0);
    ASTIA_CHECK(flip(f, info.handle, GFX_FLIP_EVENT) == 0);

    gfx_handle request{};

    request.handle = info.handle;

    ASTIA_CHECK(ioctl(f, GFX_IOCTL_FREE_BUFFER, request) == 0);

    f.file = {};

    ASTIA_CHECK(f.device.live_surfaces() == 0);
    ASTIA_CHECK(f.console.resumes == 1);
}
