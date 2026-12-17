#pragma once

#include <stddef.h>

// Minimal C string interface for the freestanding ppc kernel.
//
// powerpc-unknown-eabi has no C library headers, so libc++'s <cstring> would
// otherwise leave ::memcpy unresolved.  The functions declared here are the
// ones libcore implements (kernel/src/lib/memory.cpp) plus the common
// string.h names libc++ headers reference; anything declared but not linked
// only fails if something actually calls it.

#define _LIBCPP_STRING_H 1

#ifdef __cplusplus
extern "C" {
#endif

void* memcpy(void* destination, const void* source, size_t count);
void* memmove(void* destination, const void* source, size_t count);
void* memset(void* destination, int value, size_t count);
int   memcmp(const void* first, const void* second, size_t count);

void* memchr(const void* memory, int value, size_t count);

size_t strlen(const char* text);
int    strcmp(const char* first, const char* second);
int    strncmp(const char* first, const char* second, size_t count);
char*  strchr(const char* text, int value);
char*  strrchr(const char* text, int value);
char*  strcpy(char* destination, const char* source);
char*  strncpy(char* destination, const char* source, size_t count);
char*  strcat(char* destination, const char* source);
char*  strncat(char* destination, const char* source, size_t count);
char*  strstr(const char* haystack, const char* needle);

#ifdef __cplusplus
}
#endif
