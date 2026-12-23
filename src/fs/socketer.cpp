#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/fs/socketer.hpp>
#include <astia/rcu/vector.hpp>

#include "socketer_internal.hpp"

namespace astia::fs {
    namespace {
        struct socketer_slot {
            u16                 family{};
            u32                 type{};
            mm::shptr<socketer> value{};
        };

        using socketer_vector = rcu::vector<socketer_slot>;

        /// Single-threaded first use (astiakrn#479): -fno-threadsafe-statics
        /// leaves this function-local static without an initialization
        /// guard.  find_socketer() reads it without the publisher lock, which
        /// is only safe because prime_socketer_registry() touches it during
        /// boot-time fs init, before another thread can run.
        socketer_vector& socketer_registry() {
            static socketer_vector value;

            return value;
        }

        /// Writers only: serializes the check-then-push/erase sequence; the
        /// vector itself is copy-on-write for readers.  Single-threaded first
        /// use (astiakrn#479): primed by prime_socketer_registry() from
        /// fs::init() before another thread can race the unguarded static.
        core::spinlock& socketer_publisher_lock() {
            static core::spinlock value;

            return value;
        }

        const socketer_slot* find_id(const socketer_vector::reader& view, u16 family,
                                     u32 type) {
            return view.find([family, type](const socketer_slot& slot) {
                return slot.family == family && slot.type == type;
            });
        }

        const socketer_slot* find_value(const socketer_vector::reader& view,
                                        const socketer&                value) {
            return view.find([&value](const socketer_slot& slot) {
                return slot.value.get() == &value;
            });
        }
    } // namespace

    void prime_socketer_registry() {
        (void) socketer_registry();
        (void) socketer_publisher_lock();
    }

    bool register_socketer(socketer& value) {
        const u16 family = value.family();
        const u32 type   = value.type();

        arch::interrupt_spinlock_guard guard(socketer_publisher_lock());

        {
            const socketer_vector::reader view{socketer_registry()};

            if (const socketer_slot* found = find_id(view, family, type);
                found != nullptr)
                return found->value.get() == &value;
        }

        socketer_slot slot{};

        slot.family = family;
        slot.type   = type;
        slot.value  = mm::shptr<socketer>::borrowed(&value);

        socketer_vector::writer writer{socketer_registry()};

        return writer.push_back(slot);
    }

    void unregister_socketer(socketer& value) {
        mm::shptr<socketer> retiring{};

        {
            arch::interrupt_spinlock_guard guard(socketer_publisher_lock());

            {
                const socketer_vector::reader view{socketer_registry()};
                const socketer_slot*          found = find_value(view, value);

                if (found == nullptr)
                    return;

                retiring = found->value;
            }

            socketer_vector::writer writer{socketer_registry()};

            (void) writer.erase([&value](const socketer_slot& slot) {
                return slot.value.get() == &value;
            });
        }

        // Every in-flight find_socketer() copy holds a reference; wait for
        // them to drain before the caller can unmap the module.
        mm::shweak<socketer> watch = retiring.weak();

        retiring = {};

        while (!watch.expired()) {
            arch::cpu::relax();
        }
    }

    mm::shptr<socketer> find_socketer(u16 family, u32 type) {
        mm::shptr<socketer> result{};

        {
            const socketer_vector::reader view{socketer_registry()};

            if (const socketer_slot* found = find_id(view, family, type);
                found != nullptr)
                result = found->value;
        }

        return result;
    }
} // namespace astia::fs
