#include <astia/arch/spinlock_guard.hpp>
#include <astia/fs.hpp>
#include <astia/io/request_queue.hpp>
#include <astia/mapping.hpp>

namespace astia::io {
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

        request._queue_next = nullptr;

        if (_tail == nullptr)
            _head = &request;
        else
            _tail->_queue_next = &request;

        _tail = &request;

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

    bool request_queue::drive(request& request) {
        if (request.cancellation_requested()) {
            request.acknowledge();
            _owner.cancel(request);

            if (request.completion() != nullptr)
                request.completion()->fail(error_t::ecanceled);

            return true;
        }

        if (!request.begin_device()) {
            if (request.complete()) {
                if (request.completion() != nullptr)
                    request.completion()->complete(0);

                return true;
            }

            return false;
        }

        const long result = _owner.submit(request);

        // The device has no slot right now: keep the request queued and let
        // the readiness path drive it again once a completion frees one.
        if (result == -EBUSY && !request.complete()) {
            request.end_device();

            return false;
        }

        if (result == 0 && !request.complete()) {
            request.end_device();

            return false;
        }

        request.acknowledge();
        request.end_device();

        if (request.completion() != nullptr) {
            if (result < 0)
                request.completion()->fail(error_from_errno(-result));
            else
                request.completion()->complete(result);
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

    void request_queue::service() {
        while (true) {
            io::request* entry = nullptr;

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

            if (drive(*entry))
                continue;

            arch::interrupt_spinlock_guard guard(_lock);

            // Keep FIFO order: a request that is not ready stays at the
            // head, not the tail.  Otherwise every idle poll would rotate
            // the queue and reorder completions.
            entry->_queue_next = _head;
            _head              = entry;

            if (_tail == nullptr)
                _tail = entry;

            ++_count;

            // The backend is not ready.  Stop here instead of immediately
            // retrying the same entry: the device notes the file when it
            // becomes ready and the next service pass drives the queue.
            return;
        }
    }
} // namespace astia::io
