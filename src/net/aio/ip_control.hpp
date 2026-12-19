#pragma once

#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/fs/socket.hpp>
#include <astia/span.hpp>

namespace astia::fs {
    namespace ip_control_detail {
        /// CMSG_ALIGN is 8 on every target, ILP32 included: the wire header
        /// carries a 64-bit cmsg_len (see <astia/api/aio.h>).
        inline constexpr u32 alignment = sizeof(u64);

        constexpr u32 aligned(u32 value) {
            return (value + alignment - 1) & ~(alignment - 1);
        }

        /// One valid cmsg at `offset`, or a negative errno.  Mirrors the
        /// CMSG_OK check in Linux: the header must fit and the declared
        /// length must fit in the remaining buffer.
        inline long next_header(span<const u8> control, u32 offset,
                                astia_cmsghdr& header) {
            if (control.length() - offset < sizeof(astia_cmsghdr))
                return -EINVAL;

            __builtin_memcpy(&header, control.data() + offset, sizeof header);

            if (header.cmsg_len < sizeof(astia_cmsghdr) ||
                header.cmsg_len > control.length() - offset)
                return -EINVAL;

            return 0;
        }

        /// Offset of the cmsg after one at `offset`, or the end of the
        /// buffer.  A trailing cmsg need not be padded.
        inline u32 advance(span<const u8> control, u32 offset,
                           const astia_cmsghdr& header) {
            const u32 next = offset + aligned(static_cast<u32>(header.cmsg_len));

            if (next > control.length())
                return static_cast<u32>(control.length());

            return next;
        }
    } // namespace ip_control_detail

    /// Parse the IP-level control messages of one sendmsg call into `out`.
    /// Only SOL_IP / IP_PKTINFO is understood (the payload sets the egress
    /// interface and the source address); an unknown SOL_IP type is EINVAL,
    /// exactly like Linux's ip_cmsg_send.  Other levels are ignored except
    /// SOL_SOCKET, whose descriptors do not belong on an inet socket.
    inline long parse_ip_control(span<const u8> control, ip_pktinfo& out) {
        using namespace ip_control_detail;

        u32 offset = 0;

        while (offset < control.length()) {
            astia_cmsghdr header{};

            const long header_rc = next_header(control, offset, header);
            if (header_rc < 0)
                return header_rc;

            if (header.cmsg_level == SOL_SOCKET)
                return -EINVAL;

            if (header.cmsg_level == IPPROTO_IP) {
                if (header.cmsg_type != IP_PKTINFO)
                    return -EINVAL;

                if (header.cmsg_len != sizeof(astia_cmsghdr) + sizeof(astia_in_pktinfo))
                    return -EINVAL;

                astia_in_pktinfo info{};

                __builtin_memcpy(&info, control.data() + offset + sizeof header,
                                 sizeof info);

                if (info.ipi_ifindex > 0)
                    out.ifindex = static_cast<u32>(info.ipi_ifindex);

                out.spec_dst = info.ipi_spec_dst;
            }

            offset = advance(control, offset, header);
        }

        return 0;
    }

    /// Append one IP_PKTINFO cmsg to a receive control buffer.  Returns the
    /// bytes written (zero when the buffer cannot hold it); `truncated` is
    /// set in that case so the caller can report MSG_CTRUNC, matching Linux
    /// put_cmsg.
    inline u32 append_ip_pktinfo(span<u8> destination, const ip_pktinfo& value,
                                 bool& truncated) {
        using namespace ip_control_detail;

        const u32 payload = sizeof(astia_cmsghdr) + sizeof(astia_in_pktinfo);
        const u32 total   = aligned(payload);

        if (destination.length() < total) {
            truncated = true;

            return 0;
        }

        astia_cmsghdr header{};

        header.cmsg_len   = payload;
        header.cmsg_level = IPPROTO_IP;
        header.cmsg_type  = IP_PKTINFO;

        astia_in_pktinfo info{};

        info.ipi_ifindex  = static_cast<int32_t>(value.ifindex);
        info.ipi_spec_dst = value.spec_dst;
        info.ipi_addr     = value.addr;

        __builtin_memcpy(destination.data(), &header, sizeof header);
        __builtin_memcpy(destination.data() + sizeof header, &info, sizeof info);

        for (u32 index = payload; index < total; ++index) {
            destination.data()[index] = 0;
        }

        return total;
    }
} // namespace astia::fs
