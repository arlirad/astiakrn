#pragma once

#include <astia/dev/irq.hpp>
#include <astia/net/netdev.hpp>

namespace astia::rtl8139 {
    /// Drives the transmit queue by hand with the interrupt source detached:
    /// submit, dequeue, complete and reclaim must all round-trip.  Returns 1
    /// on success, 0 otherwise.  `kick` is re-armed on the way out.
    int run_tx_selftest(astia::net::netdev& device, astia::dev::irqable& listener,
                        void (*kick)(void*), void*                       context);
} // namespace astia::rtl8139
