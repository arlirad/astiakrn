#include "malta_pic.hpp"

namespace astia::plat::mips_malta::pic {
    namespace {
        // GT64120 ISA I/O window (physical 0x18000000) through KSEG1.
        constexpr u64 isa_io_base = 0xb8000000ull;
        // GT64120 PCI interrupt acknowledge register through KSEG1.
        constexpr u64 pci_iack = 0xbbe00c34ull;

        constexpr u16 master_command = 0x20;
        constexpr u16 master_data    = 0x21;
        constexpr u16 slave_command  = 0xa0;
        constexpr u16 slave_data     = 0xa1;
        constexpr u16 master_elcr    = 0x4d0;
        constexpr u16 slave_elcr     = 0x4d1;

        constexpr u8 icw1_init_icw4   = 0x11;
        constexpr u8 icw3_cascade     = 0x04; // Slave on master IRQ2.
        constexpr u8 icw3_slave_id    = 0x02;
        constexpr u8 icw4_8086        = 0x01;
        constexpr u8 all_masked       = 0xff;
        constexpr u8 end_of_interrupt = 0x20;

        u8 read8(u16 port) {
            return *reinterpret_cast<volatile u8*>(isa_io_base + port);
        }

        void write8(u16 port, u8 value) {
            *reinterpret_cast<volatile u8*>(isa_io_base + port) = value;
        }

        u16 data_port(u8 irq) {
            return irq < 8 ? master_data : slave_data;
        }

        u8 irq_bit(u8 irq) {
            return static_cast<u8>(1u << (irq & 7u));
        }
    } // namespace

    void remap() {
        write8(master_command, icw1_init_icw4);
        write8(slave_command, icw1_init_icw4);
        write8(master_data, static_cast<u8>(irq_base));
        write8(slave_data, static_cast<u8>(irq_base + 8));
        write8(master_data, icw3_cascade);
        write8(slave_data, icw3_slave_id);
        write8(master_data, icw4_8086);
        write8(slave_data, icw4_8086);
        write8(master_data, all_masked);
        write8(slave_data, all_masked);
    }

    void mask(u8 irq) {
        write8(data_port(irq), static_cast<u8>(read8(data_port(irq)) | irq_bit(irq)));

        // The slave reaches the CPU only through the master cascade (IRQ2):
        // mask it once every slave line is masked.
        if (irq >= 8 && read8(slave_data) == 0xff)
            write8(master_data, static_cast<u8>(read8(master_data) | 0x04));
    }

    void unmask(u8 irq) {
        write8(data_port(irq), static_cast<u8>(read8(data_port(irq)) & ~irq_bit(irq)));

        if (irq >= 8)
            write8(master_data, static_cast<u8>(read8(master_data) & ~0x04));
    }

    u32 acknowledge() {
        // The GT register follows the big-endian GT byte order: swap it back
        // to the 8259 vector.
        const u32 raw = *reinterpret_cast<volatile u32*>(pci_iack);

        return __builtin_bswap32(raw) & 0xffu;
    }

    void eoi(u32 vector) {
        if (vector >= static_cast<u32>(irq_base) + 8)
            write8(slave_command, end_of_interrupt);

        write8(master_command, end_of_interrupt);
    }

    void set_level_triggered(u8 irq, bool level) {
        const u16 port = irq < 8 ? master_elcr : slave_elcr;
        const u8  bit  = irq_bit(irq);
        const u8  old  = read8(port);

        write8(port, static_cast<u8>(level ? old | bit : old & ~bit));
    }
} // namespace astia::plat::mips_malta::pic
