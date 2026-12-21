// SPARC64 platform support for the generic kernel: panic reporting, the
// (not yet implemented) Sabre PCI config access and the debug exit hook.

#include <astia/arch/pci_config.hpp>
#include <astia/arch/platform.hpp>
#include <astia/common.hpp>
#include <astia/dbg/panic_report.hpp>
#include <astia/log.hpp>

#include "board.hpp"

namespace astia::arch {
    namespace {
        struct line {
            char text[256];
            u32  length = 0;

            void add(const char* value) {
                for (u32 index = 0; value[index] != '\0'; ++index) {
                    add(value[index]);
                }
            }

            void add(char value) {
                if (length + 1 < sizeof text)
                    text[length++] = value;
            }

            void add_hex(u64 value) {
                add("0x");

                for (u32 index = 0; index < 16; ++index) {
                    const u32 digit =
                        static_cast<u32>((value >> ((15 - index) * 4)) & 0xfu);

                    add(static_cast<char>(digit < 10 ? '0' + digit : 'a' + digit - 10));
                }
            }
        };
    } // namespace

    const char* panic_arch_name() {
        return "sparc64";
    }

    u64 panic_address_space_root() {
        u64 address = 0x28; // D-MMU TSB register
        u64 value   = 0;

        __asm__ volatile("ldxa [%1] 0x58, %0" : "=r"(value) : "r"(address));

        return value;
    }

    void panic_report_registers(dbg::sink_fn sink, void* context, const void*) {
        u64 tpc    = 0;
        u64 tnpc   = 0;
        u64 tstate = 0;

        __asm__ volatile("rdpr %%tpc, %0" : "=r"(tpc));
        __asm__ volatile("rdpr %%tnpc, %0" : "=r"(tnpc));
        __asm__ volatile("rdpr %%tstate, %0" : "=r"(tstate));

        line out{};

        out.add("[PANIC] sparc64 tpc=");
        out.add_hex(tpc);
        out.add(" tnpc=");
        out.add_hex(tnpc);
        out.add(" tstate=");
        out.add_hex(tstate);
        out.add(" tsb=");
        out.add_hex(panic_address_space_root());

        sink(context, out.text, out.length);
    }

    namespace platform {
        void debug_exit(u32 status) {
            (void) status;

            // A panic before the process layer has a console stream only
            // buffers its record; flush it so the message reaches the
            // registered console backend.
            astia::log::flush();

            // QEMU's sun4u has no debug-exit device; park forever.
            while (true) {
                __asm__ volatile("rd %%tick, %%g0" : : : "memory");
            }
        }
    } // namespace platform

    // The Sabre config space is a direct memory-mapped window at
    // sabre_pci_config_base: offset = (bus << 16) | (devfn << 8) | register,
    // with no enable bit.  The window is little-endian PCI data on a
    // big-endian CPU, so dword accesses are byte-swapped and byte accesses
    // are not.  Reach it through the physical bypass ASI, like the ebus UART:
    // no MMU mapping is needed for config space.
    namespace {
        constexpr u32 pci_bypass_asi = 0x15;

        u32 pci_read32(u64 address) {
            u32 value = 0;

            __asm__ volatile("lduwa [%1] %2, %0"
                             : "=r"(value)
                             : "r"(address), "i"(pci_bypass_asi)
                             : "memory");

            return value;
        }

        void pci_write32(u64 address, u32 value) {
            __asm__ volatile("stwa %0, [%1] %2"
                             :
                             : "r"(value), "r"(address), "i"(pci_bypass_asi)
                             : "memory");
        }

        void pci_write8(u64 address, u8 value) {
            __asm__ volatile("stba %0, [%1] %2"
                             :
                             : "r"(value), "r"(address), "i"(pci_bypass_asi)
                             : "memory");
        }

        u64 pci_config_address(pci_bdf address, u16 offset) {
            return astia::plat::sparc64_sun4u::sabre_pci_config_base |
                   (static_cast<u64>(address.bus) << 16) |
                   (static_cast<u64>(address.device) << 11) |
                   (static_cast<u64>(address.function) << 8) |
                   (static_cast<u64>(offset) & 0xffu);
        }
    } // namespace

    u32 pci_config_read32(pci_bdf address, u16 offset) {
        // Sabre has no PCIe extended configuration space: one 256-byte header
        // per function.  Aliasing offset 0x100 to 0 would return garbage.
        if (!address.valid() || offset >= 0x100)
            return 0xffffffffu;

        // The ASI physical-bypass load already returns the PCI register in
        // its natural little-endian value (vendor in the low half); swapping
        // again byte-reverses every ID and class field.
        return pci_read32(pci_config_address(address, offset));
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        if (!address.valid() || offset >= 0x100)
            return;

        // Symmetric with the read: the ASI access carries the register value
        // unchanged.
        pci_write32(pci_config_address(address, offset), value);
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        if (!address.valid() || offset >= 0x100)
            return;

        pci_write8(pci_config_address(address, offset), value);
    }
} // namespace astia::arch
