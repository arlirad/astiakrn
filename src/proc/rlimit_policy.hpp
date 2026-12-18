#pragma once

#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/common.hpp>
#include <astia/proc/user_layout.hpp>
#include <astia/resource_limits.hpp>

namespace astia::proc {
    inline constexpr u64 rlimit_infinity      = ~u64{0};
    inline constexpr u64 rlimit_stack_ceiling = user_stack_bytes;
    inline constexpr u64 rlimit_nproc_ceiling = resource_limits::policy::process_rlimit;

    /// Resource limits and kernel ceilings relevant to a setrlimit decision.
    struct rlimit_policy_state {
        astia_rlimit nofile;
        astia_rlimit address_space;
        astia_rlimit stack;
        astia_rlimit file_size;
        astia_rlimit process_count;
        u64          mapped_bytes = 0;
        u32          max_nofile   = 0;
    };

    /// Authorized resource change or the errno that rejects it.
    struct rlimit_policy_result {
        astia_rlimit value{};
        i64          error = 0;

        explicit operator bool() const {
            return error == 0;
        }
    };

    constexpr bool rlimit_is_known(i32 resource) {
        return resource >= 0 && resource < RLIMIT_NLIMITS;
    }

    /// Resources whose value is stored per process and consulted by an
    /// enforcement point.
    constexpr bool rlimit_is_stored(i32 resource) {
        switch (resource) {
        case RLIMIT_NOFILE:
        case RLIMIT_AS:
        case RLIMIT_STACK:
        case RLIMIT_FSIZE:
        case RLIMIT_NPROC:
            return true;
        default:
            return false;
        }
    }

    /// Value reported for recognised resources without an enforcement point.
    constexpr astia_rlimit rlimit_documented_default(i32 resource) {
        switch (resource) {
        case RLIMIT_CPU:
        case RLIMIT_DATA:
        case RLIMIT_RSS:
        case RLIMIT_LOCKS:
        case RLIMIT_SIGPENDING:
        case RLIMIT_RTTIME:
        case RLIMIT_MEMLOCK:
            // MEMLOCK has no resource to bound: with no swap every resident
            // page is already unevictable, so locking one costs nothing and
            // a zero limit would only reject valid mlock calls.
            return {rlimit_infinity, rlimit_infinity};
        default:
            return {0, 0};
        }
    }

    inline astia_rlimit rlimit_stored_value(i32                        resource,
                                            const rlimit_policy_state& state) {
        switch (resource) {
        case RLIMIT_NOFILE:
            return state.nofile;
        case RLIMIT_AS:
            return state.address_space;
        case RLIMIT_STACK:
            return state.stack;
        case RLIMIT_FSIZE:
            return state.file_size;
        default:
            return state.process_count;
        }
    }

    inline astia_rlimit rlimit_hard_ceiling(i32                        resource,
                                            const rlimit_policy_state& state) {
        switch (resource) {
        case RLIMIT_NOFILE:
            return {0, state.max_nofile};
        case RLIMIT_STACK:
            return {0, rlimit_stack_ceiling};
        case RLIMIT_NPROC:
            return {0, rlimit_nproc_ceiling};
        default:
            return {0, rlimit_infinity};
        }
    }

    /// Report the current value of a recognised resource.  Unknown identifiers
    /// return false so the syscall layer can report -EINVAL.
    inline bool read_rlimit(i32 resource, const rlimit_policy_state& state,
                            astia_rlimit& out) {
        if (!rlimit_is_known(resource))
            return false;

        out = rlimit_is_stored(resource) ? rlimit_stored_value(resource, state)
                                         : rlimit_documented_default(resource);

        return true;
    }

    /// Round a requested RLIMIT_STACK down to the pages the main-thread stack
    /// can occupy below the fixed user stack top.
    constexpr u64 rlimit_stack_mapping_bytes(u64 current) {
        const u64 clamped = current > user_stack_bytes ? user_stack_bytes : current;

        return clamped & ~(static_cast<u64>(mm::page_size) - 1);
    }

    /// Validate a requested limit against the kernel ceilings and the caller's
    /// privilege. Unprivileged callers may not raise the hard limit; privileged
    /// callers may raise it up to the kernel ceiling.
    inline rlimit_policy_result evaluate_rlimit(i32                        resource,
                                                const astia_rlimit&        requested,
                                                const rlimit_policy_state& state,
                                                bool                       privileged) {
        if (requested.current > requested.maximum)
            return {{}, -EINVAL};

        if (!rlimit_is_known(resource))
            return {{}, -EINVAL};

        if (!rlimit_is_stored(resource)) {
            const astia_rlimit fixed = rlimit_documented_default(resource);

            if (requested.current == fixed.current && requested.maximum == fixed.maximum)
                return {requested, 0};

            return {{}, -EPERM};
        }

        const astia_rlimit current = rlimit_stored_value(resource, state);
        const astia_rlimit ceiling = rlimit_hard_ceiling(resource, state);

        if (requested.maximum > ceiling.maximum)
            return {{}, -EINVAL};

        if (requested.maximum > current.maximum && !privileged)
            return {{}, -EPERM};

        if (resource == RLIMIT_AS && requested.current < state.mapped_bytes)
            return {{}, -EINVAL};

        return {requested, 0};
    }
} // namespace astia::proc
