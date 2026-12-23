#include "utsname.hpp"

namespace astia::proc {
    namespace {
        constinit sysvars::string hostname_value;
    } // namespace

    sysvars::string& hostname_cell() {
        return hostname_value;
    }
} // namespace astia::proc
