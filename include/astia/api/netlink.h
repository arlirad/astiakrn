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
    ASTIA_NL_GETROUTE   = 23,
    ASTIA_NL_SETROUTE   = 24,
    ASTIA_NL_DELROUTE   = 25,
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

/* Route flags, astia_nl_route.flags. */
enum {
    ASTIA_NL_ROUTE_ONLINK    = 1u << 0, /* destination reachable directly */
    ASTIA_NL_ROUTE_REJECT    = 1u << 1, /* report unreachable, do not send */
    ASTIA_NL_ROUTE_BLACKHOLE = 1u << 2, /* drop silently */
};

enum {
    ASTIA_NL_TABLE_MAIN  = 254,
    ASTIA_NL_TABLE_LOCAL = 255,
};

typedef struct astia_nl_route {
    uint32_t index; /* input: egress ifindex; output: resolved index */
    uint32_t table; /* 0 means ASTIA_NL_TABLE_MAIN on input */
    uint32_t metric;
    uint16_t family;             /* AF_INET / AF_INET6 */
    uint8_t  destination_length; /* prefix length in bits */
    uint8_t  gateway_length;     /* 0: direct/on-link route */
    uint8_t  flags;              /* ASTIA_NL_ROUTE_* */
    uint8_t  address_length;     /* destination byte count */
    uint8_t  destination[ASTIA_NL_ADDRESS_MAX];
    uint8_t  gateway[ASTIA_NL_ADDRESS_MAX];
    char     name[ASTIA_NL_IFNAME_MAX];
} astia_nl_route;

typedef struct astia_nlmsgerr {
    int32_t  error; /* negative errno; 0 acknowledges a mutation */
    uint32_t original_length;
} astia_nlmsgerr;

/* Device events for devd.  ASTIA_NL_DEVD_EVENT is a kernel-pushed message in
 * group ASTIA_NL_DEVD_GROUP; ASTIA_NL_DEVD_GET_DEVICES dumps the devices that
 * currently have no driver.  Both bodies are astia_nl_device_event followed by
 * attributes_length bytes of NUL-terminated "key=value" attributes. */
#define ASTIA_NL_DEVD_EVENT 32
#define ASTIA_NL_DEVD_GET_DEVICES 33

/* Bit index in nl_groups: subscribe with (1u << ASTIA_NL_DEVD_GROUP). */
#define ASTIA_NL_DEVD_GROUP 1

enum {
    ASTIA_NL_DEVICE_AVAILABLE = 1,
};

typedef struct astia_nl_device_event {
    uint32_t kind;              /* ASTIA_NL_DEVICE_* */
    uint32_t attributes_length; /* bytes of attributes that follow */
} astia_nl_device_event;

/* Address for sendto()/recvfrom().  pid is ignored; bind() reads nl_groups as
 * the event-group mask (see ASTIA_NL_DEVD_GROUP).  Replies are queued on the
 * sending socket. */
typedef struct astia_sockaddr_nl {
    unsigned short nl_family;
    unsigned short nl_pad;
    uint32_t       nl_pid;
    uint32_t       nl_groups;
} astia_sockaddr_nl;

#ifdef __cplusplus
} /* extern "C" */
#endif
