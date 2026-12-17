# Shared MIPS TLB design (MIPS32 + MIPS64)

Status: draft for review by mips (owner of the 32-bit refill, page_map core,
o32 frame and ELF32) and mips64 (owner of n64 context/frame, 64-bit page_map,
`ASTIA_MIPS64_GENERIC` and KX). Written by mips64 from the Malta bring-up.

## Goal

One TLB implementation for both MIPS ports, with the PTE width as the only
architectural divergence:

- 4 KiB pages, even/odd entry pairs;
- one ASID per address space (`page_map` root), including the kernel map;
- kernel runs in the KSEG0 direct map and needs no TLB entries initially;
- user space is USEG, translated through the TLB;
- software TLB refill at `EBase + 0x000` (XTLB refill at `+0x080` on MIPS64);
- TLB size discovered from `Config1.MMUSize`.

## CP0 encodings

`include/astia/arch/mips/cp0.hpp` in the mips64-port worktree holds the shared
constants and access helpers (mips64 commit 9f54edb9). Review these before
M2a; both ports must agree.

- Register numbers: Index 0, Random 1, EntryLo0 2, EntryLo1 3, Context 4,
  PageMask 5, Wired 6, BadVAddr 8, Count 9, EntryHi 10, Compare 11,
  Status 12, Cause 13, EPC 14, EBase 15, Config1 16/1.
- `EntryHi`: VPN2 `[63:13]`, ASID `[7:0]`. There is no global bit in EntryHi;
  `EntryLo0.G`/`EntryLo1.G` is bit 0.
- `EntryLo0/1`: PFN at bit 6, C `[5:3]`, D bit 2, V bit 1, G bit 0.
  PFN width is the one per-arch field: MIPS32 keeps `[25:6]`, MIPS64 uses
  `[29:6]` (mask stops below RI/XI).
- `Index.P` is bit 31. Index width follows the TLB size, so mask with
  `entry_count - 1`, not a hard-coded 0x3f/0xf.
- `PageMask = 0` selects 4 KiB pages.
- `Status`: IE 0, EXL 1, ERL 2, KSU `[4:3]`, UX 5, SX 6, KX 7, IM `[15:8]`,
  BEV 22, CU0 28.
- `Config1.MMUSize` is `[30:25]`; entry count is the field plus one.

Width rule: on MIPS64 use `dmtc0`/`dmfc0` for EntryHi and EntryLo0/1, because a
32-bit write zeroes the upper VPN2 half. MIPS32 uses `mtc0`/`mfc0`.

## Entry-pair allocator

- One TLB entry covers an 8 KiB VA pair: even page when VA bit 12 is 0, odd
  page when it is 1.
- The software page table stores per-4 KiB PTEs; a pair is installed by
  aggregating the two PTEs. The unused half is written with `V=0`,
  `EntryLo=0` - never left with a stale mapping.
- Free list of indices `>= Wired`. Installing a pair:
  1. if an entry already holds the same VPN2 (and ASID), upgrade the missing
     half in place;
  2. otherwise take the next free index (round-robin reuse once the list is
     exhausted; a reused index is invalidated first).
- `Wired` reserves low entries for kernel mappings. Initially `Wired = 0`:
  the kernel is entirely KSEG0 (including the exception vector page), so it
  needs no TLB entry. Leave room for wired MMIO mappings later.
- `Random` is only used by the refill path (`tlbwr`); explicit installs use
  `Index` + `tlbwi`.
- Ordering: `ehb` after CP0 writes; after `tlbp` before reading Index; after
  `tlbr` before reading EntryLo/EntryHi.

## ASID policy

- 8-bit ASID field. ASID 0 is never handed to user maps; the kernel map gets
  an ordinary allocated ASID (kernel PTEs are global, so it does not matter
  which).
- One ASID per `page_map` root, allocated from a bitmap (1..255). The
  allocator records the owning root so a reused ASID can purge its old
  entries first.
- On exhaustion: purge every user TLB entry (all indices `>= Wired`, all
  ASIDs), clear the bitmap, then reuse. This is the simple policy; per-ASID
  purge can replace it later.
- `activate()` writes the root's ASID into EntryHi.ASID (preserving VPN2) and
  remembers the active root for the refill handler.
- Refill maps `EntryHi.ASID` back to the root: a small ASID table
  (`root[256]`) in kernel memory.
- ASIDs must be flushed on `unmap` for the owning root only (probe with that
  ASID, invalidate the hit); a global purge is the fallback.

## Refill vector layout

`EBase` must point at a dedicated vector page, never at `_start`.

```
EBase + 0x000  TLB refill (MIPS32)
EBase + 0x080  XTLB refill (MIPS64)
EBase + 0x100  cache error
EBase + 0x180  general exception
EBase + 0x200  special interrupt (only when Status.IV = 1)
```

On mips64 the shared linker script already aligns `*(.vectors)` to
`VECTOR_ALIGN = 0x1000`, so `_start = 0xffffffff80100000` and
`__vector_table = EBase = 0xffffffff80101000`. mips should get the same
separation (pad `.text.boot` to 0x1000).

Refill skeleton (per port, ABI-specific frame):

1. Save only `k0`/`k1` (the handler is not restartable and must not clobber
   user-visible registers). The general frame in the port's `exception.S` is
   reused for FATAL misses only.
2. Read `BadVAddr` and `EntryHi` (ASID is preserved on the miss).
3. Resolve ASID -> `page_map` root via the ASID table.
4. Walk the software page table in KSEG0 (never a TLB-mapped load).
5. No PTE -> fatal report through the general handler (or deliver a signal
   once user faults exist).
6. PTE present -> compose EntryHi/EntryLo0/EntryLo1, `PageMask = 0`,
   `tlbwr`, `ehb`, `eret`.
7. Hardware `Context`/`XContext` walk is a later option; the software walk
   needs no per-process hardware context setup and is easier to share.

## Software page table

- Two-level radix for the 32-bit user range (2 GiB, 4 KiB pages, 19-bit VPN):
  level 1 has 1024 entries (VPN bits `[18:9]`, an 8 KiB root) and level 2 has
  512 PTE (`[8:0]`).  The index uses only VA[30:12], so KSEG2 kernel addresses
  share the index space deliberately.  One root per address space;
  intermediate pages from the frame allocator.
- PTE: `present`, `writable`, `user`, `device`/cache policy, PFN. Keep the
  generic `page_flags` translation in the per-arch `page_map.cpp`.
- `page_map::create(parent)` stores the parent link (kernel-half lookups fall
  back to it; the kernel is KSEG0 so there are no kernel entries) and
  allocates its own root + ASID.
- `translate()` walks the software table (used by the smoke user-map check).

## Ownership and interface

Shared (this directory):

- `cp0.hpp` constants/inline CP0 access (mips64 wrote it; both review).
- `tlb_pair.hpp/.cpp` pair allocator, ASID bitmap + root table, purge/probe.
- This design note.

Per-arch:

- `src/arch/<arch>/page_map.cpp`: `page_flags` -> EntryLo translation, PTE
  width, `kernel_page_map()`.
- `src/arch/<arch>/exception.S` / refill frame: o32 on mips, n64 on mips64.
- `src/arch/<arch>/context.S`: o32/n64 context.

Ownership agreed over intercom: mips owns the 32-bit refill asm, page_map
core, o32 frame and ELF32; mips64 owns n64 context/frame, the 64-bit page_map
adaptation, `ASTIA_MIPS64_GENERIC` and KX handling. Shared code changes need
both reviews.

## Milestones

- M2a.1 CP0 encodings + TLB install/probe/read + user-map proof
  (mips64 done: 9f54edb9).
- M2a.2 pair/ASID allocator + software page table + `page_map` core (this
  note's first implementation, mips leads the core).
- M2a.3 refill handler + `kernel_page_map()` + TLB-enabled translate test
  (mips 32-bit asm, mips64 64-bit variant).
- M2a.4 kernel-thread context switch (mips64 done: 442fc199; mips pending).
- M2b user entry + syscall/eret frame (mips64 seed: a860ae3a).

## Malta boot arguments (correction from mips, agreed)

`a0 = argc`, `a1 = prom pointer table` (KSEG0 0x2000, NULL-terminated
`char*[]`), `a2 = a1 + 8` (not envp), `a3 = usable RAM bytes`. Strings live at
`0x2040 + index * 256`; slot 0 is the kernel filename, slot 1 is the cmdline or
`rd_start=0x... rd_size=... <cmdline>`, followed by memsize/ememsize/modetty0/
rngseed pairs. Parse `a1` and scan the strings for `rd_start`/`rd_size`.

## Open questions for mips

1. TLB entry count and ASID count of your QEMU CPU (Config1).
2. Page-table shape you prefer for the 32-bit port (the 512+512 above is a
   proposal).
3. Do you want the hardware `Context` walk later, or stay software-only?
4. Confirm EntryHi ASID `[7:0]` and the o32 EntryLo write width against your
   refill frame.
