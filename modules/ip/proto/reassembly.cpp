#include "reassembly.hpp"

#include <astia/arch/timer.hpp>

namespace astia::ip {
    reassembly_table::entry*
    reassembly_table::receive_locked(const ipv4_header&      header,
                                     const net::packet_view& payload) {
        const u16  fragment = header.flags_fragment.get();
        const bool more     = (fragment & 0x2000) != 0;
        const u32  offset   = static_cast<u32>(fragment & 0x1fff) * 8;
        const usz  length   = payload.length;

        if (length == 0 || offset > max_payload || length > max_payload - offset)
            return nullptr;

        // Every fragment but the last carries a multiple of 8 payload bytes.
        if (more && (length % 8) != 0)
            return nullptr;

        const u64 now            = arch::timer_ticks();
        const u16 identification = header.identification.get();
        const u8  protocol       = static_cast<u8>(header.protocol.get());

        const ipv4_address source      = header.source;
        const ipv4_address destination = header.destination;

        entry* slot = nullptr;

        for (entry& value : _entries) {
            if (!value.used)
                continue;

            // Lazy expiry keeps RX allocation-free: a stale entry is
            // reclaimed when a later fragment needs the table.
            if (now - value.stamp > timeout_ticks) {
                value.used = false;

                continue;
            }

            if (value.source == source && value.destination == destination &&
                value.protocol == protocol && value.identification == identification) {
                slot = &value;

                break;
            }
        }

        if (slot == nullptr) {
            for (entry& value : _entries) {
                if (!value.used) {
                    slot = &value;

                    break;
                }
            }
        }

        if (slot == nullptr)
            return nullptr; // table full: the transport times the loss out

        if (!slot->used) {
            slot->used           = true;
            slot->source         = source;
            slot->destination    = destination;
            slot->protocol       = protocol;
            slot->identification = identification;
            slot->total_length   = 0;
            slot->received       = 0;

            for (u8& byte : slot->present) {
                byte = 0;
            }
        }

        slot->stamp = now;

        // The fragment may sit in two backing segments; both are copied at
        // their place in the datagram.
        const auto store = [&](span<const u8> bytes, u32 base) {
            for (usz index = 0; index < bytes.size(); ++index) {
                const u32 position = base + static_cast<u32>(index);

                if (marked(*slot, position))
                    continue; // first copy wins on overlap

                slot->data[position] = bytes.data()[index];

                mark(*slot, position);
                ++slot->received;
            }
        };

        store(payload.first, offset);
        store(payload.second, offset + static_cast<u32>(payload.first.size()));

        if (!more) {
            const u32 total = offset + static_cast<u32>(length);

            if (slot->total_length != 0 && slot->total_length != total)
                return nullptr; // inconsistent last fragment

            slot->total_length = static_cast<u16>(total);
        }

        if (slot->total_length == 0 || slot->received != slot->total_length)
            return nullptr;

        return slot;
    }
} // namespace astia::ip
