#pragma once

#include <stddef.h>

// Minimal C standard library interface for the freestanding ppc kernel.
//
// powerpc-unknown-eabi has no C library, so libc++'s <stdlib.h> wrapper finds
// no system header and leaves ldiv_t/ldiv undeclared.  This header supplies
// the types and the declarations the kernel graph references; allocation
// entry points are backed by the kernel heap where they are linked.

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

#ifdef __cplusplus
extern "C" {
#endif

void* malloc(size_t size);
void* calloc(size_t count, size_t size);
void* realloc(void* pointer, size_t size);
void  free(void* pointer);

void abort(void);
void exit(int status);

int       abs(int value);
long      labs(long value);
long long llabs(long long value);

div_t   div(int numerator, int denominator);
ldiv_t  ldiv(long numerator, long denominator);
lldiv_t lldiv(long long numerator, long long denominator);

int           atoi(const char* text);
long          strtol(const char* text, char** end, int base);
unsigned long strtoul(const char* text, char** end, int base);

#ifdef __cplusplus
}
#endif
