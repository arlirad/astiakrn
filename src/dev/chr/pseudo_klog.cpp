#include <astia/api/errno.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/fs/ready.hpp>
#include <astia/log/klog.hpp>
#include <astia/mapping.hpp>
#include <astia/mm/share.hpp>

#include "pseudo.hpp"

namespace astia::dev {
    namespace {
        core::spinlock readers_lock;
        klog_file*     readers_head = nullptr;
    } // namespace

    klog_file::~klog_file() {
        if (!registered_)
            return;

        arch::interrupt_spinlock_guard guard(readers_lock);

        klog_file** link = &readers_head;

        while (*link != nullptr) {
            if (*link == this) {
                *link = next_;

                break;
            }

            link = &(*link)->next_;
        }

        registered_ = false;
        next_       = nullptr;
    }

    mm::shptr<fs::file> klog_file::open_instance(u32) {
        auto instance = mm::share<klog_file>();
        if (!instance)
            return {};

        {
            arch::interrupt_spinlock_guard guard(readers_lock);

            instance->next_       = readers_head;
            instance->registered_ = true;
            readers_head          = instance.get();
        }

        return instance;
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

        const auto set_observed_end = [&](u64 total) {
            astia::atomic_ref<u64>(observed_end_)
                .store(absolute + total, astia::memory_order::release);
        };

        i64 total = 0;

        for (usz i = 0; i < buffers.size(); ++i) {
            const fs::buffer& entry = buffers[i];

            if (entry.length == 0)
                continue;

            if (token.canceled()) {
                if (total != 0) {
                    set_observed_end(static_cast<u64>(total));

                    co_return total;
                }

                co_return error_t::ecanceled;
            }

            u32        length = entry.length > static_cast<usz>(~u32{0})
                                    ? ~u32{0}
                                    : static_cast<u32>(entry.length);
            const long moved  = astia::log::klog_read(absolute + static_cast<u64>(total),
                                                      entry.data, length);

            if (moved < 0) {
                if (total != 0) {
                    set_observed_end(static_cast<u64>(total));

                    co_return total;
                }

                co_return error_from_errno(-moved);
            }

            total += moved;

            if (static_cast<usz>(moved) < entry.length)
                break;
        }

        set_observed_end(static_cast<u64>(total));

        co_return total;
    }

    u32 klog_file::poll(u32 events, u32) {
        if ((events & POLLIN) == 0)
            return 0;

        const u64 observed =
            astia::atomic_ref<u64>(observed_end_).load(astia::memory_order::acquire);

        return astia::log::klog_end_offset() > observed ? POLLIN : 0;
    }

    void klog_file::notify_all() {
        arch::interrupt_spinlock_guard guard(readers_lock);

        for (klog_file* reader = readers_head; reader != nullptr;
             reader            = reader->next_) {
            fs::notify_ready(reader);
        }
    }

    fs::file_mode klog_file::mode() const {
        return fs::file_mode(fs::file_type::character, fs::file_permissions{0444});
    }
} // namespace astia::dev

extern "C" void astia_klog_notify() {
    astia::dev::klog_file::notify_all();
}
