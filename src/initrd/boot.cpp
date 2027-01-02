#include "boot.hpp"

#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/kernel_mapping.hpp>

#include <new>

namespace astia::initrd {
    namespace {
        struct boot_state {
            bool               attempted = false;
            bool               ready     = false;
            bool               owned     = false;
            u64                physical  = 0;
            usz                frames    = 0;
            mm::kernel_mapping source_mapping;
            mm::kernel_mapping storage_mapping;
            archive_container  container = archive_container::raw;
            decode_error       error     = decode_error::ok;
            archive            value{};
            usz                source_size = 0;
            usz                stored_size = 0;
        };

        boot_state& state() {
            alignas(boot_state) static u8 storage[sizeof(boot_state)];
            static boot_state*            value = nullptr;

            if (value == nullptr)
                value = new (storage) boot_state{};

            return *value;
        }

        bool publish_raw(boot_state& boot, span<const u8> image) {
            archive value;

            if (!open(image, value) || !validate(value)) {
                boot.error = decode_error::malformed;

                return false;
            }

            boot.value       = value;
            boot.stored_size = image.size();
            boot.ready       = true;

            return true;
        }

        bool publish_compressed(boot_state& boot, span<const u8> image) {
            decode_limits limits{};

            usz size = 0;

            boot.error = decoded_size(boot.container, image, limits, size);

            if (boot.error != decode_error::ok)
                return false;

            if (size == 0) {
                boot.error = decode_error::malformed;

                return false;
            }

            constexpr usz frame_size = mm::allocator::frame_size;
            const usz     frames     = (size + frame_size - 1) / frame_size;
            const u64     physical =
                mm::kernel_frames().alloc(frames, mm::frame_flags::contiguous);

            if (physical == mm::allocator::invalid_frame) {
                boot.error = decode_error::allocation;

                return false;
            }

            if (!boot.storage_mapping.map(
                    physical, frames * frame_size,
                    mm::mapping_flags::present | mm::mapping_flags::writable |
                        mm::mapping_flags::global | mm::mapping_flags::no_execute)) {
                mm::kernel_frames().release(physical, frames);

                boot.error = decode_error::allocation;

                return false;
            }

            auto* const storage = static_cast<u8*>(boot.storage_mapping.mapped_address());

            boot.error = decode(boot.container, image, span<u8>(storage, size), limits);

            if (boot.error != decode_error::ok) {
                boot.storage_mapping.release();
                mm::kernel_frames().release(physical, frames);

                return false;
            }

            archive value;

            if (!open(span<const u8>(storage, size), value) || !validate(value)) {
                boot.storage_mapping.release();
                mm::kernel_frames().release(physical, frames);

                boot.error = decode_error::malformed;

                return false;
            }

            boot.physical    = physical;
            boot.frames      = frames;
            boot.owned       = true;
            boot.value       = value;
            boot.stored_size = size;
            boot.ready       = true;

            return true;
        }
    } // namespace

    bool load_boot_archive(u64 physical, usz length) {
        boot_state& boot = state();

        if (boot.attempted)
            return boot.ready;

        boot.attempted = true;

        if (physical == 0 || length == 0) {
            boot.error = decode_error::malformed;

            return false;
        }

        if (!boot.source_mapping.map(physical, length,
                                     mm::mapping_flags::present |
                                         mm::mapping_flags::global |
                                         mm::mapping_flags::no_execute)) {
            boot.error = decode_error::allocation;

            return false;
        }

        const span<const u8> bytes(
            static_cast<const u8*>(boot.source_mapping.mapped_address()), length);

        boot.container   = detect_container(bytes);
        boot.source_size = length;

        const bool published = boot.container == archive_container::raw
                                   ? publish_raw(boot, bytes)
                                   : publish_compressed(boot, bytes);

        if (!published)
            boot.source_mapping.release();

        return published;
    }

    bool boot_archive_ready() {
        return state().ready;
    }

    bool open_boot_archive(archive& out) {
        const boot_state& boot = state();

        if (!boot.ready)
            return false;

        out = boot.value;

        return true;
    }

    archive_container boot_archive_container() {
        return state().container;
    }

    usz boot_archive_source_size() {
        return state().source_size;
    }

    usz boot_archive_stored_size() {
        return state().stored_size;
    }

    decode_error boot_archive_error() {
        return state().error;
    }
} // namespace astia::initrd
