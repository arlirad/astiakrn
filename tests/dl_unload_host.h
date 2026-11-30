#pragma once

#include "../../dl/ld.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct dl_phdr_info;

void        astia_dl_test_reset(void);
int         astia_dl_test_iterate(int (*callback)(struct dl_phdr_info*, size_t, void*),
                                  void* data);
ld_module*  astia_dl_test_module_at(int index);
int         astia_dl_test_module_init(int index, uint64_t base, const Elf64_Phdr* phdr,
                                      uint32_t phnum);
void        astia_dl_test_module_set_tls(int index, uint64_t memsz);
int         astia_dl_test_add_module(uint64_t base, uint64_t span, uint32_t refcount,
                                     int nodelete);
void*       astia_dl_test_add_handle(int root, const int* deps, int ndeps);
int         astia_dl_test_close(void* handle);
int         astia_dl_test_handle_live(void* handle);
int         astia_dl_test_module_used(int index);
int         astia_dl_test_module_pending(int index);
uint32_t    astia_dl_test_module_refcount(int index);
void        astia_dl_test_module_reopen(int index);
int         astia_dl_test_unmap_count(void);
const char* astia_dl_test_error(void);
void        astia_dl_test_set_threads(uint32_t count);
void        astia_dl_test_set_signal_handler(uintptr_t handler);
void        astia_dl_test_set_unmap_result(int result);

#ifdef __cplusplus
}
#endif
