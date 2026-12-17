/* Freestanding stand-in for glibc's <bits/wordsize.h>.
 *
 * Only reached through the host libstdc++ headers on bare-metal ports.  The
 * word size follows the target the compiler is building for, not the host.
 */
#pragma once

#ifndef __WORDSIZE
#if defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 4
#define __WORDSIZE 32
#define __WORDSIZE_TIME64_COMPAT32 1
#else
#define __WORDSIZE 64
#endif
#endif
