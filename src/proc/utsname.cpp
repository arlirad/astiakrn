#include "utsname.hpp"

namespace astia::proc {
    namespace {
        // Function-local: a namespace-scope string would register its
        // destructor in .init_array, and the x86_64 entry runs no static
        // constructors (astiakrn#419).
        sysvars::string& hostname_value() {
            static sysvars::string value;

            return value;
        }
    } // namespace

    sysvars::string& hostname_cell() {
        return hostname_value();
    }
} // namespace astia::proc
