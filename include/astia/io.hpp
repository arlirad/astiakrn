#pragma once

#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/completion.hpp>
#include <astia/mm/kernel_mapping.hpp>
#include <astia/mm/uptr.hpp>

#if defined(__SANITIZE_THREAD__)
extern "C" void __tsan_acquire(void const*);
extern "C" void __tsan_release(void const*);
#define ASTIA_IO_TSAN_ACQUIRE(value) __tsan_acquire(value)
#define ASTIA_IO_TSAN_RELEASE(value) __tsan_release(value)
#else
#define ASTIA_IO_TSAN_ACQUIRE(value) ((void) 0)
#define ASTIA_IO_TSAN_RELEASE(value) ((void) 0)
#endif

// The async operation seam: one in-flight I/O request and the state a
// device needs to resume it.
//
// The ring engine owns submission, parking and completion; the device owns
// the bytes.  `fs::file`/`dev::device::submit()` is the single ring-facing
// entry point, and its return convention is the whole protocol:
//
//   > 0   satisfied: that many bytes moved, the operation is done
//     0   not ready: the request is parked, and the device keeps its
//         reference until the engine resumes it — *unless* the node also
//         marked the request complete, which is how a node with nothing to
//         resume reports the one outcome its return value cannot carry:
//         done, and nothing moved (a read at end of file).  See complete().
//   < 0   -errno: done with an error
//
// Ownership rule: a parked entry may keep a request only when that request's
// operation is lifetime-tracked — heap-allocated and reference-counted, which
// is what operation::heap_owned(true) declares.  The entry takes a counted
// reference through retain_for_device(); that reference keeps the operation,
// and the request descriptor embedded in it, alive after the submitting scope
// returns.  stable() reports exactly this property, so a request built from a
// stack operation (a synchronous adapter) is never retained: the device layer
// must complete it inline or cancel it and drop it before returning.  Buffers
// are the submitting engine's concern: the ring pins user pages for the whole
// flight, and a kernel caller keeps its buffer alive for the call.
//
// A request is therefore a *stable* object for its whole flight.  The engine
// builds it inside the lifetime-tracked operation and hands the same
// reference back on every resume, so a device may stash device_state (a DMA
// descriptor, a sector list, a controller tag) and expect to find it again.
// A device must identify a parked request through the reference the engine
// hands it on re-drive, never by keeping the address of the request it was
// first given: the engine may cancel and drop an untracked request as soon as
// submit() returns.  That is the property a retry-by-signature contract
// cannot offer: `read(buf, len, off)` identifies an operation only by its
// arguments, and two parked reads on the same descriptor are
// indistinguishable.
//
// stage is the device's own continuation counter.  It is 0 at first
// submission and whatever the device set before parking, so a multi-step
// operation (program the controller -> move the data -> fix up metadata)
// resumes at the right step instead of re-deriving its position from
// whatever the signature happens to expose.
//
// Nothing here blocks.  A device that parks is resumed from IRQ context; a
// device whose work depends on something else (a filesystem waiting on a
// block layer) blocks a *thread*, never the device.

namespace astia::fs {}
namespace astia::proc {
    class process;
}
namespace astia::core {
    struct task_link;
}

namespace astia::io {
    class generation final {
        public:
        u64 issue() {
            const u64 result = _next;

            _current = result;
            _next    = _next == ~u64{0} ? 1 : _next + 1;

            return result;
        }

        bool current(u64 value) const {
            return value != 0 && value == _current;
        }

        u64 value() const {
            return _current;
        }

        private:
        u64 _next    = 1;
        u64 _current = 0;
    };

    class operation;
    class request;
    class request_queue;

    /// Submission-order ticket for requests entering a device queue.
    /// Concurrent submitters can park out of order: one request may be
    /// accepted by the device while another gets -EBUSY and reaches park()
    /// first.  Ordering the queue by this ticket keeps the accepted request
    /// ahead of the backpressured one instead of letting FIFO service stall
    /// forever on the rejected head while the active request sits behind it.
    inline atomic<u64> next_device_queue_ticket{0};

    enum class direction : u8 {
        input,  // fill request.buffer() from the object
        output, // drain request.buffer() into the object
    };

    /// The asynchronous I/O submission seam.  A node that can park requests
    /// implements it; callers reach it through the owner's capability query
    /// (fs::file::as_io_target) instead of assuming every I/O object exposes
    /// the request plumbing.  Keeping the queue behind the seam lets the
    /// contract move endpoint by endpoint.
    class io_target {
        public:
        virtual ~io_target() = default;

        virtual long submit(request& value) = 0;

        virtual void cancel(request& value) = 0;

        virtual void service_ready() = 0;

        virtual request_queue& pending() = 0;
    };

    /// The process that submitted a request.  A parked request can be
    /// resumed by whatever thread happens to service device readiness, so a
    /// device that makes access decisions (a tty's foreground check) must
    /// judge this process instead of the caller.  `pid` lets the check
    /// revalidate `process` through the process registry without
    /// dereferencing a pointer whose owner may already have exited.
    struct submitter {
        proc::process* process = nullptr;
        pid_t          pid{};

        explicit operator bool() const {
            return process != nullptr;
        }
    };

    class request {
        public:
        /// Transport state owned by the hardware driver on the other side of
        /// a submission: the device object that holds the request, the park
        /// generation used to match wakeups, and whether a window device has
        /// already translated the offset.  Files that never reach a device
        /// (sockets, pipes, ttys) leave it untouched.
        struct device_state {
            void* owner          = nullptr;
            u64   generation     = 0;
            bool  offset_applied = false;
        };

        device_state& device() {
            return _device;
        }

        const device_state& device() const {
            return _device;
        }

        request(const request&)            = delete;
        request& operator=(const request&) = delete;
        request(request&&)                 = delete;
        request& operator=(request&&)      = delete;

        request() = default;

        explicit request(core::clsource& source) : _external_token(source.token()) {}

        request(core::clsource& source, void* buffer, u32 length, u64 offset,
                u64 user_data, direction direction)
            : _buffer(buffer), _length(length), _offset(offset), _user_data(user_data),
              _direction(direction), _external_token(source.token()) {}

        request(void* buffer, u32 length, u64 offset, u64 user_data, direction direction)
            : _buffer(buffer), _length(length), _offset(offset), _user_data(user_data),
              _direction(direction) {}

        void* buffer() const {
            return _buffer;
        }

        u32 length() const {
            return _length;
        }

        u64 offset() const {
            return _offset;
        }

        bool has_physical() const {
            return _has_physical;
        }

        u64 physical() const {
            return _physical;
        }

        void physical(u64 value) {
            _physical     = value;
            _has_physical = true;
        }

        /// Borrow a kernel address for this request only.  A physical request
        /// gets a fresh mapping owned by `mapping`; callers must keep that
        /// object alive only for the synchronous operation that uses `value`.
        /// The mapping must be released before the request parks.
        bool map_buffer(mm::kernel_mapping& mapping, void*& value) const {
            if (_buffer != nullptr || !_has_physical) {
                value = _buffer;

                return value != nullptr || _length == 0;
            }

            if (!mapping.map(_physical, _length)) {
                value = nullptr;

                return false;
            }

            value = mapping.mapped_address();

            return value != nullptr;
        }

        u64 user_data() const {
            return _user_data;
        }

        astia::io::direction direction() const {
            return _direction;
        }

        bool updates_position() const {
            return _updates_position;
        }

        void updates_position(bool value) {
            _updates_position = value;
        }

        /// The descriptor was opened or set O_NONBLOCK: a device that cannot
        /// accept the whole operation must report what it can take instead of
        /// parking the caller.
        bool nonblock() const {
            return _nonblock;
        }

        /// Internal block I/O issued by the block cache itself: the device
        /// must not consult that cache again for it.
        bool uncached() const {
            return _uncached;
        }

        void uncached(bool value) {
            _uncached = value;
        }

        void nonblock(bool value) {
            _nonblock = value;
        }

        bool append_reserved() const {
            return _append_reserved;
        }

        void append_reserved(bool value) {
            _append_reserved = value;
        }

        bool has_append_length() const {
            return _append_length_set;
        }

        u32 append_length() const {
            return _append_length;
        }

        void append_length(u32 value) {
            _append_length     = value;
            _append_length_set = true;
        }

        /// Concrete offset an append reservation was made at, so the
        /// operation can release the unused tail once it completes.
        u64 append_base() const {
            return _append_base;
        }

        void append_base(u64 value) {
            _append_base = value;
        }

        /// The open file description reserved a range of its shared position
        /// for this operation before the device transfer started.  The
        /// reservation travels with the request across a park so a later
        /// stretch and a short completion still settle the same range.
        bool position_reserved() const {
            return _position_reserved;
        }

        void position_reserved(bool value) {
            _position_reserved = value;
        }

        u64 position_base() const {
            return _position_base;
        }

        void position_base(u64 value) {
            _position_base = value;
        }

        u64 position_length() const {
            return _position_length;
        }

        void position_length(u64 value) {
            _position_length = value;
        }

        u64 position_serial() const {
            return _position_serial;
        }

        void position_serial(u64 value) {
            _position_serial = value;
        }

        void offset(u64 value) {
            _offset = value;
        }

        /// Device continuation point: set before parking, read on resume.
        u8 stage() const {
            return _stage;
        }

        void stage(u8 value) {
            _stage = value;
        }

        /// True when the node finished this request inline without moving
        /// anything, and there is no device to resume it: the engine's 0
        /// would otherwise read "wait for me" and the operation would stay
        /// parked forever.  This is the completion a synchronous node
        /// cannot express any other way — a read at end of file.  A node
        /// that parks leaves it clear, and a request rebuilt for the next
        /// entry starts clear again.
        bool complete() const {
            return _complete;
        }

        core::completion<i64>* completion() const {
            return _completion.get();
        }

        void completion(mm::uptr<core::completion<i64>> value) {
            _completion = static_cast<mm::uptr<core::completion<i64>>&&>(value);
        }

        void complete(bool value) {
            _complete = value;
        }

        /// Device-private, and safe to hold across a park — unlike anything
        /// on the submitting stack, which is long gone by resume time.
        /// Per-call state the submitting file attaches to this request.  The
        /// engine never inspects it; it rides along while the request is
        /// parked, so a re-drive sees the call that submitted it instead of
        /// whatever the device field holds at that moment.
        const void* call_context() const {
            return _call_context;
        }

        void call_context(const void* value) {
            _call_context = value;
        }

        /// The process that submitted this request.  It survives `stretch()`
        /// because a resumed stretch is still the same caller's operation.
        submitter owner() const {
            return _owner;
        }

        void owner(const submitter& value) {
            _owner = value;
        }

        /// True when this request's operation is lifetime-tracked: heap-owned
        /// and reference-counted, so a retained reference keeps the request
        /// descriptor alive past submit().  False for an operation built on a
        /// caller's stack, which dies with the submitting scope; a device
        /// layer must not park such a request.
        bool stable() const;

        /// Execution context that parked this request.  A queued completion
        /// only resumes inline when the servicing context matches; otherwise
        /// it is deferred so a pump holding a lock cannot re-enter code that
        /// takes the same lock on this CPU.
        void* queue_executor() const {
            return _executor;
        }

        /// Root task that submitted this request, when it was parked under an
        /// explicit task::resume().  A direct synchronous pump only resumes
        /// requests whose root matches the task it is currently driving.
        core::task_link* submit_root() const {
            return _submit_root;
        }

        void submit_root(core::task_link* value) {
            _submit_root = value;
        }

        /// Take the counted reference a parked entry needs.  Refused for an
        /// operation without a managed lifetime: incrementing its reference
        /// count would not keep it alive.  The device layer turns the refusal
        /// into -EAGAIN before the submitting scope can return.
        bool retain_for_device();

        void release_for_device();

        void stretch(void* buffer, u32 length, u64 offset) {
            _buffer                = buffer;
            _length                = length;
            _offset                = offset;
            _device.owner          = nullptr;
            _physical              = 0;
            _has_physical          = false;
            _call_context          = nullptr;
            _device.offset_applied = false;
            _complete              = false;
            _timeout_expired       = false;
            _poll_wakeup           = false;
        }

        /// A device view (a partition) translates the request into its parent
        /// address space once.  Re-drives of the same parked request must not
        /// add the base again.
        bool apply_device_offset(u64 base) {
            if (_device.offset_applied)
                return false;

            if (base > ~u64{0} - _offset)
                return false;

            _offset += base;
            _device.offset_applied = true;

            return true;
        }

        bool timeout_set() const {
            return _timeout_set;
        }

        u64 timeout_ns() const {
            return _timeout_ns;
        }

        void timeout_ns(u64 value) {
            _timeout_set = true;
            _timeout_ns  = value;
        }

        bool timeout_expired() const {
            return _timeout_expired;
        }

        void timeout_expired(bool value) {
            _timeout_expired = value;
        }

        bool poll_wakeup() const {
            return _poll_wakeup;
        }

        void poll_wakeup(bool value) {
            _poll_wakeup = value;
        }

        bool poll_interval_set() const {
            return _poll_interval_set;
        }

        u64 poll_interval_ns() const {
            return _poll_interval_ns;
        }

        void poll_interval_ns(u64 value) {
            _poll_interval_set = value != 0;
            _poll_interval_ns  = value;
        }

        void wake_handler_set(void (*handler)(void*), void* context) {
            _wake_handler = handler;
            _wake_context = context;
        }

        void wake() const {
            if (_wake_handler != nullptr)
                _wake_handler(_wake_context);
        }

        bool wake(u64 generation) const {
            if (_device.generation != generation)
                return false;

            wake();

            return true;
        }

        bool park_device();

        bool canceled() const {
            return _cancel_requested || _external_token.canceled();
        }

        bool begin_device();
        void end_device();
        void acknowledge();

        core::cltoken cancellation_token() const {
            return _external_token;
        }

        void external_token(core::cltoken token) {
            _external_token = token;
        }

        bool cancellation_requested() const {
            return canceled();
        }

        core::cancel_reason cancellation_reason() const {
            const core::cancel_reason external = _external_token.reason();

            return external != core::cancel_reason::none ? external : _cancel_reason;
        }

        bool cancel_device(bool                       = false,
                           core::cancel_reason reason = core::cancel_reason::request) {
            if (_cancel_requested)
                return false;

            _cancel_requested = true;
            _cancel_reason    = reason;

            wake();

            return true;
        }

        private:
        void*                _buffer       = nullptr;
        u32                  _length       = 0;
        u64                  _offset       = 0;
        u64                  _physical     = 0;
        u64                  _user_data    = 0;
        bool                 _has_physical = false;
        device_state         _device;
        const void*          _call_context            = nullptr;
        astia::io::direction _direction               = astia::io::direction::input;
        bool                 _nonblock                = false;
        bool                 _uncached                = false;
        bool                 _updates_position        = true;
        bool                 _append_reserved         = false;
        u32                  _append_length           = 0;
        bool                 _append_length_set       = false;
        u64                  _append_base             = 0;
        bool                 _position_reserved       = false;
        u64                  _position_base           = 0;
        u64                  _position_length         = 0;
        u64                  _position_serial         = 0;
        u8                   _stage                   = 0;
        bool                 _complete                = false;
        bool                 _timeout_set             = false;
        bool                 _timeout_expired         = false;
        u64                  _timeout_ns              = 0;
        bool                 _poll_interval_set       = false;
        u64                  _poll_interval_ns        = 0;
        bool                 _poll_wakeup             = false;
        void (*_wake_handler)(void*)                  = nullptr;
        void*                           _wake_context = nullptr;
        operation*                      _operation    = nullptr;
        mm::uptr<core::completion<i64>> _completion;
        core::cltoken                   _external_token{};
        submitter                       _owner{};
        bool                            _cancel_requested = false;
        core::cancel_reason             _cancel_reason    = core::cancel_reason::none;

        request*          _queue_next   = nullptr;
        u64               _queue_ticket = 0;
        void*             _executor     = nullptr;
        core::task_link*  _submit_root  = nullptr;

        friend class operation;
        friend class request_queue;
    };

    class operation {
        enum class state : u8 {
            owner,
            parked,
            active,
            active_completed,
            canceled,
            completed,
        };

        astia::io::request _request;
        mutable u8         _state          = static_cast<u8>(state::owner);
        u32                _refs           = 1;
        bool               _heap_owned     = false;
        bool               _owner_released = false;

        // Out of line so the optimiser never sees `delete` applied to a
        // known stack instance: an `operation` embeds this type by value and
        // only heap-allocated instances set `_heap_owned`.  Inlining the
        // destruction into those call sites makes GCC report a spurious
        // -Wfree-nonheap-object.
        [[gnu::noinline]] static void destroy(operation* target) {
            delete target;
        }

        void release_ref() {
            if (astia::atomic_ref<u32>(_refs).sub_fetch(
                    1u, astia::memory_order::acq_rel) == 0 &&
                _heap_owned)
                destroy(this);
        }

        friend class request;

        public:
        /// Declare this operation lifetime-tracked: it is heap-allocated, and
        /// the last counted reference frees it.  Set once, immediately after
        /// allocation and before the request is published to any engine.
        void heap_owned(bool value) {
            _heap_owned = value;
        }

        /// True when a retained reference really owns this operation.  A
        /// stack operation has no managed lifetime: its reference count must
        /// never be used as a keep-alive.
        bool lifetime_tracked() const {
            return _heap_owned;
        }

        bool retain_for_device() {
            if (_request._operation != this || !_heap_owned)
                return false;

            astia::atomic_ref<u32>(_refs).add_fetch(1u, astia::memory_order::acq_rel);

            return true;
        }

        void release_for_device() {
            release_ref();
        }

        void release_owner() {
            bool expected = false;

            if (!astia::atomic_ref<bool>(_owner_released)
                     .compare_exchange_strong(expected, true,
                                              astia::memory_order::acq_rel,
                                              astia::memory_order::acquire))
                return;

            const auto observed = static_cast<state>(
                astia::atomic_ref<u8>(_state).load(astia::memory_order::acquire));

            if (observed == state::parked || observed == state::active ||
                observed == state::active_completed)
                request().cancel_device(true, core::cancel_reason::owner);

            release_ref();
        }

        operation() {
            _request._operation = this;
        }

        operation(void* buffer, u32 length, u64 offset, direction direction,
                  mm::uptr<core::completion<i64>> completion = {},
                  core::cltoken                   token      = {})
            : _request(buffer, length, offset, 0, direction) {
            _request._operation = this;

            _request.external_token(token);
            _request.completion(
                static_cast<mm::uptr<core::completion<i64>>&&>(completion));
        }

        operation(void* buffer, u32 length, u64 offset, u64 user_data,
                  direction direction, mm::uptr<core::completion<i64>> completion = {},
                  core::cltoken token = {})
            : _request(buffer, length, offset, user_data, direction) {
            _request._operation = this;

            _request.external_token(token);
            _request.completion(
                static_cast<mm::uptr<core::completion<i64>>&&>(completion));
        }

        operation(const operation&)            = delete;
        operation& operator=(const operation&) = delete;

        ~operation() {
            release_owner();
        }

        astia::io::request& request() {
            return _request;
        }

        const astia::io::request& request() const {
            return _request;
        }

        void reset(void* buffer, u32 length, u64 offset, u64 user_data,
                   direction direction) {
            release_owner();
            _request.stretch(buffer, length, offset);

            _request._user_data         = user_data;
            _request._direction         = direction;
            _request._device            = {};
            _request._queue_ticket      = 0;
            _request._executor          = nullptr;
            _request._submit_root       = nullptr;
            _request._stage             = 0;
            _request._timeout_set       = false;
            _request._timeout_ns        = 0;
            _request._poll_interval_set = false;
            _request._poll_interval_ns  = 0;
            _request._uncached          = false;
            _request._updates_position  = true;
            _request._append_reserved   = false;
            _request._append_length     = 0;
            _request._append_length_set = false;
            _request._append_base       = 0;
            _request._position_reserved = false;
            _request._position_base     = 0;
            _request._position_length   = 0;
            _request._position_serial   = 0;

            mm::uptr<core::completion<i64>> completion;

            _request.completion(
                static_cast<mm::uptr<core::completion<i64>>&&>(completion));

            _request._operation = this;

            astia::atomic_ref<u32>(_refs).store(1u, astia::memory_order::release);
            astia::atomic_ref<bool>(_owner_released)
                .store(false, astia::memory_order::release);
            astia::atomic_ref<u8>(_state).store(static_cast<u8>(state::owner),
                                                astia::memory_order::release);
        }

        bool park_device() {
            u8 expected = static_cast<u8>(state::owner);

            if (!astia::atomic_ref<u8>(_state).compare_exchange_strong(
                    expected, static_cast<u8>(state::parked),
                    astia::memory_order::acq_rel, astia::memory_order::acquire))
                return false;

            astia::atomic_ref<u32>(_refs).add_fetch(1u, astia::memory_order::acq_rel);

            _request._queue_ticket =
                next_device_queue_ticket.fetch_add(1, astia::memory_order::relaxed) + 1;

            return true;
        }

        bool canceled() const {
            return static_cast<state>(astia::atomic_ref<u8>(_state).load(
                       astia::memory_order::acquire)) == state::canceled;
        }

        bool begin_device() {
            u8 expected = static_cast<u8>(state::parked);

            return astia::atomic_ref<u8>(_state).compare_exchange_strong(
                expected, static_cast<u8>(state::active), astia::memory_order::acq_rel,
                astia::memory_order::acquire);
        }

        void end_device() {
            u8 expected = static_cast<u8>(state::active);

            if (astia::atomic_ref<u8>(_state).compare_exchange_strong(
                    expected, static_cast<u8>(state::parked),
                    astia::memory_order::release, astia::memory_order::acquire))
                return;

            if (expected == static_cast<u8>(state::active_completed)) {
                u8 completed = static_cast<u8>(state::active_completed);

                if (astia::atomic_ref<u8>(_state).compare_exchange_strong(
                        completed, static_cast<u8>(state::completed),
                        astia::memory_order::release, astia::memory_order::acquire))
                    release_ref();
            }
        }

        void acknowledge() {
            u8 observed =
                astia::atomic_ref<u8>(_state).load(astia::memory_order::acquire);

            while (true) {
                const auto current = static_cast<state>(observed);

                if (current == state::completed || current == state::owner ||
                    current == state::active_completed)
                    return;

                if (current == state::active) {
                    u8 expected = static_cast<u8>(state::active);

                    if (astia::atomic_ref<u8>(_state).compare_exchange_strong(
                            expected, static_cast<u8>(state::active_completed),
                            astia::memory_order::acq_rel, astia::memory_order::acquire))
                        return;

                    observed = expected;

                    continue;
                }

                if (astia::atomic_ref<u8>(_state).compare_exchange_strong(
                        observed, static_cast<u8>(state::completed),
                        astia::memory_order::acq_rel, astia::memory_order::acquire)) {
                    release_ref();

                    return;
                }
            }
        }
    };

    inline bool request::park_device() {
        return _operation != nullptr && _operation->park_device();
    }

    inline bool request::stable() const {
        return _operation != nullptr && _operation->lifetime_tracked();
    }

    inline bool request::retain_for_device() {
        return _operation != nullptr && _operation->retain_for_device();
    }

    inline void request::release_for_device() {
        if (_operation != nullptr)
            _operation->release_for_device();
    }

    inline bool request::begin_device() {
        return _operation != nullptr && _operation->begin_device();
    }

    inline void request::end_device() {
        if (_operation != nullptr)
            _operation->end_device();
    }

    inline void request::acknowledge() {
        if (_operation != nullptr)
            _operation->acknowledge();
    }
} // namespace astia::io

#undef ASTIA_IO_TSAN_ACQUIRE
#undef ASTIA_IO_TSAN_RELEASE
