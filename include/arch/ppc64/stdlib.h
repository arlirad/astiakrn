#pragma once

// Freestanding <stdlib.h> for the ppc64 port: the host glibc header assumes
// x86-64 type widths, which clash with the powerpc64 target.  Only the
// functions the kernel's vendored code uses are declared.
#include <stddef.h>

void* malloc(size_t size);
void* calloc(size_t count, size_t size);
void* realloc(void* pointer, size_t size);
void  free(void* pointer);

void abort(void) __attribute__((__noreturn__));
void exit(int status) __attribute__((__noreturn__));
