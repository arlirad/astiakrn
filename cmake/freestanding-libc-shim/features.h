/* Freestanding stand-in for glibc's <features.h>.
 *
 * Bare-metal ports borrow the host libstdc++ headers (the kernel only uses the
 * freestanding subset: <type_traits>, <atomic>, <new>, ...).  The host
 * target's bits/os_defines.h still includes <features.h> to sniff the C
 * library.
 *
 * When the host C headers are exposed behind this shim (see
 * astia_port_expose_host_c_includes in toolchain-port-common.cmake), forward
 * to the real <features.h>: newer glibc headers (<assert.h>, <string.h>) rely
 * on the macros it defines, and a stand-in cannot track those.  With no host C
 * library in reach, keep the minimal answer: no glibc means libstdc++ keeps
 * its generic configuration.
 */
#pragma once

#if __has_include_next(<features.h>)
#include_next <features.h>
#else
/* os_defines.h asks whether the C library is new enough; with no glibc the
 * answer is "no". */
#define __GLIBC_PREREQ(major, minor) 0
#endif
