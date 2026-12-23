#include <astia/core/task.hpp>
#include <astia/dev/capabilities.hpp>
#include <astia/input/device.hpp>
#include <astia/log.hpp>
#include <astia/module.hpp>

#include "ps2_keyboard.hpp"
#include "ps2_mouse.hpp"

namespace {
    using logs = astia::log::context<"ps2">;

    using astia::ps2::ps2_controller;
    using astia::ps2::ps2_error;
    using astia::ps2::ps2_keyboard;
    using astia::ps2::ps2_mouse;

    constinit astia::input::device_handle input_device;

    bool submit_key(void*, astia::input::key_event event) {
        return astia::input::submit(input_device, event);
    }

    bool submit_pointer(void*, astia::input::pointer_event event) {
        return astia::input::submit(input_device, event);
    }

    constexpr astia::input::event_sink   input_sink{nullptr, submit_key};
    constexpr astia::input::pointer_sink mouse_sink{nullptr, submit_pointer};

    constinit ps2_controller controller{};
    constinit ps2_keyboard   keyboard{controller, input_sink};
    constinit ps2_mouse      mouse{controller, mouse_sink};

    // The module owns both 8042 ports: IRQ1 for the keyboard and IRQ12 for the
    // auxiliary/mouse interface.
    constinit astia::dev::irq_route key_route{1};
    constinit astia::dev::irq_route mouse_route{12};

    // The module owns the device identity: it requests the 8042 port range and
    // keeps the granted window for the image's lifetime.
    constinit astia::dev::io_port_window input_ports;

    const char* error_text(ps2_error error) {
        switch (error) {
        case ps2_error::none:
            return "ok";
        case ps2_error::invalid:
            return "invalid";
        case ps2_error::timeout:
            return "timeout";
        case ps2_error::protocol:
            return "protocol";
        case ps2_error::self_test:
            return "self-test";
        case ps2_error::port_test:
            return "port-test";
        }

        return "unknown";
    }

    void irq_entry() {
        // One handler body for both lines: each driver reads only its own port
        // and leaves the other's bytes in the shared output buffer. Alternate
        // until two passes make no progress; the total bound keeps a noisy or
        // stuck device from pinning the CPU.
        astia::u32 total = 0;
        astia::u32 idle  = 0;

        while (idle < 2 && total < 512) {
            const astia::u32 keys = keyboard.irq();
            const astia::u32 mice = mouse.irq();

            total += keys + mice;
            idle = (keys == 0 && mice == 0) ? idle + 1 : 0;
        }
    }

    void shutdown() {
        (void) controller.disable_interrupt();
        (void) controller.disable_keyboard();
        (void) controller.disable_aux();

        if (input_device.valid()) {
            astia::input::close_device(input_device);

            input_device = {};
        }
    }

    astia::error_t fail(ps2_error error) {
        shutdown();
        logs::info("unavailable");
        logs::info("%s", error_text(error));

        return astia::error_t::eio;
    }
} // namespace

astia::core::task<void> module_main() {
    logs::info("resident module loaded");

    input_ports = astia::dev::claim_io_window(ps2_controller::data_port,
                                              ps2_controller::command_port);

    if (!input_ports.valid()) {
        logs::info("unavailable");
        logs::info("window denied");

        co_return astia::error_t::einval;
    }

    controller.attach(input_ports);

    ps2_error result = controller.initialize();

    if (result != ps2_error::none)
        co_return fail(result);

    result = keyboard.initialize();

    if (result != ps2_error::none)
        co_return fail(result);

    if (controller.aux_present()) {
        result = mouse.initialize();

        if (result != ps2_error::none) {
            // A mouse that cannot be brought up must not leave its port
            // enabled: an unread auxiliary byte would block the keyboard in
            // the shared output buffer.
            (void) controller.disable_aux();
            logs::info("mouse unavailable");
            logs::info("%s", error_text(result));
        }
        else if (mouse.packet_size() == 4) {
            logs::info("mouse ready packets=4");
        }
        else {
            logs::info("mouse ready packets=3");
        }
    }
    else {
        logs::info("mouse absent");
    }

    result = controller.drain();

    if (result != ps2_error::none)
        co_return fail(result);

    input_device = astia::input::open_device();

    if (!input_device.valid()) {
        logs::info("unavailable");
        logs::info("input device denied");

        co_return astia::error_t::ebusy;
    }

    // PIC lines are still masked; enable the controller sources before any
    // route can point at this image.
    result = controller.enable_interrupt();

    if (result != ps2_error::none)
        co_return fail(result);

    // The kernel owns the module reference behind these routes and marks the
    // caller resident itself; there is no module-side lifetime object.
    if (!key_route.claim(irq_entry)) {
        shutdown();
        logs::info("unavailable");
        logs::info("irq claim failed");

        co_return astia::error_t::ebusy;
    }

    bool mouse_routed = controller.aux_present();

    if (mouse_routed && !mouse_route.claim(irq_entry)) {
        // No IRQ12 reader: keep the auxiliary port disabled rather than
        // letting its data fill the shared output buffer.
        (void) controller.disable_aux();
        (void) controller.enable_interrupt();

        mouse_routed = false;

        logs::info("mouse irq unavailable");
    }

    if (!astia::module::make_resident()) {
        if (mouse_routed)
            (void) mouse_route.release();

        (void) key_route.release();
        shutdown();
        logs::info("unavailable");
        logs::info("resident transition failed");

        co_return astia::error_t::eperm;
    }

    if (mouse_routed)
        logs::info("ready irq=1,12");
    else
        logs::info("ready irq=1");

    // Unmask last: the leases, routes, and controller sources are all in place.
    if (!key_route.unmask()) {
        if (mouse_routed)
            (void) mouse_route.release();

        (void) key_route.release();
        shutdown();
        logs::info("unavailable");
        logs::info("irq unmask failed");

        co_return astia::error_t::eio;
    }

    if (mouse_routed && !mouse_route.unmask()) {
        (void) mouse_route.release();
        (void) controller.disable_aux();
        logs::info("mouse irq unmask failed");
    }

    co_return astia::error_t::enone;
}
