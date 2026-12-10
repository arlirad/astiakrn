#include "rtl8139_selftest.hpp"

#include <astia/log.hpp>
#include <astia/net/netdev.hpp>

#include "rtl8139_protocol.hpp"

namespace {
    using rtl8139_selftest_logs = astia::log::context<"rtl8139">::child<"selftest">;

    unsigned reclaimed = 0;

    void tx_selftest_reclaim(void*, const astia::rtl8139::tx_request*, int status) {
        if (status == 0)
            ++reclaimed;
    }
} // namespace

namespace astia::rtl8139 {
    int run_tx_selftest(astia::net::netdev& device, astia::dev::irqable& listener,
                        void (*kick)(void*), void*                       context) {
        // The interrupt source services TX asynchronously; detach this
        // listener so the selftest owns the queue it is inspecting.
        struct irq_guard {
            astia::dev::irqable* value;
            bool                 detached;

            explicit irq_guard(astia::dev::irqable* listener)
                : value(listener), detached(listener->release()) {}

            ~irq_guard() {
                if (detached)
                    (void) value->claim();
            }
        } irq_guard_scope{&listener};

        // The selftest drives the public queue by hand; the production kick
        // would dequeue and program the device behind its back.
        struct kick_guard {
            astia::net::netdev* device;
            void (*kick)(void*);
            void* context;

            ~kick_guard() {
                device->tx().set_kick(kick, context);
            }
        } kick_guard_scope{&device, kick, context};

        device.tx().set_kick(nullptr, nullptr);

        reclaimed = 0;

        uint8_t byte = 0;

        tx_request request{};

        request.data    = &byte;
        request.length  = 1;
        request.reclaim = tx_selftest_reclaim;

        const int submitted = device.tx().submit(request);
        if (submitted != 0) {
            rtl8139_selftest_logs::info("%s=%llu", "tx submit failed",
                                        static_cast<unsigned long long>(submitted));

            return 0;
        }

        tx_request active{};

        if (!device.tx().dequeue(active)) {
            rtl8139_selftest_logs::info("tx dequeue failed");

            return 0;
        }

        if (!device.tx().complete(active, 0)) {
            rtl8139_selftest_logs::info("tx complete failed");

            return 0;
        }

        if (device.tx().poll() != 1 || reclaimed != 1) {
            rtl8139_selftest_logs::info("tx reclaim failed");

            return 0;
        }

        rtl8139_selftest_logs::info("tx selftest ok");

        return 1;
    }
} // namespace astia::rtl8139
