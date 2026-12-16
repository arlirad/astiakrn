#pragma once

#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/net/packet_view.hpp>
#include <astia/span.hpp>

#include "../headers/ipv4.hpp"
#include "../types/address.hpp"

namespace astia::ip {
    /// IPv4 fragment reassembly (RFC 791).  Fragments are keyed by source,
    /// destination, protocol and identification and collected in a fixed
    /// table; a complete set is handed to the caller as one datagram.
    ///
    /// Runs in RX context: the table is static (no allocation per datagram),
    /// overlaps keep the first copy received, and expiry is lazy - an entry
    /// older than #timeout_ticks is dropped when the next fragment touches
    /// the table.
    class reassembly_table {
        public:
        /// A datagram no older than this is kept, in timer ticks (30 s at
        /// the 1 kHz tick, the reference stacks' reassembly timeout).
        static constexpr u64 timeout_ticks = 30000;

        /// Feeds one fragment.  When it completes the datagram, `deliver`
        /// runs with the reassembled payload (borrowed, valid for the call)
        /// while the table is locked, and the slot is released afterwards.
        /// `deliver` must neither block nor feed another fragment back into
        /// this table.  Returns true when a datagram was delivered.
        template <typename deliver_fn>
        bool receive(const ipv4_header& header, const net::packet_view& payload,
                     deliver_fn&& deliver) {
            core::spinlock_guard guard(_lock);

            entry* complete = receive_locked(header, payload);

            if (complete == nullptr)
                return false;

            deliver(complete->source, complete->destination, complete->protocol,
                    span<const u8>(complete->data, complete->total_length));

            complete->used = false;

            return true;
        }

        private:
        /// Largest IPv4 payload the reassembly buffer holds.
        static constexpr u32 max_payload = 65535;
        /// Concurrent incomplete datagrams the table tracks.
        static constexpr u32 slots = 4;

        struct entry {
            bool         used = false;
            ipv4_address source{};
            ipv4_address destination{};
            u8           protocol       = 0;
            u16          identification = 0;
            u16          total_length   = 0;
            u32          received       = 0;
            u64          stamp          = 0;
            u8           data[max_payload]{};
            u8           present[max_payload / 8]{};
        };

        static bool marked(const entry& value, u32 index) {
            return (value.present[index / 8] & (1u << (index % 8))) != 0;
        }

        static void mark(entry& value, u32 index) {
            value.present[index / 8] |= static_cast<u8>(1u << (index % 8));
        }

        /// Fragment bookkeeping with _lock held.  Returns the completed
        /// entry, or nullptr.
        entry* receive_locked(const ipv4_header& header, const net::packet_view& payload);

        entry                  _entries[slots]{};
        mutable core::spinlock _lock;
    };
} // namespace astia::ip
