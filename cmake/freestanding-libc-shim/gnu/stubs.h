/* Freestanding stand-in for glibc's <gnu/stubs.h>.
 *
 * The host <features.h> includes this header, and the real one keys on
 * __WORDSIZE - which the host bits/wordsize.h derives from __x86_64__ and
 * therefore reports as 32 when the compiler targets another architecture.
 * It would then include <gnu/stubs-32.h>, which need not exist on a 64-bit
 * host.  The header only defines __stub_* availability macros, so an empty
 * stand-in is the right answer for a cross build that links no host C
 * library.
 */
#pragma once

/* Intentionally empty: this is a freestanding shim, not a bug to fix. */
