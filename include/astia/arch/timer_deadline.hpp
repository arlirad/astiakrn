#pragma once

#include <astia/common.hpp>

namespace astia::arch::timer_detail {
    constexpr u64 next_comparator_deadline(u64 pending, u64 now, u64 deadline) {
        return pending > now && pending < deadline ? pending : deadline;
    }

    /// State for a hardware comparator that can hold only one deadline.
    /// An expired pending deadline is preserved until its interrupt dispatches;
    /// arming a later event must not clear that still-pending interrupt.
    class comparator_deadline {
        public:
        struct decision {
            u64  deadline;
            bool program;
        };

        constexpr decision arm(u64 now, u64 deadline) {
            if (_pending != 0 && _pending <= now && deadline > _pending)
                return {_pending, false};

            _pending = next_comparator_deadline(_pending, now, deadline);

            return {_pending, true};
        }

        constexpr void fired() {
            _pending = 0;
        }

        constexpr u64 pending() const {
            return _pending;
        }

        private:
        u64 _pending = 0;
    };
} // namespace astia::arch::timer_detail
