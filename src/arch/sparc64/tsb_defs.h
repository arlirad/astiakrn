#ifndef ASTIA_ARCH_SPARC64_TSB_DEFS_H
#define ASTIA_ARCH_SPARC64_TSB_DEFS_H

// TSB geometry shared by traps.S and mmu.cpp: the miss handlers index way 1
// at TSB_WAY_BYTES above way 0 and the TSB register encodes TSB_SIZE_FIELD,
// so both must agree with the C++ constants.
//
// 65536 entries per way (size field 7: 512 << 7) is the hardware maximum.
// The index is VA<28:13>, so the address-space windows are chosen to land in
// different index ranges: kernel image around 0x0000, heap around 0x4000 and
// the direct map around 0x8000.  The base must be 2^(13+7) = 1 MiB aligned;
// the storage is 2 MiB.
//
// This header must stay preprocessor-only: traps.S includes it through cpp.

#define TSB_ENTRIES 65536
#define TSB_WAYS 2
#define TSB_WAY_BYTES 1048576
#define TSB_SIZE_FIELD 7

#endif
