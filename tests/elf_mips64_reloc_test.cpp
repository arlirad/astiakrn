// Host tests for the shared MIPS64 (N64) relocation code.
//
// The loader's per-port relocation tables are selected by the port's compiler
// macro, so an x86_64 host build never compiles the R_MIPS cases.  This target
// rebuilds the shipping loader sources for the MIPS64 port (see
// ASTIA_ELF_TEST_MIPS64 in tests/CMakeLists.txt) and drives synthetic ELF64
// big-endian ET_REL objects through load_relocatable, checking the bytes every
// relocation writes.  MIPS64 modules are big-endian, use Elf64_Rel for
// SHT_REL entries, and may mix SHT_REL and SHT_RELA sections.

#include <astia/elf.hpp>

#include "test.hpp"

#include <vector>

namespace {
    using u8  = astia::u8;
    using u16 = astia::u16;
    using u32 = astia::u32;
    using u64 = astia::u64;
    using i16 = astia::i16;
    using i32 = astia::i32;
    using i64 = astia::i64;
    using usz = astia::usz;

    // ELF64 structure constants (System V ABI).
    constexpr u16 em_mips       = 8;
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

    // MIPS relocation types (ELF for the MIPS Architecture, N64).
    constexpr u32 r_mips_none    = 0;
    constexpr u32 r_mips_32      = 2;
    constexpr u32 r_mips_26      = 4;
    constexpr u32 r_mips_hi16    = 5;
    constexpr u32 r_mips_lo16    = 6;
    constexpr u32 r_mips_pc16    = 10;
    constexpr u32 r_mips_64      = 18;
    constexpr u32 r_mips_higher  = 28;
    constexpr u32 r_mips_highest = 29;

    constexpr u16 text_section = 1;

    constexpr usz text_size = 0x400;

    constexpr u64 mips64_site  = 0x100;
    constexpr u64 mips32_site  = 0x110;
    constexpr u64 mips26_site  = 0x120;
    constexpr u64 hi_site      = 0x130;
    constexpr u64 lo_site      = 0x134;
    constexpr u64 pc16_site    = 0x140;
    constexpr u64 highest_site = 0x150;
    constexpr u64 higher_site  = 0x154;
    constexpr u64 compose_hi   = 0x158;
    constexpr u64 compose_lo   = 0x15c;
    constexpr u64 none_site    = 0x160;

    constexpr u64 abs64_address = 0xffffffff80001234ull;
    constexpr u64 compose_value = 0x123456789abcdef0ull;

    constexpr u8 symbol_info(u8 bind, u8 type) {
        return static_cast<u8>((bind << 4) | type);
    }

    void put_u16(std::vector<u8>& data, usz offset, u16 value) {
        for (usz i = 0; i < 2; ++i) {
            data[offset + i] = static_cast<u8>(value >> ((1 - i) * 8));
        }
    }

    void put_u32(std::vector<u8>& data, usz offset, u32 value) {
        for (usz i = 0; i < 4; ++i) {
            data[offset + i] = static_cast<u8>(value >> ((3 - i) * 8));
        }
    }

    void put_u64(std::vector<u8>& data, usz offset, u64 value) {
        for (usz i = 0; i < 8; ++i) {
            data[offset + i] = static_cast<u8>(value >> ((7 - i) * 8));
        }
    }

    u32 get_u32(const u8* data, usz offset) {
        u32 value = 0;

        for (usz i = 0; i < 4; ++i) {
            value |= static_cast<u32>(data[offset + i]) << ((3 - i) * 8);
        }

        return value;
    }

    u64 get_u64(const u8* data, usz offset) {
        u64 value = 0;

        for (usz i = 0; i < 8; ++i) {
            value |= static_cast<u64>(data[offset + i]) << ((7 - i) * 8);
        }

        return value;
    }

    struct symbol {
        const char* name;
        u64         value;
        u64         size;
        u8          info;
        u8          other;
        u16         shndx;
    };

    struct relocation {
        u64 offset;
        u32 type;
        u32 symbol;
        i64 addend;
    };

    struct module_spec {
        std::vector<u8>         text;
        std::vector<symbol>     symbols;
        std::vector<relocation> relocs;
        bool                    rela = false;
    };

    u32 append(std::vector<u8>& image, const std::vector<u8>& data, usz align) {
        while (image.size() % align != 0) {
            image.push_back(0);
        }

        const u32 offset = static_cast<u32>(image.size());

        image.insert(image.end(), data.begin(), data.end());

        return offset;
    }

    // Assemble an ELF64 big-endian ET_REL image with one executable .text
    // section, a symbol table and one REL or RELA section patching .text.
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

        std::vector<u8> symtab(24, 0); // index 0 is the reserved null symbol

        for (usz i = 0; i < spec.symbols.size(); ++i) {
            const symbol& s = spec.symbols[i];

            std::vector<u8> entry(24, 0);

            put_u32(entry, 0, symbol_names[i]);

            entry[4] = s.info;
            entry[5] = s.other;

            put_u16(entry, 6, s.shndx);
            put_u64(entry, 8, s.value);
            put_u64(entry, 16, s.size);

            symtab.insert(symtab.end(), entry.begin(), entry.end());
        }

        const usz rel_entry = spec.rela ? 24 : 16;

        std::vector<u8> rel_data(spec.relocs.size() * rel_entry, 0);

        for (usz i = 0; i < spec.relocs.size(); ++i) {
            const relocation& r = spec.relocs[i];

            const usz at = i * rel_entry;

            put_u64(rel_data, at, r.offset);
            put_u64(rel_data, at + 8,
                    (static_cast<u64>(r.symbol) << 32) | (r.type & 0xffffffffu));

            if (spec.rela)
                put_u64(rel_data, at + 16, static_cast<u64>(r.addend));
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

        std::vector<u8> image(64, 0);

        const u32 text_offset   = append(image, spec.text, 8);
        const u32 symtab_offset = append(image, symtab, 8);
        const u32 strtab_offset = append(image, strtab, 1);
        const u32 shstr_offset  = append(image, shstrtab, 1);
        const u32 rel_offset    = append(image, rel_data, 8);

        while (image.size() % 8 != 0) {
            image.push_back(0);
        }

        const u32 shoff = static_cast<u32>(image.size());

        image.resize(image.size() + 6 * 64, 0);

        image[0] = 0x7f;
        image[1] = 'E';
        image[2] = 'L';
        image[3] = 'F';
        image[4] = 2; // ELFCLASS64
        image[5] = 2; // ELFDATA2MSB
        image[6] = 1; // EV_CURRENT

        put_u16(image, 16, 1); // ET_REL
        put_u16(image, 18, em_mips);
        put_u16(image, 20, 1);
        put_u64(image, 40, shoff);
        put_u16(image, 52, 64);
        put_u16(image, 58, 64);
        put_u16(image, 60, 6);
        put_u16(image, 62, 4); // .shstrtab

        struct section {
            u32 name;
            u32 type;
            u64 flags;
            u64 offset;
            u64 size;
            u32 link;
            u32 info;
            u64 align;
            u64 entsize;
        };

        const section sections[] = {
            {0, 0, 0, 0, 0, 0, 0, 0, 0},
            {section_name_offsets[1], sht_progbits, shf_alloc | shf_execinstr,
             text_offset, static_cast<u64>(spec.text.size()), 0, 0, 8, 0},
            {section_name_offsets[2], sht_symtab, 0, symtab_offset,
             static_cast<u64>(symtab.size()), 3, 1, 8, 24},
            {section_name_offsets[3], sht_strtab, 0, strtab_offset,
             static_cast<u64>(strtab.size()), 0, 0, 1, 0},
            {section_name_offsets[4], sht_strtab, 0, shstr_offset,
             static_cast<u64>(shstrtab.size()), 0, 0, 1, 0},
            {section_name_offsets[5], spec.rela ? sht_rela : sht_rel, 0, rel_offset,
             static_cast<u64>(rel_data.size()), 2, 1, 8, rel_entry},
        };

        for (usz i = 0; i < 6; ++i) {
            const usz sh = shoff + i * 64;

            put_u32(image, sh + 0, sections[i].name);
            put_u32(image, sh + 4, sections[i].type);
            put_u64(image, sh + 8, sections[i].flags);
            put_u64(image, sh + 24, sections[i].offset);
            put_u64(image, sh + 32, sections[i].size);
            put_u32(image, sh + 40, sections[i].link);
            put_u32(image, sh + 44, sections[i].info);
            put_u64(image, sh + 48, sections[i].align);
            put_u64(image, sh + 56, sections[i].entsize);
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

    // REL form: the addend is the value already stored in the field.
    module_spec rel_spec() {
        module_spec spec = base_spec();

        spec.symbols.push_back({"abs64_target", abs64_address, 0,
                                symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back({"abs32_target", 0x12345678u, 0,
                                symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back({"branch_target", 0x20, 0,
                                symbol_info(stb_local, stt_object), 0, text_section});
        spec.symbols.push_back(
            {"hi_pair", 0x17fffu, 0, symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back({"pc16_target", 0x40, 0,
                                symbol_info(stb_local, stt_object), 0, text_section});

        put_u64(spec.text, mips64_site, 0x1000u);
        put_u32(spec.text, mips32_site, 0x234u);
        put_u32(spec.text, mips26_site, 0x0c000001u); // jal, word offset 1
        put_u32(spec.text, hi_site, 0x3c000001u);     // lui at, 1
        put_u32(spec.text, lo_site, 0x24008000u);     // addiu at, zero, -32768
        put_u32(spec.text, pc16_site, 0x1000ffffu);   // b, word offset -1
        put_u32(spec.text, none_site, 0xdeadbeefu);

        spec.relocs = {
            {mips64_site, r_mips_64, 3, 0}, {mips32_site, r_mips_32, 4, 0},
            {mips26_site, r_mips_26, 5, 0}, {hi_site, r_mips_hi16, 6, 0},
            {lo_site, r_mips_lo16, 6, 0},   {pc16_site, r_mips_pc16, 7, 0},
            {none_site, r_mips_none, 0, 0},
        };

        return spec;
    }

    void check_rel(const arena& a, const astia::elf::loader::image& loaded) {
        ASTIA_CHECK(loaded.loaded == astia::elf::loader::kind::relocatable);
        ASTIA_CHECK(a.unmapped == 1);      // only the section-base table is released
        ASTIA_CHECK(a.resolve_calls == 0); // every symbol is defined

        const u8* const text = static_cast<const u8*>(loaded.base);

        // R_MIPS_64 writes all eight bytes: S + field addend.
        ASTIA_CHECK(get_u64(text, mips64_site) == abs64_address + 0x1000u);

        // R_MIPS_32 truncates to the low word.
        ASTIA_CHECK(get_u32(text, mips32_site) == 0x123458acu);

        // R_MIPS_26 keeps the opcode and takes A from the instruction field.
        const u64 branch_symbol = reinterpret_cast<u64>(text) + 0x20;
        const u64 branch_value  = branch_symbol + 4;

        ASTIA_CHECK(get_u32(text, mips26_site) ==
                    (0x0c000000u | (static_cast<u32>(branch_value >> 2) & 0x03ffffffu)));

        // HI16/LO16 pair: AHL = (0x0001 << 16) + (i16) 0x8000 = 0x8000,
        // S + AHL = 0x17fff + 0x8000 = 0x1ffff, so HI carries and LO is 0xffff.
        ASTIA_CHECK((get_u32(text, hi_site) & 0xffff0000u) == 0x3c000000u);
        ASTIA_CHECK((get_u32(text, hi_site) & 0xffffu) == 2u);
        ASTIA_CHECK((get_u32(text, lo_site) & 0xffff0000u) == 0x24000000u);
        ASTIA_CHECK((get_u32(text, lo_site) & 0xffffu) == 0xffffu);

        // R_MIPS_PC16: A = -1 << 2 from the field, P = text + pc16_site.
        const i64 pc16_value = static_cast<i64>(reinterpret_cast<u64>(text) + 0x40) - 4 -
                               static_cast<i64>(reinterpret_cast<u64>(text) + pc16_site);

        ASTIA_CHECK((get_u32(text, pc16_site) & 0xffffu) ==
                    (static_cast<u32>(pc16_value >> 2) & 0xffffu));

        // R_MIPS_NONE leaves its slot untouched and never resolves symbol 0.
        ASTIA_CHECK(get_u32(text, none_site) == 0xdeadbeefu);
    }

    // RELA form: explicit addends, including a HI16 whose own addend differs
    // from the LO16 it is paired with and the four-field %highest..%lo
    // composition.
    module_spec rela_spec() {
        module_spec spec = base_spec();

        spec.rela = true;

        spec.symbols.push_back({"abs64_target", abs64_address, 0,
                                symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back({"abs32_target", 0x12345678u, 0,
                                symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back({"branch_target", 0x20, 0,
                                symbol_info(stb_local, stt_object), 0, text_section});
        spec.symbols.push_back(
            {"hi_pair", 0x17fffu, 0, symbol_info(stb_local, stt_object), 0, shn_abs});
        spec.symbols.push_back({"pc16_target", 0x40, 0,
                                symbol_info(stb_local, stt_object), 0, text_section});
        spec.symbols.push_back({"compose_target", compose_value, 0,
                                symbol_info(stb_local, stt_object), 0, shn_abs});

        put_u64(spec.text, mips64_site, 0);
        put_u32(spec.text, mips32_site, 0);
        put_u32(spec.text, mips26_site, 0x0c000000u);
        put_u32(spec.text, hi_site, 0x3c000000u);
        put_u32(spec.text, lo_site, 0x24000000u);
        put_u32(spec.text, pc16_site, 0x10000000u);
        put_u32(spec.text, highest_site, 0x3c000000u);
        put_u32(spec.text, higher_site, 0x64000000u);
        put_u32(spec.text, compose_hi, 0x64000000u);
        put_u32(spec.text, compose_lo, 0x64000000u);

        spec.relocs = {
            {mips64_site, r_mips_64, 3, 0x1234},  {mips32_site, r_mips_32, 4, 0x234},
            {mips26_site, r_mips_26, 5, 0x10},    {hi_site, r_mips_hi16, 6, 0x11110000},
            {lo_site, r_mips_lo16, 6, 0x8000},    {pc16_site, r_mips_pc16, 7, 0},
            {highest_site, r_mips_highest, 8, 0}, {higher_site, r_mips_higher, 8, 0},
            {compose_hi, r_mips_hi16, 8, 0},      {compose_lo, r_mips_lo16, 8, 0},
        };

        return spec;
    }

    void check_rela(const arena& a, const astia::elf::loader::image& loaded) {
        ASTIA_CHECK(loaded.loaded == astia::elf::loader::kind::relocatable);
        ASTIA_CHECK(a.unmapped == 1);
        ASTIA_CHECK(a.resolve_calls == 0);

        const u8* const text = static_cast<const u8*>(loaded.base);

        ASTIA_CHECK(get_u64(text, mips64_site) == abs64_address + 0x1234u);
        ASTIA_CHECK(get_u32(text, mips32_site) == 0x123458acu);

        const u64 branch_symbol = reinterpret_cast<u64>(text) + 0x20;
        const u64 branch_value  = branch_symbol + 0x10;

        ASTIA_CHECK(get_u32(text, mips26_site) ==
                    (0x0c000000u | (static_cast<u32>(branch_value >> 2) & 0x03ffffffu)));

        // binutils resolves each RELA entry with its own addend: the HI16
        // uses 0x11110000 (HI = 0x1112) and the LO16 uses 0x8000 (LO = 0xffff).
        ASTIA_CHECK((get_u32(text, hi_site) & 0xffffu) == 0x1112u);
        ASTIA_CHECK((get_u32(text, lo_site) & 0xffffu) == 0xffffu);

        // R_MIPS_PC16 with A = 0: S - P.
        const i64 pc16_value = static_cast<i64>(reinterpret_cast<u64>(text) + 0x40) -
                               static_cast<i64>(reinterpret_cast<u64>(text) + pc16_site);

        ASTIA_CHECK((get_u32(text, pc16_site) & 0xffffu) ==
                    (static_cast<u32>(pc16_value >> 2) & 0xffffu));

        // %highest/%higher/%hi/%lo of compose_target: the carries from the
        // lower fields are folded into the upper ones.
        const u32 highest = get_u32(text, highest_site) & 0xffffu;
        const u32 higher  = get_u32(text, higher_site) & 0xffffu;
        const u32 hi      = get_u32(text, compose_hi) & 0xffffu;
        const u32 lo      = get_u32(text, compose_lo) & 0xffffu;

        ASTIA_CHECK(
            highest ==
            (static_cast<u32>((compose_value + 0x800080008000ull) >> 48) & 0xffffu));
        ASTIA_CHECK(higher ==
                    (static_cast<u32>((compose_value + 0x80008000ull) >> 32) & 0xffffu));
        ASTIA_CHECK(hi ==
                    (static_cast<u32>((compose_value + 0x8000ull) >> 16) & 0xffffu));
        ASTIA_CHECK(lo == (static_cast<u32>(compose_value) & 0xffffu));

        // Reassembling the sequence with sign-extended immediates must give
        // the symbol value back.
        const u64 reassembled =
            (static_cast<u64>(highest) << 48) +
            (static_cast<u64>(static_cast<i64>(static_cast<i16>(higher))) << 32) +
            (static_cast<u64>(static_cast<i64>(static_cast<i16>(hi))) << 16) +
            static_cast<u64>(static_cast<i64>(static_cast<i16>(lo)));

        ASTIA_CHECK(reassembled == compose_value);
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

ASTIA_TEST(mips64_rel_relocations_patch_fields) {
    arena                     a;
    astia::elf::loader::image loaded{};

    const std::vector<u8> image = build(rel_spec());

    const bool ok = load(image, a, loaded);

    ASTIA_CHECK(ok);

    if (!ok)
        return;

    check_rel(a, loaded);
}

ASTIA_TEST(mips64_rela_relocations_use_explicit_addends) {
    arena                     a;
    astia::elf::loader::image loaded{};

    const std::vector<u8> image = build(rela_spec());

    const bool ok = load(image, a, loaded);

    ASTIA_CHECK(ok);

    if (!ok)
        return;

    check_rela(a, loaded);
}

ASTIA_TEST(mips64_relocations_reject_unpaired_hi16) {
    module_spec spec = base_spec();

    // Only REL defers HI16 to a later LO16: RELA resolves each entry with its
    // own addend, so an unpaired HI16 is a REL-only rejection.
    spec.rela = false;

    spec.symbols.push_back(
        {"hi_pair", 0, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

    put_u32(spec.text, hi_site, 0x3c000000u);

    spec.relocs = {{hi_site, r_mips_hi16, 3, 0}};

    load_fails(spec);
}

ASTIA_TEST(mips64_rel_higher_reads_the_unsigned_field) {
    module_spec spec = base_spec();

    spec.rela = false;

    spec.symbols.push_back(
        {"abs_high", 0x7fff0000u, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

    put_u32(spec.text, higher_site, 0x3c00ffffu);

    spec.relocs = {{higher_site, r_mips_higher, 3, 0}};

    arena                     a;
    astia::elf::loader::image loaded{};

    const std::vector<u8> image = build(spec);

    ASTIA_CHECK(load(image, a, loaded));

    const u8* const text = static_cast<const u8*>(loaded.base);

    // S=0x7fff0000, A=0xffff read UNSIGNED: the low addend carries into bit
    // 32, so the field is 0x0001.  A sign-extended A (-1) would give 0x0000.
    ASTIA_CHECK((get_u32(text, higher_site) & 0xffffu) == 0x0001u);
}

ASTIA_TEST(mips64_relocations_reject_64_slot_too_small) {
    module_spec spec = base_spec();

    spec.rela = true;

    spec.symbols.push_back(
        {"abs64_target", 0, 0, symbol_info(stb_local, stt_object), 0, shn_abs});

    spec.relocs = {{text_size - 4, r_mips_64, 3, 0}};

    load_fails(spec);
}

ASTIA_TEST(mips64_relocations_reject_misaligned_pc16) {
    module_spec spec = base_spec();

    spec.rela = true;

    spec.symbols.push_back(
        {"pc16_target", 0x40, 0, symbol_info(stb_local, stt_object), 0, text_section});

    put_u32(spec.text, pc16_site, 0x10000000u);

    spec.relocs = {{pc16_site, r_mips_pc16, 3, 1}};

    load_fails(spec);
}
