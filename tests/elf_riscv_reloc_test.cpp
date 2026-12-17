// Host tests for the shared RISC-V relocation code.
//
// The loader's per-port relocation tables are selected by the port's compiler
// macro, so an x86_64 host build never compiles the R_RISCV cases.  This
// target rebuilds the shipping loader sources for the RISC-V32 port (see
// ASTIA_ELF_TEST_RISCV32 in tests/CMakeLists.txt) and drives a synthetic
// ELF32 ET_REL object through load_relocatable, checking the bytes every
// relocation writes.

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

    // ELF32 structure constants (System V ABI).
    constexpr u16 em_riscv      = 243;
    constexpr u32 sht_progbits  = 1;
    constexpr u32 sht_symtab    = 2;
    constexpr u32 sht_strtab    = 3;
    constexpr u32 sht_rela      = 4;
    constexpr u32 shf_alloc     = 1u << 1;
    constexpr u32 shf_execinstr = 1u << 2;
    constexpr u16 shn_abs       = 0xfff1;
    constexpr u8  stb_local     = 0;
    constexpr u8  stb_global    = 1;
    constexpr u8  stt_object    = 1;
    constexpr u8  stt_func      = 2;

    // RISC-V relocation types (psABI).
    constexpr u32 r_riscv_32           = 1;
    constexpr u32 r_riscv_64           = 2;
    constexpr u32 r_riscv_pcrel_hi20   = 23;
    constexpr u32 r_riscv_pcrel_lo12_i = 24;
    constexpr u32 r_riscv_pcrel_lo12_s = 25;
    constexpr u32 r_riscv_align        = 43;
    constexpr u32 r_riscv_rvc_branch   = 44;
    constexpr u32 r_riscv_rvc_jump     = 45;
    constexpr u32 r_riscv_relax        = 51;

    constexpr u16 text_section = 1;
    constexpr u16 data_section = 2;

    // Symbol indices of the positive object (index 0 is the null symbol).
    constexpr u32 sym_abs32       = 3;
    constexpr u32 sym_code_target = 4;
    constexpr u32 sym_hi_label    = 5;
    constexpr u32 sym_rvc_target  = 6;

    constexpr usz text_size = 0x1300;

    constexpr u32 hi_site         = 0x123c;
    constexpr u32 rvc_branch_site = 0x1248;
    constexpr u32 rvc_jump_site   = 0x124a;
    constexpr u32 abs32_site      = 0x1250;
    constexpr u32 abs64_site      = 0x1258;
    constexpr u32 boundary64_site = 0x12f0;
    constexpr u32 boundary32_site = text_size - 4;
    constexpr u32 align_site      = 0x1260;
    constexpr u32 code_target     = 0x20;
    constexpr u32 rvc_target      = 0x1200;
    constexpr u32 abs32_value     = 0x12345678;

    constexpr u8 symbol_info(u8 bind, u8 type) {
        return static_cast<u8>((bind << 4) | type);
    }

    void put_u16(std::vector<u8>& data, usz offset, u16 value) {
        data[offset]     = static_cast<u8>(value);
        data[offset + 1] = static_cast<u8>(value >> 8);
    }

    void put_u32(std::vector<u8>& data, usz offset, u32 value) {
        for (usz i = 0; i < 4; ++i) {
            data[offset + i] = static_cast<u8>(value >> (i * 8));
        }
    }

    u16 get_u16(const u8* data, usz offset) {
        return static_cast<u16>(static_cast<u16>(data[offset]) |
                                static_cast<u16>(data[offset + 1]) << 8);
    }

    u32 get_u32(const u8* data, usz offset) {
        u32 value = 0;

        for (usz i = 0; i < 4; ++i) {
            value |= static_cast<u32>(data[offset + i]) << (i * 8);
        }

        return value;
    }

    u64 get_u64(const u8* data, usz offset) {
        u64 value = 0;

        for (usz i = 0; i < 8; ++i) {
            value |= static_cast<u64>(data[offset + i]) << (i * 8);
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
        std::vector<u8>         data; // second alloc section, emitted when non-empty
        std::vector<symbol>     symbols;
        std::vector<relocation> relocs;      // applied by .rela.text
        std::vector<relocation> data_relocs; // applied by .rela.data
    };

    u32 append(std::vector<u8>& image, const std::vector<u8>& data, usz align) {
        while (image.size() % align != 0) {
            image.push_back(0);
        }

        const u32 offset = static_cast<u32>(image.size());

        image.insert(image.end(), data.begin(), data.end());

        return offset;
    }

    // Assemble an ELF32 little-endian ET_REL image with an executable .text
    // section, an optional second alloc section (.data), a symbol table and one
    // RELA section per alloc section that carries relocations.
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

        const auto make_rela = [](const std::vector<relocation>& relocs) {
            std::vector<u8> data;

            for (const relocation& r : relocs) {
                std::vector<u8> entry(12, 0);

                put_u32(entry, 0, r.offset);
                put_u32(entry, 4, (r.symbol << 8) | (r.type & 0xffu));
                put_u32(entry, 8, static_cast<u32>(r.addend));

                data.insert(data.end(), entry.begin(), entry.end());
            }

            return data;
        };

        const std::vector<u8> text_rela = make_rela(spec.relocs);
        const std::vector<u8> data_rela = make_rela(spec.data_relocs);

        const bool has_data      = !spec.data.empty();
        const bool has_data_rela = !spec.data_relocs.empty();

        // Section indices: .text stays first so text_section is always 1.  The
        // optional .data section follows it and pushes the metadata sections.
        const u16 symtab_index   = has_data ? 3 : 2;
        const u16 strtab_index   = static_cast<u16>(symtab_index + 1);
        const u16 shstrtab_index = static_cast<u16>(symtab_index + 2);

        const usz section_count = 6 + (has_data ? 1 : 0) + (has_data_rela ? 1 : 0);

        const char* const section_names[] = {"",           ".text",     ".data",
                                             ".symtab",    ".strtab",   ".shstrtab",
                                             ".rela.text", ".rela.data"};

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

        const u32 text_offset = append(image, spec.text, 4);
        u32       data_offset = 0;

        if (has_data)
            data_offset = append(image, spec.data, 4);

        const u32 symtab_offset    = append(image, symtab, 4);
        const u32 strtab_offset    = append(image, strtab, 1);
        const u32 shstr_offset     = append(image, shstrtab, 1);
        const u32 text_rela_offset = append(image, text_rela, 4);
        u32       data_rela_offset = 0;

        if (has_data_rela)
            data_rela_offset = append(image, data_rela, 4);

        while (image.size() % 4 != 0) {
            image.push_back(0);
        }

        const u32 shoff = static_cast<u32>(image.size());

        image.resize(image.size() + section_count * 40, 0);

        image[0] = 0x7f;
        image[1] = 'E';
        image[2] = 'L';
        image[3] = 'F';
        image[4] = 1; // ELFCLASS32
        image[5] = 1; // ELFDATA2LSB
        image[6] = 1; // EV_CURRENT

        put_u16(image, 16, 1); // ET_REL
        put_u16(image, 18, em_riscv);
        put_u16(image, 20, 1);
        put_u32(image, 32, shoff);
        put_u16(image, 40, 52);
        put_u16(image, 46, 40);
        put_u16(image, 48, static_cast<u16>(section_count));
        put_u16(image, 50, shstrtab_index);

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

        std::vector<section> sections;

        sections.push_back({0, 0, 0, 0, 0, 0, 0, 0, 0});
        sections.push_back({section_name_offsets[1], sht_progbits,
                            shf_alloc | shf_execinstr, text_offset,
                            static_cast<u32>(spec.text.size()), 0, 0, 4, 0});

        if (has_data)
            sections.push_back({section_name_offsets[2], sht_progbits, shf_alloc,
                                data_offset, static_cast<u32>(spec.data.size()), 0, 0, 4,
                                0});

        sections.push_back({section_name_offsets[3], sht_symtab, 0, symtab_offset,
                            static_cast<u32>(symtab.size()), strtab_index, 1, 4, 16});
        sections.push_back({section_name_offsets[4], sht_strtab, 0, strtab_offset,
                            static_cast<u32>(strtab.size()), 0, 0, 1, 0});
        sections.push_back({section_name_offsets[5], sht_strtab, 0, shstr_offset,
                            static_cast<u32>(shstrtab.size()), 0, 0, 1, 0});
        sections.push_back({section_name_offsets[6], sht_rela, 0, text_rela_offset,
                            static_cast<u32>(text_rela.size()), symtab_index,
                            text_section, 4, 12});

        if (has_data_rela)
            sections.push_back({section_name_offsets[7], sht_rela, 0, data_rela_offset,
                                static_cast<u32>(data_rela.size()), symtab_index,
                                data_section, 4, 12});

        for (usz i = 0; i < sections.size(); ++i) {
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
            {"abs32_target", abs32_value, 0, symbol_info(stb_local, stt_object), 0,
             shn_abs},
        };

        return spec;
    }

    module_spec positive_spec() {
        module_spec spec = base_spec();

        spec.symbols.push_back({"code_target", code_target, 0,
                                symbol_info(stb_local, stt_object), 0, text_section});
        spec.symbols.push_back(
            {"hi_site", hi_site, 0, symbol_info(stb_local, stt_object), 0, text_section});
        spec.symbols.push_back({"rvc_target", rvc_target, 0,
                                symbol_info(stb_local, stt_object), 0, text_section});

        put_u32(spec.text, hi_site, 0x00000097u);     // auipc ra, 0
        put_u32(spec.text, hi_site + 4, 0x00000093u); // addi ra, zero, 0
        put_u32(spec.text, hi_site + 8, 0x00112023u); // sw ra, 0(sp)
        put_u16(spec.text, rvc_branch_site, 0xd001u); // c.beqz a0, 0
        put_u16(spec.text, rvc_jump_site, 0xa001u);   // c.j 0

        spec.relocs = {
            {hi_site, r_riscv_pcrel_hi20, sym_code_target, 0},
            {hi_site + 4, r_riscv_pcrel_lo12_i, sym_hi_label, 0},
            {hi_site + 8, r_riscv_pcrel_lo12_s, sym_hi_label, 0},
            {rvc_branch_site, r_riscv_rvc_branch, sym_rvc_target, 0},
            {rvc_jump_site, r_riscv_rvc_jump, sym_rvc_target, 0},
            {abs32_site, r_riscv_32, sym_abs32, 0x100},
            {abs64_site, r_riscv_64, sym_abs32, 0x1000},
            {boundary64_site, r_riscv_64, sym_abs32, 0},
            {boundary32_site, r_riscv_32, sym_abs32, 0},
            {text_size, r_riscv_relax, 0, 0},
            {align_site, r_riscv_align, 0, 0},
        };

        return spec;
    }

    bool load_fails(const module_spec& spec, usz* resolve_calls = nullptr) {
        arena                     a;
        astia::elf::loader::image loaded{};
        const std::vector<u8>     image = build(spec);

        const bool ok = load(image, a, loaded);

        if (resolve_calls != nullptr)
            *resolve_calls = a.resolve_calls;

        ASTIA_CHECK(!ok);
        ASTIA_CHECK(a.mapped == a.unmapped); // a rejected image releases every mapping

        return !ok;
    }

    void expect_reloc_failure(u32 offset, u32 type, u32 symbol, i32 addend) {
        module_spec spec = base_spec();

        spec.relocs = {{offset, type, symbol, addend}};

        load_fails(spec);
    }

    // CB immediate: imm[8|4:3|7:6|2:1|5] -> instr[12|11:10|6:5|4:3|2].
    i32 decode_cb(u16 instr) {
        u32 imm = 0;

        imm |= static_cast<u32>((instr >> 12) & 1u) << 8;
        imm |= static_cast<u32>((instr >> 10) & 3u) << 3;
        imm |= static_cast<u32>((instr >> 5) & 3u) << 6;
        imm |= static_cast<u32>((instr >> 3) & 3u) << 1;
        imm |= static_cast<u32>((instr >> 2) & 1u) << 5;

        return static_cast<i32>(imm << 23) >> 23;
    }

    // CJ immediate: imm[11|4|9:8|10|6|7|3:1|5] ->
    //               instr[12|11|10:9|8|7|6|5:3|2].
    i32 decode_cj(u16 instr) {
        u32 imm = 0;

        imm |= static_cast<u32>((instr >> 12) & 1u) << 11;
        imm |= static_cast<u32>((instr >> 11) & 1u) << 4;
        imm |= static_cast<u32>((instr >> 9) & 3u) << 8;
        imm |= static_cast<u32>((instr >> 8) & 1u) << 10;
        imm |= static_cast<u32>((instr >> 7) & 1u) << 6;
        imm |= static_cast<u32>((instr >> 6) & 1u) << 7;
        imm |= static_cast<u32>((instr >> 3) & 7u) << 1;
        imm |= static_cast<u32>((instr >> 2) & 1u) << 5;

        return static_cast<i32>(imm << 20) >> 20;
    }
} // namespace

ASTIA_TEST(riscv_relocations_write_and_pair) {
    arena                     a;
    astia::elf::loader::image loaded{};
    const std::vector<u8>     image = build(positive_spec());

    const bool ok = load(image, a, loaded);

    ASTIA_CHECK(ok);
    ASTIA_CHECK(loaded.loaded == astia::elf::loader::kind::relocatable);
    ASTIA_CHECK(a.resolve_calls == 0); // every symbol is defined or absolute
    ASTIA_CHECK(a.unmapped == 1);      // only the section-base table is released

    if (!ok)
        return;

    const u8* const text = static_cast<const u8*>(loaded.base);

    // R_RISCV_32 is a four-byte store and R_RISCV_64 an eight-byte one.
    ASTIA_CHECK(get_u32(text, abs32_site) == abs32_value + 0x100u);
    ASTIA_CHECK(get_u32(text, abs32_site + 4) == 0);
    ASTIA_CHECK(get_u64(text, abs64_site) == static_cast<u64>(abs32_value) + 0x1000u);
    ASTIA_CHECK(get_u64(text, boundary64_site) == abs32_value);
    ASTIA_CHECK(get_u32(text, boundary32_site) == abs32_value);

    // PCREL_LO12 recovers the delta from the matching PCREL_HI20 site.  The
    // label sits far after the target, so the delta is negative and HI20
    // rounds up across the 4 KiB boundary.
    const i64 hi_delta  = static_cast<i64>(code_target) - static_cast<i64>(hi_site);
    const i64 hi20      = (hi_delta + 0x800) >> 12;
    const i64 lo12      = hi_delta - (hi20 << 12);
    const u32 auipc     = get_u32(text, hi_site);
    const u32 addi      = get_u32(text, hi_site + 4);
    const u32 store     = get_u32(text, hi_site + 8);
    const u32 store_imm = (((store >> 25) & 0x7fu) << 5) | ((store >> 7) & 0x1fu);

    ASTIA_CHECK(hi_delta < 0);
    ASTIA_CHECK((auipc & 0xfffu) == 0x097u);
    ASTIA_CHECK((auipc >> 12) == (static_cast<u32>(hi20) & 0xfffffu));
    ASTIA_CHECK((addi & 0xfffffu) == 0x00093u);
    ASTIA_CHECK((addi >> 20) == (static_cast<u32>(lo12) & 0xfffu));
    ASTIA_CHECK(store_imm == (static_cast<u32>(lo12) & 0xfffu));

    // The 12-bit CJ and 9-bit CB immediates carry a sign bit: both deltas are
    // negative and the patched instruction must decode back to them.
    ASTIA_CHECK(decode_cb(get_u16(text, rvc_branch_site)) ==
                static_cast<i32>(rvc_target) - static_cast<i32>(rvc_branch_site));
    ASTIA_CHECK(decode_cj(get_u16(text, rvc_jump_site)) ==
                static_cast<i32>(rvc_target) - static_cast<i32>(rvc_jump_site));
}

ASTIA_TEST(riscv_relocations_reject_slots_too_small_for_the_store) {
    // R_RISCV_32 shares its number with R_X86_64_64 (1) but is a four-byte
    // store; a two-byte tail must reject it.
    expect_reloc_failure(text_size - 2, r_riscv_32, sym_abs32, 0);
    // R_RISCV_64 needs a full eight-byte slot.
    expect_reloc_failure(text_size - 4, r_riscv_64, sym_abs32, 0);
}

ASTIA_TEST(riscv_relocations_skip_relax_and_align_before_lookup) {
    // RELAX sits at the end of the section in the positive object, so it must
    // be skipped before the width check; ALIGN sits at a valid offset with
    // symbol index 0, so it must be skipped before symbol lookup.  The
    // positive object asserts the resolver was never called.
    expect_reloc_failure(text_size, r_riscv_32, sym_abs32, 0);

    usz resolve_calls = 0;

    module_spec spec = base_spec();

    spec.relocs = {{align_site, r_riscv_32, 0, 0}};

    ASTIA_CHECK(load_fails(spec, &resolve_calls));
    ASTIA_CHECK(resolve_calls == 1);
}

ASTIA_TEST(riscv_relocations_reject_unpaired_lo12) {
    // PCREL_LO12 needs a PCREL_HI20 site at the symbol's address to recover
    // its value from.
    expect_reloc_failure(0x200, r_riscv_pcrel_lo12_i, sym_abs32, 0);

    // A symbol inside the patched section with no HI20 at its offset is
    // unpaired too: module_main sits at offset 0 and no HI20 targets it.
    module_spec spec = base_spec();

    spec.relocs = {{0x200, r_riscv_pcrel_lo12_i, 1, 0}};

    load_fails(spec);
}

ASTIA_TEST(riscv_relocations_reject_cross_section_lo12) {
    // The LO12 symbol names a HI20 site at 0x40, but that symbol lives in
    // .data while the relocation table patches .text.  The offset alone would
    // match the .text HI20 at 0x40; the section check must reject the pair.
    constexpr u32 shared_site = 0x40;

    module_spec spec = base_spec();

    spec.data.assign(0x100, 0);
    spec.symbols.push_back(
        {"text_hi", shared_site, 0, symbol_info(stb_local, stt_object), 0, text_section});
    spec.symbols.push_back(
        {"data_hi", shared_site, 0, symbol_info(stb_local, stt_object), 0, data_section});
    spec.symbols.push_back(
        {"text_target", 0x80, 0, symbol_info(stb_local, stt_object), 0, text_section});

    put_u32(spec.text, shared_site, 0x00000097u);     // auipc ra, 0
    put_u32(spec.text, shared_site + 8, 0x00000093u); // addi ra, zero, 0

    // 4 = text_hi, 5 = data_hi, 6 = text_target (0 is the null symbol and
    // base_spec() occupies 1..3).
    spec.relocs = {
        {shared_site, r_riscv_pcrel_hi20, 6, 0},
        {shared_site + 8, r_riscv_pcrel_lo12_i, 5, 0},
    };

    load_fails(spec);
}

ASTIA_TEST(riscv_relocations_pair_lo12_in_its_own_section) {
    // Two alloc sections share offset 0x40, and each has its own HI20 there.
    // The LO12 below lives in .text and must pair with .text's HI20, not with
    // .data's site at the same offset.
    constexpr u32 shared_site = 0x40;
    constexpr u32 text_target = 0x1100;
    constexpr u32 data_target = 0x80;
    constexpr u32 lo_site     = shared_site + 8;

    module_spec spec = base_spec();

    spec.data.assign(0x100, 0);
    spec.symbols.push_back(
        {"text_hi", shared_site, 0, symbol_info(stb_local, stt_object), 0, text_section});
    spec.symbols.push_back({"text_target", text_target, 0,
                            symbol_info(stb_local, stt_object), 0, text_section});
    spec.symbols.push_back(
        {"data_hi", shared_site, 0, symbol_info(stb_local, stt_object), 0, data_section});
    spec.symbols.push_back({"data_target", data_target, 0,
                            symbol_info(stb_local, stt_object), 0, data_section});

    put_u32(spec.text, shared_site, 0x00000097u); // auipc ra, 0
    put_u32(spec.text, lo_site, 0x00000093u);     // addi ra, zero, 0
    put_u32(spec.data, shared_site, 0x00000097u); // auipc ra, 0

    // 4 = text_hi, 5 = text_target, 6 = data_hi, 7 = data_target.
    spec.relocs = {
        {shared_site, r_riscv_pcrel_hi20, 5, 0},
        {lo_site, r_riscv_pcrel_lo12_i, 4, 0},
    };
    spec.data_relocs = {
        {shared_site, r_riscv_pcrel_hi20, 7, 0},
    };

    arena                     a;
    astia::elf::loader::image loaded{};
    const std::vector<u8>     image = build(spec);

    const bool ok = load(image, a, loaded);

    ASTIA_CHECK(ok);

    if (!ok)
        return;

    const u8* const text = static_cast<const u8*>(loaded.base);
    const u8* const data = text + loaded.exec_size;

    const i64 text_delta = static_cast<i64>(text_target) - static_cast<i64>(shared_site);
    const i64 data_delta = static_cast<i64>(data_target) - static_cast<i64>(shared_site);

    // The two sites must encode different values or the check proves nothing.
    ASTIA_CHECK((text_delta & 0xfff) != (data_delta & 0xfff));

    const u32 text_auipc = get_u32(text, shared_site);
    const u32 text_addi  = get_u32(text, lo_site);
    const u32 data_auipc = get_u32(data, shared_site);

    ASTIA_CHECK((text_auipc >> 12) ==
                (static_cast<u32>((text_delta + 0x800) >> 12) & 0xfffffu));
    ASTIA_CHECK((text_addi >> 20) == (static_cast<u32>(text_delta) & 0xfffu));
    ASTIA_CHECK((data_auipc >> 12) ==
                (static_cast<u32>((data_delta + 0x800) >> 12) & 0xfffffu));
}
