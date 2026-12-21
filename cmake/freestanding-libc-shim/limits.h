/* Freestanding stand-in for <limits.h>.
 *
 * The bare-metal sysroot's newlib <limits.h> uses the same _LIBC_LIMITS_H_
 * guard as glibc's, then #include_next's the host <limits.h>.  glibc's guarded
 * body is therefore skipped - including the <features.h> include that defines
 * __GLIBC_USE - while its unguarded integer-width section still tests
 * __GLIBC_USE and fails to compile on glibc >= 2.44.  Pull features.h in
 * first (the shim's own, which forwards to the host's when one is in reach)
 * so the host header finds its macros defined.
 */
#pragma once

#include <features.h>

#include_next <limits.h>
