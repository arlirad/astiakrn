#pragma once

/*
 * astia/api/netif.h — the fixed payload of the legacy interface ioctls.
 *
 * libc's <net/if.h> mirrors this layout as `struct ifreq`; the AIO ioctl
 * handler copies exactly one `astia_ifreq` in either direction.  The union
 * starts at the same offset as `ifr_ifru`, and `address`/`netmask` hold a
 * complete 16-byte `struct sockaddr`.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ASTIA_IFNAMSIZ 16

enum {
    ASTIA_SIOCGIFFLAGS   = 0x8913,
    ASTIA_SIOCSIFFLAGS   = 0x8914,
    ASTIA_SIOCGIFADDR    = 0x8915,
    ASTIA_SIOCSIFADDR    = 0x8916,
    ASTIA_SIOCGIFNETMASK = 0x891b,
    ASTIA_SIOCSIFNETMASK = 0x891c,
    ASTIA_SIOCGIFMTU     = 0x8921,
    ASTIA_SIOCSIFMTU     = 0x8922,
};

enum {
    ASTIA_IFF_UP      = 0x1,
    ASTIA_IFF_RUNNING = 0x40,
};

typedef struct astia_ifreq {
    char name[ASTIA_IFNAMSIZ];

    union {
        uint8_t  address[16];
        uint8_t  netmask[16];
        uint16_t flags;
        int32_t  mtu;
    } value;
} astia_ifreq;

#ifdef __cplusplus
} /* extern "C" */
#endif
