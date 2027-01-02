#pragma once

#include <astia/api/signal.h>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/resource_limits.hpp>
#include <astia/signal.hpp>

#if defined(ASTIA_SIGNAL_HOST_TEST)
namespace astia {
    using signal_lock_guard = astia::core::spinlock_guard;
} // namespace astia
#else
#include <astia/arch/cpu.hpp>
namespace astia {
    using signal_lock_guard = astia::arch::interrupt_spinlock_guard;
} // namespace astia
#endif

namespace astia {
    constexpr bool reaps_children(const signal_disposition& disposition) {
        return disposition.action == signal_action::ignore ||
               (disposition.flags & ASTIA_SA_NOCLDWAIT) != 0;
    }

    static_assert(ASTIA_SIGQUEUE_MAX == resource_limits::queue::queued_signals,
                  "the published sigqueue limit must match the kernel queue");

    /// Kernel-owned pending signal, mask, and disposition state.
    ///
    /// Classic signals keep the one-bit/one-record model (a later send
    /// replaces the earlier metadata).  Realtime signals queue: each send
    /// appends an instance with its own payload, and a take removes the
    /// lowest-numbered signal's oldest instance.  Dispositions are indexed by
    /// the raw signal number for both namespaces.
    class signal_state {
        public:
        static constexpr u32 queued_capacity = resource_limits::queue::queued_signals;
        static constexpr u32 slot_count      = static_cast<u32>(sigrtmax) + 1;

        bool send(signal_number signal, signal_info info = {}) {
            if (!valid_signal(signal))
                return false;

            signal_lock_guard guard(_lock);

            return send_locked(signal, info);
        }

        bool send_pending(signal_number signal, signal_info info = {}) {
            if (!valid_signal(signal))
                return false;

            signal_lock_guard guard(_lock);

            return queue_locked(signal, info);
        }

        signal_number take_unblocked(signal_disposition* observed = nullptr,
                                     signal_info*        info     = nullptr) {
            signal_lock_guard guard(_lock);

            return take_unblocked_locked(_blocked, _rt_blocked, observed, info);
        }

        signal_number take_unblocked_for(signal_mask         blocked,
                                         signal_disposition* observed = nullptr,
                                         signal_info*        info     = nullptr) {
            signal_lock_guard guard(_lock);

            return take_unblocked_locked(blocked, _rt_blocked, observed, info);
        }

        /// Take the lowest unblocked signal, with the realtime half of the
        /// blocking set supplied separately (a thread's mask applied to a
        /// process-directed send).
        signal_number take_unblocked_for(signal_mask blocked, rt_signal_mask rt_blocked,
                                         signal_disposition* observed,
                                         signal_info*        info) {
            signal_lock_guard guard(_lock);

            return take_unblocked_locked(blocked, rt_blocked, observed, info);
        }

        signal_number take_matching(signal_mask mask, signal_info* info = nullptr) {
            signal_lock_guard guard(_lock);

            return take_matching_locked(mask, 0, info);
        }

        signal_number take_matching(signal_mask mask, rt_signal_mask rt_mask,
                                    signal_info* info = nullptr) {
            signal_lock_guard guard(_lock);

            return take_matching_locked(mask, rt_mask, info);
        }

        bool has_pending_for(signal_mask mask) const {
            signal_lock_guard guard(_lock);

            return (_pending & mask) != 0;
        }

        bool has_pending_for(signal_mask mask, rt_signal_mask rt_mask) const {
            signal_lock_guard guard(_lock);

            return (_pending & mask) != 0 || (_rt_pending & rt_mask) != 0;
        }

        bool has_rt_pending_for(rt_signal_mask mask) const {
            signal_lock_guard guard(_lock);

            return (_rt_pending & mask) != 0;
        }

        void block(signal_mask mask) {
            signal_lock_guard guard(_lock);

            _blocked |= mask;
            _blocked &=
                ~(signal_bit(signal_number::kill) | signal_bit(signal_number::stop));
        }

        void unblock(signal_mask mask) {
            signal_lock_guard guard(_lock);

            _blocked &= ~mask;
        }

        void set_blocked(signal_mask mask) {
            signal_lock_guard guard(_lock);

            _blocked = mask & ~(signal_bit(signal_number::kill) |
                                signal_bit(signal_number::stop));
        }

        /// Realtime half of block/unblock/set_blocked.  SIGKILL and SIGSTOP
        /// cannot be blocked, but they are not realtime numbers, so the
        /// realtime mask needs no uncatchable carve-out.
        void block_rt(rt_signal_mask mask) {
            signal_lock_guard guard(_lock);

            _rt_blocked |= mask & rt_signal_mask_all;
        }

        void unblock_rt(rt_signal_mask mask) {
            signal_lock_guard guard(_lock);

            _rt_blocked &= ~mask;
        }

        void set_rt_blocked(rt_signal_mask mask) {
            signal_lock_guard guard(_lock);

            _rt_blocked = mask & rt_signal_mask_all;
        }

        signal_mask blocked() const {
            signal_lock_guard guard(_lock);

            return _blocked;
        }

        rt_signal_mask rt_blocked() const {
            signal_lock_guard guard(_lock);

            return _rt_blocked;
        }

        signal_mask pending() const {
            signal_lock_guard guard(_lock);

            return _pending;
        }

        rt_signal_mask rt_pending() const {
            signal_lock_guard guard(_lock);

            return _rt_pending;
        }

        signal_disposition disposition(signal_number signal) const {
            signal_lock_guard guard(_lock);

            return valid_signal(signal) ? _dispositions[static_cast<u8>(signal)]
                                        : signal_disposition{};
        }

        bool legacy_abi() const {
            signal_lock_guard guard(_lock);

            return _legacy_abi;
        }

        void set_legacy_abi() {
            signal_lock_guard guard(_lock);

            _legacy_abi = true;
        }

        void inherit_dispositions_from(const signal_state& source) {
            signal_disposition inherited[slot_count]{};

            bool               legacy_abi = false;

            {
                signal_lock_guard guard(source._lock);

                for (u32 value = 0; value < slot_count; ++value) {
                    inherited[value] = source._dispositions[value];
                }

                legacy_abi = source._legacy_abi;
            }

            {
                signal_lock_guard guard(_lock);

                for (u32 value = 0; value < slot_count; ++value) {
                    _dispositions[value] = inherited[value];
                }

                _legacy_abi = legacy_abi;
            }
        }

        void reset_caught_for_exec() {
            signal_lock_guard guard(_lock);

            for (u32 value = 1; value < slot_count; ++value) {
                if (!valid_signal(static_cast<signal_number>(value)))
                    continue;

                if (_dispositions[value].action == signal_action::handler)
                    _dispositions[value] = {};
            }
        }

        bool disposition(signal_number signal, signal_disposition value) {
            if (!valid_signal(signal) || is_uncatchable(signal))
                return false;

            signal_lock_guard guard(_lock);

            store_disposition_locked(signal, value);

            return true;
        }

        /// Read and optionally replace a disposition as one state transition.
        /// The caller must do any user-memory validation before calling this.
        bool change_disposition(signal_number signal, signal_disposition value,
                                signal_disposition* old = nullptr) {
            if (!valid_signal(signal) || is_uncatchable(signal))
                return false;

            signal_lock_guard guard(_lock);

            if (old != nullptr)
                *old = _dispositions[static_cast<u8>(signal)];

            store_disposition_locked(signal, value);

            return true;
        }

        /// Drop every pending instance of one signal without touching the
        /// disposition.  Pending state and dispositions share one lock, so a
        /// discard cannot interleave with a send.
        void discard_pending(signal_number signal) {
            if (!valid_signal(signal))
                return;

            signal_lock_guard guard(_lock);

            discard_pending_locked(signal);
        }

        bool has_unblocked_pending() const {
            signal_lock_guard guard(_lock);

            return (_pending & ~_blocked) != 0 || (_rt_pending & ~_rt_blocked) != 0;
        }

        bool has_unblocked_interrupting() const {
            return has_unblocked_interrupting_for(blocked(), rt_blocked());
        }

        bool has_unblocked_interrupting_for(signal_mask blocked) const {
            return has_unblocked_interrupting_for(blocked, rt_blocked());
        }

        bool has_unblocked_interrupting_for(signal_mask    blocked,
                                            rt_signal_mask rt_blocked) const {
            signal_lock_guard guard(_lock);

            return has_unblocked_interrupting_locked(blocked, rt_blocked);
        }

        /// Signals that end an interruptible wait with -EINTR.  A caught
        /// signal carrying SA_RESTART does not, and neither does one whose
        /// action (explicit or default) is to ignore it.
        bool has_unblocked_eintr_for(signal_mask blocked) const {
            return has_unblocked_eintr_for(blocked, rt_blocked());
        }

        bool has_unblocked_eintr_for(signal_mask    blocked,
                                     rt_signal_mask rt_blocked) const {
            signal_lock_guard guard(_lock);
            const signal_mask available = _pending & ~blocked;

            for (u8 value = 1; value < signal_count; ++value) {
                if ((available & (signal_mask{1} << value)) == 0)
                    continue;

                const auto signal      = static_cast<signal_number>(value);
                const auto disposition = _dispositions[value];

                if (disposition.action == signal_action::ignore)
                    continue;

                if (disposition.action == signal_action::handler) {
                    if ((disposition.flags & ASTIA_SA_RESTART) != 0)
                        continue;

                    return true;
                }

                if (default_action(signal) != signal_default::ignore)
                    return true;
            }

            const rt_signal_mask rt_available = _rt_pending & ~rt_blocked;

            for (u32 index = 0; index < rt_signal_count; ++index) {
                if ((rt_available & (rt_signal_mask{1} << index)) == 0)
                    continue;

                const auto signal      = rt_signal(index);
                const auto disposition = _dispositions[static_cast<u8>(signal)];

                if (disposition.action == signal_action::ignore)
                    continue;

                if (disposition.action == signal_action::handler) {
                    if ((disposition.flags & ASTIA_SA_RESTART) != 0)
                        continue;

                    return true;
                }

                if (default_action(signal) != signal_default::ignore)
                    return true;
            }

            return false;
        }

        signal_number pending_fatal_default_for(signal_mask blocked) const {
            return pending_fatal_default_for(blocked, rt_blocked());
        }

        signal_number pending_fatal_default_for(signal_mask    blocked,
                                                rt_signal_mask rt_blocked) const {
            signal_lock_guard guard(_lock);
            const signal_mask available = _pending & ~blocked;

            for (u8 value = 1; value < signal_count; ++value) {
                if ((available & (signal_mask{1} << value)) == 0 ||
                    _dispositions[value].action != signal_action::default_action)
                    continue;

                const auto signal = static_cast<signal_number>(value);
                const auto action = default_action(signal);

                if (action == signal_default::terminate || action == signal_default::core)
                    return signal;
            }

            const rt_signal_mask rt_available = _rt_pending & ~rt_blocked;

            for (u32 index = 0; index < rt_signal_count; ++index) {
                if ((rt_available & (rt_signal_mask{1} << index)) == 0)
                    continue;

                const auto signal = rt_signal(index);

                if (_dispositions[static_cast<u8>(signal)].action !=
                    signal_action::default_action)
                    continue;

                const auto action = default_action(signal);

                if (action == signal_default::terminate || action == signal_default::core)
                    return signal;
            }

            return static_cast<signal_number>(0);
        }

        private:
        struct queued_signal {
            signal_number signal = {};
            signal_info   info{};
        };

        /// Caller holds the lock.
        bool send_locked(signal_number signal, signal_info info) {
            // SIGCHLD's default disposition is "ignore", but its pending
            // notification is still required to interrupt sigsuspend and
            // let a parent drain waitpid().  Ignoring the bit here leaves a
            // shell asleep after a child exits.
            if (signal != signal_number::chld && !is_uncatchable(signal) &&
                _dispositions[static_cast<u8>(signal)].action == signal_action::ignore)
                return true;

            return queue_locked(signal, info);
        }

        /// Caller holds the lock.  Append a pending instance: classic signals
        /// coalesce into the bit plus record, realtime signals into the queue.
        bool queue_locked(signal_number signal, signal_info info) {
            info.signo = static_cast<i32>(signal);

            if (!is_rt_signal(signal)) {
                _pending |= signal_bit(signal);
                _infos[static_cast<u8>(signal)] = info;

                return true;
            }

            if (_rt_queue_count == queued_capacity)
                return false;

            _rt_queue[_rt_queue_count++] = {signal, info};
            _rt_pending |= rt_signal_bit(signal);

            return true;
        }

        /// Caller holds the lock.  Classic signals outrank every realtime
        /// number because their numbers are lower; within the realtime range
        /// the lowest number wins and equal numbers stay FIFO.
        signal_number take_unblocked_locked(signal_mask         blocked,
                                            rt_signal_mask      rt_blocked,
                                            signal_disposition* observed,
                                            signal_info*        info) {
            const signal_mask available = _pending & ~blocked;
            if (available != 0) {
                for (u8 value = 1; value < signal_count; ++value) {
                    if ((available & (signal_mask{1} << value)) == 0)
                        continue;

                    _pending &= ~(signal_mask{1} << value);

                    if (observed != nullptr)
                        *observed = _dispositions[value];

                    if (info != nullptr)
                        *info = _infos[value];

                    return static_cast<signal_number>(value);
                }
            }

            return take_rt_locked(_rt_pending & ~rt_blocked, observed, info);
        }

        /// Caller holds the lock.
        signal_number take_matching_locked(signal_mask mask, rt_signal_mask rt_mask,
                                           signal_info* info) {
            const signal_mask available = _pending & mask;

            for (u8 value = 1; value < signal_count && available != 0; ++value) {
                if ((available & (signal_mask{1} << value)) == 0)
                    continue;

                _pending &= ~(signal_mask{1} << value);

                if (info != nullptr)
                    *info = _infos[value];

                return static_cast<signal_number>(value);
            }

            return take_rt_locked(_rt_pending & rt_mask, nullptr, info);
        }

        /// Caller holds the lock.  Remove the oldest queued instance of the
        /// lowest pending number in `available`.
        signal_number take_rt_locked(rt_signal_mask      available,
                                     signal_disposition* observed, signal_info* info) {
            const signal_number signal = lowest_rt_signal(available);

            if (!valid_signal(signal))
                return static_cast<signal_number>(0);

            for (u32 index = 0; index < _rt_queue_count; ++index) {
                if (_rt_queue[index].signal != signal)
                    continue;

                if (info != nullptr)
                    *info = _rt_queue[index].info;

                if (observed != nullptr)
                    *observed = _dispositions[static_cast<u8>(signal)];

                for (u32 next = index + 1; next < _rt_queue_count; ++next) {
                    _rt_queue[next - 1] = _rt_queue[next];
                }

                --_rt_queue_count;

                recompute_rt_pending_locked();

                return signal;
            }

            return static_cast<signal_number>(0);
        }

        /// Caller holds the lock.
        void recompute_rt_pending_locked() {
            _rt_pending = 0;

            for (u32 index = 0; index < _rt_queue_count; ++index) {
                _rt_pending |= rt_signal_bit(_rt_queue[index].signal);
            }
        }

        /// Caller holds the lock.
        bool has_unblocked_interrupting_locked(signal_mask    blocked,
                                               rt_signal_mask rt_blocked) const {
            const signal_mask available = _pending & ~blocked;

            for (u8 value = 1; value < signal_count; ++value) {
                if ((available & (signal_mask{1} << value)) == 0)
                    continue;

                const auto signal      = static_cast<signal_number>(value);
                const auto disposition = _dispositions[value];

                if (disposition.action == signal_action::ignore ||
                    (disposition.action == signal_action::default_action &&
                     default_action(signal) == signal_default::ignore))
                    continue;

                return true;
            }

            const rt_signal_mask rt_available = _rt_pending & ~rt_blocked;

            for (u32 index = 0; index < rt_signal_count; ++index) {
                if ((rt_available & (rt_signal_mask{1} << index)) == 0)
                    continue;

                const auto signal      = rt_signal(index);
                const auto disposition = _dispositions[static_cast<u8>(signal)];

                if (disposition.action == signal_action::ignore ||
                    (disposition.action == signal_action::default_action &&
                     default_action(signal) == signal_default::ignore))
                    continue;

                return true;
            }

            return false;
        }

        /// Caller holds the lock.  POSIX requires pending instances of a
        /// signal to be discarded the moment its disposition becomes
        /// SIG_IGN; SIG_DFL and handlers leave the queue untouched.
        void store_disposition_locked(signal_number signal, signal_disposition value) {
            _dispositions[static_cast<u8>(signal)] = value;

            if (value.action == signal_action::ignore)
                discard_pending_locked(signal);
        }

        /// Caller holds the lock.  A classic signal has one bit and one
        /// siginfo slot; a realtime signal drops every queued instance.
        void discard_pending_locked(signal_number signal) {
            const auto slot = static_cast<u8>(signal);

            if (!is_rt_signal(signal)) {
                _pending &= ~signal_bit(signal);
                _infos[slot] = {};

                return;
            }

            u32 kept = 0;

            for (u32 index = 0; index < _rt_queue_count; ++index) {
                if (_rt_queue[index].signal != signal)
                    _rt_queue[kept++] = _rt_queue[index];
            }

            _rt_queue_count = kept;

            recompute_rt_pending_locked();
        }

        signal_disposition     _dispositions[slot_count]{};
        signal_info            _infos[signal_count]{};
        queued_signal          _rt_queue[queued_capacity]{};
        u32                    _rt_queue_count = 0;
        signal_mask            _pending        = 0;
        signal_mask            _blocked        = 0;
        rt_signal_mask         _rt_pending     = 0;
        rt_signal_mask         _rt_blocked     = 0;
        bool                   _legacy_abi     = false;
        mutable core::spinlock _lock{};
    };
} // namespace astia
