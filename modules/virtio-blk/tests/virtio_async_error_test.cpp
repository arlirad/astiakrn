#include <astia/hw/pci.hpp>
#include <astia/io.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>

#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace {
    unsigned dma_allocations = 0;
    unsigned dma_frees       = 0;
    void*    abandoned[8]{};
    unsigned abandoned_count = 0;

    uint16_t used_slots = 0;
}

namespace astia::mm {
    dma_buffer::dma_buffer(dma_buffer&& other) noexcept {
        swap(other);
    }

    dma_buffer& dma_buffer::operator=(dma_buffer&& other) noexcept {
        if (this != &other)
            swap(other);

        return *this;
    }

    dma_buffer::~dma_buffer() {
        release();
    }

    bool dma_buffer::allocate(usz pages, bool zero, u64) {
        void* memory = std::aligned_alloc(page_size, pages * page_size);
        if (memory == nullptr)
            return false;

        if (zero)
            std::memset(memory, 0, pages * page_size);

        _address  = memory;
        _physical = reinterpret_cast<u64>(memory);
        _pages    = pages;

        ++dma_allocations;

        return true;
    }

    void dma_buffer::abandon() {
        assert(abandoned_count < sizeof abandoned / sizeof abandoned[0]);

        abandoned[abandoned_count++] = _address;

        _address  = nullptr;
        _physical = 0;
        _pages    = 0;
    }

    void dma_buffer::release() {
        if (_address == nullptr)
            return;

        std::free(_address);

        _address  = nullptr;
        _physical = 0;
        _pages    = 0;

        ++dma_frees;
    }

    void dma_buffer::swap(dma_buffer& other) noexcept {
        const u64 physical = _physical;

        void* const address = _address;

        const usz pages = _pages;

        _physical       = other._physical;
        _address        = other._address;
        _pages          = other._pages;
        other._physical = physical;
        other._address  = address;
        other._pages    = pages;
    }
}

#define ASTIA_TEARDOWN_TEST 1
#include "../virtio_blk.cpp"
}

namespace astia::hw {
    bool pci_disable_bus_master(pci_device&) {
        return true;
    }

    bool pci_map_bar(pci_device& device, u8 index) {
        if (device.bars[index].mapped_valid)
            return false;

        device.bars[index].mapped_valid = true;

        return true;
    }

    bool pci_unmap_bar(pci_device& device, u8 index) {
        if (!device.bars[index].mapped_valid)
            return false;

        device.bars[index].mapped_valid = false;

        return true;
    }

    u64 pci_bar_size(const pci_device&, u8) {
        return 0x1000;
    }
} // namespace astia::hw

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, u32) {}

    void emit(level, const char*, u32) {}
} // namespace astia::log::detail

namespace {
    struct fake_device {
        astia::hw::pci_device                 pci{};
        alignas(uint32_t) volatile unsigned char common[0x40]{};
        alignas(uint32_t) volatile unsigned char notify[0x40]{};
        alignas(uint32_t) volatile unsigned char device_config[0x40]{};
    };

    void configure(controller& value, fake_device& fake, unsigned size = 8,
                   bool restartable = false) {
        value.started           = true;
        value.capacity          = 2048;
        value.flush_supported   = true;
        value.write_supported   = true;
        value.ring_reset        = false;
        value.notify_multiplier = 1;
        value.common            = mmio{fake.common};
        value.notify            = mmio{fake.notify};
        value.notify_cap.length = sizeof fake.notify;

        if (restartable) {
            value.pci             = &fake.pci;
            value.device_config   = mmio{fake.device_config};
            value.device_cap      = {true, 0, 0, 8};
            fake.common[0x04]    = 0x01;
            fake.common[0x05]    = 0x02;
            fake.device_config[1] = 0x08;
        }

        value._requestqueue.size              = size;
        value._requestqueue.descriptor_offset = 0;
        value._requestqueue.available_offset  = size * 16;
        value._requestqueue.used_offset =
            (value._requestqueue.available_offset + 6 + size * 2 + 3) & ~3u;

        assert(value._requestqueue.memory.allocate(1));
        value._requestqueue.clear();

        value._requestqueue.enabled       = true;
        value._requestqueue.notify_offset = 0;

        fake.common[0x14] =
            status_driver_ok | status_driver | status_acknowledge | status_features_ok;
    }

    void post_used(controller& value, uint32_t id, uint32_t length) {
        auto* used = const_cast<used_ring*>(value._requestqueue.used());

        const unsigned slot = used->index % value._requestqueue.size;

        used->ring[slot].id     = id;
        used->ring[slot].length = length;
        used->index             = static_cast<uint16_t>(used->index + 1);

        ++used_slots;
    }

    void post_status(controller& value, uint8_t status) {
        static_cast<unsigned char*>(
            value.pending.request.data())[value.pending.status_offset] = status;
    }

    void wake_counting(astia::io::request& request, unsigned& count) {
        request.wake_handler_set(
            [](void* context) { ++*static_cast<unsigned*>(context); }, &count);
    }

    void assert_completed_once(controller& value, astia::io::request& request,
                               unsigned& wakes) {
        long result = 0;

        assert(!value.complete_async(request, result));
        assert(!value.pending.active);
        assert(value.poll_async(request) == -2);
        assert(wakes == 1);
    }

    void test_status_error(uint8_t status, long expected) {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::input);

        unsigned wakes = 0;

        wake_counting(request, wakes);

        assert(value.submit_async(request) == 0);

        request.device().owner = &value;

        post_status(value, status);
        post_used(value, 0, 512 + 1);

        assert(value.resume_async(request) == expected);
        assert(request.device().owner == nullptr);
        assert(value._requestqueue.used_index == 1);
        assert(dma_frees == frees + 1);

        assert_completed_once(value, request, wakes);

        value.release();
    }

    void test_invalid_used_element() {
        const unsigned frees     = dma_frees;
        const unsigned abandoned = abandoned_count;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::input);

        unsigned wakes = 0;

        wake_counting(request, wakes);

        assert(value.submit_async(request) == 0);

        request.device().owner = &value;

        const unsigned head = value.pending.head;

        post_used(value, 1, 512 + 1);

        assert(value.resume_async(request) == -5);
        assert(value._requestqueue.used_index == 1);
        assert(dma_frees == frees);
        assert(abandoned_count == abandoned + 1);
        assert(value._requestqueue.descriptor_in_use[head]);
        assert(value._requestqueue.descriptor_in_use[head + 1]);
        assert(value._requestqueue.descriptor_in_use[head + 2]);

        assert_completed_once(value, request, wakes);

        value.release();
    }

    void test_write_error() {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        std::memset(buffer, 0xa5, sizeof buffer);

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::output);

        unsigned wakes = 0;

        wake_counting(request, wakes);

        assert(value.submit_async(request) == 0);

        request.device().owner = &value;

        post_status(value, status_unsupp);
        post_used(value, 0, 512 + 1);

        assert(value.resume_async(request) == -95);
        assert(value._requestqueue.used_index == 1);
        assert(dma_frees == frees + 1);

        assert_completed_once(value, request, wakes);

        value.release();
    }

    void test_reset_mid_flight() {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::input);

        unsigned wakes = 0;

        wake_counting(request, wakes);

        assert(value.submit_async(request) == 0);

        request.device().owner = &value;

        post_used(value, 0, 512 + 1);

        fake.common[0x14] = status_needs_reset;

        assert(value.resume_async(request) == -5);
        assert(request.device().owner == nullptr);
        assert(value._requestqueue.used_index == 1);
        assert(value.failed);
        assert(dma_frees == frees + 1);

        assert_completed_once(value, request, wakes);

        value.release();
    }

    void test_timeout_without_reset() {
        const unsigned frees     = dma_frees;
        const unsigned abandoned = abandoned_count;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::input);

        unsigned wakes = 0;

        wake_counting(request, wakes);

        assert(value.submit_async(request) == 0);

        request.device().owner = &value;

        const unsigned head = value.pending.head;

        request.timeout_expired(true);

        assert(value.resume_async(request) == -110);
        assert(request.device().owner == nullptr);
        assert(value.failed);
        assert(dma_frees == frees);
        assert(abandoned_count == abandoned + 1);
        assert(value._requestqueue.descriptor_in_use[head]);
        assert(value._requestqueue.descriptor_in_use[head + 1]);
        assert(value._requestqueue.descriptor_in_use[head + 2]);

        assert_completed_once(value, request, wakes);

        value.release();
    }

    void test_sync_timeout_without_reset_quarantines() {
        const unsigned frees     = dma_frees;
        const unsigned abandoned = abandoned_count;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        dma request;

        assert(value.begin_sync(request, buffer, sizeof buffer, 0, false) == 0);

        const unsigned head = value.sync.head;

        assert(value.timeout_sync() == -110);
        assert(value.failed);
        assert(!value.sync.hardware_done);
        assert(!value.sync.quarantined);
        assert(dma_frees == frees);

        value.finish_sync(request);

        assert(!value.sync.active);
        assert(abandoned_count == abandoned + 1);
        assert(dma_frees == frees);
        assert(value._requestqueue.descriptor_in_use[head]);
        assert(value._requestqueue.descriptor_in_use[head + 1]);
        assert(value._requestqueue.descriptor_in_use[head + 2]);

        assert(value.transfer(buffer, sizeof buffer, 0, false) < 0);
        assert(dma_frees == frees);

        value.release();
    }

    void test_sync_timeout_with_confirmed_reset_reuses_slot() {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake, 8, true);

        value._requestqueue.enabled = false;

        alignas(8) unsigned char buffer[512]{};

        dma request;

        assert(value.begin_sync(request, buffer, sizeof buffer, 0, false) == 0);

        const unsigned head = value.sync.head;

        assert(value.timeout_sync() == -110);
        assert(!value.failed);
        assert(value.sync.hardware_done);

        value.finish_sync(request);

        assert(dma_frees == frees + 1);
        assert(value._requestqueue.descriptors_available());

        dma second;

        assert(value.begin_sync(second, buffer, sizeof buffer, 0, false) == 0);
        assert(value.sync.head == head);

        static_cast<unsigned char*>(second.data())[value.sync.status_offset] = status_ok;

        post_used(value, value.sync.head, sizeof buffer + 1);

        assert(value.wait_sync(second, buffer) == static_cast<long>(sizeof buffer));

        value.finish_sync(second);

        assert(dma_frees == frees + 2);
        assert(value._requestqueue.descriptors_available());

        value._requestqueue.enabled = false;

        value.release();
    }

    void test_sync_timeout_late_completion_no_double_free() {
        const unsigned frees     = dma_frees;
        const unsigned abandoned = abandoned_count;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        dma request;

        assert(value.begin_sync(request, buffer, sizeof buffer, 0, false) == 0);

        const unsigned head = value.sync.head;

        assert(value.timeout_sync() == -110);

        post_used(value, head, sizeof buffer + 1);
        value.reap_used();

        assert(!value.sync.hardware_done);

        value.finish_sync(request);

        assert(abandoned_count == abandoned + 1);
        assert(dma_frees == frees);
        assert(value._requestqueue.descriptor_in_use[head]);

        value.release();
    }

    void test_async_timeout_late_completion_no_double_free() {
        const unsigned frees     = dma_frees;
        const unsigned abandoned = abandoned_count;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::input);

        unsigned wakes = 0;

        wake_counting(request, wakes);

        assert(value.submit_async(request) == 0);

        request.device().owner = &value;

        const unsigned head = value.pending.head;

        request.timeout_expired(true);

        assert(value.poll_async(request) == 0);
        assert(value.failed);
        assert(value.pending.quarantined);
        assert(abandoned_count == abandoned + 1);
        assert(dma_frees == frees);

        post_used(value, head, sizeof buffer + 1);

        assert(value.poll_async(request) == 0);
        assert(wakes == 1);

        long result = 0;

        assert(value.complete_async(request, result));
        assert(result == -110);
        assert(!value.pending.active);
        assert(abandoned_count == abandoned + 1);
        assert(dma_frees == frees);
        assert(value._requestqueue.descriptor_in_use[head]);

        value.release();
    }

    void test_repeated_timeouts_reuse_pool() {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake, 8, true);

        alignas(8) unsigned char buffer[512]{};

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::input);

        unsigned wakes = 0;

        wake_counting(request, wakes);

        for (unsigned attempt = 0; attempt < 4; ++attempt) {
            value._requestqueue.enabled = false;

            request.timeout_expired(false);

            request.device().owner = nullptr;

            assert(value.submit_async(request) == 0);

            request.device().owner = &value;

            request.timeout_expired(true);

            assert(value.resume_async(request) == -110);
            assert(!value.failed);
            assert(value._requestqueue.descriptors_available());
        }

        assert(wakes == 4);
        assert(dma_frees == frees + 4);
        assert(value._requestqueue.descriptors_available());

        value._requestqueue.enabled = false;

        value.release();
    }

    void test_sync_async_interleave() {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char async_buffer[512]{};
        alignas(8) unsigned char sync_buffer[512]{};

        astia::io::request request(async_buffer, sizeof async_buffer, 0, 0,
                                   astia::io::direction::input);

        request.device().owner = &value;

        assert(value.submit_async(request) == 0);
        assert(value.pending.head == 0);
        assert(value.pending.count == 3);

        dma sync_request;

        assert(value.begin_sync(sync_request, sync_buffer, sizeof sync_buffer, 512,
                                false) == 0);
        assert(value.sync.active);
        assert(value.sync.head == 3);
        assert(value.sync.head != value.pending.head);
        assert(value.pending.head + value.pending.count <= value.sync.head);

        const unsigned async_head = value.pending.head;
        const unsigned sync_head  = value.sync.head;

        std::memset(static_cast<unsigned char*>(value.pending.request.data()) + 64, 0xa5,
                    sizeof async_buffer);
        std::memset(static_cast<unsigned char*>(sync_request.data()) + 64, 0x5a,
                    sizeof sync_buffer);

        static_cast<unsigned char*>(
            value.pending.request.data())[value.pending.status_offset] = status_ok;
        static_cast<unsigned char*>(sync_request.data())[value.sync.status_offset] =
            status_ok;

        post_used(value, async_head, sizeof async_buffer + 1);
        post_used(value, sync_head, sizeof sync_buffer + 1);

        assert(value.wait_sync(sync_request, sync_buffer) ==
               static_cast<long>(sizeof sync_buffer));

        for (unsigned char byte : sync_buffer) {
            assert(byte == 0x5a);
        }

        for (unsigned char byte : async_buffer) {
            assert(byte == 0);
        }

        value.finish_sync(sync_request);

        assert(!value.sync.active);
        assert(!value._requestqueue.descriptor_in_use[sync_head]);
        assert(value._requestqueue.descriptor_in_use[async_head]);
        assert(value._requestqueue.descriptor_in_use[async_head + 1]);
        assert(value._requestqueue.descriptor_in_use[async_head + 2]);

        assert(value.poll_async(request) == 0);

        long result = 0;

        assert(value.complete_async(request, result));
        assert(result == static_cast<long>(sizeof async_buffer));

        for (unsigned char byte : async_buffer) {
            assert(byte == 0xa5);
        }

        assert(value._requestqueue.descriptors_available());
        assert(dma_frees == frees + 2);

        value.release();
    }

    void test_async_after_sync() {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char async_buffer[512]{};
        alignas(8) unsigned char sync_buffer[512]{};

        dma sync_request;

        assert(value.begin_sync(sync_request, sync_buffer, sizeof sync_buffer, 0,
                                false) == 0);
        assert(value.sync.head == 0);

        astia::io::request request(async_buffer, sizeof async_buffer, 0, 0,
                                   astia::io::direction::input);

        request.device().owner = &value;

        assert(value.submit_async(request) == 0);
        assert(value.pending.head == 3);
        assert(value.pending.head != value.sync.head);
        assert(value.sync.head + value.sync.count <= value.pending.head);

        const unsigned async_head = value.pending.head;
        const unsigned sync_head  = value.sync.head;

        std::memset(static_cast<unsigned char*>(value.pending.request.data()) + 64, 0xa5,
                    sizeof async_buffer);
        std::memset(static_cast<unsigned char*>(sync_request.data()) + 64, 0x5a,
                    sizeof sync_buffer);

        static_cast<unsigned char*>(
            value.pending.request.data())[value.pending.status_offset] = status_ok;
        static_cast<unsigned char*>(sync_request.data())[value.sync.status_offset] =
            status_ok;

        post_used(value, sync_head, sizeof sync_buffer + 1);
        post_used(value, async_head, sizeof async_buffer + 1);

        assert(value.wait_sync(sync_request, sync_buffer) ==
               static_cast<long>(sizeof sync_buffer));

        for (unsigned char byte : sync_buffer) {
            assert(byte == 0x5a);
        }

        value.finish_sync(sync_request);

        assert(!value._requestqueue.descriptor_in_use[sync_head]);
        assert(value._requestqueue.descriptor_in_use[async_head]);

        assert(value.poll_async(request) == 0);

        long result = 0;

        assert(value.complete_async(request, result));
        assert(result == static_cast<long>(sizeof async_buffer));

        for (unsigned char byte : async_buffer) {
            assert(byte == 0xa5);
        }

        assert(value._requestqueue.descriptors_available());
        assert(dma_frees == frees + 2);

        value.release();
    }

    void test_cancel_without_retain_releases_slot() {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::input);

        unsigned wakes = 0;

        wake_counting(request, wakes);

        assert(value.submit_async(request) == 0);

        request.device().owner = &value;

        const unsigned head = value.pending.head;

        post_used(value, head, sizeof buffer + 1);

        assert(value.cancel_async(request, false) == 0);
        assert(!value.pending.active);
        assert(value._requestqueue.descriptors_available());
        assert(dma_frees == frees + 1);
        assert(wakes == 0);

        astia::io::request second(buffer, sizeof buffer, 0, 0,
                                  astia::io::direction::input);

        wake_counting(second, wakes);

        assert(value.submit_async(second) == 0);
        assert(value.pending.head == head);

        static_cast<unsigned char*>(
            value.pending.request.data())[value.pending.status_offset] = status_ok;

        post_used(value, value.pending.head, sizeof buffer + 1);

        assert(value.resume_async(second) == static_cast<long>(sizeof buffer));
        assert(!value.pending.active);
        assert(value._requestqueue.descriptors_available());
        assert(dma_frees == frees + 2);

        value.release();
    }

    void test_cancel_with_retain_completes_once() {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::input);

        unsigned wakes = 0;

        wake_counting(request, wakes);

        assert(value.submit_async(request) == 0);

        request.device().owner = &value;

        const unsigned head = value.pending.head;

        post_used(value, head, sizeof buffer + 1);

        assert(value.cancel_async(request, true) == 0);
        assert(value.pending.active);
        assert(value._requestqueue.descriptor_in_use[head]);
        assert(wakes == 1);

        long result = 0;

        assert(value.complete_async(request, result));
        assert(result == -125);
        assert(!value.pending.active);
        assert(value._requestqueue.descriptors_available());
        assert(dma_frees == frees + 1);
        assert(wakes == 1);
        assert(!value.complete_async(request, result));

        value.release();
    }

    void test_reset_reclaims_non_retained_slot() {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::input);

        assert(value.submit_async(request) == 0);

        request.device().owner = &value;

        value.pending.io            = nullptr;
        value.pending.completed     = true;
        value.pending.hardware_done = true;

        value.quiesce();

        assert(!value.pending.active);
        assert(value._requestqueue.descriptors_available());
        assert(dma_frees == frees + 1);

        value.release();
    }

    void test_cancel_submit_stress_keeps_slots() {
        const unsigned frees = dma_frees;

        controller  value{};
        fake_device fake{};

        configure(value, fake);

        alignas(8) unsigned char buffer[512]{};

        astia::io::request request(buffer, sizeof buffer, 0, 0,
                                   astia::io::direction::input);

        unsigned wakes = 0;

        wake_counting(request, wakes);

        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            assert(value.submit_async(request) == 0);
            assert(!value._requestqueue.descriptors_available());

            const unsigned head = value.pending.head;

            post_used(value, head, sizeof buffer + 1);

            assert(value.cancel_async(request, false) == 0);
            assert(!value.pending.active);
            assert(value._requestqueue.descriptors_available());
        }

        assert(wakes == 0);
        assert(dma_frees == frees + 32);

        value.release();
    }

    void test_sync_rejected_without_space() {
        controller  value{};
        fake_device fake{};

        configure(value, fake, 4);

        alignas(8) unsigned char async_buffer[512]{};
        alignas(8) unsigned char sync_buffer[512]{};

        astia::io::request request(async_buffer, sizeof async_buffer, 0, 0,
                                   astia::io::direction::input);

        request.device().owner = &value;

        assert(value.submit_async(request) == 0);
        assert(value.pending.count == 3);

        dma sync_request;

        assert(value.begin_sync(sync_request, sync_buffer, sizeof sync_buffer, 0,
                                false) == -16);
        assert(!value.sync.active);

        static_cast<unsigned char*>(
            value.pending.request.data())[value.pending.status_offset] = status_ok;

        post_used(value, value.pending.head, sizeof async_buffer + 1);

        assert(value.poll_async(request) == 0);

        long result = 0;

        assert(value.complete_async(request, result));
        assert(result == static_cast<long>(sizeof async_buffer));
        assert(value._requestqueue.descriptors_available());

        assert(value.begin_sync(sync_request, sync_buffer, sizeof sync_buffer, 0,
                                false) == 0);

        const unsigned sync_head = value.sync.head;

        static_cast<unsigned char*>(sync_request.data())[value.sync.status_offset] =
            status_ok;

        post_used(value, sync_head, sizeof sync_buffer + 1);

        assert(value.wait_sync(sync_request, sync_buffer) ==
               static_cast<long>(sizeof sync_buffer));

        value.finish_sync(sync_request);

        assert(!value._requestqueue.descriptor_in_use[sync_head]);
        assert(value._requestqueue.descriptors_available());

        value.release();
    }
}

int main() {
    test_status_error(1, -5);
    test_status_error(status_unsupp, -95);
    test_invalid_used_element();
    test_write_error();
    test_reset_mid_flight();
    test_timeout_without_reset();
    test_sync_timeout_without_reset_quarantines();
    test_sync_timeout_with_confirmed_reset_reuses_slot();
    test_sync_timeout_late_completion_no_double_free();
    test_async_timeout_late_completion_no_double_free();
    test_repeated_timeouts_reuse_pool();
    test_sync_async_interleave();
    test_async_after_sync();
    test_sync_rejected_without_space();
    test_cancel_without_retain_releases_slot();
    test_cancel_with_retain_completes_once();
    test_reset_reclaims_non_retained_slot();
    test_cancel_submit_stress_keeps_slots();

    assert(dma_allocations == dma_frees + abandoned_count);
    assert(used_slots == 49);

    for (unsigned i = 0; i < abandoned_count; ++i) {
        std::free(abandoned[i]);
    }

    return 0;
}

namespace astia::arch {
    void cpu::relax() noexcept {}

    void cpu::full_fence() noexcept {}
} // namespace astia::arch
