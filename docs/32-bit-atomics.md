# 64-bit atomics on 32-bit targets

Survey for issue #385.  Policy: on ILP32 prefer word-sized atomics (`usz`,
`unsigned long`, `atomic<usz>`) so the operation is native and lock-free; keep
`alignas(8)` for genuinely 64-bit values; design around 64-bit atomics when a
32-bit formulation exists.

## Inventory and classification

`atomic<u64>` / `atomic_ref<u64>` appears ~67 times in the kernel.  They fall
into three groups:

- **Genuinely 64-bit (kept):** RCU epochs and versions (`rcu_grace`,
  `rcu_domain`, `rcu/tree`), MPMC queue positions and slot sequences,
  AIO ring indices and masks, cancellation generations, completion
  generations, net tx-path generation, thread tick counters, futex tickets,
  tmpfs inode numbers.  These are monotonic counters or position tags where a
  32-bit wrap is a correctness hazard.
- **Converted to native width:** buddy and frame-allocator bitmaps
  (`word_t` = `usz`), the slab allocator bitmap (this audit: `u64` words ->
  `usz` words, `atomic_ref<usz>`), `cpu_mask` words (`atomic<usz>`).
- **Bitmaps/count words that must stay 64-bit:** none found beyond the above.

## Alignment

`astia::atomic<T>` forces 8-byte alignment for 8-byte storage on every ABI
(`atomic.hpp`), so wrapper-held atomics are always safe.  Raw `u64` fields
touched through `atomic_ref<u64>` depend on their declaration:

- already aligned: `rcu_grace::_epoch`, `completion::generation_`,
  `tx_path::_generation`, mpmc slots/positions (cache-line aligned),
  AIO ring members, `net.cpp` counter, `eventfd` value, `cancellation`
  generation, `rcu_domain::_epoch`;
- fixed by this audit: `thread::_user_ticks`/`_system_ticks`,
  `tmpfs next_inode`, futex `next_ticket`.

## `-Watomic-alignment`

The warning is **type-based**: on ILP32 the `u64*` an `atomic_ref<u64>` carries
has ABI alignment 4 even when the object is `alignas(8)`, so enabling the
warning flags every 8-byte atomic regardless of the declarations.  The i686
toolchain therefore keeps `-Wno-atomic-alignment`, now with the justification
in the toolchain file and the audit above behind it.  The flag can be revisited
for targets whose pointer types are naturally 8-aligned.

## Emulation runtimes

A 32-bit target that lowers 8-byte atomics to the compiler's generic
`__atomic_*` entry points must provide them:

- i686: `src/arch/i686/support.cpp` (interrupt-masked two-word access, exact
  six-argument compare-exchange ABI).  Reproducer:
  `kernel/scripts/run-frame-allocator-32.sh` (PASS).
- riscv32: `src/arch/riscv32/atomic64.cpp`.
- ppc: `src/arch/ppc/runtime.cpp`.
- **Open item - mips32:** no 64-bit atomic runtime in `src/arch/mips/`.  Any
  `atomic_ref<u64>` instantiated for mips32 would rely on a libatomic that the
  port does not link; check before using 8-byte atomics there.
