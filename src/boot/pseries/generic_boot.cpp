#include <astia/arch/ppc64/exception.hpp>
#include <astia/arch/ppc64/mmu.hpp>
#include <astia/arch/ppc64/page_map.hpp>
#include <astia/arch/ppc64/timer.hpp>
#include <astia/common.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/memory_map.hpp>

#include "arch/ppc64/console.hpp"
#include "boot_handoff.hpp"
#include "fdt.hpp"
#include "handoff.hpp"

extern "C" char __image_start[];
extern "C" char __image_end[];

extern "C" void kmain_entry(void* start_info);

namespace {
    using astia::u32;
    using astia::u64;
    using astia::boot::pseries::boot_info;
    using astia::boot::pseries::console_kind;
    using astia::boot::pseries::device_tree;
    using astia::boot::pseries::handoff;
    using astia::plat::pseries::console;

    constexpr u32 dtb_buffer_size = 1024 * 1024;

    alignas(4096) astia::u8 dtb_buffer[dtb_buffer_size];
    alignas(4096) astia::u8 rtas_buffer[16 * 1024];

    [[noreturn]] void halt() {
        while (true) {
            asm volatile("or 1,1,1");
        }
    }

    console make_console(const boot_info& info) {
        if (info.console.kind == console_kind::uart16550)
            return console{info.console.base, info.console.reg_shift,
                           info.console.reg_io_width, info.console.clock_frequency};

        return console{info.console.termno};
    }

    void report_fatal(const astia::arch::ppc64::exception_state& state) {
        const console output{0};

        output.write_line("");
        output.write_line("ASTIA PPC64 PSERIES GENERIC: EXCEPTION FATAL");
        output.write("exception: vector=0x");
        output.write_hex(state.vector, 4);
        output.write(" srr0=0x");
        output.write_hex(state.srr0, 16);
        output.write(" srr1=0x");
        output.write_hex(state.srr1, 16);
        output.write_line("");
        output.write("exception: dar=0x");
        output.write_hex(state.dar, 16);
        output.write(" dsisr=0x");
        output.write_hex(state.dsisr, 16);
        output.write(" msr=0x");
        output.write_hex(state.msr, 16);
        output.write_line("");
        output.write("exception: lr=0x");
        output.write_hex(state.lr, 16);
        output.write(" sp=0x");
        output.write_hex(state.sp, 16);
        output.write_line("");

        if (state.srr0 < 0x400000) {
            const auto* code = reinterpret_cast<const volatile u32*>(state.srr0);

            for (u32 word = 0; word < 8; ++word) {
                output.write("  code[");
                output.write_hex(word, 2);
                output.write("]=0x");
                output.write_hex(code[word], 8);
                output.write_line("");
            }
        }

        if (state.frame != 0) {
            static const char* const slot_names[] = {
                "r0",  "r3", "r4",  "r5", "r6",  "r7", "r8",  "r9", "r10",  "r11",
                "r12", "lr", "ctr", "r1", "xer", "cr", "rep", "r2", "srr0", "srr1",
            };
            const auto* slots = reinterpret_cast<const volatile u64*>(state.frame);

            for (u32 index = 0; index < 20; ++index) {
                output.write("  ");
                output.write(slot_names[index]);
                output.write("=0x");
                output.write_hex(slots[12 + index], 16);
                output.write_line("");
            }
        }

        // Backchain walk: each frame starts with the caller's SP and keeps
        // its return address in the ELFv2 linkage area at +16.  This runs in
        // real mode, so the address must be one the hardware can read
        // without translation: only a kernel-mode frame (a user SP is
        // translated) that is aligned and below the PCI MMIO window.
        constexpr u64 msr_pr_bit = 0x4000;
        constexpr u64 mmio_base  = 0x80000000ull;

        const bool walkable = (state.srr1 & msr_pr_bit) == 0 && (state.sp & 7) == 0 &&
                              state.sp >= 0x1000 && state.sp < mmio_base;

        if (!walkable) {
            output.write_line("  backchain: not walked (unreadable real-mode frame)");

            return;
        }

        u64 frame = state.sp;

        for (u32 depth = 0; depth < 8 && frame != 0; ++depth) {
            const auto* words = reinterpret_cast<const volatile u64*>(frame);

            output.write("  frame[");
            output.write_hex(depth, 2);
            output.write("] sp=0x");
            output.write_hex(frame, 16);
            output.write(" lr=0x");
            output.write_hex(words[2], 16);
            output.write_line("");

            const u64 next = words[0];
            if (next <= frame)
                break;

            frame = next;
        }
    }

    [[noreturn]] void fail(const console& output, const char* reason) {
        output.write("reason: ");
        output.write_line(reason);
        output.write_line("ASTIA PPC64 PSERIES GENERIC: FAIL");
        halt();
    }
} // namespace

// Generic-kernel ppc64 entry from arch/ppc64/start.S: acquire the device
// tree, establish the identity map the hash page map extends, publish the
// boot information and enter the generic kernel.
extern "C" [[noreturn]] void astia_ppc64_early_main(u64 handoff_r3, u64 handoff_r4,
                                                    u64 handoff_r5, u64 handoff_r6,
                                                    u64 handoff_r7) {
    console output{0};

    (void) output.probe();

    output.write_line("");
    output.write_line("ASTIA PPC64 PSERIES GENERIC: EARLY STAGE");

    // The firmware hands off in 32-bit mode and start.S switches to 64-bit.
    // If MSR[SF] stayed clear, every kernel address above 4 GiB (the PCI
    // MMIO window) silently aliases to its low 32 bits, so refuse to run.
    if ((astia::arch::ppc64::read_msr() & (u64{1} << 63)) == 0)
        fail(output, "entry did not enter 64-bit mode (MSR[SF])");

    const handoff registers{handoff_r3, handoff_r4, handoff_r5, handoff_r6, handoff_r7};
    device_tree   tree{};

    if (!astia::boot::pseries::fetch_device_tree(registers, dtb_buffer, dtb_buffer_size,
                                                 tree))
        fail(output, "device tree not found in the handoff or the client interface");

    boot_info  info{};
    const auto parse_error = astia::boot::pseries::parse(tree.blob, tree.size, info);

    if (parse_error != astia::boot::pseries::error::none)
        fail(output, "pseries device-tree interpretation failed");

    if (tree.source == astia::boot::pseries::dtb_source::client_interface &&
        info.initrd_end <= info.initrd_start) {
        // SLOF's client handoff can put the initrd bounds in r3/r4, but they
        // are not reliable (r3 may be the DTB).  Prefer the /chosen values
        // parsed above and use the registers only as a sane fallback.
        info.initrd_start = handoff_r3;
        info.initrd_end   = handoff_r4;
    }

    console resolved = make_console(info);

    if (!resolved.probe())
        fail(output, "the resolved console is not usable");

    resolved.write("dtb: source=");
    resolved.write_line(tree.source == astia::boot::pseries::dtb_source::client_interface
                            ? "of-client-interface"
                            : "handoff-register");
    resolved.write("dtb: address=0x");
    resolved.write_hex(reinterpret_cast<u64>(tree.blob), 16);
    resolved.write(" size=0x");
    resolved.write_hex(tree.size, 8);
    resolved.write_line("");

    for (u32 index = 0; index < info.pci_node_count; ++index) {
        const astia::boot::pseries::boot_info::pci_node& node = info.pci_nodes[index];

        resolved.write("pci: ");
        resolved.write(node.path);
        resolved.write(" reglen=0x");
        resolved.write_hex(node.reg_length, 8);
        resolved.write(" cells=0x");
        resolved.write_hex(node.cells[0], 8);
        resolved.write(":0x");
        resolved.write_hex(node.cells[1], 8);
        resolved.write(":0x");
        resolved.write_hex(node.cells[2], 8);
        resolved.write(":0x");
        resolved.write_hex(node.cells[3], 8);
        resolved.write(" bus=");
        resolved.write_hex(node.bus_first, 4);
        resolved.write("..");
        resolved.write_hex(node.bus_last, 4);
        resolved.write_line("");

        for (u32 range = 0; range < node.range_count; ++range) {
            resolved.write("pci: range flags=0x");
            resolved.write_hex(node.ranges[range].flags, 8);
            resolved.write(" pci=0x");
            resolved.write_hex(node.ranges[range].pci_address, 16);
            resolved.write(" cpu=0x");
            resolved.write_hex(node.ranges[range].cpu_address, 16);
            resolved.write(" size=0x");
            resolved.write_hex(node.ranges[range].size, 16);
            resolved.write_line("");
        }
    }

    if (!astia::boot::pseries::instantiate_rtas(registers, rtas_buffer,
                                                sizeof rtas_buffer, info.rtas_size,
                                                info.rtas_base, info.rtas_entry))
        resolved.write_line("rtas: instantiate failed");

    resolved.write("rtas: base=0x");
    resolved.write_hex(info.rtas_base, 16);
    resolved.write(" entry=0x");
    resolved.write_hex(info.rtas_entry, 16);
    resolved.write(" size=0x");
    resolved.write_hex(info.rtas_size, 8);
    resolved.write(" read-token=0x");
    resolved.write_hex(info.rtas_read_pci_config_token, 8);
    resolved.write(" write-token=0x");
    resolved.write_hex(info.rtas_write_pci_config_token, 8);
    resolved.write_line("");

    if (info.htab_shift < astia::arch::ppc64::min_htab_shift ||
        info.htab_shift > astia::arch::ppc64::max_htab_shift)
        fail(resolved, "device-tree ibm,pft-size is out of range");

    astia::arch::ppc64::set_timebase_frequency(info.timebase_frequency);

    const u64 image_end = reinterpret_cast<u64>(__image_end);
    u64       map_end   = (image_end + 0xfff) & ~0xfffULL;

    // The generic frame allocator places its metadata in usable RAM and writes
    // it before any page map exists, so the whole bounded usable window has to
    // be identity mapped, not just the image.  Frames above this window are
    // reached through the high-half direct map.
    if (map_end < astia::arch::ppc64::early_identity_bytes)
        map_end = astia::arch::ppc64::early_identity_bytes;

    if (map_end > astia::arch::ppc64::early_identity_bytes)
        fail(resolved, "identity map exceeds the bounded 64 MiB window");

    astia::arch::ppc64::identity_map identity{};

    const auto mmu_error =
        astia::arch::ppc64::map_identity(0, map_end, info.htab_shift, identity);

    if (mmu_error != astia::arch::ppc64::mmu_error::none)
        fail(resolved, "identity mapping failed");

    astia::arch::ppc64::enable_translation();

    resolved.write_line("ASTIA PPC64 PSERIES GENERIC: MMU ON");

    astia::arch::ppc64::configure_hash_mmu(info.htab_shift);

    if (!astia::arch::ppc64::initialize_kernel_page_map())
        fail(resolved, "kernel page map initialization failed");

    resolved.write_line("ASTIA PPC64 PSERIES GENERIC: PAGE MAP READY");

    astia::arch::ppc64::set_fatal_reporter(report_fatal);
    astia::arch::ppc64::install_exception_vectors();

    resolved.write_line("ASTIA PPC64 PSERIES GENERIC: EXCEPTION VECTORS READY");

    astia::boot::pseries::platform_information() = info;

    if (!astia::boot::pseries::fill_boot_info(
            info, astia::boot::pseries::published_boot_info()))
        fail(resolved, "generic boot_info translation failed");

    // The early identity map stops at 64 MiB, but the frame allocator is
    // given every usable region.  Give it a high-half direct map whose hash
    // entries are inserted when a run is handed out, so RAM above the
    // identity window is usable instead of being silently dropped.
    {
        auto& published = astia::boot::pseries::published_boot_info().memory;

        u64 usable_top = 0;

        if (!astia::mm::usable_top(published, usable_top))
            fail(resolved, "usable memory top overflows the address space");

        const u64 covered = astia::arch::ppc64::prepare_direct_map(published, usable_top);
        if (covered < usable_top) {
            resolved.write_line(
                "ppc64: WARNING direct map does not cover all usable memory");
            published.clip(covered);
        }

        astia::mm::kernel_frames().configure_access(
            astia::arch::ppc64::direct_map_access,
            astia::arch::ppc64::direct_map_physical);
        astia::mm::kernel_frames().configure_mapper(
            astia::arch::ppc64::direct_map_map_range);

        // Loader-owned ranges are read linearly through to_virt() but never
        // pass through the frame allocator, so map them here.  The firmware
        // may describe them as reserved, hence the boot-range entry point.
        {
            const auto& boot = astia::boot::pseries::published_boot_info();

            bool mapped = astia::arch::ppc64::direct_map_map_boot_range(
                              boot.initrd.paddr, boot.initrd.size) &&
                          astia::arch::ppc64::direct_map_map_boot_range(
                              boot.boot_data.paddr, boot.boot_data.size);

            for (astia::usz index = 0; index < boot.module_count; ++index) {
                mapped =
                    mapped && astia::arch::ppc64::direct_map_map_boot_range(
                                  boot.modules[index].paddr, boot.modules[index].size);
            }

            if (!mapped)
                fail(resolved, "loader data does not fit the ppc64 direct map");
        }

        resolved.write("ppc64: direct map base=0x");
        resolved.write_hex(astia::arch::ppc64::direct_map_base, 16);
        resolved.write(" covered=0x");
        resolved.write_hex(covered, 16);
        resolved.write_line("");
    }

    resolved.write_line("ASTIA PPC64 PSERIES GENERIC: ENTERING KMAIN");

    kmain_entry(nullptr);

    halt();
}
