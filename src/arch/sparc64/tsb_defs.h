#ifndef ASTIA_ARCH_SPARC64_TSB_DEFS_H
#define ASTIA_ARCH_SPARC64_TSB_DEFS_H

// TSB geometry shared by traps.S and mmu.cpp: the miss handlers index way 1
// at TSB_WAY_BYTES above way 0 and the TSB register encodes TSB_SIZE_FIELD,
// so both must agree with the C++ constants.
//
// This header must stay preprocessor-only: traps.S includes it through cpp.

#define TSB_ENTRIES 2048
#define TSB_WAYS 2
#define TSB_WAY_BYTES 32768
#define TSB_SIZE_FIELD 2

#endif
