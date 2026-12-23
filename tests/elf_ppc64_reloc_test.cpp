// Host tests for the shared PowerPC64 (ELFv2) relocation code, focused on
// R_PPC64_REL24.
//
// The loader's per-port relocation tables are selected by the port's compiler
// macro, so an x86_64 host build never compiles the PPC64 cases.  This target
// rebuilds the shipping loader sources for the PPC64 port (see
// ASTIA_ELF_TEST_PPC64 in tests/CMakeLists.txt) and drives synthetic
// big-endian ELF64 ET_REL objects through load_relocatable.
//
// REL24 is a 24-bit signed BYTE displacement in the LI field (bits 2..25),
// unlike a naive delta >> 2: the #859 fix made that explicit.  The loader also
// bounces an external call through a 16-byte stub (`lis r12, hi; ori r12, r12,
// lo; mtctr r12; bctr`) because the callee may be out of branch range; the
// branch to the stub must not re-apply the addend (the stub already carries
// S + A).  Both forms, the `.TOC.` exclusion, the concrete site from the #858
// review probe and the LI range bounds are checked here.

#include <astia/elf.hpp>

#include "test.hpp"

#include <vector>

namespace {
    using u8  = astia::u8;
    using u16 = astia::u16;
    using u32 = astia::u32;
    using u64 = astia::u64;
    using i32 = astia::i32;
    using i64 = astia::i64;
    using usz = astia::usz;

    // ELF64 structure constants (System V ABI).
    constexpr u16 em_ppc64      = 21;
    constexpr u32 sht_progbits  = 1;
    constexpr u32 sht_symtab    = 2;
    constexpr u32 sht_strtab    = 3;
    constexpr u32 sht_rela      = 4;
    constexpr u32 shf_write     = 1u << 0;
    constexpr u32 shf_alloc     = 1u << 1;
    constexpr u32 shf_execinstr = 1u << 2;
    constexpr u16 shn_undef     = 0;

    constexpr u8 stb_local  = 0;
    constexpr u8 stb_global = 1;
    constexpr u8 stt_notype = 0;
    constexpr u8 stt_func   = 2;

    // R_PPC64_REL24 (ELFv2 ABI).
    constexpr u32 r_ppc64_rel24 = 10;

    constexpr u16 text_section = 1;

    constexpr u32 text_size              = 0x40;
    constexpr u32 call_site_addend_zero  = 0x00;
    constexpr u32 call_site_addend_eight = 0x04;

    constexpr u32 bl_instruction = 0x48000001u; // bl, LI = 0

    constexpr u64 ext_address = 0x12345000ull;

    constexpr u32 stub_offset = (text_size + 15) & ~15u;

    u8 symbol_info(u8 bind, u8 type) {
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
        std::vector<u8>         toc;
    };

    u32 append(std::vector<u8>& image, const std::vector<u8>& data, usz align) {
        while (image.size() % align != 0) {
            image.push_back(0);
        }

        const u32 offset = static_cast<u32>(image.size());

        image.insert(image.end(), data.begin(), data.end());

        return offset;
    }

    /// One big-endian ELF64 ET_REL image: an executable .text, a symbol table
    /// and one .rela.text section patching it.  A non-empty `toc` adds an
    /// allocated writable .toc section, which the loader uses as the base for
    /// an undefined `.TOC.` symbol.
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

        std::vector<u8> rela(spec.relocs.size() * 24, 0);

        for (usz i = 0; i < spec.relocs.size(); ++i) {
            const relocation& r = spec.relocs[i];

            const usz at = i * 24;

            put_u64(rela, at, r.offset);
            put_u64(rela, at + 8,
                    (static_cast<u64>(r.symbol) << 32) | (r.type & 0xffffffffu));
            put_u64(rela, at + 16, static_cast<u64>(r.addend));
        }

        std::vector<const char*> section_names = {"",        ".text",     ".symtab",
                                                  ".strtab", ".shstrtab", ".rela.text"};

        if (!spec.toc.empty())
            section_names.push_back(".toc");

        std::vector<u8>  shstrtab;
        std::vector<u32> section_name_offsets;

        for (const char* name : section_names) {
            section_name_offsets.push_back(static_cast<u32>(shstrtab.size()));

            for (const char* p = name; *p != '\0'; ++p) {
                shstrtab.push_back(static_cast<u8>(*p));
            }

            shstrtab.push_back(0);
        }

        std::vector<u8> image(64, 0); // Elf64_Ehdr

        const u32 text_offset   = append(image, spec.text, 8);
        const u32 symtab_offset = append(image, symtab, 8);
        const u32 strtab_offset = append(image, strtab, 1);
        const u32 shstr_offset  = append(image, shstrtab, 1);
        const u32 rela_offset   = append(image, rela, 8);
        const u32 toc_offset    = spec.toc.empty() ? 0 : append(image, spec.toc, 8);

        while (image.size() % 8 != 0) {
            image.push_back(0);
        }

        const u32 shoff = static_cast<u32>(image.size());
        const u16 shnum = static_cast<u16>(section_names.size());

        image.resize(image.size() + static_cast<usz>(shnum) * 64, 0);

        image[0] = 0x7f;
        image[1] = 'E';
        image[2] = 'L';
        image[3] = 'F';
        image[4] = 2; // ELFCLASS64
        image[5] = 2; // ELFDATA2MSB
        image[6] = 1; // EV_CURRENT

        put_u16(image, 16, 1); // ET_REL
        put_u16(image, 18, em_ppc64);
        put_u32(image, 20, 1); // e_version is 32-bit; a u16 write lands shifted
        put_u64(image, 40, shoff);
        put_u16(image, 52, 64); // e_ehsize
        put_u16(image, 58, 64); // e_shentsize
        put_u16(image, 60, shnum);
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

        std::vector<section> sections;

        sections.push_back({0, 0, 0, 0, 0, 0, 0, 0, 0});
        sections.push_back({section_name_offsets[1], sht_progbits,
                            shf_alloc | shf_execinstr, text_offset,
                            static_cast<u64>(spec.text.size()), 0, 0, 8, 0});
        sections.push_back({section_name_offsets[2], sht_symtab, 0, symtab_offset,
                            static_cast<u64>(symtab.size()), 3, 1, 8, 24});
        sections.push_back({section_name_offsets[3], sht_strtab, 0, strtab_offset,
                            static_cast<u64>(strtab.size()), 0, 0, 1, 0});
        sections.push_back({section_name_offsets[4], sht_strtab, 0, shstr_offset,
                            static_cast<u64>(shstrtab.size()), 0, 0, 1, 0});
        sections.push_back({section_name_offsets[5], sht_rela, 0, rela_offset,
                            static_cast<u64>(rela.size()), 2, 1, 8, 24});

        if (!spec.toc.empty())
            sections.push_back({section_name_offsets[6], sht_progbits,
                                shf_alloc | shf_write, toc_offset,
                                static_cast<u64>(spec.toc.size()), 0, 0, 8, 0});

        for (usz i = 0; i < sections.size(); ++i) {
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
        explicit arena(usz bytes = 1 << 16) : storage(bytes), back(bytes) {}

        std::vector<u8> storage;
        usz             front         = 0;
        usz             back          = 0;
        usz             unmapped      = 0;
        usz             resolve_calls = 0;

        void reset() {
            front         = 0;
            unmapped      = 0;
            resolve_calls = 0;
        }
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

        void* const address = a->storage.data() + offset;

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

    /// The loader only accepts a module whose entry looks like a coroutine:
    /// a global `_Z11module_mainv` function plus a `<entry>.resume` frame
    /// symbol in executable text.  A module with just the entry symbol is
    /// rejected late with a plain false, so every image here carries both.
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

        return bl_instruction | (delta & 0x03fffffcu);
    }

    ASTIA_TEST(ppc64_rel24_stub_without_addend) {
        module_spec spec;

        spec.text    = rel24_text();
        spec.symbols = rel24_symbols();
        spec.relocs  = {{call_site_addend_zero, r_ppc64_rel24, 3, 0}};

        const std::vector<u8> image = build(spec);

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

    ASTIA_TEST(ppc64_rel24_stub_with_addend) {
        constexpr i64 addend = 8;

        module_spec spec;

        spec.text    = rel24_text();
        spec.symbols = rel24_symbols();
        spec.relocs  = {{call_site_addend_eight, r_ppc64_rel24, 3, addend}};

        const std::vector<u8> image = build(spec);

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

    ASTIA_TEST(ppc64_rel24_toc_symbol_does_not_take_stub) {
        module_spec spec;

        spec.text    = rel24_text();
        spec.symbols = rel24_symbols();
        spec.toc     = std::vector<u8>(64, 0);

        // Index 4: the undefined `.TOC.` global every PPC module object carries.
        spec.symbols.push_back(
            {".TOC.", 0, 0, symbol_info(stb_global, stt_notype), 0, shn_undef});

        spec.relocs = {{call_site_addend_zero, r_ppc64_rel24, 4, 0},
                       {call_site_addend_eight, r_ppc64_rel24, 3, 0}};

        const std::vector<u8> image = build(spec);

        arena                     a;
        astia::elf::loader::image loaded{};

        ASTIA_CHECK(load(image, a, loaded));
        ASTIA_CHECK(loaded.loaded == astia::elf::loader::kind::relocatable);

        // `.TOC.` resolves to the module's own TOC base, never through the
        // environment's symbol resolver.
        ASTIA_CHECK(a.resolve_calls == 1);

        const u8* const text_base = static_cast<const u8*>(loaded.base);

        // .toc is the only non-executable allocated section, so it starts at
        // exec_size and `.TOC.` is its base plus the ELFv2 0x8000 bias.
        const u32 toc_base = static_cast<u32>(loaded.exec_size + 0x8000);

        // The `.TOC.` call branches straight at the TOC base and consumes no
        // stub slot; the following external call gets the first stub.  If the
        // counting and apply passes disagreed about `.TOC.`, either this load
        // would fail (too few stubs reserved) or the branch below would land on
        // a stub instead.
        ASTIA_CHECK(get_u32(text_base, call_site_addend_zero) ==
                    branch_to(call_site_addend_zero, toc_base));
        ASTIA_CHECK(get_u32(text_base, call_site_addend_eight) ==
                    branch_to(call_site_addend_eight, stub_offset));

        ASTIA_CHECK(get_u32(text_base, stub_offset + 0) == 0x3d801234u);
        ASTIA_CHECK(get_u32(text_base, stub_offset + 4) == 0x618c5000u);
    }

    // The concrete site from the #858 review probe (348/348 patched REL24
    // sites decode exactly with the fixed encoding): P=0x341c, S=0xb5b0,
    // delta=0x8194 -> 0x48008195 decodes to 0xb5b0; the old delta>>2 encoding
    // wrote 0x48002065, which decodes to 0x5480 (~4x short).
    ASTIA_TEST(ppc64_rel24_concrete_probe_site) {
        constexpr u32 probe_text_size = 0xb600;
        constexpr u32 probe_site      = 0x341c;
        constexpr u32 probe_target    = 0xb5b0;

        std::vector<u8> text(probe_text_size, 0);

        put_u32(text, probe_site, bl_instruction);

        module_spec spec;

        spec.text    = text;
        spec.symbols = {
            {"_Z11module_mainv", 0, 8, symbol_info(stb_global, stt_func), 0,
             text_section},
            {"_Z11module_mainv.resume", 8, 8, symbol_info(stb_local, stt_func), 0,
             text_section},
            {"probe_target", probe_target, 8, symbol_info(stb_local, stt_func), 0,
             text_section},
        };
        spec.relocs = {{probe_site, r_ppc64_rel24, 3, 0}};

        const std::vector<u8> image = build(spec);

        arena                     a;
        astia::elf::loader::image loaded{};

        ASTIA_CHECK(load(image, a, loaded));
        ASTIA_CHECK(loaded.loaded == astia::elf::loader::kind::relocatable);

        const u8* const text_base = static_cast<const u8*>(loaded.base);

        const u32 instr = get_u32(text_base, probe_site);

        ASTIA_CHECK(instr == 0x48008195u);

        // The LI field is a byte displacement: sign-extend bits 2..25.
        const i32 li = static_cast<i32>((instr & 0x03fffffcu) << 6) >> 6;

        ASTIA_CHECK(static_cast<u32>(probe_site + static_cast<u32>(li)) == probe_target);

        // The old word-displacement encoding would have written delta >> 2
        // and landed at 0x5480.
        ASTIA_CHECK(probe_site + ((0x8194u >> 2) & 0x03fffffcu) == 0x5480u);
    }

    // LI range bounds: the field is +-2^25 bytes.  The largest positive
    // displacement (0x1fffffc) must be accepted and the next word rejected.
    // Text this large is the only way to reach the bound with real symbols.
    ASTIA_TEST(ppc64_rel24_range_bounds) {
        constexpr u32 big_text_size = 0x2000010;
        constexpr u32 edge_target   = 0x1fffffc;
        constexpr u32 over_target   = 0x2000000;

        std::vector<u8> text(big_text_size, 0);

        put_u32(text, 0, bl_instruction);

        const std::vector<symbol> common = {
            {"_Z11module_mainv", 0, 8, symbol_info(stb_global, stt_func), 0,
             text_section},
            {"_Z11module_mainv.resume", 8, 8, symbol_info(stb_local, stt_func), 0,
             text_section},
        };

        arena a(36u << 20);

        {
            module_spec spec;

            spec.text    = text;
            spec.symbols = common;

            spec.symbols.push_back({"far", edge_target, 4,
                                    symbol_info(stb_local, stt_func), 0, text_section});

            spec.relocs = {{0, r_ppc64_rel24, 3, 0}};

            const std::vector<u8> image = build(spec);

            astia::elf::loader::image loaded{};

            ASTIA_CHECK(load(image, a, loaded));
            ASTIA_CHECK(get_u32(static_cast<const u8*>(loaded.base), 0) ==
                        (bl_instruction | (edge_target & 0x03fffffcu)));
        }

        a.reset();

        {
            module_spec spec;

            spec.text    = text;
            spec.symbols = common;

            spec.symbols.push_back({"far", over_target, 4,
                                    symbol_info(stb_local, stt_func), 0, text_section});

            spec.relocs = {{0, r_ppc64_rel24, 3, 0}};

            const std::vector<u8> image = build(spec);

            astia::elf::loader::image loaded{};

            ASTIA_CHECK(!load(image, a, loaded));
        }
    }

    // A displacement that is not word-aligned cannot be encoded in LI.
    ASTIA_TEST(ppc64_rel24_rejects_misaligned_target) {
        module_spec spec;

        spec.text    = rel24_text();
        spec.symbols = rel24_symbols();

        spec.symbols.push_back(
            {"odd", 0x05, 4, symbol_info(stb_local, stt_func), 0, text_section});

        spec.relocs = {{call_site_addend_zero, r_ppc64_rel24, 4, 0}};

        // site 0x00, symbol 0x05: delta 5 is not 4-byte aligned.
        const std::vector<u8> image = build(spec);

        arena                     a;
        astia::elf::loader::image loaded{};

        ASTIA_CHECK(!load(image, a, loaded));
    }
} // namespace
