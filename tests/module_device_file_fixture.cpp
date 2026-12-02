#include <astia/core/task.hpp>

extern "C" int device_file_lifetime_probe();

astia::core::task<void> module_main() {
    co_return device_file_lifetime_probe() == 0 ? astia::error_t::enone
                                                : astia::error_t::eio;
}
