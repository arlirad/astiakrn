#include <astia/api/errno.h>
#include <astia/di/context.hpp>
#include <astia/net/control.hpp>
#include <astia/net/link.hpp>
#include <astia/net/registry.hpp>

namespace astia::net {
    namespace {
        void copy_name(char (&destination)[16], const char* source) {
            u32 index = 0;

            while (index < sizeof(destination) - 1 && source != nullptr &&
                   source[index] != '\0') {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }

        bool same_name(const netdev& device, const char* name) {
            if (name == nullptr)
                return false;

            for (u32 index = 0; index < 16; ++index) {
                if (device.name()[index] != name[index])
                    return false;

                if (name[index] == '\0')
                    return true;
            }

            return false;
        }

        link* attached(const netdev& device) {
            return device.attached();
        }
    } // namespace

    u32 interface_count() {
        return di::current().resolve<registry>()->count();
    }

    u32 address_count() {
        const registry::reader view{*di::current().resolve<registry>()};

        u32 count = 0;

        for (u32 device_index = 0; device_index < view.count(); ++device_index) {
            const netdev* device = view.at(device_index);
            const link*   value  = device != nullptr ? attached(*device) : nullptr;

            if (value != nullptr)
                count += value->address_count();
        }

        return count;
    }

    u32 snapshot_interfaces(span<interface_snapshot> out) {
        const registry::reader view{*di::current().resolve<registry>()};

        u32 written = 0;

        for (u32 device_index = 0; device_index < view.count() && written < out.size();
             ++device_index) {
            const netdev* device = view.at(device_index);
            if (device == nullptr)
                continue;

            interface_snapshot& row = out[written++];

            row.index    = device_index + 1;
            row.kind     = device->kind();
            row.flags    = device->link_flags();
            row.mtu      = device->mtu();
            row.hardware = device->address();

            copy_name(row.name, device->name());
        }

        return written;
    }

    u32 snapshot_addresses(span<address_snapshot> out) {
        const registry::reader view{*di::current().resolve<registry>()};

        u32 written = 0;

        for (u32 device_index = 0; device_index < view.count() && written < out.size();
             ++device_index) {
            const netdev* device = view.at(device_index);
            if (device == nullptr)
                continue;

            const link* value = attached(*device);
            if (value == nullptr)
                continue;

            for (u32 address_index = 0;
                 address_index < value->address_count() && written < out.size();
                 ++address_index) {
                const protocol_address* address = value->address_at(address_index);
                if (address == nullptr)
                    continue;

                address_snapshot& row = out[written++];

                row.index    = device_index + 1;
                row.protocol = address->protocol;
                row.prefix   = address->prefix;
                row.length   = address->length;

                for (u32 index = 0; index < address->length; ++index) {
                    row.bytes[index] = address->bytes[index];
                }

                copy_name(row.name, device->name());
            }
        }

        return written;
    }

    netdev* find_device(const char* name) {
        const registry::reader view{*di::current().resolve<registry>()};

        for (u32 index = 0; index < view.count(); ++index) {
            netdev* device = view.at(index);

            if (device != nullptr && same_name(*device, name))
                return device;
        }

        return nullptr;
    }

    netdev* find_device(u32 index) {
        if (index == 0)
            return nullptr;

        return di::current().resolve<registry>()->at(index - 1);
    }

    long set_admin_up(netdev& device, bool up) {
        if (up)
            device.add_link_flags(link_admin_up);
        else
            device.clear_link_flags(link_admin_up);

        return 0;
    }

    long set_mtu(netdev& device, u16 mtu) {
        if (mtu < 576)
            return -EINVAL;

        device.set_mtu(mtu);

        return 0;
    }

    long set_address(netdev& device, protocol_id protocol, span<const u8> address,
                     u8 prefix) {
        link* value = attached(device);
        if (value == nullptr)
            return -ENODEV;

        if (protocol == protocol_id::none || address.empty() ||
            address.size() > protocol_address::max_length || prefix > address.size() * 8)
            return -EINVAL;

        value->clear_protocol_addresses(protocol);

        return value->assign_address(protocol, address, prefix) ? 0 : -ENOMEM;
    }

    long clear_address(netdev& device, protocol_id protocol, span<const u8> address) {
        link* value = attached(device);
        if (value == nullptr)
            return -ENODEV;

        return value->remove_address(protocol, address) ? 0 : -ENOENT;
    }

    long clear_protocol_addresses(netdev& device, protocol_id protocol) {
        link* value = attached(device);
        if (value == nullptr)
            return -ENODEV;

        if (value->protocol_address_count(protocol) == 0)
            return -ENOENT;

        value->clear_protocol_addresses(protocol);

        return 0;
    }

    long set_prefix(netdev& device, protocol_id protocol, u8 prefix) {
        link* value = attached(device);
        if (value == nullptr)
            return -ENODEV;

        if (value->protocol_address_count(protocol) == 0)
            return -ENOENT;

        return value->set_address_prefix(protocol, prefix) ? 0 : -EINVAL;
    }

    bool has_address(const netdev& device, protocol_id protocol) {
        const link* value = attached(device);

        return value != nullptr && value->protocol_address_count(protocol) != 0;
    }
} // namespace astia::net
