// Host tests for the shared SPARC V8 relocation code.
//
// The loader's per-port relocation tables are selected by the port's compiler
// macro, so an x86_64 host build never compiles the R_SPARC cases.  This
// target rebuilds the shipping loader sources for the SPARC32 port (see
// ASTIA_ELF_TEST_SPARC32 in tests/CMakeLists.txt) and drives synthetic ELF32
// ET_REL objects through load_relocatable, checking the bytes every relocation
// writes.  SPARC V8 is big-endian and its modules use RELA.

#include <astia/elf.hpp>

#include "test.hpp"

#include <vector>

namespace {
    using u8  = astia::u8;
    using u16 = astia::u16;
    using u32 = astia::u32;
    using u64 = astia::u64;
    using i64 = astia::i64;
    using usz = astia::usz;

    // ELF32 structure constants (System V ABI).
    constexpr u16 em_sparc      = 2;
    constexpr u32 sht_progbits  = 1;
    constexpr u32 sht_symtab    = 2;
    constexpr u32 sht_strtab    = 3;
    constexpr u32 sht_rela      = 4;
    constexpr u32 sht_rel       = 9;
    constexpr u32 shf_alloc     = 1u << 1;
    constexpr u32 shf_execinstr = 1u << 2;
    constexpr u16 shn_abs       = 0xfff1;
    constexpr u8  stb_local     = 0;
    constexpr u8  stb_global    = 1;
    constexpr u8  stt_object    = 1;
    constexpr u8  stt_func      = 2;

    // SPARC V8 relocation types.
    constexpr u32 r_sparc_none    = 0;
    constexpr u32 r_sparc_32      = 3;
    constexpr u32 r_sparc_wdisp30 = 7;
    constexpr u32 r_sparc_hi22    = 9;
    constexpr u32 r_sparc_lo10    = 12;

    constexpr u16 text_section = 1;

    // Symbol indices of the positive object (index 0 is the null symbol,
    // indices 1 and 2 are the entrypoint and its coroutine helper).
    constexpr u32 sym_abs32    = 3;
    constexpr u32 sym_code     = 4;
    constexpr u32 sym_boundary = 5;

    constexpr usz text_size = 0x400;

    constexpr u32 abs32_site         = 0x100;
    constexpr u32 wdisp30_site       = 0x110;
    constexpr u32 hi22_site          = 0x120;
    constexpr u32 lo10_site          = 0x124;
    constexpr u32 hi22_boundary_site = 0x128;
    constexpr u32 lo10_boundary_site = 0x12c;
    constexpr u32 none_site          = 0x130;

    constexpr u32 abs32_value    = 0x12345678u;
    constexpr u32 boundary_value = 0x000003ffu;
    constexpr u32 code_target    = 0x20;

    constexpr u32 call_opcode = 0x40000000u;

    constexpr u8 symbol_info(u8 bind, u8 type) {
        return static_cast<u8>((bind << 4) | type);
    }

    void put_u16(std::vector<u8>& data, usz offset, u16 value) {
        data[offset]     = static_cast<u8>(value >> 8);
        data[offset + 1] = static_cast<u8>(value);
    }

    void put_u32(std::vector<u8>& data, usz offset, u32 value) {
        for (usz i = 0; i < 4; ++i) {
            data[offset + i] = static_cast<u8>(value >> ((3 - i) * 8));
        }
    }

    u32 get_u32(const u8* data, usz offset) {
        u32 value = 0;

        for (usz i = 0; i < 4; ++i) {
            value = (value << 8) | data[offset + i];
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
        u32 addend;
    };

    struct module_spec {
        std::vector<u8>         text;
        std::vector<symbol>     symbols;
        std::vector<relocation> relocs;
        bool                    rela = true;
    };

    u32 append(std::vector<u8>& image, const std::vector<u8>& data, usz align) {
        while (image.size() % align != 0) {
            image.push_back(0);
        }

        const u32 offset = static_cast<u32>(image.size());

        image.insert(image.end(), data.begin(), data.end());

        return offset;
    }

    // Assemble a big-endian ELF32 ET_REL image with one executable .text
    // section, a symbol table and one RELA (or REL) section patching .text.
    std::vector<u8> build(const module_spec& spec) {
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

            put_u32(entry, 0, symbol_names[i]);
            put_u32(entry, 4, s.value);
            put_u32(entry, 8, s.size);

            entry[12] = s.info;
            entry[13] = s.other;

            put_u16(entry, 14, s.shndx);

            symtab.insert(symtab.end(), entry.begin(), entry.end());
        }

        const usz rel_entry = spec.rela ? 12 : 8;

        std::vector<u8> rel_data(spec.relocs.size() * rel_entry, 0);

        for (usz i = 0; i < spec.relocs.size(); ++i) {
            const relocation& r = spec.relocs[i];

            const usz at = i * rel_entry;

            put_u32(rel_data, at, r.offset);
            put_u32(rel_data, at + 4, (r.symbol << 8) | (r.type & 0xffu));

            if (spec.rela)
                put_u32(rel_data, at + 8, r.addend);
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
        image[4] = 1; // ELFCLASS32
        image[5] = 2; // ELFDATA2MSB
        image[6] = 1; // EV_CURRENT

        put_u16(image, 16, 1); // ET_REL
        put_u16(image, 18, em_sparc);
        put_u16(image, 20, 1);
        put_u32(image, 32, shoff);
        put_u16(image, 40, 52);
        put_u16(image, 46, 40);
        put_u16(image, 48, 6);
        put_u16(image, 50, 4); // .shstrtab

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

            put_u32(image, sh + 0, sections[i].name);
            put_u32(image, sh + 4, sections[i].type);
            put_u32(image, sh + 8, sections[i].flags);
            put_u32(image, sh + 16, sections[i].offset);
            put_u32(image, sh + 20, sections[i].size);
            put_u32(image, sh + 24, sections[i].link);
            put_u32(image, sh + 28, sections[i].info);
            put_u32(image, sh + 32, sections[i].align);
            put_u32(image, sh + 36, sections[i].entsize);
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

    astia::u64 arena_resolve(void* ctx, const char*) {
        ++static_cast<arena*>(ctx)->resolve_calls;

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

    module_spec positive_spec() {
        module_spec spec = base_spec();

        spec.symbols.push_back({"abs32_target", abs32_value, 0,
                                symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back({"code_target", code_target, 0,
                                symbol_info(stb_local, stt_object), 0, text_section});
        spec.symbols.push_back({"boundary_target", boundary_value, 0,
                                symbol_info(stb_local, stt_object), 0, shn_abs});

        put_u32(spec.text, abs32_site, 0xaaaaaaaa);
        put_u32(spec.text, wdisp30_site, call_opcode | 0x3u); // call 0, junk disp
        put_u32(spec.text, hi22_site, 0x03000000u);           // sethi %hi(0), %g1
        put_u32(spec.text, lo10_site, 0x82102000u);           // add %g1, 0, %g1
        put_u32(spec.text, hi22_boundary_site, 0x03000000u);
        put_u32(spec.text, lo10_boundary_site, 0x82102000u);
        put_u32(spec.text, none_site, 0xdeadbeefu);

        spec.relocs = {
            {abs32_site, r_sparc_32, sym_abs32, 0x10},
            {wdisp30_site, r_sparc_wdisp30, sym_code, 0},
            {hi22_site, r_sparc_hi22, sym_abs32, 0},
            {lo10_site, r_sparc_lo10, sym_abs32, 0},
            {hi22_boundary_site, r_sparc_hi22, sym_boundary, 0},
            {lo10_boundary_site, r_sparc_lo10, sym_boundary, 0},
            {none_site, r_sparc_none, 0, 0},
        };

        return spec;
    }

    bool load_fails(const module_spec& spec) {
        arena                     a;
        astia::elf::loader::image loaded{};
        const std::vector<u8>     image = build(spec);

        const bool ok = load(image, a, loaded);

        ASTIA_CHECK(!ok);
        ASTIA_CHECK(a.mapped == a.unmapped); // a rejected image releases every mapping

        return !ok;
    }
} // namespace

ASTIA_TEST(sparc_rela_relocations_patch_fields) {
    arena                     a;
    astia::elf::loader::image loaded{};

    const std::vector<u8> image = build(positive_spec());

    const bool ok = load(image, a, loaded);

    ASTIA_CHECK(ok);
    ASTIA_CHECK(loaded.loaded == astia::elf::loader::kind::relocatable);
    ASTIA_CHECK(a.resolve_calls == 0); // every symbol is defined or absolute
    ASTIA_CHECK(a.unmapped == 1);      // only the section-base table is released

    if (!ok)
        return;

    const u8* const text = static_cast<const u8*>(loaded.base);

    ASTIA_CHECK(get_u32(text, abs32_site) == abs32_value + 0x10u);

    // WDISP30 is S + A - P with a negative delta: the 30-bit field holds the
    // word displacement while bits [31:30] keep the call opcode.
    const i64 wdisp_delta =
        static_cast<i64>(code_target) - static_cast<i64>(wdisp30_site);
    const u32 wdisp = get_u32(text, wdisp30_site);

    ASTIA_CHECK(wdisp_delta < 0);
    ASTIA_CHECK((wdisp & 0xc0000000u) == call_opcode);
    ASTIA_CHECK((wdisp & 0x3fffffffu) ==
                ((static_cast<u32>(wdisp_delta) >> 2) & 0x3fffffffu));

    ASTIA_CHECK((get_u32(text, hi22_site) & 0x3fffffu) ==
                ((abs32_value >> 10) & 0x3fffffu));
    ASTIA_CHECK((get_u32(text, hi22_site) & 0xffc00000u) == 0x03000000u);
    ASTIA_CHECK((get_u32(text, lo10_site) & 0x3ffu) == (abs32_value & 0x3ffu));
    ASTIA_CHECK((get_u32(text, lo10_site) & ~0x3ffu) == (0x82102000u & ~0x3ffu));

    // 0x3ff has bit 9 set but must not carry into HI22.
    ASTIA_CHECK((get_u32(text, hi22_boundary_site) & 0x3fffffu) == 0);
    ASTIA_CHECK((get_u32(text, lo10_boundary_site) & 0x3ffu) == boundary_value);

    // R_SPARC_NONE leaves its slot untouched and never resolves symbol 0.
    ASTIA_CHECK(get_u32(text, none_site) == 0xdeadbeefu);
}

ASTIA_TEST(sparc_relocations_reject_32_overflow) {
    module_spec spec = base_spec();

    spec.symbols.push_back(
        {"abs32_target", 0xffff0000u, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

    spec.relocs = {{abs32_site, r_sparc_32, 3, 0x10000}};

    load_fails(spec);
}

ASTIA_TEST(sparc_relocations_reject_unaligned_wdisp30) {
    module_spec spec = base_spec();

    spec.symbols.push_back(
        {"code_target", 1, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

    put_u32(spec.text, wdisp30_site, call_opcode);

    spec.relocs = {{wdisp30_site, r_sparc_wdisp30, 3, 0}};

    load_fails(spec);
}

ASTIA_TEST(sparc_relocations_reject_slot_too_small) {
    module_spec spec = base_spec();

    spec.symbols.push_back(
        {"abs32_target", 0, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

    spec.relocs = {{text_size - 2, r_sparc_32, 3, 0}};

    load_fails(spec);
}

ASTIA_TEST(sparc_relocations_reject_rel_sections) {
    // SPARC V8 modules are RELA-only; a REL section is not part of the ABI.
    module_spec spec = base_spec();

    spec.rela = false;

    spec.symbols.push_back(
        {"abs32_target", 0, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

    spec.relocs = {{abs32_site, r_sparc_32, 3, 0}};

    load_fails(spec);
}
