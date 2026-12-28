#include <astia/arch/cpu.hpp>
#include <astia/atomic.hpp>
#include <astia/core/name.hpp>
#include <astia/core/task.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/dev/driver.hpp>
#include <astia/dev/pci_irq.hpp>
#include <astia/di/context.hpp>
#include <astia/fs.hpp>
#include <astia/hw/pci.hpp>
#include <astia/io.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/share.hpp>
#include <astia/module.hpp>
#include <astia/proc/user_mem.hpp>

#include "nvme_protocol.hpp"

namespace {
    using astia::operator""_ms;
    using nvme_logs       = astia::log::context<"nvme">;
    using nvme_controller = nvme_logs::child<"controller">;
    using nvme_queue      = nvme_logs::child<"queue">;
    using nvme_namespace  = nvme_logs::child<"namespace">;
    using nvme_selftest   = nvme_logs::child<"selftest">;
} // namespace

namespace {
    constexpr unsigned queue_depth        = 16;
    constexpr unsigned timeout_spins      = 4000000;
    constexpr unsigned admin_identify     = 0x06;
    constexpr unsigned admin_create_io_cq = 0x05;
    constexpr unsigned admin_create_io_sq = 0x01;
    constexpr unsigned io_flush           = 0x00;
    constexpr unsigned io_write           = 0x01;
    constexpr unsigned io_read            = 0x02;
    constexpr unsigned max_async_requests = 4;
    constexpr unsigned max_sync_requests  = 4;
    constexpr unsigned max_retired_cids   = 32;
    constexpr unsigned max_namespaces     = 16;
    constexpr unsigned csts_fatal         = 1u << 1;
    constexpr unsigned register_space     = 0x1000;

    using dma = astia::mm::dma_buffer;

    using astia::hw::pci_mmio_region;

    using command = nvme_protocol::command;

    struct completion {
        unsigned dword[4]{};
    };

    struct sync_request {
        bool           used        = false;
        bool           completed   = false;
        bool           quarantined = false;
        unsigned short cid         = 0;
        unsigned       status      = 0;
        dma            bounce;
    };

    struct controller;

    struct namespace_device {
        controller*        owner      = nullptr;
        unsigned           id         = 0;
        unsigned long long size       = 0;
        unsigned           block_size = 0;
        char               path[32]{};
    };

    // A CID retired before its completion was observed.  It must not be handed
    // out again until the late completion arrives or a controller reset proves
    // that no pre-reset completion can still be delivered.
    struct retired_cid {
        unsigned short cid        = 0;
        astia::u32     generation = 0;
    };

    struct async_request {
        bool                used                = false;
        bool                canceled            = false;
        bool                completed           = false;
        bool                hardware_done       = false;
        bool                quarantined         = false;
        bool                completion_observed = false;
        unsigned short      cid                 = 0;
        astia::u32          generation          = 0;
        astia::io::request* request             = nullptr;
        long                result              = 0;
        bool                direct_dma          = false;
        dma                 bounce;
    };

    struct controller : astia::dev::irqable {
        astia::hw::pci_device*    pci             = nullptr;
        volatile unsigned char*   registers       = nullptr;
        unsigned long long        capability      = 0;
        unsigned                  doorbell_stride = 4;
        unsigned                  namespace_count = 0;
        char                      path_base[32]{};
        namespace_device          namespaces[max_namespaces]{};
        unsigned short            admin_sq_tail      = 0;
        unsigned short            admin_cq_head      = 0;
        unsigned short            io_sq_tail         = 0;
        unsigned short            io_cq_head         = 0;
        unsigned char             admin_cq_phase     = 1;
        unsigned char             io_cq_phase        = 1;
        unsigned short            admin_cid          = 1;
        unsigned short            io_cid             = 1;
        bool                      started            = false;
        bool                      failed             = false;
        bool                      recovering         = false;
        bool                      last_reset_stopped = false;
        bool                      msix_active        = false;
        bool                      irq_claimed        = false;
        bool                      quiescing          = false;
        bool                      quiesce_safe       = true;
        bool                      release_pending    = false;
        bool                      dma_enabled        = false;
        volatile bool             interrupt_pending  = false;
        bool                      servicing_cq       = false;
        unsigned                  interrupts_seen    = 0;
        unsigned                  stale_completions  = 0;
        unsigned                  interrupt_line     = 0;
        astia::hw::pci_msix_route msix_route{};
        pci_mmio_region           bar;
        astia::u32                cid_generation = 0;
        retired_cid               retired_cids[max_retired_cids]{};
        unsigned                  retired_cid_count = 0;
        async_request             async_requests[max_async_requests]{};
        sync_request              sync_requests[max_sync_requests]{};
        dma                       admin_sq;
        dma                       admin_cq;
        dma                       io_sq;
        dma                       io_cq;
        dma                       identify_page;

        unsigned read32(unsigned offset) const {
            return *reinterpret_cast<volatile const unsigned*>(registers + offset);
        }

        unsigned long long read64(unsigned offset) const {
            return static_cast<unsigned long long>(read32(offset)) |
                   (static_cast<unsigned long long>(read32(offset + 4)) << 32);
        }

        void write32(unsigned offset, unsigned value) {
            *reinterpret_cast<volatile unsigned*>(registers + offset) = value;
        }

        void doorbell(unsigned queue, bool completion_queue, unsigned short value) {
            const unsigned index = queue * 2 + (completion_queue ? 1 : 0);

            write32(register_space + index * doorbell_stride, value);
        }

        bool wait_ready(bool ready, bool reject_fatal = true) const {
            for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                const bool observed = (read32(0x1c) & 1) != 0;
                if (observed == ready)
                    return !reject_fatal || (read32(0x1c) & csts_fatal) == 0;

                astia::arch::cpu::relax();
            }

            return false;
        }

        bool fatal() const {
            return registers != nullptr && (read32(0x1c) & csts_fatal) != 0;
        }

        void reset_queue_state() {
            admin_sq_tail     = 0;
            admin_cq_head     = 0;
            io_sq_tail        = 0;
            io_cq_head        = 0;
            admin_cq_phase    = 1;
            io_cq_phase       = 1;
            admin_cid         = 1;
            io_cid            = 1;
            interrupt_pending = false;
            // A confirmed controller reset drops every command the device had
            // accepted, so no retired CID from before the reset can complete.
            retired_cid_count = 0;

            for (sync_request& pending : sync_requests) {
                pending.bounce.release();

                pending = {};
            }

            dma* queues[] = {&admin_sq, &admin_cq, &io_sq, &io_cq};

            for (dma* queue : queues) {
                if (!static_cast<bool>(*queue))
                    continue;

                auto* bytes         = static_cast<volatile unsigned char*>(queue->data());
                const uint64_t size = queue->pages() * astia::mm::page_size;

                for (uint64_t i = 0; i < size; ++i) {
                    bytes[i] = 0;
                }
            }
        }

        bool controller_reset() {
            if (registers == nullptr)
                return false;

            write32(0x14, 0);

            if (!wait_ready(false, false))
                return false;

            reset_queue_state();

            started = false;

            nvme_controller::info("%s", fatal() ? "fatal" : "reset");

            return true;
        }

        void fail_async_requests(long result) {
            for (async_request& pending : async_requests) {
                if (!pending.used)
                    continue;

                if (!pending.completed) {
                    pending.result    = result;
                    pending.completed = true;
                }
            }
        }

        static void finish_async(async_request& pending, long result) {
            pending.result              = result;
            pending.completed           = true;
            pending.hardware_done       = true;
            pending.completion_observed = true;

            if (pending.request != nullptr && pending.request->device().owner != nullptr)
                pending.request->wake();
        }

        void quarantine(async_request& pending) {
            if (pending.quarantined)
                return;

            pending.hardware_done = false;
            pending.quarantined   = true;
        }

        void quarantine_inflight() {
            for (async_request& pending : async_requests) {
                if (pending.used && !pending.hardware_done)
                    quarantine(pending);
            }
        }

        bool confirm_device_stopped() {
            const bool reset_confirmed = abort_controller();
            if (!reset_confirmed) {
                failed  = true;
                started = false;

                quarantine_inflight();
            }

            return reset_confirmed;
        }

        bool cid_retired(unsigned short cid) const {
            for (unsigned i = 0; i < retired_cid_count; ++i) {
                if (retired_cids[i].cid == cid)
                    return true;
            }

            return false;
        }

        bool consume_retired_cid(unsigned short cid) {
            for (unsigned i = 0; i < retired_cid_count; ++i) {
                if (retired_cids[i].cid != cid)
                    continue;

                retired_cids[i] = retired_cids[--retired_cid_count];

                return true;
            }

            return false;
        }

        bool retire_async_cid(unsigned short cid, astia::u32 generation) {
            if (cid_retired(cid))
                return true;

            // No tombstone slot left.  A confirmed reset drops every earlier
            // command, so the CID and all pending tombstones become safe.
            if (retired_cid_count == max_retired_cids) {
                if (quiescing || !confirm_device_stopped())
                    return false;

                return true;
            }

            retired_cids[retired_cid_count++] = retired_cid{cid, generation};

            return true;
        }

        // A slot owns one DMA bounce buffer.  It is returned exactly once, and
        // only when the device can no longer touch it: the completion was
        // observed, or a controller reset was confirmed.  A quarantined slot
        // keeps its buffer for good because a late device write into released
        // memory cannot be recovered from.  When no completion was observed
        // the CID is retired first, so a late completion for it cannot be
        // matched to a recycled slot.
        bool release_async_slot(async_request& pending) {
            if (!pending.used || !pending.hardware_done || pending.quarantined)
                return false;

            if (!pending.completion_observed &&
                !retire_async_cid(pending.cid, pending.generation)) {
                quarantine(pending);

                return false;
            }

            pending.bounce.release();

            pending = {};

            return true;
        }

        // Scope guard for a non-retained cancel, which has no later
        // complete_async() to return the slot.  The generation pins the exact
        // command, so a slot recycled under the same CID is never released by
        // mistake.
        class slot_lease {
            public:
            slot_lease(controller& owner, async_request& slot, bool armed)
                : _owner(owner), _cid(slot.cid), _generation(slot.generation),
                  _armed(armed) {}

            slot_lease(const slot_lease&)            = delete;
            slot_lease& operator=(const slot_lease&) = delete;

            ~slot_lease() {
                if (!_armed)
                    return;

                async_request* slot = _owner.find_async(_cid);

                if (slot == nullptr || slot->generation != _generation)
                    return;

                if (_owner.release_async_slot(*slot) && _owner.release_pending)
                    _owner.release();
            }

            private:
            controller&    _owner;
            unsigned short _cid;
            astia::u32     _generation;
            bool           _armed;
        };

        struct service_guard {
            bool& busy;

            ~service_guard() {
                astia::atomic_ref<bool>(busy).store(false, astia::memory_order::release);
            }
        };

        bool begin_service() {
            return !astia::atomic_ref<bool>(servicing_cq)
                        .exchange(true, astia::memory_order::acquire);
        }

        async_request* find_async(unsigned short cid) {
            for (async_request& pending : async_requests) {
                if (pending.used && pending.cid == cid)
                    return &pending;
            }

            return nullptr;
        }

        sync_request* find_sync(unsigned short cid) {
            for (sync_request& pending : sync_requests) {
                if (pending.used && pending.cid == cid)
                    return &pending;
            }

            return nullptr;
        }

        async_request* find_async_by_request(astia::io::request& request) {
            for (async_request& pending : async_requests) {
                if (pending.used && pending.request == &request)
                    return &pending;
            }

            return nullptr;
        }

        unsigned short allocate_cid() {
            while (true) {
                const unsigned short cid = io_cid++;

                if (find_async(cid) == nullptr && find_sync(cid) == nullptr &&
                    !cid_retired(cid))
                    return cid;
            }
        }

        bool begin_sync(unsigned short& cid) {
            for (sync_request& pending : sync_requests) {
                if (pending.used)
                    continue;

                const unsigned short allocated = allocate_cid();

                pending      = {};
                pending.used = true;
                pending.cid = cid = allocated;

                return true;
            }

            return false;
        }

        void end_sync(unsigned short cid) {
            sync_request* pending = find_sync(cid);
            if (pending != nullptr) {
                pending->bounce.release();

                *pending = {};
            }
        }

        bool take_sync_completion(unsigned short cid, unsigned& status) {
            sync_request* pending = find_sync(cid);

            if (pending == nullptr || !pending->completed)
                return false;

            status = pending->status;

            return true;
        }

        bool peek_io_completion(unsigned spins, unsigned& dw3) {
            auto* entries = static_cast<volatile completion*>(io_cq.data());

            for (unsigned spin = 0; spin < spins; ++spin) {
                dw3 = entries[io_cq_head].dword[3];

                if (((dw3 >> 16) & 1) == io_cq_phase)
                    return true;

                astia::arch::cpu::relax();
            }

            return false;
        }

        void retire_io_completion() {
            io_cq_head = static_cast<unsigned short>((io_cq_head + 1) % queue_depth);
            if (io_cq_head == 0)
                io_cq_phase ^= 1;

            doorbell(1, true, io_cq_head);
        }

        void complete_async_hardware(async_request& found, unsigned status) {
            if (!found.canceled && found.request != nullptr && !found.completed) {
                long result =
                    status == 0 ? static_cast<long>(found.request->length()) : -5;

                finish_async(found, result);
            }

            if (found.canceled) {
                found.hardware_done       = true;
                found.completion_observed = true;

                if (found.request != nullptr) {
                    if (found.request->device().owner != nullptr)
                        found.request->wake();
                }
                else if (!found.quarantined) {
                    (void) release_async_slot(found);
                }
            }
        }

        bool dispatch_io_completion(unsigned dw3) {
            const unsigned short cid    = static_cast<unsigned short>(dw3 & 0xffff);
            const unsigned       status = (dw3 >> 17) & 0x7ff;

            // A retired CID has no live owner.  Drop its late completion before
            // looking up slots, so it can never complete a recycled request,
            // and release the tombstone now that the completion is consumed.
            if (consume_retired_cid(cid))
                return false;

            async_request* async = find_async(cid);
            if (async != nullptr) {
                if (async->completed && !async->canceled)
                    return false;

                complete_async_hardware(*async, status);

                return true;
            }

            sync_request* sync = find_sync(cid);

            if (sync != nullptr && !sync->completed) {
                sync->status    = status;
                sync->completed = true;

                return true;
            }

            return false;
        }

        void consume_io_completion(unsigned dw3) {
            if (!dispatch_io_completion(dw3)) {
                ++stale_completions;

                nvme_queue::info("%s=%llu", "discarded stale completion cid",
                                 static_cast<unsigned long long>(dw3 & 0xffff));
            }

            retire_io_completion();
        }

        void acknowledge_async_hardware() {
            for (async_request& pending : async_requests) {
                if (!pending.used || !pending.completed)
                    continue;

                pending.hardware_done = true;

                if (pending.request != nullptr &&
                    pending.request->device().owner != nullptr)
                    pending.request->wake();
            }
        }

        bool recover_controller() {
            last_reset_stopped = false;

            if (recovering)
                return false;

            recovering = true;

            fail_async_requests(-5);

            const bool own_msix = msix_route.active();
            const bool masked   = !own_msix || astia::hw::pci_msix_disable(&msix_route);
            const bool reset    = masked && controller_reset();

            last_reset_stopped = reset;

            if (reset)
                acknowledge_async_hardware();

            const bool ready      = reset && reset_and_enable();
            const bool identified = ready && identify();
            const bool queues     = identified && create_io_queues();
            const bool enabled =
                queues && (!own_msix || (astia::hw::pci_msix_enable(&msix_route) &&
                                         astia::hw::pci_msix_unmask(&msix_route)));

            recovering = false;

            if (!masked || !enabled) {
                started = false;

                nvme_controller::info("recovery failed");

                return false;
            }

            started = true;

            nvme_controller::info("recovery ok");

            return true;
        }

        bool abort_controller() {
            if (recovering) {
                started = false;

                return false;
            }

            if (!recover_controller())
                started = false;

            return last_reset_stopped;
        }

        bool valid_transfer(const namespace_device& value, void* buffer, unsigned length,
                            unsigned long long offset) const {
            return value.owner == this &&
                   nvme_protocol::valid_transfer(
                       {started && !failed, value.size, value.block_size}, buffer, length,
                       offset);
        }

        bool set_prp(command& value, uint64_t physical, unsigned length) {
            return nvme_protocol::set_prp(value, physical, length);
        }

        void set_address(unsigned offset, unsigned long long address) {
            write32(offset, static_cast<unsigned>(address));
            write32(offset + 4, static_cast<unsigned>(address >> 32));
        }

        bool allocate_queues() {
            if (admin_sq.allocate() && admin_cq.allocate() && io_sq.allocate() &&
                io_cq.allocate() && identify_page.allocate())
                return true;

            admin_sq.release();
            admin_cq.release();
            io_sq.release();
            io_cq.release();
            identify_page.release();

            return false;
        }

        bool reset_and_enable() {
            doorbell_stride = 4u << static_cast<unsigned>((capability >> 32) & 0xf);

            if ((read32(0x14) & 1) != 0)
                write32(0x14, 0);

            if (!wait_ready(false, false))
                return false;

            if (!nvme_protocol::valid_queue_depth(
                    queue_depth, static_cast<unsigned>((capability & 0xffffu) + 1u)))
                return false;

            write32(0x24, (queue_depth - 1) << 16 | (queue_depth - 1));
            set_address(0x28, admin_sq.physical());
            set_address(0x30, admin_cq.physical());
            write32(0x14, (4u << 20) | (6u << 16) | 1u);

            return wait_ready(true);
        }

        void submit_admin(command& value, unsigned long long data) {
            value.dword[6] = static_cast<unsigned>(data);
            value.dword[7] = static_cast<unsigned>(data >> 32);

            auto* entries = static_cast<command*>(admin_sq.data());

            entries[admin_sq_tail] = value;
            admin_sq_tail =
                static_cast<unsigned short>((admin_sq_tail + 1) % queue_depth);

            doorbell(0, false, admin_sq_tail);
        }

        unsigned poll_admin() {
            auto* entries = static_cast<volatile completion*>(admin_cq.data());

            for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                const unsigned dw3 = entries[admin_cq_head].dword[3];

                if (((dw3 >> 16) & 1) == admin_cq_phase) {
                    const unsigned status = (dw3 >> 17) & 0x7ff;

                    admin_cq_head =
                        static_cast<unsigned short>((admin_cq_head + 1) % queue_depth);
                    if (admin_cq_head == 0)
                        admin_cq_phase ^= 1;

                    doorbell(0, true, admin_cq_head);

                    return status;
                }

                astia::arch::cpu::relax();
            }

            abort_controller();

            return ~0u;
        }

        bool identify_namespace(namespace_device& value) {
            auto* data = static_cast<unsigned char*>(identify_page.data());

            for (unsigned i = 0; i < astia::mm::page_size; ++i) {
                data[i] = 0;
            }

            command identify_value{};

            identify_value.dword[0] =
                admin_identify | (static_cast<unsigned>(admin_cid++) << 16);
            identify_value.dword[1] = value.id;

            submit_admin(identify_value, identify_page.physical());

            if (poll_admin() != 0)
                return false;

            const unsigned long long size = *reinterpret_cast<unsigned long long*>(data);
            const unsigned           format = data[26] & 0xf;

            if (size == 0 || format >= 16)
                return false;

            const unsigned exponent = data[128 + format * 4 + 2];

            if (exponent < 9 || exponent > 12)
                return false;

            const unsigned bytes = 1u << exponent;

            if (size > ~uint64_t{0} / bytes)
                return false;

            value.owner      = this;
            value.size       = size;
            value.block_size = bytes;

            return true;
        }

        bool format_path(char* out, unsigned capacity, unsigned id) const {
            unsigned base_length = 0;

            while (path_base[base_length] != '\0') {
                ++base_length;
            }

            if (base_length == 0)
                return false;

            unsigned char digits[10]{};
            unsigned      count = 0;

            do {
                digits[count++] = static_cast<unsigned char>('0' + id % 10);
                id /= 10;
            } while (id != 0 && count < sizeof(digits));

            if (id != 0 || base_length + count + 2 > capacity)
                return false;

            for (unsigned i = 0; i < base_length; ++i) {
                out[i] = path_base[i];
            }

            out[base_length] = 'n';

            for (unsigned i = 0; i < count; ++i) {
                out[base_length + 1 + i] = static_cast<char>(digits[count - i - 1]);
            }

            out[base_length + count + 1] = '\0';

            return true;
        }

        bool make_path(namespace_device& value) {
            return format_path(value.path, sizeof(value.path), value.id);
        }

        bool identify() {
            auto* data = static_cast<unsigned char*>(identify_page.data());

            for (unsigned i = 0; i < astia::mm::page_size; ++i) {
                data[i] = 0;
            }

            command identify_controller{};

            identify_controller.dword[0] =
                admin_identify | (static_cast<unsigned>(admin_cid++) << 16);
            identify_controller.dword[10] = 1;

            submit_admin(identify_controller, identify_page.physical());

            if (poll_admin() != 0)
                return false;

            const unsigned max_namespace_id = *reinterpret_cast<unsigned*>(data + 516);
            if (max_namespace_id == 0)
                return false;

            namespace_count = 0;

            unsigned cursor = 0;

            while (true) {
                for (unsigned i = 0; i < astia::mm::page_size; ++i) {
                    data[i] = 0;
                }

                command list{};

                list.dword[0] =
                    admin_identify | (static_cast<unsigned>(admin_cid++) << 16);
                list.dword[1]  = cursor;
                list.dword[10] = 2;

                submit_admin(list, identify_page.physical());

                if (poll_admin() != 0)
                    return false;

                unsigned ids[astia::mm::page_size / sizeof(unsigned)]{};
                unsigned entries  = 0;
                unsigned previous = cursor;

                for (; entries < astia::mm::page_size / sizeof(unsigned); ++entries) {
                    const unsigned id = *reinterpret_cast<unsigned*>(data + entries * 4);
                    if (id == 0)
                        break;

                    if (id <= previous || id > max_namespace_id ||
                        namespace_count + entries >= max_namespaces)
                        return false;

                    ids[entries] = id;
                    previous     = id;
                }

                for (unsigned i = 0; i < entries; ++i) {
                    namespace_device& value = namespaces[namespace_count++];

                    value    = {};
                    value.id = ids[i];

                    if (!identify_namespace(value) || !make_path(value))
                        return false;

                    cursor = value.id;
                }

                if (entries < astia::mm::page_size / sizeof(unsigned))
                    break;

                if (cursor == 0)
                    return false;
            }

            return namespace_count != 0;
        }

        bool flush(namespace_device& value) {
            if (!started || failed || value.owner != this)
                return false;

            unsigned short cid = 0;

            if (!begin_sync(cid))
                return false;

            command request{};

            request.dword[0] = io_flush | (static_cast<unsigned>(cid) << 16);
            request.dword[1] = value.id;

            submit_io(request);

            const unsigned status = poll_io(cid);

            (void) finish_sync(cid);

            return status == 0;
        }

        bool create_io_queues() {
            command cq{};

            cq.dword[0] = admin_create_io_cq | (static_cast<unsigned>(admin_cid++) << 16);
            cq.dword[10] = 1 | ((queue_depth - 1) << 16);

            // IEN only when a usable hardware interrupt exists (INTx or
            // MSI-X); the timer fallback services the queue from its
            // callback, so the device stays quiet.  IV is meaningful for
            // MSI-X only.
            const bool hardware_irq = msix_active || (irq_claimed && !source()->polled());

            cq.dword[11] =
                1 |
                (hardware_irq ? (2u | ((msix_active ? interrupt_line : 0u) << 16)) : 0);

            submit_admin(cq, io_cq.physical());

            if (poll_admin() != 0)
                return false;

            command sq{};

            sq.dword[0] = admin_create_io_sq | (static_cast<unsigned>(admin_cid++) << 16);
            sq.dword[10] = 1 | ((queue_depth - 1) << 16);
            sq.dword[11] = 1 | (1u << 16);

            submit_admin(sq, io_sq.physical());

            return poll_admin() == 0;
        }

        int submit_async(namespace_device& value, astia::io::request& request) {
            if (quiescing || !started || failed)
                return -19;

            if (request.direction() != astia::io::direction::input &&
                request.direction() != astia::io::direction::output)
                return -22;

            void* validation_buffer =
                request.buffer() != nullptr || !request.has_physical()
                    ? request.buffer()
                    : reinterpret_cast<void*>(1);

            if (!valid_transfer(value, validation_buffer, request.length(),
                                request.offset()))
                return -22;

            for (async_request& pending : async_requests) {
                if (pending.used)
                    continue;

                pending = {};

                pending.used          = true;
                pending.request       = &request;
                pending.hardware_done = false;
                pending.generation    = ++cid_generation;

                request.poll_interval_ns(1_ms);
                request.timeout_ns(1_ms);

                pending.cid = allocate_cid();

                command command_value{};

                const bool write = request.direction() == astia::io::direction::output;
                const bool direct =
                    request.has_physical() &&
                    nvme_protocol::set_prp(command_value, request.physical(),
                                           request.length());

                pending.direct_dma = direct;

                if (!direct && !pending.bounce.allocate(
                                   nvme_protocol::page_count(request.length()))) {
                    pending = {};

                    return -12;
                }

                if (!direct && write) {
                    astia::mm::kernel_mapping mapping;
                    void*                     source_buffer = nullptr;

                    if (!request.map_buffer(mapping, source_buffer)) {
                        pending.bounce.release();

                        pending = {};

                        return -12;
                    }

                    auto* source = static_cast<const unsigned char*>(source_buffer);
                    auto* target = static_cast<unsigned char*>(pending.bounce.data());

                    for (unsigned i = 0; i < request.length(); ++i) {
                        target[i] = source[i];
                    }
                }

                command_value.dword[0] = (write ? io_write : io_read) |
                                         (static_cast<unsigned>(pending.cid) << 16);
                command_value.dword[1] = value.id;

                if (!direct && !set_prp(command_value, pending.bounce.physical(),
                                        request.length())) {
                    pending.bounce.release();

                    pending = {};

                    return -22;
                }

                command_value.dword[10] =
                    static_cast<unsigned>(request.offset() / value.block_size);
                command_value.dword[11] =
                    static_cast<unsigned>((request.offset() / value.block_size) >> 32);
                command_value.dword[12] =
                    (write ? (1u << 30) : 0) | (request.length() / value.block_size - 1);

                submit_io(command_value);

                return 0;
            }

            return -16;
        }

        int cancel_async(astia::io::request& request, bool retain) {
            async_request* found = find_async_by_request(request);
            if (found == nullptr)
                return -2;

            // A non-retained cancel has no later complete_async() to return the
            // slot, so the lease owns that release on every exit.
            slot_lease lease{*this, *found, !retain};

            const unsigned short cid = found->cid;

            const astia::u32 generation = found->generation;

            found->canceled  = true;
            found->result    = -125;
            found->completed = true;

            if (!retain)
                found->request = nullptr;

            if (!found->hardware_done && !quiescing) {
                // Reap a completion the device already posted for this CID
                // before deciding the controller has to be reset.
                service_async();

                found = find_async(cid);

                if (found == nullptr || found->generation != generation)
                    return 0;

                if (!found->hardware_done) {
                    if (confirm_device_stopped())
                        found->hardware_done = true;
                    else
                        quarantine(*found);
                }
            }

            if (retain && (found->hardware_done || found->quarantined) &&
                found->request != nullptr && found->request->device().owner != nullptr)
                found->request->wake();

            return 0;
        }

        int poll_async(astia::io::request& request) {
            if (quiescing)
                return 0;

            service_async();

            for (async_request& pending : async_requests) {
                if (!pending.used || pending.request != &request)
                    continue;

                if (!pending.completed && request.timeout_expired()) {
                    const bool reset_confirmed = confirm_device_stopped();

                    pending.result    = -110;
                    pending.completed = true;

                    if (reset_confirmed) {
                        pending.hardware_done = true;
                    }
                    else {
                        quarantine(pending);

                        if (pending.request != nullptr &&
                            pending.request->device().owner != nullptr)
                            pending.request->wake();
                    }
                }

                return 0;
            }

            return 0;
        }

        bool complete_async(astia::io::request& request, long& result) {
            for (async_request& pending : async_requests) {
                if (!pending.used || pending.request != &request || !pending.completed ||
                    !(pending.hardware_done || pending.quarantined))
                    continue;

                result = pending.result;

                if (result >= 0 && !pending.direct_dma &&
                    request.direction() == astia::io::direction::input) {
                    astia::mm::kernel_mapping mapping;
                    void*                     destination = nullptr;

                    if (!request.map_buffer(mapping, destination)) {
                        result = -12;
                    }
                    else {
                        auto* source =
                            static_cast<const unsigned char*>(pending.bounce.data());

                        for (unsigned i = 0; i < request.length(); ++i) {
                            static_cast<unsigned char*>(destination)[i] = source[i];
                        }
                    }
                }

                if (pending.quarantined)
                    pending.request = nullptr;
                else if (!release_async_slot(pending))
                    pending.request = nullptr;

                if (release_pending)
                    release();

                return true;
            }

            return false;
        }

        void service_async() {
            if (quiescing || recovering)
                return;

            if (!begin_service())
                return;

            service_guard guard{servicing_cq};

            unsigned dw3 = 0;

            // The interrupt is the wake: drain what is posted, then leave.
            // Spinning here only delays the handler's return.
            while (peek_io_completion(1, dw3)) {
                consume_io_completion(dw3);
            }
        }

        // NVMe has no ISR register: consuming the completion entries is what
        // deasserts INTx (or retires the MSI-X vector), so the handler only
        // drains the completion queue.
        void handle_interrupt() {
            if (!started || quiescing || recovering)
                return;

            interrupt_pending = true;

            ++interrupts_seen;
            service_async();
        }

        void irq() override {
            handle_interrupt();
        }

        static void msix_interrupt(void* context) {
            static_cast<controller*>(context)->handle_interrupt();
        }

        bool setup_msix() {
#if defined(ASTIA_NVME_FORCE_POLLING)
            return false;
#else
            if (!astia::hw::pci_msix_request(pci, msix_interrupt, this, &msix_route))
                return false;

            if (!astia::hw::pci_msix_program(&msix_route)) {
                astia::hw::pci_msix_release(&msix_route);

                return false;
            }

            if (!astia::hw::pci_msix_enable(&msix_route)) {
                astia::hw::pci_msix_release(&msix_route);

                return false;
            }

            msix_active    = true;
            interrupt_line = msix_route.table_index();

            return true;
#endif
        }

        /// Shared PCI source, used when the controller's own MSI-X setup is
        /// unavailable: claim_source() tries INTx, then MSI-X, then the
        /// timer-backed polled_irq.  Only one of the two setups ever succeeds,
        /// so exactly one interrupt mechanism is active.
        bool setup_pci_irq() {
            astia::dev::irq* irq_source = astia::dev::pci_irq_for(*pci);
            if (irq_source == nullptr)
                return false;

            use(*irq_source);

            // A refused detach in an earlier teardown left this listener
            // attached: it is still ours, so reuse it instead of attaching a
            // duplicate that the source would reject.
            if (irq_claimed) {
                if (irq_source->message_signaled()) {
                    msix_active    = true;
                    interrupt_line = irq_source->line();
                }

                return true;
            }

            if (!claim()) {
                nvme_controller::warning("pci irq claim failed");

                return false;
            }

            irq_claimed = true;

            if (irq_source->message_signaled()) {
                msix_active    = true;
                interrupt_line = irq_source->line();
            }
            else if (irq_source->polled()) {
                nvme_controller::info("polled irq enabled");
            }
            else {
                nvme_controller::info("%s=%u", "irq line", irq_source->line());
            }

            return true;
        }

        /// Detaches the listener from the PCI source.  A refused detach means
        /// a dispatch is in flight: the listener stays attached (the source
        /// keeps refusing) and teardown is deferred, exactly like rtl8139.
        bool detach_irq() {
            if (!irq_claimed)
                return true;

            if (!astia::dev::irqable::release())
                return false;

            irq_claimed = false;

            return true;
        }

        bool start() {
            quiescing          = false;
            failed             = false;
            quiesce_safe       = true;
            last_reset_stopped = false;

            if (!astia::hw::pci_enable_bus_master(pci))
                return false;

            dma_enabled = true;

            struct start_rollback {
                controller& owner;
                bool        committed = false;

                ~start_rollback() {
                    if (!committed)
                        owner.fail_start();
                }
            } guard{*this};

            if (!bar.acquire(*pci, 0))
                return false;

            const unsigned long long mapped = bar.base();
            const unsigned long long size   = bar.length();

            if (mapped == 0 || size < register_space)
                return false;

            if (!astia::hw::pci_disable_msix(*pci))
                return false;

            registers  = reinterpret_cast<volatile unsigned char*>(mapped);
            capability = read64(0);

            if (((capability >> 48) & 0xf) != 0)
                return false;

            if (!allocate_queues())
                return false;

            if (!reset_and_enable())
                return false;

            if (!identify())
                return false;

            if (!setup_msix()) {
                (void) astia::hw::pci_disable_msix(*pci);

#if defined(ASTIA_NVME_FORCE_POLLING)
                nvme_controller::info("polling fallback");
#else
                if (!setup_pci_irq())
                    nvme_controller::info("polling fallback");
#endif
            }

            if (!create_io_queues())
                return false;

            if (msix_active && msix_route.active()) {
                if (!astia::hw::pci_msix_unmask(&msix_route))
                    return false;

                nvme_controller::info("msix enabled");
            }

            started         = true;
            guard.committed = true;

            nvme_namespace::info("%s=%llu", "count",
                                 static_cast<unsigned long long>(namespace_count));
            nvme_namespace::info("%s=%llu", "blocks",
                                 static_cast<unsigned long long>(namespaces[0].size));

            return true;
        }

        void submit_io(command& value) {
            auto* entries = static_cast<command*>(io_sq.data());

            entries[io_sq_tail] = value;
            io_sq_tail = static_cast<unsigned short>((io_sq_tail + 1) % queue_depth);

            doorbell(1, false, io_sq_tail);
        }

        long timeout_sync(unsigned short cid) {
            const bool reset_confirmed = confirm_device_stopped();

            sync_request* pending = find_sync(cid);

            if (pending != nullptr) {
                if (reset_confirmed) {
                    pending->bounce.release();

                    *pending = {};
                }
                else {
                    pending->quarantined = true;
                }
            }

            return -110;
        }

        bool finish_sync(unsigned short cid) {
            sync_request* pending = find_sync(cid);
            if (pending == nullptr)
                return true;

            if (pending->completed) {
                pending->bounce.release();

                *pending = {};

                return true;
            }

            pending->quarantined = true;

            return false;
        }

        /// One pass over the completion queue for a synchronous request.
        bool service_once(unsigned short cid, unsigned& status) {
            if (!begin_service())
                return false;

            service_guard guard{servicing_cq};

            if (take_sync_completion(cid, status))
                return true;

            unsigned dw3 = 0;

            if (peek_io_completion(1, dw3))
                consume_io_completion(dw3);

            return take_sync_completion(cid, status);
        }

        unsigned poll_io(unsigned short cid) {
            unsigned status = 0;

            // Fast window: poll the queue directly.  A fast device answers
            // here and the request costs no interrupt round trip.
            constexpr unsigned poll_window = 4096;

            for (unsigned spin = 0; spin < poll_window; ++spin) {
                if (service_once(cid, status))
                    return status;

                astia::arch::cpu::relax();
            }

            // Slow window: wait for the completion interrupt when it can be
            // delivered here.  cli / check / sti;hlt keeps the wakeup from
            // being lost between the check and the halt.
            if ((msix_active || irq_claimed) && astia::arch::cpu::check_interrupts() &&
                !astia::arch::cpu::in_interrupt()) {
                // Each halt returns on the next interrupt: the completion
                // itself, or the periodic LAPIC tick that bounds the wait
                // when the completion is routed elsewhere.  A short window
                // keeps a dead device on the same timeout budget as before.
                constexpr unsigned halt_window = 32;

                for (unsigned spin = 0; spin < halt_window; ++spin) {
                    astia::arch::cpu::nointerrupts();

                    const bool done = take_sync_completion(cid, status);

                    astia::arch::cpu::interrupts();

                    if (done)
                        return status;

                    astia::arch::cpu::halt();

                    if (service_once(cid, status))
                        return status;
                }
            }

            // Last resort: keep polling until the timeout.
            for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                if (service_once(cid, status))
                    return status;

                astia::arch::cpu::relax();
            }

            (void) timeout_sync(cid);

            return ~0u;
        }

        long read(namespace_device& value, void* buffer, unsigned length,
                  unsigned long long offset) {
            if (!valid_transfer(value, buffer, length, offset))
                return -5;

            unsigned short cid = 0;

            if (!begin_sync(cid))
                return -16;

            sync_request*          pending  = find_sync(cid);
            astia::u64             physical = 0;
            astia::proc::user_pin* token    = nullptr;

            // The block cache hands this path kernel buffers as well as
            // user ranges; the range check keeps the two apart.
            if (!astia::proc::pin_user_write(buffer, length, &physical, &token, true)) {
                end_sync(cid);

                return -14;
            }

            const bool direct = nvme_protocol::fits_one_page(physical, length);
            if (!direct) {
                astia::proc::unpin(token);

                token = nullptr;

                if (!pending->bounce.allocate(nvme_protocol::page_count(length))) {
                    end_sync(cid);

                    return -12;
                }

                physical = pending->bounce.physical();
            }

            command request{};

            request.dword[0] = io_read | (static_cast<unsigned>(cid) << 16);
            request.dword[1] = value.id;

            if (!set_prp(request, physical, length)) {
                end_sync(cid);

                if (token != nullptr)
                    astia::proc::unpin(token);

                return -22;
            }

            request.dword[10] = static_cast<unsigned>(offset / value.block_size);
            request.dword[11] = static_cast<unsigned>((offset / value.block_size) >> 32);
            request.dword[12] = length / value.block_size - 1;

            submit_io(request);

            const unsigned status = poll_io(cid);
            long           result = status == 0 ? static_cast<long>(length) : -5;

            if (!direct && result > 0) {
                sync_request* done = find_sync(cid);

                if (done == nullptr ||
                    !astia::proc::copy_out(buffer, length, done->bounce.data(), true))
                    result = -14;
            }

            const bool dma_safe = finish_sync(cid);

            if (token != nullptr && dma_safe)
                astia::proc::unpin(token);

            return result;
        }

        long write(namespace_device& value, const void* buffer, unsigned length,
                   unsigned long long offset) {
            if (!valid_transfer(value, const_cast<void*>(buffer), length, offset))
                return -22;

            unsigned short cid = 0;

            if (!begin_sync(cid))
                return -16;

            sync_request*          pending  = find_sync(cid);
            astia::u64             physical = 0;
            astia::proc::user_pin* token    = nullptr;

            if (!astia::proc::pin_user_read(buffer, length, &physical, &token, true)) {
                end_sync(cid);

                return -14;
            }

            const bool direct = nvme_protocol::fits_one_page(physical, length);
            if (!direct) {
                astia::proc::unpin(token);

                token = nullptr;

                if (!pending->bounce.allocate(nvme_protocol::page_count(length))) {
                    end_sync(cid);

                    return -12;
                }

                auto* source = static_cast<const unsigned char*>(buffer);
                auto* target = static_cast<unsigned char*>(pending->bounce.data());

                for (unsigned i = 0; i < length; ++i) {
                    target[i] = source[i];
                }

                physical = pending->bounce.physical();
            }

            command request{};

            request.dword[0] = io_write | (static_cast<unsigned>(cid) << 16);
            request.dword[1] = value.id;

            if (!set_prp(request, physical, length)) {
                end_sync(cid);

                if (token != nullptr)
                    astia::proc::unpin(token);

                return -22;
            }

            request.dword[10] = static_cast<unsigned>(offset / value.block_size);
            request.dword[11] = static_cast<unsigned>((offset / value.block_size) >> 32);
            request.dword[12] = (1u << 30) | (length / value.block_size - 1);

            submit_io(request);

            const unsigned status   = poll_io(cid);
            const bool     dma_safe = finish_sync(cid);

            if (token != nullptr && dma_safe)
                astia::proc::unpin(token);

            return status == 0 ? static_cast<long>(length) : -5;
        }

        void quiesce() {
            if (quiescing)
                return;

            quiescing    = true;
            quiesce_safe = true;

            if (registers != nullptr) {
                if ((read32(0x14) & 1) != 0)
                    write32(0x14, 0);

                quiesce_safe = wait_ready(false);
            }

            if (msix_route.active())
                quiesce_safe =
                    astia::hw::pci_msix_release(&msix_route) == 0 && quiesce_safe;

            const bool detached = detach_irq();

            while (astia::atomic_ref<bool>(servicing_cq)
                       .load(astia::memory_order::acquire)) {
                astia::arch::cpu::relax();
            }

            // A dispatch in flight during the first detach keeps the
            // listener; wait it out briefly before deferring to release(),
            // which retries and reports EBUSY-style pending teardown.
            if (!detached) {
                constexpr unsigned detach_spins = 100000;

                for (unsigned spin = 0; spin < detach_spins; ++spin) {
                    if (detach_irq())
                        break;

                    astia::arch::cpu::relax();
                }
            }

            msix_active = false;

            fail_async_requests(-19);

            if (quiesce_safe) {
                acknowledge_async_hardware();
            }
            else {
                failed = true;

                quarantine_inflight();
            }
        }

        void release_stopped_requests() {
            for (async_request& pending : async_requests) {
                if (!pending.used || pending.request != nullptr)
                    continue;

                pending.bounce.release();

                pending = {};
            }

            for (sync_request& pending : sync_requests) {
                if (!pending.used || (!pending.quarantined && !pending.completed))
                    continue;

                pending.bounce.release();

                pending = {};
            }
        }

        bool disable_dma() {
            if (!dma_enabled)
                return true;

            if (pci == nullptr || !astia::hw::pci_disable_bus_master(pci))
                return false;

            dma_enabled = false;

            return true;
        }

        void fail_start() {
            quiesce();
            release();
        }

        void release() {
            // Never tear down state a still-attached callback can reach.
            if (!detach_irq()) {
                release_pending = true;

                return;
            }

            const bool bar_released = bar.release();

            registers = nullptr;

            if (!disable_dma()) {
                release_pending = true;

                return;
            }

            if (!quiesce_safe) {
                release_pending = true;

                return;
            }

            release_stopped_requests();

            for (const async_request& pending : async_requests) {
                if (pending.used) {
                    release_pending = true;

                    return;
                }
            }

            for (const sync_request& pending : sync_requests) {
                if (pending.used) {
                    release_pending = true;

                    return;
                }
            }

            release_pending = !bar_released;

            admin_sq.release();
            admin_cq.release();
            io_sq.release();
            io_cq.release();
            identify_page.release();

            started         = false;
            namespace_count = 0;
        }

        void stop() {
            quiesce();
            release();
        }
    };

#ifndef ASTIA_TEARDOWN_TEST
    controller device;

    bool known(const char* value, const char* expected, unsigned length) {
        for (unsigned i = 0; i < length; ++i) {
            if (value[i] != expected[i])
                return false;
        }

        return true;
    }

    class namespace_block final : public astia::dev::blk::blkdev {
        public:
        namespace_block(namespace_device& value)
            : blkdev("nvme", value.size * value.block_size, value.block_size),
              _value(value) {}

        long ioctl(astia::u64 request, void* argp, astia::usz size) override {
            (void) argp;
            (void) size;

            if (request == astia::dev::blk::ioctl_blk_scan)
                return notify_partscan() ? 0 : -EIO;

            return -ENOTTY;
        }

        protected:
        long read_blocks(void* buffer, astia::u32 length, astia::u64 offset) override {
            return _value.owner->read(_value, buffer, length, offset);
        }

        long write_blocks(const void* buffer, astia::u32 length,
                          astia::u64 offset) override {
            return _value.owner->write(_value, buffer, length, offset);
        }

        long submit(astia::io::request& request) override {
            if (request.device().owner == this) {
                _value.owner->poll_async(request);

                long result = 0;

                if (!_value.owner->complete_async(request, result))
                    return 0;

                request.device().owner = nullptr;

                return result;
            }
            if (request.device().owner != nullptr)
                return -16;
            const long cached = serve_cached(request);
            if (cached != 0)
                return cached;
            const long valid = validate_request(request);
            if (valid != 0)
                return valid;
            request.device().owner = this;
            const int result       = _value.owner->submit_async(_value, request);
            if (result < 0) {
                request.device().owner = nullptr;

                return result;
            }
            return 0;
        }

        private:
        namespace_device& _value;
    };

    class nvme_group final : public astia::dev::device {
        public:
        nvme_group() : device("nvme", astia::dev::dv_sync) {}

        bool add(const astia::mm::shptr<namespace_block>& value) {
            if (!value || _count == max_namespaces)
                return false;

            _blocks[_count++] = value;

            return true;
        }

        long read(void*, astia::u32, astia::u64) override {
            return -19;
        }

        long write(const void*, astia::u32, astia::u64) override {
            return -30;
        }

        private:
        astia::mm::shptr<namespace_block> _blocks[max_namespaces]{};
        astia::u32                        _count = 0;
    };

    class nvme_driver final : public astia::hw::driver {
        public:
        const char* name() const override {
            return "nvme";
        }

        bool match_pci(const astia::hw::pci_device& value) const {
            return value.class_code == 1 && value.subclass == 8 &&
                   value.programming_interface == 2 && value.bar_count != 0 &&
                   value.bars[0].present && !value.bars[0].io;
        }

        bool probe_pci(astia::hw::pci_device& value) {
            if (device.started)
                return false;

            device.pci = &value;

            if (device.path_base[0] == '\0' &&
                !astia::core::name::name_number_increment(
                    device.path_base, sizeof device.path_base, "/dev/nvme%"))
                return false;

            if (!device.start()) {
                device.stop();

                return false;
            }

            return true;
        }

        bool match(const astia::hw::device_info& info) const override {
            const auto* pci = astia::hw::pci_device_info::get(info);
            return pci != nullptr && match_pci(pci->device());
        }

        astia::core::task<astia::i64> probe(const astia::hw::device_info& info) override {
            astia::u64 token = astia::atomic_ref<astia::u64>(_teardown_token)
                                   .load(astia::memory_order::acquire);
            const astia::u64 state = teardown_state(token);
            if (state == teardown_complete &&
                !astia::atomic_ref<astia::u64>(_teardown_token)
                     .compare_exchange_strong(
                         token, teardown_word(teardown_generation(token), 0),
                         astia::memory_order::acq_rel, astia::memory_order::acquire))
                co_return -ENODEV;
            if (state != 0 && state != teardown_complete)
                co_return -ENODEV;
            const auto* pci = astia::hw::pci_device_info::get(info);
            if (pci == nullptr)
                co_return -ENODEV;
            auto* stable = astia::di::current().resolve<astia::hw::pci_registry>()->find(
                pci->device().bdf);
            if (stable == nullptr || !probe_pci(*stable))
                co_return -ENODEV;
            auto group = astia::mm::share<nvme_group>();
            if (!group) {
                device.stop();

                co_return -ENODEV;
            }
            for (astia::u32 i = 0; i < device.namespace_count; ++i) {
                auto block = astia::mm::share<namespace_block>(device.namespaces[i]);

                if (!block || !group->add(block)) {
                    rollback_probe();

                    co_return -ENODEV;
                }

                _blocks[i] = block;

                astia::mm::shptr<astia::dev::device> block_owner = block;
                auto file = astia::dev::make_device_file(block_owner, owner());
                if (!file) {
                    rollback_probe();

                    co_return -ENODEV;
                }

                astia::fs::device_node_descriptor node{};

                node.name        = device.namespaces[i].path + 5;
                node.node        = file;
                node.type        = astia::fs::file_type::block;
                node.permissions = astia::fs::default_block_device_permissions;

                if (astia::fs::register_device_node(node, _handles[i]) < 0) {
                    rollback_probe();

                    co_return -ENODEV;
                }

                if (!block->notify_published(device.namespaces[i].path + 5, owner())) {
                    rollback_probe();

                    co_return -ENODEV;
                }

                _files[i] = file;

                ++_file_count;
            }
            _product = group;
            co_return 0;
        }

        astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
            co_return 0;
        }

        astia::core::task<void> stop(const astia::hw::device_info&) override {
            co_return astia::error_t::enone;
        }

        astia::hw::product_handle publish(const astia::hw::device_info&) override {
            return _product;
        }

        astia::core::task<void> remove(const astia::hw::device_info&) override {
            astia::u64 expected = astia::atomic_ref<astia::u64>(_teardown_token)
                                      .load(astia::memory_order::acquire);
            const astia::u64 generation =
                teardown_generation(expected) == teardown_generation_mask
                    ? 1
                    : teardown_generation(expected) + 1;
            const astia::u64 state = teardown_state(expected);
            if (state != 0 && state != teardown_complete)
                co_return astia::error_t::enone;
            if (!astia::atomic_ref<astia::u64>(_teardown_token)
                     .compare_exchange_strong(
                         expected, teardown_word(generation, teardown_claiming),
                         astia::memory_order::acq_rel, astia::memory_order::acquire))
                co_return astia::error_t::enone;
            unregister_nodes();
            for (astia::u32 i = 0; i < _file_count; ++i)
                if (_files[i])
                    (void) _files[i]->arm_quiescence_handler(quiescence_callback, this,
                                                             generation);
            astia::atomic_ref<astia::u64>(_teardown_token)
                .store(teardown_word(generation, teardown_waiting),
                       astia::memory_order::release);
            finish_remove(generation);
            co_return astia::error_t::enone;
        }

        astia::core::task<bool> selftest() override {
            char first[512]{};
            char second[512]{};
            if (!device.started || device.namespace_count < 2)
                co_return false;
            if (device.read(device.namespaces[0], first, sizeof first, 0) !=
                    sizeof first ||
                device.read(device.namespaces[1], second, sizeof second, 0) !=
                    sizeof second)
                co_return false;
            nvme_selftest::info("%s", device.msix_active   ? "async completion"
                                      : device.irq_claimed ? "async irq completion"
                                                           : "async polling fallback");
            char write_sector[512]{};
            for (unsigned i = 0; i < sizeof write_sector; ++i)
                write_sector[i] = static_cast<char>("NVME_WRITE_FUA_OK"[i % 17] ^ i);
            if (device.write(device.namespaces[0], write_sector, sizeof write_sector,
                             sizeof first) != sizeof write_sector)
                co_return false;
            if (!device.flush(device.namespaces[0]))
                co_return false;
            char reopened[512]{};
            if (device.read(device.namespaces[0], reopened, sizeof reopened,
                            sizeof first) != sizeof reopened)
                co_return false;
            for (unsigned i = 0; i < sizeof reopened; ++i)
                if (reopened[i] != write_sector[i])
                    co_return false;
            nvme_selftest::info("write flush reopen ok");
            if (!device.recover_controller())
                co_return false;
            char reset_first[512]{};
            char reset_second[512]{};
            if (device.read(device.namespaces[0], reset_first, sizeof reset_first,
                            sizeof first) != sizeof reset_first ||
                device.read(device.namespaces[1], reset_second, sizeof reset_second, 0) !=
                    sizeof reset_second)
                co_return false;
            for (unsigned i = 0; i < sizeof reset_first; ++i)
                if (reset_first[i] != write_sector[i])
                    co_return false;
            if (!known(reset_second, "ASTIA_NVME_NAMESPACE_002", 24))
                co_return false;
            nvme_selftest::info("reset recovery persistence ok");
            char invalid[513]{};
            char missing_path[32]{};
            if (!device.format_path(missing_path, sizeof missing_path, 250))
                co_return false;
            auto missing_read = co_await astia::module::read_registered(
                missing_path, invalid, sizeof first, 0);
            if (device.read(device.namespaces[0], invalid, sizeof invalid, 0) >= 0 ||
                device.write(device.namespaces[0], invalid, sizeof invalid, 0) >= 0 ||
                (missing_read && missing_read.value >= 0))
                co_return false;
            nvme_selftest::info("reset recovery error path");
            if (!known(first, "ASTIA_NVME_FIXTURE_SECTOR_000", 29) ||
                !known(second, "ASTIA_NVME_NAMESPACE_002", 24))
                co_return false;
            if ((device.msix_active || device.irq_claimed) && device.interrupts_seen == 0)
                co_return false;
            nvme_selftest::info("namespace 1 ok");
            nvme_selftest::info("namespace 2 ok");
            nvme_selftest::info("%s", device.msix_active   ? "msix interrupt path"
                                      : device.irq_claimed ? "irq interrupt path"
                                                           : "polling fallback");
            nvme_selftest::info("known sector ok");
            co_return true;
        }

        private:
        static constexpr astia::u64 teardown_claiming        = 1;
        static constexpr astia::u64 teardown_waiting         = 2;
        static constexpr astia::u64 teardown_complete        = 4;
        static constexpr astia::u64 teardown_retry           = 8;
        static constexpr astia::u64 teardown_generation_mask = UINT64_MAX >> 4;

        static astia::u64 teardown_word(astia::u64 generation, astia::u64 state,
                                        bool retry = false) {
            return (generation << 4) | state | (retry ? teardown_retry : 0);
        }

        static astia::u64 teardown_generation(astia::u64 token) {
            return token >> 4;
        }

        static astia::u64 teardown_state(astia::u64 token) {
            return token & 7;
        }

        static void quiescence_callback(void* context, astia::u64 generation) {
            static_cast<nvme_driver*>(context)->finish_remove(generation);
        }

        bool all_files_quiescent() const {
            for (astia::u32 i = 0; i < _file_count; ++i) {
                if (_files[i] && !_files[i]->quiescent())
                    return false;
            }

            return true;
        }

        void finish_remove(astia::u64 generation) {
            astia::u64 expected = astia::atomic_ref<astia::u64>(_teardown_token)
                                      .load(astia::memory_order::acquire);

            while (true) {
                if (teardown_generation(expected) != generation)
                    return;

                if (teardown_state(expected) == 3) {
                    if ((expected & teardown_retry) != 0)
                        return;

                    const astia::u64 desired = expected | teardown_retry;

                    if (astia::atomic_ref<astia::u64>(_teardown_token)
                            .compare_exchange_strong(expected, desired,
                                                     astia::memory_order::acq_rel,
                                                     astia::memory_order::acquire))
                        return;

                    continue;
                }

                if (teardown_state(expected) != teardown_waiting)
                    return;

                if (astia::atomic_ref<astia::u64>(_teardown_token)
                        .compare_exchange_strong(expected, teardown_word(generation, 3),
                                                 astia::memory_order::acq_rel,
                                                 astia::memory_order::acquire))
                    break;
            }

            if (!all_files_quiescent()) {
                astia::u64 observed = astia::atomic_ref<astia::u64>(_teardown_token)
                                          .load(astia::memory_order::acquire);

                while (true) {
                    if (teardown_generation(observed) != generation ||
                        teardown_state(observed) != 3)
                        return;

                    const bool retry = (observed & teardown_retry) != 0;

                    if (astia::atomic_ref<astia::u64>(_teardown_token)
                            .compare_exchange_strong(
                                observed,
                                teardown_word(generation, teardown_waiting, retry),
                                astia::memory_order::acq_rel,
                                astia::memory_order::acquire)) {
                        if (retry)
                            finish_remove(generation);

                        break;
                    }
                }

                return;
            }

            device.stop();

            for (astia::u32 i = 0; i < _file_count; ++i) {
                _files[i] = {};
            }

            _file_count = 0;
            _product    = {};

            astia::atomic_ref<astia::u64>(_teardown_token)
                .store(teardown_word(generation, teardown_complete),
                       astia::memory_order::release);
        }

        void unregister_nodes() {
            for (astia::u32 i = 0; i < _file_count; ++i) {
                if (_blocks[i])
                    _blocks[i]->notify_withdrawn(device.namespaces[i].path + 5);

                if (_files[i]) {
                    _files[i]->detach();
                    (void) astia::fs::unregister_device_node(_handles[i]);

                    _handles[i] = {};
                }

                _blocks[i] = {};
            }
        }

        void rollback_probe() {
            unregister_nodes();
            device.stop();
        }

        astia::mm::shptr<astia::dev::device>      _product;
        astia::mm::shptr<namespace_block>         _blocks[max_namespaces]{};
        astia::mm::shptr<astia::dev::device_file> _files[max_namespaces]{};
        astia::fs::device_node_handle             _handles[max_namespaces]{};
        astia::u32                                _file_count     = 0;
        astia::u64                                _teardown_token = 0;
    };

    nvme_driver driver;
}

astia::core::task<void> module_main() {
    astia::hw::driver_handle handle{};

    co_return astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
        driver, handle, astia::hw::kernel_owner,
        astia::hw::driver_resource_mmio | astia::hw::driver_resource_dma |
            astia::hw::driver_resource_msix | astia::hw::driver_resource_device_file |
            astia::hw::driver_resource_async) == 0
        ? astia::error_t::enone
        : astia::error_t::eio;
}
#endif
