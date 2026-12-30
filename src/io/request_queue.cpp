#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/task.hpp>
#include <astia/fs.hpp>
#include <astia/io/request_queue.hpp>
#include <astia/io/service_context.hpp>
#include <astia/mapping.hpp>

namespace astia::proc {
    class thread;
    thread* current_thread() __attribute__((weak));
} // namespace astia::proc

namespace astia::sys {
    void io_service_ready_direct(const void* exclude) __attribute__((weak));
} // namespace astia::sys

namespace astia::io {
    namespace {
        void* current_executor() {
            if (&proc::current_thread == nullptr)
                return nullptr;

            return proc::current_thread();
        }

        core::task_link* submit_root() {
            if (&core::detail::task_submit_root == nullptr)
                return nullptr;

            return core::detail::task_submit_root();
        }

        core::task_link* pump_root() {
            if (&core::detail::task_pump_root == nullptr)
                return nullptr;

            return core::detail::task_pump_root();
        }

        core::task_link* begin_resume(core::task_link* root) {
            if (&core::detail::task_begin_resume == nullptr)
                return nullptr;

            return core::detail::task_begin_resume(root);
        }

        void end_resume(core::task_link* root, core::task_link* saved_pump) {
            if (&core::detail::task_end_resume != nullptr)
                core::detail::task_end_resume(root, saved_pump);
        }

        bool resume_inline(const request& request) {
            // The deferred readiness path resumes in scheduler context and
            // may run any request's continuation.  A direct service_ready()
            // call is a synchronous pump (for example ext4's run_io) that can
            // hold a filesystem spinlock.  There only the task the pump is
            // currently driving may resume inline; resuming another paused
            // task's continuation could re-enter the lock on this CPU.
            if (in_scheduler_service())
                return true;

            // Kernel images track the exact task link being driven by a
            // synchronous pump and the link that parked the request.  Match
            // only the same live link: a stale pointer could be recycled from
            // the coroutine frame pool, and resuming an unrelated task while a
            // filesystem lock is held would re-enter that lock.
            if (&core::detail::task_pump_root != nullptr) {
                core::task_link* const pump = pump_root();

                return pump != nullptr && request.submit_root() == pump;
            }

            // Host tests and images without task-resume tracking: keep the
            // conservative fallback.  A user request (a process cancellation
            // token) is deferred and only uncancellable metadata requests can
            // resume on the servicing executor.
            const core::clsource* source = request.cancellation_token().source();

            if (source == nullptr || source->parent() != nullptr)
                return false;

            const void* const executor = request.queue_executor();
            const void* const current  = current_executor();

            return executor == nullptr || current == nullptr || executor == current;
        }

        void complete_request(request& request, long result) {
            auto* completion = request.completion();
            if (completion == nullptr)
                return;

            if (resume_inline(request)) {
                core::task_link* const root = request.submit_root();

                const u8 saved_service = suspend_scheduler_service();

                core::task_link* const saved_pump = begin_resume(root);

                completion->complete(result);

                end_resume(root, saved_pump);
                restore_scheduler_service(saved_service);
            }
            else {
                completion->complete_deferred(result);
            }
        }

        void fail_request(request& request, error_t error) {
            auto* completion = request.completion();
            if (completion == nullptr)
                return;

            if (resume_inline(request)) {
                core::task_link* const root = request.submit_root();

                const u8 saved_service = suspend_scheduler_service();

                core::task_link* const saved_pump = begin_resume(root);

                completion->fail(error);

                end_resume(root, saved_pump);
                restore_scheduler_service(saved_service);
            }
            else {
                completion->fail_deferred(error);
            }
        }
    } // namespace

    void request_queue::insert_locked(request& request) {
        const u64 ticket = request._queue_ticket;

        request._queue_next = nullptr;

        if (_head == nullptr) {
            _head = &request;
            _tail = &request;

            return;
        }

        if (ticket == 0) {
            _tail->_queue_next = &request;
            _tail              = &request;

            return;
        }

        io::request* previous = nullptr;
        io::request* entry    = _head;

        while (entry != nullptr && entry->_queue_ticket != 0 &&
               entry->_queue_ticket < ticket) {
            previous = entry;
            entry    = entry->_queue_next;
        }

        if (previous == nullptr) {
            request._queue_next = _head;
            _head               = &request;
        }
        else {
            request._queue_next   = previous->_queue_next;
            previous->_queue_next = &request;

            if (previous == _tail)
                _tail = &request;
        }
    }

    bool request_queue::park(request& request) {
        // Same ownership rule as dev::device_file's pending list: the queue
        // stores a raw request pointer with no counted reference of its own,
        // so it may only hold a lifetime-tracked operation the submitter keeps
        // alive for the queue's whole stay.
        if (!request.stable())
            return false;

        arch::interrupt_spinlock_guard guard(_lock);

        if (_count >= max_pending)
            return false;

        ++_count;

        request._executor    = current_executor();
        request._submit_root = submit_root();

        insert_locked(request);

        return true;
    }

    void request_queue::cancel(request& request) {
        arch::interrupt_spinlock_guard guard(_lock);
        io::request*                   previous = nullptr;

        for (io::request* entry = _head; entry != nullptr; entry = entry->_queue_next) {
            if (entry != &request) {
                previous = entry;

                continue;
            }

            if (previous == nullptr)
                _head = entry->_queue_next;
            else
                previous->_queue_next = entry->_queue_next;

            if (_tail == entry)
                _tail = previous;

            entry->_queue_next = nullptr;

            if (_count != 0)
                --_count;

            return;
        }
    }

    bool request_queue::drive(request& request, drive_outcome& outcome) {
        outcome = {};

        // A device that already holds the request must be allowed to finish
        // (or report its own cancellation) before the queue drops its entry:
        // abandoning an active request leaves the device's slot occupied with
        // no queue entry left to reap it.
        if (request.cancellation_requested() && request.device().owner == nullptr) {
            request.acknowledge();
            _owner.cancel(request);

            outcome.finished = true;
            outcome.failed   = true;
            outcome.error    = error_t::ecanceled;

            return true;
        }

        if (!request.begin_device()) {
            if (request.complete()) {
                outcome.finished = true;
                outcome.result   = 0;

                return true;
            }

            return false;
        }

        const long result = _owner.submit(request);

        // The device has no slot right now: keep the request queued and let
        // the readiness path drive it again once a completion frees one.
        if (result == -EBUSY && !request.complete()) {
            request.end_device();

            outcome.busy = true;

            return false;
        }

        if (result == 0 && !request.complete()) {
            request.end_device();

            // Re-arm readiness for the in-flight request.  Hardware that
            // coalesces its completion IRQ after the queue already serviced
            // the submission would otherwise leave this entry parked with no
            // later wake to reap it.
            request.wake();

            return false;
        }

        request.acknowledge();
        request.end_device();

        outcome.finished = true;

        if (request.cancellation_requested()) {
            outcome.failed = true;
            outcome.error  = error_t::ecanceled;
        }
        else if (result < 0) {
            outcome.failed = true;
            outcome.error  = error_from_errno(-result);
        }
        else {
            outcome.result = result;
        }

        return true;
    }

    bool request_queue::empty() {
        arch::interrupt_spinlock_guard guard(_lock);

        return _count == 0;
    }

    bool request_queue::full() {
        arch::interrupt_spinlock_guard guard(_lock);

        return _count >= max_pending;
    }

    bool request_queue::has_older(const request& request) {
        arch::interrupt_spinlock_guard guard(_lock);

        if (request._queue_ticket == 0)
            return false;

        for (io::request* entry = _head; entry != nullptr; entry = entry->_queue_next) {
            // Only same-direction work can block this submission in favour
            // of an older parked request.  Directions are independent
            // channels on full-duplex targets (a tty write must proceed
            // while its read is parked, or the read can never complete);
            // across directions the device's own -EBUSY plus ticket-ordered
            // reinsertion in service() still guarantee progress.
            if (entry->_queue_ticket != 0 &&
                entry->_queue_ticket < request._queue_ticket &&
                entry->direction() == request.direction() &&
                entry->device().owner == nullptr)
                return true;
        }

        return false;
    }

    void request_queue::service() {
        u32 busy_streak = 0;

        while (true) {
            io::request* entry = nullptr;

            // Keep interrupts masked from the pop through the submission or
            // queue reinsertion.  A request that the driver accepted but that
            // is not in its queue yet is invisible to every other service
            // pass; if this CPU were preempted in that window, a synchronous
            // pump (for example ext4's run_io under its interrupt-masked
            // mount lock) could spin on the occupied device slot and never
            // let the submitting task run again.
            arch::interrupt_guard gate;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                entry = _head;
                if (entry == nullptr)
                    return;

                _head = entry->_queue_next;
                if (_head == nullptr)
                    _tail = nullptr;

                entry->_queue_next = nullptr;

                --_count;
            }

            drive_outcome outcome{};

            const bool finished = drive(*entry, outcome);

            if (finished) {
                gate.unlock();

                busy_streak = 0;

                if (outcome.failed)
                    fail_request(*entry, outcome.error);
                else
                    complete_request(*entry, outcome.result);

                continue;
            }

            bool rotated = false;

            {
                arch::interrupt_spinlock_guard guard(_lock);

                // The device has no slot: this request was not started, while
                // a request already holding the device may sit behind it.
                // Rotate it to the tail and let the active request progress;
                // otherwise the blocked head is retried forever and the
                // active request is never reached.  Bound the streak so a
                // queue of only rejected requests returns to the readiness
                // path instead of spinning.
                if (outcome.busy && _head != nullptr && busy_streak < max_pending) {
                    entry->_queue_next = nullptr;
                    _tail->_queue_next = entry;
                    _tail              = entry;

                    ++_count;
                    ++busy_streak;

                    rotated = true;
                }
                else if (entry->_queue_ticket == 0) {
                    // Keep submission order: an earlier-ticket request may
                    // have parked while this entry was being driven, so
                    // reinserting blindly at the head would put the later
                    // request back in front and reintroduce the head-of-line
                    // stall.  An unticketed request keeps the historical head
                    // insertion.
                    entry->_queue_next = _head;
                    _head              = entry;

                    if (_tail == nullptr)
                        _tail = entry;

                    ++_count;
                }
                else {
                    insert_locked(*entry);
                    ++_count;
                }
            }

            // A synchronous pump can drive one queue while another ready
            // queue owns the shared device slot.  Drive the other ready
            // queues directly so the slot holder can be reaped without
            // waiting for the scheduler; completions still follow the direct
            // pump's deferral rule.
            if (outcome.busy && !in_scheduler_service() &&
                &sys::io_service_ready_direct != nullptr) {
                gate.unlock();
                sys::io_service_ready_direct(this);

                if (rotated)
                    continue;

                return;
            }

            if (rotated)
                continue;

            // The backend is not ready.  Stop here instead of immediately
            // retrying the same entry: the readiness path re-notes the file
            // and the next task tick drives the queue again.
            return;
        }
    }
} // namespace astia::io
