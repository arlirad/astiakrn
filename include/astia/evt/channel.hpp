#pragma once

#include <astia/common.hpp>

namespace astia::evt {
    template <class Event>
    class channel {
        public:
        using handler = typename Event::handler;

        bool subscribe(handler call, usz& index, u32& generation) {
            if (call == nullptr || active_count_ == capacity)
                return false;

            for (usz i = 0; i < capacity; ++i) {
                if (entries_[i].used)
                    continue;

                entries_[i].call         = call;
                entries_[i].used         = true;
                entries_[i].generation   = ++generation_source_;
                active_[active_count_++] = i;
                index                    = i;
                generation               = entries_[i].generation;

                return true;
            }

            return false;
        }

        void unsubscribe(usz index, u32 generation) {
            if (index >= capacity || !entries_[index].used ||
                entries_[index].generation != generation)
                return;

            for (usz position = 0; position < active_count_; ++position) {
                if (active_[position] != index)
                    continue;

                active_[position] = active_[--active_count_];
                entries_[index]   = {};

                return;
            }
        }

        template <typename... Args>
        void notify(Args&&... args) const {
            for (usz position = 0; position < active_count_; ++position) {
                const entry& current = entries_[active_[position]];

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
        entry                entries_[capacity]{};
        usz                  active_[capacity]{};
        usz                  active_count_      = 0;
        u32                  generation_source_ = 0;
    };
} // namespace astia::evt
