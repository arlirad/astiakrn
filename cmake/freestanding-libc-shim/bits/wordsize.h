/* Freestanding stand-in for glibc's <bits/wordsize.h>.
 *
 * Only reached through the host libstdc++ headers on bare-metal ports.  When
 * the host C headers are exposed behind this shim, forward to the real one so
 * the word size matches the header set that is actually in use; otherwise the
 * word size follows the target the compiler is building for, not the host.
 */
#pragma once

#if __has_include_next(<bits/wordsize.h>)
#include_next <bits/wordsize.h>
#else
#ifndef __WORDSIZE
#if defined(__SIZEOF_POINTER__) && __SIZEOF_POINTER__ == 4
#define __WORDSIZE 32
#define __WORDSIZE_TIME64_COMPAT32 1
#else
#define __WORDSIZE 64
#endif
#endif
#endif
