#include "../src/net/aio/ip_control.hpp"

#include <cassert>
#include <cstring>

namespace {
    using astia::span;
    using astia::u32;
    using astia::u8;

    constexpr u32 header_size  = sizeof(astia_cmsghdr);
    constexpr u32 pktinfo_size = sizeof(astia_in_pktinfo);
    constexpr u32 cmsg_size    = header_size + pktinfo_size;
    constexpr u32 cmsg_space   = 32;

    astia_cmsghdr header_of(u32 length, astia::i32 level, astia::i32 type) {
        astia_cmsghdr header{};

        header.cmsg_len   = length;
        header.cmsg_level = level;
        header.cmsg_type  = type;

        return header;
    }

    void put_header(u8* buffer, const astia_cmsghdr& header) {
        std::memcpy(buffer, &header, sizeof header);
    }

    void put_pktinfo(u8* buffer, astia::i32 ifindex, u32 spec_dst) {
        put_header(buffer, header_of(cmsg_size, IPPROTO_IP, IP_PKTINFO));

        astia_in_pktinfo info{};

        info.ipi_ifindex  = ifindex;
        info.ipi_spec_dst = spec_dst;

        std::memcpy(buffer + header_size, &info, sizeof info);
    }

    void test_parse_pktinfo() {
        u8 control[cmsg_space]{};

        put_pktinfo(control, 3, 0x0200000au);

        astia::fs::ip_pktinfo parsed{};

        assert(astia::fs::parse_ip_control(span<const u8>(control, cmsg_space), parsed) ==
               0);
        assert(parsed.ifindex == 3);
        assert(parsed.spec_dst == 0x0200000au);

        // A zero interface leaves the egress choice to routing, but the
        // source address is still taken (Linux assigns ipc.addr always).
        put_pktinfo(control, 0, 0x0100000au);

        parsed = {};

        assert(astia::fs::parse_ip_control(span<const u8>(control, cmsg_space), parsed) ==
               0);
        assert(parsed.ifindex == 0);
        assert(parsed.spec_dst == 0x0100000au);
    }

    void test_parse_rejects_malformed() {
        astia::fs::ip_pktinfo parsed{};

        // Header smaller than a cmsghdr.
        u8 short_header[8]{};

        assert(astia::fs::parse_ip_control(span<const u8>(short_header, 8), parsed) ==
               -EINVAL);

        // cmsg_len larger than the buffer.
        u8 overlong[16]{};

        put_header(overlong, header_of(64, IPPROTO_IP, IP_PKTINFO));

        assert(astia::fs::parse_ip_control(span<const u8>(overlong, sizeof overlong),
                                           parsed) == -EINVAL);

        // Unknown SOL_IP type.
        u8 unknown[cmsg_space]{};

        put_header(unknown, header_of(cmsg_size, IPPROTO_IP, 99));

        assert(astia::fs::parse_ip_control(span<const u8>(unknown, cmsg_space), parsed) ==
               -EINVAL);

        // IP_PKTINFO with a payload of the wrong size.
        u8 wrong_size[cmsg_space]{};

        put_header(wrong_size, header_of(header_size + 4, IPPROTO_IP, IP_PKTINFO));

        assert(astia::fs::parse_ip_control(span<const u8>(wrong_size, cmsg_space),
                                           parsed) == -EINVAL);

        // Descriptors do not belong on an inet socket.
        u8 socket_level[header_size]{};

        put_header(socket_level, header_of(header_size + 4, SOL_SOCKET, 1));

        assert(astia::fs::parse_ip_control(
                   span<const u8>(socket_level, sizeof socket_level), parsed) == -EINVAL);
    }

    void test_parse_skips_other_levels() {
        // A non-IP level is ignored and the following IP_PKTINFO still wins.
        u8 control[64]{};

        put_header(control, header_of(header_size, 41, 7));
        put_pktinfo(control + 16, 4, 0);

        astia::fs::ip_pktinfo parsed{};

        assert(astia::fs::parse_ip_control(span<const u8>(control, 16 + cmsg_space),
                                           parsed) == 0);
        assert(parsed.ifindex == 4);
    }

    void test_append_pktinfo() {
        astia::fs::ip_pktinfo value{};

        value.ifindex  = 2;
        value.spec_dst = 0x0200000au;
        value.addr     = 0x0200000au;

        u8   control[cmsg_space]{};
        bool truncated = false;

        const u32 written = astia::fs::append_ip_pktinfo(
            span<u8>(control, sizeof control), value, truncated);

        assert(written == cmsg_space);
        assert(!truncated);

        astia_cmsghdr header{};

        std::memcpy(&header, control, sizeof header);

        assert(header.cmsg_len == cmsg_size);
        assert(header.cmsg_level == IPPROTO_IP);
        assert(header.cmsg_type == IP_PKTINFO);

        astia_in_pktinfo info{};

        std::memcpy(&info, control + header_size, sizeof info);

        assert(info.ipi_ifindex == 2);
        assert(info.ipi_spec_dst == value.spec_dst);
        assert(info.ipi_addr == value.addr);

        // Too small a buffer writes nothing and reports truncation.
        u8   small[16]{};
        bool small_truncated = false;

        assert(astia::fs::append_ip_pktinfo(span<u8>(small, sizeof small), value,
                                            small_truncated) == 0);
        assert(small_truncated);
    }
} // namespace

int main() {
    test_parse_pktinfo();
    test_parse_rejects_malformed();
    test_parse_skips_other_levels();
    test_append_pktinfo();

    return 0;
}
