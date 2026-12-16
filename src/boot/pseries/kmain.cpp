#include <astia/common.hpp>

#include <astia/arch/ppc64/mmu.hpp>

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
    using astia::boot::pseries::dtb_source;
    using astia::boot::pseries::device_tree;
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

    void line_field(const console& output, const char* name, u64 value,
                    u32 digits) {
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

    const handoff registers{handoff_r3, handoff_r4, handoff_r5, handoff_r6,
                            handoff_r7};

    device_tree tree{};

    if (!astia::boot::pseries::fetch_device_tree(registers, dtb_buffer,
                                                dtb_buffer_size, tree))
        fail(output, "device tree not found in the handoff or the client interface");

    output.write("dtb: source=");
    output.write_line(source_name(tree.source));
    field(output, "dtb: address=", reinterpret_cast<astia::usz>(tree.blob), 16);
    field(output, " size=", tree.size, 8);
    output.write_line("");

    boot_info info{};
    const error parse_error =
        astia::boot::pseries::parse(tree.blob, tree.size, info);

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

    if (!resolved.probe())
        fail(output, "the resolved console is not usable");

    field(output, "console: requested-termno=", requested_termno, 16);
    field(output, " active-termno=", resolved.termno(), 16);
    output.write_line(resolved.termno() == requested_termno
                          ? " console: probe=ok"
                          : " console: probe=fallback");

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
    const u64 image_end = reinterpret_cast<u64>(__image_end);
    u64 map_end = (image_end + 0xfff) & ~0xfffULL;

    if (map_end < 0x10000)
        map_end = 0x10000;

    if (info.console.kind == console_kind::uart16550 && info.console.has_reg) {
        const u64 console_end = (info.console.base + info.console.size + 0xfff) &
                                ~0xfffULL;
        if (console_end > map_end)
            map_end = console_end;
    }

    if (map_end > max_identity_bytes)
        fail(output, "identity map exceeds the bounded 64 MiB window");

    astia::arch::ppc64::identity_map identity{};
    const auto mmu_error = astia::arch::ppc64::map_identity(
        0, map_end, info.htab_shift, identity);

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
        astia::arch::ppc64::prove_translation_alias(
            reinterpret_cast<u64>(__image_start), info.htab_shift);

    field(output, "mmu: alias-ea=", 0x10000000ULL, 16);
    field(output, " source-value=", alias.source_value, 16);
    field(output, " alias-value=", alias.alias_value, 16);
    output.write_line("");

    if (!alias.equal)
        fail(output, "translation alias proof failed");

    output.write_line("ASTIA PPC64 PSERIES BOOT: TRANSLATION PROVEN");

    halt();
}
