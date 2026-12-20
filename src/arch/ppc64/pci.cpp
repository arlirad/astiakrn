// ppc64 PCI configuration-space access and MMIO mapping.
//
// The pseries PHB has no memory-mapped (ECAM) configuration space: its
// device-tree `reg` property is the BUID with a zero size, and config
// accesses go through the RTAS calls "ibm,read-pci-config" and
// "ibm,write-pci-config".  The RTAS image is instantiated during early boot
// through the Open Firmware client interface; this file owns the runtime
// call and the PCI address encoding.
//
// PCI BARs are mapped on demand into a dedicated kernel virtual window with
// non-cacheable, guarded attributes.  A bounded reservation table gives each
// live mapping an owner so overlapping requests are refused.
#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/pci_config.hpp>
#include <astia/arch/ppc64/hypercall.hpp>
#include <astia/arch/ppc64/pci.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

namespace astia::arch {
    namespace {
        constexpr u32 max_mmio_mappings = 64;
        constexpr u64 page_bytes        = astia::mm::page_size;
        constexpr u64 page_mask         = astia::mm::page_mask;

        constexpr u64 window_limit = ppc64::mmio_window_base + ppc64::mmio_window_size;

        /// One live device mapping in the ppc64 MMIO window.  `visible` is
        /// the address the caller uses (it keeps the physical page offset),
        /// `size` is the requested length and is the unmap key.
        struct mmio_entry {
            u64  physical_base = 0;
            u64  virtual_base  = 0;
            u64  mapped_bytes  = 0;
            u64  visible       = 0;
            u64  size          = 0;
            bool used          = false;
        };

        mmio_entry     mappings[max_mmio_mappings]{};
        core::spinlock mmio_lock;

        constexpr u32 max_pci_windows = 8;

        ppc64::pci_window windows[max_pci_windows]{};
        u32               window_count = 0;

        /// RTAS argument structure, exactly as the firmware reads it:
        /// token, counts, then 16 argument cells.  Return values are written
        /// by RTAS over args[nargs...].
        struct rtas_args {
            u32 token;
            u32 nargs;
            u32 nret;
            u32 args[16];
        };

        struct rtas_config {
            u64  entry            = 0;
            u64  buid             = 0;
            u32  read_token       = 0;
            u32  write_token      = 0;
            u32  ddw_query_token  = 0;
            u32  ddw_create_token = 0;
            u32  ddw_remove_token = 0;
            u32  first_bus        = 0;
            u32  last_bus         = 0;
            bool ready            = false;
        };

        rtas_config    rtas{};
        core::spinlock rtas_lock;

        /// Shared argument block.  It must be reachable by the firmware's
        /// real-mode address arithmetic, so it lives in the identity-mapped
        /// kernel image rather than on a heap-backed stack; rtas_lock makes
        /// the single buffer safe.
        rtas_args call_args{};

        constexpr u32 rtas_max_args = sizeof(rtas_args::args) / sizeof(u32);

        /// Call one RTAS function.  Returns false when RTAS is not
        /// configured or the argument counts do not fit the structure.
        /// Serialized and interrupt-safe: RTAS is single-threaded firmware.
        bool rtas_call(u32 token, u32 nargs, u32 nret, const u32* in, u32* out) {
            if (!rtas.ready || token == 0 || nargs + nret > rtas_max_args || nret == 0)
                return false;

            {
                astia::arch::interrupt_spinlock_guard guard(rtas_lock);

                call_args = {};

                call_args.token = token;
                call_args.nargs = nargs;
                call_args.nret  = nret;

                for (u32 index = 0; index < nargs; ++index) {
                    call_args.args[index] = in[index];
                }

                // The instantiated firmware is position independent and
                // runs from its own stack; the entry takes the argument
                // block in r3 (and an unused base in r4).  It is called with
                // translation on because both the firmware image and this
                // argument block are identity mapped in the kernel address
                // space; the entry itself saves and restores MSR.
                using entry_fn = void (*)(rtas_args*, u64);
                const auto call =
                    reinterpret_cast<entry_fn>(static_cast<usz>(rtas.entry));

                call(&call_args, 0);

                for (u32 index = 0; index < nret; ++index) {
                    out[index] = call_args.args[nargs + index];
                }
            }

            return true;
        }

        /// BUID is a 64-bit address split over two 32-bit RTAS cells.
        u32 buid_high() {
            return static_cast<u32>(rtas.buid >> 32);
        }

        u32 buid_low() {
            return static_cast<u32>(rtas.buid);
        }

        /// PAPR config address: bus, device/function and the 4 KiB register
        /// window, with extended config bits 8..11 carried in bits 28..31.
        u32 config_address(pci_bdf address, u16 offset) {
            return (static_cast<u32>(address.bus) << 16) |
                   (static_cast<u32>(address.device) << 11) |
                   (static_cast<u32>(address.function) << 8) |
                   ((static_cast<u32>(offset) & 0xf00u) << 20) |
                   (static_cast<u32>(offset) & 0xffu);
        }

        bool address_reachable(pci_bdf address, u16 offset) {
            return rtas.ready && address.valid() && offset < 0x1000 &&
                   address.bus >= rtas.first_bus && address.bus <= rtas.last_bus;
        }

        constexpr bool add_overflow(u64 value, u64 delta) {
            return value > ~u64{0} - delta;
        }

        /// Translate a PCI address through the host-bridge windows.  Caller
        /// holds mmio_lock.  An address outside every window is refused so a
        /// BAR can never be mapped as if a PCI address were a CPU address.
        bool translate_pci(u64 address, u64 size, u64& cpu) {
            // A zero address is not a BAR: it would translate onto RAM at the
            // base of the first window.
            if (address == 0 || size == 0 || add_overflow(address, size))
                return false;

            for (u32 index = 0; index < window_count; ++index) {
                const ppc64::pci_window& window = windows[index];

                // Only the memory windows translate device BARs; the IO
                // window is programmed through config space, not MMIO.
                if ((window.flags & 0x03000000u) == 0x01000000u)
                    continue;

                if (address < window.pci_address)
                    continue;

                const u64 offset = address - window.pci_address;

                if (offset > window.size || size > window.size - offset)
                    continue;

                if (add_overflow(window.cpu_address, offset))
                    continue;

                cpu = window.cpu_address + offset;

                return true;
            }

            return false;
        }

        /// Lowest free virtual range in the window.  Caller holds mmio_lock.
        bool allocate_virtual(u64 mapped_bytes, u64& base) {
            u64 candidate = ppc64::mmio_window_base;

            bool moved = true;

            while (moved) {
                moved = false;

                for (const mmio_entry& entry : mappings) {
                    if (!entry.used)
                        continue;

                    if (candidate >= entry.virtual_base &&
                        candidate < entry.virtual_base + entry.mapped_bytes) {
                        candidate = entry.virtual_base + entry.mapped_bytes;
                        moved     = true;
                    }
                }
            }

            if (candidate > window_limit || mapped_bytes > window_limit - candidate)
                return false;

            base = candidate;

            return true;
        }

        /// Map one device range into the MMIO window.  Caller holds mmio_lock.
        bool map_locked(u64 physical, u64 size, u64& visible, u64& virtual_base) {
            visible      = 0;
            virtual_base = 0;

            if (size == 0 || add_overflow(physical, size))
                return false;

            const u64 offset        = physical & page_mask;
            const u64 physical_base = physical - offset;

            if (add_overflow(offset, size))
                return false;

            const u64 span = offset + size;

            if (add_overflow(span, page_mask))
                return false;

            const u64 mapped_bytes = (span + page_mask) & ~page_mask;

            if (mapped_bytes == 0 || add_overflow(physical_base, mapped_bytes))
                return false;

            mmio_entry* slot = nullptr;

            for (mmio_entry& entry : mappings) {
                if (entry.used &&
                    physical_base < entry.physical_base + entry.mapped_bytes &&
                    entry.physical_base < physical_base + mapped_bytes)
                    return false;

                if (!entry.used && slot == nullptr)
                    slot = &entry;
            }

            if (slot == nullptr)
                return false;

            if (!allocate_virtual(mapped_bytes, virtual_base))
                return false;

            auto* map = kernel_page_map();

            if (map == nullptr || !map->valid())
                return false;

            const page_flags flags = page_flags::present | page_flags::writable |
                                     page_flags::device | page_flags::no_execute;

            u64 mapped = 0;

            for (; mapped < mapped_bytes; mapped += page_bytes) {
                // The window recycles virtual addresses, so drop any stale
                // translation before installing the new one.
                page_map::invalidate(virtual_base + mapped);

                if (!map->map_4k(virtual_base + mapped, physical_base + mapped, flags))
                    break;
            }

            if (mapped != mapped_bytes) {
                for (u64 done = 0; done < mapped; done += page_bytes) {
                    if (map->unmap(virtual_base + done))
                        page_map::invalidate(virtual_base + done);
                }

                return false;
            }

            // Publish the extent in the generic MMIO ownership table so a
            // second consumer cannot hand out the same physical range.
            if (mmio_reserve_generic(physical_base, mapped_bytes, virtual_base) !=
                mmio_reserve_result::ok) {
                for (u64 done = 0; done < mapped_bytes; done += page_bytes) {
                    if (map->unmap(virtual_base + done))
                        page_map::invalidate(virtual_base + done);
                }

                return false;
            }

            *slot   = {physical_base,         virtual_base, mapped_bytes,
                       virtual_base + offset, size,         true};
            visible = slot->visible;

            return true;
        }

        /// Release a mapping by its visible address and requested length.
        /// Caller holds mmio_lock.
        bool unmap_locked(u64 visible, u64 size) {
            auto* map = kernel_page_map();

            for (mmio_entry& entry : mappings) {
                if (!entry.used || entry.visible != visible || entry.size != size)
                    continue;

                if (map != nullptr) {
                    for (u64 done = 0; done < entry.mapped_bytes; done += page_bytes) {
                        if (map->unmap(entry.virtual_base + done))
                            page_map::invalidate(entry.virtual_base + done);
                    }
                }

                (void) mmio_release_generic(entry.virtual_base, entry.mapped_bytes);

                entry = {};

                return true;
            }

            return false;
        }

        // --- DMA window (TCE table) -------------------------------------
        //
        // PAPR 3.2.2.2: the TCE table itself is owned by the hypervisor; the
        // OS fills it through H_PUT_TCE with the PE's LIOBN and an I/O bus
        // address.  A TCE is (real page address | page mapping and control),
        // with 0b11 = system address space, read/write.
        constexpr u32 h_put_tce_opcode = 0x20;
        constexpr u64 tce_read_write   = 0x3;

        /// First TCE is never handed out: I/O address 0 stays unmapped so a
        /// device cannot treat a zeroed descriptor field as a valid buffer.
        constexpr u64 reserved_tce_pages = 1;
        constexpr u32 max_dma_extents    = 128;

        struct dma_window_state {
            u32  liobn      = 0;
            u64  bus_base   = 0;
            u64  size       = 0;
            u32  page_shift = 12;
            u64  page_count = 0;
            bool ready      = false;
        };

        /// One live TCE range, in window pages relative to the window base.
        struct dma_extent {
            u64  first_page = 0;
            u64  pages      = 0;
            bool used       = false;
        };

        dma_window_state dma_window{};
        dma_extent       dma_extents[max_dma_extents]{};
        core::spinlock   dma_lock;

        u64 dma_page_bytes() {
            return 1ULL << dma_window.page_shift;
        }

        /// Rounds a buffer span up to whole I/O pages and returns the page
        /// count.  `offset` is the buffer's byte offset inside its first page.
        bool dma_span_pages(u64 offset, u64 size, u64& pages) {
            const u64 page_bytes = dma_page_bytes();

            if (size == 0 || offset > ~u64{0} - size)
                return false;

            const u64 span = offset + size;

            if (span > ~u64{0} - (page_bytes - 1))
                return false;

            pages = (span + page_bytes - 1) >> dma_window.page_shift;

            return pages != 0;
        }

        /// Lowest free run of `pages` in the window.  Caller holds dma_lock.
        bool find_free_pages(u64 pages, u64& first_page) {
            if (!dma_window.ready || pages == 0 ||
                pages > dma_window.page_count - reserved_tce_pages)
                return false;

            u64  candidate = reserved_tce_pages;
            bool moved     = true;

            while (moved) {
                moved = false;

                for (const dma_extent& extent : dma_extents) {
                    if (!extent.used)
                        continue;

                    // Overlap of the whole run, not just its first page: a
                    // short gap before a later extent must not be handed out.
                    const u64 extent_end = extent.first_page + extent.pages;

                    if (candidate < extent_end && extent.first_page < candidate + pages) {
                        candidate = extent_end;
                        moved     = true;
                    }
                }
            }

            if (candidate > dma_window.page_count ||
                pages > dma_window.page_count - candidate)
                return false;

            first_page = candidate;

            return true;
        }

        bool put_tce(u64 page, u64 tce) {
            return ppc64::hypercall(h_put_tce_opcode, dma_window.liobn,
                                    dma_window.bus_base + (page << dma_window.page_shift),
                                    tce) == 0;
        }

        bool map_dma_locked(u64 physical, u64 size, u64& bus_address) {
            const u64 page_bytes = dma_page_bytes();
            const u64 page_mask  = page_bytes - 1;

            if (!dma_window.ready || physical > ~u64{0} - size)
                return false;

            const u64 offset = physical & page_mask;
            const u64 base   = physical - offset;

            u64 pages = 0;

            if (!dma_span_pages(offset, size, pages))
                return false;

            u64 first_page = 0;

            if (!find_free_pages(pages, first_page))
                return false;

            dma_extent* slot = nullptr;

            for (dma_extent& extent : dma_extents) {
                if (!extent.used) {
                    slot = &extent;

                    break;
                }
            }

            if (slot == nullptr)
                return false;

            u64 programmed = 0;

            for (; programmed < pages; ++programmed) {
                if (!put_tce(first_page + programmed,
                             (base + programmed * page_bytes) | tce_read_write))
                    break;
            }

            if (programmed != pages) {
                for (u64 done = 0; done < programmed; ++done) {
                    (void) put_tce(first_page + done, 0);
                }

                return false;
            }

            // PAPR 14.5.4.2.2: the hcall does not make the TCE globally
            // visible; the OS must sync before it signals the device.
            asm volatile("sync" : : : "memory");

            *slot = {first_page, pages, true};

            bus_address =
                dma_window.bus_base + (first_page << dma_window.page_shift) + offset;

            return true;
        }

        void unmap_dma_locked(u64 bus_address, u64 size) {
            const u64 page_bytes = dma_page_bytes();
            const u64 page_mask  = page_bytes - 1;

            if (!dma_window.ready || bus_address < dma_window.bus_base)
                return;

            const u64 offset = bus_address & page_mask;
            const u64 base   = bus_address - offset;

            u64 pages = 0;

            if (!dma_span_pages(offset, size, pages))
                return;

            if (base < dma_window.bus_base)
                return;

            const u64 first_page = (base - dma_window.bus_base) >> dma_window.page_shift;

            for (dma_extent& extent : dma_extents) {
                if (!extent.used || extent.first_page != first_page ||
                    extent.pages != pages)
                    continue;

                for (u64 page = 0; page < pages; ++page) {
                    (void) put_tce(first_page + page, 0);
                }

                asm volatile("sync" : : : "memory");

                extent = {};

                return;
            }
        }
    } // namespace

    namespace ppc64 {
        bool set_pci_rtas(u64 entry, u32 read_token, u32 write_token, u64 buid,
                          u32 first_bus, u32 last_bus) {
            if (entry == 0 || read_token == 0 || write_token == 0 ||
                first_bus > last_bus || last_bus > 0xff)
                return false;

            rtas.entry       = entry;
            rtas.read_token  = read_token;
            rtas.write_token = write_token;
            rtas.buid        = buid;
            rtas.first_bus   = first_bus;
            rtas.last_bus    = last_bus;
            rtas.ready       = true;

            return true;
        }

        bool pci_rtas_configured() {
            return rtas.ready;
        }

        bool set_pci_windows(const pci_window* values, u32 count) {
            if (values == nullptr || count == 0)
                return false;

            astia::arch::interrupt_spinlock_guard guard(mmio_lock);

            window_count = 0;

            for (u32 index = 0; index < count && window_count < max_pci_windows;
                 ++index) {
                if (values[index].size == 0)
                    continue;

                windows[window_count++] = values[index];
            }

            return window_count != 0;
        }

        bool set_pci_dma_window(u32 liobn, u64 bus_base, u64 size, u32 page_shift) {
            if (size == 0 || page_shift < 12 || page_shift > 30)
                return false;

            const u64 page_bytes = 1ULL << page_shift;

            if ((bus_base & (page_bytes - 1)) != 0 || (size & (page_bytes - 1)) != 0)
                return false;

            astia::arch::interrupt_spinlock_guard guard(dma_lock);

            dma_window = {};

            for (dma_extent& extent : dma_extents) {
                extent = {};
            }

            dma_window.liobn      = liobn;
            dma_window.bus_base   = bus_base;
            dma_window.size       = size;
            dma_window.page_shift = page_shift;
            dma_window.page_count = size >> page_shift;
            dma_window.ready      = dma_window.page_count > reserved_tce_pages;

            return dma_window.ready;
        }

        bool pci_dma_window_map(u64 physical, u64 size, u64& bus_address) {
            astia::arch::interrupt_spinlock_guard guard(dma_lock);

            return map_dma_locked(physical, size, bus_address);
        }

        void pci_dma_window_unmap(u64 bus_address, u64 size) {
            astia::arch::interrupt_spinlock_guard guard(dma_lock);

            unmap_dma_locked(bus_address, size);
        }

        void set_pci_ddw_tokens(u32 query, u32 create, u32 remove) {
            rtas.ddw_query_token  = query;
            rtas.ddw_create_token = create;
            rtas.ddw_remove_token = remove;
        }

        bool pci_dma_query_window(pci_bdf address, dma_window_query& result) {
            result = {};

            if (!rtas.ready || rtas.ddw_query_token == 0 || !address.valid())
                return false;

            const u32 in[3] = {config_address(address, 0), buid_high(), buid_low()};
            u32       out[5]{};

            // Number Outputs 5 is the PAPR 2.7 form; the 6-output extension
            // (64-bit PE TCEs) needs ibm,ddw-extensions support we do not
            // require here.
            if (!rtas_call(rtas.ddw_query_token, 3, 5, in, out))
                return false;

            result.status            = out[0];
            result.windows_available = out[1];
            result.pe_tces           = out[2];
            result.io_page_sizes     = out[3];
            result.migration_capable = out[4];

            return result.status == 0;
        }
    } // namespace ppc64

    // The generic PCI core expects the raw host-order dword: on this
    // big-endian CPU the little-endian configuration dword arrives in a
    // big-endian RTAS cell, so it is byte-swapped here and hw::pci applies
    // the matching conversion.
    u32 pci_config_read32(pci_bdf address, u16 offset) {
        if (!address_reachable(address, offset) || (offset & 3u) != 0)
            return ~u32{0};

        const u32 in[4] = {config_address(address, offset), buid_high(), buid_low(), 4};
        u32       out[2]{};

        if (!rtas_call(rtas.read_token, 4, 2, in, out) || out[0] != 0)
            return ~u32{0};

        return __builtin_bswap32(out[1]);
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        if (!address_reachable(address, offset) || (offset & 3u) != 0)
            return;

        const u32 in[5] = {config_address(address, offset), buid_high(), buid_low(), 4,
                           __builtin_bswap32(value)};
        u32       out[1]{};

        (void) rtas_call(rtas.write_token, 5, 1, in, out);
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        const u16 aligned = static_cast<u16>(offset & ~3u);
        const u32 shift   = (3u - (offset & 3u)) * 8u;
        u32       raw     = pci_config_read32(address, aligned);

        raw = (raw & ~(0xffu << shift)) | (static_cast<u32>(value) << shift);

        pci_config_write32(address, aligned, raw);
    }

    bool pci_mmio_map(u64 physical, u64 size, bool prefetchable,
                      pci_mmio_mapping& mapping) {
        (void) prefetchable;

        mapping = {};

        u64 visible      = 0;
        u64 virtual_base = 0;

        {
            astia::arch::interrupt_spinlock_guard guard(mmio_lock);

            u64 cpu_address = 0;

            if (!translate_pci(physical, size, cpu_address))
                return false;

            if (!map_locked(cpu_address, size, visible, virtual_base))
                return false;
        }

        mapping = {physical, visible, virtual_base, size};

        return true;
    }

    void pci_mmio_unmap(u64 virtual_address, u64 size) {
        astia::arch::interrupt_spinlock_guard guard(mmio_lock);

        (void) unmap_locked(virtual_address, size);
    }
} // namespace astia::arch
