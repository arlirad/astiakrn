#pragma once

// assert.h for the freestanding ppc kernel.  Clang ships no C library
// headers, and the vendored zstd headers include <assert.h>; a failed
// assertion parks the CPU until the debugger looks at it.

#ifdef __cplusplus
extern "C" {
#endif

void astia_assert_failed(const char* expression, const char* file, unsigned line);

#ifdef __cplusplus
}
#endif

#ifdef NDEBUG
#define assert(expression) ((void) 0)
#else
#define assert(expression) \
    ((expression) ? (void) 0 : astia_assert_failed(#expression, __FILE__, __LINE__))
#endif
