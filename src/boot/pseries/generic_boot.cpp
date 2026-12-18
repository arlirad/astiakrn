#include <astia/mm/heap.hpp>
#include <astia/arch/ppc64/exception.hpp>
#include <astia/arch/ppc64/mmu.hpp>
#include <astia/arch/ppc64/page_map.hpp>
#include <astia/arch/ppc64/timer.hpp>
#include <astia/common.hpp>

#include "boot_handoff.hpp"
#include "console.hpp"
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

    constexpr u32 dtb_buffer_size    = 1024 * 1024;
    constexpr u64 identity_bytes     = 64 * 1024 * 1024;
    constexpr u64 max_identity_bytes = identity_bytes;

    alignas(4096) astia::u8 dtb_buffer[dtb_buffer_size];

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
        output.write(" r3=0x");
        output.write_hex(astia::arch::ppc64::astia_ppc64_dsi_r3, 16);
        output.write_line("");

        u32 count = 0;

        const auto* records = astia::mm::heap::large_alloc_log(count);
        const u32   shown =
            count < astia::mm::heap::large_alloc_log_capacity
                ? count
                : astia::mm::heap::large_alloc_log_capacity;

        for (astia::u32 i = 0; i < shown; ++i) {
            const auto& record =
                records[(count - shown + i) % astia::mm::heap::large_alloc_log_capacity];

            output.write("heap alloc: addr=0x");
            output.write_hex(record.address, 16);
            output.write(" need=0x");
            output.write_hex(record.requested, 8);
            output.write(" block=0x");
            output.write_hex(record.block_size, 8);
            output.write(" begin=0x");
            output.write_hex(record.window_begin, 16);
            output.write(" end=0x");
            output.write_hex(record.window_end, 16);
            output.write(" hdr=0x");
            output.write_hex(record.header, 16);
            output.write(" next=0x");
            output.write_hex(record.next, 16);
            output.write(" prev=0x");
            output.write_hex(record.prev, 16);
            output.write_line("");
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

    if (info.htab_shift < astia::arch::ppc64::min_htab_shift ||
        info.htab_shift > astia::arch::ppc64::max_htab_shift)
        fail(resolved, "device-tree ibm,pft-size is out of range");

    astia::arch::ppc64::set_timebase_frequency(info.timebase_frequency);

    const u64 image_end = reinterpret_cast<u64>(__image_end);
    u64       map_end   = (image_end + 0xfff) & ~0xfffULL;

    // The generic frame allocator places its metadata in usable RAM and writes
    // it before any page map exists, so the whole bounded usable window has to
    // be identity mapped, not just the image.
    if (map_end < identity_bytes)
        map_end = identity_bytes;

    if (map_end > max_identity_bytes)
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

    resolved.write_line("ASTIA PPC64 PSERIES GENERIC: ENTERING KMAIN");

    kmain_entry(nullptr);

    halt();
}
