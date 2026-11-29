#include <astia/api/errno.h>
#include <astia/net/control.hpp>
#include <astia/net/ioctl.hpp>
#include <astia/net/link.hpp>

namespace astia::net {
    namespace {
        constexpr u32 sockaddr_family_offset  = 0;
        constexpr u32 sockaddr_address_offset = 4;
        constexpr u32 sockaddr_size           = 16;

        void copy_name(char (&destination)[16], const char* source) {
            u32 index = 0;

            while (index < sizeof(destination) - 1 && source != nullptr &&
                   source[index] != '\0') {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }

        u16 read_family(const u8* address) {
            u16 value = 0;

            __builtin_memcpy(&value, address + sockaddr_family_offset, sizeof value);

            return value;
        }

        bool read_ipv4(const u8* address, u8 (&bytes)[4]) {
            if (read_family(address) != static_cast<u16>(address_family::inet))
                return false;

            __builtin_memcpy(bytes, address + sockaddr_address_offset, sizeof bytes);

            return true;
        }

        void write_sockaddr(u8* storage, const u8* bytes) {
            __builtin_memset(storage, 0, sockaddr_size);

            const u16 family = static_cast<u16>(address_family::inet);

            __builtin_memcpy(storage + sockaddr_family_offset, &family, sizeof family);

            if (bytes != nullptr)
                __builtin_memcpy(storage + sockaddr_address_offset, bytes, 4);
        }

        bool ipv4_address(const netdev& device, u8 (&bytes)[4], u8& prefix) {
            const link* value = device.attached();
            if (value == nullptr)
                return false;

            for (u32 index = 0; index < value->address_count(); ++index) {
                const protocol_address* address = value->address_at(index);

                if (address == nullptr || address->protocol != protocol_id::ipv4 ||
                    address->length != 4)
                    continue;

                for (u32 octet = 0; octet < 4; ++octet) {
                    bytes[octet] = address->bytes[octet];
                }

                prefix = address->prefix;

                return true;
            }

            return false;
        }

        long netmask_prefix(const u8* netmask, u8& prefix) {
            u8 bytes[4]{};

            if (!read_ipv4(netmask, bytes))
                return -EINVAL;

            u32  bits = 0;
            bool zero = false;

            for (u32 octet = 0; octet < 4; ++octet) {
                for (u32 bit = 0; bit < 8; ++bit) {
                    const bool set = (bytes[octet] & (0x80u >> bit)) != 0;

                    if (set && zero)
                        return -EINVAL;

                    if (set)
                        ++bits;
                    else
                        zero = true;
                }
            }

            prefix = static_cast<u8>(bits);

            return 0;
        }
    } // namespace

    bool is_legacy_ioctl(u64 request) {
        switch (request) {
        case ASTIA_SIOCGIFFLAGS:
        case ASTIA_SIOCSIFFLAGS:
        case ASTIA_SIOCGIFADDR:
        case ASTIA_SIOCSIFADDR:
        case ASTIA_SIOCGIFNETMASK:
        case ASTIA_SIOCSIFNETMASK:
        case ASTIA_SIOCGIFMTU:
        case ASTIA_SIOCSIFMTU:
            return true;
        default:
            return false;
        }
    }

    bool legacy_ioctl_input(u64 request) {
        return is_legacy_ioctl(request);
    }

    bool legacy_ioctl_output(u64 request) {
        return request == ASTIA_SIOCGIFFLAGS || request == ASTIA_SIOCGIFADDR ||
               request == ASTIA_SIOCGIFNETMASK || request == ASTIA_SIOCGIFMTU;
    }

    bool legacy_ioctl_change(u64 request) {
        return request == ASTIA_SIOCSIFFLAGS || request == ASTIA_SIOCSIFADDR ||
               request == ASTIA_SIOCSIFNETMASK || request == ASTIA_SIOCSIFMTU;
    }

    long legacy_ioctl(u64 request, astia_ifreq& value) {
        char name[16]{};

        copy_name(name, value.name);

        netdev* device = find_device(name);
        if (device == nullptr)
            return -ENODEV;

        switch (request) {
        case ASTIA_SIOCGIFFLAGS: {
            u16 flags = 0;

            if ((device->link_flags() & link_admin_up) != 0)
                flags |= ASTIA_IFF_UP;

            if ((device->link_flags() & link_up) != 0)
                flags |= ASTIA_IFF_RUNNING;

            value.value.flags = flags;

            return 0;
        }
        case ASTIA_SIOCSIFFLAGS:
            return set_admin_up(*device, (value.value.flags & ASTIA_IFF_UP) != 0);
        case ASTIA_SIOCGIFADDR: {
            u8 bytes[4]{};
            u8 prefix = 0;

            if (!ipv4_address(*device, bytes, prefix))
                return -ENOENT;

            write_sockaddr(value.value.address, bytes);

            return 0;
        }
        case ASTIA_SIOCSIFADDR: {
            u8 request[4]{};
            u8 current[4]{};
            u8 prefix = 32;

            if (!read_ipv4(value.value.address, request))
                return -EINVAL;

            // The mask travels in SIOCSIFNETMASK; keep the prefix the
            // interface already has instead of overwriting `request` with
            // the old address.
            (void) ipv4_address(*device, current, prefix);

            return set_address(*device, protocol_id::ipv4,
                               span<const u8>(request, sizeof request), prefix);
        }
        case ASTIA_SIOCGIFNETMASK: {
            u8 bytes[4]{};
            u8 prefix = 0;

            if (!ipv4_address(*device, bytes, prefix))
                return -ENOENT;

            u8 mask[4]{};

            for (u32 octet = 0; octet < 4; ++octet) {
                const u32 remaining = prefix > octet * 8 ? prefix - octet * 8 : 0;
                const u32 bits      = remaining > 8 ? 8 : remaining;

                mask[octet] = static_cast<u8>(bits == 0 ? 0 : 0xffu << (8 - bits));
            }

            write_sockaddr(value.value.netmask, mask);

            return 0;
        }
        case ASTIA_SIOCSIFNETMASK: {
            u8 prefix = 0;

            const long rc = netmask_prefix(value.value.netmask, prefix);
            if (rc < 0)
                return rc;

            return set_prefix(*device, protocol_id::ipv4, prefix);
        }
        case ASTIA_SIOCGIFMTU:
            value.value.mtu = device->mtu();

            return 0;
        case ASTIA_SIOCSIFMTU:
            return set_mtu(*device, static_cast<u16>(value.value.mtu));
        default:
            return -ENOTTY;
        }
    }
} // namespace astia::net
