#pragma once

#include <astia/evt/channel.hpp>
#include <astia/evt/handler.hpp>
#include <astia/evt/subscription.hpp>

namespace astia::evt {
    extern "C" {
    extern const descriptor __start_astia_evt_handlers[] __attribute__((weak));
    extern const descriptor __stop_astia_evt_handlers[] __attribute__((weak));
    }

    class mediator {
        public:
        mediator() {
            register_handlers();
        }

        mediator(const mediator&) {
            register_handlers();
        }

        mediator& operator=(const mediator&) {
            clear();
            register_handlers();

            return *this;
        }

        mediator(mediator&&) {
            register_handlers();
        }

        mediator& operator=(mediator&& other) {
            if (this != &other) {
                clear();
                register_handlers();
            }

            return *this;
        }

        ~mediator() {
            clear();
        }

        template <class Handler>
        subscription subscribe() {
            using event = typename Handler::event_type;

            return subscribe_entry<event>(Handler::entry);
        }

        template <class Event, typename... Args>
        void notify(Args&&... args) const {
            const channel<Event>* target = find<Event>();
            if (target != nullptr)
                target->notify(static_cast<Args&&>(args)...);
        }

        private:
        void register_handlers() {
            const descriptor* start = __start_astia_evt_handlers;
            const descriptor* stop  = __stop_astia_evt_handlers;

            if (start == nullptr || stop == nullptr || start > stop)
                return;

            for (const descriptor* entry = start; entry != stop; ++entry) {
                if (entry->install != nullptr)
                    entry->install(*this);
            }
        }

        void clear() {
            for (slot& current : slots_) {
                if (current.destroy != nullptr) {
                    current.destroy(current.storage);

                    current = {};
                }
            }
        }

        template <class Derived, class Event>
        friend struct handler;

        template <class Event>
        bool install(typename Event::handler call) {
            channel<Event>* target = find_or_create<Event>();
            if (target == nullptr)
                return false;

            usz index      = 0;
            u32 generation = 0;

            return target->subscribe(call, index, generation);
        }

        template <class Event>
        subscription subscribe_entry(typename Event::handler call) {
            channel<Event>* target = find_or_create<Event>();
            if (target == nullptr)
                return {};

            usz index      = 0;
            u32 generation = 0;

            if (!target->subscribe(call, index, generation))
                return {};

            return subscription(*this, slot_for<Event>(), index, generation,
                                &remove<Event>);
        }

        static constexpr usz capacity     = 8;
        static constexpr usz storage_size = 512;

        struct slot {
            const void* key         = nullptr;
            u64         fingerprint = 0;
            void (*destroy)(void*)  = nullptr;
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
            const usz start            = bucket<Event>();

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
            const usz start            = bucket<Event>();

            for (usz probe = 0; probe < capacity; ++probe) {
                const slot& current = slots_[(start + probe) % capacity];

                if (current.key == identity && current.fingerprint == type_fingerprint)
                    return reinterpret_cast<const channel<Event>*>(current.storage);
            }

            return nullptr;
        }

        template <class Event>
        usz slot_for() const {
            const void* identity = key<Event>();

            const u64 type_fingerprint = fingerprint<Event>();
            const usz start            = bucket<Event>();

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

    template <class Derived, class Event>
    void handler<Derived, Event>::install(mediator& target) {
        (void) target.install<Event>(Derived::entry);
    }
} // namespace astia::evt
