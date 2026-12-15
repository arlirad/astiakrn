#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/net.hpp>
#include <astia/net/link.hpp>
#include <astia/net/netdev.hpp>

#include "../types/mac.hpp"

namespace astia::eth {
#ifdef ASTIA_HOST_TEST
    namespace test_hooks {
        /// Runs right after a TX slot is claimed and before it is filled, so
        /// a host test can interleave a detach with the send.
        extern void (*slot_acquired)(void*);
        extern void* slot_acquired_context;
    } // namespace test_hooks
#endif

    /// Ethernet II implementation of net::link: framing, minimum-size padding,
    /// EtherType demux, and the canonical protocol translation.
    class link final : public net::link {
        public:
        ~link() override {
            detach();
        }

        /// Binds the link to a device.  The link keeps only a weak reference;
        /// the bus/registry owns the strong reference for the binding lifetime.
        bool attach(net::netdev& device, const mm::shptr<net::netdev>& reference);
        void detach();

        net::link_kind      kind() const override;
        net::hardware_type  hardware() const override;
        const net::address& local_address() const override;
        net::mtu            maximum_transfer_unit() const override;
        net::address        multicast_address(u32 group) const override;

        core::task<void> send(const net::address& dst, net::protocol_id protocol,
                              span<const u8> payload, core::cltoken token) override;

        void rx(net::packet_view packet) override;

        private:
        static constexpr u32 max_frame = 1514; // 14-byte header + 1500
        static constexpr u32 min_frame = 60;   // without FCS
        static constexpr u32 tx_slots  = 4;

        enum class binding_state : u32 {
            free,
            attaching,
            bound,
            detaching,
        };

        struct tx_slot {
            mm::dma_buffer buffer{};
            link*          owner = nullptr;
            bool           used  = false;
        };

        tx_slot* acquire_slot();
        void     release_slot(tx_slot& slot);

        static void reclaim(void* owner, const net::tx_request* request, int status);

        mutable core::spinlock _bind_lock{};
        /// Serializes slot claim/fill/submit against detach's buffer
        /// release: a sender never writes into a slot being freed.
        core::spinlock          _tx_lock{};
        bool                    _tx_closed = false;
        mm::shweak<net::netdev> _dev{};
        mac                     _mac{};
        net::address            _address{};
        binding_state           _state = binding_state::free;
        tx_slot                 _tx[tx_slots]{};
    };
} // namespace astia::eth
