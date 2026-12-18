#include <astia/mm/heap.hpp>
#include <astia/arch/ppc64/exception.hpp>
#include <astia/arch/ppc64/mmu.hpp>
#include <astia/arch/ppc64/timer.hpp>
#include <astia/common.hpp>

#include "console.hpp"
#include "fdt.hpp"
#include "handoff.hpp"

extern "C" char __image_start[];
extern "C" char __image_end[];

// ppc64 pseries bring-up.  Milestones so far: the SLOF handoff, the PAPR
// virtual terminal, the device-tree acquisition (r3 or the OF client
// interface) and the pseries interpretation of the shared FDT walker.

namespace {
    using astia::u32;
    using astia::u64;
    using astia::boot::pseries::boot_info;
    using astia::boot::pseries::console_kind;
    using astia::boot::pseries::device_tree;
    using astia::boot::pseries::dtb_source;
    using astia::boot::pseries::error;
    using astia::boot::pseries::handoff;
    using astia::plat::pseries::console;

    constexpr astia::u32 dtb_buffer_size = 1024 * 1024;

    // The firmware-provided device tree is copied here by "fdt-fetch".  A raw
    // byte array has no constructor, so this stays in .bss without a dynamic
    // initializer.
    alignas(4096) astia::u8 dtb_buffer[dtb_buffer_size];

    [[noreturn]] void halt() {
        while (true) {
            // HMT_LOW: park the thread at low priority.  The smoke runner
            // treats the QEMU timeout as the expected exit after the final
            // marker.
            asm volatile("or 1,1,1");
        }
    }

    void field(const console& output, const char* name, u64 value, u32 digits) {
        output.write(name);
        output.write("0x");
        output.write_hex(value, digits);
    }

    void line_field(const console& output, const char* name, u64 value, u32 digits) {
        field(output, name, value, digits);
        output.write_line("");
    }

    const char* source_name(dtb_source source) {
        switch (source) {
        case dtb_source::handoff_register:
            return "handoff-register";
        case dtb_source::client_interface:
            return "of-client-interface";
        }

        return "unknown";
    }

    const char* console_name(console_kind kind) {
        switch (kind) {
        case console_kind::none:
            return "none";
        case console_kind::hvterm:
            return "hvterm";
        case console_kind::uart16550:
            return "ns16550";
        }

        return "unknown";
    }

    [[noreturn]] void fail(const console& output, const char* reason) {
        output.write("reason: ");
        output.write_line(reason);
        output.write_line("ASTIA PPC64 PSERIES BOOT: FAIL");
        halt();
    }

    u64 asm_read_dec() {
        u64 value = 0;

        asm volatile("mfdec %0" : "=r"(value));

        return value;
    }

    void report_fatal(const astia::arch::ppc64::exception_state& state) {
        const console output{0};

        output.write_line("");
        output.write_line("ASTIA PPC64 PSERIES BOOT: EXCEPTION FATAL");
        field(output, "exception: vector=", state.vector, 4);
        field(output, " srr0=", state.srr0, 16);
        field(output, " srr1=", state.srr1, 16);
        output.write_line("");
        field(output, "exception: dar=", state.dar, 16);
        field(output, " dsisr=", state.dsisr, 16);
        field(output, " msr=", state.msr, 16);
        field(output, " r3=", astia::arch::ppc64::astia_ppc64_dsi_r3, 16);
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
} // namespace

extern "C" [[noreturn]] void astia_ppc64_early_main(u64 handoff_r3, u64 handoff_r4,
                                                    u64 handoff_r5, u64 handoff_r6,
                                                    u64 handoff_r7) {
    console output{0};

    output.write_line("");
    output.write_line("ASTIA PPC64 PSERIES BOOT: EARLY STAGE");
    output.write("handoff: r3=0x");
    output.write_hex(handoff_r3, 16);
    output.write(" r4=0x");
    output.write_hex(handoff_r4, 16);
    output.write(" r5=0x");
    output.write_hex(handoff_r5, 16);
    output.write(" r6=0x");
    output.write_hex(handoff_r6, 16);
    output.write(" r7=0x");
    output.write_hex(handoff_r7, 16);
    output.write_line("");

    const handoff registers{handoff_r3, handoff_r4, handoff_r5, handoff_r6, handoff_r7};

    device_tree tree{};

    if (!astia::boot::pseries::fetch_device_tree(registers, dtb_buffer, dtb_buffer_size,
                                                 tree))
        fail(output, "device tree not found in the handoff or the client interface");

    output.write("dtb: source=");
    output.write_line(source_name(tree.source));
    field(output, "dtb: address=", reinterpret_cast<astia::usz>(tree.blob), 16);
    field(output, " size=", tree.size, 8);
    output.write_line("");

    boot_info   info{};
    const error parse_error = astia::boot::pseries::parse(tree.blob, tree.size, info);

    if (parse_error != error::none) {
        output.write("dtb: error=");
        output.write_line(astia::boot::pseries::describe(parse_error));
        fail(output, "pseries device-tree interpretation failed");
    }

    for (astia::u32 index = 0; index < info.memory_count; ++index) {
        field(output, "memory: base=", info.memory[index].base, 16);
        field(output, " size=", info.memory[index].size, 16);
        output.write_line("");
    }

    if (info.stdout_path[0] != '\0') {
        output.write("chosen: stdout-path=");
        output.write_line(info.stdout_path);
    }

    output.write("console: kind=");
    output.write(console_name(info.console.kind));
    field(output, " base=", info.console.base, 16);
    field(output, " size=", info.console.size, 8);
    field(output, " termno=", info.console.termno, 16);
    field(output, " reg-shift=", info.console.reg_shift, 1);
    field(output, " reg-io-width=", info.console.reg_io_width, 1);
    output.write_line("");

    const u64 requested_termno =
        info.console.kind == console_kind::hvterm ? info.console.termno : 0;

    console resolved{requested_termno};

    if (info.console.kind == console_kind::uart16550) {
        resolved = console{info.console.base, info.console.reg_shift,
                           info.console.reg_io_width, info.console.clock_frequency};

        field(output, "console: uart-clock=", info.console.clock_frequency, 8);
        field(output, " uart-lsr=", resolved.line_status(), 8);
        output.write_line("");
    }

    if (!resolved.probe())
        fail(output, "the resolved console is not usable");

    field(output, "console: requested-termno=", requested_termno, 16);
    field(output, " active-termno=", resolved.termno(), 16);
    field(output, " backend=", resolved.is_uart() ? 1 : 0, 1);
    output.write_line(resolved.termno() == requested_termno ? " console: probe=ok"
                                                            : " console: probe=fallback");

    if (info.htab_shift < astia::arch::ppc64::min_htab_shift ||
        info.htab_shift > astia::arch::ppc64::max_htab_shift) {
        field(output, "htab: shift=", info.htab_shift, 8);
        output.write_line("");
        fail(output, "device-tree ibm,pft-size is out of range");
    }

    field(output, "htab: shift=", info.htab_shift, 8);
    field(output, " size=", 1ULL << info.htab_shift, 16);
    output.write_line("");

    line_field(output, "timebase: frequency=", info.timebase_frequency, 8);

    if (info.rtas_present) {
        field(output, "rtas: base=", info.rtas_base, 16);
        line_field(output, " size=", info.rtas_size, 8);
    }
    else {
        output.write_line("rtas: absent");
    }

    output.write_line("ASTIA PPC64 PSERIES BOOT: HANDOFF OK");

    constexpr u64 max_identity_bytes = 64 * 1024 * 1024;
    const u64     image_end          = reinterpret_cast<u64>(__image_end);
    u64           map_end            = (image_end + 0xfff) & ~0xfffULL;

    if (map_end < 0x10000)
        map_end = 0x10000;

    if (info.console.kind == console_kind::uart16550 && info.console.has_reg) {
        const u64 console_end =
            (info.console.base + info.console.size + 0xfff) & ~0xfffULL;
        if (console_end > map_end)
            map_end = console_end;
    }

    if (map_end > max_identity_bytes)
        fail(output, "identity map exceeds the bounded 64 MiB window");

    astia::arch::ppc64::identity_map identity{};
    const auto                       mmu_error =
        astia::arch::ppc64::map_identity(0, map_end, info.htab_shift, identity);

    if (mmu_error != astia::arch::ppc64::mmu_error::none) {
        output.write("mmu: error=");
        output.write_line(astia::arch::ppc64::describe(mmu_error));
        field(output, "mmu: h-enter-status=", identity.last_status, 16);
        output.write_line("");
        fail(output, "identity mapping failed");
    }

    field(output, "mmu: range=", 0, 16);
    field(output, " end=", map_end, 16);
    field(output, " pages=", identity.pages, 8);
    field(output, " bytes=", identity.bytes, 8);
    output.write_line("");

    field(output, "mmu: htab-shift=", identity.htab_shift, 8);
    field(output, " htab-size=", identity.htab_size, 16);
    field(output, " hash-mask=", identity.hash_mask, 16);
    field(output, " vsid=", identity.vsid, 16);
    output.write_line("");

    const astia::arch::ppc64::translation_state translation =
        astia::arch::ppc64::enable_translation();

    output.write_line("ASTIA PPC64 PSERIES BOOT: MMU ON");

    field(output, "mmu: msr-before=", translation.before, 16);
    field(output, " msr-after=", translation.after, 16);
    field(output, " slb-esid=", astia::arch::ppc64::read_slb_esid(0), 16);
    field(output, " slb-vsid=", astia::arch::ppc64::read_slb_vsid(0), 16);
    output.write_line("");

    const astia::arch::ppc64::alias_proof alias =
        astia::arch::ppc64::prove_translation_alias(reinterpret_cast<u64>(__image_start),
                                                    info.htab_shift);

    field(output, "mmu: alias-ea=", 0x10000000ULL, 16);
    field(output, " source-value=", alias.source_value, 16);
    field(output, " alias-value=", alias.alias_value, 16);
    output.write_line("");

    if (!alias.equal)
        fail(output, "translation alias proof failed");

    output.write_line("ASTIA PPC64 PSERIES BOOT: TRANSLATION PROVEN");

    astia::arch::ppc64::ail_window ail{};
    const auto                     ail_error =
        astia::arch::ppc64::map_ail_window(info.htab_shift, map_end, ail);

    field(output, "mmu: ail-vector-ea=", ail.vector_effective, 16);
    field(output, " real=", ail.vector_real, 16);
    field(output, " image-pages=", ail.pages, 8);
    field(output, " slb-index=", ail.slb_index, 8);
    field(output, " status=", ail.last_status, 16);
    output.write_line("");

    if (ail_error != astia::arch::ppc64::mmu_error::none) {
        output.write("mmu: ail-error=");
        output.write_line(astia::arch::ppc64::describe(ail_error));
        fail(output, "AIL vector window mapping failed");
    }

    astia::arch::ppc64::set_fatal_reporter(report_fatal);
    astia::arch::ppc64::install_exception_vectors();

    for (u32 index = 0; index < astia::arch::ppc64::installed_vector_count; ++index) {
        const astia::arch::ppc64::installed_vector& vector =
            astia::arch::ppc64::exception_vectors()[index];

        if (vector.address == 0)
            continue;

        field(output, "vector: address=", vector.address, 16);
        field(output, " original=", vector.original, 8);
        field(output, " branch=", vector.branch, 8);
        field(output, " readback=", vector.readback, 8);
        output.write(" name=");
        output.write_line(vector.name);
    }

    output.write_line("ASTIA PPC64 PSERIES BOOT: EXCEPTION VECTORS READY");

    u32 interval = static_cast<u32>(info.timebase_frequency / 100);
    if (interval == 0)
        interval = 10000000;

    if (interval > 0x7fffffffu)
        interval = 0x7fffffffu;

    const astia::u64 timebase_before = astia::arch::ppc64::timebase_read();

    astia::arch::ppc64::decrementer_start(interval,
                                          astia::arch::ppc64::decrementer_budget);

    field(output, "timer: interval=", interval, 8);
    field(output, " budget=", astia::arch::ppc64::decrementer_budget, 8);
    field(output, " timebase=", timebase_before, 16);
    output.write_line("");

    output.write_line("ASTIA PPC64 PSERIES BOOT: TIMER ARMED");

    astia::arch::ppc64::interrupts_enable();

    field(output, "timer: msr-enabled=", astia::arch::ppc64::read_msr(), 16);
    field(output, " dec=", static_cast<u32>(asm_read_dec()), 8);
    output.write_line("");

    constexpr u32 spin_limit = 1000000;

    u32 spin = 0;

    while (astia::arch::ppc64::decrementer_count() <
               astia::arch::ppc64::decrementer_budget &&
           spin < spin_limit) {
        asm volatile("or 1,1,1");
        ++spin;
    }

    astia::arch::ppc64::interrupts_disable();

    const u32 delivered = astia::arch::ppc64::decrementer_count();

    const astia::u64 timebase_after = astia::arch::ppc64::timebase_read();

    field(output, "timer: delivered=", delivered, 8);
    field(output, " timebase-after=", timebase_after, 16);
    field(output, " elapsed=", timebase_after - timebase_before, 16);
    output.write_line("");

    if (delivered != astia::arch::ppc64::decrementer_budget)
        fail(output, "decrementer tick budget was not delivered");

    output.write_line("ASTIA PPC64 PSERIES BOOT: TIMER OK");
    output.write_line("ASTIA PPC64 PSERIES BOOT: HALT");

    halt();
}
