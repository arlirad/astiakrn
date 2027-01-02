#include <astia/api/errno.h>
#include <astia/log/klog.hpp>
#include <astia/mapping.hpp>
#include <astia/mm/share.hpp>

#include "pseudo.hpp"

namespace astia::dev {
    mm::shptr<fs::file> klog_file::open_instance(u32) {
        return mm::share<klog_file>();
    }

    core::task<i64> klog_file::readv(span<const fs::buffer> buffers, u64 offset,
                                     core::cltoken token, bool nonblock) {
        (void) nonblock;

        if (!anchored_) {
            base_     = offset == 0 ? astia::log::klog_oldest_offset() : 0;
            anchored_ = true;
        }

        u64       absolute = base_ + offset;
        const u64 oldest   = astia::log::klog_oldest_offset();

        if (absolute < oldest) {
            base_    = oldest - offset;
            absolute = oldest;
        }

        i64 total = 0;

        for (usz i = 0; i < buffers.size(); ++i) {
            const fs::buffer& entry = buffers[i];

            if (entry.length == 0)
                continue;

            if (token.canceled()) {
                if (total != 0)
                    co_return total;

                co_return error_t::ecanceled;
            }

            u32        length = entry.length > static_cast<usz>(~u32{0})
                                    ? ~u32{0}
                                    : static_cast<u32>(entry.length);
            const long moved  = astia::log::klog_read(absolute + static_cast<u64>(total),
                                                      entry.data, length);

            if (moved < 0) {
                if (total != 0)
                    co_return total;

                co_return error_from_errno(-moved);
            }

            total += moved;

            if (static_cast<usz>(moved) < entry.length)
                break;
        }

        co_return total;
    }

    fs::file_mode klog_file::mode() const {
        return fs::file_mode(fs::file_type::character, fs::file_permissions{0444});
    }
} // namespace astia::dev
