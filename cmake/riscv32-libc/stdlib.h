#pragma once

// Minimal freestanding <stdlib.h> for the bare-metal RISC-V 32-bit build.
// libc++'s <stdlib.h> includes the system header via include_next for the C
// types and functions it re-exports; clang ships none for this target.

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int quot;
    int rem;
} div_t;

typedef struct {
    long quot;
    long rem;
} ldiv_t;

typedef struct {
    long long quot;
    long long rem;
} lldiv_t;

#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1

div_t   div(int numer, int denom);
ldiv_t  ldiv(long numer, long denom);
lldiv_t lldiv(long long numer, long long denom);

void abort(void) __attribute__((__noreturn__));
void exit(int status) __attribute__((__noreturn__));

#ifdef __cplusplus
} // extern "C"
#endif
