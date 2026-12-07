#include <astia/hw/driver.hpp>

#include "../proc/task_run.hpp"

namespace astia::hw {
    // Kept out of driver.cpp so host tests can link the registry without the
    // scheduler: only the kernel provides run_task().
    i64 driver_registry::bind_device_sync(mm::shptr<device_info> device,
                                          device_handle&          out) {
        return proc::run_task(
            bind_device(static_cast<mm::shptr<device_info>&&>(device), out));
    }

    i64 driver_registry::unbind_sync(device_handle value) {
        return proc::run_task(unbind(value));
    }
} // namespace astia::hw
