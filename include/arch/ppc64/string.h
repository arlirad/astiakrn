#pragma once

// Freestanding <string.h> for the ppc64 port.  The host glibc header marks
// its declarations __THROW (noexcept), which clashes with clang's implicit
// builtin declarations for this target.  The kernel's own mem* routines are
// declared without noexcept, so match that.
#include <stddef.h>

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
char*  strcpy(char* destination, const char* source);
char*  strncpy(char* destination, const char* source, size_t count);
char*  strcat(char* destination, const char* source);
char*  strncat(char* destination, const char* source, size_t count);
char*  strchr(const char* text, int value);
char*  strrchr(const char* text, int value);
char*  strstr(const char* text, const char* needle);
char*  strerror(int error);

#ifdef __cplusplus
}
#endif
