#include <astia/core/task.hpp>

// Exported through the module symbol registry; the consumer imports it.
extern "C" int intermodule_value = 0x5a;

astia::core::task<void> module_main() {
    co_return astia::error_t::enone;
}
