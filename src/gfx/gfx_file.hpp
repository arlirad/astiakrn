#pragma once

#include <astia/api/gfx.h>
#include <astia/core/spinlock.hpp>
#include <astia/core/wait_queue.hpp>
#include <astia/fs.hpp>
#include <astia/gfx/descriptor.hpp>
#include <astia/gfx/device.hpp>
#include <astia/mm/shptr.hpp>
#ifndef ASTIA_HOST_TEST
#include <astia/hw/mmio.hpp>
#endif

// /dev/gfx: the userspace display ABI.  The display is one hardware resource,
// so ownership (master, scanout, vblank sequence) lives in `display`, while
// per-open bookkeeping (buffer handles, events) lives in `gfx_file`.
// Everything below the ABI stays kernel-side: userspace only ever sees
// handles, descriptors and sequence numbers, never physical addresses.

namespace astia::gfx {
    inline constexpr u32 gfx_max_buffers      = 64;
    inline constexpr u32 gfx_max_exported     = 64;
    inline constexpr u32 gfx_event_capacity   = 64;
    inline constexpr u64 gfx_max_buffer_bytes = 64ull * 1024 * 1024;

    class gfx_file;

    /// Driver memory plus the metadata userspace is allowed to see.  Shared
    /// with mm::shptr: a buffer stays alive while a handle, a scanout or a
    /// pending flip references it.
    class gfx_buffer final {
        public:
        gfx_buffer(device& owner, surface&& memory, u32 usage);
        gfx_buffer(device& owner, const mm::shptr<fs::file>& backing,
                   mm::phys_region* region, const surface_info& info, u64 offset,
                   u32 usage);
        ~gfx_buffer();

        device& owner() {
            return _owner;
        }

        surface& memory() {
            return _memory;
        }

        const surface_info& info() const {
            return _info;
        }

        u32 usage() const {
            return _usage;
        }

        bool external() const {
            return _external;
        }

        u64 offset() const {
            return _offset;
        }

        /// True when the kernel can read the backing bytes (directly or via
        /// an MMIO alias) for the software composition fallback.
        bool readable() const;

        /// Copy `bytes` from the backing region at `offset` into `destination`.
        bool read_bytes(u64 offset, void* destination, usz bytes) const;

        /// Backing frames while the buffer lives, or nullptr when the
        /// device's memory is not frame-backed.
        mm::phys_region* region() const {
            return _region;
        }

        private:
        device&             _owner;
        surface             _memory;
        mm::shptr<fs::file> _backing;
        surface_info        _info{};
        u64                 _offset = 0;
        u32                 _usage  = 0;
        mm::phys_region*    _region = nullptr;
#ifndef ASTIA_HOST_TEST
        hw::mmio_mapping _external_mapping{};
#endif
        bool _external = false;
    };

    /// Anonymous file sharing one display buffer.  EXPORT_BUFFER installs it
    /// as a descriptor: mmap() maps the buffer's frames and the descriptor may
    /// be passed to another process.
    class gfx_buffer_file final : public fs::file, public fs::mappable {
        public:
        explicit gfx_buffer_file(mm::shptr<gfx_buffer> buffer);

        ~gfx_buffer_file() override;

        gfx_buffer_file(const gfx_buffer_file&)            = delete;
        gfx_buffer_file& operator=(const gfx_buffer_file&) = delete;

        optional<fs::mappable&> as_mappable() override {
            return *this;
        }

        mm::phys_region* memory_region() override;
        core::task<i64>  sync_mapping(mm::phys_region* mapping, u64 offset, u64 length,
                                      u32 flags, core::cltoken token) override;
        long             size() const override;
        fs::file_mode    mode() const override;

        mm::shptr<gfx_buffer> buffer() const {
            return _buffer;
        }

        /// False when the identity table was full: the descriptor is still
        /// mappable but could never be imported, so export refuses it.
        bool registered() const {
            return _registered;
        }

        private:
        mm::shptr<gfx_buffer> _buffer;
        bool                  _registered = false;
    };

    /// One display shared by every open of the device node.
    class display final {
        public:
        explicit display(device& hardware) : _hardware(hardware) {}

        display(const display&)            = delete;
        display& operator=(const display&) = delete;

        device& hardware() {
            return _hardware;
        }

        void attach_console(console_owner* console) {
            _console = console;
        }

        long take_master(gfx_file& file);
        long drop_master(gfx_file& file);

        /// Detach a dying master without touching it.  Used when
        /// drop_master() cannot run because a latch is in flight: the
        /// scanout teardown and console resume happen when the latch
        /// completes, so _master never outlives the gfx_file.  When the
        /// latch already finished, the release happens here instead.
        void abandon_master(gfx_file& file);
        bool master_is(const gfx_file& file) const;

        u64 vblank_sequence() const;

        long create_scanout(gfx_file& file, const mm::shptr<gfx_buffer>& buffer,
                            const gfx_scanout_desc& desc);
        long destroy_scanout(gfx_file& file);
        long flip(gfx_file& file, const mm::shweak<gfx_file>& owner,
                  const mm::shptr<gfx_buffer>& buffer, const gfx_flip& request,
                  u64& sequence);
        long wait_vblank(u64& sequence);

        /// Virtual-terminal switch hook.  Leaving the VT that the master
        /// owns the display on parks the master's scanout: the hardware
        /// surface is released and the console takes the display back,
        /// while the master keeps its buffer and event stream.  Entering
        /// that VT again unparks it.  Returns false when the switch must be
        /// deferred (a latch is in flight or the console cannot hand the
        /// display back).
        bool vt_switch(u32 previous, u32 next);

#ifdef ASTIA_HOST_TEST
        /// Test seam: drive a queued request with an explicit master
        /// generation, including a stale one.
        bool vt_switch_for_test(u32 previous, u32 next, u32 generation) {
            return vt_switch_now(previous, next, generation);
        }

        u32 master_generation_for_test() const {
            return _master_generation;
        }

        bool vt_timer_armed_for_test() const {
            return _vt_timer_armed;
        }
#endif

        /// Frames of the buffer currently scanned out, for mmap.  Borrowed;
        /// valid while the master keeps its scanout.
        mm::phys_region* scanout_region() const;

        /// Complete one vertical blank: advance the counter and finish a
        /// pending flip.  A vblank source (today the WAIT_VBLANK path, later
        /// the display interrupt) calls this from task context.
        void vblank();

        /// IRQ-safe half of vblank(): only advances the counter and retires
        /// a pending flip into the latch.  No blit, console callback or
        /// event delivery runs here, so a display interrupt may call it.
        /// It wakes the service coroutine for the task-context half.
        void vblank_interrupt();

        /// Task-context half: finish a latch retired by vblank_interrupt(),
        /// deliver the completion event and perform a deferred release.
        void service();

        private:
        /// IRQ-safe state update shared by vblank() and vblank_interrupt().
        /// Returns true when a flip was retired and needs servicing.
        bool retire_vblank();

        /// Serialized body of vt_switch().  Takes _vt_busy for its duration.
        /// `generation` identifies the master the request was queued for;
        /// ~u32{0} means the caller is synchronous.
        bool vt_switch_now(u32 previous, u32 next, u32 generation);

        /// Run a VT request queued from interrupt context.  Called by the
        /// service coroutine, which is task context.
        void service_vt();

        /// Timer callback for retrying a deferred switch on devices with no
        /// vblank interrupt.
        static void vt_retry_entry(void* context);

        /// Drop an armed retry timer.  The callback is disarmed outside
        /// _lock because the timer core has its own lock.
        void cancel_vt_timer();

        /// Release the scanout for a VT switch and keep the master's buffer.
        bool park(u32 vt);

        /// Recreate the scanout when the master's VT is entered again.
        bool unpark();

        /// Copy rows from an external (dmabuf-imported) buffer into a
        /// software scanout surface.
        bool copy_external(const gfx_buffer& source, surface& destination, u32 rows);

        /// Validate `desc` against the hardware mode, create the scanout and
        /// present `buffer` into it.  The caller owns the locking around it.
        long create_scanout_hardware(const mm::shptr<gfx_buffer>& buffer,
                                     const gfx_scanout_desc& desc, scanout& created);

        /// Coroutine that runs service() whenever the interrupt half wakes
        /// it.  Owned by the display; started when master ownership begins.
        core::task<void> service_loop();

        void start_service();

        /// Interrupt-context trampoline for the device's vblank handler.
        static void vblank_entry(void* context);

        public:
        private:
        struct pending_flip {
            bool                  active = false;
            mm::shptr<gfx_buffer> buffer{};
            mm::shweak<gfx_file>  owner{};
            u64                   user_data = 0;
            u64                   ticket    = 0;
            u64                   sequence  = 0;
            bool                  event     = false;
        };

        bool master_locked() const {
            return _master != nullptr;
        }

        device& _hardware;

        console_owner* _console = nullptr;
        gfx_file*      _master  = nullptr;

        scanout               _scanout{};
        bool                  _scanout_active = false;
        u32                   _scanout_height = 0;
        mm::shptr<gfx_buffer> _current{};

        // A VT switch releases the scanout but keeps master ownership: the
        // buffer waits here until its VT is entered again.
        mm::shptr<gfx_buffer> _parked_buffer{};
        u32                   _parked_vt     = ~u32{0};
        u32                   _parked_height = 0;
        bool                  _parked        = false;

        // The console currently owns the visible display.  It is false while
        // the master holds it, and true while parked or after an unpark that
        // had nothing to restore.
        bool _console_active = true;

        // The hardware has a vblank interrupt source registered for this
        // display.  Devices without one still complete blocking flips
        // through wait_vblank(), but asynchronous events cannot be woken.
        bool _vblank_interrupt = false;

        // VT the master's display belongs to.  Learned from the first switch
        // request after the master takes ownership; returning to it unparks.
        u32 _master_vt = ~u32{0};

        // One VT switch runs at a time.  A request from interrupt context is
        // queued for the service coroutine instead of running the console
        // handoff there.
        bool _vt_busy               = false;
        bool _vt_pending            = false;
        bool _vt_retry              = false;
        u32  _vt_pending_previous   = 0;
        u32  _vt_pending_next       = 0;
        u32  _vt_pending_generation = 0;

        // Master changes invalidate a request that was already dequeued.
        u32 _master_generation = 0;

        // Devices without a vblank interrupt retry a blocked switch from a
        // one-shot timer instead.
        bool _vt_timer_armed    = false;
        u8   _vt_timer_attempts = 0;

        mm::shptr<gfx_buffer> _latch_buffer{};
        bool                  _latching         = false;
        bool                  _release_deferred = false;

        u64 _vblank_sequence    = 0;
        u64 _next_ticket        = 0;
        u64 _completed_ticket   = 0;
        u64 _completed_sequence = 0;

        pending_flip _pending{};

        // A hardware flip is armed on one vblank and completes on the next:
        // the plane latches SURF at the following vblank, so the event must
        // wait for it.
        bool                 _flip_armed     = false;
        u64                  _armed_sequence = 0;
        u64                  _armed_ticket   = 0;
        mm::shweak<gfx_file> _armed_owner{};
        u64                  _armed_user_data = 0;
        bool                 _armed_event     = false;

        // Retired by vblank_interrupt() and consumed by service().
        mm::shweak<gfx_file> _completed_owner{};
        u64                  _completed_user_data = 0;
        bool                 _completed_event     = false;
        bool                 _service_needed      = false;

        // Declared before _service_task so the task frame is destroyed
        // first (it unlinks from this queue on destruction).
        core::wait_queue _service_waiters;
        core::task<void> _service_task{};
        bool             _service_started = false;

        mutable core::spinlock _lock;
    };

    /// Per-open context of /dev/gfx.
    class gfx_file final : public fs::file,
                           public fs::readable,
                           public fs::pollable,
                           public fs::ioctlable,
                           public fs::mappable {
        public:
        explicit gfx_file(display& owner) : _display(owner) {}

        ~gfx_file() override;

        gfx_file(const gfx_file&)            = delete;
        gfx_file& operator=(const gfx_file&) = delete;

        optional<fs::readable&> as_readable() override {
            return *this;
        }

        optional<fs::pollable&> as_pollable() override {
            return *this;
        }

        optional<fs::ioctlable&> as_ioctlable() override {
            return *this;
        }

        optional<fs::mappable&> as_mappable() override {
            return *this;
        }

        /// The scanout buffer becomes mappable once the master created a
        /// scanout; mmap(/dev/gfx) then shares its frames.
        mm::phys_region* memory_region() override;
        core::task<i64>  sync_mapping(mm::phys_region* mapping, u64 offset, u64 length,
                                      u32 flags, core::cltoken token) override;

        /// Size of the current scanout buffer, so a shared mapping is treated
        /// as a file-backed range instead of an unsized device.
        long size() const override;

        core::task<i64> readv(span<const fs::buffer> buffers, u64 offset,
                              core::cltoken token, bool nonblock) override;
        u32             poll(u32 events, u32 flags) override;
        core::task<i64> ioctl(u64 request, void* argp, usz size,
                              core::cltoken token) override;

        fs::file_mode mode() const override;

        /// Queue one event for read().  Called by the display when a flip
        /// completes or master ownership ends.
        void push_event(u32 type, u64 sequence, u64 user_data);

        /// Master ownership ended while this file is still open.
        void master_lost();

        display& owner() {
            return _display;
        }

        /// Wrap a buffer as an anonymous mappable file.  The descriptor
        /// install itself is the descriptor_ops hook.
        long export_buffer(u32 handle, mm::shptr<fs::file>& file);

        private:
        struct buffer_entry {
            u32                   handle = 0;
            mm::shptr<gfx_buffer> buffer{};
        };

        long ioctl_info(void* argp, usz size);
        long ioctl_alloc(void* argp, usz size);
        long ioctl_free(void* argp, usz size);
        long ioctl_export(void* argp, usz size);
        long ioctl_import(void* argp, usz size);
        long ioctl_import_dmabuf(void* argp, usz size);
        long ioctl_create_scanout(void* argp, usz size);
        long ioctl_destroy_scanout();
        long ioctl_page_flip(void* argp, usz size);
        long ioctl_wait_vblank(void* argp, usz size);
        long ioctl_take_master();
        long ioctl_drop_master();

        mm::shptr<gfx_buffer> buffer_for(u32 handle);
        u32                   allocate_handle_locked();
        void                  release_buffers();

        display& _display;

        mutable core::spinlock _lock;
        buffer_entry           _buffers[gfx_max_buffers]{};
        u32                    _next_handle = 1;

        gfx_event _events[gfx_event_capacity]{};
        u32       _event_head    = 0;
        u32       _event_count   = 0;
        u32       _event_dropped = 0;

        bool _master_lost = false;

        core::wait_queue _event_waiters;
    };

    /// Publish `/dev/<name>` for `file`.  Root-only (0600) display control:
    /// the node is readable for the event stream, pollable and ioctlable.
    /// `handle` optionally returns the registry handle for unregistration.
    long register_gfx_node(gfx_file& file, const char* name,
                           fs::device_node_handle* handle = nullptr);

    /// The display instance published by the `/dev/gfx` node, or nullptr
    /// before bring-up.
    display* primary_display();
} // namespace astia::gfx
