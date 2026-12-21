/* Freestanding stand-in for glibc's <bits/wordsize.h>.
 *
 * Only reached through the host libstdc++ headers on bare-metal ports.  The
 * word size follows the TARGET the compiler is building for, never the host:
 * the host header keys on __x86_64__, so forwarding to it reports 32 bits for
 * every non-x86 target - wrong for aarch64/riscv64/mips64/ppc64 and right only
 * by accident for the 32-bit ports.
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
