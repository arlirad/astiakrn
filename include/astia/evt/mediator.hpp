#pragma once

#include <astia/common.hpp>

namespace astia::evt {
    class mediator;

    class subscription {
        public:
        subscription() = default;
        ~subscription() {
            reset();
        }

        subscription(const subscription&) = delete;
        subscription& operator=(const subscription&) = delete;

        subscription(subscription&& other) noexcept
            : owner_(other.owner_), slot_(other.slot_), index_(other.index_),
              generation_(other.generation_), remove_(other.remove_) {
            other.owner_ = nullptr;
        }

        subscription& operator=(subscription&& other) noexcept {
            if (this != &other) {
                reset();
                owner_      = other.owner_;
                slot_       = other.slot_;
                index_      = other.index_;
                generation_ = other.generation_;
                remove_     = other.remove_;
                other.owner_ = nullptr;
            }
            return *this;
        }

        void reset();

        explicit operator bool() const {
            return owner_ != nullptr;
        }

        private:
        friend class mediator;
        using remove_fn = void (*)(mediator&, usz, usz, u32);

        subscription(mediator& owner, usz slot, usz index, u32 generation,
                     remove_fn remove)
            : owner_(&owner), slot_(slot), index_(index),
              generation_(generation), remove_(remove) {}

        mediator* owner_ = nullptr;
        usz        slot_ = 0;
        usz        index_ = 0;
        u32        generation_ = 0;
        remove_fn  remove_ = nullptr;
    };

    template <class Event>
    class channel {
        public:
        using handler = typename Event::handler;

        bool subscribe(handler call, usz& index, u32& generation) {
            if (call == nullptr || count_ == capacity)
                return false;

            for (usz i = 0; i < capacity; ++i) {
                if (entries_[i].used)
                    continue;

                entries_[i].call       = call;
                entries_[i].used       = true;
                entries_[i].generation = ++generation_source_;
                ++count_;
                index      = i;
                generation = entries_[i].generation;
                return true;
            }
            return false;
        }

        void unsubscribe(usz index, u32 generation) {
            if (index >= capacity || !entries_[index].used ||
                entries_[index].generation != generation)
                return;

            entries_[index] = {};
            --count_;
        }

        template <typename... Args>
        void notify(Args&&... args) const {
            for (const entry& current : entries_) {
                if (current.used)
                    Event::invoke(current.call, static_cast<Args&&>(args)...);
            }
        }

        private:
        struct entry {
            handler call       = nullptr;
            u32     generation = 0;
            bool    used       = false;
        };

        static constexpr usz capacity = 16;
        entry entries_[capacity]{};
        usz   count_ = 0;
        u32   generation_source_ = 0;
    };

    template <class Derived, class Event>
    struct handler {
        using event_type = Event;
        static constexpr typename Event::handler entry = &Derived::handle;
    };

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
            void (*destroy)(void*) = nullptr;
            alignas(16) unsigned char storage[storage_size]{};
        };

        template <class Event>
        static const void* key() {
            static const char identity = 0;
            return &identity;
        }

        template <class Event>
        static void destroy(void* value) {
            static_cast<channel<Event>*>(value)->~channel<Event>();
        }

        template <class Event>
        channel<Event>* find_or_create() {
            const void* identity = key<Event>();
            for (usz index = 0; index < capacity; ++index) {
                if (slots_[index].key == identity)
                    return reinterpret_cast<channel<Event>*>(slots_[index].storage);
            }

            for (usz index = 0; index < capacity; ++index) {
                if (slots_[index].key != nullptr)
                    continue;

                static_assert(sizeof(channel<Event>) <= storage_size);
                auto* value = new (slots_[index].storage) channel<Event>{};
                slots_[index].key     = identity;
                slots_[index].destroy = &destroy<Event>;
                return value;
            }
            return nullptr;
        }

        template <class Event>
        channel<Event>* find() {
            return const_cast<channel<Event>*>(
                static_cast<const mediator*>(this)->find<Event>());
        }

        template <class Event>
        const channel<Event>* find() const {
            const void* identity = key<Event>();
            for (const slot& current : slots_) {
                if (current.key == identity)
                    return reinterpret_cast<const channel<Event>*>(current.storage);
            }
            return nullptr;
        }

        template <class Event>
        usz slot_for() const {
            const void* identity = key<Event>();
            for (usz index = 0; index < capacity; ++index) {
                if (slots_[index].key == identity)
                    return index;
            }
            return capacity;
        }

        template <class Event>
        static void remove(mediator& owner, usz slot, usz index, u32 generation) {
            if (slot < capacity && owner.slots_[slot].key == key<Event>())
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
