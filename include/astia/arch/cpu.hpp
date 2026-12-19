#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    /// CPU primitives, provided by the selected arch
    /// (src/arch/<arch>/cpu.cpp): halt, interrupt gating, and later the
    /// identity/per-CPU state that SMP bringup needs.
    ///
    /// The static methods act on the CPU the code is currently running on —
    /// the boot CPU until SMP gives every logical CPU an identity. As SMP
    /// lands this class also becomes the representation of a CPU (identity,
    /// per-CPU data) while the primitives stay as they are.
    class cpu {
        public:
        /// Wait for the next interrupt (`hlt` / `wfi`). With the gate closed
        /// this halts until an NMI — the "park forever" building block for
        /// idle loops and unrecoverable-error paths.
        static void halt();

        /// Open the maskable-interrupt gate (`sti` / DAIF.I clear): from
        /// here on, armed interrupt sources may dispatch at all.
        static void interrupts();

        /// Close the maskable-interrupt gate (`cli` / DAIF.I set). Closing it
        /// is what makes a lock's critical section safe against an interrupt
        /// handler that may take the same lock (see core::spinlock, which
        /// deliberately leaves gating to callers).
        static void nointerrupts();

        /// Architecture-recommended spin-wait hint (`pause` / `yield`).
        /// Used by core locks and queues; no generic code carries the
        /// instruction itself.
        static void relax() noexcept;

        /// Make outstanding write-combining stores visible to a device that
        /// reads the same memory (the display scanning a framebuffer).
        /// x86: store fence + cache write-back/invalidate; AArch64: DSB SY.
        static void flush_write_combining() noexcept;

        /// Store-ordering fence: earlier stores become visible before later
        /// ones (x86: sfence; AArch64: DSB ST).
        static void store_fence() noexcept;

        /// Full memory fence (x86: mfence; AArch64: DSB SY).
        static void full_fence() noexcept;

        /// Whether the maskable-interrupt gate is currently open
        /// (RFLAGS.IF / DAIF.I): the state to save before nointerrupts() and
        /// restore with interrupts().
        static bool check_interrupts();

        /// Set the ring-0 stack used when entering from usermode.  Stub
        /// architectures may leave this as a no-op until their exception
        /// level transition is implemented.
        static void set_kernel_stack(u64 stack_top);
        /// Account for entry to/exit from an interrupt handler on this CPU.
        static void interrupt_enter();
        static void interrupt_exit();
        /// Whether execution is currently inside an interrupt handler.
        static bool in_interrupt();
        /// Consume the reschedule indication published when the outermost
        /// interrupt returned.  This is deliberately separate from the
        /// scheduler's pending bit: the ISR epilogue can inspect it without
        /// making a C call while its register frame is still live.
        static bool consume_should_yield();
        static void request_reschedule();
        /// Publish that `cpu_index` has entered or left the scheduler
        /// lifecycle, which is the predicate remote reschedule IPIs target.
        /// `note_offline` must run before the CPU stops accepting interrupts.
        static void note_online(u32 cpu_index);
        static void note_offline(u32 cpu_index);
        /// Ask this CPU to schedule at the next safe return boundary.
        static void request_local_reschedule();
        /// Consume this CPU's deferred scheduling request.
        static bool consume_reschedule();

        /// Logical CPU index assigned during SMP bring-up.  The value is
        /// CPU-local and remains stable for the lifetime of the CPU.
        static u32 current_index();
    };

    /// Scoped mask of the maskable-interrupt gate: nointerrupts() on
    /// construction, the prior state restored on destruction. This is the
    /// interrupt half of a critical section that spans core::spinlock — mask
    /// *before* taking the lock, so an interrupt handler on this CPU cannot
    /// deadlock on a lock this CPU already holds:
    ///
    ///     astia::arch::interrupt_guard gate;      // interrupts off
    ///     core::spinlock_guard lock_guard(lock);  // then take the lock
    ///     ...
    ///
    /// Non-copyable and non-movable: a copy or move would restore the gate
    /// in the wrong frame's destructor.
    class interrupt_guard {
        public:
        interrupt_guard() : _open(cpu::check_interrupts()) {
            // Only the guard that actually opened the gate owns the mask.
            // Calling nointerrupts() unconditionally increments the port's
            // nesting count without a matching decrement (unlock() is a
            // no-op when _open is false), so every nested guard would leak
            // one level and the count would never reach zero again.
            if (_open)
                cpu::nointerrupts();
        }

        ~interrupt_guard() {
            unlock();
        }

        interrupt_guard(const interrupt_guard&)            = delete;
        interrupt_guard& operator=(const interrupt_guard&) = delete;

        void unlock() {
            if (_open) {
                cpu::interrupts();

                _open = false;
            }
        }

        bool was_open() const {
            return _open;
        }

        void release_masked() {
            _open = false;
        }

        private:
        bool _open; // was the gate open when we masked it?
    };
} // namespace astia::arch
