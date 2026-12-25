#pragma once

#include <astia/common.hpp>

namespace astia::core {
    /// Return value used by request handlers. Notifications do not use it.
    enum class mediator_result : u8 {
        pass,
        stop,
    };

    namespace detail {
        template <class Event>
        class notification_channel {
            public:
            using handler = typename Event::handler;

            bool subscribe(const char* id, i16 priority, handler call) {
                if (id == nullptr || call == nullptr || count_ == capacity)
                    return false;

                for (usz i = 0; i < count_; ++i) {
                    if (same(entries_[i].id, id))
                        return false;
                }

                usz at = count_;
                while (at > 0 && entries_[at - 1].priority > priority)
                    --at;

                for (usz i = count_; i > at; --i)
                    entries_[i] = entries_[i - 1];

                entries_[at] = entry{id, priority, call};
                ++count_;
                return true;
            }

            bool unsubscribe(const char* id) {
                if (id == nullptr)
                    return false;

                for (usz i = 0; i < count_; ++i) {
                    if (!same(entries_[i].id, id))
                        continue;

                    for (usz j = i + 1; j < count_; ++j)
                        entries_[j - 1] = entries_[j];

                    --count_;
                    return true;
                }

                return false;
            }

            template <typename... Args>
            void notify(Args&&... args) const {
                for (usz i = 0; i < count_; ++i)
                    Event::invoke(entries_[i].call,
                                  static_cast<Args&&>(args)...);
            }

            private:
            struct entry {
                const char* id = nullptr;
                i16         priority = 0;
                handler     call = nullptr;
            };

            static constexpr usz capacity = 16;

            static constexpr bool same(const char* a, const char* b) {
                if (a == b)
                    return true;
                if (a == nullptr || b == nullptr)
                    return false;
                while (*a != '\0' && *a == *b) {
                    ++a;
                    ++b;
                }
                return *a == *b;
            }

            entry entries_[capacity]{};
            usz   count_ = 0;
        };

        template <class Event>
        struct notification_storage {
            notification_channel<Event> channel;
        };
    } // namespace detail

    /// Compile-time typed mediator with per-instance notification channels.
    template <class... Notifications>
    class mediator : private detail::notification_storage<Notifications>... {
        private:
        template <class Event>
        detail::notification_channel<Event>& channel() {
            return detail::notification_storage<Event>::channel;
        }

        template <class Event>
        const detail::notification_channel<Event>& channel() const {
            return detail::notification_storage<Event>::channel;
        }

        public:
        template <class Event>
        bool subscribe(const char* id, i16 priority,
                       typename Event::handler call) {
            return channel<Event>().subscribe(id, priority, call);
        }

        template <class Event>
        bool unsubscribe(const char* id) {
            return channel<Event>().unsubscribe(id);
        }

        template <class Event, typename... Args>
        void notify(Args&&... args) const {
            channel<Event>().notify(static_cast<Args&&>(args)...);
        }
    };
} // namespace astia::core
