#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/endian.hpp>
#include <astia/core/name.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/dev/driver.hpp>
#include <astia/dev/pci_irq.hpp>
#include <astia/di/context.hpp>
#include <astia/fs.hpp>
#include <astia/fs/filesystem.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/regs.hpp>
#include <astia/io.hpp>
#include <astia/log.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/share.hpp>
#include <astia/module.hpp>

#include "../../src/sys/aio.hpp"
#include "virtio_blk_protocol.hpp"

namespace {
    using astia::operator""_ms;
    using astia::operator""_s;
    using vblk_logs     = astia::log::context<"vblk">;
    using vblk_selftest = vblk_logs::child<"selftest">;
} // namespace

namespace {
    void copy_bytes(void* destination, const void* source, unsigned length) {
        auto*       to   = static_cast<unsigned char*>(destination);
        const auto* from = static_cast<const unsigned char*>(source);

        for (unsigned i = 0; i < length; ++i) {
            to[i] = from[i];
        }
    }

    constexpr unsigned queue_limit        = 8;
    constexpr unsigned timeout_spins      = 4000000;
    constexpr unsigned sync_timeout_spins = 200000000;
    constexpr unsigned pci_vendor_virtio  = 0x1af4;
    constexpr unsigned pci_device_blk     = 0x1042;
    constexpr unsigned virtio_capability  = 0x09;
    constexpr unsigned cap_common         = 1;
    constexpr unsigned cap_notify         = 2;
    constexpr unsigned cap_isr            = 3;
    constexpr unsigned cap_device         = 4;
    constexpr unsigned feature_version_1  = 32;
    constexpr unsigned feature_ring_reset = 40;
    constexpr unsigned feature_blk_ro     = 5;
    constexpr unsigned feature_blk_flush  = 9;
    constexpr unsigned _requestin         = 0;
    constexpr unsigned _requestout        = 1;
    constexpr unsigned _requestflush      = 4;
    constexpr unsigned status_ok          = 0;
    constexpr unsigned status_unsupp      = 2;
    constexpr unsigned status_needs_reset = 0x40;
    constexpr unsigned status_acknowledge = 1;
    constexpr unsigned status_driver      = 2;
    constexpr unsigned status_features_ok = 8;
    constexpr unsigned status_driver_ok   = 4;
    constexpr unsigned descriptor_next    = 1;
    constexpr unsigned descriptor_write   = 2;

    using dma = astia::mm::dma_buffer;

    struct capability_region {
        bool          present = false;
        unsigned char bar     = 0;
        uint64_t      offset  = 0;
        uint64_t      length  = 0;
    };

    struct descriptor {
        astia::core::le<uint64_t> address;
        astia::core::le<uint32_t> length;
        astia::core::le<uint16_t> flags;
        astia::core::le<uint16_t> next;

        descriptor(uint64_t _addressvalue, uint32_t length_value, uint16_t flags_value,
                   uint16_t _nextvalue)
            : address(_addressvalue), length(length_value), flags(flags_value),
              next(_nextvalue) {}
    };

    struct available_ring {
        astia::core::le<uint16_t> flags;
        astia::core::le<uint16_t> index;
        astia::core::le<uint16_t> ring[queue_limit];
    };

    struct used_element {
        astia::core::le<uint32_t> id;
        astia::core::le<uint32_t> length;
    };

    struct used_ring {
        astia::core::le<uint16_t> flags;
        astia::core::le<uint16_t> index;
        used_element              ring[queue_limit];
    };

    class mmio {
        public:
        constexpr mmio() = default;

        explicit mmio(volatile void* base) : _regs(base) {}

        template <typename T>
        T read(unsigned offset) const {
            if constexpr (sizeof(T) == 1)
                return _regs.at<unsigned char>(offset);
            else if constexpr (sizeof(T) == 2)
                return astia::core::le<T>(_regs.at<uint16_t>(offset)).get();
            else if constexpr (sizeof(T) == 4)
                return astia::core::le<T>(_regs.at<uint32_t>(offset)).get();
            else
                return static_cast<T>(read<uint32_t>(offset)) |
                       (static_cast<T>(read<uint32_t>(offset + 4)) << 32);
        }

        template <typename T>
        void write(unsigned offset, T value) const {
            if constexpr (sizeof(T) == 1) {
                _regs.at<unsigned char>(offset) = value;
            }
            else if constexpr (sizeof(T) == 2) {
                _regs.at<uint16_t>(offset) = astia::core::le<T>(value).get();
            }
            else if constexpr (sizeof(T) == 4) {
                _regs.at<uint32_t>(offset) = astia::core::le<T>(value).get();
            }
            else {
                write<uint32_t>(offset, static_cast<uint32_t>(value));
                write<uint32_t>(offset + 4, static_cast<uint32_t>(value >> 32));
            }
        }

        bool mapped() const {
            return _regs.base() != nullptr;
        }

        private:
        astia::hw::regs _regs;
    };

    struct queue {
        dma      memory;
        unsigned size              = 0;
        unsigned descriptor_offset = 0;
        unsigned available_offset  = 0;
        unsigned used_offset       = 0;
        uint16_t available_index   = 0;
        uint16_t used_index        = 0;
        uint16_t notify_offset     = 0;
        bool     enabled           = false;
        bool     descriptor_in_use[queue_limit]{};

        descriptor* descriptors() const {
            return reinterpret_cast<descriptor*>(
                static_cast<unsigned char*>(memory.data()) + descriptor_offset);
        }

        bool allocate_descriptors(unsigned count, unsigned& head) {
            if (count == 0 || count > size)
                return false;

            for (unsigned start = 0; start + count <= size; ++start) {
                bool available = true;

                for (unsigned index = 0; index < count; ++index) {
                    if (descriptor_in_use[start + index]) {
                        available = false;

                        break;
                    }
                }

                if (!available)
                    continue;

                for (unsigned index = 0; index < count; ++index) {
                    descriptor_in_use[start + index] = true;
                }

                head = start;

                return true;
            }

            return false;
        }

        void release_descriptors(unsigned head, unsigned count) {
            for (unsigned index = 0; index < count && head + index < size; ++index) {
                descriptor_in_use[head + index] = false;
            }
        }

        bool descriptors_available() const {
            for (unsigned index = 0; index < size; ++index) {
                if (descriptor_in_use[index])
                    return false;
            }

            return true;
        }

        available_ring* available() const {
            return reinterpret_cast<available_ring*>(
                static_cast<unsigned char*>(memory.data()) + available_offset);
        }

        volatile used_ring* used() const {
            return static_cast<volatile used_ring*>(static_cast<void*>(
                static_cast<unsigned char*>(memory.data()) + used_offset));
        }

        void clear() {
            auto* bytes = static_cast<unsigned char*>(memory.data());

            for (unsigned i = 0; i < astia::mm::page_size; ++i) {
                bytes[i] = 0;
            }

            available_index = 0;
            used_index      = 0;

            for (unsigned index = 0; index < queue_limit; ++index) {
                descriptor_in_use[index] = false;
            }
        }
    };

    void memory_barrier() {
        astia::arch::cpu::full_fence();
    }

    long device_status_error(unsigned status) {
        return status == status_unsupp ? -95 : -5;
    }

    constexpr unsigned chain_descriptors(unsigned data_length) {
        return data_length == 0 ? 2u : 3u;
    }

    // A request's DMA buffer and descriptor chain may be recycled only once the
    // device can no longer touch them: either it published the chain to the used
    // ring (acknowledged) or a queue/device reset was confirmed to have stopped
    // the device.  Any other outcome quarantines the request and fails the
    // controller, because a late device write into freed memory cannot be
    // recovered from.
    constexpr bool can_reclaim_request(bool acknowledged, bool reset_confirmed) {
        return acknowledged || reset_confirmed;
    }

    uint8_t pci_byte(const astia::hw::pci_device* pci, uint16_t offset) {
        const uint32_t value =
            astia::hw::pci_read32(pci, static_cast<uint16_t>(offset & ~3u));

        return static_cast<uint8_t>(value >> ((offset & 3u) * 8u));
    }

    uint32_t pci_dword(const astia::hw::pci_device* pci, uint16_t offset) {
        return astia::hw::pci_read32(pci, static_cast<uint16_t>(offset & ~3u));
    }

    using astia::hw::pci_mmio_region;

    class bar_set {
        public:
        bar_set() = default;

        ~bar_set() {
            (void) release();
        }

        bar_set(const bar_set&)            = delete;
        bar_set& operator=(const bar_set&) = delete;

        bool acquire(astia::hw::pci_device& device, astia::u8 index) {
            if (index >= astia::resource_limits::abi::pci_bar_count)
                return false;

            return _bars[index].acquire(device, index);
        }

        bool release() {
            bool released = true;

            for (auto& bar : _bars) {
                released = bar.release() && released;
            }

            return released;
        }

        bool owned(astia::u8 index) const {
            return index < astia::resource_limits::abi::pci_bar_count &&
                   _bars[index].valid();
        }

        astia::u64 base(astia::u8 index) const {
            return index < astia::resource_limits::abi::pci_bar_count
                       ? _bars[index].base()
                       : 0;
        }

        private:
        pci_mmio_region _bars[astia::resource_limits::abi::pci_bar_count];
    };

    struct controller {
        astia::hw::pci_device* pci = nullptr;
        mmio                   common{};
        mmio                   notify{};
        mmio                   device_config{};
        mmio                   isr{};
        capability_region      common_cap{};
        capability_region      notify_cap{};
        capability_region      device_cap{};
        capability_region      isr_cap{};
        uint32_t               device_features_low  = 0;
        uint32_t               device_features_high = 0;
        uint64_t               capacity             = 0;
        uint32_t               block_size           = 512;
        uint32_t               notify_multiplier    = 0;
        bool                   ring_reset           = false;
        bool                   flush_supported      = false;
        bool                   write_supported      = false;
        bool                   started              = false;
        bool                   failed               = false;
        bool                   quiescing            = false;
        bool                   quiesce_safe         = true;
        bool                   release_pending      = false;
        bool                   dma_enabled          = false;
        bar_set                bars{};
        queue                  _requestqueue{};
        astia::core::spinlock  _io_lock{};

        bool region_valid(const capability_region& region, unsigned required) const {
            if (!region.present || region.bar >= 6 ||
                region.offset > ~uint64_t{0} - required ||
                region.offset + required > astia::hw::pci_bar_size(pci, region.bar))
                return false;

            return true;
        }

        bool map_region(const capability_region& region, mmio& result) {
            if (!region.present || region.bar >= 6 ||
                region.offset > ~uint64_t{0} - region.length ||
                region.offset + region.length > astia::hw::pci_bar_size(pci, region.bar))
                return false;

            uint64_t mapped = bars.base(region.bar);
            if (mapped == 0) {
                if (!bars.acquire(*pci, region.bar))
                    return false;

                mapped = bars.base(region.bar);
            }

            if (mapped == 0)
                return false;

            result = mmio{reinterpret_cast<void*>(mapped + region.offset)};

            return true;
        }

        bool find_capabilities() {
            common_cap = {};
            notify_cap = {};
            device_cap = {};
            isr_cap    = {};

            const uint8_t pointer = pci_byte(pci, 0x34);

            if (pointer == 0 || pointer == 0xff)
                return false;

            bool visited[256]{};

            uint8_t current = pointer;

            for (unsigned step = 0; step < 48 && current != 0; ++step) {
                if (current < 0x40 || current > 0xfc || (current & 3u) != 0 ||
                    visited[current])
                    return false;

                visited[current] = true;

                const uint8_t id     = pci_byte(pci, current);
                const uint8_t next   = pci_byte(pci, static_cast<uint16_t>(current + 1));
                const uint8_t length = pci_byte(pci, static_cast<uint16_t>(current + 2));

                if (id == virtio_capability && length >= 16) {
                    const uint8_t type =
                        pci_byte(pci, static_cast<uint16_t>(current + 3));
                    const uint8_t bar = pci_byte(pci, static_cast<uint16_t>(current + 4));
                    const uint64_t offset =
                        pci_dword(pci, static_cast<uint16_t>(current + 8));
                    const uint64_t region_length =
                        pci_dword(pci, static_cast<uint16_t>(current + 12));
                    capability_region* destination = type == cap_common   ? &common_cap
                                                     : type == cap_notify ? &notify_cap
                                                     : type == cap_isr    ? &isr_cap
                                                     : type == cap_device ? &device_cap
                                                                          : nullptr;

                    if (destination != nullptr && !destination->present) {
                        destination->present = true;
                        destination->bar     = bar;
                        destination->offset  = offset;
                        destination->length  = region_length;

                        if (type == cap_notify) {
                            if (length < 20)
                                return false;

                            notify_multiplier =
                                pci_dword(pci, static_cast<uint16_t>(current + 16));
                        }
                    }
                }

                current = next;
            }

            return common_cap.present && notify_cap.present && device_cap.present;
        }

        bool wait_status(uint8_t expected) const {
            for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                if (common.read<uint8_t>(0x14) == expected)
                    return true;

                astia::arch::cpu::relax();
            }

            return false;
        }

        void set_status(uint8_t value) {
            common.write<uint8_t>(0x14, value);
        }

        bool reset_device() {
            set_status(0);

            return wait_status(0);
        }

        bool negotiate_features() {
            common.write<uint32_t>(0x00, 0);

            device_features_low = common.read<uint32_t>(0x04);

            common.write<uint32_t>(0x00, 1);

            device_features_high = common.read<uint32_t>(0x04);

            if ((device_features_high & (1u << (feature_version_1 - 32))) == 0)
                return false;

            const uint32_t accepted_low =
                device_features_low &
                ((1u << feature_blk_ro) | (1u << feature_blk_flush));
            const uint32_t accepted_high =
                device_features_high & (1u << (feature_version_1 - 32));

            ring_reset =
                (device_features_high & (1u << (feature_ring_reset - 32))) != 0 &&
                common_cap.length >= 0x3a;
            flush_supported = (device_features_low & (1u << feature_blk_flush)) != 0;
            write_supported = (device_features_low & (1u << feature_blk_ro)) == 0;

            common.write<uint32_t>(0x08, 0);
            common.write<uint32_t>(0x0c, accepted_low);
            common.write<uint32_t>(0x08, 1);
            common.write<uint32_t>(0x0c, accepted_high);
            set_status(status_acknowledge | status_driver | status_features_ok);

            const uint8_t status = common.read<uint8_t>(0x14);

            return (status & status_features_ok) != 0;
        }

        bool read_configuration() {
            if (!region_valid(device_cap, 8))
                return false;

            for (unsigned attempt = 0; attempt < 16; ++attempt) {
                const uint8_t  before  = common.read<uint8_t>(0x15);
                const uint64_t sectors = device_config.read<uint64_t>(0);
                const uint8_t  after   = common.read<uint8_t>(0x15);

                if (before != after)
                    continue;

                if (sectors == 0 || sectors > (~uint64_t{0} / 512))
                    return false;

                capacity = sectors;

                return true;
            }

            return false;
        }

        bool program_queue() {
            common.write<uint16_t>(0x16, 0);

            _requestqueue.clear();
            common.write<uint16_t>(0x18, static_cast<uint16_t>(_requestqueue.size));
            common.write<uint16_t>(0x1a, 0xffff);
            common.write<uint64_t>(0x20, _requestqueue.memory.physical() +
                                             _requestqueue.descriptor_offset);
            common.write<uint64_t>(0x28, _requestqueue.memory.physical() +
                                             _requestqueue.available_offset);
            common.write<uint64_t>(0x30, _requestqueue.memory.physical() +
                                             _requestqueue.used_offset);

            _requestqueue.notify_offset = common.read<uint16_t>(0x1e);

            const uint64_t notify_offset =
                static_cast<uint64_t>(_requestqueue.notify_offset) * notify_multiplier;

            if (notify_offset > notify_cap.length ||
                notify_offset + 2 > notify_cap.length)
                return false;

            common.write<uint16_t>(0x1c, 1);

            if (common.read<uint16_t>(0x1c) != 1)
                return false;

            _requestqueue.enabled = true;

            return true;
        }

        bool configure_queue() {
            common.write<uint16_t>(0x16, 0);

            const unsigned maximum = common.read<uint16_t>(0x18);
            if (maximum == 0)
                return false;

            unsigned size = maximum < queue_limit ? maximum : queue_limit;

            while (size != 0 && (size & (size - 1u)) != 0) {
                size &= size - 1u;
            }

            if (size < 4)
                return false;

            _requestqueue.size              = size;
            _requestqueue.descriptor_offset = 0;
            _requestqueue.available_offset  = size * 16;
            _requestqueue.used_offset =
                (_requestqueue.available_offset + 6 + size * 2 + 3) & ~3u;

            if (_requestqueue.used_offset + 6 + size * 8 > astia::mm::page_size)
                return false;

            if (!_requestqueue.memory.allocate(1))
                return false;

            if (!program_queue()) {
                _requestqueue.memory.release();

                return false;
            }

            return true;
        }

        bool disable_queue() {
            if (!_requestqueue.enabled)
                return true;

            bool reset = true;

            if (ring_reset) {
                common.write<uint16_t>(0x38, 1);

                reset = false;

                for (unsigned spin = 0; spin < timeout_spins; ++spin) {
                    if (common.read<uint16_t>(0x38) == 0) {
                        reset = true;

                        break;
                    }

                    astia::arch::cpu::relax();
                }
            }

            _requestqueue.enabled = false;

            return reset;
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
            quiesce();

            const bool bar_released = bars.release();

            common        = {};
            notify        = {};
            device_config = {};

            if (!disable_dma()) {
                release_pending = true;

                return;
            }

            if (!quiesce_safe) {
                release_pending = true;

                return;
            }

            if (pending.active) {
                release_pending = true;

                return;
            }

            release_pending = !bar_released;

            _requestqueue.memory.release();

            started = false;
        }

        void quiesce() {
            if (quiescing)
                return;

            quiescing    = true;
            quiesce_safe = disable_queue();

            if (common.mapped())
                quiesce_safe = reset_device() && quiesce_safe;

            if (!pending.active)
                return;

            if (pending.completed && pending.hardware_done) {
                if (pending.io == nullptr)
                    release_pending_slot();

                return;
            }

            pending.completed = true;
            pending.result    = -19;

            if (!quiesce_safe) {
                quarantine(pending, pending.request);

                if (pending.io != nullptr && pending.io->device().owner != nullptr)
                    pending.io->wake();

                return;
            }

            pending.hardware_done = true;

            if (pending.io != nullptr) {
                if (pending.io->device().owner != nullptr)
                    pending.io->wake();
            }
            else {
                release_pending_slot();
            }
        }

        void stop() {
            quiesce();
            release();
        }

        bool start() {
            quiescing    = false;
            quiesce_safe = true;
            failed       = false;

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

            if (!astia::hw::pci_disable_msix(pci) || !find_capabilities())
                return false;

            if (!map_region(common_cap, common) || !map_region(notify_cap, notify) ||
                !map_region(device_cap, device_config) || common_cap.length < 0x38 ||
                notify_multiplier == ~uint32_t{0})
                return false;

            // The ISR status is optional; when present, reading it clears the
            // device's interrupt (required for level-triggered INTx).
            if (isr_cap.present && !map_region(isr_cap, isr))
                return false;

            if (!reset_device())
                return false;

            set_status(status_acknowledge | status_driver);

            if (!negotiate_features() || !read_configuration())
                return false;

            if (!configure_queue())
                return false;

            set_status(status_acknowledge | status_driver | status_features_ok |
                       status_driver_ok);

            if ((common.read<uint8_t>(0x14) & status_driver_ok) == 0)
                return false;

            started         = true;
            guard.committed = true;

            vblk_logs::info("%s=%llu", "sectors",
                            static_cast<unsigned long long>(capacity));

            return true;
        }

        /// Acknowledge the device's interrupt: reading the ISR status clears
        /// it, which a level-triggered INTx line requires.
        void acknowledge_irq() {
            if (isr.mapped())
                (void) isr.read<uint8_t>(0);
        }

        /// Wake the file that owns the parked request's queue.  A partition
        /// request parks on the partition's device file, not the whole-disk
        /// file the driver registered.
        void wake_pending_request() {
            if (pending.active && pending.io != nullptr)
                pending.io->wake();
        }

        bool reinitialize_after_reset() {
            if (!started || !common.mapped() || !notify.mapped() ||
                !device_config.mapped())
                return false;

            if (!reset_device()) {
                _requestqueue.enabled = false;

                return false;
            }

            _requestqueue.enabled = false;

            set_status(status_acknowledge | status_driver);

            if (!negotiate_features() || !read_configuration() || !program_queue())
                return false;

            set_status(status_acknowledge | status_driver | status_features_ok |
                       status_driver_ok);

            if ((common.read<uint8_t>(0x14) & status_driver_ok) == 0)
                return false;

            started   = true;
            failed    = false;
            quiescing = false;

            return true;
        }

        struct pending_request {
            dma                 request{};
            astia::io::request* io            = nullptr;
            long                result        = 0;
            unsigned            head          = 0;
            unsigned            count         = 0;
            unsigned            length        = 0;
            unsigned            data_offset   = 64;
            unsigned            status_offset = 0;
            uint32_t            used_length   = 0;
            bool                write         = false;
            bool                flush         = false;
            bool                canceled      = false;
            bool                active        = false;
            bool                device_done   = false;
            bool                completed     = false;
            bool                hardware_done = false;
            bool                quarantined   = false;
            bool                direct_dma    = false;
        } pending{}, sync{};

        // A pending slot owns one DMA buffer and one descriptor chain.  It is
        // returned exactly once, and only after the device can no longer touch
        // either: it published the chain to the used ring (device_done) or a
        // queue/device reset was confirmed (hardware_done).  A quarantined
        // request keeps both reserved for good, because a late device write
        // into released memory cannot be recovered from; only the completion
        // path may drop its bookkeeping.  Every reclaimable exit (completion,
        // error, cancel, reset, teardown) releases through here so none can
        // leak a slot or free one twice.
        bool release_pending_slot() {
            if (!pending.active || !pending.hardware_done || pending.quarantined)
                return false;

            pending.request.release();
            _requestqueue.release_descriptors(pending.head, pending.count);

            pending = {};

            return true;
        }

        // Scope guard for callers that will not be resumed by complete_async()
        // (a non-retained cancel).  It returns the slot on every exit, so a
        // future early return in that path cannot strand it.
        class slot_lease {
            public:
            slot_lease(controller& owner, bool armed) : _owner(owner), _armed(armed) {}

            slot_lease(const slot_lease&)            = delete;
            slot_lease& operator=(const slot_lease&) = delete;

            ~slot_lease() {
                if (_armed && _owner.release_pending_slot() && _owner.release_pending)
                    _owner.release();
            }

            private:
            controller& _owner;
            bool        _armed;
        };

        bool unexpected_completion = false;

        bool confirm_device_stopped() {
            const bool reset_confirmed = reinitialize_after_reset();
            if (!reset_confirmed)
                failed = true;

            return reset_confirmed;
        }

        void quarantine(pending_request& state, dma& request) {
            if (state.quarantined)
                return;

            request.abandon();

            state.hardware_done = false;
            state.quarantined   = true;
        }

        bool valid_transfer(unsigned length, uint64_t offset, bool write) const {
            if (!started || failed || length > astia_virtio_blk::max_transfer ||
                !astia_virtio_blk::valid_range(capacity, length, offset))
                return false;

            return !write || write_supported;
        }

        bool enqueue(dma& request, unsigned head, unsigned data_offset,
                     unsigned data_length, bool write, unsigned status_offset,
                     unsigned type, uint64_t offset,
                     uint64_t data_physical = UINT64_MAX) {
            auto* bytes  = static_cast<unsigned char*>(request.data());
            auto* header = reinterpret_cast<uint32_t*>(bytes);

            header[0] = type;
            header[1] = 0;
            reinterpret_cast<uint64_t*>(bytes + 8)[0] =
                type == _requestflush ? 0 : offset / 512;
            bytes[status_offset] = 0xff;

            descriptor* descriptors = _requestqueue.descriptors();

            descriptors[head] = descriptor{request.physical(), 16, descriptor_next,
                                           static_cast<uint16_t>(head + 1)};

            if (data_length != 0) {
                const uint64_t physical = data_physical == UINT64_MAX
                                              ? request.physical() + data_offset
                                              : data_physical;

                descriptors[head + 1] =
                    descriptor{physical, data_length,
                               static_cast<uint16_t>(descriptor_next |
                                                     (write ? 0 : descriptor_write)),
                               static_cast<uint16_t>(head + 2)};
                descriptors[head + 2] = descriptor{request.physical() + status_offset, 1,
                                                   descriptor_write, 0};
            }
            else {
                descriptors[head + 1] = descriptor{request.physical() + status_offset, 1,
                                                   descriptor_write, 0};
            }

            available_ring* available = _requestqueue.available();

            available->ring[_requestqueue.available_index % _requestqueue.size] = head;

            memory_barrier();
            ++_requestqueue.available_index;

            available->index = _requestqueue.available_index;

            memory_barrier();

            const uint64_t notify_offset =
                static_cast<uint64_t>(_requestqueue.notify_offset) * notify_multiplier;

            if (notify_offset + 2 > notify_cap.length)
                return false;

            notify.write<uint16_t>(notify_offset, 0);

            return true;
        }

        bool device_lost() const {
            if (!started || !common.mapped())
                return false;

            const uint8_t status = common.read<uint8_t>(0x14);

            return (status & status_driver_ok) == 0 || (status & status_needs_reset) != 0;
        }

        int complete_with_error(long result) {
            pending.result    = result;
            pending.completed = true;

            if (!pending.hardware_done)
                quarantine(pending, pending.request);

            if (pending.io != nullptr && pending.io->device().owner != nullptr)
                pending.io->wake();

            return 0;
        }

        int fail_device() {
            _requestqueue.used_index = _requestqueue.used()->index;

            const bool reset_confirmed = confirm_device_stopped();

            if (can_reclaim_request(pending.device_done, reset_confirmed))
                pending.hardware_done = true;

            return complete_with_error(-5);
        }

        void reap_used() {
            volatile used_ring* used = _requestqueue.used();

            while (used->index != _requestqueue.used_index) {
                const volatile used_element& element =
                    used->ring[_requestqueue.used_index % _requestqueue.size];

                ++_requestqueue.used_index;

                const uint32_t id     = element.id;
                const uint32_t length = element.length;

                bool known = false;

                if (pending.active && id == pending.head) {
                    pending.used_length = length;
                    pending.device_done = true;
                    known               = true;
                }

                if (sync.active && id == sync.head) {
                    sync.used_length = length;
                    sync.device_done = true;
                    known            = true;
                }

                if (!known)
                    unexpected_completion = true;
            }
        }

        long begin_sync(dma& request, const void* buffer, unsigned length,
                        uint64_t offset, bool write) {
            const unsigned status_offset = 64 + length;
            const unsigned count         = chain_descriptors(length);
            unsigned       head          = 0;

            if (!_requestqueue.allocate_descriptors(count, head))
                return -16;

            const unsigned pages = astia_virtio_blk::page_count(status_offset + 1);

            if (!request.allocate(pages)) {
                _requestqueue.release_descriptors(head, count);

                return -12;
            }

            if (write)
                copy_bytes(static_cast<unsigned char*>(request.data()) + 64, buffer,
                           length);

            sync               = {};
            sync.head          = head;
            sync.count         = count;
            sync.length        = length;
            sync.status_offset = status_offset;
            sync.write         = write;
            sync.active        = true;

            if (!enqueue(request, head, 64, length, write, status_offset,
                         write ? _requestout : _requestin, offset)) {
                request.release();
                _requestqueue.release_descriptors(head, count);

                sync = {};

                return -5;
            }

            return 0;
        }

        long begin_flush(dma& request) {
            const unsigned count = chain_descriptors(0);
            unsigned       head  = 0;

            if (!_requestqueue.allocate_descriptors(count, head))
                return -16;

            if (!request.allocate(1)) {
                _requestqueue.release_descriptors(head, count);

                return -12;
            }

            sync               = {};
            sync.head          = head;
            sync.count         = count;
            sync.status_offset = 16;
            sync.flush         = true;
            sync.active        = true;

            if (!enqueue(request, head, 0, 0, false, 16, _requestflush, 0)) {
                request.release();
                _requestqueue.release_descriptors(head, count);

                sync = {};

                return -5;
            }

            return 0;
        }

        long timeout_sync() {
            vblk_logs::warning("sync timeout head=%u write=%u len=%u used_idx=%u",
                               sync.head, sync.write ? 1u : 0u, sync.length,
                               static_cast<unsigned>(_requestqueue.used_index));

            const bool reset_confirmed = confirm_device_stopped();

            sync.hardware_done = can_reclaim_request(false, reset_confirmed);

            return -110;
        }

        long desync_sync() {
            vblk_logs::warning("sync desync head=%u write=%u len=%u used_idx=%u",
                               sync.head, sync.write ? 1u : 0u, sync.length,
                               static_cast<unsigned>(_requestqueue.used_index));

            unexpected_completion = false;

            const bool reset_confirmed = confirm_device_stopped();

            sync.hardware_done = can_reclaim_request(false, reset_confirmed);

            return -5;
        }

        long wait_sync(dma& request, void* buffer) {
            bool observed = false;

            for (unsigned spin = 0; spin < sync_timeout_spins; ++spin) {
                memory_barrier();
                reap_used();

                if (sync.device_done) {
                    observed = true;

                    break;
                }

                if (unexpected_completion)
                    return desync_sync();

                astia::arch::cpu::relax();
            }

            if (!observed)
                return timeout_sync();

            sync.hardware_done = can_reclaim_request(true, false);

            const bool length_ok =
                sync.flush ||
                astia_virtio_blk::completion_length_ok(
                    sync.write ? _requestout : _requestin, sync.length, sync.used_length);
            if (!length_ok)
                return -5;

            const uint8_t status =
                static_cast<unsigned char*>(request.data())[sync.status_offset];
            if (status != status_ok)
                return device_status_error(status);

            if (!sync.write && buffer != nullptr)
                copy_bytes(buffer, static_cast<unsigned char*>(request.data()) + 64,
                           sync.length);

            return static_cast<long>(sync.length);
        }

        void finish_sync(dma& request) {
            if (sync.hardware_done) {
                request.release();
                _requestqueue.release_descriptors(sync.head, sync.count);
            }
            else {
                quarantine(sync, request);
            }

            sync = {};
        }

        long transfer(const void* buffer, unsigned length, uint64_t offset, bool write) {
            if (!valid_transfer(length, offset, write))
                return write ? -30 : -22;

            dma request;

            const long started = begin_sync(request, buffer, length, offset, write);
            if (started < 0)
                return started;

            const long result =
                wait_sync(request, write ? nullptr : const_cast<void*>(buffer));

            finish_sync(request);

            if (result < 0 || !write)
                return result;

            if (!flush_supported)
                return static_cast<long>(length);

            const long flush_result = flush();

            return flush_result < 0 ? flush_result : static_cast<long>(length);
        }

        long flush() {
            if (!started || !flush_supported)
                return -30;

            dma request;

            const long started = begin_flush(request);
            if (started < 0)
                return started;

            const long result = wait_sync(request, nullptr);

            finish_sync(request);

            return result < 0 ? result : 0;
        }

        int submit_async(astia::io::request& io) {
            if (quiescing || pending.active ||
                (io.direction() != astia::io::direction::input &&
                 io.direction() != astia::io::direction::output))
                return -16;

            const bool write = io.direction() == astia::io::direction::output;

            if (write && !write_supported)
                return -30;

            if (!valid_transfer(io.length(), io.offset(), write))
                return -22;

            const unsigned status_offset = 64 + io.length();
            const unsigned count         = chain_descriptors(io.length());
            const unsigned pages = astia_virtio_blk::page_count(status_offset + 1);
            unsigned       head  = 0;

            if (!_requestqueue.allocate_descriptors(count, head))
                return -16;

            pending = {};

            if (!pending.request.allocate(pages)) {
                _requestqueue.release_descriptors(head, count);

                return -12;
            }

            pending.io            = &io;
            pending.head          = head;
            pending.count         = count;
            pending.length        = io.length();
            pending.status_offset = status_offset;
            pending.write         = write;
            pending.active        = true;
            pending.hardware_done = false;

            pending.direct_dma = io.has_physical();

            if (write && !pending.direct_dma) {
                astia::mm::kernel_mapping mapping;
                void*                     source_buffer = nullptr;

                if (!io.map_buffer(mapping, source_buffer)) {
                    pending.request.release();
                    _requestqueue.release_descriptors(head, count);

                    pending = {};

                    return -12;
                }

                copy_bytes(static_cast<unsigned char*>(pending.request.data()) + 64,
                           source_buffer, io.length());
            }

            if (!enqueue(pending.request, head, 64, io.length(), write, status_offset,
                         write ? _requestout : _requestin, io.offset(),
                         pending.direct_dma ? io.physical() : UINT64_MAX)) {
                pending.request.release();
                _requestqueue.release_descriptors(head, count);

                pending = {};

                return -5;
            }

            io.timeout_ns(2_s);
            io.poll_interval_ns(1_ms);

            return 0;
        }

        int poll_async(astia::io::request& io) {
            if (!pending.active || pending.io != &io)
                return -2;

            if (pending.completed) {
                if (!pending.hardware_done && !pending.quarantined) {
                    reap_used();

                    unexpected_completion = false;

                    if (pending.device_done) {
                        pending.device_done   = false;
                        pending.hardware_done = true;

                        if (pending.io != nullptr &&
                            pending.io->device().owner != nullptr)
                            pending.io->wake();
                    }
                }

                if (pending.io == nullptr && pending.hardware_done) {
                    pending.request.release();
                    _requestqueue.release_descriptors(pending.head, pending.count);

                    pending = {};
                }

                return 0;
            }

            if (io.timeout_expired()) {
                const bool reset_confirmed = confirm_device_stopped();

                pending.result    = -110;
                pending.completed = true;

                if (can_reclaim_request(pending.device_done, reset_confirmed))
                    pending.hardware_done = true;
                else
                    quarantine(pending, pending.request);

                if (pending.io->device().owner != nullptr)
                    pending.io->wake();

                return 0;
            }

            reap_used();

            if (device_lost())
                return fail_device();

            if (!pending.device_done) {
                if (!unexpected_completion)
                    return 0;

                unexpected_completion = false;

                return complete_with_error(-5);
            }

            unexpected_completion = false;
            pending.device_done   = false;
            pending.hardware_done = true;

            // A write (or flush) chain only makes the status byte
            // device-writable; its data descriptor is read by the device.
            const unsigned expected_length = pending.write ? 0 : pending.length;

            // OUT chains only make the status byte device-writable and some
            // devices report a zero used length for them; the status byte below
            // is the authoritative completion.  IN chains must have delivered
            // the whole payload.
            if (!pending.write && pending.used_length < expected_length + 1)
                return complete_with_error(-5);

            auto* bytes = static_cast<unsigned char*>(pending.request.data());

            const long status_result =
                bytes[pending.status_offset] == status_ok
                    ? static_cast<long>(pending.length)
                    : device_status_error(bytes[pending.status_offset]);
            if (status_result < 0)
                return complete_with_error(status_result);

            if (!pending.write) {
                if (pending.direct_dma) {
                    pending.result        = static_cast<long>(pending.length);
                    pending.completed     = true;
                    pending.hardware_done = true;

                    if (pending.io->device().owner != nullptr)
                        pending.io->wake();

                    return 0;
                }

                astia::mm::kernel_mapping mapping;
                void*                     destination = nullptr;

                if (!pending.io->map_buffer(mapping, destination))
                    return complete_with_error(-12);

                copy_bytes(destination, bytes + 64, pending.length);

                pending.result        = static_cast<long>(pending.length);
                pending.completed     = true;
                pending.hardware_done = true;

                if (pending.io->device().owner != nullptr)
                    pending.io->wake();

                return 0;
            }

            pending.result        = pending.length;
            pending.completed     = true;
            pending.hardware_done = true;

            if (pending.io->device().owner != nullptr)
                pending.io->wake();

            return 0;
        }

        int cancel_async(astia::io::request& io, bool retain) {
            if (!pending.active || pending.io != &io)
                return -2;

            // A non-retained cancel has no later complete_async() to return
            // the slot, so the lease owns that release on every exit.
            slot_lease lease{*this, !retain};

            pending.canceled  = true;
            pending.completed = true;
            pending.result    = -125;

            if (!retain)
                pending.io = nullptr;

            if (!pending.hardware_done && !quiescing) {
                reap_used();

                const bool reset_confirmed =
                    pending.device_done ? false : confirm_device_stopped();

                if (can_reclaim_request(pending.device_done, reset_confirmed))
                    pending.hardware_done = true;
                else
                    quarantine(pending, pending.request);
            }

            if (retain && (pending.hardware_done || pending.quarantined) &&
                pending.io->device().owner != nullptr)
                pending.io->wake();

            return 0;
        }

        bool complete_async(astia::io::request& io, long& result) {
            if (!pending.active || pending.io != &io || !pending.completed ||
                !(pending.hardware_done || pending.quarantined))
                return false;

            result = pending.result;

            if (pending.quarantined)
                pending = {};
            else
                release_pending_slot();

            if (release_pending)
                release();

            return true;
        }

        long resume_async(astia::io::request& io) {
            if (poll_async(io) < 0) {
                io.device().owner = nullptr;

                return -5;
            }

            long result = 0;

            if (!complete_async(io, result))
                return 0;

            io.device().owner = nullptr;

            return result;
        }

        long read(void* buffer, unsigned length, uint64_t offset) {
            astia::arch::interrupt_spinlock_guard guard(_io_lock);

            return transfer(buffer, length, offset, false);
        }

        long write(const void* buffer, unsigned length, uint64_t offset) {
            astia::arch::interrupt_spinlock_guard guard(_io_lock);

            return transfer(buffer, length, offset, true);
        }
    };

#ifndef ASTIA_TEARDOWN_TEST
    controller device;

    class virtio_block final : public astia::dev::blk::blkdev {
        public:
        explicit virtio_block(controller& owner)
            : blkdev("vblk", owner.capacity * 512, owner.block_size), _owner(owner) {}

        long ioctl(astia::u64 request, void* argp, astia::usz size) override {
            if (request == astia::dev::blk::ioctl_blk_scan) {
                (void) argp;
                (void) size;

                return notify_partscan() ? 0 : -EIO;
            }

            if (request == astia::dev::blk::ioctl_blk_max_transfer) {
                if (argp == nullptr || size != sizeof(astia::u32))
                    return -EINVAL;

                *static_cast<astia::u32*>(argp) = astia_virtio_blk::max_transfer;

                return 0;
            }

            (void) argp;
            (void) size;

            return -ENOTTY;
        }

        long submit(astia::io::request& request) override {
            if (request.device().owner == this)
                return _owner.resume_async(request);

            if (request.device().owner != nullptr)
                return -16;

            const long cached = serve_cached(request);
            if (cached != 0)
                return cached;

            const long valid = validate_request(request);
            if (valid != 0)
                return valid;

            request.device().owner = this;

            const int result = _owner.submit_async(request);
            if (result < 0) {
                request.device().owner = nullptr;

                return result;
            }

            return 0;
        }

        protected:
        long read_blocks(void* buffer, astia::u32 length, astia::u64 offset) override {
            return _owner.read(buffer, length, offset);
        }

        long write_blocks(const void* buffer, astia::u32 length,
                          astia::u64 offset) override {
            return _owner.write(buffer, length, offset);
        }

        private:
        controller& _owner;
    };

    class virtio_driver final : public astia::hw::driver, public astia::dev::irqable {
        public:
        const char* name() const override {
            return "virtio-blk";
        }

        /// Runs in interrupt context (a real vector or the timer-backed
        /// source): acknowledge the device and wake the file's queue, which
        /// drives the parked request from task context.  The file is only
        /// cleared after the listener is detached, so this never touches a
        /// released object.
        void irq() override {
            device.acknowledge_irq();
            device.wake_pending_request();
        }

        bool match_pci(const astia::hw::pci_device& value) const {
            return value.vendor_id == pci_vendor_virtio &&
                   value.device_id == pci_device_blk && value.class_code == 1 &&
                   value.subclass == 0 && value.programming_interface == 0 &&
                   value.bar_count != 0;
        }

        bool probe_pci(astia::hw::pci_device& value) {
            if (device.started)
                return false;

            device.pci = &value;

            // The interrupt source owns the fallback chain (legacy INTx,
            // MSI-X, then a timer-backed source).  This driver does not
            // configure MSI-X, so it asks for the timer-backed source rather
            // than a vector the device would never signal.
            if (astia::dev::irq* source = astia::dev::pci_irq_for(value)) {
                source->prefer_polled(true);
                use(*source);
            }

            return device.start() || (device.release(), false);
        }

        bool match(const astia::hw::device_info& info) const override {
            const auto* pci = astia::hw::pci_device_info::get(info);
            return pci != nullptr && match_pci(pci->device());
        }

        astia::core::task<astia::i64> probe(const astia::hw::device_info& info,
                                            astia::hw::resource_scope& scope) override {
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
            auto block = astia::mm::share<virtio_block>(device);
            if (!block) {
                device.release();

                co_return -ENODEV;
            }
            astia::mm::shptr<astia::dev::device> block_owner = block;
            auto file = astia::dev::make_device_file(block_owner, owner());
            if (!file) {
                device.release();

                co_return -ENODEV;
            }
            if (_path[0] == '\0' && !astia::core::name::name_number_increment(
                                        _path, sizeof _path, "/dev/vblk%")) {
                device.release();

                co_return -ENODEV;
            }

            astia::fs::device_node_descriptor node{};

            node.name        = _path + 5;
            node.node        = file;
            node.type        = astia::fs::file_type::block;
            node.permissions = astia::fs::default_block_device_permissions;

            if (astia::fs::register_device_node(node, _handle) < 0) {
                device.release();

                co_return -ENODEV;
            }
            if (!block->notify_published(_path + 5, owner())) {
                (void) astia::fs::unregister_device_node(_handle);

                _handle = {};

                file->detach();
                device.release();

                co_return -ENODEV;
            }
            _file    = file;
            _product = block;

            const auto tracked = scope.acquire(astia::hw::driver_resource_device_file,
                                               {&virtio_driver::release_file, this});

            if (!tracked) {
                block->notify_withdrawn(_path + 5);
                (void) astia::fs::unregister_device_node(_handle);

                _handle = {};

                _file->detach();

                _file    = {};
                _product = {};

                device.release();

                co_return -ENOSPC;
            }

            _file_resource = tracked.value;

            _irq_claimed = claim();

            if (!_irq_claimed)
                vblk_logs::warning("%s", "no irq source");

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

        astia::core::task<void> remove(const astia::hw::device_info&,
                                       astia::hw::resource_scope& scope) override {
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
            if (_product)
                static_cast<virtio_block*>(_product.get())->notify_withdrawn(_path + 5);

            if (_file) {
                if (_file_resource.valid() && scope.release(_file_resource))
                    _file_resource = {};
                else
                    _file->detach();

                (void) astia::fs::unregister_device_node(_handle);

                _handle = {};
            }
            if (_file)
                (void) _file->arm_quiescence_handler(quiescence_callback, this,
                                                     generation);
            astia::atomic_ref<astia::u64>(_teardown_token)
                .store(teardown_word(generation, teardown_waiting),
                       astia::memory_order::release);
            finish_remove(generation);
            co_return astia::error_t::enone;
        }

        astia::core::task<bool> selftest() override {
            char      sector[512]{};
            const int first =
                device.read(sector, sizeof sector, 0) == sizeof sector ? 0 : -5;
            if (!device.started || first != 0)
                co_return false;
            char invalid[512]{};
            if (device.read(invalid, sizeof invalid, 1) >= 0 ||
                device.read(invalid, sizeof invalid, device.capacity * 512) >= 0)
                co_return false;
            const bool known = sector[0] == 'A' && sector[1] == 'S' && sector[2] == 'T' &&
                               sector[3] == 'I' && sector[4] == 'A' && sector[5] == '_' &&
                               sector[6] == 'V' && sector[7] == 'I';
            if (!known)
                co_return false;
            vblk_selftest::info("known sector ok");
            vblk_selftest::info("invalid geometry rejected");
            char async_read[512]{};
            auto read_result = co_await astia::module::read_registered(
                _path, async_read, sizeof async_read, 0);
            if (!read_result || read_result.value != 0 || async_read[0] != 'A' ||
                async_read[1] != 'S' || async_read[2] != 'T' || async_read[3] != 'I' ||
                async_read[4] != 'A' || async_read[5] != '_' || async_read[6] != 'V' ||
                async_read[7] != 'I')
                co_return false;
            if (!device.write_supported) {
                vblk_selftest::info("attached kernel-buffer async read ok");
                vblk_selftest::info("write rejected: read-only or no flush");

                co_return true;
            }
            char written[512]{};
            written[0] = 'A';
            written[1] = 'S';
            written[2] = 'T';
            written[3] = 'I';
            written[4] = 'A';
            written[5] = '_';
            written[6] = 'W';
            written[7] = 'R';
            if (device.write(written, sizeof written, 512) != sizeof written)
                co_return false;
            char persisted[512]{};
            if (device.read(persisted, sizeof persisted, 512) != sizeof persisted ||
                persisted[0] != 'A' || persisted[6] != 'W' || persisted[7] != 'R')
                co_return false;
            vblk_selftest::info("write flush persistence ok");

            auto* block = static_cast<virtio_block*>(_product.get());
            if (block != nullptr && block->has_partitions()) {
                const auto mounted =
                    co_await astia::fs::mount_type_async("ext4", "/mnt", "/dev/vblk0p1");

                if (!mounted || mounted.value != 0) {
                    vblk_selftest::info("partition ext4 mount failed");
                    astia::log::flush();

                    co_return false;
                }

                vblk_selftest::info("partition ext4 mount ok");

                auto file = co_await astia::fs::open_creating(
                    "/mnt/rw.txt", ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDWR,
                    astia::fs::creation_attributes{astia::fs::default_file_permissions,
                                                   astia::uid_t{}, astia::gid_t{}});

                if (!file || !file.value) {
                    vblk_selftest::info("partition ext4 create failed");
                    astia::log::flush();

                    co_return false;
                }

                const char text[] = "astia-partition-rw";

                const auto written = co_await file.value->write(
                    astia::span<const astia::u8>(reinterpret_cast<const astia::u8*>(text),
                                                 sizeof text - 1),
                    0);

                if (!written ||
                    written.value != static_cast<astia::i64>(sizeof text - 1)) {
                    vblk_selftest::info("partition ext4 write failed");
                    astia::log::flush();

                    co_return false;
                }

                file.value = {};

                vblk_selftest::info("partition ext4 write ok");
                astia::log::flush();
                (void) astia::fs::unmount_type("/mnt");

                if (!block->notify_partscan())
                    co_return false;

                vblk_selftest::info("partition rescan ok");
                astia::log::flush();
            }

            co_return true;
        }

        private:
        static constexpr astia::u32 irq_detach_spins         = 1000000;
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
            static_cast<virtio_driver*>(context)->finish_remove(generation);
        }

        /// Ledger hook: the binding owns the device file until remove() hands
        /// the resource back.  detach() is idempotent, so a rollback after a
        /// failed probe or a destroyed bind task also lands here.
        static void release_file(void* context) {
            auto* self = static_cast<virtio_driver*>(context);

            if (self->_file)
                self->_file->detach();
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

            if (_file && !_file->quiescent()) {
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

            // Leave the interrupt source before clearing the file the
            // listener wakes: detach refuses while a dispatch is in flight,
            // so retry briefly, and keep the file if it never releases.
            bool irq_released = true;

            if (_irq_claimed) {
                irq_released = false;

                for (astia::u32 spin = 0; spin < irq_detach_spins; ++spin) {
                    if (astia::dev::irqable::release()) {
                        _irq_claimed = false;
                        irq_released = true;

                        break;
                    }

                    astia::arch::cpu::relax();
                }

                if (!irq_released)
                    vblk_logs::warning("%s", "irq detach deferred: dispatch in flight");
            }

            device.stop();

            if (irq_released)
                _file = {};

            _product = {};

            astia::atomic_ref<astia::u64>(_teardown_token)
                .store(teardown_word(generation, teardown_complete),
                       astia::memory_order::release);
        }

        controller                                device;
        astia::mm::shptr<astia::dev::device>      _product;
        astia::mm::shptr<astia::dev::device_file> _file;
        astia::hw::resource_handle                _file_resource{};
        char                                      _path[32]{};
        astia::fs::device_node_handle             _handle{};
        astia::u64                                _teardown_token = 0;
        bool                                      _irq_claimed    = false;
    };

    virtio_driver driver;
}

astia::core::task<void> module_main() {
    astia::hw::driver_handle handle{};

    co_return astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
        driver, handle, astia::hw::kernel_owner,
        astia::hw::driver_resource_mmio | astia::hw::driver_resource_dma |
            astia::hw::driver_resource_device_file | astia::hw::driver_resource_async) ==
            0
        ? astia::error_t::enone
        : astia::error_t::eio;
}
#endif
