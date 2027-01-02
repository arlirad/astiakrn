#include "gfx_file.hpp"

#include <astia/api/errno.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/timer.hpp>
#include <astia/fs/ready.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/phys_window.hpp>
#include <astia/mm/share.hpp>

namespace astia::gfx {
    namespace detail {
        /// Write back the CPU data cache for memory the display reads.  The
        /// weak default suits coherent ports; ARMv7 overrides it because the
        /// A10 display engine does not snoop the CPU cache.
        void clean_display_cache(void* address, usz bytes);
    } // namespace detail

    namespace {
        using logs = log::context<"gfx">;

        constexpr u32 poll_in  = 0x001;
        constexpr u32 poll_err = 0x008;

        constexpr u32 vblank_service_event = 1u << 0;

        // A switch deferred by an in-flight flip retries from a timer when the
        // device has no vblank interrupt to wake the service loop.
        constexpr u64 vt_retry_delay_ns  = 10ull * 1000 * 1000;
        constexpr u8  vt_retry_max_tries = 3;

        /// The ABI names formats by value order; the boot framebuffer names
        /// them by memory order.  XRGB8888 is B,G,R,X in little-endian
        /// memory and X,R,G,B in big-endian memory.
        optional<boot::framebuffer_pixel_format> native_format(u32 format) {
            if (format != GFX_FORMAT_XRGB8888)
                return error_t::einval;

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
            return boot::framebuffer_pixel_format::rgbx8888;
#else
            return boot::framebuffer_pixel_format::bgrx8888;
#endif
        }

        u32 abi_format(boot::framebuffer_pixel_format format) {
            switch (format) {
            case boot::framebuffer_pixel_format::rgbx8888:
            case boot::framebuffer_pixel_format::bgrx8888:
                return GFX_FORMAT_XRGB8888;
            case boot::framebuffer_pixel_format::rgb888:
            case boot::framebuffer_pixel_format::bgr888:
                return 0;
            }

            return 0;
        }

        template <typename T>
        T* argument(void* argp, usz size) {
            if (argp == nullptr || size != sizeof(T))
                return nullptr;

            return static_cast<T*>(argp);
        }

        /// Write back the CPU cache over [offset, offset + length) pages of a
        /// userspace mapping so a non-coherent display engine sees the
        /// pixels it wrote.
        void clean_mapping(mm::phys_region* mapping, u64 offset, u64 length) {
            if (mapping == nullptr || length == 0)
                return;

            const u64 page_bytes = mm::phys_region::frame_size;
            const usz first      = static_cast<usz>(offset / page_bytes);
            const usz pages = static_cast<usz>((length + page_bytes - 1) / page_bytes);

            mm::phys_window window;

            for (usz index = first; index < first + pages && index < mapping->pages();
                 ++index) {
                if (mapping->map_page(window, index))
                    detail::clean_display_cache(window.address(), page_bytes);
            }
        }

        descriptor_ops registered_descriptor_ops{};

        // Identity table for exported buffer descriptors: the file object is
        // shared by every process the descriptor is passed to, so it is the
        // key that turns a descriptor back into a buffer handle.  It is a
        // kernel-wide bounded table, one entry per exported buffer file.
        struct exported_buffer {
            fs::file*             file = nullptr;
            mm::shptr<gfx_buffer> buffer{};
        };

        struct exported_registry {
            exported_buffer entries[gfx_max_exported]{};
            /// Only taken from task context (ioctl and buffer-file
            /// destruction), never from an interrupt.
            core::spinlock lock;
        };

        /// Function-local so the table needs no dynamic initializer.
        exported_registry& exported() {
            static exported_registry value;

            return value;
        }

        bool register_exported(fs::file& file, const mm::shptr<gfx_buffer>& buffer) {
            exported_registry& registry = exported();

            core::spinlock_guard guard(registry.lock);

            for (exported_buffer& entry : registry.entries) {
                if (entry.file != nullptr)
                    continue;

                entry.file   = &file;
                entry.buffer = buffer;

                return true;
            }

            return false;
        }

        void unregister_exported(fs::file& file) {
            exported_registry& registry = exported();

            mm::shptr<gfx_buffer> released{};

            {
                core::spinlock_guard guard(registry.lock);

                for (exported_buffer& entry : registry.entries) {
                    if (entry.file != &file)
                        continue;

                    entry.file = nullptr;
                    released   = static_cast<mm::shptr<gfx_buffer>&&>(entry.buffer);

                    break;
                }
            }
        }

        mm::shptr<gfx_buffer> lookup_exported(fs::file& file) {
            exported_registry& registry = exported();

            core::spinlock_guard guard(registry.lock);

            for (exported_buffer& entry : registry.entries) {
                if (entry.file == &file)
                    return entry.buffer;
            }

            return {};
        }
    } // namespace

    void set_descriptor_ops(const descriptor_ops& ops) {
        registered_descriptor_ops = ops;
    }

    i32 install_descriptor(const mm::shptr<fs::file>& file, u32 status_flags) {
        if (!file)
            return -EINVAL;

        if (registered_descriptor_ops.install == nullptr)
            return -ENOSYS;

        return registered_descriptor_ops.install(registered_descriptor_ops.context, file,
                                                 status_flags);
    }

    mm::shptr<fs::file> resolve_descriptor(i32 fd) {
        if (fd < 0 || registered_descriptor_ops.resolve == nullptr)
            return {};

        return registered_descriptor_ops.resolve(registered_descriptor_ops.context, fd);
    }

    // --- display ---------------------------------------------------------

    namespace {
        console_owner* console_registration = nullptr;
        display*       display_registration = nullptr;
    } // namespace

    void set_console_owner(console_owner* owner) {
        console_registration = owner;
    }

    console_owner* registered_console() {
        return console_registration;
    }

    display* primary_display() {
        return display_registration;
    }

    bool display_vt_switch(u32 previous, u32 next) {
        display* instance = primary_display();

        // Before bring-up there is no master and the console owns the VTs.
        return instance == nullptr || instance->vt_switch(previous, next);
    }

    long display::take_master(gfx_file& file) {
        console_owner* console = nullptr;

        cancel_vt_timer();

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_master != nullptr || _release_deferred)
                return -EBUSY;

            _master    = &file;
            _master_vt = ~u32{0};

            ++_master_generation;

            // A request queued by the previous master must not run for
            // this one.
            _vt_pending        = false;
            _vt_retry          = false;
            _vt_timer_armed    = false;
            _vt_timer_attempts = 0;

            console = _console;
        }

        if (console != nullptr && !console->suspend_graphics()) {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_master == &file)
                _master = nullptr;

            return -EBUSY;
        }

        {
            arch::interrupt_spinlock_guard guard(_lock);

            _console_active = false;
        }

        start_service();

        const bool vblank_interrupt =
            _hardware.set_vblank_handler(&display::vblank_entry, this);

        {
            arch::interrupt_spinlock_guard guard(_lock);

            _vblank_interrupt = vblank_interrupt;
        }

        return 0;
    }

    long display::drop_master(gfx_file& file) {
        console_owner* console = nullptr;

        bool parked = false;

        cancel_vt_timer();

        // The surface, buffer and completion records must be released
        // before the console is resumed: a single-plane device cannot give
        // the scanout back while the old owner still holds it.
        {
            pending_flip          pending{};
            scanout               released{};
            mm::shptr<gfx_buffer> current{};
            mm::shptr<gfx_buffer> latch{};
            mm::shptr<gfx_buffer> parked_buffer{};
            mm::shweak<gfx_file>  completed_owner{};

            {
                arch::interrupt_spinlock_guard guard(_lock);

                if (_master != &file)
                    return -EPERM;

                if (_latching)
                    return -EBUSY;

                _master            = nullptr;
                _master_vt         = ~u32{0};
                _vt_pending        = false;
                _vt_retry          = false;
                _vt_timer_armed    = false;
                _vt_timer_attempts = 0;

                ++_master_generation;

                _service_needed = false;
                _flip_armed     = false;

                pending         = static_cast<pending_flip&&>(_pending);
                _pending        = {};
                _armed_owner    = {};
                completed_owner = static_cast<mm::shweak<gfx_file>&&>(_completed_owner);

                // While parked the console already owns the display: the
                // scanout is gone and only the master's buffer is waiting.
                parked         = _parked;
                _parked        = false;
                _parked_vt     = ~u32{0};
                _parked_height = 0;
                parked_buffer  = static_cast<mm::shptr<gfx_buffer>&&>(_parked_buffer);

                if (_scanout_active) {
                    released        = static_cast<scanout&&>(_scanout);
                    _scanout_active = false;
                    _scanout_height = 0;
                }

                current = static_cast<mm::shptr<gfx_buffer>&&>(_current);
                latch   = static_cast<mm::shptr<gfx_buffer>&&>(_latch_buffer);

                _console_active = true;

                if (!parked)
                    console = _console;
            }
        }

        file.master_lost();

        if (!parked)
            _hardware.clear_vblank_handler();

        if (console != nullptr)
            console->resume_graphics();

        return 0;
    }

    bool display::vt_switch(u32 previous, u32 next) {
        // The PS/2 hotkey path runs in interrupt context, where the console
        // handoff and scanout creation must not run: queue the request for
        // the service coroutine and let the VT manager switch right away.
        if (arch::cpu::in_interrupt()) {
            {
                arch::interrupt_spinlock_guard guard(_lock);

                // A switch already in flight owns the parked state; drop
                // this request rather than let two switches interleave.
                if (_vt_busy)
                    return false;

                if (!_parked && _master == nullptr)
                    return true;

                // The master's display belongs to the VT it was on when the
                // first switch request arrives.
                if (_master != nullptr && _master_vt == ~u32{0})
                    _master_vt = previous;

                _vt_pending            = true;
                _vt_pending_previous   = previous;
                _vt_pending_next       = next;
                _vt_pending_generation = _master_generation;
                _vt_timer_attempts     = 0;
            }

            _service_waiters.wake(vblank_service_event);

            return true;
        }

        return vt_switch_now(previous, next, ~u32{0});
    }

    bool display::vt_switch_now(u32 previous, u32 next, u32 generation) {
        {
            arch::interrupt_spinlock_guard guard(_lock);

            // The request was dequeued for a master that has since changed:
            // it must not touch the new master's parked state.
            if (generation != ~u32{0} && generation != _master_generation)
                return true;

            if (_vt_busy)
                return false;

            _vt_busy = true;
        }

        bool parked    = false;
        bool master    = false;
        u32  master_vt = ~u32{0};

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_master != nullptr && _master_vt == ~u32{0})
                _master_vt = previous;

            parked    = _parked;
            master    = _master != nullptr;
            master_vt = _master_vt;
        }

        const bool wanted = master && next == master_vt;

        bool result = true;

        if (parked) {
            // Only entering the master's VT gives the display back;
            // switching between console VTs changes nothing.
            if (wanted)
                result = unpark();
        }
        else if (master && !wanted) {
            result = park(master_vt);
        }

        bool retry = false;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            _vt_busy = false;
            retry    = _vt_pending;
        }

        // A request queued while this switch ran gets its own service.
        if (retry)
            _service_waiters.wake(vblank_service_event);

        return result;
    }

    void display::service_vt() {
        u32  previous   = 0;
        u32  next       = 0;
        u32  generation = 0;
        bool pending    = false;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            pending = _vt_pending;

            if (pending) {
                _vt_pending = false;
                previous    = _vt_pending_previous;
                next        = _vt_pending_next;
                generation  = _vt_pending_generation;
            }
        }

        if (!pending)
            return;

        if (vt_switch_now(previous, next, generation)) {
            arch::interrupt_spinlock_guard guard(_lock);

            _vt_retry          = false;
            _vt_timer_attempts = 0;

            return;
        }

        // Retry on the next service.  If a flip or latch is what blocked the
        // switch, arm the vblank wake so the retry cannot be lost.
        bool arm_timer = false;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (!_vt_pending) {
                _vt_pending            = true;
                _vt_pending_previous   = previous;
                _vt_pending_next       = next;
                _vt_pending_generation = generation;

                const bool blocked =
                    _latching || _pending.active || _flip_armed || _service_needed;

                _vt_retry = blocked && _vblank_interrupt;

                // With no vblank interrupt there is nothing to consume
                // _vt_retry; poll a few times from the timer instead.
                if (blocked && !_vblank_interrupt && !_vt_timer_armed &&
                    _vt_timer_attempts < vt_retry_max_tries) {
                    _vt_timer_armed = true;

                    arm_timer = true;
                }
            }
        }

        if (arm_timer) {
            if (core::detail::arm_timer_callback(this, &display::vt_retry_entry,
                                                 vt_retry_delay_ns)) {
                arch::interrupt_spinlock_guard guard(_lock);

                ++_vt_timer_attempts;
            }
            else {
                // A failed arm does not consume one of the retries.
                arch::interrupt_spinlock_guard guard(_lock);

                _vt_timer_armed = false;
            }
        }
    }

    void display::vt_retry_entry(void* context) {
        auto* self = static_cast<display*>(context);

        {
            arch::interrupt_spinlock_guard guard(self->_lock);

            self->_vt_timer_armed = false;
        }

        self->_service_waiters.wake(vblank_service_event);
    }

    void display::cancel_vt_timer() {
        bool armed = false;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            armed           = _vt_timer_armed;
            _vt_timer_armed = false;
        }

        if (armed)
            (void) core::detail::disarm_timer(this);
    }

    bool display::park(u32 vt) {
        console_owner* console = nullptr;

        // The scanout must be released before the console is resumed: a
        // single-plane device cannot give the surface back while the master
        // still holds it.
        {
            scanout released{};

            {
                arch::interrupt_spinlock_guard guard(_lock);

                if (_parked)
                    return true;

                // The master went away between the switch decision and here;
                // drop_master() already resumed the console.
                if (_master == nullptr)
                    return true;

                // A flip is in flight.  Parking now would drop its completion
                // event (or strand a blocking waiter), so let it finish at the
                // next vblank and retry the switch.
                if (_latching || _pending.active || _flip_armed || _service_needed)
                    return false;

                _parked        = true;
                _parked_vt     = vt;
                _parked_height = _scanout_height;
                _parked_buffer = static_cast<mm::shptr<gfx_buffer>&&>(_current);

                if (_scanout_active) {
                    released        = static_cast<scanout&&>(_scanout);
                    _scanout_active = false;
                }

                _scanout_height = 0;
                _console_active = true;
                console         = _console;
            }
        }

        _hardware.clear_vblank_handler();

        if (console != nullptr)
            console->resume_graphics();

        return true;
    }

    bool display::unpark() {
        mm::shptr<gfx_buffer> buffer{};

        u32  height           = 0;
        u32  vt               = ~u32{0};
        bool vblank_interrupt = false;

        console_owner* console = nullptr;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (!_parked)
                return true;

            // Master ended while parked: nothing to hand the display to.
            if (_master == nullptr) {
                _parked        = false;
                _parked_vt     = ~u32{0};
                _parked_height = 0;
                _parked_buffer = {};

                return true;
            }

            if (_latching)
                return false;

            buffer           = _parked_buffer;
            height           = _parked_height;
            vt               = _parked_vt;
            vblank_interrupt = _vblank_interrupt;

            // Nothing was on screen when the master was parked, so there is
            // nothing to restore: leave the console in charge and drop the
            // parked state.  A later create_scanout() suspends it again.
            if (!buffer) {
                _parked        = false;
                _parked_vt     = ~u32{0};
                _parked_height = 0;

                return true;
            }

            // The console runs on another VT: suspending it may fail, in
            // which case the switch is deferred.  _latching keeps master
            // operations from racing the handoff.
            _latching = true;
            console   = _console;
        }

        const mode_info mode = _hardware.display_mode();

        // The mode or the buffer may have changed while the master was away.
        // If the buffer no longer fits, keep the console on screen and let
        // the master allocate a new one.
        const surface_info& info = buffer->info();

        const u32 visible = height != 0 && height <= mode.height ? height : mode.height;

        if (info.width != mode.width || info.pitch != mode.pitch ||
            abi_format(info.format) != abi_format(mode.format) || info.height < visible) {
            arch::interrupt_spinlock_guard guard(_lock);

            _parked        = false;
            _parked_vt     = ~u32{0};
            _parked_height = 0;
            _parked_buffer = {};
            _latching      = false;

            return true;
        }

        if (console != nullptr && !console->suspend_graphics()) {
            arch::interrupt_spinlock_guard guard(_lock);

            _latching = false;

            return false;
        }

        gfx_scanout_desc desc{};

        desc.width          = mode.width;
        desc.visible_height = visible;
        desc.pitch          = mode.pitch;
        desc.format         = abi_format(mode.format);

        scanout created{};

        long result = create_scanout_hardware(buffer, desc, created);

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (result == 0 && _master != nullptr) {
                _scanout        = static_cast<scanout&&>(created);
                _scanout_active = true;
                _scanout_height = desc.visible_height;
                _current        = buffer;
                _console_active = false;
            }
            else {
                if (result == 0)
                    result = -ENODEV;

                // The master died during the handoff; its deferred release
                // was waiting for this latch to finish.
                _release_deferred = false;

                if (_master == nullptr) {
                    _parked        = false;
                    _parked_vt     = ~u32{0};
                    _parked_height = 0;
                    _parked_buffer = {};
                }
            }

            if (result == 0) {
                _parked        = false;
                _parked_vt     = ~u32{0};
                _parked_height = 0;
                _parked_buffer = {};
            }

            _latching = false;
        }

        if (result != 0) {
            logs::warning("unpark: scanout restore failed (%d)",
                          static_cast<int>(result));

            // Drop any scanout built for a master that disappeared before
            // the console gets the display back.
            created = scanout{};

            // Stay parked, but give the console its display back.
            if (console != nullptr)
                console->resume_graphics();

            return false;
        }

        if (vblank_interrupt &&
            !_hardware.set_vblank_handler(&display::vblank_entry, this)) {
            logs::warning("unpark: vblank handler restore failed");

            // The interrupt source worked when the master took the display,
            // so failing now is a real error: undo the unpark instead of
            // leaving a half-restored display.
            scanout released{};

            {
                arch::interrupt_spinlock_guard guard(_lock);

                released        = static_cast<scanout&&>(_scanout);
                _scanout_active = false;
                _scanout_height = 0;
                _current        = {};
                _parked         = true;
                _parked_vt      = vt;
                _parked_height  = desc.visible_height;
                _parked_buffer  = buffer;
                _console_active = true;
            }

            _hardware.clear_vblank_handler();

            if (console != nullptr)
                console->resume_graphics();

            return false;
        }

        return true;
    }

    bool display::master_is(const gfx_file& file) const {
        arch::interrupt_spinlock_guard guard(_lock);

        return _master == &file;
    }

    u64 display::vblank_sequence() const {
        arch::interrupt_spinlock_guard guard(_lock);

        return _vblank_sequence;
    }

    mm::phys_region* display::scanout_region() const {
        arch::interrupt_spinlock_guard guard(_lock);

        if (!_current)
            return nullptr;

        mm::phys_region* region = _current->region();

        if (region == nullptr || !region->retain_ref())
            return nullptr;

        return region;
    }

    void display::abandon_master(gfx_file& file) {
        console_owner* console = nullptr;

        cancel_vt_timer();

        {
            scanout               released{};
            mm::shptr<gfx_buffer> detached{};
            mm::shptr<gfx_buffer> latch{};
            mm::shptr<gfx_buffer> parked_buffer{};
            mm::shweak<gfx_file>  completed_owner{};
            pending_flip          pending{};

            {
                arch::interrupt_spinlock_guard guard(_lock);

                if (_master != &file)
                    return;

                // Never dereference `file` here: it may be mid-destruction.
                _master            = nullptr;
                _master_vt         = ~u32{0};
                _vt_pending        = false;
                _vt_retry          = false;
                _vt_timer_armed    = false;
                _vt_timer_attempts = 0;

                ++_master_generation;

                _flip_armed  = false;
                _armed_owner = {};

                if (_latching) {
                    _release_deferred = true;

                    return;
                }

                // The latch already finished between drop_master() and this
                // lock, so finish the release now instead of leaving the
                // scanout active and the console suspended.  The latch buffer
                // and completion record belong to the retired master: nothing
                // may service them once _master is gone.
                const bool parked = _parked;

                _parked        = false;
                _parked_vt     = ~u32{0};
                _parked_height = 0;
                parked_buffer  = static_cast<mm::shptr<gfx_buffer>&&>(_parked_buffer);

                released        = static_cast<scanout&&>(_scanout);
                _scanout_active = false;
                _scanout_height = 0;
                detached        = static_cast<mm::shptr<gfx_buffer>&&>(_current);
                latch           = static_cast<mm::shptr<gfx_buffer>&&>(_latch_buffer);
                completed_owner = static_cast<mm::shweak<gfx_file>&&>(_completed_owner);
                _service_needed = false;
                pending         = static_cast<pending_flip&&>(_pending);
                _pending        = {};

                _console_active = true;

                // While parked the console was already resumed by park().
                if (!parked)
                    console = _console;
            }
        }

        if (console != nullptr)
            console->resume_graphics();
    }

    long display::create_scanout_hardware(const mm::shptr<gfx_buffer>& buffer,
                                          const gfx_scanout_desc&      desc,
                                          scanout&                     created) {
        const mode_info mode = _hardware.display_mode();

        if (mode.width == 0 || mode.height == 0)
            return -ENODEV;

        if (desc.width != mode.width || desc.visible_height == 0 ||
            desc.visible_height > mode.height || desc.pitch != mode.pitch ||
            desc.format != abi_format(mode.format))
            return -EINVAL;

        scanout_desc hardware_desc{};

        hardware_desc.width          = desc.width;
        hardware_desc.visible_height = desc.visible_height;
        hardware_desc.pitch          = desc.pitch;
        hardware_desc.ring_rows      = 0;
        hardware_desc.row_height     = 0;
        hardware_desc.format         = mode.format;

        optional<scanout> hardware = _hardware.create_scanout(hardware_desc);

        if (!hardware) {
            const i64 error = error_errno(hardware.error);

            return error < 0 ? static_cast<long>(error) : -ENODEV;
        }

        const rect damage{0, 0, mode.width, desc.visible_height};

        if (buffer->external()) {
            if (!copy_external(*buffer, hardware.value.target(), desc.visible_height))
                return -EIO;
        }
        else if (!_hardware.blit(hardware.value.target(), buffer->memory(), damage,
                                 damage)) {
            return -EIO;
        }

        (void) hardware.value.present(damage);

        created = static_cast<scanout&&>(hardware.value);

        return 0;
    }

    long display::create_scanout(gfx_file& file, const mm::shptr<gfx_buffer>& buffer,
                                 const gfx_scanout_desc& desc) {
        if (!buffer)
            return -EINVAL;

        console_owner* console = nullptr;

        bool took_display     = false;
        bool vblank_interrupt = false;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_master != &file)
                return -EPERM;

            if (_parked)
                return -EAGAIN;

            if (_scanout_active || _latching)
                return -EBUSY;

            // The console may still own the display after an unpark that
            // had no buffer to restore.  Creating a scanout takes it back.
            if (_console_active) {
                console          = _console;
                took_display     = true;
                vblank_interrupt = _vblank_interrupt;
            }

            _latching = true;
        }

        if (console != nullptr && !console->suspend_graphics()) {
            arch::interrupt_spinlock_guard guard(_lock);

            _latching = false;

            return -EBUSY;
        }

        if (took_display) {
            arch::interrupt_spinlock_guard guard(_lock);

            _console_active = false;
        }

        scanout created{};

        const long result = create_scanout_hardware(buffer, desc, created);

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (result == 0) {
                _scanout        = static_cast<scanout&&>(created);
                _scanout_active = true;
                _scanout_height = desc.visible_height;
                _current        = buffer;
            }

            _latching = false;
        }

        if (result == 0 && took_display && vblank_interrupt)
            (void) _hardware.set_vblank_handler(&display::vblank_entry, this);

        return result;
    }

    long display::destroy_scanout(gfx_file& file) {
        scanout               released{};
        mm::shptr<gfx_buffer> current{};

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_master != &file)
                return -EPERM;

            if (!_scanout_active)
                return -ENODEV;

            if (_latching || _pending.active)
                return -EBUSY;

            released        = static_cast<scanout&&>(_scanout);
            _scanout_active = false;
            _scanout_height = 0;
            current         = static_cast<mm::shptr<gfx_buffer>&&>(_current);
        }

        return 0;
    }

    long display::flip(gfx_file& file, const mm::shweak<gfx_file>& owner,
                       const mm::shptr<gfx_buffer>& buffer, const gfx_flip& request,
                       u64& sequence) {
        if (!buffer)
            return -EINVAL;

        const mode_info mode = _hardware.display_mode();

        const surface_info& info = buffer->info();

        if (info.width != mode.width || info.pitch != mode.pitch ||
            abi_format(info.format) != abi_format(mode.format))
            return -EINVAL;

        const bool want_event = (request.flags & GFX_FLIP_EVENT) != 0;
        const bool want_block = (request.flags & GFX_FLIP_BLOCK) != 0 || !want_event;

        u64  ticket          = 0;
        bool software_output = false;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_master != &file)
                return -EPERM;

            // The display belongs to the console while the master's VT is
            // parked; flips resume once it is entered again.
            if (_parked)
                return -EAGAIN;

            if (!_scanout_active)
                return -ENODEV;

            if (info.height < _scanout_height)
                return -EINVAL;

            if (_pending.active || _latching)
                return -EBUSY;

            _pending.active    = true;
            _pending.buffer    = buffer;
            _pending.owner     = owner;
            _pending.user_data = request.user_data;
            _pending.event     = want_event;
            _pending.ticket    = ++_next_ticket;
            ticket             = _pending.ticket;
            software_output    = !_vblank_interrupt;
        }

        if (!want_block) {
            // A software-presented output has no plane latch to wait for, and
            // no vblank interrupt will service the flip.  Complete it here so
            // an event-only flip still makes progress.
            if (software_output)
                vblank();

            return 0;
        }

        while (true) {
            u64 observed = 0;

            const long result = wait_vblank(observed);

            if (result < 0)
                return result;

            arch::interrupt_spinlock_guard guard(_lock);

            if (_master != &file)
                return -ENODEV;

            // A flip that already completed reports success even if the VT
            // was parked in the meantime.
            if (_completed_ticket >= ticket &&
                (!_flip_armed || _armed_ticket != ticket)) {
                sequence = _completed_sequence;

                return 0;
            }

            if (_parked)
                return -EAGAIN;
        }
    }

    long display::wait_vblank(u64& sequence) {
        {
            arch::interrupt_spinlock_guard guard(_lock);

            // A parked master has no scanout and no vblank handler: the
            // console owns the display until its VT is entered again.
            if (_parked)
                return -EAGAIN;
        }

        // The hardware may sleep here, so this runs outside the lock.
        if (!_hardware.wait_vblank(0))
            return -EIO;

        vblank();

        sequence = vblank_sequence();

        return 0;
    }

    void display::vblank_entry(void* context) {
        static_cast<display*>(context)->vblank_interrupt();
    }

    void display::vblank() {
        (void) retire_vblank();
        service();
        service_vt();
    }

    void display::vblank_interrupt() {
        bool wake = retire_vblank();

        {
            arch::interrupt_spinlock_guard guard(_lock);

            // A deferred VT switch retries once per vblank: this is the only
            // wake it can count on when a flip is in flight.
            if (_vt_retry) {
                _vt_retry = false;
                wake      = true;
            }
        }

        if (wake)
            _service_waiters.wake(vblank_service_event);
    }

    bool display::retire_vblank() {
        pending_flip retired{};

        {
            arch::interrupt_spinlock_guard guard(_lock);

            const u64 sequence = ++_vblank_sequence;

            // A hardware flip armed on the previous vblank has now latched:
            // service() delivers its completion.
            if (_flip_armed && sequence > _armed_sequence)
                _service_needed = true;

            if (!_pending.active || _latching)
                return _service_needed;

            _completed_ticket    = _pending.ticket;
            _completed_sequence  = sequence;
            _completed_owner     = _pending.owner;
            _completed_user_data = _pending.user_data;
            _completed_event     = _pending.event;
            _service_needed      = true;

            _latch_buffer = static_cast<mm::shptr<gfx_buffer>&&>(_pending.buffer);

            // Always run the latch path: even when the buffer object is the
            // one already scanned out, CPU writes or external contents may
            // have changed and software scanouts must copy them again.
            _latching = true;

            retired  = static_cast<pending_flip&&>(_pending);
            _pending = {};
        }

        return true;
    }

    core::task<void> display::service_loop() {
        // Resumed by the scheduler's drain_resumes() from yield(): task
        // context, but with interrupts gated by the caller.  Keep the
        // service bounded - one frame, no unbounded waits.
        while (true) {
            const u64 generation = _service_waiters.generation();

            service();
            service_vt();

            (void) co_await _service_waiters.wait(vblank_service_event, generation);
        }
    }

    void display::start_service() {
        // Single winner: only the master starts the service, and
        // take_master() admits one master at a time, so the check and the
        // assignment cannot race.
        if (_service_started)
            return;

        _service_task = service_loop();

        _service_task.resume();

        _service_started = true;
    }

    void display::service() {
        mm::shptr<gfx_buffer> target{};
        mm::shweak<gfx_file>  owner{};
        mm::shweak<gfx_file>  armed_owner{};

        u64  user_data   = 0;
        u64  sequence    = 0;
        u64  armed_user  = 0;
        u64  armed_seq   = 0;
        bool event       = false;
        bool armed_event = false;
        bool latch       = false;
        bool presented   = false;
        u32  height      = 0;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_parked || !_service_needed)
                return;

            _service_needed = false;

            if (_flip_armed && _vblank_sequence > _armed_sequence) {
                _flip_armed         = false;
                armed_owner         = static_cast<mm::shweak<gfx_file>&&>(_armed_owner);
                armed_user          = _armed_user_data;
                armed_seq           = _vblank_sequence;
                armed_event         = _armed_event;
                _completed_sequence = armed_seq;
            }

            target           = _latch_buffer;
            owner            = _completed_owner;
            _completed_owner = {};
            user_data        = _completed_user_data;
            sequence         = _completed_sequence;
            event            = _completed_event;
            latch            = _latching;
            height           = _scanout_height;
        }

        if (latch) {
            // Only this function clears _latching, and create/destroy/drop
            // refuse to touch the scanout while it is set, so _scanout stays
            // stable here without the lock.
            const mode_info mode = _hardware.display_mode();
            const rect      damage{0, 0, mode.width, height};

            // A hardware plane flip is preferred: it can scan the buffer
            // directly.  Otherwise fall back to a CPU copy into the scanout.
            if (target->external()) {
                (void) copy_external(*target, _scanout.target(), height);
                (void) _scanout.present(damage);
            }
            else {
                presented = _hardware.present_surface(target->memory());
                if (!presented) {
                    (void) _hardware.blit(_scanout.target(), target->memory(), damage,
                                          damage);
                    (void) _scanout.present(damage);
                }
            }
        }

        mm::shptr<gfx_buffer> previous{};
        scanout               released{};
        mm::shptr<gfx_buffer> detached{};
        console_owner*        console = nullptr;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            previous  = static_cast<mm::shptr<gfx_buffer>&&>(_current);
            _current  = static_cast<mm::shptr<gfx_buffer>&&>(_latch_buffer);
            _latching = false;

            if (_release_deferred) {
                _release_deferred = false;
                released          = static_cast<scanout&&>(_scanout);
                _scanout_active   = false;
                _scanout_height   = 0;
                detached          = static_cast<mm::shptr<gfx_buffer>&&>(_current);
                _console_active   = true;
                console           = _console;
            }
            else if (presented) {
                // The plane latches SURF at the next vblank.  Record the
                // armed flip under the same lock that ends the latch, so a
                // VT switch cannot slip into the window and drop its
                // completion event.
                _flip_armed      = true;
                _armed_sequence  = sequence;
                _armed_ticket    = _completed_ticket;
                _armed_owner     = owner;
                _armed_user_data = user_data;
                _armed_event     = event;
            }
        }

        if (console != nullptr)
            console->resume_graphics();

        if (armed_event) {
            mm::shptr<gfx_file> file = armed_owner.lock();
            if (file)
                file->push_event(GFX_EVENT_FLIP_COMPLETE, armed_seq, armed_user);
        }

        if (!presented && event) {
            // The weak owner keeps the file alive across the event push;
            // a file that died during the latch simply gets no event.
            mm::shptr<gfx_file> file = owner.lock();
            if (file)
                file->push_event(GFX_EVENT_FLIP_COMPLETE, sequence, user_data);
        }
    }

    // --- gfx_file --------------------------------------------------------

    gfx_buffer::gfx_buffer(device& owner, surface&& memory, u32 usage)
        : _owner(owner), _memory(static_cast<surface&&>(memory)), _info(_memory.info()),
          _usage(usage) {
        _region = _owner.surface_region(_memory.handle());
        if (_region != nullptr)
            (void) _region->addref();
    }

    gfx_buffer::gfx_buffer(device& owner, const mm::shptr<fs::file>& backing,
                           mm::phys_region* region, const surface_info& info, u64 offset,
                           u32 usage)
        : _owner(owner), _backing(backing), _info(info), _offset(offset), _usage(usage),
          _region(region), _external(true) {
#ifndef ASTIA_HOST_TEST
        // Device host-visible memory has no kernel direct map.  Map the
        // contiguous run once so the software fallback can read it.
        if (_external && _region != nullptr && _region->pages() != 0) {
            auto mapped = hw::mmio_mapping::map(
                _region->base(),
                _region->pages() * static_cast<usz>(mm::phys_region::frame_size));
            if (mapped)
                _external_mapping = static_cast<hw::mmio_mapping&&>(mapped.value);
        }
#endif
    }

    gfx_buffer::~gfx_buffer() {
        if (_region != nullptr)
            _region->release();
    }

    bool gfx_buffer::readable() const {
        if (_region == nullptr || _region->pages() == 0)
            return false;

#ifndef ASTIA_HOST_TEST
        if (_external)
            return _external_mapping.valid();
#endif

        mm::phys_window window;

        return _region->map_page(window, 0);
    }

    bool gfx_buffer::read_bytes(u64 offset, void* destination, usz bytes) const {
        if (destination == nullptr || bytes == 0)
            return true;

        if (_region == nullptr)
            return false;

        const u64 total = static_cast<u64>(_region->pages()) *
                          static_cast<u64>(mm::phys_region::frame_size);

        if (offset > total || bytes > total - offset)
            return false;

        auto* out = static_cast<u8*>(destination);

#ifndef ASTIA_HOST_TEST
        if (_external_mapping.valid()) {
            const auto* source =
                static_cast<const volatile u8*>(_external_mapping.base());

            for (usz index = 0; index < bytes; ++index) {
                out[index] = source[offset + index];
            }

            return true;
        }
#endif

        mm::phys_window window;

        while (bytes != 0) {
            const usz page   = static_cast<usz>(offset / mm::phys_region::frame_size);
            const usz within = static_cast<usz>(offset % mm::phys_region::frame_size);
            const usz chunk  = bytes < mm::phys_region::frame_size - within
                                   ? bytes
                                   : mm::phys_region::frame_size - within;

            if (!_region->map_page(window, page))
                return false;

            const auto* source = static_cast<const u8*>(window.address());

            for (usz index = 0; index < chunk; ++index) {
                out[index] = source[within + index];
            }

            offset += chunk;
            out += chunk;
            bytes -= chunk;
        }

        return true;
    }

    bool display::copy_external(const gfx_buffer& source, surface& destination,
                                u32 rows) {
        const surface_info& from = source.info();
        const surface_info& to   = destination.info();

        if (to.pixels == nullptr || source.region() == nullptr || rows == 0 ||
            rows > from.height || rows > to.height || from.width != to.width ||
            from.pitch != to.pitch || from.format != to.format)
            return false;

        const usz row_bytes = static_cast<usz>(from.width) * 4;

        auto* out = const_cast<u8*>(static_cast<const volatile u8*>(to.pixels));

        for (u32 row = 0; row < rows; ++row) {
            const u64 offset =
                source.offset() + static_cast<u64>(row) * static_cast<u64>(from.pitch);

            if (!source.read_bytes(offset, out + static_cast<usz>(row) * to.pitch,
                                   row_bytes))
                return false;
        }

        return true;
    }

    mm::phys_region* gfx_file::memory_region() {
        // Only the display master may expose its scanout to userspace.
        if (!_display.master_is(*this))
            return nullptr;

        return _display.scanout_region();
    }

    long gfx_file::size() const {
        // 0, not fs::file's -ESPIPE default: this file is sized by its
        // scanout, so a shared mapping takes the file-backed path.  A
        // non-master owns no scanout and gets nothing to map.
        if (!_display.master_is(*this))
            return 0;

        mm::phys_region* region = _display.scanout_region();
        if (region == nullptr)
            return 0;

        // scanout_region() returns a referenced region; keep it until the
        // size has been read.
        const long result = static_cast<long>(region->pages() * mm::page_size);

        region->release_ref();

        return result;
    }

    core::task<i64> gfx_file::sync_mapping(mm::phys_region* mapping, u64 offset,
                                           u64 length, u32, core::cltoken) {
        if (mapping == nullptr)
            co_return -EINVAL;

        // Userspace wrote through its own mapping: write those lines back so
        // a non-coherent display engine reads the pixels, not stale DRAM.
        clean_mapping(mapping, offset, length);

        (void) _display.hardware().flush();

        co_return 0;
    }

    gfx_buffer_file::gfx_buffer_file(mm::shptr<gfx_buffer> buffer)
        : _buffer(static_cast<mm::shptr<gfx_buffer>&&>(buffer)) {
        _registered = register_exported(*this, _buffer);
    }

    gfx_buffer_file::~gfx_buffer_file() {
        if (_registered)
            unregister_exported(*this);
    }

    mm::phys_region* gfx_buffer_file::memory_region() {
        mm::phys_region* region = _buffer->region();

        if (region == nullptr || !region->retain_ref())
            return nullptr;

        return region;
    }

    core::task<i64> gfx_buffer_file::sync_mapping(mm::phys_region* mapping, u64 offset,
                                                  u64 length, u32, core::cltoken) {
        clean_mapping(mapping, offset, length);

        (void) _buffer->owner().flush();

        co_return 0;
    }

    long gfx_buffer_file::size() const {
        return static_cast<long>(_buffer->info().size);
    }

    fs::file_mode gfx_buffer_file::mode() const {
        return fs::file_mode(fs::file_type::character, fs::file_permissions{0600});
    }

    gfx_file::~gfx_file() {
        // Once vblank completion can run from the display interrupt, a latch
        // may be in flight here and drop_master() returns -EBUSY.  The
        // release is then deferred to the latch completion instead of being
        // ignored, so the display's master pointer never outlives this object.
        if (_display.drop_master(*this) == -EBUSY)
            _display.abandon_master(*this);

        release_buffers();
    }

    fs::file_mode gfx_file::mode() const {
        return fs::file_mode(fs::file_type::character,
                             fs::default_character_device_permissions);
    }

    core::task<i64> gfx_file::readv(span<const fs::buffer> buffers, u64,
                                    core::cltoken token, bool nonblock) {
        for (usz index = 0; index < buffers.size(); ++index) {
            if (buffers[index].length != 0 && buffers[index].length < sizeof(gfx_event))
                co_return -EINVAL;
        }

        while (true) {
            const u64 generation = _event_waiters.generation();
            const u64 sequence   = _display.vblank_sequence();

            {
                arch::interrupt_spinlock_guard guard(_lock);

                if (_event_count != 0 || _event_dropped != 0) {
                    usz total = 0;

                    for (usz index = 0; index < buffers.size(); ++index) {
                        auto* out = static_cast<u8*>(buffers[index].data);

                        usz room = buffers[index].length;

                        while (room >= sizeof(gfx_event)) {
                            gfx_event event{};

                            if (_event_dropped != 0) {
                                event.type      = GFX_EVENT_OVERFLOW;
                                event.sequence  = sequence;
                                event.user_data = _event_dropped;
                                _event_dropped  = 0;
                            }
                            else if (_event_count != 0) {
                                event       = _events[_event_head];
                                _event_head = (_event_head + 1) % gfx_event_capacity;

                                --_event_count;
                            }
                            else {
                                break;
                            }

                            __builtin_memcpy(out, &event, sizeof event);

                            out += sizeof event;
                            room -= sizeof event;
                            total += sizeof event;
                        }
                    }

                    co_return static_cast<i64>(total);
                }

                if (_master_lost)
                    co_return 0;
            }

            if (nonblock)
                co_return error_t::eagain;

            if (token.canceled())
                co_return error_t::ecanceled;

            const auto woke = co_await _event_waiters.wait(poll_in, generation, token);
            if (!woke)
                co_return error_t::ecanceled;
        }
    }

    u32 gfx_file::poll(u32 events, u32) {
        arch::interrupt_spinlock_guard guard(_lock);

        u32 ready = 0;

        if (_event_count != 0 || _event_dropped != 0)
            ready |= poll_in;

        if (_master_lost)
            ready |= poll_err;

        return ready & events;
    }

    void gfx_file::push_event(u32 type, u64 sequence, u64 user_data) {
        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_event_count == gfx_event_capacity) {
                _event_head = (_event_head + 1) % gfx_event_capacity;

                --_event_count;
                ++_event_dropped;
            }

            const u32 tail = (_event_head + _event_count) % gfx_event_capacity;

            _events[tail] = gfx_event{type, 0, sequence, user_data};

            ++_event_count;
        }

        _event_waiters.wake(poll_in);
        fs::notify_ready(this);
    }

    void gfx_file::master_lost() {
        {
            arch::interrupt_spinlock_guard guard(_lock);

            _master_lost = true;
        }

        push_event(GFX_EVENT_MASTER_LOST, _display.vblank_sequence(), 0);
    }

    mm::shptr<gfx_buffer> gfx_file::buffer_for(u32 handle) {
        arch::interrupt_spinlock_guard guard(_lock);

        for (buffer_entry& entry : _buffers) {
            if (entry.handle == handle && entry.buffer)
                return entry.buffer;
        }

        return {};
    }

    u32 gfx_file::allocate_handle_locked() {
        const u32 handle = _next_handle++;

        if (_next_handle == 0)
            _next_handle = 1;

        return handle;
    }

    void gfx_file::release_buffers() {
        buffer_entry released[gfx_max_buffers]{};

        {
            arch::interrupt_spinlock_guard guard(_lock);

            for (u32 index = 0; index < gfx_max_buffers; ++index) {
                released[index] = static_cast<buffer_entry&&>(_buffers[index]);
            }
        }
    }

    long gfx_file::ioctl_info(void* argp, usz size) {
        auto* info = argument<gfx_info>(argp, size);
        if (info == nullptr)
            return -EINVAL;

        const mode_info mode = _display.hardware().display_mode();

        gfx_info result{};

        result.abi_version      = GFX_ABI_VERSION;
        result.display_count    = mode.width != 0 && mode.height != 0 ? 1 : 0;
        result.width            = mode.width;
        result.height           = mode.height;
        result.pitch            = mode.pitch;
        result.format           = abi_format(mode.format);
        result.max_buffers      = gfx_max_buffers;
        result.max_buffer_bytes = gfx_max_buffer_bytes;
        result.vblank_sequence  = _display.vblank_sequence();

        *info = result;

        return 0;
    }

    long gfx_file::ioctl_alloc(void* argp, usz size) {
        auto* request = argument<gfx_alloc>(argp, size);

        if (request == nullptr || request->desc.width == 0 || request->desc.height == 0)
            return -EINVAL;

        if (request->desc.reserved != 0 ||
            (request->desc.pitch != 0 && static_cast<u64>(request->desc.pitch) <
                                             static_cast<u64>(request->desc.width) * 4))
            return -EINVAL;

        if ((request->desc.usage & ~(GFX_USAGE_CPU_WRITE | GFX_USAGE_SCANOUT)) != 0)
            return -EINVAL;

        const auto format = native_format(request->desc.format);
        if (!format)
            return -EINVAL;

        surface_desc desc{};

        desc.width  = request->desc.width;
        desc.height = request->desc.height;
        desc.pitch  = request->desc.pitch;
        desc.format = format.value;

        if ((request->desc.usage & GFX_USAGE_CPU_WRITE) != 0)
            desc.usage = desc.usage | surface_usage::cpu_write;

        if ((request->desc.usage & GFX_USAGE_SCANOUT) != 0)
            desc.usage = desc.usage | surface_usage::scanout;

        auto memory = _display.hardware().alloc_surface(desc);
        if (!memory)
            return static_cast<long>(error_errno(memory.error));

        if (memory.value.info().size > gfx_max_buffer_bytes)
            return -E2BIG;

        auto buffer = mm::share<gfx_buffer>(_display.hardware(),
                                            static_cast<surface&&>(memory.value),
                                            request->desc.usage);
        if (!buffer)
            return -ENOMEM;

        u32 handle = 0;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            for (buffer_entry& entry : _buffers) {
                if (!entry.buffer) {
                    entry.handle = allocate_handle_locked();
                    entry.buffer = buffer;
                    handle       = entry.handle;

                    break;
                }
            }
        }

        if (handle == 0)
            return -ENOSPC;

        const surface_info& info = buffer->info();

        request->info        = {};
        request->info.handle = handle;
        request->info.width  = info.width;
        request->info.height = info.height;
        request->info.pitch  = info.pitch;
        request->info.format = abi_format(info.format);
        request->info.size   = info.size;

        return 0;
    }

    long gfx_file::ioctl_free(void* argp, usz size) {
        auto* request = argument<gfx_handle>(argp, size);

        if (request == nullptr || request->reserved != 0)
            return -EINVAL;

        buffer_entry released{};

        {
            arch::interrupt_spinlock_guard guard(_lock);

            for (buffer_entry& entry : _buffers) {
                if (entry.handle != request->handle || !entry.buffer)
                    continue;

                released = static_cast<buffer_entry&&>(entry);
                entry    = {};

                return 0;
            }
        }

        return -EINVAL;
    }

    long gfx_file::export_buffer(u32 handle, mm::shptr<fs::file>& file) {
        auto buffer = buffer_for(handle);
        if (!buffer)
            return -EINVAL;

        if (buffer->region() == nullptr)
            return -EOPNOTSUPP;

        file = mm::share<gfx_buffer_file>(buffer);
        if (!file)
            return -ENOMEM;

        // The descriptor would be mappable but unimportable.
        if (!static_cast<gfx_buffer_file*>(file.get())->registered())
            return -ENFILE;

        return 0;
    }

    long gfx_file::ioctl_export(void* argp, usz size) {
        auto* request = argument<gfx_fd_export>(argp, size);

        if (request == nullptr || request->buffer.reserved != 0 || request->reserved != 0)
            return -EINVAL;

        mm::shptr<fs::file> file{};

        const long result = export_buffer(request->buffer.handle, file);

        if (result < 0)
            return result;

        if (registered_descriptor_ops.install == nullptr)
            return -ENOSYS;

        const i32 fd = registered_descriptor_ops.install(
            registered_descriptor_ops.context, file,
            static_cast<u32>(fs::open_file_status_flags::readwrite));
        if (fd < 0)
            return fd;

        request->fd = fd;

        return 0;
    }

    long gfx_file::ioctl_import(void* argp, usz size) {
        auto* request = argument<gfx_fd_import>(argp, size);

        if (request == nullptr || request->reserved != 0)
            return -EINVAL;

        if (registered_descriptor_ops.resolve == nullptr)
            return -ENOSYS;

        mm::shptr<fs::file> source = registered_descriptor_ops.resolve(
            registered_descriptor_ops.context, request->fd);
        if (!source)
            return -EBADF;

        mm::shptr<gfx_buffer> buffer = lookup_exported(*source);
        if (!buffer)
            return -EINVAL;

        u32 handle = 0;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            for (buffer_entry& entry : _buffers) {
                if (entry.buffer)
                    continue;

                entry.handle = allocate_handle_locked();
                entry.buffer = buffer;
                handle       = entry.handle;

                break;
            }
        }

        if (handle == 0)
            return -ENOSPC;

        const surface_info& info = buffer->info();

        request->info        = {};
        request->info.handle = handle;
        request->info.width  = info.width;
        request->info.height = info.height;
        request->info.pitch  = info.pitch;
        request->info.format = abi_format(info.format);
        request->info.size   = info.size;

        return 0;
    }

    long gfx_file::ioctl_import_dmabuf(void* argp, usz size) {
        auto* request = argument<gfx_dmabuf_import>(argp, size);

        if (request == nullptr || request->fd < 0 || request->width == 0 ||
            request->height == 0 || request->flags != 0 || request->reserved != 0)
            return -EINVAL;

        const u64 row_bytes = static_cast<u64>(request->width) * 4u;

        if (static_cast<u64>(request->stride) < row_bytes || row_bytes == 0 ||
            request->format != GFX_FORMAT_XRGB8888)
            return -EINVAL;

        const u64 extent = static_cast<u64>(request->stride) * request->height;

        if (request->offset > gfx_max_buffer_bytes ||
            extent > gfx_max_buffer_bytes - request->offset)
            return -E2BIG;

        const u64 bytes = static_cast<u64>(request->offset) + extent;
        if (bytes == 0)
            return -EINVAL;

        auto source = resolve_descriptor(request->fd);
        if (!source)
            return -EBADF;

        auto mappable = source->as_mappable();
        if (!mappable)
            return -EINVAL;

        u64 region_offset = 0;

        mm::phys_region* region = mappable->mapping_at(0, region_offset);
        if (region == nullptr)
            return -EINVAL;

        const u64 region_bytes = static_cast<u64>(region->pages()) *
                                 static_cast<u64>(mm::phys_region::frame_size);

        if (region_offset > region_bytes || bytes > region_bytes - region_offset) {
            region->release();

            return -EINVAL;
        }

        auto format = native_format(request->format);
        if (!format) {
            region->release();

            return -EINVAL;
        }

        surface_info info{};

        info.width  = request->width;
        info.height = request->height;
        info.pitch  = request->stride;
        info.format = format.value;
        info.size   = bytes;

        auto buffer = mm::share<gfx_buffer>(_display.hardware(), source, region, info,
                                            region_offset + request->offset, 0);
        if (!buffer) {
            region->release();

            return -ENOMEM;
        }

        if (!buffer->readable()) {
            buffer = {};

            return -EOPNOTSUPP;
        }

        u32 handle = 0;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            for (buffer_entry& entry : _buffers) {
                if (entry.buffer)
                    continue;

                entry.handle = allocate_handle_locked();
                entry.buffer = buffer;
                handle       = entry.handle;

                break;
            }
        }

        if (handle == 0)
            return -ENOSPC;

        request->info        = {};
        request->info.handle = handle;
        request->info.width  = info.width;
        request->info.height = info.height;
        request->info.pitch  = info.pitch;
        request->info.format = abi_format(info.format);
        request->info.size   = info.size;

        return 0;
    }

    long gfx_file::ioctl_create_scanout(void* argp, usz size) {
        auto* request = argument<gfx_scanout_desc>(argp, size);

        if (request == nullptr || request->buffer.reserved != 0 || request->reserved != 0)
            return -EINVAL;

        auto buffer = buffer_for(request->buffer.handle);
        if (!buffer)
            return -EINVAL;

        if ((buffer->usage() & GFX_USAGE_SCANOUT) == 0)
            return -EINVAL;

        const surface_info& info = buffer->info();

        if (request->width != info.width || request->visible_height == 0 ||
            request->visible_height > info.height || request->pitch != info.pitch ||
            request->format != abi_format(info.format))
            return -EINVAL;

        return _display.create_scanout(*this, buffer, *request);
    }

    long gfx_file::ioctl_destroy_scanout() {
        return _display.destroy_scanout(*this);
    }

    long gfx_file::ioctl_page_flip(void* argp, usz size) {
        auto* request = argument<gfx_flip>(argp, size);

        if (request == nullptr || request->buffer.reserved != 0 || request->reserved != 0)
            return -EINVAL;

        if ((request->flags & ~(GFX_FLIP_EVENT | GFX_FLIP_BLOCK)) != 0)
            return -EINVAL;

        auto buffer = buffer_for(request->buffer.handle);
        if (!buffer)
            return -EINVAL;

        mm::shweak<gfx_file> owner{};
        mm::shptr<fs::file>  self = self_reference();

        // Event delivery needs the file's self reference; open_file binds
        // it.  Without it the flip still completes but no event is queued.
        if (self)
            owner = mm::shptr<gfx_file>(self).weak();

        u64 sequence = 0;

        const long result = _display.flip(*this, owner, buffer, *request, sequence);

        if (result < 0)
            return result;

        request->sequence = sequence;

        return 0;
    }

    long gfx_file::ioctl_wait_vblank(void* argp, usz size) {
        auto* request = argument<gfx_vblank>(argp, size);

        if (request == nullptr || request->reserved != 0 || request->sequence != 0)
            return -EINVAL;

        if (!_display.master_is(*this))
            return -EPERM;

        u64 sequence = 0;

        const long result = _display.wait_vblank(sequence);

        if (result < 0)
            return result;

        request->sequence = sequence;

        return 0;
    }

    long gfx_file::ioctl_take_master() {
        const long result = _display.take_master(*this);
        if (result == 0) {
            arch::interrupt_spinlock_guard guard(_lock);

            _master_lost = false;
        }

        return result;
    }

    long gfx_file::ioctl_drop_master() {
        return _display.drop_master(*this);
    }

    core::task<i64> gfx_file::ioctl(u64 request, void* argp, usz size, core::cltoken) {
        switch (request) {
        case GFX_IOCTL_GET_INFO:
            co_return ioctl_info(argp, size);
        case GFX_IOCTL_ALLOC_BUFFER:
            co_return ioctl_alloc(argp, size);
        case GFX_IOCTL_FREE_BUFFER:
            co_return ioctl_free(argp, size);
        case GFX_IOCTL_CREATE_SCANOUT:
            co_return ioctl_create_scanout(argp, size);
        case GFX_IOCTL_DESTROY_SCANOUT:
            if (argp != nullptr || size != 0)
                co_return -EINVAL;

            co_return ioctl_destroy_scanout();
        case GFX_IOCTL_PAGE_FLIP:
            co_return ioctl_page_flip(argp, size);
        case GFX_IOCTL_WAIT_VBLANK:
            co_return ioctl_wait_vblank(argp, size);
        case GFX_IOCTL_TAKE_MASTER:
            if (argp != nullptr || size != 0)
                co_return -EINVAL;

            co_return ioctl_take_master();
        case GFX_IOCTL_DROP_MASTER:
            if (argp != nullptr || size != 0)
                co_return -EINVAL;

            co_return ioctl_drop_master();
        case GFX_IOCTL_EXPORT_BUFFER:
            co_return ioctl_export(argp, size);
        case GFX_IOCTL_IMPORT_BUFFER:
            co_return ioctl_import(argp, size);
        case GFX_IOCTL_IMPORT_DMABUF:
            co_return ioctl_import_dmabuf(argp, size);
        default:
            co_return -ENOTTY;
        }
    }

    core::task<void> gfx_register_node(init::context&) {
        device* hardware = primary();
        if (hardware == nullptr)
            co_return error_t::enone;

        static display  display_instance(*hardware);
        static gfx_file file_instance(display_instance);

        display_instance.attach_console(registered_console());

        display_registration = &display_instance;

        co_return register_gfx_node(file_instance, "gfx") == 0 ? error_t::enone
                                                               : error_t::eio;
    }

    long register_gfx_node(gfx_file& file, const char* name,
                           fs::device_node_handle* handle) {
        fs::device_node_descriptor descriptor{};

        descriptor.name        = name;
        descriptor.node        = mm::shptr<fs::file>::borrowed(&file);
        descriptor.type        = fs::file_type::character;
        descriptor.permissions = fs::file_permissions{0600};
        descriptor.capabilities =
            static_cast<u32>(fs::device_node_capability::readable) |
            static_cast<u32>(fs::device_node_capability::pollable) |
            static_cast<u32>(fs::device_node_capability::ioctlable) |
            static_cast<u32>(fs::device_node_capability::mappable);

        fs::device_node_handle registered{};

        if (fs::register_device_node(descriptor, registered) < 0)
            return -EIO;

        if (handle != nullptr)
            *handle = registered;

        return 0;
    }

    namespace detail {
        __attribute__((weak)) void clean_display_cache(void* address, usz bytes) {
            (void) address;
            (void) bytes;
        }
    } // namespace detail
} // namespace astia::gfx

ASTIA_INIT_STEP(devices, gfx_node, astia::gfx::gfx_register_node, "fs", "framebuffer")
