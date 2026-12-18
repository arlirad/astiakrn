#pragma once

// Freestanding <stdio.h> for the ppc64 port.  The host glibc header assumes
// x86-64 type widths.  The kernel has no stdio implementation; this only
// satisfies headers that include it (libc++ <cstdio>, vendored miniz) with
// declarations that fail at link time if something actually calls them.
#include <stdarg.h>
#include <stddef.h>

typedef struct __astia_file FILE;

#define EOF (-1)

#ifdef __cplusplus
extern "C" {
#endif

extern FILE* stdin;
extern FILE* stdout;
extern FILE* stderr;

int printf(const char* format, ...);
int fprintf(FILE* stream, const char* format, ...);
int sprintf(char* buffer, const char* format, ...);
int snprintf(char* buffer, size_t size, const char* format, ...);
int vprintf(const char* format, va_list arguments);
int vfprintf(FILE* stream, const char* format, va_list arguments);
int vsprintf(char* buffer, const char* format, va_list arguments);
int vsnprintf(char* buffer, size_t size, const char* format, va_list arguments);

int puts(const char* text);
int fputs(const char* text, FILE* stream);
int putchar(int value);
int fputc(int value, FILE* stream);
int getchar(void);
int fgetc(FILE* stream);

FILE*  fopen(const char* path, const char* mode);
int    fclose(FILE* stream);
size_t fread(void* buffer, size_t size, size_t count, FILE* stream);
size_t fwrite(const void* buffer, size_t size, size_t count, FILE* stream);
int    fseek(FILE* stream, long offset, int origin);
long   ftell(FILE* stream);
int    fflush(FILE* stream);
void   perror(const char* text);

#ifdef __cplusplus
}
#endif
