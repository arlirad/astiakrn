#pragma once

#include <astia/arch/pci_intx.hpp>
#include <astia/common.hpp>

// Typed handoff produced by the ARMv7 `virt` device-tree parser.  Only the
// fields the early-boot stage consumes are represented; the parser validates
// the untrusted blob before anything here is filled in.
namespace astia::boot::armv7::virt {
    constexpr u32 console_path_capacity = 128;
    constexpr u32 cmdline_capacity      = 256;
    /// /chosen/rng-seed is 32 bytes on QEMU virt; keep the whole property.
    constexpr u32 rng_seed_capacity  = 32;
    constexpr usz max_memory_regions = 8;
    /// GICv2 has eight CPU interfaces, so eight CPUs is the hardware limit.
    constexpr u32 max_cpus = 8;

    struct address_range {
        u64 base = 0;
        u64 size = 0;
    };

    struct cpu_info {
        /// MPIDR value from the CPU node's `reg`; also the PSCI target.  The
        /// GICv2 CPU-interface number is its Aff0 field on this machine.
        u32 mpidr = 0;
    };

    struct psci_info {
        bool present = false;
        /// True for the SMC conduit, false for HVC.
        bool smc = false;
        /// `cpu_on` function ID from /psci, defaulting to PSCI 0.1/0.2
        /// 32-bit CPU_ON when the firmware omits it.
        u32 cpu_on_function = 0x84000003;
    };

    struct boot_info {
        address_range memory[max_memory_regions]{};
        usz           memory_count = 0;

        address_range initrd{};

        address_range console{};
        /// GIC INTID of the console's interrupt (0 when the tree carries no
        /// routable specifier): the serial receive line.  Only a shared SPI
        /// (type 0) whose effective interrupt-parent is the GIC resolves;
        /// local PPIs and a foreign parent leave it 0.
        u32           console_irq = 0;
        address_range gic_distributor{};
        address_range gic_cpu_interface{};
        /// PL031 real-time clock (0 when the machine has none).
        address_range rtc{};

        /// /chosen/rng-seed: loader-provided random bytes, consumed once by
        /// the ARMv7 entropy source.  Zero length when the tree has none.
        u8  rng_seed[rng_seed_capacity]{};
        u32 rng_seed_length = 0;

        cpu_info  cpus[max_cpus]{};
        u32       cpu_count = 0;
        psci_info psci{};

        // PCIe host bridge (pci-host-ecam-generic): configuration space
        // through the ECAM window, plus the 32-bit MMIO window BARs land in.
        address_range pci_ecam{};
        address_range pci_mmio{};
        u8            pci_bus_start = 0;
        u8            pci_bus_end   = 0;
        bool          pci_present   = false;
        // Legacy INTx pin routing translated from the host bridge
        // interrupt-map (INTA..INTD -> GIC SPI).
        astia::arch::pci_intx_table pci_intx{};

        u32  dtb_size = 0;
        char console_path[console_path_capacity]{};
        char cmdline[cmdline_capacity]{};
    };
} // namespace astia::boot::armv7::virt
