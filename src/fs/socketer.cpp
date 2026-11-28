#include <astia/core/spinlock.hpp>
#include <astia/fs/socketer.hpp>
#include <astia/mapping.hpp>

namespace astia::fs {
    namespace {
        constexpr u32 max_socketers = 16;

        socketer*      registry[max_socketers]{};
        core::spinlock registry_lock;
    } // namespace

    bool register_socketer(socketer& value) {
        core::spinlock_guard guard(registry_lock);

        for (socketer* entry : registry) {
            if (entry == nullptr)
                continue;

            if (entry == &value)
                return true;

            if (entry->family() == value.family() && entry->type() == value.type())
                return false;
        }

        for (socketer*& entry : registry) {
            if (entry != nullptr)
                continue;

            entry = &value;

            return true;
        }

        return false;
    }

    void unregister_socketer(socketer& value) {
        core::spinlock_guard guard(registry_lock);

        for (socketer*& entry : registry) {
            if (entry == &value)
                entry = nullptr;
        }
    }

    socketer* find_socketer(u16 family, u32 type) {
        core::spinlock_guard guard(registry_lock);

        for (socketer* entry : registry) {
            if (entry != nullptr && entry->family() == family && entry->type() == type)
                return entry;
        }

        return nullptr;
    }
} // namespace astia::fs
