// Host tests for the shared MIPS O32 relocation code.
//
// The loader's per-port relocation tables are selected by the port's compiler
// macro, so an x86_64 host build never compiles the R_MIPS cases.  This target
// rebuilds the shipping loader sources for the MIPS32 port (see
// ASTIA_ELF_TEST_MIPS32 in tests/CMakeLists.txt) and drives synthetic ELF32
// ET_REL objects through load_relocatable, checking the bytes every relocation
// writes.

#include <astia/elf.hpp>

#include "test.hpp"

#include <vector>

namespace {
    using u8  = astia::u8;
    using u16 = astia::u16;
    using u32 = astia::u32;
    using u64 = astia::u64;
    using i32 = astia::i32;
    using usz = astia::usz;

    // ELF32 structure constants (System V ABI).
    constexpr u16 em_mips       = 8;
    constexpr u32 sht_progbits  = 1;
    constexpr u32 sht_symtab    = 2;
    constexpr u32 sht_strtab    = 3;
    constexpr u32 sht_rela      = 4;
    constexpr u32 sht_rel       = 9;
    constexpr u32 shf_alloc     = 1u << 1;
    constexpr u32 shf_execinstr = 1u << 2;
    constexpr u16 shn_abs       = 0xfff1;
    constexpr u16 shn_undef     = 0;
    constexpr u8  stb_local     = 0;
    constexpr u8  stb_global    = 1;
    constexpr u8  stt_object    = 1;
    constexpr u8  stt_func      = 2;

    // MIPS O32 relocation types.
    constexpr u32 r_mips_none    = 0;
    constexpr u32 r_mips_32      = 2;
    constexpr u32 r_mips_26      = 4;
    constexpr u32 r_mips_hi16    = 5;
    constexpr u32 r_mips_lo16    = 6;
    constexpr u32 r_mips_gprel16 = 7;

    constexpr u16 text_section = 1;

    // Symbol indices of the positive objects (index 0 is the null symbol,
    // indices 1 and 2 are the entrypoint and its coroutine helper).
    constexpr u32 sym_abs32  = 3;
    constexpr u32 sym_branch = 4;
    constexpr u32 sym_hi     = 5;
    constexpr u32 sym_gp     = 6;
    constexpr u32 sym_kseg0  = 7;

    constexpr usz text_size = 0x400;

    constexpr u32 mips32_site = 0x100;
    constexpr u32 mips26_site = 0x110;
    constexpr u32 hi_site     = 0x120;
    constexpr u32 lo_site     = 0x124;
    constexpr u32 gprel_site  = 0x130;
    constexpr u32 kseg0_site  = 0x140;
    constexpr u32 none_site   = 0x150;

    constexpr u64 gp_value       = 0x1000;
    constexpr u64 kseg0_address  = 0xffffffff80001234ull;
    constexpr u32 kseg0_low_word = 0x80001234u;

    constexpr u8 symbol_info(u8 bind, u8 type) {
        return static_cast<u8>((bind << 4) | type);
    }

    void put_u16(std::vector<u8>& data, usz offset, u16 value, bool big = false) {
        for (usz i = 0; i < 2; ++i) {
            const usz shift = big ? 1 - i : i;

            data[offset + i] = static_cast<u8>(value >> (shift * 8));
        }
    }

    void put_u32(std::vector<u8>& data, usz offset, u32 value, bool big = false) {
        for (usz i = 0; i < 4; ++i) {
            const usz shift = big ? 3 - i : i;

            data[offset + i] = static_cast<u8>(value >> (shift * 8));
        }
    }

    u32 get_u32(const u8* data, usz offset, bool big = false) {
        u32 value = 0;

        for (usz i = 0; i < 4; ++i) {
            const usz shift = big ? 3 - i : i;

            value |= static_cast<u32>(data[offset + i]) << (shift * 8);
        }

        return value;
    }

    struct symbol {
        const char* name;
        u32         value;
        u32         size;
        u8          info;
        u8          other;
        u16         shndx;
    };

    struct relocation {
        u32 offset;
        u32 type;
        u32 symbol;
        i32 addend;
    };

    struct module_spec {
        std::vector<u8>         text;
        std::vector<symbol>     symbols;
        std::vector<relocation> relocs;
        bool                    rela = false;
        bool                    big  = false;
    };

    u32 append(std::vector<u8>& image, const std::vector<u8>& data, usz align) {
        while (image.size() % align != 0) {
            image.push_back(0);
        }

        const u32 offset = static_cast<u32>(image.size());

        image.insert(image.end(), data.begin(), data.end());

        return offset;
    }

    // Assemble an ELF32 ET_REL image with one executable .text section, a
    // symbol table and one REL or RELA section patching .text.
    std::vector<u8> build(const module_spec& spec) {
        const bool big = spec.big;

        std::vector<u8>  strtab(1, 0);
        std::vector<u32> symbol_names;

        for (const symbol& s : spec.symbols) {
            symbol_names.push_back(static_cast<u32>(strtab.size()));

            for (const char* p = s.name; *p != '\0'; ++p) {
                strtab.push_back(static_cast<u8>(*p));
            }

            strtab.push_back(0);
        }

        std::vector<u8> symtab(16, 0); // index 0 is the reserved null symbol

        for (usz i = 0; i < spec.symbols.size(); ++i) {
            const symbol& s = spec.symbols[i];

            std::vector<u8> entry(16, 0);

            put_u32(entry, 0, symbol_names[i], big);
            put_u32(entry, 4, s.value, big);
            put_u32(entry, 8, s.size, big);

            entry[12] = s.info;
            entry[13] = s.other;

            put_u16(entry, 14, s.shndx, big);

            symtab.insert(symtab.end(), entry.begin(), entry.end());
        }

        const usz rel_entry = spec.rela ? 12 : 8;

        std::vector<u8> rel_data(spec.relocs.size() * rel_entry, 0);

        for (usz i = 0; i < spec.relocs.size(); ++i) {
            const relocation& r = spec.relocs[i];

            const usz at = i * rel_entry;

            put_u32(rel_data, at, r.offset, big);
            put_u32(rel_data, at + 4, (r.symbol << 8) | (r.type & 0xffu), big);

            if (spec.rela)
                put_u32(rel_data, at + 8, static_cast<u32>(r.addend), big);
        }

        const char* const section_names[] = {
            "",        ".text",     ".symtab",
            ".strtab", ".shstrtab", spec.rela ? ".rela.text" : ".rel.text"};

        std::vector<u8>  shstrtab;
        std::vector<u32> section_name_offsets;

        for (const char* name : section_names) {
            section_name_offsets.push_back(static_cast<u32>(shstrtab.size()));

            for (const char* p = name; *p != '\0'; ++p) {
                shstrtab.push_back(static_cast<u8>(*p));
            }

            shstrtab.push_back(0);
        }

        std::vector<u8> image(52, 0);

        const u32 text_offset   = append(image, spec.text, 4);
        const u32 symtab_offset = append(image, symtab, 4);
        const u32 strtab_offset = append(image, strtab, 1);
        const u32 shstr_offset  = append(image, shstrtab, 1);
        const u32 rel_offset    = append(image, rel_data, 4);

        while (image.size() % 4 != 0) {
            image.push_back(0);
        }

        const u32 shoff = static_cast<u32>(image.size());

        image.resize(image.size() + 6 * 40, 0);

        image[0] = 0x7f;
        image[1] = 'E';
        image[2] = 'L';
        image[3] = 'F';
        image[4] = 1;           // ELFCLASS32
        image[5] = big ? 2 : 1; // ELFDATA2MSB / ELFDATA2LSB
        image[6] = 1;           // EV_CURRENT

        put_u16(image, 16, 1, big); // ET_REL
        put_u16(image, 18, em_mips, big);
        put_u16(image, 20, 1, big);
        put_u32(image, 32, shoff, big);
        put_u16(image, 40, 52, big);
        put_u16(image, 46, 40, big);
        put_u16(image, 48, 6, big);
        put_u16(image, 50, 4, big); // .shstrtab

        struct section {
            u32 name;
            u32 type;
            u32 flags;
            u32 offset;
            u32 size;
            u32 link;
            u32 info;
            u32 align;
            u32 entsize;
        };

        const section sections[] = {
            {0, 0, 0, 0, 0, 0, 0, 0, 0},
            {section_name_offsets[1], sht_progbits, shf_alloc | shf_execinstr,
             text_offset, static_cast<u32>(spec.text.size()), 0, 0, 4, 0},
            {section_name_offsets[2], sht_symtab, 0, symtab_offset,
             static_cast<u32>(symtab.size()), 3, 1, 4, 16},
            {section_name_offsets[3], sht_strtab, 0, strtab_offset,
             static_cast<u32>(strtab.size()), 0, 0, 1, 0},
            {section_name_offsets[4], sht_strtab, 0, shstr_offset,
             static_cast<u32>(shstrtab.size()), 0, 0, 1, 0},
            {section_name_offsets[5], spec.rela ? sht_rela : sht_rel, 0, rel_offset,
             static_cast<u32>(rel_data.size()), 2, 1, 4, static_cast<u32>(rel_entry)},
        };

        for (usz i = 0; i < 6; ++i) {
            const usz sh = shoff + i * 40;

            put_u32(image, sh + 0, sections[i].name, big);
            put_u32(image, sh + 4, sections[i].type, big);
            put_u32(image, sh + 8, sections[i].flags, big);
            put_u32(image, sh + 16, sections[i].offset, big);
            put_u32(image, sh + 20, sections[i].size, big);
            put_u32(image, sh + 24, sections[i].link, big);
            put_u32(image, sh + 28, sections[i].info, big);
            put_u32(image, sh + 32, sections[i].align, big);
            put_u32(image, sh + 36, sections[i].entsize, big);
        }

        return image;
    }

    struct arena {
        alignas(16) u8 storage[1 << 16];
        usz front         = 0;
        usz back          = sizeof(storage);
        usz mapped        = 0;
        usz unmapped      = 0;
        usz resolve_calls = 0;
        u64 gp            = 0;
    };

    void* arena_map(void* ctx, astia::u64, astia::usz size, astia::usz align,
                    bool fixed) {
        if (fixed)
            return nullptr;

        auto* a = static_cast<arena*>(ctx);

        if (align == 0)
            align = 1;

        const usz offset = (a->front + align - 1) & ~(align - 1);

        if (offset + size > a->back)
            return nullptr;

        void* const address = a->storage + offset;

        a->front = offset + size;

        ++a->mapped;

        return address;
    }

    void arena_unmap(void* ctx, void*, astia::usz) {
        ++static_cast<arena*>(ctx)->unmapped;
    }

    bool name_eq(const char* left, const char* right) {
        while (*left != '\0' && *left == *right) {
            ++left;
            ++right;
        }

        return *left == *right;
    }

    astia::u64 arena_resolve(void* ctx, const char* name) {
        auto* a = static_cast<arena*>(ctx);

        ++a->resolve_calls;

        if (name_eq(name, "_gp"))
            return a->gp;

        if (name_eq(name, "kseg0_target"))
            return kseg0_address;

        return 0;
    }

    bool load(const std::vector<u8>& image, arena& a, astia::elf::loader::image& out) {
        astia::elf::loader::env environment{};

        environment.ctx     = &a;
        environment.map     = arena_map;
        environment.unmap   = arena_unmap;
        environment.resolve = arena_resolve;

        return astia::elf::loader::load_relocatable(image.data(), image.size(),
                                                    environment, out);
    }

    module_spec base_spec() {
        module_spec spec;

        spec.text.assign(text_size, 0);

        spec.symbols = {
            {"_Z11module_mainv", 0, 8, symbol_info(stb_global, stt_func), 0,
             text_section},
            {"_Z11module_mainv.resume", 8, 8, symbol_info(stb_local, stt_func), 0,
             text_section},
        };

        return spec;
    }

    // REL form: every addend is the one already encoded in the field.
    module_spec positive_rel_spec(bool big) {
        module_spec spec = base_spec();

        spec.big = big;

        spec.symbols.push_back({"abs32_target", 0x12345678u, 0,
                                symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back({"branch_target", 0x20, 0,
                                symbol_info(stb_local, stt_object), 0, text_section});
        spec.symbols.push_back(
            {"hi_pair", 0x17fffu, 0, symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back(
            {"gp_target", 0x1234u, 0, symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back(
            {"kseg0_target", 0, 0, symbol_info(stb_global, stt_object), 0, shn_undef});

        put_u32(spec.text, mips32_site, 0x00000010u, big);
        put_u32(spec.text, mips26_site, 0x0c000004u, big); // jal index 4
        put_u32(spec.text, hi_site, 0x3c000001u, big);     // lui at, 1
        put_u32(spec.text, lo_site, 0x24008000u, big);     // addiu at, zero, -32768
        put_u32(spec.text, gprel_site, 0x24000010u, big);  // addiu at, zero, 16
        put_u32(spec.text, none_site, 0xdeadbeefu, big);

        spec.relocs = {
            {mips32_site, r_mips_32, sym_abs32, 0},
            {mips26_site, r_mips_26, sym_branch, 0},
            {hi_site, r_mips_hi16, sym_hi, 0},
            {lo_site, r_mips_lo16, sym_hi, 0},
            {gprel_site, r_mips_gprel16, sym_gp, 0},
            {kseg0_site, r_mips_32, sym_kseg0, 0},
            {none_site, r_mips_none, 0, 0},
        };

        return spec;
    }

    void check_positive_rel(const arena& a, const astia::elf::loader::image& loaded,
                            bool big) {
        ASTIA_CHECK(loaded.loaded == astia::elf::loader::kind::relocatable);
        ASTIA_CHECK(a.unmapped == 1);      // only the section-base table is released
        ASTIA_CHECK(a.resolve_calls == 2); // _gp and kseg0_target; NONE is skipped

        const u8* const text = static_cast<const u8*>(loaded.base);

        ASTIA_CHECK(get_u32(text, mips32_site, big) == 0x12345688u);

        const u64 branch_symbol = reinterpret_cast<u64>(text) + 0x20;
        const u64 branch_value  = branch_symbol + 0x10;

        ASTIA_CHECK(get_u32(text, mips26_site, big) ==
                    (0x0c000000u | (static_cast<u32>(branch_value >> 2) & 0x03ffffffu)));

        // HI16/LO16 pair: AHL = (0x0001 << 16) + (i16) 0x8000 = 0x8000,
        // S + AHL = 0x17fff + 0x8000 = 0x1ffff, so HI carries and LO is 0xffff.
        ASTIA_CHECK((get_u32(text, hi_site, big) & 0xffff0000u) == 0x3c000000u);
        ASTIA_CHECK((get_u32(text, hi_site, big) & 0xffffu) == 2u);
        ASTIA_CHECK((get_u32(text, lo_site, big) & 0xffff0000u) == 0x24000000u);
        ASTIA_CHECK((get_u32(text, lo_site, big) & 0xffffu) == 0xffffu);

        ASTIA_CHECK((get_u32(text, gprel_site, big) & 0xffffu) == 0x244u);

        // KSEG0 addresses arrive sign-extended from the resolver; O32 keeps
        // only the low 32 bits instead of rejecting the value.
        ASTIA_CHECK(get_u32(text, kseg0_site, big) == kseg0_low_word);

        // R_MIPS_NONE leaves its slot untouched and never resolves symbol 0.
        ASTIA_CHECK(get_u32(text, none_site, big) == 0xdeadbeefu);
    }

    // RELA form: explicit addends, with a HI16 whose own addend differs from
    // the LO16 it is paired with.
    module_spec positive_rela_spec() {
        module_spec spec = base_spec();

        spec.rela = true;

        spec.symbols.push_back(
            {"abs32_target", 0x1000u, 0, symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back({"branch_target", 0x20, 0,
                                symbol_info(stb_local, stt_object), 0, text_section});
        spec.symbols.push_back(
            {"zero_target", 0, 0, symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back(
            {"gp_target", 0x1234u, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

        put_u32(spec.text, mips32_site, 0x00000000u);
        put_u32(spec.text, mips26_site, 0x0c000000u);
        put_u32(spec.text, hi_site, 0x3c000000u);
        put_u32(spec.text, lo_site, 0x24000000u);
        put_u32(spec.text, gprel_site, 0x24000000u);

        spec.relocs = {
            {mips32_site, r_mips_32, sym_abs32, 0x234},
            {mips26_site, r_mips_26, sym_branch, 0x10},
            {hi_site, r_mips_hi16, sym_hi, 0x11110000},
            {lo_site, r_mips_lo16, sym_hi, 0x1ffff},
            {gprel_site, r_mips_gprel16, sym_gp, 0x10},
        };

        return spec;
    }

    bool load_fails(const module_spec& spec) {
        arena                     a;
        astia::elf::loader::image loaded{};
        const std::vector<u8>     image = build(spec);

        a.gp = gp_value;

        const bool ok = load(image, a, loaded);

        ASTIA_CHECK(!ok);
        ASTIA_CHECK(a.mapped == a.unmapped); // a rejected image releases every mapping

        return !ok;
    }
} // namespace

ASTIA_TEST(mips_rel_relocations_patch_fields_small_endian) {
    arena                     a;
    astia::elf::loader::image loaded{};

    a.gp = gp_value;

    const std::vector<u8> image = build(positive_rel_spec(false));

    const bool ok = load(image, a, loaded);

    ASTIA_CHECK(ok);

    if (!ok)
        return;

    check_positive_rel(a, loaded, false);
}

ASTIA_TEST(mips_rel_relocations_patch_fields_big_endian) {
    arena                     a;
    astia::elf::loader::image loaded{};

    a.gp = gp_value;

    const std::vector<u8> image = build(positive_rel_spec(true));

    const bool ok = load(image, a, loaded);

    ASTIA_CHECK(ok);

    if (!ok)
        return;

    check_positive_rel(a, loaded, true);
}

ASTIA_TEST(mips_rela_relocations_use_explicit_addends) {
    arena                     a;
    astia::elf::loader::image loaded{};

    a.gp = gp_value;

    const std::vector<u8> image = build(positive_rela_spec());

    const bool ok = load(image, a, loaded);

    ASTIA_CHECK(ok);

    if (!ok)
        return;

    ASTIA_CHECK(a.resolve_calls == 1); // only _gp; no NONE entry

    const u8* const text = static_cast<const u8*>(loaded.base);

    ASTIA_CHECK(get_u32(text, mips32_site) == 0x1234u);

    const u64 branch_value = reinterpret_cast<u64>(text) + 0x20 + 0x10;

    ASTIA_CHECK(get_u32(text, mips26_site) ==
                (0x0c000000u | (static_cast<u32>(branch_value >> 2) & 0x03ffffffu)));

    // binutils resolves each RELA entry with its own addend: the HI16 uses
    // 0x11110000 (HI = 0x1111 for this zero-valued symbol) and the LO16 keeps
    // its own (LO = 0xffff).
    ASTIA_CHECK((get_u32(text, hi_site) & 0xffffu) == 0x1111u);
    ASTIA_CHECK((get_u32(text, lo_site) & 0xffffu) == 0xffffu);

    ASTIA_CHECK((get_u32(text, gprel_site) & 0xffffu) == 0x244u);
}

ASTIA_TEST(mips_relocations_reject_unpaired_hi16) {
    module_spec spec = base_spec();

    spec.symbols.push_back(
        {"hi_pair", 0, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

    put_u32(spec.text, hi_site, 0x3c000000u);

    spec.relocs = {{hi_site, r_mips_hi16, 3, 0}};

    load_fails(spec);
}

ASTIA_TEST(mips_relocations_reject_gprel16_out_of_range) {
    module_spec spec = base_spec();

    spec.symbols.push_back(
        {"gp_target", 0x9000u, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

    put_u32(spec.text, gprel_site, 0x24000000u);

    spec.relocs = {{gprel_site, r_mips_gprel16, 3, 0}};

    load_fails(spec);
}

ASTIA_TEST(mips_relocations_reject_jump_outside_the_pc_region) {
    module_spec spec = base_spec();

    spec.rela = true;

    spec.symbols.push_back(
        {"branch_target", 0x20, 0, symbol_info(stb_local, stt_object), 0, text_section});

    put_u32(spec.text, mips26_site, 0x0c000000u);

    // The addend moves the target a full 256 MiB region away from the PC.
    spec.relocs = {{mips26_site, r_mips_26, 3, 0x10000000}};

    load_fails(spec);
}

ASTIA_TEST(mips_relocations_reject_slot_too_small) {
    module_spec spec = base_spec();

    spec.symbols.push_back(
        {"abs32_target", 0, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

    spec.relocs = {{text_size - 2, r_mips_32, 3, 0}};

    load_fails(spec);
}
