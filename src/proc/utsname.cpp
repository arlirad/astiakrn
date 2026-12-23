#include "utsname.hpp"

namespace astia::proc {
    namespace {
        constinit sysvars::string_cell hostname_value;
    } // namespace

    sysvars::string_cell& hostname_cell() {
        return hostname_value;
    }
} // namespace astia::proc
