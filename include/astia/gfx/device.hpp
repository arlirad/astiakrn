#pragma once

#include <astia/boot/framebuffer.hpp>
#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/task.hpp>
#include <astia/optional.hpp>

namespace astia::mm {
    class phys_region;
}

namespace astia::gfx {
    enum class surface_usage : u32 {
        none            = 0,
        scanout         = 1u << 0,
        cpu_write       = 1u << 1,
        write_combining = 1u << 2,
        contiguous      = 1u << 3,
        gpu             = 1u << 4,
    };

    constexpr surface_usage operator|(surface_usage a, surface_usage b) {
        return static_cast<surface_usage>(static_cast<u32>(a) | static_cast<u32>(b));
    }

    constexpr bool has_usage(surface_usage value, surface_usage flag) {
        return (static_cast<u32>(value) & static_cast<u32>(flag)) != 0;
    }

    struct rect {
        u32 x      = 0;
        u32 y      = 0;
        u32 width  = 0;
        u32 height = 0;
    };

    /// Memory and format of a surface.  Ring geometry belongs to the scanout,
    /// not to the surface itself.
    struct surface_desc {
        u32                            width  = 0;
        u32                            height = 0;
        u32                            pitch  = 0;
        boot::framebuffer_pixel_format format = boot::framebuffer_pixel_format::bgrx8888;
        surface_usage usage = surface_usage::cpu_write | surface_usage::write_combining;
    };

    enum class gpu_sync_direction : u32 {
        host_to_device = 0,
        device_to_host = 1,
    };

    /// Capability queries understood by `gpu_query_param`.  Boolean
    /// capabilities report 1/0; numeric values are documented per entry.
    /// Unknown queries return false.
    enum class gpu_param : u32 {
        command_engine      = 1,
        three_d             = 2,
        capset_query_fix    = 3,
        resource_blob       = 4,
        host_visible        = 5,
        cross_device        = 6,
        context_init        = 7,
        explicit_debug_name = 8,
        supported_capsets   = 9, // bitmask of supported capset ids
        blob_alignment      = 10,
        resource_uuid       = 11,
        edid                = 12,
    };

    struct gpu_capset_info {
        u32 id          = 0;
        u32 max_version = 0;
        u32 max_size    = 0;
    };

    /// GPU backend identity exposed to the DRM compatibility front end.
    /// `driver` is null for a display-only device with no command engine.
    struct gpu_adapter_info {
        const char* driver = nullptr;
        u8          uuid[16]{};
        u16         pci_vendor = 0;
        u16         pci_device = 0;
    };

    struct gpu_context_desc {
        u32         capset      = 0;
        u32         flags       = 0;
        const void* params      = nullptr;
        usz         params_size = 0;
    };

    enum class gpu_object_memory : u32 {
        guest      = 1,
        host       = 2,
        host_guest = 3,
    };

    enum class gpu_object_flag : u32 {
        none         = 0,
        mappable     = 1u << 0,
        shareable    = 1u << 1,
        cross_device = 1u << 2,
    };

    constexpr gpu_object_flag operator|(gpu_object_flag a, gpu_object_flag b) {
        return static_cast<gpu_object_flag>(static_cast<u32>(a) | static_cast<u32>(b));
    }

    /// Description of a GPU-visible object.  Guest-backed objects own frames
    /// that can be mapped and shared; host objects live in device memory.
    struct gpu_object_desc {
        u64               size    = 0;
        gpu_object_memory memory  = gpu_object_memory::guest;
        u32               flags   = 0;
        u32               context = 0;
        u64               blob_id = 0;
    };

    struct gpu_object_info {
        u32 handle      = 0;
        u32 resource_id = 0;
        u64 size        = 0;
        u8  uuid[16]{};
    };

    struct gpu_submit {
        u32         context       = 0;
        u32         flags         = 0;
        u32         ring_idx      = 0;
        const void* commands      = nullptr;
        usz         command_bytes = 0;
    };

    struct surface_info {
        u32                            width  = 0;
        u32                            height = 0;
        u32                            pitch  = 0;
        boot::framebuffer_pixel_format format = boot::framebuffer_pixel_format::bgrx8888;
        u64                            physical    = 0;
        u64                            gpu_address = 0;
        usz                            size        = 0;
        volatile void*                 pixels      = nullptr;
    };

    /// 2D drawing target handed to renderers.  It is a view, not an owner.
    struct canvas {
        volatile void*                 pixels = nullptr;
        u32                            width  = 0;
        u32                            height = 0;
        u32                            pitch  = 0;
        boot::framebuffer_pixel_format format = boot::framebuffer_pixel_format::bgrx8888;

        bool valid() const {
            return pixels != nullptr && width != 0 && height != 0 && pitch != 0;
        }
    };

    /// Current display mode.  A device with no display reports zeros.
    struct mode_info {
        u32                            width  = 0;
        u32                            height = 0;
        u32                            pitch  = 0;
        boot::framebuffer_pixel_format format = boot::framebuffer_pixel_format::bgrx8888;
    };

    /// Description of a display scanout.  `ring_rows`/`row_height` describe
    /// the terminal ring; zero means a plain linear scanout.
    struct scanout_desc {
        u32                            width          = 0;
        u32                            visible_height = 0;
        u32                            pitch          = 0;
        u32                            ring_rows      = 0;
        u32                            row_height     = 0;
        boot::framebuffer_pixel_format format = boot::framebuffer_pixel_format::bgrx8888;
    };

    class device;

    /// Owning handle for a driver-allocated surface.  Move-only: the
    /// destructor returns the surface to its device.
    class surface {
        public:
        surface() = default;
        surface(surface&& other) noexcept;
        surface& operator=(surface&& other) noexcept;
        ~surface();

        surface(const surface&)            = delete;
        surface& operator=(const surface&) = delete;

        const surface_info& info() const {
            return _info;
        }

        volatile void* pixels() const {
            return _info.pixels;
        }

        u32 handle() const {
            return _handle;
        }

        /// Copy a rectangle from another surface owned by the same device.
        /// The default device implementation is a CPU row copy; a GPU driver
        /// may override it with a blitter engine.
        bool blit(const surface& source, const rect& source_rect,
                  const rect& destination_rect);

        explicit operator bool() const {
            return _owner != nullptr;
        }

        private:
        friend class device;

        device*      _owner  = nullptr;
        u32          _handle = 0;
        surface_info _info{};
    };

    /// The text console's side of the display handoff.  suspend_graphics()
    /// stops console rendering (the tty keeps buffering output) and
    /// resume_graphics() redraws it.  A console that refuses the suspend
    /// keeps the display.
    class console_owner {
        public:
        virtual ~console_owner()        = default;
        virtual bool suspend_graphics() = 0;
        virtual void resume_graphics()  = 0;
    };

    /// Register the console that yields the display to a userspace master.
    /// Called during console bring-up, before the display node exists.
    void set_console_owner(console_owner* owner);

    /// The registered console, or nullptr.
    console_owner* registered_console();

    /// Park or unpark a userspace display master around a virtual-terminal
    /// switch.  `previous` and `next` are 0-based VT indices.  Returns false
    /// when the switch must be deferred (a latch is in flight or the console
    /// cannot hand the display back).
    bool display_vt_switch(u32 previous, u32 next);

    /// A scanout owns its target surface and knows how to pan/present it.
    class scanout {
        public:
        scanout() = default;
        scanout(scanout&& other) noexcept;
        scanout& operator=(scanout&& other) noexcept;
        ~scanout() = default;

        scanout(const scanout&)            = delete;
        scanout& operator=(const scanout&) = delete;

        const canvas& view() const {
            return _canvas;
        }

        /// Surface the scanout reads from.  A display server updates its
        /// contents before presenting the next frame.
        surface& target() {
            return _target;
        }

        u32 ring_rows() const {
            return _ring_rows;
        }

        u32 row_bytes() const {
            return _row_bytes;
        }

        /// Move the source Y origin by `offset` bytes from the top of the
        /// target surface.  Linear scanouts reject this.
        bool pan_bytes(usz offset);

        /// Flush the CPU writes for the given damage rectangle.
        bool present(const rect& damage);

        bool wait_vblank(u32 timeout_us = 0);
        bool flush();

        explicit operator bool() const {
            return _device != nullptr;
        }

        private:
        friend class device;

        device* _device = nullptr;
        surface _target{};
        canvas  _canvas{};
        u32     _ring_rows = 0;
        u32     _row_bytes = 0;
    };

    /// A display/GPU device.  The console only needs alloc/create_scanout;
    /// future blitter and memory-management entry points grow here.
    class device {
        public:
        virtual ~device() = default;

        virtual const char* name() const = 0;

        /// Display geometry and format currently being scanned out.
        virtual mode_info display_mode() const {
            return {};
        }

        using vblank_handler = void (*)(void* context);

        /// Register the callback delivered from the display interrupt.  It
        /// runs in interrupt context and must only retire state; a service
        /// task does the rest.  Returns false when the device has no
        /// interrupt source.
        virtual bool set_vblank_handler(vblank_handler handler, void* context) {
            (void) handler;
            (void) context;

            return false;
        }

        virtual void clear_vblank_handler() {}

        /// Platform interrupt entry: acknowledge the display interrupt and
        /// run the registered vblank handler.
        virtual void notify_vblank() {}

        /// Allocate a CPU-writable surface.  Scanout targets are created with
        /// create_scanout() because they may need a special GTT mapping.
        virtual optional<surface> alloc_surface(const surface_desc& desc) = 0;

        /// Allocate and map a display scanout.  The returned object owns the
        /// target surface and provides pan/present/flush.
        virtual optional<scanout> create_scanout(const scanout_desc& desc) = 0;

        /// Low-level backend for scanout::pan_bytes.
        virtual bool pan(u32 handle, u32 source_y) = 0;

        /// Push write-combining stores before the display reads them.
        virtual bool flush() = 0;

        virtual bool wait_vblank(u32 /*timeout_us*/ = 0) {
            return true;
        }

        /// Return the surface to the device.  Called by ~surface().
        virtual void release_surface(u32 handle) = 0;

        /// Backing frames of a surface, for sharing it with userspace.
        /// Borrowed: the caller takes its own reference while it lives.
        /// A device whose surfaces are not frame-backed returns nullptr.
        virtual mm::phys_region* surface_region(u32 handle) {
            (void) handle;

            return nullptr;
        }

        /// Copy a rectangle between two surfaces.  The default is a CPU row
        /// copy through the surface mappings; a GPU driver may override it.
        virtual bool blit(surface& destination, const surface& source,
                          const rect& source_rect, const rect& destination_rect);

        /// GPU backend identity.  A display-only device returns a zero
        /// adapter info (null `driver`) and fails the operations below.
        virtual gpu_adapter_info gpu_identity() const {
            return {};
        }

        /// Capability query.  Returns false when the parameter is unknown or
        /// unsupported.
        virtual bool gpu_query_param(gpu_param param, u64& value) const {
            (void) param;
            (void) value;

            return false;
        }

        /// Enumerate the backend's capability sets by index.  Returns false
        /// past the last set.
        virtual bool gpu_query_capset_info(u32 index, gpu_capset_info& info) const {
            (void) index;
            (void) info;

            return false;
        }

        /// Fetch a capability set blob.  Copies up to `capacity` bytes to
        /// `data` and stores the copied byte count in `size`.  Returns false
        /// for an unknown id/version or unsupported backend.
        virtual bool gpu_query_capset(u32 id, u32 version, void* data, usz capacity,
                                      usz& size) {
            (void) id;
            (void) version;
            (void) data;
            (void) capacity;
            (void) size;

            return false;
        }

        /// Clean/invalidate a surface's backing memory so the GPU sees host
        /// writes (host_to_device) or the host sees GPU writes
        /// (device_to_host).  Returns false when the backend cannot do it.
        virtual bool sync_surface(u32 handle, gpu_sync_direction direction) {
            (void) handle;
            (void) direction;

            return false;
        }

        /// Allocate a GPU-visible object.  Returns false when the backend
        /// cannot represent the requested memory type or is out of space.
        virtual bool create_gpu_object(const gpu_object_desc& desc,
                                       gpu_object_info&       info) {
            (void) desc;
            (void) info;

            return false;
        }

        virtual void destroy_gpu_object(u32 handle) {
            (void) handle;
        }

        /// Backing frames of a guest-backed GPU object.  Borrowed: the caller
        /// takes its own reference while it lives.
        virtual mm::phys_region* gpu_object_region(u32 handle) {
            (void) handle;

            return nullptr;
        }

        /// Create a GPU command context.  Returns 0 when the device has no
        /// command engine or rejects the descriptor; 0 is never a valid
        /// context handle.
        virtual u32 create_gpu_context(const gpu_context_desc& desc) {
            (void) desc;

            return 0;
        }

        virtual void destroy_gpu_context(u32 context) {
            (void) context;
        }

        /// Queue a command stream on a context.  On success `fence` receives
        /// a completion fence handle, or 0 when submission is synchronous
        /// and no completion wait is needed.  The command buffer remains
        /// caller-owned and must stay valid until its fence signals or is
        /// waited.
        virtual bool submit_gpu(const gpu_submit& submit, u32& fence) {
            (void) submit;
            (void) fence;

            return false;
        }

        virtual bool gpu_fence_signaled(u32 fence) const {
            (void) fence;

            return false;
        }

        /// Wait for a submission fence in task context; this may suspend.
        /// Returns false for unsupported fences, cancelled tokens, or a
        /// backend that cannot wait here.
        virtual core::task<bool> wait_gpu_fence(u32 fence, core::cltoken token) {
            (void) fence;
            (void) token;

            co_return false;
        }

        virtual void destroy_gpu_fence(u32 fence) {
            (void) fence;
        }

        /// Present `source` on the display without a CPU copy when the
        /// hardware can scan it out directly.  Returns false when the
        /// device cannot (the caller then blits).
        virtual bool present_surface(surface& source) {
            (void) source;

            return false;
        }

        protected:
        surface make_surface(u32 handle, const surface_info& info) {
            surface result;

            result._owner  = this;
            result._handle = handle;
            result._info   = info;

            return result;
        }

        scanout make_scanout(surface&& target, const canvas& view, u32 ring_rows,
                             u32 row_bytes) {
            scanout result;

            result._device    = this;
            result._target    = static_cast<surface&&>(target);
            result._canvas    = view;
            result._ring_rows = ring_rows;
            result._row_bytes = row_bytes;

            return result;
        }
    };

    /// The display device the console should use.  Set by bringup().
    device* primary();

    /// Cache maintenance for the boot framebuffer.  A platform that maps the
    /// scanout as cached memory installs this so CPU writes reach DRAM
    /// before the display engine reads them; boot_linear calls it from
    /// flush().  `address` is the virtual address the CPU wrote through (the
    /// scanout mapping, not the physical address).
    using boot_flush_hook = void (*)(void* context, u64 address, u64 length);

    void set_boot_flush_hook(boot_flush_hook hook, void* context);

    /// Fallback device used when the primary cannot create a scanout.
    device* fallback();

    /// Probe the boot framebuffer's device and publish primary()/fallback().
    bool bringup(const boot::framebuffer_info& info);
} // namespace astia::gfx
