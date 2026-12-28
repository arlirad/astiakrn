#include "lance.hpp"

#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/di/context.hpp>
#include <astia/error.hpp>
#include <astia/log.hpp>
#include <astia/mapping.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/net/bus.hpp>
#include <astia/net/driver.hpp>
#include <astia/net/netdev.hpp>
#include <astia/net/registry.hpp>

#include "board.hpp"
#include "idprom.hpp"
#include "intc.hpp"
#include "lance_rx.hpp"

// SS-5 Lance driver.
//
// The Lance is the Am7990-compatible Ethernet part of the STP2000 Master I/O
// chip.  Its registers are a 16-bit register-address port (RAP) and data port
// (RDP); descriptor and buffer memory is reached through the LEDMA SBus DMA
// controller and the sun4m IOMMU, not by CPU loads.
//
// Descriptor scheme: the classic Lance 8-byte RMD/TMD rings, 16 entries
// each.  RMD0/TMD0 carry the buffer's 16-bit DVMA address, the next byte the
// flags, the next the address bits 23:16, then the two's-complement buffer
// length, then the message length (RX) or misc word (TX).  The initialization
// block holds the MAC address, the multicast filter, the ring base addresses
// (split into a 16-bit pointer and a length/high-address word) and the rings
// and packet buffers themselves.
//
// DVMA: the Lance emits 24-bit addresses; the LEDMA supplies 0xff000000 for
// the upper byte, and the IOMMU translates the resulting 16 MiB window
// (0xff000000-0xffffffff) through a page table this driver builds.  Every
// buffer page is therefore mapped explicitly, and the kernel may allocate DMA
// memory anywhere in RAM.

namespace astia::plat::sparc_sun4m::lance {
    namespace {
        using logs = astia::log::context<"lance">;

        constexpr u32 page_size = 4096;

        constexpr u32 rx_count       = 16;
        constexpr u32 tx_count       = 16;
        constexpr u32 ring_log       = 4;
        constexpr u32 frame_capacity = 1544;

        /// First 24-bit DVMA index handed to the Lance.  The low part of the
        /// window is left alone so a stale firmware mapping can never alias
        /// a buffer this driver owns.
        constexpr u32 dvma_base = 0x00100000;

        // CSR0 bits (Am7990 data sheet).
        constexpr u16 c0_err  = 0x8000;
        constexpr u16 c0_babl = 0x4000;
        constexpr u16 c0_cerr = 0x2000;
        constexpr u16 c0_miss = 0x1000;
        constexpr u16 c0_merr = 0x0800;
        constexpr u16 c0_rint = 0x0400;
        constexpr u16 c0_tint = 0x0200;
        constexpr u16 c0_idon = 0x0100;
        constexpr u16 c0_intr = 0x0080;
        constexpr u16 c0_inea = 0x0040;
        constexpr u16 c0_tdmd = 0x0008;
        constexpr u16 c0_stop = 0x0004;
        constexpr u16 c0_strt = 0x0002;
        constexpr u16 c0_init = 0x0001;

        // CSR3: byte swap, ALE and byte control (the value the firmware
        // device tree advertises as busmaster-regval).
        constexpr u16 c3_mode = 0x0007;

        // Receive descriptor flags, classified by lance_rx.hpp (shared with
        // its host test).
        using detail::r1_err;
        using detail::r1_ofl;
        using detail::r1_own;
        using detail::r1_pok;

        // Transmit descriptor flags.
        constexpr u8 t1_own = 0x80;
        constexpr u8 t1_err = 0x40;
        constexpr u8 t1_sop = 0x02;
        constexpr u8 t1_eop = 0x01;

        // Transmit descriptor status word.
        constexpr u16 t3_buf = 0x8000;
        constexpr u16 t3_ufl = 0x4000;

        // LEDMA condition register bits (hw/sparc/sparc32_dma.c).
        constexpr u32 dma_intren   = 0x00000010;
        constexpr u32 dma_fifo_inv = 0x00000020;
        constexpr u32 dma_reset    = 0x00000080;
        constexpr u32 dma_enable   = 0x00000200;

        // IOMMU registers (hw/sparc/sun4m_iommu.c), byte offsets.
        constexpr u32 iommu_control   = 0x0000;
        constexpr u32 iommu_base_reg  = 0x0004;
        constexpr u32 iommu_tlbflush  = 0x0014;
        constexpr u32 iommu_pgflush   = 0x0018;
        constexpr u32 iommu_enable    = 0x00000001;
        constexpr u32 iommu_range_16m = 0x00000000;
        constexpr u32 iopte_cache     = 0x00000080;
        constexpr u32 iopte_write     = 0x00000004;
        constexpr u32 iopte_valid     = 0x00000002;

        struct rx_desc {
            u16 address_low;
            u8  flags;
            u8  address_high;
            u16 length;
            u16 message_length;
        };

        struct tx_desc {
            u16 address_low;
            u8  flags;
            u8  address_high;
            u16 length;
            u16 misc;
        };

        static_assert(sizeof(rx_desc) == 8);
        static_assert(sizeof(tx_desc) == 8);

        struct alignas(8) init_block {
            u16     mode;
            u8      mac[6];
            u16     filter[4];
            u16     rx_pointer;
            u16     rx_length;
            u16     tx_pointer;
            u16     tx_length;
            rx_desc rx_ring[rx_count];
            tx_desc tx_ring[tx_count];
            u8      tx_buffer[tx_count][frame_capacity];
            u8      rx_buffer[rx_count][frame_capacity];
        };

        static_assert(__builtin_offsetof(init_block, rx_ring) % 8 == 0);
        static_assert(__builtin_offsetof(init_block, tx_ring) % 8 == 0);

        constexpr u32 dma_pages = (sizeof(init_block) + page_size - 1) / page_size;

        /// Map a DMA buffer's identity pages uncached.  The device reads and
        /// writes the same memory the CPU touches (descriptors, packet
        /// buffers, the IOMMU page table), so CPU accesses must not sit in the
        /// D-cache: a cached descriptor write could reach memory after the
        /// device already fetched it, and a cached RX buffer read could return
        /// stale data over the device's packet.  Uncached mappings make the
        /// handoff coherent without any flush/invalidate sequence.
        bool map_uncached(const astia::mm::dma_buffer& buffer) {
            auto* map = astia::arch::kernel_page_map();

            if (map == nullptr || !map->valid())
                return false;

            for (usz page = 0; page < buffer.pages(); ++page) {
                const u64 address = buffer.physical() + page * page_size;

                if (!map->map_4k(address, address,
                                 astia::arch::page_flags::present |
                                     astia::arch::page_flags::writable |
                                     astia::arch::page_flags::no_execute |
                                     astia::arch::page_flags::cache_disable))
                    return false;
            }

            return true;
        }

        /// Last-resort locally administered address, used only when the
        /// board IDPROM does not validate.  "Sun4m" in ASCII after the local
        /// bit keeps it recognizable and collision-free with vendor blocks.
        constexpr u8 local_mac[6] = {0x02, 0x53, 0x75, 0x6e, 0x34, 0x6d};

        constexpr u32 arp_ethertype  = 0x0806;
        constexpr u32 ipv4_ethertype = 0x0800;

        constexpr u32 guest_ip   = 0x0a00020f; // 10.0.2.15
        constexpr u32 gateway_ip = 0x0a000202; // 10.0.2.2

        void mac_text(char (&out)[18], const u8* mac) {
            constexpr char digits[] = "0123456789abcdef";

            u32 cursor = 0;

            for (u32 index = 0; index < 6; ++index) {
                out[cursor++] = digits[mac[index] >> 4];
                out[cursor++] = digits[mac[index] & 0xf];

                if (index + 1 < 6)
                    out[cursor++] = ':';
            }

            out[cursor] = '\0';
        }

        void put_u32(u8* out, u32 value) {
            out[0] = static_cast<u8>(value >> 24);
            out[1] = static_cast<u8>(value >> 16);
            out[2] = static_cast<u8>(value >> 8);
            out[3] = static_cast<u8>(value);
        }

        u32 read_u32(const u8* in) {
            return (static_cast<u32>(in[0]) << 24) | (static_cast<u32>(in[1]) << 16) |
                   (static_cast<u32>(in[2]) << 8) | static_cast<u32>(in[3]);
        }

        /// One Lance register pair: RAP at +2, RDP at +0.
        class registers {
            public:
            registers() = default;

            void attach(volatile u16* rdp, volatile u16* rap) {
                _rdp = rdp;
                _rap = rap;
            }

            explicit operator bool() const {
                return _rdp != nullptr && _rap != nullptr;
            }

            u16 read(u16 csr) {
                *_rap = csr;

                return *_rdp;
            }

            void write(u16 csr, u16 value) {
                *_rap = csr;
                *_rdp = value;
            }

            void select(u16 csr) {
                *_rap = csr;
            }

            u16 read_data() {
                return *_rdp;
            }

            void write_data(u16 value) {
                *_rdp = value;
            }

            private:
            volatile u16* _rdp = nullptr;
            volatile u16* _rap = nullptr;
        };

        /// Temporary Ethernet link used by the boot self-test: it frames one
        /// ARP request through the generic netdev transmit path and records
        /// the gateway's reply from the receive path.
        class arp_probe_link final : public net::link {
            public:
            bool attach(net::netdev& device) {
                _device = &device;
                _local  = device.address();

                return _local.length == 6;
            }

            void detach() {
                _device = nullptr;
            }

            net::link_kind kind() const override {
                return net::link_kind::ethernet;
            }

            net::hardware_type hardware() const override {
                return net::hardware_type::ethernet;
            }

            const net::address& local_address() const override {
                return _local;
            }

            net::mtu maximum_transfer_unit() const override {
                return net::mtu{1500};
            }

            net::address multicast_address(u32 group) const override {
                const u8 mapped[6] = {0x01,
                                      0x00,
                                      0x5e,
                                      static_cast<u8>((group >> 16) & 0x7f),
                                      static_cast<u8>((group >> 8) & 0xff),
                                      static_cast<u8>(group & 0xff)};

                return net::address::from_packet(mapped, sizeof(mapped));
            }

            core::task<void> send(const net::address& destination,
                                  net::protocol_id protocol, span<const u8> payload,
                                  core::cltoken token) override {
                if (token.canceled())
                    co_return error_t::ecanceled;

                if (_device == nullptr)
                    co_return error_t::enodev;

                if (destination.family != net::address_family::packet ||
                    destination.length != 6)
                    co_return error_t::einval;

                u16 ethertype = 0;

                if (protocol == net::protocol_id::arp)
                    ethertype = arp_ethertype;
                else if (protocol == net::protocol_id::ipv4)
                    ethertype = ipv4_ethertype;
                else
                    co_return error_t::einval;

                constexpr u32 header_bytes  = 14;
                constexpr u32 minimum_frame = 60;

                if (payload.size() + header_bytes > sizeof _frame)
                    co_return error_t::e2big;

                for (u32 index = 0; index < 6; ++index) {
                    _frame[index]     = destination.bytes[index];
                    _frame[6 + index] = _local.bytes[index];
                }

                _frame[12] = static_cast<u8>(ethertype >> 8);
                _frame[13] = static_cast<u8>(ethertype);

                for (usz index = 0; index < payload.size(); ++index) {
                    _frame[header_bytes + index] = payload.data()[index];
                }

                u32 length = header_bytes + static_cast<u32>(payload.size());

                while (length < minimum_frame) {
                    _frame[length++] = 0;
                }

                net::tx_request request{};

                request.data     = _frame;
                request.physical = 0;
                request.length   = length;
                request.cookie   = this;
                request.reclaim  = &arp_probe_link::reclaim;

                const int result = _device->tx().submit(request);

                if (result < 0)
                    co_return error_from_errno(result);

                co_return error_t::enone;
            }

            void rx(net::packet_view packet) override {
                if (packet.remaining() < 14 + 28)
                    return;

                u8 frame[14 + 28]{};

                if (!packet.copy_to(frame, sizeof frame))
                    return;

                const bool broadcast = frame[0] == 0xff && frame[1] == 0xff &&
                                       frame[2] == 0xff && frame[3] == 0xff &&
                                       frame[4] == 0xff && frame[5] == 0xff;
                bool own = true;

                for (u32 index = 0; index < 6; ++index) {
                    if (frame[index] != _local.bytes[index])
                        own = false;
                }

                if (!broadcast && !own)
                    return;

                const u16 ethertype = static_cast<u16>(frame[12] << 8 | frame[13]);

                if (ethertype != arp_ethertype)
                    return;

                const u8* arp = frame + 14;

                const u16 hardware  = static_cast<u16>(arp[0] << 8 | arp[1]);
                const u16 protocol  = static_cast<u16>(arp[2] << 8 | arp[3]);
                const u16 operation = static_cast<u16>(arp[6] << 8 | arp[7]);

                if (hardware != 1 || protocol != 0x0800 || arp[4] != 6 || arp[5] != 4 ||
                    operation != 2)
                    return;

                if (read_u32(arp + 14) != gateway_ip || read_u32(arp + 24) != guest_ip)
                    return;

                for (u32 index = 0; index < 6; ++index) {
                    _peer_mac[index] = arp[8 + index];
                }

                _peer_ip = read_u32(arp + 14);
                _replied.store(true, memory_order::release);
            }

            bool replied() const {
                return _replied.load(memory_order::acquire);
            }

            const u8* peer_mac() const {
                return _peer_mac;
            }

            u32 peer_ip() const {
                return _peer_ip;
            }

            private:
            static void reclaim(void*, const net::tx_request* request, int status) {
                if (request == nullptr || request->cookie == nullptr)
                    return;

                auto* self = static_cast<arp_probe_link*>(request->cookie);

                if (status == 0)
                    self->_transmitted.fetch_add(1, memory_order::acq_rel);
            }

            net::netdev*        _device = nullptr;
            net::address        _local{};
            u8                  _frame[1514]{};
            u8                  _peer_mac[6]{};
            u32                 _peer_ip = 0;
            astia::atomic<u32>  _transmitted{0};
            astia::atomic<bool> _replied{false};
        };

        class arp_probe_driver final : public net::driver {
            public:
            bool match(const net::netdev& device) const override {
                return &device == lance::device();
            }

            core::task<mm::shptr<net::link>>
            create(net::netdev& device, const mm::shptr<net::netdev>&) override {
                if (!_link.attach(device))
                    co_return mm::shptr<net::link>{};

                co_return mm::shptr<net::link>::borrowed(&_link);
            }

            core::task<void> destroy(net::link& value) override {
                destroy_now(value);

                co_return error_t::enone;
            }

            void destroy_now(net::link& value) override {
                if (&value == &_link)
                    _link.detach();
            }

            arp_probe_link& link() {
                return _link;
            }

            private:
            arp_probe_link _link;
        };

        /// The Lance controller and its netdev.
        class lance_device final : public net::netdev {
            public:
            lance_device() : net::netdev("eth0", this) {}

            struct statistics {
                u32 irq;
                u32 rx;
                u32 tx;
                u32 rx_errors;
                u32 tx_errors;
                u32 rx_overflows;
                u32 restarts;
            };

            bool probe();
            void irq();
            void service();
            void drain();

            statistics statistics_now() const {
                return {_irq_count.load(memory_order::acquire),
                        _rx_packets.load(memory_order::acquire),
                        _tx_packets.load(memory_order::acquire),
                        _rx_errors.load(memory_order::acquire),
                        _tx_errors.load(memory_order::acquire),
                        _rx_overflows.load(memory_order::acquire),
                        _restarts.load(memory_order::acquire)};
            }

            private:
            bool map_windows();
            bool prepare_dma();
            bool prepare_iommu();
            bool prepare_ledma();
            void read_mac();
            void initialize_rings();
            bool load_csrs();
            bool start();
            void stop();
            void submit_pending();
            void service_tx_locked();
            u32  service_rx();
            void recover();
            u16  acknowledge();

            static void kick(void* context) {
                static_cast<lance_device*>(context)->submit_pending();
            }

            static void irq_entry(void* context) {
                static_cast<lance_device*>(context)->irq();
            }

            registers     _registers{};
            volatile u32* _dma   = nullptr;
            volatile u32* _iommu = nullptr;

            astia::mm::dma_buffer _dma_memory{};
            astia::mm::dma_buffer _iommu_table{};
            init_block*           _block = nullptr;

            core::spinlock _register_lock{};
            core::spinlock _tx_lock{};
            core::spinlock _rx_lock{};

            /// Ethernet address in use: the board IDPROM when it validates,
            /// the compile-time fallback otherwise.  Filled by read_mac()
            /// before the first start().
            u8 _mac[6]{};

            net::tx_request _tx_requests[tx_count]{};
            bool            _tx_owned[tx_count]{};
            u32             _tx_next = 0;
            u32             _tx_old  = 0;
            u32             _tx_free = tx_count;
            u32             _rx_next = 0;

            astia::atomic<u32>  _irq_count{0};
            astia::atomic<u32>  _rx_packets{0};
            astia::atomic<u32>  _tx_packets{0};
            astia::atomic<u32>  _rx_errors{0};
            astia::atomic<u32>  _tx_errors{0};
            astia::atomic<u32>  _rx_overflows{0};
            astia::atomic<u32>  _restarts{0};
            astia::atomic<bool> _recover_pending{false};
            u32                 _handler_depth = 0;
        };

        /// Function-local statics: the SPARC entry path does not run the
        /// global constructor table, so objects with a vptr must be
        /// constructed on first use.
        lance_device& device_instance() {
            static lance_device value;

            return value;
        }

        /// The self-test driver lives for the late init step only.
        arp_probe_driver& probe_driver() {
            static arp_probe_driver value;

            return value;
        }

        /// DVMA index of byte `offset` inside the DMA allocation.
        u32 dvma_of(u32 offset) {
            return dvma_base + offset;
        }

        void set_buffer_address(rx_desc& descriptor, u32 address) {
            descriptor.address_low  = static_cast<u16>(address & 0xffff);
            descriptor.address_high = static_cast<u8>(address >> 16);
        }

        void set_buffer_address(tx_desc& descriptor, u32 address) {
            descriptor.address_low  = static_cast<u16>(address & 0xffff);
            descriptor.address_high = static_cast<u8>(address >> 16);
        }

        u16 rx_length_value() {
            return static_cast<u16>(-static_cast<i32>(frame_capacity)) | 0xf000;
        }
    } // namespace

    net::netdev* device() {
        return &device_instance();
    }

    bool lance_device::map_windows() {
        auto* map = astia::arch::kernel_page_map();

        if (map == nullptr || !map->valid())
            return false;

        struct window {
            u32         base;
            const char* name;
        };

        const window windows[] = {
            {iommu_base, "iommu"},
            {sbus_dma_base, "ledma"},
            {lance_base, "lance"},
        };

        const astia::arch::page_flags flags =
            astia::arch::page_flags::present | astia::arch::page_flags::writable |
            astia::arch::page_flags::no_execute | astia::arch::page_flags::device;

        for (const window& value : windows) {
            const u64 address = value.base;

            if (map->translate(address) == address)
                continue;

            if (!map->map_4k(address, address, flags)) {
                logs::error("cannot map %s window at %x", value.name, address);

                return false;
            }
        }

        return true;
    }

    bool lance_device::prepare_dma() {
        if (!_dma_memory.allocate(dma_pages, true))
            return false;

        if (!map_uncached(_dma_memory)) {
            logs::error("dma block uncached mapping failed");

            return false;
        }

        _block = _dma_memory.as<init_block>();

        return true;
    }

    bool lance_device::prepare_iommu() {
        constexpr u32 table_entries = 0x01000000 / page_size;
        constexpr u32 table_pages =
            (table_entries * sizeof(u32) + page_size - 1) / page_size;

        if (!_iommu_table.allocate(table_pages, true))
            return false;

        // The IOMMU walks this table from the SBus side: its entries must be
        // in memory, not in the CPU's D-cache, before the IOMMU is enabled.
        if (!map_uncached(_iommu_table)) {
            logs::error("iommu table uncached mapping failed");

            return false;
        }

        auto* entries = _iommu_table.as<u32>();

        const u64 physical = _dma_memory.physical();

        for (u32 index = 0; index < dma_pages; ++index) {
            const u64 page = physical + static_cast<u64>(index) * page_size;

            entries[(dvma_base >> 12) + index] =
                static_cast<u32>((page >> 4) & 0xffffff00u) | iopte_cache | iopte_write |
                iopte_valid;
        }

        _iommu = reinterpret_cast<volatile u32*>(static_cast<usz>(iommu_base));

        auto reg = [this](u32 offset) -> volatile u32& {
            return _iommu[offset / sizeof(u32)];
        };

        // Adopt the IOMMU: 16 MiB DVMA window, our page table, empty TLB.
        reg(iommu_control) = iommu_range_16m;
        reg(iommu_base_reg) =
            static_cast<u32>(_iommu_table.physical() >> 4) & 0x07fffc00u;
        reg(iommu_tlbflush) = 0xffffffffu;
        reg(iommu_pgflush)  = 0xffffffffu;
        reg(iommu_control)  = iommu_range_16m | iommu_enable;

        return true;
    }

    bool lance_device::prepare_ledma() {
        _dma = reinterpret_cast<volatile u32*>(
            static_cast<usz>(sbus_dma_base + ledma_register_offset));

        // The Lance only drives 24 address bits; the LEDMA supplies the top
        // byte of the DVMA window (0xff000000), the value OpenBIOS also
        // leaves in the DMA test register.
        _dma[3] = 0xff000000u;

        // Reset the Ethernet side once, then enable DMA requests and let
        // the Lance's interrupt line reach the Slavio controller.
        _dma[0] = dma_reset;
        _dma[0] = 0;
        _dma[0] = dma_intren | dma_enable | dma_fifo_inv;

        return (_dma[0] & dma_enable) != 0;
    }

    /// The board identity: sun4m has no device tree MAC property, so read the
    /// IDPROM header from the NVRAM timekeeper and fall back to the built-in
    /// locally administered address when it does not validate.
    void lance_device::read_mac() {
        constexpr u32 base = astia::plat::sparc_sun4m::nvram_base +
                             astia::plat::sparc_sun4m::idprom::offset;

        u8 raw[astia::plat::sparc_sun4m::idprom::length];

        for (u32 index = 0; index < astia::plat::sparc_sun4m::idprom::length; ++index) {
            raw[index] = *reinterpret_cast<volatile u8*>(static_cast<usz>(base + index));
        }

        for (u32 index = 0; index < 6; ++index) {
            _mac[index] = local_mac[index];
        }

        u8 parsed[6];

        if (!astia::plat::sparc_sun4m::idprom::parse_mac(raw, parsed)) {
            logs::warning("IDPROM address invalid, using the built-in address");

            return;
        }

        for (u32 index = 0; index < 6; ++index) {
            _mac[index] = parsed[index];
        }
    }

    /// Programs both descriptor rings.  Deliberately not under _rx_lock: it
    /// runs from probe() (interrupts masked, handler not enabled yet) and
    /// from recover() in interrupt context (single CPU at PIL 15, so the RX
    /// handler cannot run concurrently).  Taking _rx_lock there would nest
    /// it inside recover()'s _tx_lock and invert the documented rx -> tx
    /// order.
    void lance_device::initialize_rings() {
        _block->mode = 0;

        _block->mac[0] = _mac[1];
        _block->mac[1] = _mac[0];
        _block->mac[2] = _mac[3];
        _block->mac[3] = _mac[2];
        _block->mac[4] = _mac[5];
        _block->mac[5] = _mac[4];

        for (u16& word : _block->filter) {
            word = 0xffff; // accept every multicast group
        }

        for (u32 index = 0; index < rx_count; ++index) {
            rx_desc& descriptor = _block->rx_ring[index];

            set_buffer_address(descriptor,
                               dvma_of(__builtin_offsetof(init_block, rx_buffer) +
                                       index * frame_capacity));

            descriptor.flags          = r1_own;
            descriptor.length         = rx_length_value();
            descriptor.message_length = 0;
        }

        for (u32 index = 0; index < tx_count; ++index) {
            tx_desc& descriptor = _block->tx_ring[index];

            set_buffer_address(descriptor,
                               dvma_of(__builtin_offsetof(init_block, tx_buffer) +
                                       index * frame_capacity));

            descriptor.flags  = 0;
            descriptor.length = 0xf000;
            descriptor.misc   = 0;
        }

        const u32 rx_ring = dvma_of(__builtin_offsetof(init_block, rx_ring));
        const u32 tx_ring = dvma_of(__builtin_offsetof(init_block, tx_ring));

        _block->rx_pointer = static_cast<u16>(rx_ring & 0xffff);
        _block->rx_length  = static_cast<u16>((ring_log << 13) | (rx_ring >> 16));
        _block->tx_pointer = static_cast<u16>(tx_ring & 0xffff);
        _block->tx_length  = static_cast<u16>((ring_log << 13) | (tx_ring >> 16));

        _tx_next = 0;
        _tx_old  = 0;
        _tx_free = tx_count;
        _rx_next = 0;

        for (net::tx_request& request : _tx_requests) {
            request = {};
        }

        for (bool& owned : _tx_owned) {
            owned = false;
        }
    }

    bool lance_device::load_csrs() {
        if (!_registers)
            return false;

        const u32 init_address = dvma_of(0);

        _registers.write(1, static_cast<u16>(init_address & 0xffff));
        _registers.write(2, static_cast<u16>(init_address >> 16));
        _registers.write(3, c3_mode);
        _registers.select(0);

        return true;
    }

    void lance_device::stop() {
        if (!_registers)
            return;

        // The Am7990 keeps STOP set until INIT or STRT is written, so there
        // is no STOP acknowledgement to poll for: the real synchronization
        // is the INIT + IDON handshake in start(), which runs before the
        // chip is allowed to touch the rebuilt rings again.
        _registers.write(0, c0_stop);
    }

    bool lance_device::start() {
        stop();

        initialize_rings();

        if (!load_csrs())
            return false;

        _registers.write(0, c0_init);

        u16 status = 0;
        u32 spins  = 0;

        for (; spins < 100000; ++spins) {
            status = _registers.read(0);

            if ((status & (c0_err | c0_idon)) != 0)
                break;
        }

        if (spins == 100000 || (status & c0_err) != 0) {
            logs::error("init failed csr0=%x", status);

            return false;
        }

        // Acknowledge IDON, then enable the interrupt and the two ring
        // engines.
        _registers.write(0, c0_idon);
        _registers.write(0, c0_inea | c0_strt);

        return true;
    }

    bool lance_device::probe() {
        if (_block != nullptr)
            return true;

        if (!map_windows() || !prepare_dma() || !prepare_iommu())
            return false;

        _registers.attach(
            reinterpret_cast<volatile u16*>(static_cast<usz>(lance_base)),
            reinterpret_cast<volatile u16*>(static_cast<usz>(lance_base + 2)));

        if (!prepare_ledma())
            return false;

        read_mac();

        if (!start())
            return false;

        set_name("eth0");
        set_kind(net::link_kind::ethernet);
        set_mtu(1500);
        set_mac(_mac);
        set_link_flags(net::link_up | net::link_admin_up);

        tx().set_kick(&lance_device::kick, this);

        if (!di::current().resolve<net::registry>()->register_device(*this)) {
            logs::error("netdev registration failed");

            return false;
        }

        if (!intc::register_source(lance_irq_source, &lance_device::irq_entry, this)) {
            logs::error("interrupt source %u already claimed", lance_irq_source);

            (void) di::current().resolve<net::registry>()->unregister_device(*this);

            return false;
        }

        char text[18]{};

        mac_text(text, _mac);

        const char* mac_value = text;

        logs::info("ready mac=%s base=%x dma=%x iommu=%x", mac_value, lance_base,
                   sbus_dma_base + ledma_register_offset, iommu_base);

        return true;
    }

    void lance_device::submit_pending() {
        astia::arch::interrupt_spinlock_guard guard(_tx_lock);

        bool submitted = false;

        net::tx_request request{};

        while (_tx_free != 0 && tx().dequeue(request)) {
            const u32 slot = _tx_next;

            const u32 length = request.length;

            if (length == 0 || length > frame_capacity) {
                (void) tx().complete(request, -EINVAL);

                continue;
            }

            u8* destination = _block->tx_buffer[slot];

            for (u32 index = 0; index < length; ++index) {
                destination[index] = request.data[index];
            }

            _tx_requests[slot] = request;
            _tx_owned[slot]    = true;

            tx_desc& descriptor = _block->tx_ring[slot];

            descriptor.length = static_cast<u16>(-static_cast<i32>(length)) | 0xf000;
            descriptor.misc   = 0;
            descriptor.flags  = static_cast<u8>(t1_own | t1_sop | t1_eop);

            _tx_next = (slot + 1) % tx_count;

            --_tx_free;

            submitted = true;
        }

        if (submitted) {
            astia::arch::cpu::store_fence();

            // The interrupt handler owns INEA while it runs: re-enabling the
            // controller there would let a fresh level re-enter the handler
            // mid-drain.  Outside it INEA is already set by start().
            _registers.write(0, (_handler_depth != 0 ? 0 : c0_inea) | c0_tdmd);
        }
    }

    void lance_device::service_tx_locked() {
        while (_tx_free != tx_count) {
            const u32 slot = _tx_old;

            tx_desc& descriptor = _block->tx_ring[slot];

            if ((descriptor.flags & t1_own) != 0)
                break;

            net::tx_request request = _tx_requests[slot];

            _tx_requests[slot] = {};
            _tx_owned[slot]    = false;

            _tx_free++;

            _tx_old = (slot + 1) % tx_count;

            const u16 status = descriptor.misc;

            int result = 0;

            if ((descriptor.flags & t1_err) != 0 || (status & (t3_buf | t3_ufl)) != 0) {
                _tx_errors.fetch_add(1, memory_order::acq_rel);

                result = -5;
            }
            else {
                _tx_packets.fetch_add(1, memory_order::acq_rel);
            }

            if (request.reclaim != nullptr)
                (void) tx().complete(request, result);
        }
    }

    u32 lance_device::service_rx() {
        u32 serviced = 0;

        // The interrupt handler and the boot-time task-context poll share
        // this walk; the lock keeps one from being preempted inside it.  It
        // is taken with interrupts masked, so an IRQ on the holder's CPU
        // cannot spin on it.  dispatch_rx() runs under it, which fixes the
        // lock order to rx -> net stack: the net stack must never call back
        // into the receive path while holding one of its own locks.
        astia::arch::interrupt_spinlock_guard guard(_rx_lock);

        for (u32 count = 0; count < rx_count; ++count) {
            rx_desc& descriptor = _block->rx_ring[_rx_next];

            const u8 flags = descriptor.flags;

            if ((flags & r1_own) != 0)
                break;

            // The device clears OWN only after it has written the status,
            // the length and the frame bytes.  Order that first read before
            // everything it published: the SBus DMA is not coherent, so
            // without the acquire the CPU could consume a stale length or
            // payload.  The release fence below pairs with it when the
            // descriptor is handed back.
            astia::atomic_thread_fence(astia::memory_order::acquire);

            const detail::rx_verdict verdict = detail::classify_rx_descriptor(
                flags, descriptor.message_length, frame_capacity);

            if (verdict.action == detail::rx_action::stop)
                break;

            if (verdict.action == detail::rx_action::deliver) {
                net::packet_view view{};

                view.first =
                    span<const u8>(_block->rx_buffer[_rx_next], verdict.payload_length);
                view.length      = verdict.payload_length;
                view.wire_length = verdict.payload_length;

                _rx_packets.fetch_add(1, memory_order::acq_rel);

                dispatch_rx(view);
            }
            else {
                _rx_errors.fetch_add(1, memory_order::acq_rel);

                if (verdict.action == detail::rx_action::overflow)
                    _rx_overflows.fetch_add(1, memory_order::acq_rel);
            }

            descriptor.message_length = 0;
            descriptor.length         = rx_length_value();

            // The descriptor words are plain memory: order the length and
            // buffer writes before handing the descriptor back to the device.
            astia::atomic_thread_fence(astia::memory_order::release);

            descriptor.flags = r1_own;

            _rx_next = (_rx_next + 1) % rx_count;

            ++serviced;
        }

        return serviced;
    }

    void lance_device::recover() {
        logs::warning("controller error, restarting");

        _restarts.fetch_add(1, memory_order::acq_rel);

        {
            astia::arch::interrupt_spinlock_guard guard(_tx_lock);

            for (u32 slot = 0; slot < tx_count; ++slot) {
                if (!_tx_owned[slot])
                    continue;

                net::tx_request request = _tx_requests[slot];

                _tx_requests[slot] = {};
                _tx_owned[slot]    = false;

                if (request.reclaim != nullptr)
                    (void) tx().complete(request, -5);
            }

            if (!start())
                logs::error("restart failed");
        }

        (void) tx().poll();
    }

    /// Read CSR0, acknowledge every condition the driver owns and re-arm the
    /// interrupt gate.  Returns the status sampled before the acknowledge.
    u16 lance_device::acknowledge() {
        astia::arch::interrupt_spinlock_guard guard(_register_lock);

        if (!_registers)
            return 0;

        const u16 status = _registers.read(0);

        const u16 conditions = status & (c0_intr | c0_tint | c0_rint | c0_idon | c0_babl |
                                         c0_miss | c0_merr | c0_cerr);

        if (conditions != 0)
            _registers.write(0, conditions);

        return status;
    }

    void lance_device::irq() {
        // Re-entry control for a level-triggered source.  Clearing INEA drops
        // the controller's interrupt line (QEMU recomputes it on every MMIO
        // access), which also resets the CPU's latched request; masking the
        // Slavio source keeps it from being re-raised while the handler runs.
        // At the end INEA is set first: if a packet arrived meanwhile, RINT is
        // set and the line rises as a fresh edge, so the controller delivers a
        // new interrupt instead of leaving a high-but-unlatched level stuck.
        _registers.write(0, 0);
        intc::disable(interrupt_master_base, 1u << lance_irq_source);

        ++_handler_depth;

        _irq_count.fetch_add(1, memory_order::acq_rel);

        const u16 status = acknowledge();

        if ((status & c0_merr) != 0 ||
            _recover_pending.exchange(false, memory_order::acq_rel))
            recover();

        drain();

        --_handler_depth;

        _registers.write(0, c0_inea);

        intc::enable(interrupt_master_base, 1u << lance_irq_source);
    }

    void lance_device::drain() {
        {
            astia::arch::interrupt_spinlock_guard guard(_tx_lock);

            service_tx_locked();
        }

        (void) tx().poll();

        service_rx();
    }

    void lance_device::service() {
        const u16 status = acknowledge();

        if ((status & c0_merr) != 0 ||
            _recover_pending.exchange(false, memory_order::acq_rel))
            recover();

        drain();

        _registers.write(0, c0_inea);
    }

    void service() {
        device_instance().service();
    }

    void enable_irq() {
        intc::enable(interrupt_master_base, 1u << lance_irq_source);
    }

    bool probe() {
        return device_instance().probe();
    }

    core::task<void> selftest() {
        net::netdev* netdev = device();
        if (netdev == nullptr) {
            logs::info("selftest skipped: no device");

            co_return error_t::enone;
        }

        const auto registered = co_await net::register_driver(probe_driver());

        if (!registered.has_value || !registered.value) {
            logs::warning("selftest skipped: link driver registration failed");

            co_return error_t::enone;
        }

        if (netdev->attached() != &probe_driver().link()) {
            logs::warning("selftest skipped: device already bound");

            net::unregister_driver_now(probe_driver());

            co_return error_t::enone;
        }

        arp_probe_link* link = &probe_driver().link();

        u8 request[28]{};

        request[0] = 0;
        request[1] = 1; // Ethernet
        request[2] = 0x08;
        request[3] = 0x00; // IPv4
        request[4] = 6;
        request[5] = 4;
        request[6] = 0;
        request[7] = 1; // request

        const net::address& local = link->local_address();

        for (u32 index = 0; index < 6; ++index) {
            request[8 + index]  = local.bytes[index];
            request[18 + index] = 0;
        }

        put_u32(request + 14, guest_ip);
        put_u32(request + 24, gateway_ip);

        const u8 broadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

        const auto destination = net::address::from_packet(broadcast, sizeof broadcast);

        char local_text[18]{};

        mac_text(local_text, local.bytes);

        const char* local_value = local_text;

        logs::info("selftest: arp who-has 10.0.2.2 tell 10.0.2.15 mac=%s", local_value);

        error_t sent = error_t::eio;

        {
            // The Lance raises its interrupt as soon as the transmit
            // command is written, and QEMU's user network answers inside
            // that store.  The port's trap nesting budget cannot take a
            // device interrupt from this deep coroutine chain yet, so the
            // exchange runs with the CPU gate closed and the rings are
            // polled.  The Slavio pending bit still proves the controller
            // raised the line.
            astia::arch::interrupt_guard gate;

            auto operation =
                link->send(destination, net::protocol_id::arp,
                           span<const u8>(request, sizeof request), core::cltoken{});

            operation.resume();

            sent = operation.done() ? operation.error() : error_t::eio;

            const u32 raised =
                intc::pending(interrupt_master_base) & (1u << lance_irq_source);

            if (sent == error_t::enone) {
                const u64 deadline = astia::arch::timer_ns() + 50000000ull;

                do {
                    service();
                } while (!link->replied() && astia::arch::timer_ns() < deadline);
            }

            const u32 cleared =
                intc::pending(interrupt_master_base) & (1u << lance_irq_source);

            const lance_device::statistics stats = device_instance().statistics_now();

            logs::info("selftest: slavio raised=%u cleared=%u", raised != 0,
                       cleared != 0);

            if (sent != error_t::enone) {
                logs::error("selftest: arp request failed error=%d",
                            static_cast<int>(sent));
            }
            else if (link->replied()) {
                char peer_text[18]{};

                mac_text(peer_text, link->peer_mac());

                const char* peer_value = peer_text;

                const u32 peer = link->peer_ip();

                logs::info("selftest: arp reply from %d.%d.%d.%d mac=%s",
                           static_cast<u32>(peer >> 24) & 0xff,
                           static_cast<u32>(peer >> 16) & 0xff,
                           static_cast<u32>(peer >> 8) & 0xff, peer & 0xff, peer_value);
                logs::info("selftest: OK rx=%u tx=%u", stats.rx, stats.tx);
            }
            else {
                logs::warning("selftest: TIMEOUT irq=%u rx=%u tx=%u", stats.irq, stats.rx,
                              stats.tx);
            }
        }

        astia::log::flush();

        (void) co_await net::bus::unbind(*netdev);

        net::unregister_driver_now(probe_driver());

        co_return error_t::enone;
    }
} // namespace astia::plat::sparc_sun4m::lance
