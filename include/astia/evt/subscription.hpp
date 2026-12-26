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

        subscription(const subscription&)            = delete;
        subscription& operator=(const subscription&) = delete;

        subscription(subscription&& other) noexcept
            : owner_(other.owner_), slot_(other.slot_), index_(other.index_),
              generation_(other.generation_), remove_(other.remove_) {
            other.owner_ = nullptr;
        }

        subscription& operator=(subscription&& other) noexcept {
            if (this != &other) {
                reset();

                owner_       = other.owner_;
                slot_        = other.slot_;
                index_       = other.index_;
                generation_  = other.generation_;
                remove_      = other.remove_;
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
            : owner_(&owner), slot_(slot), index_(index), generation_(generation),
              remove_(remove) {}

        mediator* owner_      = nullptr;
        usz       slot_       = 0;
        usz       index_      = 0;
        u32       generation_ = 0;
        remove_fn remove_     = nullptr;
    };
} // namespace astia::evt
