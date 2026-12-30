#include "device_file.hpp"

#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/mapping.hpp>
#include <astia/mm/share.hpp>

namespace astia::dev {
    namespace {
        image_owner_resolve owner_resolve_hook = nullptr;
        image_owner_retain  owner_retain_hook  = nullptr;
        image_owner_release owner_release_hook = nullptr;
    } // namespace

    void set_device_file_owner_hooks(image_owner_resolve resolve,
                                     image_owner_retain  retain,
                                     image_owner_release release) {
        owner_resolve_hook = resolve;
        owner_retain_hook  = retain;
        owner_release_hook = release;
    }

    core::task<i64> device_file::sync(core::cltoken) {
        device* value = begin_operation();
        if (value == nullptr)
            co_return -ENODEV;

        const long result = value->flush();

        end_operation();

        co_return result;
    }

    device_file::~device_file() {
        // Last close: give the device a chance to write back buffered data
        // before its object can go away.
        if (owner_ &&
            !astia::atomic_ref<bool>(detached_).load(astia::memory_order::acquire))
            (void) owner_->flush();

        // The device object may be the last reference to module-instantiated
        // code; destroy it while the image reference is still held.
        owner_ = {};

        if (image_release_ != nullptr)
            image_release_(image_hold_);
    }

    bool device_file::quiescent() const {
        arch::interrupt_spinlock_guard guard(pending_lock_);

        return astia::atomic_ref<bool>(detached_).load(astia::memory_order::acquire) &&
               astia::atomic_ref<u32>(pending_count_)
                       .load(astia::memory_order::acquire) == 0 &&
               astia::atomic_ref<u32>(active_).load(astia::memory_order::acquire) == 0;
    }

    bool device_file::arm_quiescence_handler(quiescence_handler handler, void* context,
                                             u64 generation) {
        quiescence_handler callback         = nullptr;
        void*              callback_context = nullptr;

        {
            arch::interrupt_spinlock_guard guard(pending_lock_);

            quiescence_handler_    = handler;
            quiescence_context_    = context;
            quiescence_generation_ = generation;

            if (astia::atomic_ref<bool>(detached_).load(astia::memory_order::acquire) &&
                astia::atomic_ref<u32>(pending_count_)
                        .load(astia::memory_order::acquire) == 0 &&
                astia::atomic_ref<u32>(active_).load(astia::memory_order::acquire) == 0) {
                callback            = quiescence_handler_;
                callback_context    = quiescence_context_;
                quiescence_handler_ = nullptr;
                quiescence_context_ = nullptr;
            }
        }

        if (callback != nullptr)
            callback(callback_context, generation);

        return callback != nullptr;
    }

    void device_file::notify_quiescent() const {
        quiescence_handler callback = nullptr;
        void*              context  = nullptr;

        u64 generation = 0;

        {
            arch::interrupt_spinlock_guard guard(pending_lock_);

            if (!astia::atomic_ref<bool>(detached_).load(astia::memory_order::acquire) ||
                astia::atomic_ref<u32>(pending_count_)
                        .load(astia::memory_order::acquire) != 0 ||
                astia::atomic_ref<u32>(active_).load(astia::memory_order::acquire) != 0)
                return;

            callback            = quiescence_handler_;
            context             = quiescence_context_;
            generation          = quiescence_generation_;
            quiescence_handler_ = nullptr;
            quiescence_context_ = nullptr;
        }

        if (callback != nullptr)
            callback(context, generation);
    }

    void device_file::detach() {
        io::request* requests[max_pending_requests]{};

        u32 count = 0;

        {
            arch::interrupt_spinlock_guard guard(pending_lock_);

            astia::atomic_ref<bool>(detached_).store(true, astia::memory_order::release);

            const u32 pending_count =
                astia::atomic_ref<u32>(pending_count_).load(astia::memory_order::acquire);

            for (u32 i = 0; i < pending_count; ++i) {
                if (!pending_owned_[i] || !pending_[i]->retain_for_device())
                    continue;

                requests[count] = pending_[i];

                ++count;
            }
        }

        // The keep-alive above lets cancel and untrack run on a request whose
        // submitting scope has already returned.  Untracking drops the entry's
        // own counted reference: once a detached device has cancelled the
        // request its stay is over, and the engine's cancellation path is the
        // only thing left to release the submitter's reference.
        for (u32 i = 0; i < count; ++i) {
            requests[i]->cancel_device(true, core::cancel_reason::detach);
            untrack_request(*requests[i]);
            requests[i]->release_for_device();
        }
    }

    bool device_file::tracked_request(const io::request& request) const {
        arch::interrupt_spinlock_guard guard(pending_lock_);

        const u32 count =
            astia::atomic_ref<u32>(pending_count_).load(astia::memory_order::acquire);

        for (u32 i = 0; i < count; ++i) {
            if (pending_[i] == &request)
                return true;
        }

        return false;
    }

    bool device_file::track_request(io::request& request) const {
        arch::interrupt_spinlock_guard guard(pending_lock_);

        if (astia::atomic_ref<bool>(detached_).load(astia::memory_order::acquire))
            return false;

        const u32 count =
            astia::atomic_ref<u32>(pending_count_).load(astia::memory_order::acquire);

        for (u32 i = 0; i < count; ++i) {
            if (pending_[i] == &request)
                return true;
        }

        if (count == max_pending_requests)
            return false;

        const u32 index = count;

        pending_[index]       = &request;
        pending_owned_[index] = request.retain_for_device();

        astia::atomic_ref<u32>(pending_count_)
            .store(count + 1, astia::memory_order::release);

        return true;
    }

    void device_file::untrack_request(io::request& request) const {
        {
            arch::interrupt_spinlock_guard guard(pending_lock_);

            const u32 count =
                astia::atomic_ref<u32>(pending_count_).load(astia::memory_order::acquire);

            for (u32 i = 0; i < count; ++i) {
                if (pending_[i] != &request)
                    continue;

                const u32  last  = count - 1;
                const bool owned = pending_owned_[i];

                pending_[i]          = pending_[last];
                pending_owned_[i]    = pending_owned_[last];
                pending_[last]       = nullptr;
                pending_owned_[last] = false;

                astia::atomic_ref<u32>(pending_count_)
                    .store(last, astia::memory_order::release);

                if (owned)
                    request.release_for_device();

                break;
            }
        }

        notify_quiescent();
    }

    void device_file::cancel(io::request& request) {
        device* value = device_instance();

        const bool active_block = value != nullptr && (value->flags() & dv_block) != 0 &&
                                  request.device().owner != nullptr;

        // An active block request must stay in the queue and tracked so the
        // next service pass can reap its completion.  Dropping it here would
        // leave the driver holding a request whose queue entry (and lifetime
        // reference) is gone.
        if (active_block)
            return;

        untrack_request(request);
        _target_pending.cancel(request);
    }

    u32 device_file::pending_requests() const {
        arch::interrupt_spinlock_guard guard(pending_lock_);

        return astia::atomic_ref<u32>(pending_count_).load(astia::memory_order::acquire);
    }

    device* device_file::begin_operation(const io::request* request) const {
        astia::atomic_ref<u32>(active_).add_fetch(1u, astia::memory_order::acq_rel);

        if (astia::atomic_ref<bool>(detached_).load(astia::memory_order::acquire) &&
            (request == nullptr || !tracked_request(*request))) {
            astia::atomic_ref<u32>(active_).sub_fetch(1u, astia::memory_order::acq_rel);

            return nullptr;
        }

        device* value = device_instance();
        if (value == nullptr)
            astia::atomic_ref<u32>(active_).sub_fetch(1u, astia::memory_order::acq_rel);

        return value;
    }

    void device_file::end_operation() const {
        astia::atomic_ref<u32>(active_).sub_fetch(1u, astia::memory_order::acq_rel);
        notify_quiescent();
    }

    blk::physical_location device_file::locate(u64 offset) const {
        device* value = device_instance();

        if (value == nullptr || (value->flags() & dv_block) == 0)
            return {};

        return static_cast<blk::blkdev*>(value)->locate(offset);
    }

    core::task<i64> device_file::readv(span<const fs::buffer> buffers, u64 offset,
                                       core::cltoken token, bool nonblock) {
        device* value = begin_operation();
        if (value == nullptr)
            co_return -ENODEV;

        i64 total = 0;

        if ((value->flags() & dv_block) != 0) {
            auto& block_device = *static_cast<blk::blkdev*>(value);

            for (usz i = 0; i < buffers.size(); ++i) {
                const fs::buffer& entry = buffers[i];

                if (entry.length == 0)
                    continue;

                const u64 position = offset + static_cast<u64>(total);

                const blk::physical_location where = block_device.locate(position);

                if (where.device == nullptr) {
                    if (total == 0)
                        total = -EINVAL;

                    break;
                }

                auto adapter = block_device.cache_service().for_device(*this, position);

                auto result = co_await adapter.read(
                    entry.data, static_cast<u32>(entry.length), token);

                if (!result) {
                    if (total == 0)
                        total = error_errno(result.error);

                    break;
                }

                if (result.value < 0) {
                    if (total == 0)
                        total = result.value;

                    break;
                }

                total += result.value;

                if (static_cast<usz>(result.value) < entry.length)
                    break;
            }
        }
        else {
            auto result = co_await submit_readv(buffers, offset, token, nonblock);

            total = result ? result.value : error_errno(result.error);
        }

        end_operation();

        co_return total;
    }

    core::task<i64> device_file::writev(span<const fs::buffer> buffers, u64 offset,
                                        core::cltoken token, bool nonblock) {
        device* value = begin_operation();
        if (value == nullptr)
            co_return -ENODEV;

        i64 total = 0;

        if ((value->flags() & dv_block) != 0) {
            auto& block_device = *static_cast<blk::blkdev*>(value);

            for (usz i = 0; i < buffers.size(); ++i) {
                const fs::buffer& entry = buffers[i];

                if (entry.length == 0)
                    continue;

                const u64 position = offset + static_cast<u64>(total);

                const blk::physical_location where = block_device.locate(position);

                if (where.device == nullptr) {
                    if (total == 0)
                        total = -EINVAL;

                    break;
                }

                auto adapter = block_device.cache_service().for_device(*this, position);

                auto result = co_await adapter.write(
                    entry.data, static_cast<u32>(entry.length), token);

                if (!result) {
                    if (total == 0)
                        total = error_errno(result.error);

                    break;
                }

                if (result.value < 0) {
                    if (total == 0)
                        total = result.value;

                    break;
                }

                total += result.value;

                if (static_cast<usz>(result.value) < entry.length)
                    break;
            }
        }
        else {
            auto result = co_await submit_writev(buffers, offset, token, nonblock);

            total = result ? result.value : error_errno(result.error);
        }

        end_operation();

        co_return total;
    }

    long device_file::submit(io::request& request) {
        device* value = begin_operation(&request);
        if (value == nullptr)
            return -ENODEV;

        if (!track_request(request)) {
            end_operation();

            return astia::atomic_ref<bool>(detached_).load(astia::memory_order::acquire)
                       ? -ENODEV
                       : -EBUSY;
        }

        const bool active_block =
            (value->flags() & dv_block) != 0 && request.device().owner != nullptr;

        if (request.cancellation_requested() && !active_block) {
            untrack_request(request);
            end_operation();

            return -ECANCELED;
        }

        const long result = value->submit(request);

        // Ownership rule: a parked entry owns a counted reference to a
        // lifetime-tracked operation (track_request took it above), and that
        // reference is what keeps the request descriptor alive after this
        // call returns.  A request whose operation has no managed lifetime —
        // a synchronous adapter's stack operation — cannot be kept: cancel it
        // and drop the entry before returning, or a later wake would
        // dereference the caller's dead stack frame.
        if (result == 0 && !request.complete() && !request.stable()) {
            request.cancel_device(false);
            untrack_request(request);
            end_operation();

            return -EAGAIN;
        }

        if (result != 0 || request.complete())
            untrack_request(request);

        end_operation();

        return result;
    }

    u32 device_file::poll(u32 events, u32 flags) {
        device* value = begin_operation();
        if (value == nullptr)
            return static_cast<u32>(POLLNVAL);

        const u32 result = value->poll(events, flags);

        end_operation();

        return result;
    }

    core::task<i64> device_file::ioctl(u64 request, void* argp, usz size, core::cltoken) {
        device* value = begin_operation();
        if (value == nullptr)
            co_return -ENODEV;

        const long result =
            value->ioctl(request, astia::span<u8>(static_cast<u8*>(argp), size));

        end_operation();

        co_return result;
    }

    long device_file::acquire_controlling_terminal(i32 group) {
        device* value = begin_operation();
        if (value == nullptr)
            return -ENODEV;

        const long result = value->acquire_controlling_terminal(group);

        end_operation();

        return result;
    }

    long device_file::size() const {
        device* value = begin_operation();
        if (value == nullptr)
            return -ENODEV;

        const long result =
            (value->flags() & dv_block) != 0
                ? static_cast<long>(static_cast<const blk::blkdev*>(value)->size_bytes())
                : -ESPIPE;

        end_operation();

        return result;
    }

    u32 device_file::block_size() const {
        device* value = begin_operation();
        if (value == nullptr)
            return 0;

        const u32 result = (value->flags() & dv_block) != 0
                               ? static_cast<const blk::blkdev*>(value)->block_size()
                               : 0;

        end_operation();

        return result;
    }

    u32 device_file::max_transfer() const {
        device* value = begin_operation();
        if (value == nullptr)
            return 0;

        const u32 result = (value->flags() & dv_block) != 0
                               ? static_cast<const blk::blkdev*>(value)->max_transfer()
                               : 0;

        end_operation();

        return result;
    }

    mm::shptr<device_file> make_device_file(const mm::shptr<device>& device,
                                            hw::owner_id             owner) {
        auto file = mm::share<device_file>(device);
        if (!file)
            return {};

        // A driver callback runs outside the module entrypoint; the registry
        // records its owner on the driver and the callback passes it in.  An
        // unspecified owner (or kernel_owner) resolves to whatever module, if
        // any, is executing on this thread, so callers inside module_main still
        // pin their image.
        if (owner == hw::kernel_owner && owner_resolve_hook != nullptr)
            owner = owner_resolve_hook();

        if (owner_retain_hook == nullptr)
            return {};

        void* image_hold = nullptr;

        if (!owner_retain_hook(owner, &image_hold))
            return {};

        file->image_hold_    = image_hold;
        file->image_release_ = owner_release_hook;

        return file;
    }
} // namespace astia::dev
