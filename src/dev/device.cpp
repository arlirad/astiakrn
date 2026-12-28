#include <astia/api/errno.h>
#include <astia/dev/device.hpp>

namespace astia::dev {
    u32 device::poll(u32 events, u32) {
        return events & (POLLIN | POLLOUT);
    }

    long device::ioctl(u64 request, void* argp, usz size) {
        (void) request;
        (void) argp;
        (void) size;

        return -ENOTTY;
    }

    long device::acquire_controlling_terminal(i32) {
        return -ENOTTY;
    }

    long device::submit(io::request& request) {
        // Inline default: route to the sync read/write pair.  A device that
        // cannot finish without waiting overrides this and parks.  The base
        // path is synchronous, so a zero result is a completed operation,
        // not a parked one: /dev/null uses zero to report EOF.  Async
        // devices (notably tty) override submit() and explicitly leave the
        // request incomplete when they need an interrupt-driven resume.
        mm::kernel_mapping mapping;
        void*              buffer = nullptr;

        if (!request.map_buffer(mapping, buffer))
            return -ENOMEM;

        const long result = request.direction() == io::direction::input
                                ? read(buffer, request.length(), request.offset())
                                : write(buffer, request.length(), request.offset());
        if (result == 0)
            request.complete(true);

        return result;
    }
} // namespace astia::dev
