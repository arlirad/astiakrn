#include <astia/core/task.hpp>

// Defined by the provider module; resolved when this image loads.
extern "C" int intermodule_value;

// Exported so the host test can read the imported value back.
extern "C" int intermodule_result = -1;

astia::core::task<void> module_main() {
    intermodule_result = intermodule_value;

    co_return astia::error_t::enone;
}
