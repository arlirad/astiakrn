#pragma once

#include <astia/signal.hpp>

#include "../../proc.hpp"

namespace astia::proc::syscalls {
    /// Owns the caller's previous signal mask for a wait that installs a
    /// temporary one.  Destruction installs the previous mask synchronously,
    /// so cancellation and error returns cannot leak the temporary mask.
    /// A wait that returns because a signal is about to be delivered calls
    /// `hand_off_to_delivery` instead: the delivery path then records the
    /// previous mask in the signal frame and sigreturn installs it after the
    /// handler.
    class signal_mask_guard {
        public:
        signal_mask_guard(thread& self, signal_mask previous,
                          rt_signal_mask previous_rt = 0)
            : _self(self), _previous(previous), _previous_rt(previous_rt) {}

        signal_mask_guard(const signal_mask_guard&)            = delete;
        signal_mask_guard& operator=(const signal_mask_guard&) = delete;

        ~signal_mask_guard() {
            if (_delivery_armed)
                return;

            _self.signals().set_blocked(_previous);
            _self.signals().set_rt_blocked(_previous_rt);
            _self.clear_signal_restore_mask();
        }

        void hand_off_to_delivery() {
            _self.signal_restore_mask(_previous, _previous_rt);

            _delivery_armed = true;
        }

        private:
        thread&        _self;
        signal_mask    _previous;
        rt_signal_mask _previous_rt;
        bool           _delivery_armed = false;
    };
} // namespace astia::proc::syscalls
