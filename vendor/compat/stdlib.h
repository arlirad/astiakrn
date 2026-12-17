// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Arlirad

/*
 * Minimal freestanding <stdlib.h> for the vendored decoders.
 *
 * Astia builds the decoders with MINIZ_NO_MALLOC and routes zstd allocation
 * through the failing astia_zstd_* boundary, so these declarations exist only
 * to keep the upstream sources readable.  The kernel links no C library.
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void* malloc(size_t size);
void* calloc(size_t count, size_t size);
void* realloc(void* pointer, size_t size);
void  free(void* pointer);

typedef struct {
    long int quot;
    long int rem;
} ldiv_t;

typedef struct {
    long long int quot;
    long long int rem;
} lldiv_t;

ldiv_t  ldiv(long int numerator, long int denominator);
lldiv_t lldiv(long long int numerator, long long int denominator);

#ifdef __cplusplus
}
#endif
