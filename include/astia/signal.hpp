#pragma once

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
    };

    inline constexpr u32 signal_count = 32;
    using signal_mask                 = u32;
    using signal_handler              = void (*)(int);

    struct signal_info {
        i32 signo       = 0;
        i32 errno_value = 0;
        i32 code        = 0;
        i32 pid         = 0;
        u32 uid         = 0;
        i32 status      = 0;
        u64 addr        = 0;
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
        u32            flags    = 0;
    };

    constexpr bool valid_signal(signal_number signal) {
        const u8 value = static_cast<u8>(signal);

        return value > 0 && value < signal_count;
    }

    constexpr signal_mask signal_bit(signal_number signal) {
        return valid_signal(signal) ? (signal_mask{1} << static_cast<u8>(signal)) : 0;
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

    constexpr signal_default default_action(signal_number signal) {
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
            return signal_default::terminate;
        }

        return signal_default::terminate;
    }
} // namespace astia
