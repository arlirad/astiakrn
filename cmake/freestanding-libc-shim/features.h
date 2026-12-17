/* Freestanding stand-in for glibc's <features.h>.
 *
 * Bare-metal ports borrow the host libstdc++ headers (the kernel only uses the
 * freestanding subset: <type_traits>, <atomic>, <new>, ...).  The host
 * target's bits/os_defines.h still includes <features.h> to sniff the C
 * library, so provide a minimal one when no C library headers exist for the
 * target: no glibc means libstdc++ keeps its generic configuration.
 */
#pragma once

/* os_defines.h asks whether the C library is new enough; with no glibc the
 * answer is "no". */
#define __GLIBC_PREREQ(major, minor) 0
