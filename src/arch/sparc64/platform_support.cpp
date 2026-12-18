// SPARC64 platform support for the generic kernel: panic reporting, the
// (not yet implemented) Sabre PCI config access and the debug exit hook.

#include <astia/arch/pci_config.hpp>
#include <astia/arch/platform.hpp>
#include <astia/common.hpp>
#include <astia/dbg/panic_report.hpp>
#include <astia/log.hpp>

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

    // The Sabre config space is not mapped yet: an absent function reads as
    // all ones and writes are dropped.  PCI enumeration fails closed until
    // the host bridge driver lands.
    u32 pci_config_read32(pci_bdf address, u16 offset) {
        (void) address;
        (void) offset;

        return 0xffffffffu;
    }

    void pci_config_write32(pci_bdf address, u16 offset, u32 value) {
        (void) address;
        (void) offset;
        (void) value;
    }

    void pci_config_write8(pci_bdf address, u16 offset, u8 value) {
        (void) address;
        (void) offset;
        (void) value;
    }
} // namespace astia::arch
