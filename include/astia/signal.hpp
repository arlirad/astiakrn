#pragma once

#include <astia/api/signal.h>
#include <astia/common.hpp>

namespace astia {
    /// POSIX signal numbers shared by the kernel and userspace ABI.
    enum class signal_number : u8 {
        hup    = 1,
        int_   = 2,
        quit   = 3,
        ill    = 4,
        trap   = 5,
        abrt   = 6,
        bus    = 7,
        fpe    = 8,
        kill   = 9,
        usr1   = 10,
        segv   = 11,
        usr2   = 12,
        pipe   = 13,
        alrm   = 14,
        term   = 15,
        aio    = 16,
        chld   = 17,
        cont   = 18,
        stop   = 19,
        tstp   = 20,
        ttin   = 21,
        ttou   = 22,
        urg    = 23,
        xcpu   = 24,
        xfsz   = 25,
        vtalrm = 26,
        prof   = 27,
        winch  = 28,
        io     = 29,
        pwr    = 30,
        sys    = 31,
        rtmin  = ASTIA_SIGRTMIN,
        rtmax  = ASTIA_SIGRTMAX,
    };

    inline constexpr u32 signal_count = 32;
    /// Realtime signals live in ASTIA_SIGRTMIN..ASTIA_SIGRTMAX; the classic
    /// bitmask cannot name them, so they carry a parallel range-indexed mask.
    inline constexpr u8  sigrtmin        = ASTIA_SIGRTMIN;
    inline constexpr u8  sigrtmax        = ASTIA_SIGRTMAX;
    inline constexpr u32 rt_signal_count = ASTIA_SIGRT_COUNT;
    using signal_mask                    = u32;
    using rt_signal_mask                 = u32;
    using signal_handler                 = void (*)(int);

    struct signal_info {
        i32 signo       = 0;
        i32 errno_value = 0;
        i32 code        = 0;
        i32 pid         = 0;
        u32 uid         = 0;
        i32 status      = 0;
        u64 addr        = 0;
        /// sigqueue payload; zero for every non-queued source.
        u64 value = 0;
    };

    enum class signal_mask_operation : u8 {
        block,
        unblock,
        setmask,
    };

    constexpr bool valid_signal_mask_operation(signal_mask_operation operation) {
        switch (operation) {
        case signal_mask_operation::block:
        case signal_mask_operation::unblock:
        case signal_mask_operation::setmask:
            return true;
        }

        return false;
    }

    constexpr bool valid_signal_mask_operation(i64 raw) {
        return raw == static_cast<i64>(signal_mask_operation::block) ||
               raw == static_cast<i64>(signal_mask_operation::unblock) ||
               raw == static_cast<i64>(signal_mask_operation::setmask);
    }

    enum class signal_action : u8 {
        default_action,
        ignore,
        handler,
    };

    enum class signal_default : u8 {
        ignore,
        terminate,
        core,
        stop,
        continue_ = 5,
    };

    struct signal_disposition {
        signal_action  action   = signal_action::default_action;
        signal_handler handler  = nullptr;
        u64            restorer = 0;
        signal_mask    mask     = 0;
        rt_signal_mask rt_mask  = 0;
        u32            flags    = 0;
    };

    constexpr bool is_rt_signal(signal_number signal) {
        const u8 value = static_cast<u8>(signal);

        return value >= sigrtmin && value <= sigrtmax;
    }

    constexpr bool valid_signal(signal_number signal) {
        const u8 value = static_cast<u8>(signal);

        return (value > 0 && value < signal_count) || is_rt_signal(signal);
    }

    constexpr signal_mask signal_bit(signal_number signal) {
        return valid_signal(signal) && !is_rt_signal(signal)
                   ? (signal_mask{1} << static_cast<u8>(signal))
                   : 0;
    }

    /// The realtime half of a set: bit n names signal sigrtmin + n.
    constexpr rt_signal_mask rt_signal_bit(signal_number signal) {
        return is_rt_signal(signal)
                   ? (rt_signal_mask{1} << (static_cast<u8>(signal) - sigrtmin))
                   : 0;
    }

    constexpr rt_signal_mask rt_signal_mask_all =
        (rt_signal_mask{1} << rt_signal_count) - 1;

    constexpr signal_number rt_signal(u32 index) {
        return static_cast<signal_number>(static_cast<u8>(sigrtmin + index));
    }

    /// Lowest-numbered signal in a realtime pending set, or 0 when empty.
    constexpr signal_number lowest_rt_signal(rt_signal_mask mask) {
        for (u32 index = 0; index < rt_signal_count; ++index) {
            if ((mask & (rt_signal_mask{1} << index)) != 0)
                return rt_signal(index);
        }

        return static_cast<signal_number>(0);
    }

    constexpr bool is_uncatchable(signal_number signal) {
        return signal == signal_number::kill || signal == signal_number::stop;
    }

    /// A fault is synchronous, so a blocked fault signal cannot wait for an
    /// unblock the way a sent signal does: POSIX takes its default action
    /// instead.  The automatic mask blocks a signal while its own handler
    /// runs, which is what bounds a handler that faults again - the second
    /// fault terminates the process rather than re-entering the handler.
    /// An ignored or defaulted fault signal is fatal regardless of the mask.
    ///
    /// SA_NODEFER omits the automatic mask, so a faulting handler can
    /// re-enter itself; `nested_deliveries` is the number of fault handler
    /// frames already active on the thread.  Past the bound below the fault
    /// takes the default action too, so a handler that always faults dies
    /// predictably instead of exhausting the user stack.  Linux has no such
    /// bound (its recursion ends when the stack fault is fatal); the first
    /// re-entries are the same, only the tail is capped.
    inline constexpr u32 max_nested_fault_deliveries = 3;

    constexpr bool fault_takes_default_action(signal_disposition disposition,
                                              signal_mask blocked, signal_number signal,
                                              u32 nested_deliveries = 0) {
        return disposition.action != signal_action::handler ||
               (blocked & signal_bit(signal)) != 0 ||
               nested_deliveries >= max_nested_fault_deliveries;
    }

    /// Kernel-side record of the handler frames a thread entered and has not
    /// left through sigreturn yet, each with the fault-nesting depth the
    /// kernel knew when it pushed the frame.  The saved context lives in user
    /// memory and its fault marker is user-writable, so sigreturn must not
    /// decide from that marker whether to release a fault slot: it restores
    /// the depth recorded here for the exact frame being resumed.  A fault
    /// frame records the depth *after* its own delivery, so resuming it can
    /// never undo the bound it was entered under; an ordinary frame records
    /// the depth it was entered at, so returning from it leaves the fault
    /// frames below untouched.
    class signal_frame_records {
        public:
        /// Deep enough for the bounded fault chain plus ordinary signals
        /// nested inside it.  On overflow the record stops updating the
        /// depth: that can only keep fault frames counted longer, never
        /// release one early.
        static constexpr u32 capacity = 8;

        u32 fault_depth() const {
            return _fault_depth;
        }

        void enter(u64 context, bool fault, rt_signal_mask rt_blocked = 0) {
            if (fault)
                ++_fault_depth;

            if (_count == capacity) {
                _overflow = true;

                return;
            }

            _frames[_count++] = {context, _fault_depth, rt_blocked};
        }

        /// Resume the record for `context`.  When the frame is still tracked,
        /// `restored_rt_blocked` receives the realtime mask that was blocked
        /// when it was entered (the arch context only carries the classic
        /// half).  Returns false when the frame was never tracked or the
        /// record overflowed, in which case nothing is restored.
        bool leave(u64 context, rt_signal_mask* restored_rt_blocked) {
            if (_overflow)
                return false;

            for (u32 index = _count; index > 0; --index) {
                if (_frames[index - 1].context != context)
                    continue;

                if (restored_rt_blocked != nullptr)
                    *restored_rt_blocked = _frames[index - 1].rt_blocked;

                _fault_depth = _frames[index - 1].saved_fault_depth;
                _count       = index - 1;

                return true;
            }

            return false;
        }

        void leave(u64 context) {
            (void) leave(context, nullptr);
        }

        void reset() {
            _fault_depth = 0;
            _count       = 0;
            _overflow    = false;
        }

        private:
        struct frame {
            u64            context           = 0;
            u32            saved_fault_depth = 0;
            rt_signal_mask rt_blocked        = 0;
        };

        frame _frames[capacity]{};
        u32   _count       = 0;
        u32   _fault_depth = 0;
        bool  _overflow    = false;
    };

    constexpr signal_default default_action(signal_number signal) {
        // The realtime range terminates by default; only the two range
        // markers are enumerators, and every other rt value falls through
        // to the final return.
        switch (signal) {
        case signal_number::chld:
        case signal_number::cont:
        case signal_number::urg:
        case signal_number::winch:
        case signal_number::aio:
        case signal_number::io:
            return signal_default::ignore;
        case signal_number::stop:
        case signal_number::tstp:
        case signal_number::ttin:
        case signal_number::ttou:
            return signal_default::stop;
        case signal_number::quit:
        case signal_number::ill:
        case signal_number::abrt:
        case signal_number::bus:
        case signal_number::fpe:
        case signal_number::segv:
        case signal_number::sys:
            return signal_default::core;
        case signal_number::hup:
        case signal_number::int_:
        case signal_number::trap:
        case signal_number::kill:
        case signal_number::usr1:
        case signal_number::usr2:
        case signal_number::pipe:
        case signal_number::alrm:
        case signal_number::term:
        case signal_number::xcpu:
        case signal_number::xfsz:
        case signal_number::vtalrm:
        case signal_number::prof:
        case signal_number::pwr:
        case signal_number::rtmin:
        case signal_number::rtmax:
            return signal_default::terminate;
        }

        return signal_default::terminate;
    }
} // namespace astia
