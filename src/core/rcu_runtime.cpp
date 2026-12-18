#include <astia/atomic.hpp>
#include <astia/core/rcu_runtime.hpp>
#include <astia/mm/heap.hpp>

#include <new>

#if !defined(ASTIA_HOST_TEST)
#include "panic.hpp"
#endif

namespace astia::core {
    namespace {
        // The domain is 1.5 MiB of per-CPU grace-period state.  A static
        // instance would reserve that in BSS for every boot; allocate it on
        // first use instead.  The scheduler calls this from every CPU, so the
        // pointer is published atomically and a losing racer frees its copy.
        astia::atomic<system_rcu_type*> domain{nullptr};

        // Debug-only pressure block kept allocated for the whole boot.
        [[maybe_unused]] astia::u8* held_pressure = nullptr;

        [[noreturn]] void allocation_failed() {
#if defined(ASTIA_HOST_TEST)
            // Module unit tests have no panic path and never exhaust the host
            // heap; a trap keeps the branch linkable without kernel log code.
            __builtin_trap();
#else
            kpanic("rcu domain allocation failed");
#endif
        }
    } // namespace

    system_rcu_type& system_rcu_domain() {
        system_rcu_type* current = domain.load(astia::memory_order::acquire);
        if (current != nullptr)
            return *current;

#if defined(ASTIA_HEAP_DEBUG)
        // Squeeze the large window so this domain is the last grant: the
        // boundary assert in large_allocator::alloc then checks the real
        // top-of-window placement.  The pressure block is held forever.
        {
            const usz need = (sizeof(system_rcu_type) + 15) & ~usz{15};
            const usz free = mm::heap::capacity() - mm::heap::used();

            if (free > need + 0x10000) {
                auto pressure = mm::heap::alloc(free - need - 0x8000);

                if (pressure)
                    held_pressure = pressure.value;
            }
        }
#endif

        auto* fresh = new (std::nothrow) system_rcu_type{};
        if (fresh == nullptr)
            allocation_failed();

        system_rcu_type* expected = nullptr;

        if (!domain.compare_exchange_strong(expected, fresh,
                                            astia::memory_order::acq_rel))
            delete fresh;

        return *domain.load(astia::memory_order::acquire);
    }

    void system_rcu_quiescent(u32 cpu) {
        system_rcu_domain().quiescent(cpu);
    }

    u32 system_rcu_poll() {
        return system_rcu_domain().poll();
    }
} // namespace astia::core
