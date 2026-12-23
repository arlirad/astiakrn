# Port boot coverage: local smoke scripts vs CI

Audit for #887 (see also #377 and #376). Enumerated at `origin/main` `71fa57c0`.

Question: for each port, what can be booted locally, and what does CI actually
boot? A port whose only runtime check is a local script is green only on the
machine that ran it.

## Sources

- Local smoke scripts: `scripts/run-*-smoke.sh`.
- Shared QEMU recipe: `cmake/port-qemu.conf`, loaded by `scripts/port-qemu.sh`
  and by the registered boot tests through `cmake/port-qemu.cmake`.
- CI build: the `cross-build` matrix in `.github/workflows/ci.yml` plus the
  dedicated x86_64/i686 jobs.
- CI boot: `.github/workflows/boot.yml` (integration tree).
- Locally registered QEMU boot tests: `astia_add_qemu_boot_test` in
  `tests/CMakeLists.txt` and `add_test` in `modules/*/CMakeLists.txt`.

## Coverage per port

| port (toolchain) | local smoke scripts | CI build | CI boot | registered boot tests |
|---|---|---|---|---|
| x86_64-pc | none (uses ctest) | yes (main job) | `astia_initrd_boot` only | 27 in `tests/CMakeLists.txt` + module QEMU tests |
| i686-pc | `run-i686-pc`, `-init-exec`, `-init-fault`, `-init-sigreturn` | yes (matrix + dedicated configure job) | none | none |
| aarch64-virt | `run-aarch64-virt`, `-generic`, `-libc`, `-fp` | yes | none | none |
| armv7-virt | `run-armv7-virt` | yes | none | none |
| armv7-sun4i | `run-sun4i`, `run-sun4i-generic` | no (matrix builds armv7/virt only) | none | none |
| mips-malta | `run-mips-malta` | yes | none | none |
| mips64-malta | `run-mips64-malta` | yes | none | none |
| ppc-e500 | `run-ppc`, `run-ppc-generic` | yes | none | none |
| ppc64-pseries | `run-ppc64-pseries`, `-init`, `-pci`, `-spawn` | yes | none | none |
| riscv32-virt | `run-riscv32-virt` | yes | none | none |
| riscv64-virt | `run-riscv-virt` | yes | none | none |
| sparc-sun4m | `run-sparc-sun4m` | no | none | none |
| sparc64-sun4u | `run-sparc64-virt` | no | none | none |

## Gaps

1. **Only x86_64 is ever booted in CI.** Every other port has at least one
   local smoke script (12 ports, 23 scripts) but no CI boot. Local green does
   not mean CI green for any of them.
2. **sparc and sparc64 are not even built in CI.** `ci.yml` carries a
   `TODO(sparc)` explaining that those ports need GNU binutils instead of
   clang's integrated assembler and lld. #377 tracks adding the SPARC
   (sun4m) build and boot job.
3. **The sun4i platform variant is not built.** The armv7 matrix entry targets
   `PLATFORM=virt`; `armv7-sun4i` (and its two smoke scripts) has no CI.
4. **x86_64 boot coverage in CI is a single test.** Locally, 27 QEMU boot
   tests are registered (ACPI, GRUB, SMP, initrd containers, module
   syscalls, ...); `boot.yml` runs only `astia_initrd_boot`, so a regression
   in any of the other 26 is CI-invisible.
5. **CI-only path:** `boot.yml` boots inside a full integration tree
   (`astia/toolchain/init-submodules.sh` + kernel overlay), which a bare
   kernel checkout cannot reproduce. That path needs the integration tree;
   conversely nothing in CI covers the bare-kernel path.

## Drift found while reading the scripts

- The QEMU recipe is now shared: every `run-*-smoke.sh` loads
  `port-qemu.conf` through `port_qemu_load`, and the registered boot tests
  read the same file, so machine arguments, memory and default timeouts have
  one definition. The earlier "no single source of truth" drift described in
  #887 is fixed.
- Three scripts still override the recipe timeout for their own reasons:
  `run-aarch64-fp-smoke` (60 s), `run-mips64-malta-smoke` init wait (120 s)
  and `run-ppc64-pci-smoke` (30 s). Each override should either be justified
  in the script or moved into the recipe.
- Ports are named by QEMU targets (`mips-malta`, `sparc-sun4m`, ...) in the
  recipe but by `ARCH`/`PLATFORM` in the build. Nothing checks that every
  toolchain has a recipe entry; a new port can silently fall back to
  script-specific defaults.

## Recommendations

1. Add a boot job to CI for at least one port per architecture already in the
   build matrix, using the same `ctest` targets the smoke scripts drive. Start
   with i686, aarch64 and riscv64 (cheap TCG images, existing scripts).
2. Wire sparc/sparc64 into the matrix once the binutils step exists (#377),
   then give them a boot job too.
3. Either add `armv7-sun4i` to the matrix or state in the port docs that its
   smoke scripts are developer-only.
4. Grow the x86_64 CI boot set beyond `astia_initrd_boot` - at minimum the
   gzip/zstd initrd variants and one SMP test, which are already registered.
5. Extend the shared recipe check: a configure-time assertion that every
   `cmake/toolchain-*.cmake` port has a `port-qemu.conf` entry, and move the
   three per-script timeout overrides into the recipe with comments.

The workflow changes cannot be made from an agent session (the OAuth token
lacks the workflow scope); this document is the hand-off for the CI owner.
