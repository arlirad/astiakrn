#pragma once

#include <astia/arch/cpu.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/net/netdev.hpp>
#include <astia/rcu/vector.hpp>

namespace astia::net {
    class link;

    /// Non-owning interface table.
    ///
    /// Writers serialize the whole membership check plus insert/remove under
    /// `_publisher_lock`; the table itself is a copy-on-write `rcu::vector`
    /// snapshot.  A reader pins one snapshot for the lifetime of a `reader`
    /// and therefore observes a complete table: a device name maps to at most
    /// one entry, and slots never point at a partially updated neighbour.
    /// Entries are borrowed, so a saved pointer stays valid only while the
    /// device remains registered.  `unregister_device()` waits for in-flight
    /// snapshots to drain, so the caller may unmap the device once it returns.
    class registry final {
        struct entry {
            mm::shptr<netdev> value{};
        };

        using device_vector = rcu::vector<entry, 8>;

        public:
        static constexpr u32 max_devices = 32;

        /// Snapshot view for a multi-step read such as interface enumeration.
        /// The table cannot change shape underneath the view.
        class reader {
            public:
            explicit reader(const registry& owner) : _view(owner._devices) {}

            reader(const reader&)            = delete;
            reader& operator=(const reader&) = delete;

            u32 count() const {
                return _view.size();
            }

            netdev* at(u32 index) const {
                return index < _view.size() ? _view.at(index).value.get() : nullptr;
            }

            /// One-based interface index used on the wire, 0 when absent.
            u32 index_of(const netdev& device) const {
                for (u32 index = 0; index < _view.size(); ++index) {
                    if (_view.at(index).value.get() == &device)
                        return index + 1;
                }

                return 0;
            }

            /// One-based index of the device owning `value`, 0 when the
            /// link is not registered (a test link, or a detached device).
            u32 index_of(const link& value) const {
                for (u32 index = 0; index < _view.size(); ++index) {
                    const netdev* device = _view.at(index).value.get();

                    if (device != nullptr && device->attached() == &value)
                        return index + 1;
                }

                return 0;
            }

            private:
            device_vector::reader _view;
        };

        bool register_device(netdev& device) {
            if (!device.valid())
                return false;

            core::spinlock_guard guard(_publisher_lock);

            {
                const device_vector::reader view{_devices};

                if (const entry* found = find_device(view, device); found != nullptr)
                    return found->value.get() == &device;

                if (view.size() >= max_devices)
                    return false;
            }

            entry slot{};

            slot.value = mm::shptr<netdev>::borrowed(&device);

            device_vector::writer writer{_devices};

            return writer.push_back(slot);
        }

        bool unregister_device(netdev& device) {
            mm::shptr<netdev> retiring{};

            {
                core::spinlock_guard guard(_publisher_lock);

                {
                    const device_vector::reader view{_devices};
                    const entry*                found = find_value(view, device);

                    if (found == nullptr)
                        return false;

                    retiring = found->value;
                }

                device_vector::writer writer{_devices};

                (void) writer.erase(
                    [&device](const entry& slot) { return slot.value.get() == &device; });
            }

            // Every pinned snapshot and in-flight reader holds a reference;
            // wait for them to drain before the caller unmaps the device.
            mm::shweak<netdev> watch = retiring.weak();

            retiring = {};

            while (!watch.expired()) {
                arch::cpu::relax();
            }

            return true;
        }

        netdev* at(u32 index) const {
            return reader(*this).at(index);
        }

        u32 count() const {
            return reader(*this).count();
        }

        /// One-based interface index used on the wire, 0 when absent.
        u32 index_of(const netdev& device) const {
            return reader(*this).index_of(device);
        }

        /// One-based index of the device owning `value`, 0 when absent.
        u32 index_of(const link& value) const {
            return reader(*this).index_of(value);
        }

        private:
        static bool same_name(const netdev& device, const char* name) {
            if (name == nullptr)
                return false;

            for (u32 index = 0; index < 16; ++index) {
                if (device.name()[index] != name[index])
                    return false;

                if (name[index] == '\0')
                    return true;
            }

            return false;
        }

        static const entry* find_device(const device_vector::reader& view,
                                        const netdev&                device) {
            return view.find([&device](const entry& slot) {
                return slot.value.get() == &device ||
                       same_name(*slot.value, device.name());
            });
        }

        static const entry* find_value(const device_vector::reader& view,
                                       const netdev&                device) {
            return view.find(
                [&device](const entry& slot) { return slot.value.get() == &device; });
        }

        device_vector          _devices;
        mutable core::spinlock _publisher_lock;
    };

    registry& devices();
} // namespace astia::net
