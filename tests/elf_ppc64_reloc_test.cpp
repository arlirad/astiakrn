// Host tests for the shared PPC64 relocation code.
//
// R_PPC64_REL24 patches the LI field of a PowerPC branch: a 24-bit signed
// BYTE displacement in bits 2..25 (AArch64/ARM count words there, PowerPC
// does not).  The loader is machine-dispatched, so this target rebuilds the
// shipping loader sources for the PPC64 port (ASTIA_ELF_TEST_PPC64) and
// drives synthetic big-endian ELF64 ET_REL objects through load_relocatable.

#include <astia/elf.hpp>

#include "test.hpp"

#include <cstdio>
#include <vector>

namespace {
    using u8  = astia::u8;
    using u16 = astia::u16;
    using u32 = astia::u32;
    using u64 = astia::u64;
    using i64 = astia::i64;
    using usz = astia::usz;

    constexpr u16 em_ppc64       = 21;
    constexpr u32 sht_progbits  = 1;
    constexpr u32 sht_symtab    = 2;
    constexpr u32 sht_strtab    = 3;
    constexpr u32 sht_rela      = 4;
    constexpr u32 shf_alloc     = 1u << 1;
    constexpr u32 shf_execinstr = 1u << 2;
    constexpr u8  stb_local     = 0;
    constexpr u8  stb_global    = 1;
    constexpr u8  stt_func      = 2;
    constexpr u16 shn_undef     = 0;
    constexpr u16 shn_abs       = 0xfff1;
    constexpr u32 r_ppc64_rel24 = 10;

    // `bl` (opcode 18, LK=1) with LI = 0.
    constexpr u32 branch_bl = 0x48000001u;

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

    struct symbol {
        const char* name;
        u64         value;
        u64         size;
        u8          info;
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
    };

    u32 append(std::vector<u8>& image, const std::vector<u8>& data, usz align) {
        while (image.size() % align != 0) {
            image.push_back(0);
        }

        const u32 offset = static_cast<u32>(image.size());

        image.insert(image.end(), data.begin(), data.end());

        return offset;
    }

    // ELF64 big-endian ET_REL: .text, .rela.text, .symtab, .strtab, .shstrtab.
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

        std::vector<u8> symtab(24, 0);

        for (usz i = 0; i < spec.symbols.size(); ++i) {
            const symbol& s = spec.symbols[i];

            std::vector<u8> entry(24, 0);

            put_u32(entry, 0, symbol_names[i]);

            entry[4] = s.info;

            put_u16(entry, 6, s.shndx);
            put_u64(entry, 8, s.value);
            put_u64(entry, 16, s.size);

            symtab.insert(symtab.end(), entry.begin(), entry.end());
        }

        std::vector<u8> rel_data(spec.relocs.size() * 24, 0);

        for (usz i = 0; i < spec.relocs.size(); ++i) {
            const relocation& r  = spec.relocs[i];
            const usz         at = i * 24;

            put_u64(rel_data, at, r.offset);
            put_u64(rel_data, at + 8,
                    (static_cast<u64>(r.symbol) << 32) | (r.type & 0xffffffffu));
            put_u64(rel_data, at + 16, static_cast<u64>(r.addend));
        }

        const char* const section_names[] = {"",         ".text", ".rela.text",
                                            ".symtab", ".strtab", ".shstrtab"};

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
        const u32 rel_offset    = append(image, rel_data, 8);
        const u32 symtab_offset = append(image, symtab, 8);
        const u32 strtab_offset = append(image, strtab, 1);
        const u32 shstr_offset  = append(image, shstrtab, 1);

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
        put_u16(image, 18, em_ppc64);
        put_u32(image, 20, 1);
        put_u64(image, 40, shoff);
        put_u16(image, 52, 64);
        put_u16(image, 58, 64);
        put_u16(image, 60, 6);
        put_u16(image, 62, 5); // .shstrtab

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
            {section_name_offsets[2], sht_rela, 0, rel_offset,
             static_cast<u64>(rel_data.size()), 3, 1, 8, 24},
            {section_name_offsets[3], sht_symtab, 0, symtab_offset,
             static_cast<u64>(symtab.size()), 4, 1, 8, 24},
            {section_name_offsets[4], sht_strtab, 0, strtab_offset,
             static_cast<u64>(strtab.size()), 0, 0, 1, 0},
            {section_name_offsets[5], sht_strtab, 0, shstr_offset,
             static_cast<u64>(shstrtab.size()), 0, 0, 1, 0},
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
        usz front    = 0;
        usz back     = sizeof(storage);
        usz unmapped = 0;
    };

    void* arena_map(void* ctx, astia::u64, astia::usz size, astia::usz align, bool fixed) {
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

        return address;
    }

    void arena_unmap(void* ctx, void*, astia::usz) {
        ++static_cast<arena*>(ctx)->unmapped;
    }

    astia::u64 arena_resolve(void*, const char*) {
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

        spec.text.assign(32, 0);

        put_u32(spec.text, 0, branch_bl);

        spec.symbols = {
            {"_Z11module_mainv", 0, 8, symbol_info(stb_global, stt_func), 1},
            {"branch_target", 8, 0, symbol_info(stb_local, stt_func), 1},
        };

        return spec;
    }
} // namespace

ASTIA_TEST(ppc64_rel24_stores_a_byte_displacement)
{
    arena                     a;
    astia::elf::loader::image loaded{};

    module_spec spec = base_spec();

    spec.relocs = {{0, r_ppc64_rel24, 2, 0}};

    const bool ok = load(build(spec), a, loaded);

    ASTIA_CHECK(ok);

    if (!ok)
        return;

    const auto* text = static_cast<const u8*>(loaded.base);

    // delta = (text + 8) - text = 8 bytes: LI carries 8, not 2 words.
    ASTIA_CHECK(get_u32(text, 0) == (branch_bl | 8u));
}

ASTIA_TEST(ppc64_rel24_adds_the_rela_addend)
{
    arena                     a;
    astia::elf::loader::image loaded{};

    module_spec spec = base_spec();

    spec.relocs = {{0, r_ppc64_rel24, 2, 4}};

    const bool ok = load(build(spec), a, loaded);

    ASTIA_CHECK(ok);

    if (!ok)
        return;

    const auto* text = static_cast<const u8*>(loaded.base);

    ASTIA_CHECK(get_u32(text, 0) == (branch_bl | 12u));
}

ASTIA_TEST(ppc64_rel24_cross_toc_stub_carries_the_addend)
{
    arena                     a;
    astia::elf::loader::image loaded{};

    module_spec spec;

    spec.text.assign(32, 0);
    put_u32(spec.text, 0, branch_bl);

    // An undefined symbol outside .TOC. goes through a stub.
    spec.symbols = {
        {"_Z11module_mainv", 0, 8, symbol_info(stb_global, stt_func), 1},
        {"external_target", 0x4000, 0, symbol_info(stb_global, stt_func), shn_undef},
    };
    spec.relocs = {{0, r_ppc64_rel24, 2, 4}};

    const bool ok = load(build(spec), a, loaded);

    ASTIA_CHECK(ok);

    if (!ok)
        return;

    const auto* text = static_cast<const u8*>(loaded.base);

    // The branch goes to the stub: a 4-byte-aligned byte displacement.
    const u32 li = get_u32(text, 0) & 0x03fffffcu;

    ASTIA_CHECK(li != 0);
    ASTIA_CHECK((li & 3u) == 0);

    // The stub must encode the full target (0x4000 + 4), not the bare
    // symbol: find its `mtctr r12` and check the lis/ori pair above it.
    bool stub_found = false;

    for (usz at = 0; at + 12 <= (1u << 16); at += 4) {
        if (get_u32(static_cast<const u8*>(loaded.base), at) != 0x7d8903a6u)
            continue;

        const u32 lis = get_u32(static_cast<const u8*>(loaded.base), at - 8);
        const u32 ori = get_u32(static_cast<const u8*>(loaded.base), at - 4);

        ASTIA_CHECK((lis & 0xffffu) == 0x0u);
        ASTIA_CHECK((ori & 0xffffu) == 0x4004u);

        stub_found = true;

        break;
    }

    ASTIA_CHECK(stub_found);
}
