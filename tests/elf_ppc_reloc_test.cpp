// Host tests for the shared PowerPC relocation code, focused on R_PPC_REL24.
//
// The loader's REL24 case bounces an external call through a 16-byte stub
// (`lis r12, hi; ori r12, r12, lo; mtctr r12; bctr`) because the callee may be
// out of the 24-bit branch range.  The branch to that stub must not re-apply
// the relocation addend - the stub already carries S + A - so both an addend
// of zero and a nonzero addend are checked here.  The loader sources are
// rebuilt for the PPC32 port (ASTIA_ELF_TEST_PPC32) so the stub reservation
// code, which the host build would otherwise compile out, runs on the host.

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

    constexpr u16 em_ppc        = 20;
    constexpr u32 sht_progbits  = 1;
    constexpr u32 sht_symtab    = 2;
    constexpr u32 sht_strtab    = 3;
    constexpr u32 sht_rela      = 4;
    constexpr u32 shf_alloc     = 1u << 1;
    constexpr u32 shf_execinstr = 1u << 2;
    constexpr u16 shn_undef     = 0;

    constexpr u8 stb_local  = 0;
    constexpr u8 stb_global = 1;
    constexpr u8 stt_func   = 2;

    constexpr u32 r_ppc_rel24 = 10;

    constexpr u16 text_section = 1;

    constexpr u32 text_size              = 0x40;
    constexpr u32 call_site_addend_zero  = 0x00;
    constexpr u32 call_site_addend_eight = 0x04;

    constexpr u32 bl_instruction = 0x48000001u; // bl, LI = 0

    constexpr u64 ext_address = 0x12345000ull;

    constexpr u32 stub_offset = (text_size + 15) & ~15u;
    constexpr u32 stub_stride = 16;

    u8 symbol_info(u8 bind, u8 type) {
        return static_cast<u8>((bind << 4) | type);
    }

    void put_u16(std::vector<u8>& data, usz offset, u16 value) {
        data[offset + 0] = static_cast<u8>(value >> 8);
        data[offset + 1] = static_cast<u8>(value);
    }

    void put_u32(std::vector<u8>& data, usz offset, u32 value) {
        data[offset + 0] = static_cast<u8>(value >> 24);
        data[offset + 1] = static_cast<u8>(value >> 16);
        data[offset + 2] = static_cast<u8>(value >> 8);
        data[offset + 3] = static_cast<u8>(value);
    }

    u32 get_u32(const u8* data, usz offset) {
        return (static_cast<u32>(data[offset + 0]) << 24) |
               (static_cast<u32>(data[offset + 1]) << 16) |
               (static_cast<u32>(data[offset + 2]) << 8) |
               static_cast<u32>(data[offset + 3]);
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

    u32 append(std::vector<u8>& image, const std::vector<u8>& data, usz align) {
        while (image.size() % align != 0) {
            image.push_back(0);
        }

        const u32 offset = static_cast<u32>(image.size());

        image.insert(image.end(), data.begin(), data.end());

        return offset;
    }

    /// One big-endian ELF32 ET_REL image: an executable .text, a symbol table
    /// and one .rela.text section patching it.
    std::vector<u8> build_module(const std::vector<u8>&         text,
                                 const std::vector<symbol>&     symbols,
                                 const std::vector<relocation>& relocations) {
        std::vector<u8>  strtab(1, 0);
        std::vector<u32> symbol_names;

        for (const symbol& s : symbols) {
            symbol_names.push_back(static_cast<u32>(strtab.size()));

            for (const char* p = s.name; *p != '\0'; ++p) {
                strtab.push_back(static_cast<u8>(*p));
            }

            strtab.push_back(0);
        }

        std::vector<u8> symtab(16, 0); // index 0 is the reserved null symbol

        for (usz i = 0; i < symbols.size(); ++i) {
            const symbol& s = symbols[i];

            std::vector<u8> entry(16, 0);

            put_u32(entry, 0, symbol_names[i]);
            put_u32(entry, 4, s.value);
            put_u32(entry, 8, s.size);

            entry[12] = s.info;
            entry[13] = s.other;

            put_u16(entry, 14, s.shndx);

            symtab.insert(symtab.end(), entry.begin(), entry.end());
        }

        std::vector<u8> rela(relocations.size() * 12, 0);

        for (usz i = 0; i < relocations.size(); ++i) {
            const relocation& r = relocations[i];

            const usz at = i * 12;

            put_u32(rela, at, r.offset);
            put_u32(rela, at + 4, (r.symbol << 8) | (r.type & 0xffu));
            put_u32(rela, at + 8, static_cast<u32>(r.addend));
        }

        const char* const section_names[] = {"",        ".text",     ".symtab",
                                             ".strtab", ".shstrtab", ".rela.text"};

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

        const u32 text_offset   = append(image, text, 4);
        const u32 symtab_offset = append(image, symtab, 4);
        const u32 strtab_offset = append(image, strtab, 1);
        const u32 shstr_offset  = append(image, shstrtab, 1);
        const u32 rela_offset   = append(image, rela, 4);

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
        put_u16(image, 18, em_ppc);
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
             text_offset, static_cast<u32>(text.size()), 0, 0, 4, 0},
            {section_name_offsets[2], sht_symtab, 0, symtab_offset,
             static_cast<u32>(symtab.size()), 3, 1, 4, 16},
            {section_name_offsets[3], sht_strtab, 0, strtab_offset,
             static_cast<u32>(strtab.size()), 0, 0, 1, 0},
            {section_name_offsets[4], sht_strtab, 0, shstr_offset,
             static_cast<u32>(shstrtab.size()), 0, 0, 1, 0},
            {section_name_offsets[5], sht_rela, 0, rela_offset,
             static_cast<u32>(rela.size()), 2, 1, 4, 12},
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

        if (name_eq(name, "ext"))
            return ext_address;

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

    std::vector<u8> rel24_text() {
        std::vector<u8> text(text_size, 0);

        put_u32(text, call_site_addend_zero, bl_instruction);
        put_u32(text, call_site_addend_eight, bl_instruction);

        return text;
    }

    std::vector<symbol> rel24_symbols() {
        return {
            {"_Z11module_mainv", 0, 8, symbol_info(stb_global, stt_func), 0,
             text_section},
            {"_Z11module_mainv.resume", 8, 8, symbol_info(stb_local, stt_func), 0,
             text_section},
            {"ext", 0, 0, symbol_info(stb_global, stt_func), 0, shn_undef},
        };
    }

    /// Branch encoded at `site` must reach `stub` (block-relative), keeping
    /// the LK bit.
    u32 branch_to(u32 site, u32 stub) {
        const u32 delta = stub - site;

        return 0x48000001u | (delta & 0x03fffffcu);
    }

    ASTIA_TEST(ppc_rel24_stub_without_addend) {
        const std::vector<u8> image = build_module(
            rel24_text(), rel24_symbols(), {{call_site_addend_zero, r_ppc_rel24, 3, 0}});

        arena                     a;
        astia::elf::loader::image loaded{};

        ASTIA_CHECK(load(image, a, loaded));
        ASTIA_CHECK(loaded.loaded == astia::elf::loader::kind::relocatable);
        ASTIA_CHECK(a.resolve_calls == 1);
        ASTIA_CHECK(a.unmapped == 1);

        const u8* const text = static_cast<const u8*>(loaded.base);

        ASTIA_CHECK(get_u32(text, call_site_addend_zero) ==
                    branch_to(call_site_addend_zero, stub_offset));

        // lis r12, 0x1234; ori r12, r12, 0x5000; mtctr r12; bctr
        ASTIA_CHECK(get_u32(text, stub_offset + 0) == 0x3d801234u);
        ASTIA_CHECK(get_u32(text, stub_offset + 4) == 0x618c5000u);
        ASTIA_CHECK(get_u32(text, stub_offset + 8) == 0x7d8903a6u);
        ASTIA_CHECK(get_u32(text, stub_offset + 12) == 0x4e800420u);
    }

    ASTIA_TEST(ppc_rel24_stub_with_addend) {
        constexpr i32 addend = 8;

        const std::vector<u8> image =
            build_module(rel24_text(), rel24_symbols(),
                         {{call_site_addend_eight, r_ppc_rel24, 3, addend}});

        arena                     a;
        astia::elf::loader::image loaded{};

        ASTIA_CHECK(load(image, a, loaded));
        ASTIA_CHECK(loaded.loaded == astia::elf::loader::kind::relocatable);

        const u8* const text = static_cast<const u8*>(loaded.base);

        // The stub carries S + A, so the branch to it is a plain stub - P
        // delta: adding the addend again would land in the middle of the stub.
        ASTIA_CHECK(get_u32(text, call_site_addend_eight) ==
                    branch_to(call_site_addend_eight, stub_offset));

        const u32 target = static_cast<u32>(ext_address) + static_cast<u32>(addend);

        ASTIA_CHECK(get_u32(text, stub_offset + 0) == (0x3d800000u | (target >> 16)));
        ASTIA_CHECK(get_u32(text, stub_offset + 4) == (0x618c0000u | (target & 0xffffu)));
    }
} // namespace
