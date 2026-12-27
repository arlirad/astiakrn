#include "registry.hpp"

#include <astia/api/errno.h>

#include "ring.hpp"
#include "runner.hpp"

namespace astia::io::aio::registry {
    extern "C" {
    extern const operation_descriptor* const __start_astia_aio_handlers[];
    extern const operation_descriptor* const __stop_astia_aio_handlers[];
    }

    namespace {
        [[gnu::used, gnu::retain, gnu::section("astia_aio_handlers")]]
        const operation_descriptor* const handler_section_anchor = nullptr;

        operation_descriptor discovered[opcode_count]{};
        bool                 discovered_ready = false;

        void discover() {
            if (discovered_ready)
                return;

            const operation_descriptor* const* start = __start_astia_aio_handlers;
            const operation_descriptor* const* stop  = __stop_astia_aio_handlers;

            if (start == nullptr || stop == nullptr || start > stop) {
                discovered_ready = true;

                return;
            }

            const usz count = static_cast<usz>(stop - start);

            for (usz index = 0; index < count; ++index) {
                const operation_descriptor* entry = start[index];

                if (entry != nullptr && valid_opcode(entry->id))
                    discovered[static_cast<usz>(entry->id)] = *entry;
            }

            discovered_ready = true;
        }
    } // namespace

    const operation_descriptor* entries() {
        discover();

        return discovered;
    }

    usz size() {
        discover();

        return opcode_count;
    }

    namespace {
        /// One dense slot per opcode, filled from the link section on first
        /// use.  Dispatch is then a single indexed load instead of a scan of
        /// every descriptor, matching the syscall table's flat layout.
        constinit core::handler_table<aio_domain> table;

        bool ready() {
            return table.ready() || table.build(entries(), size());
        }
    } // namespace

    bool valid() {
        return ready();
    }

    bool dispatch(ring::ring_slot& slot, astia_rings* ring, const astia_sqe& sqe) {
        if (!ready())
            return ring::cq_post_guarded(ring, sqe.user_data, -ENOSYS);

        if (!valid_opcode(static_cast<opcode>(sqe.op)))
            return ring::cq_post_guarded(ring, sqe.user_data, -ENOSYS);

        const operation_descriptor* entry = table.find(static_cast<opcode>(sqe.op));
        if (entry == nullptr)
            return ring::cq_post_guarded(ring, sqe.user_data, -ENOSYS);

        auto state = runner::make_state(slot, sqe.user_data);
        if (!state)
            return false;

        const core::cltoken token = runner::token(state.get());

        if (token.canceled())
            return ring::cq_post_guarded(ring, sqe.user_data, -ECANCELED);

        return runner::launch(entry->entry(slot, ring, sqe, token),
                              static_cast<mm::shptr<runner::detached_state>&&>(state),
                              slot, ring, sqe);
    }
} // namespace astia::io::aio::registry

namespace astia::io::aio {
    bool validate_descriptors(const operation_descriptor* entries, usz count) {
        return validate_manifest(entries, count);
    }
} // namespace astia::io::aio
