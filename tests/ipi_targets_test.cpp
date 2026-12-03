// Reschedule IPI targeting against the online mask.  The sink stands in for
// lapic::send_ipi and counts a send per logical CPU, so a CPU left in the mask
// after it went offline is caught as a real (wrong) delivery.

#include <astia/arch/cpu_mask.hpp>

#include "support/test.hpp"

#include <atomic>
#include <thread>

namespace {
    using astia::u32;
    using astia::arch::cpu_mask;
    using astia::arch::ipi_targets;

    struct ipi_sink {
        u32 hits[cpu_mask::capacity]{};
        u32 total = 0;

        void record(u32 cpu) {
            if (cpu < cpu_mask::capacity)
                ++hits[cpu];

            ++total;
        }

        void reset() {
            for (u32& hit : hits) {
                hit = 0;
            }

            total = 0;
        }

        u32 hit(u32 cpu) const {
            return cpu < cpu_mask::capacity ? hits[cpu] : 0;
        }
    };

    template <typename Targets>
    void broadcast(Targets& targets, u32 self, ipi_sink& sink) {
        targets.broadcast(self, [&sink](u32 cpu) { sink.record(cpu); });
    }

    u32 collect(const cpu_mask& mask, u32* values, u32 capacity) {
        u32 count = 0;

        mask.for_each([&](u32 cpu) {
            if (count < capacity)
                values[count] = cpu;

            ++count;
        });

        return count;
    }
} // namespace

ASTIA_TEST(offline_cpu_is_removed_from_the_reschedule_set) {
    ipi_targets targets;

    targets.mark_online(0);
    targets.mark_online(1);
    targets.mark_online(2);

    ipi_sink sink;

    broadcast(targets, 0, sink);

    ASTIA_CHECK(sink.hit(0) == 0);
    ASTIA_CHECK(sink.hit(1) == 1);
    ASTIA_CHECK(sink.hit(2) == 1);
    ASTIA_CHECK(sink.total == 2);

    targets.mark_offline(2);

    sink.reset();
    broadcast(targets, 0, sink);

    ASTIA_CHECK(sink.hit(1) == 1);
    ASTIA_CHECK(sink.hit(2) == 0);
    ASTIA_CHECK(sink.total == 1);

    targets.mark_online(2);

    sink.reset();
    broadcast(targets, 0, sink);

    ASTIA_CHECK(sink.hit(1) == 1);
    ASTIA_CHECK(sink.hit(2) == 1);
    ASTIA_CHECK(sink.total == 2);
}

ASTIA_TEST(a_normal_reschedule_reaches_every_online_cpu_except_the_sender) {
    ipi_targets targets;

    for (u32 cpu = 0; cpu < 5; ++cpu) {
        targets.mark_online(cpu);
    }

    ipi_sink sink;

    broadcast(targets, 2, sink);

    ASTIA_CHECK(sink.hit(0) == 1);
    ASTIA_CHECK(sink.hit(1) == 1);
    ASTIA_CHECK(sink.hit(2) == 0);
    ASTIA_CHECK(sink.hit(3) == 1);
    ASTIA_CHECK(sink.hit(4) == 1);
    ASTIA_CHECK(sink.total == 4);
}

ASTIA_TEST(mask_updates_are_visible_to_a_sender_on_another_thread) {
    ipi_targets targets;

    targets.mark_online(0);

    std::atomic<bool> start{false};
    std::atomic<u32>  seen{0};
    std::atomic<bool> done{false};

    std::thread sender([&] {
        while (!start.load(std::memory_order_acquire)) {
        }

        u32 hits = 0;

        targets.broadcast(0, [&hits](u32 cpu) {
            if (cpu == 2)
                ++hits;
        });

        seen.store(hits, std::memory_order_release);
        done.store(true, std::memory_order_release);
    });

    targets.mark_online(2);
    start.store(true, std::memory_order_release);

    while (!done.load(std::memory_order_acquire)) {
    }

    sender.join();

    ASTIA_CHECK(seen.load(std::memory_order_acquire) == 1);

    targets.mark_offline(2);

    ipi_sink sink;

    broadcast(targets, 0, sink);

    ASTIA_CHECK(sink.hit(2) == 0);
    ASTIA_CHECK(sink.total == 0);
}

ASTIA_TEST(concurrent_offline_never_addresses_a_removed_cpu) {
    constexpr u32 rounds = 4096;

    ipi_targets targets;

    targets.mark_online(0);
    targets.mark_online(1);
    targets.mark_online(2);

    std::atomic<bool> stop{false};
    std::atomic<bool> started{false};
    std::atomic<u32>  sends{0};
    std::atomic<u32>  stale{0};

    std::thread sender([&] {
        started.store(true, std::memory_order_release);

        while (!stop.load(std::memory_order_acquire)) {
            targets.broadcast(0, [&](u32 cpu) {
                sends.fetch_add(1, std::memory_order_relaxed);

                if (!targets.is_online(cpu))
                    stale.fetch_add(1, std::memory_order_relaxed);
            });
        }
    });

    while (!started.load(std::memory_order_acquire)) {
    }

    for (u32 round = 0; round < rounds; ++round) {
        targets.mark_offline(1);
        std::this_thread::yield();
        targets.mark_online(1);
    }

    targets.mark_offline(1);
    stop.store(true, std::memory_order_release);
    sender.join();

    ASTIA_CHECK(sends.load(std::memory_order_acquire) > 0);
    ASTIA_CHECK(stale.load(std::memory_order_acquire) == 0);

    ipi_sink sink;

    broadcast(targets, 0, sink);

    ASTIA_CHECK(sink.hit(1) == 0);
    ASTIA_CHECK(sink.hit(2) == 1);
    ASTIA_CHECK(sink.total == 1);
}

ASTIA_TEST(the_mask_visits_only_set_bits_not_a_boot_count_range) {
    cpu_mask mask;

    mask.set(0);
    mask.set(3);
    mask.set(200);

    u32 values[cpu_mask::capacity]{};

    ASTIA_CHECK(mask.count() == 3);
    ASTIA_CHECK(collect(mask, values, cpu_mask::capacity) == 3);
    ASTIA_CHECK(values[0] == 0);
    ASTIA_CHECK(values[1] == 3);
    ASTIA_CHECK(values[2] == 200);

    mask.clear(3);

    ASTIA_CHECK(mask.count() == 2);
    ASTIA_CHECK(!mask.test(3));
    ASTIA_CHECK(collect(mask, values, cpu_mask::capacity) == 2);
    ASTIA_CHECK(values[0] == 0);
    ASTIA_CHECK(values[1] == 200);

    mask.clear(3);
    mask.clear(cpu_mask::capacity + 1);
    mask.set(cpu_mask::capacity + 1);

    ASTIA_CHECK(mask.count() == 2);
}

ASTIA_TEST(a_stale_online_bit_would_target_the_offline_cpu) {
    // Negative control: the sink is not blind to CPU 2.  If mark_offline()
    // failed to clear the bit, the broadcast below would record the send.
    ipi_targets stale;
    ipi_targets correct;

    stale.mark_online(0);
    stale.mark_online(2);

    correct.mark_online(0);
    correct.mark_online(2);
    correct.mark_offline(2);

    ipi_sink stale_sink;
    ipi_sink correct_sink;

    broadcast(stale, 0, stale_sink);
    broadcast(correct, 0, correct_sink);

    ASTIA_CHECK(stale_sink.hit(2) == 1);
    ASTIA_CHECK(correct_sink.hit(2) == 0);
}
