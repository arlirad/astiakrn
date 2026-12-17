#include <astia/rcu/tree.hpp>

#include "test.hpp"

#include <atomic>
#include <thread>

namespace {
    using astia::u32;
    using astia::u64;
    using astia::rcu::tree;
    using astia::rcu::tree_entry;
} // namespace

ASTIA_TEST(rcu_tree_round_trip) {
    tree<u32, u32> values;

    ASTIA_CHECK(values.insert(7, 3, 70));
    ASTIA_CHECK(!values.insert(7, 4, 71));
    ASTIA_CHECK(values.size() == 1);
    ASTIA_CHECK(values.contains(7));

    auto found = values.retain(7);

    ASTIA_CHECK(found);
    ASTIA_CHECK(found.value == 70);

    u32 removed = 0;

    ASTIA_CHECK(values.remove(7, removed));
    ASTIA_CHECK(removed == 70);
    ASTIA_CHECK(values.size() == 0);
    ASTIA_CHECK(!values.retain(7));

    ASTIA_CHECK(!values.remove(7, removed));
}

ASTIA_TEST(rcu_tree_insert_if_predicate) {
    tree<u32, u32> values;

    ASTIA_CHECK(!values.insert_if(5, 0, 50, [] { return false; }));
    ASTIA_CHECK(!values.contains(5));

    ASTIA_CHECK(values.insert_if(5, 0, 50, [] { return true; }));

    auto found = values.retain(5);

    ASTIA_CHECK(found);
    ASTIA_CHECK(found.value == 50);
}

ASTIA_TEST(rcu_tree_accepts_domain_id_keys_and_assign) {
    tree<astia::pid_t, u32> values;

    const auto pid = astia::pid_from_raw(42);

    ASTIA_CHECK(values.insert(pid, 0, 1));
    ASTIA_CHECK(values.insert_or_assign(pid, 0, 2));

    auto found = values.retain(pid);

    ASTIA_CHECK(found);
    ASTIA_CHECK(found.value == 2);
    ASTIA_CHECK(values.size() == 1);
}

ASTIA_TEST(rcu_tree_handles_64_bit_keys) {
    tree<u64, u32> values;

    const u64 keys[] = {1, 0x1'0000'0000ull, 0xffff'ffff'8000'0000ull};

    for (u32 i = 0; i < 3; ++i) {
        ASTIA_CHECK(values.insert(keys[i], 0, i));
    }

    for (u32 i = 0; i < 3; ++i) {
        auto found = values.retain(keys[i]);

        ASTIA_CHECK(found);
        ASTIA_CHECK(found.value == i);
    }

    ASTIA_CHECK(values.insert_or_assign(keys[1], 0, 7));

    auto found = values.retain(keys[1]);

    ASTIA_CHECK(found);
    ASTIA_CHECK(found.value == 7);
    ASTIA_CHECK(values.size() == 3);
}

ASTIA_TEST(rcu_tree_handles_sparse_keys_in_order) {
    tree<u32, u32> values;

    const u32 keys[] = {0, 1, 3, 7, 8, 64, 255, 256, 4095, 65535, 100000, 4000000000u};

    for (u32 i = sizeof(keys) / sizeof(keys[0]); i != 0; --i) {
        ASTIA_CHECK(values.insert(keys[i - 1], keys[i - 1] + 1, keys[i - 1]));
    }

    ASTIA_CHECK(values.size() == sizeof(keys) / sizeof(keys[0]));

    tree_entry<u32, u32> page[3];

    u64 cursor = 0;
    u32 total  = 0;

    while (true) {
        const u32 count =
            values.snapshot(cursor, astia::span<tree_entry<u32, u32>>(page, 3));
        if (count == 0)
            break;

        for (u32 i = 0; i < count; ++i) {
            ASTIA_CHECK(static_cast<u64>(page[i].key) >= cursor);
            ASTIA_CHECK(page[i].value == page[i].key);
            ASTIA_CHECK(page[i].generation == page[i].key + 1);

            cursor = static_cast<u64>(page[i].key) + 1;

            ++total;
        }
    }

    ASTIA_CHECK(total == sizeof(keys) / sizeof(keys[0]));
    ASTIA_CHECK(cursor == 4000000000ull + 1);
}

ASTIA_TEST(rcu_tree_removes_internal_nodes) {
    tree<u32, u32> values;

    for (u32 key = 1; key <= 64; ++key) {
        ASTIA_CHECK(values.insert(key, 0, key));
    }

    u32 removed = 0;

    ASTIA_CHECK(values.remove(32, removed));
    ASTIA_CHECK(removed == 32);
    ASTIA_CHECK(!values.contains(32));

    for (u32 key = 1; key <= 64; ++key) {
        if (key == 32)
            continue;

        auto found = values.retain(key);

        ASTIA_CHECK(found);
        ASTIA_CHECK(found.value == key);
    }

    for (u32 key = 1; key <= 64; ++key) {
        if (key == 32)
            continue;

        ASTIA_CHECK(values.remove(key, removed));
        ASTIA_CHECK(removed == key);
    }

    ASTIA_CHECK(values.size() == 0);
}

ASTIA_TEST(rcu_tree_concurrent_readers_and_writers) {
    tree<u32, u32>    values;
    std::atomic<bool> stop{false};
    std::atomic<u32>  errors{0};

    auto reader = [&] {
        while (!stop.load(std::memory_order::relaxed)) {
            for (u32 key = 1; key <= 128; ++key) {
                auto found = values.retain(key);

                if (found && found.value != key)
                    (void) errors.fetch_add(1, std::memory_order::relaxed);
            }

            values.for_each([&](u32 key, u32, const u32& value) {
                if (value != key)
                    (void) errors.fetch_add(1, std::memory_order::relaxed);
            });
        }
    };

    std::thread readers[4];

    for (auto& thread : readers) {
        thread = std::thread(reader);
    }

    for (u32 round = 0; round < 24; ++round) {
        for (u32 key = 1; key <= 128; ++key) {
            ASTIA_CHECK(values.insert(key, round, key));
        }

        for (u32 key = 1; key <= 128; ++key) {
            u32 removed = 0;

            ASTIA_CHECK(values.remove(key, removed));
            ASTIA_CHECK(removed == key);
        }
    }

    stop.store(true, std::memory_order::release);

    for (auto& thread : readers) {
        thread.join();
    }

    ASTIA_CHECK(errors.load(std::memory_order::acquire) == 0);
    ASTIA_CHECK(values.size() == 0);

    values.clear();
}

namespace {
    // A heap-backed tree value with an intrusive refcount.  Every handle
    // checks its payload's magic, so a use-after-free trips here even without
    // a sanitizer, and the live counter proves no snapshot leaks a value.
    struct tracked_payload {
        static constexpr u32 magic_value = 0xC0FFEE42;

        u32                magic = magic_value;
        u32                key   = 0;
        std::atomic<u32>   refs{1};
        std::atomic<long>* live = nullptr;
    };

    // Bounded spin so a lost handshake fails the test instead of hanging it.
    bool wait_for(const std::atomic<bool>& flag) {
        for (astia::usz spins = 0; spins < 100'000'000; ++spins) {
            if (flag.load(std::memory_order::acquire))
                return true;
        }

        return false;
    }

    struct tracked_value {
        tracked_payload* value = nullptr;

        tracked_value() = default;

        // Each test owns its live counter, so a leak in one test cannot fail
        // another by order.
        tracked_value(u32 key, std::atomic<long>& live)
            : value(new tracked_payload{tracked_payload::magic_value, key, 1, &live}) {
            live.fetch_add(1, std::memory_order::relaxed);
        }

        tracked_value(const tracked_value& other) : value(other.value) {
            retain();
        }

        tracked_value& operator=(const tracked_value& other) {
            if (this != &other) {
                release();

                value = other.value;

                retain();
            }

            return *this;
        }

        tracked_value(tracked_value&& other) noexcept : value(other.value) {
            other.value = nullptr;
        }

        tracked_value& operator=(tracked_value&& other) noexcept {
            if (this != &other) {
                release();

                value       = other.value;
                other.value = nullptr;
            }

            return *this;
        }

        ~tracked_value() {
            release();
        }

        u32 key() const {
            return value->key;
        }

        bool alive() const {
            return value != nullptr && value->magic == tracked_payload::magic_value;
        }

        private:
        void retain() {
            if (value != nullptr)
                (void) value->refs.fetch_add(1, std::memory_order::relaxed);
        }

        void release() {
            if (value == nullptr)
                return;

            tracked_payload* payload = value;

            value = nullptr;

            if (payload->refs.fetch_sub(1, std::memory_order::acq_rel) != 1)
                return;

            ASTIA_CHECK(payload->magic == tracked_payload::magic_value);

            std::atomic<long>* live = payload->live;

            delete payload;

            live->fetch_sub(1, std::memory_order::relaxed);
        }
    };
} // namespace

ASTIA_TEST(rcu_tree_walk_keeps_value_alive_across_removal) {
    // Declared before the tree: a payload freed when the tree is destroyed
    // decrements it, so the counter must outlive the tree.
    std::atomic<long>        live{0};
    tree<u32, tracked_value> values;
    std::atomic<bool>        in_walk{false};
    std::atomic<bool>        removed{false};

    ASTIA_CHECK(values.insert(7, 0, tracked_value(7, live)));

    std::thread writer([&] {
        ASTIA_CHECK(wait_for(in_walk));

        tracked_value taken;

        const bool ok = values.remove(7, taken);

        ASTIA_CHECK(ok);
        ASTIA_CHECK(taken.alive());

        removed.store(true, std::memory_order::release);
    });

    values.for_each([&](u32 key, u32, const tracked_value& value) {
        in_walk.store(true, std::memory_order::release);

        ASTIA_CHECK(wait_for(removed));

        // The read guard keeps this snapshot's reference even though the
        // entry is already unlinked from the published tree.
        ASTIA_CHECK(key == 7);
        ASTIA_CHECK(value.alive());
        ASTIA_CHECK(value.key() == 7);
    });

    writer.join();

    ASTIA_CHECK(removed.load(std::memory_order::acquire));
    ASTIA_CHECK(values.size() == 0);
    ASTIA_CHECK(live.load(std::memory_order::acquire) == 0);
}

ASTIA_TEST(rcu_tree_concurrent_value_lifetime) {
    // Declared before the tree: a payload freed when the tree is destroyed
    // decrements it, so the counter must outlive the tree.
    std::atomic<long>        live{0};
    tree<u32, tracked_value> values;
    std::atomic<bool>        stop{false};
    std::atomic<u32>         errors{0};

    for (u32 key = 1; key <= 128; ++key) {
        ASTIA_CHECK(values.insert(key, 0, tracked_value(key, live)));
    }

    std::thread readers[4];

    for (auto& thread : readers) {
        thread = std::thread([&] {
            while (!stop.load(std::memory_order::relaxed)) {
                values.for_each([&](u32 key, u32, const tracked_value& value) {
                    if (!value.alive() || value.key() != key)
                        (void) errors.fetch_add(1, std::memory_order::relaxed);
                });

                for (u32 key = 0; key <= 130; ++key) {
                    auto found = values.retain(key);

                    if (found && (!found.value.alive() || found.value.key() != key))
                        (void) errors.fetch_add(1, std::memory_order::relaxed);
                }
            }
        });
    }

    for (u32 round = 0; round < 64; ++round) {
        for (u32 key = 1; key <= 128; ++key) {
            ASTIA_CHECK(
                values.insert_or_assign(key, round + 1, tracked_value(key, live)));
        }

        for (u32 key = 1; key <= 128; ++key) {
            tracked_value removed;

            ASTIA_CHECK(values.remove(key, removed));
            ASTIA_CHECK(removed.alive());
            ASTIA_CHECK(removed.key() == key);
        }

        for (u32 key = 1; key <= 128; ++key) {
            ASTIA_CHECK(values.insert(key, round + 100, tracked_value(key, live)));
        }
    }

    stop.store(true, std::memory_order::release);

    for (auto& thread : readers) {
        thread.join();
    }

    ASTIA_CHECK(errors.load(std::memory_order::acquire) == 0);

    values.clear();

    ASTIA_CHECK(live.load(std::memory_order::acquire) == 0);
}
