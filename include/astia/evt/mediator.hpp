#pragma once

#include <astia/evt/channel.hpp>
#include <astia/evt/handler.hpp>
#include <astia/evt/subscription.hpp>

namespace astia::evt {
    class mediator {
        public:
        template <class Handler>
        subscription subscribe() {
            using event = typename Handler::event_type;
            channel<event>* target = find_or_create<event>();
            if (target == nullptr)
                return {};

            usz index = 0;
            u32 generation = 0;
            if (!target->subscribe(Handler::entry, index, generation))
                return {};

            return subscription(*this, slot_for<event>(), index, generation,
                                &remove<event>);
        }

        template <class Event, typename... Args>
        void notify(Args&&... args) const {
            const channel<Event>* target = find<Event>();
            if (target != nullptr)
                target->notify(static_cast<Args&&>(args)...);
        }

        private:
        static constexpr usz capacity = 8;
        static constexpr usz storage_size = 512;

        struct slot {
            const void* key = nullptr;
            u64         fingerprint = 0;
            void (*destroy)(void*) = nullptr;
            alignas(16) unsigned char storage[storage_size]{};
        };

        template <class Event>
        static const void* key() {
            static const char identity = 0;
            return &identity;
        }

        template <usz Size>
        static consteval u64 hash_signature(const char (&signature)[Size]) {
            u64 hash = 1469598103934665603ull;
            for (usz index = 0; index + 1 < Size; ++index) {
                hash ^= static_cast<u8>(signature[index]);
                hash *= 1099511628211ull;
            }
            return hash;
        }

        template <class Event>
        static consteval u64 fingerprint() {
            return hash_signature(__PRETTY_FUNCTION__);
        }

        template <class Event>
        static constexpr usz bucket() {
            return static_cast<usz>(fingerprint<Event>() & (capacity - 1));
        }

        template <class Event>
        static void destroy(void* value) {
            static_cast<channel<Event>*>(value)->~channel<Event>();
        }

        template <class Event>
        channel<Event>* find_or_create() {
            const void* identity = key<Event>();
            const u64 type_fingerprint = fingerprint<Event>();
            const usz start = bucket<Event>();
            for (usz probe = 0; probe < capacity; ++probe) {
                const usz index = (start + probe) % capacity;
                if (slots_[index].key == identity &&
                    slots_[index].fingerprint == type_fingerprint)
                    return reinterpret_cast<channel<Event>*>(slots_[index].storage);
            }

            for (usz probe = 0; probe < capacity; ++probe) {
                const usz index = (start + probe) % capacity;
                if (slots_[index].key != nullptr)
                    continue;

                static_assert(sizeof(channel<Event>) <= storage_size);
                auto* value = new (slots_[index].storage) channel<Event>{};
                slots_[index].key         = identity;
                slots_[index].fingerprint = type_fingerprint;
                slots_[index].destroy     = &destroy<Event>;
                return value;
            }
            return nullptr;
        }

        template <class Event>
        const channel<Event>* find() const {
            const void* identity = key<Event>();
            const u64 type_fingerprint = fingerprint<Event>();
            const usz start = bucket<Event>();
            for (usz probe = 0; probe < capacity; ++probe) {
                const slot& current = slots_[(start + probe) % capacity];
                if (current.key == identity &&
                    current.fingerprint == type_fingerprint)
                    return reinterpret_cast<const channel<Event>*>(current.storage);
            }
            return nullptr;
        }

        template <class Event>
        usz slot_for() const {
            const void* identity = key<Event>();
            const u64 type_fingerprint = fingerprint<Event>();
            const usz start = bucket<Event>();
            for (usz probe = 0; probe < capacity; ++probe) {
                const usz index = (start + probe) % capacity;
                if (slots_[index].key == identity &&
                    slots_[index].fingerprint == type_fingerprint)
                    return index;
            }
            return capacity;
        }

        template <class Event>
        static void remove(mediator& owner, usz slot, usz index, u32 generation) {
            if (slot < capacity && owner.slots_[slot].key == key<Event>() &&
                owner.slots_[slot].fingerprint == fingerprint<Event>())
                reinterpret_cast<channel<Event>*>(owner.slots_[slot].storage)
                    ->unsubscribe(index, generation);
        }

        slot slots_[capacity]{};
    };

    inline void subscription::reset() {
        if (owner_ != nullptr && remove_ != nullptr)
            remove_(*owner_, slot_, index_, generation_);
        owner_ = nullptr;
    }
} // namespace astia::evt
