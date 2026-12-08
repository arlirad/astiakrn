#include <astia/log.hpp>

using logs = astia::log::context<"selftest">;

#include "selftest_arch.hpp"

namespace astia::test {
    bool run_arch_checks() {
        logs::error("AArch64 kernel self-tests are unsupported by the bring-up port");

        return false;
    }
}
