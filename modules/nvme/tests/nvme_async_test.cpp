#include <astia/api/errno.h>

#include "nvme_test_support.hpp"

#define ASTIA_TEARDOWN_TEST 1
#include "../nvme.cpp"
}

namespace astia::arch {
    // Host stand-ins: no interrupt gate, so poll_io keeps its polling path.
    void cpu::halt() {}

    void cpu::interrupts() {}

    void cpu::nointerrupts() {}

    void cpu::relax() noexcept {}

    bool cpu::check_interrupts() {
        return false;
    }

    bool cpu::in_interrupt() {
        return false;
    }
} // namespace astia::arch

namespace {
    bool woken = false;

    void mark_woken(void*) {
        woken = true;
    }

    bool released(const void* address) {
        for (unsigned i = 0; i < nvme_test::released_dma_count; ++i) {
            if (nvme_test::released_dma[i] == address)
                return true;
        }

        return false;
    }

    void make_reset_unconfirmed(unsigned char* registers) {
        registers[0x14] = 1;
        registers[0x1c] = 1;
    }

    struct fixture {
        explicit fixture(unsigned char* registers) {
            nvme_test::host_dma = true;

            device.started   = true;
            device.registers = registers;
            space.owner      = &device;
            space.id         = 1;
            space.size       = 4;
            space.block_size = 512;

            assert(device.io_sq.allocate());
            assert(device.io_cq.allocate());
        }

        ~fixture() {
            nvme_test::host_dma = false;
        }

        controller       device;
        namespace_device space;
        char             buffer[512]{};
    };

    void assert_timeout_completes_once() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::output);

        assert(f.device.submit_async(f.space, request) == 0);
        assert(f.device.async_requests[0].used);

        const void* bounce = &f.device.async_requests[0].bounce;

        assert(!released(bounce));

        woken = false;

        request.device().owner = &f.device;

        request.wake_handler_set(mark_woken, nullptr);
        request.timeout_expired(true);

        assert(f.device.poll_async(request) == 0);
        assert(woken);
        assert(request.timeout_expired());

        long result = 0;

        assert(f.device.complete_async(request, result));
        assert(result == -ETIMEDOUT);
        assert(!f.device.async_requests[0].used);
        assert(released(bounce));
        assert(!f.device.complete_async(request, result));

        assert(f.device.poll_async(request) == 0);
    }

    void assert_normal_completion_reports_length() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::output);

        assert(f.device.submit_async(f.space, request) == 0);

        const unsigned short cid = f.device.async_requests[0].cid;

        auto* entries = static_cast<completion*>(f.device.io_cq.data());

        entries[0].dword[3] = static_cast<unsigned>(cid) | (1u << 16);

        assert(f.device.poll_async(request) == 0);
        assert(!request.timeout_expired());

        long result = 0;

        assert(f.device.complete_async(request, result));
        assert(result == static_cast<long>(sizeof f.buffer));
        assert(!f.device.async_requests[0].used);
        assert(f.device.io_cq_head == 1);
        assert(!f.device.complete_async(request, result));
    }

    void complete_entry(controller& device, unsigned index, unsigned short cid,
                        unsigned status) {
        auto* entries = static_cast<completion*>(device.io_cq.data());

        entries[index].dword[3] =
            static_cast<unsigned>(cid) | (1u << 16) | (status << 17);
    }

    unsigned used_async_slots(const controller& device) {
        unsigned used = 0;

        for (const async_request& slot : device.async_requests) {
            if (slot.used)
                ++used;
        }

        return used;
    }

    void assert_async_completion_first_stays_with_async() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::input);

        assert(f.device.submit_async(f.space, request) == 0);

        const unsigned short async_cid = f.device.async_requests[0].cid;
        unsigned short       sync_cid  = 0;

        assert(f.device.begin_sync(sync_cid));

        command own{};

        own.dword[0] = io_read | (static_cast<unsigned>(sync_cid) << 16);

        f.device.submit_io(own);

        complete_entry(f.device, 0, async_cid, 5);
        complete_entry(f.device, 1, sync_cid, 0);

        assert(f.device.poll_io(sync_cid) == 0);
        assert(f.device.io_cq_head == 2);
        assert(f.device.async_requests[0].completed);
        assert(f.device.async_requests[0].hardware_done);

        long result = 0;

        assert(f.device.complete_async(request, result));
        assert(result == -5);
        assert(!f.device.async_requests[0].used);
    }

    void assert_sync_completion_first_stays_with_sync() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::input);

        assert(f.device.submit_async(f.space, request) == 0);

        const unsigned short async_cid = f.device.async_requests[0].cid;
        unsigned short       sync_cid  = 0;

        assert(f.device.begin_sync(sync_cid));

        command own{};

        own.dword[0] = io_read | (static_cast<unsigned>(sync_cid) << 16);

        f.device.submit_io(own);

        complete_entry(f.device, 0, sync_cid, 0);
        complete_entry(f.device, 1, async_cid, 0);

        assert(f.device.poll_io(sync_cid) == 0);
        assert(f.device.io_cq_head == 1);
        assert(!f.device.async_requests[0].completed);

        f.device.service_async();

        assert(f.device.io_cq_head == 2);
        assert(f.device.async_requests[0].completed);

        long result = 0;

        assert(f.device.complete_async(request, result));
        assert(result == static_cast<long>(sizeof f.buffer));
        assert(!f.device.async_requests[0].used);
    }

    void assert_async_service_hands_sync_completion_back() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        unsigned short sync_cid = 0;

        assert(f.device.begin_sync(sync_cid));

        command own{};

        own.dword[0] = io_read | (static_cast<unsigned>(sync_cid) << 16);

        f.device.submit_io(own);

        complete_entry(f.device, 0, sync_cid, 3);

        f.device.service_async();

        assert(f.device.io_cq_head == 1);
        assert(f.device.poll_io(sync_cid) == 3);
        assert(f.device.io_cq_head == 1);
    }

    void assert_unknown_completion_is_discarded() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        unsigned short sync_cid = 0;

        assert(f.device.begin_sync(sync_cid));

        complete_entry(f.device, 0, 0x7ffe, 7);
        complete_entry(f.device, 1, sync_cid, 4);

        assert(f.device.poll_io(sync_cid) == 4);
        assert(f.device.io_cq_head == 2);
        assert(f.device.stale_completions == 1);
    }

    void assert_late_async_completion_does_not_stall_queue() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource first_source;
        astia::io::request    first(first_source, f.buffer, sizeof f.buffer, 0, 0,
                                    astia::io::direction::output);

        assert(f.device.submit_async(f.space, first) == 0);

        const unsigned short late_cid = f.device.async_requests[0].cid;
        long                 result   = 0;

        first.timeout_expired(true);

        assert(f.device.poll_async(first) == 0);
        assert(f.device.complete_async(first, result));
        assert(result == -ETIMEDOUT);

        f.device.started = true;
        f.device.io_cid  = 100;

        astia::core::clsource second_source;
        astia::io::request    second(second_source, f.buffer, sizeof f.buffer, 0, 0,
                                     astia::io::direction::output);

        assert(f.device.submit_async(f.space, second) == 0);

        const unsigned short live_cid = f.device.async_requests[0].cid;

        complete_entry(f.device, 0, late_cid, 0);
        complete_entry(f.device, 1, live_cid, 0);

        f.device.service_async();

        assert(f.device.io_cq_head == 2);
        assert(f.device.async_requests[0].completed);
        assert(f.device.complete_async(second, result));
        assert(result == static_cast<long>(sizeof f.buffer));
    }

    void assert_stale_completion_sequence_does_not_complete_live_request() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::output);

        assert(f.device.submit_async(f.space, request) == 0);

        const unsigned short live_cid = f.device.async_requests[0].cid;
        const unsigned       stales   = queue_depth - 1;

        for (unsigned i = 0; i < stales; ++i) {
            complete_entry(f.device, i, static_cast<unsigned short>(0x4000 + i), 0);
        }

        f.device.service_async();

        assert(f.device.io_cq_head == stales);
        assert(f.device.io_cq_phase == 1);
        assert(f.device.stale_completions == stales);
        assert(!f.device.async_requests[0].completed);
        assert(!f.device.async_requests[0].hardware_done);

        complete_entry(f.device, stales, live_cid, 0);

        f.device.service_async();

        assert(f.device.io_cq_head == 0);
        assert(f.device.io_cq_phase == 0);
        assert(f.device.stale_completions == stales);
        assert(f.device.async_requests[0].completed);
        assert(f.device.async_requests[0].hardware_done);

        long result = 0;

        assert(f.device.complete_async(request, result));
        assert(result == static_cast<long>(sizeof f.buffer));
        assert(!f.device.async_requests[0].used);
    }

    void assert_duplicate_completed_cid_is_ignored() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::output);

        assert(f.device.submit_async(f.space, request) == 0);

        const unsigned short cid = f.device.async_requests[0].cid;

        complete_entry(f.device, 0, cid, 0);

        f.device.service_async();

        assert(f.device.io_cq_head == 1);
        assert(f.device.stale_completions == 0);
        assert(f.device.async_requests[0].completed);
        assert(f.device.async_requests[0].hardware_done);

        const unsigned freed_before_duplicate = nvme_test::released_dma_count;

        complete_entry(f.device, 1, cid, 0);

        f.device.service_async();

        assert(f.device.io_cq_head == 2);
        assert(f.device.stale_completions == 1);
        assert(nvme_test::released_dma_count == freed_before_duplicate);
        assert(f.device.async_requests[0].used);

        long result = 0;

        assert(f.device.complete_async(request, result));
        assert(result == static_cast<long>(sizeof f.buffer));

        const unsigned freed_after_reap = nvme_test::released_dma_count;

        complete_entry(f.device, 2, cid, 0);

        f.device.service_async();

        assert(f.device.io_cq_head == 3);
        assert(f.device.stale_completions == 2);
        assert(nvme_test::released_dma_count == freed_after_reap);
        assert(!f.device.async_requests[0].used);
        assert(!f.device.complete_async(request, result));
    }

    void assert_async_timeout_without_reset_quarantines() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        make_reset_unconfirmed(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::output);

        assert(f.device.submit_async(f.space, request) == 0);

        const unsigned freed_before = nvme_test::released_dma_count;

        request.device().owner = &f.device;

        request.timeout_expired(true);

        assert(f.device.poll_async(request) == 0);
        assert(f.device.failed);
        assert(!f.device.started);
        assert(f.device.async_requests[0].quarantined);
        assert(!f.device.async_requests[0].hardware_done);
        assert(nvme_test::released_dma_count == freed_before);

        long result = 0;

        assert(f.device.complete_async(request, result));
        assert(result == -ETIMEDOUT);
        assert(f.device.async_requests[0].used);
        assert(f.device.async_requests[0].quarantined);
        assert(f.device.async_requests[0].request == nullptr);
        assert(nvme_test::released_dma_count == freed_before);

        astia::core::clsource second_source;
        astia::io::request    second(second_source, f.buffer, sizeof f.buffer, 0, 0,
                                     astia::io::direction::output);

        assert(f.device.submit_async(f.space, second) == -19);
        assert(!f.device.complete_async(request, result));
    }

    void assert_quarantined_buffer_freed_at_confirmed_teardown() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        nvme_test::reset_release_tracking();

        fixture f(registers);

        make_reset_unconfirmed(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::output);

        assert(f.device.submit_async(f.space, request) == 0);

        const void* bounce = &f.device.async_requests[0].bounce;

        long result = 0;

        request.device().owner = &f.device;

        request.timeout_expired(true);

        assert(f.device.poll_async(request) == 0);
        assert(f.device.complete_async(request, result));
        assert(result == -ETIMEDOUT);
        assert(!released(bounce));

        const unsigned release_index = nvme_test::released_dma_count;

        registers[0x1c] = 0;

        f.device.quiesce();

        assert(f.device.quiesce_safe);
        assert(f.device.async_requests[0].used);
        assert(!released(bounce));

        f.device.release();

        assert(!f.device.release_pending);
        assert(!f.device.async_requests[0].used);
        assert(released(bounce));
        assert(nvme_test::dma_release_sequence[release_index] >
               nvme_test::bus_master_disable_sequence);
    }

    void assert_sync_timeout_without_reset_quarantines() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        make_reset_unconfirmed(registers);

        unsigned short cid = 0;

        assert(f.device.begin_sync(cid));
        assert(f.device.timeout_sync(cid) == -ETIMEDOUT);
        assert(f.device.failed);
        assert(!f.device.started);

        sync_request* pending = f.device.find_sync(cid);

        assert(pending != nullptr);
        assert(pending->quarantined);
        assert(!pending->completed);
        assert(!f.device.valid_transfer(f.space, f.buffer, sizeof f.buffer, 0));

        unsigned short next = 0;

        assert(f.device.begin_sync(next));
        assert(next != cid);

        f.device.end_sync(next);
    }

    void assert_sync_timeout_with_confirmed_reset_reuses_slot() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        unsigned short cid = 0;

        assert(f.device.begin_sync(cid));
        assert(f.device.timeout_sync(cid) == -ETIMEDOUT);
        assert(!f.device.failed);
        assert(f.device.find_sync(cid) == nullptr);

        unsigned short reused = 0;

        assert(f.device.begin_sync(reused));
        assert(reused == cid);

        f.device.end_sync(reused);
    }

    void assert_sync_timeout_late_completion_no_double_free() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        make_reset_unconfirmed(registers);

        unsigned short cid = 0;

        assert(f.device.begin_sync(cid));
        assert(f.device.timeout_sync(cid) == -ETIMEDOUT);

        complete_entry(f.device, 0, cid, 0);

        f.device.service_async();

        sync_request* pending = f.device.find_sync(cid);

        assert(pending != nullptr);
        assert(pending->quarantined);
        assert(pending->completed);
        assert(f.device.io_cq_head == 1);
    }

    void assert_async_timeout_late_completion_no_double_free() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        make_reset_unconfirmed(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::output);

        assert(f.device.submit_async(f.space, request) == 0);

        const unsigned short cid          = f.device.async_requests[0].cid;
        const unsigned       freed_before = nvme_test::released_dma_count;
        long                 result       = 0;

        request.device().owner = &f.device;

        request.timeout_expired(true);

        assert(f.device.poll_async(request) == 0);
        assert(f.device.complete_async(request, result));
        assert(result == -ETIMEDOUT);
        assert(f.device.async_requests[0].used);
        assert(f.device.async_requests[0].quarantined);
        assert(nvme_test::released_dma_count == freed_before);

        complete_entry(f.device, 0, cid, 0);

        f.device.service_async();

        assert(f.device.async_requests[0].used);
        assert(f.device.async_requests[0].quarantined);
        assert(nvme_test::released_dma_count == freed_before);
        assert(f.device.io_cq_head == 1);
    }

    void assert_repeated_timeouts_reuse_pool() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::output);

        for (unsigned attempt = 0; attempt < 4; ++attempt) {
            f.device.started = true;
            f.device.io_cid  = static_cast<unsigned short>(10 + attempt);

            request.timeout_expired(false);

            request.device().owner = nullptr;

            assert(f.device.submit_async(f.space, request) == 0);
            assert(f.device.async_requests[0].used);

            request.device().owner = &f.device;

            request.timeout_expired(true);

            long result = 0;

            assert(f.device.poll_async(request) == 0);
            assert(!f.device.failed);
            assert(f.device.complete_async(request, result));
            assert(result == -ETIMEDOUT);
            assert(!f.device.async_requests[0].used);
        }
    }

    void assert_reset_does_not_reuse_pending_cid() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::input);

        assert(f.device.submit_async(f.space, request) == 0);

        const unsigned short async_cid = f.device.async_requests[0].cid;
        unsigned short       sync_cid  = 0;

        f.device.reset_queue_state();

        assert(f.device.begin_sync(sync_cid));
        assert(sync_cid != async_cid);

        complete_entry(f.device, 0, async_cid, 0);
        complete_entry(f.device, 1, sync_cid, 7);

        assert(f.device.poll_io(sync_cid) == 7);
        assert(f.device.io_cq_head == 2);
        assert(f.device.async_requests[0].completed);

        long result = 0;

        assert(f.device.complete_async(request, result));
        assert(result == static_cast<long>(sizeof f.buffer));
    }

    void assert_non_retained_cancel_releases_slot() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        nvme_test::reset_release_tracking();

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::input);

        assert(f.device.submit_async(f.space, request) == 0);
        assert(used_async_slots(f.device) == 1);

        const void* bounce = &f.device.async_requests[0].bounce;

        assert(!released(bounce));
        assert(f.device.cancel_async(request, false) == 0);
        assert(used_async_slots(f.device) == 0);
        assert(released(bounce));

        f.device.started = true;

        astia::core::clsource second_source;
        astia::io::request    second(second_source, f.buffer, sizeof f.buffer, 0, 0,
                                     astia::io::direction::input);

        assert(f.device.submit_async(f.space, second) == 0);
        assert(used_async_slots(f.device) == 1);

        complete_entry(f.device, 0, f.device.async_requests[0].cid, 0);

        f.device.service_async();

        long result = 0;

        assert(f.device.complete_async(second, result));
        assert(result == static_cast<long>(sizeof f.buffer));
        assert(used_async_slots(f.device) == 0);
    }

    void assert_late_cancel_completion_is_ignored() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::input);

        assert(f.device.submit_async(f.space, request) == 0);

        const unsigned short canceled_cid = f.device.async_requests[0].cid;

        const astia::u32 canceled_generation = f.device.async_requests[0].generation;

        assert(f.device.cancel_async(request, false) == 0);
        assert(used_async_slots(f.device) == 0);
        assert(f.device.retired_cid_count == 1);
        assert(f.device.retired_cids[0].cid == canceled_cid);
        assert(f.device.retired_cids[0].generation == canceled_generation);

        f.device.started = true;

        astia::core::clsource second_source;
        astia::io::request    second(second_source, f.buffer, sizeof f.buffer, 0, 0,
                                     astia::io::direction::input);

        assert(f.device.submit_async(f.space, second) == 0);

        const unsigned short live_cid = f.device.async_requests[0].cid;

        const astia::u32 live_generation = f.device.async_requests[0].generation;

        assert(live_cid != canceled_cid);
        assert(live_generation > canceled_generation);

        const unsigned stales_before = f.device.stale_completions;

        complete_entry(f.device, 0, canceled_cid, 0);

        f.device.service_async();

        assert(f.device.io_cq_head == 1);
        assert(f.device.stale_completions == stales_before + 1);
        assert(f.device.retired_cid_count == 0);
        assert(f.device.async_requests[0].used);
        assert(!f.device.async_requests[0].completed);

        complete_entry(f.device, 1, live_cid, 0);

        f.device.service_async();

        long result = 0;

        assert(f.device.complete_async(second, result));
        assert(result == static_cast<long>(sizeof f.buffer));
        assert(used_async_slots(f.device) == 0);
    }

    void assert_retained_cancel_completes_once() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        nvme_test::reset_release_tracking();

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::input);

        request.device().owner = &f.device;

        request.wake_handler_set(mark_woken, nullptr);

        assert(f.device.submit_async(f.space, request) == 0);

        const void* bounce = &f.device.async_requests[0].bounce;

        woken = false;

        assert(f.device.cancel_async(request, true) == 0);
        assert(woken);
        assert(f.device.async_requests[0].used);
        assert(f.device.async_requests[0].hardware_done);
        assert(!released(bounce));

        long result = 0;

        assert(f.device.complete_async(request, result));
        assert(result == -125);
        assert(used_async_slots(f.device) == 0);
        assert(released(bounce));
        assert(!f.device.complete_async(request, result));
    }

    void assert_unconfirmed_cancel_quarantines_until_reset() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        nvme_test::reset_release_tracking();

        fixture f(registers);

        make_reset_unconfirmed(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::input);

        assert(f.device.submit_async(f.space, request) == 0);

        const unsigned short cid = f.device.async_requests[0].cid;

        const void* bounce = &f.device.async_requests[0].bounce;

        assert(f.device.cancel_async(request, false) == 0);
        assert(used_async_slots(f.device) == 1);
        assert(f.device.async_requests[0].quarantined);
        assert(!f.device.async_requests[0].hardware_done);
        assert(!f.device.async_requests[0].completion_observed);
        assert(!released(bounce));

        complete_entry(f.device, 0, cid, 0);

        f.device.service_async();

        assert(f.device.io_cq_head == 1);
        assert(used_async_slots(f.device) == 1);
        assert(f.device.async_requests[0].quarantined);
        assert(!released(bounce));

        registers[0x1c] = 0;

        f.device.quiesce();

        assert(f.device.quiesce_safe);

        f.device.release();

        assert(used_async_slots(f.device) == 0);
        assert(released(bounce));
    }

    void assert_cancel_submit_stress_keeps_slots() {
        alignas(8) unsigned char registers[register_space + 0x40]{};

        fixture f(registers);

        astia::core::clsource request_source;
        astia::io::request    request(request_source, f.buffer, sizeof f.buffer, 0, 0,
                                      astia::io::direction::output);

        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            nvme_test::reset_release_tracking();

            f.device.started = true;
            f.device.failed  = false;

            request.timeout_expired(false);

            request.device().owner = nullptr;

            assert(f.device.submit_async(f.space, request) == 0);
            assert(used_async_slots(f.device) == 1);

            const void* bounce = &f.device.async_requests[0].bounce;

            assert(!released(bounce));
            assert(f.device.cancel_async(request, false) == 0);
            assert(used_async_slots(f.device) == 0);
            assert(released(bounce));
        }

        assert(used_async_slots(f.device) == 0);
        assert(f.device.retired_cid_count <= max_retired_cids);
    }
}

int main() {
    assert_timeout_completes_once();
    assert_normal_completion_reports_length();
    assert_async_completion_first_stays_with_async();
    assert_sync_completion_first_stays_with_sync();
    assert_async_service_hands_sync_completion_back();
    assert_unknown_completion_is_discarded();
    assert_late_async_completion_does_not_stall_queue();
    assert_stale_completion_sequence_does_not_complete_live_request();
    assert_duplicate_completed_cid_is_ignored();
    assert_async_timeout_without_reset_quarantines();
    assert_quarantined_buffer_freed_at_confirmed_teardown();
    assert_sync_timeout_without_reset_quarantines();
    assert_sync_timeout_with_confirmed_reset_reuses_slot();
    assert_sync_timeout_late_completion_no_double_free();
    assert_async_timeout_late_completion_no_double_free();
    assert_repeated_timeouts_reuse_pool();
    assert_reset_does_not_reuse_pending_cid();
    assert_non_retained_cancel_releases_slot();
    assert_late_cancel_completion_is_ignored();
    assert_retained_cancel_completes_once();
    assert_unconfirmed_cancel_quarantines_until_reset();
    assert_cancel_submit_stress_keeps_slots();

    return 0;
}
