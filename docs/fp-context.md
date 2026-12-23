# Floating-point context per port

Audit for astiakrn#897 at `origin/main` 12c5115f (2026-12-23). "Switch" is the
kernel/preemption context switch, "signal" is signal-frame capture and
sigreturn, "fork" is the child context built by `context_prepare_fork` (or the
port equivalent).

| port | switch | signal | fork | evidence / notes |
|---|---|---|---|---|
| aarch64 | no | no | no | `CPACR_EL1.FPEN` is enabled (`src/boot/virt/arch/aarch64/early_boot.cpp:431-439`), but `context.S` is GPR-only, the signal context has no FPSIMD fields, and fork clones the GPR image. #1263 |
| armv7 | yes | yes | yes | `armv7_vfp_save`/`armv7_vfp_restore`, the signal VFP block, and the fork copy of `vfp` (issue #897 comment) |
| i686 | yes | partial | yes | FXSAVE/FXRSTOR in the switch and fork; the signal frame keeps x87 ST/control/status/tag + MXCSR but no XMM while SSE is enabled. #1262 |
| mips | no | no | no | CU1 is enabled for user code (`src/arch/mips/context.S:204`) but no CP1 register or FCSR is saved anywhere. #1265 |
| mips64 | yes | yes | yes | #1138 (switch, FPRs + FCSR) and #1142 (signal/fork) |
| ppc | no | no | no | QEMU e500v2 has no FPR facility; userland is soft-float. #896 |
| ppc64 | yes | no | yes | VSR0-63 + FPSCR/VSCR/VRSAVE in `context.S`; signal capture is still a stub (#520); fork snapshots FP via `astia_ppc64_context_snapshot_fp` (#1023) |
| riscv32 | n/a | n/a | n/a | The port builds `rv32imac_zicsr_zifencei_zicntr`: no F extension, no FPU |
| riscv64 | yes | yes | yes | Trap frames save FPRs/fcsr when FS is dirty, fork copies the FP image, the signal frame carries FPRs/fcsr; `astia_riscv64_context_tls_test` |
| sparc | yes | yes | no | FPU image in `context.S` and the versioned signal v2 extension; `context_prepare_fork` never copies `context::fpu`. #1266 |
| sparc64 | yes | no | no | f0-f30 saved in `context.S`; the signal context has no FP fields. #1264; fork tracked in #1172 |
| x86_64 | yes | yes | yes | FXSAVE/FXRSTOR in the switch and fork; the signal context carries the 512-byte FX area |

## Reading the table

- "yes" means the path preserves the state the port's user ABI can use.
- "partial" means some FP state is preserved and some is not; the note names
  the missing part.
- "n/a" means the port has no FPU to preserve.
- The ppc32 row is a hardware limitation, not a missing implementation: the
  e500v2 model used by the port does not implement the FPR facility.
- Existing tracker issues: #896 (ppc32), #520 (ppc64 signal among other M2
  follow-ups), #1172 (sparc64 fork).

Method: source inspection of each port's `context.S`/`context.hpp`,
`signal_context.h` plus the signal capture/restore implementation, and the
fork preparation path; the issue comments on #897 were cross-checked and the
stale rows corrected. No runtime FP test was available for the ports whose
row is not "yes" in this environment, so the gaps are filed rather than
implemented blind.
