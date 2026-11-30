#include <astia/atomic.hpp>
#include <astia/core/rcu_runtime.hpp>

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
