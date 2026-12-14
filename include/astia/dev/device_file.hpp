#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/dev/blk/block_cache.hpp>
#include <astia/dev/device.hpp>
#include <astia/fs.hpp>
#include <astia/hw/driver.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::dev {
    class device_file : public fs::file,
                        public fs::readable,
                        public fs::writable,
                        public fs::pollable,
                        public fs::ioctlable,
                        public fs::syncable {
        public:
        constexpr explicit device_file(device* device) : borrowed_(device) {}

        constexpr device_file(device* device, fs::file_permissions permissions,
                              uid_t uid = {}, gid_t gid = {})
            : borrowed_(device), permissions_(permissions), uid_(uid), gid_(gid),
              permissions_supplied_(true) {}

        explicit device_file(const mm::shptr<device>& device) : owner_(device) {}

        device_file(const mm::shptr<device>& device, fs::file_permissions permissions,
                    uid_t uid = {}, gid_t gid = {})
            : owner_(device), permissions_(permissions), uid_(uid), gid_(gid),
              permissions_supplied_(true) {}

        ~device_file() override;

        optional<fs::readable&> as_readable() override {
            return *this;
        }

        optional<fs::writable&> as_writable() override {
            return *this;
        }

        optional<fs::pollable&> as_pollable() override {
            return *this;
        }

        optional<fs::ioctlable&> as_ioctlable() override {
            return *this;
        }

        optional<fs::syncable&> as_syncable() override {
            return *this;
        }

        void detach();
        /// Release this file's parked-entry bookkeeping for `request`.  The
        /// engine calls it from the cancellation itself, so a cancelled
        /// request does not keep its `pending_[]` slot (or its counted
        /// reference) until `detach()`.
        void cancel(io::request& request) override;
        u32  pending_requests() const;
        using quiescence_handler = void (*)(void*, u64);
        bool            arm_quiescence_handler(quiescence_handler handler, void* context,
                                               u64 generation);
        bool            quiescent() const;
        core::task<i64> readv(span<const fs::buffer> buffers, u64 offset,
                              core::cltoken token, bool nonblock) override;
        core::task<i64> writev(span<const fs::buffer> buffers, u64 offset,
                               core::cltoken token, bool nonblock) override;
        long            submit(io::request& request) override;
        u32             poll(u32 events, u32 flags) override;
        core::task<i64> ioctl(u64 request, void* argp, usz size,
                              core::cltoken token) override;
        core::task<i64> sync(core::cltoken token) override;
        long            acquire_controlling_terminal(i32 group) override;
        long            size() const override;
        u32             block_size() const override;

        fs::file_mode mode() const override {
            device*    value = begin_operation();
            const bool block = value != nullptr && (value->flags() & dv_block) != 0;
            const fs::file_permissions permissions =
                permissions_supplied_
                    ? permissions_
                    : (block ? fs::default_block_device_permissions
                             : fs::default_character_device_permissions);
            const fs::file_mode result(
                block ? fs::file_type::block : fs::file_type::character, permissions);
            if (value != nullptr)
                end_operation();
            return result;
        }

        uid_t uid() const override {
            return uid_;
        }

        gid_t gid() const override {
            return gid_;
        }

        const char* device_name() const override {
            const device* value = device_instance();

            return value != nullptr ? value->name() : nullptr;
        }

        private:
        /// Awaitable block I/O for the coroutine cache: submits through this
        /// file, shifting the cache's physical offsets back to file offsets
        /// (a partition window shifts them by its base).
        struct cache_io final : blk::block_io {
            cache_io(device_file& owner, u64 shift) : file(owner), base(shift) {}

            core::task<i64> read_block(void* buffer, u32 length, u64 offset,
                                       core::cltoken token) override;
            core::task<i64> write_block(const void* buffer, u32 length, u64 offset,
                                        core::cltoken token) override;

            device_file& file;
            u64          base;
        };

        friend mm::shptr<device_file> make_device_file(const mm::shptr<device>& device,
                                                       hw::owner_id             owner);

        device*                    borrowed_ = nullptr;
        mm::shptr<device>          owner_;
        fs::file_permissions       permissions_{};
        uid_t                      uid_{};
        gid_t                      gid_{};
        bool                       permissions_supplied_ = false;
        static constexpr u32       max_pending_requests  = 64;
        mutable core::spinlock     pending_lock_;
        mutable u32                active_        = 0;
        mutable u32                pending_count_ = 0;
        mutable io::request*       pending_[max_pending_requests]{};
        mutable bool               pending_owned_[max_pending_requests]{};
        mutable quiescence_handler quiescence_handler_    = nullptr;
        mutable void*              quiescence_context_    = nullptr;
        mutable u64                quiescence_generation_ = 0;
        mutable bool               detached_              = false;
        void*                      image_hold_            = nullptr;
        void (*image_release_)(void*)                     = nullptr;

        device* device_instance() const {
            return owner_ ? owner_.get() : borrowed_;
        }

        device* begin_operation(const io::request* request = nullptr) const;
        void    end_operation() const;
        void    notify_quiescent() const;
        bool    track_request(io::request& request) const;
        bool    tracked_request(const io::request& request) const;
        void    untrack_request(io::request& request) const;
    };

    /// Allocate a device file whose shared-ownership destroy callback lives in
    /// kernel text, and pin the owning module's image for the file's lifetime.
    /// Module drivers must use this factory; `mm::share<device_file>` would
    /// instantiate the destroy callback inside the module image, which is
    /// unmapped before an open file can release its last reference.
    ///
    /// Pass `driver::owner()`.  `kernel_owner` means "the module whose
    /// entrypoint is running", for callers inside module context; a driver
    /// callback runs outside that context and must pass its registration
    /// owner so the right image is pinned.
    using image_owner_resolve = hw::owner_id (*)();
    using image_owner_retain  = bool (*)(hw::owner_id owner, void** token);
    using image_owner_release = void (*)(void* token);

    /// Install the module-image lifetime hooks behind make_device_file(). The
    /// module layer supplies them; without hooks the factory fails closed.
    void set_device_file_owner_hooks(image_owner_resolve resolve,
                                     image_owner_retain  retain,
                                     image_owner_release release);

    mm::shptr<device_file> make_device_file(const mm::shptr<device>& device,
                                            hw::owner_id             owner = {});
} // namespace astia::dev
