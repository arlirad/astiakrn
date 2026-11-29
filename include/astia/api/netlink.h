#pragma once

/*
 * astia/api/netlink.h — userspace ABI for the Astia network control socket.
 *
 * This is not a Linux-netlink wire compatibility promise.  It keeps the
 * message framing (one header, bounded payload, dump terminated by DONE and
 * failures reported through ERROR) while the message set is Astia-specific.
 * The header is shared verbatim by the kernel and libc so both sides agree on
 * alignment without a second definition.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ASTIA_NL_IFNAME_MAX 16
#define ASTIA_NL_ADDRESS_MAX 16
#define ASTIA_NL_HARDWARE_MAX 32

typedef struct astia_nlmsghdr {
    uint32_t length; /* header plus payload */
    uint16_t type;
    uint16_t flags;
    uint32_t seq;
    uint32_t pid;
} astia_nlmsghdr;

enum {
    ASTIA_NLMSG_ERROR = 2,
    ASTIA_NLMSG_DONE  = 3,

    ASTIA_NL_GETLINK    = 16,
    ASTIA_NL_SETLINK    = 17,
    ASTIA_NL_GETADDR    = 18,
    ASTIA_NL_SETADDR    = 19,
    ASTIA_NL_DELADDR    = 20,
    ASTIA_NL_SETGATEWAY = 21,
    ASTIA_NL_DELGATEWAY = 22,
};

/* Interface flags, reported in astia_nl_link.flags. */
enum {
    ASTIA_NL_LINK_UP       = 1u << 0, /* carrier present */
    ASTIA_NL_LINK_ADMIN_UP = 1u << 1, /* administratively enabled */
};

/* astia_nl_link.change bits for ASTIA_NL_SETLINK. */
enum {
    ASTIA_NL_LINK_CHANGE_ADMIN = 1u << 0,
    ASTIA_NL_LINK_CHANGE_MTU   = 1u << 1,
};

/* net::link_kind values exposed on the wire. */
enum {
    ASTIA_NL_KIND_UNSPECIFIED    = 0,
    ASTIA_NL_KIND_ETHERNET       = 1,
    ASTIA_NL_KIND_LOOPBACK       = 2,
    ASTIA_NL_KIND_POINT_TO_POINT = 3,
    ASTIA_NL_KIND_TUNNEL         = 4,
};

typedef struct astia_nl_link {
    uint32_t index;  /* input: select by index when non-zero */
    uint32_t flags;  /* output: ASTIA_NL_LINK_*; input: requested flags */
    uint32_t change; /* input: ASTIA_NL_LINK_CHANGE_* */
    uint16_t mtu;    /* input: 0 means unchanged; output: current MTU */
    uint8_t  kind;
    uint8_t  name_length;
    uint8_t  address_length;
    uint8_t  reserved[3];
    char     name[ASTIA_NL_IFNAME_MAX];
    uint8_t  address[ASTIA_NL_HARDWARE_MAX];
} astia_nl_link;

typedef struct astia_nl_address {
    uint32_t index;
    uint16_t family;         /* AF_INET for IPv4 */
    uint8_t  prefix;         /* prefix length in bits */
    uint8_t  length;         /* address byte count */
    uint8_t  gateway_length; /* 0: no default gateway on this interface */
    uint8_t  reserved[3];
    uint8_t  bytes[ASTIA_NL_ADDRESS_MAX];
    /* Default gateway for the address's protocol, in protocol byte order.
     * SETGATEWAY/DELGATEWAY carry the gateway here (length bytes, family). */
    uint8_t gateway[ASTIA_NL_ADDRESS_MAX];
    char    name[ASTIA_NL_IFNAME_MAX];
} astia_nl_address;

typedef struct astia_nlmsgerr {
    int32_t  error; /* negative errno; 0 acknowledges a mutation */
    uint32_t original_length;
} astia_nlmsgerr;

/* Address for sendto()/recvfrom().  The kernel ignores pid/groups; replies
 * are queued on the sending socket. */
typedef struct astia_sockaddr_nl {
    unsigned short nl_family;
    unsigned short nl_pad;
    uint32_t       nl_pid;
    uint32_t       nl_groups;
} astia_sockaddr_nl;

#ifdef __cplusplus
} /* extern "C" */
#endif
