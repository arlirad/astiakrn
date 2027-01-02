#pragma once

#include <astia/dev/chr/chrdev.hpp>
#include <astia/fs/file.hpp>

namespace astia::dev {
    class null_device final : public chrdev {
        public:
        constexpr null_device() : chrdev("null", dv_char | dv_sync) {}

        long read(void*, u32, u64) override;
        long write(const void*, u32 length, u64) override;
    };

    class zero_device final : public chrdev {
        public:
        constexpr zero_device() : chrdev("zero", dv_char | dv_sync) {}

        long read(void* buffer, u32 length, u64) override;
        long write(const void*, u32 length, u64) override;
    };

    class urandom_device final : public chrdev {
        public:
        constexpr urandom_device() : chrdev("urandom", dv_char | dv_sync) {}

        long read(void* buffer, u32 length, u64) override;
        long write(const void*, u32 length, u64) override;
    };

    class klog_device final : public chrdev {
        public:
        constexpr klog_device() : chrdev("klog", dv_char | dv_sync) {}

        long read(void* buffer, u32 length, u64 offset) override;
        long write(const void*, u32 length, u64) override;
    };

    /// /dev/klog: a fresh instance is created for every open so that each
    /// reader keeps its own position through the ring's absolute offsets.
    class klog_file final : public fs::file, public fs::readable, public fs::pollable {
        public:
        constexpr klog_file() = default;
        ~klog_file() override;

        optional<fs::readable&> as_readable() override {
            return *this;
        }

        optional<fs::pollable&> as_pollable() override {
            return *this;
        }

        mm::shptr<fs::file> open_instance(u32 flags) override;
        core::task<i64>     readv(span<const fs::buffer> buffers, u64 offset,
                                  core::cltoken token, bool nonblock) override;
        u32                 poll(u32 events, u32 flags) override;
        fs::file_mode       mode() const override;

        const char* device_name() const override {
            return "klog";
        }

        /// Wake parked AIO operations and poll waiters on every open reader.
        static void notify_all();

        private:
        bool       anchored_     = false;
        u64        base_         = 0;
        u64        observed_end_ = 0;
        klog_file* next_         = nullptr;
        bool       registered_   = false;
    };

    /// Register the kernel-owned, host-independent pseudo devices in devfs.
    bool pseudo_devices_init();
} // namespace astia::dev
