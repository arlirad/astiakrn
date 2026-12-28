#include <astia/mm/address_space.hpp>

#include "../src/proc/process.hpp"

namespace astia::mm {
    bool address_space::attached() const {
        return false;
    }

    bool address_space::valid() const {
        return false;
    }

    paddr_t address_space::translate(vaddr_t) const {
        return invalid;
    }

    bool address_space::writable(vaddr_t) const {
        return false;
    }

    bool address_space::user_accessible(vaddr_t) const {
        return false;
    }

    bool address_space::executable(vaddr_t) const {
        return false;
    }

    bool address_space::valid_user_range(u64, usz) const {
        return false;
    }

    bool address_space::validate(u64, usz, access) const {
        return false;
    }
} // namespace astia::mm

namespace astia::proc {
    bool process::cow_fault(u64, bool) {
        return false;
    }
} // namespace astia::proc
