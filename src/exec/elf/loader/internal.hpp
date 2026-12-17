#pragma once

#include <astia/core/endian.hpp>
#include <astia/elf.hpp>
#include <astia/strings.hpp>

namespace astia::elf::loader::detail {
    using u8  = astia::u8;
    using u16 = astia::u16;
    using u32 = astia::u32;
    using u64 = astia::u64;
    using i32 = astia::i32;
    using i64 = astia::i64;

    inline constexpr usz ei_nident    = elf_ident_size;
    inline constexpr u32 ei_class     = 4;
    inline constexpr u32 ei_data      = 5;
    inline constexpr u8  elfclass32   = 1;
    inline constexpr u8  elfclass64   = 2;
    inline constexpr u8  elfdatal2lsb = 1;
    inline constexpr u8  elfdatal2msb = 2;

    /// ELF structures are consumed through native struct overlays, so a file's
    /// byte order must match the host.  Expressing the expected ident in terms
    /// of the shared endian helper (instead of a fixed ELFDATA2LSB) is what lets
    /// big-endian ports such as MIPS Malta accept their own images.
    inline constexpr core::byte_order elf_byte_order =
        core::host_little_endian ? core::byte_order::little : core::byte_order::big;

    inline constexpr u8 elf_data_native =
        core::host_little_endian ? elfdatal2lsb : elfdatal2msb;

    inline constexpr u16 et_rel  = 1;
    inline constexpr u16 et_exec = 2;
    inline constexpr u16 et_dyn  = 3;

    inline constexpr u16 em_i386    = 3;
    inline constexpr u16 em_mips    = 8;
    inline constexpr u16 em_x86_64  = 62;
    inline constexpr u16 em_aarch64 = 183;

#if defined(__aarch64__)
    inline constexpr u16 em_native         = em_aarch64;
    inline constexpr u32 r_native_none     = 0;    // R_AARCH64_NONE
    inline constexpr u32 r_native_relative = 1027; // R_AARCH64_RELATIVE
#else
    inline constexpr u16 em_native         = em_x86_64;
    inline constexpr u32 r_native_none     = 0;
    inline constexpr u32 r_native_relative = 8;
#endif

    // Machine accepted for 32-bit images.  Each 32-bit port keeps its own
    // native machine so the loader stays architecture-neutral; the MIPS port
    // must accept EM_MIPS (8).
#if defined(__mips__)
    inline constexpr u16 em_native32 = em_mips;
#elif defined(__i386__)
    inline constexpr u16 em_native32 = 3; // EM_386
#elif defined(__arm__)
    inline constexpr u16 em_native32 = 40; // EM_ARM
#elif defined(__powerpc__) || defined(__ppc__)
    inline constexpr u16 em_native32 = 20; // EM_PPC
#elif defined(__sparc__)
    inline constexpr u16 em_native32 = 2; // EM_SPARC
#elif defined(__riscv)
    inline constexpr u16 em_native32 = 243; // EM_RISCV
#else
    // Host build (e.g. the x86_64 ELF tests): keep the native machine so a
    // class-32 fixture can still be exercised on the host.
    inline constexpr u16 em_native32 = em_native;
#endif

    // Relative relocation used by 32-bit dynamic images (implicit addend).
#if defined(__mips__)
    inline constexpr u32 r_native32_none     = 0; // R_MIPS_NONE
    inline constexpr u32 r_native32_relative = 3; // R_MIPS_REL32
#elif defined(__arm__)
    inline constexpr u32 r_native32_none     = 0;  // R_ARM_NONE
    inline constexpr u32 r_native32_relative = 23; // R_ARM_RELATIVE
#elif defined(__i386__)
    inline constexpr u32 r_native32_none     = 0; // R_386_NONE
    inline constexpr u32 r_native32_relative = 8; // R_386_RELATIVE
#elif defined(__powerpc__) || defined(__ppc__)
    inline constexpr u32 r_native32_none     = 0;  // R_PPC_NONE
    inline constexpr u32 r_native32_relative = 22; // R_PPC_RELATIVE
#elif defined(__sparc__)
    inline constexpr u32 r_native32_none     = 0;  // R_SPARC_NONE
    inline constexpr u32 r_native32_relative = 22; // R_SPARC_RELATIVE
#else
    inline constexpr u32 r_native32_none     = 0;
    inline constexpr u32 r_native32_relative = ~u32{0};
#endif

    // 32-bit x86 relocation types (ELF psABI, R_386_*).
    inline constexpr u32 r_386_none     = 0;
    inline constexpr u32 r_386_32       = 1;
    inline constexpr u32 r_386_pc32     = 2;
    inline constexpr u32 r_386_got32    = 3;
    inline constexpr u32 r_386_plt32    = 4;
    inline constexpr u32 r_386_relative = 8;

    inline constexpr u32 sht_symtab     = 2;
    inline constexpr u32 sht_strtab     = 3;
    inline constexpr u32 sht_rela       = 4;
    inline constexpr u32 sht_nobits     = 8;
    inline constexpr u32 sht_rel        = 9;
    inline constexpr u32 sht_init_array = 14;
    inline constexpr u32 sht_fini_array = 15;

    inline constexpr u64 shf_write     = 1ull << 0;
    inline constexpr u64 shf_alloc     = 1ull << 1;
    inline constexpr u64 shf_execinstr = 1ull << 2;

    inline constexpr u16 shn_undef  = 0;
    inline constexpr u16 shn_abs    = 0xfff1;
    inline constexpr u16 shn_common = 0xfff2;

    inline constexpr u32 pt_load    = 1;
    inline constexpr u32 pt_dynamic = 2;
    inline constexpr u32 pt_interp  = 3;
    inline constexpr u32 pt_tls     = 7;

    inline constexpr i64 dt_null    = 0;
    inline constexpr i64 dt_rela    = 7;
    inline constexpr i64 dt_relasz  = 8;
    inline constexpr i64 dt_relaent = 9;
    inline constexpr i64 dt_rel     = 17;
    inline constexpr i64 dt_relsz   = 18;
    inline constexpr i64 dt_relent  = 19;

    inline constexpr u32 r_x86_64_none     = 0;
    inline constexpr u32 r_x86_64_64       = 1;
    inline constexpr u32 r_x86_64_pc32     = 2;
    inline constexpr u32 r_x86_64_plt32    = 4;
    inline constexpr u32 r_x86_64_relative = 8;
    inline constexpr u32 r_x86_64_32       = 10;
    inline constexpr u32 r_x86_64_32s      = 11;

    // AArch64 ELF relocation types (ELF for the Arm 64-bit Architecture).
    inline constexpr u32 r_aarch64_none               = 256;
    inline constexpr u32 r_aarch64_abs64              = 257;
    inline constexpr u32 r_aarch64_abs32              = 258;
    inline constexpr u32 r_aarch64_prel64             = 260;
    inline constexpr u32 r_aarch64_prel32             = 261;
    inline constexpr u32 r_aarch64_adr_prel_pg_hi21   = 275;
    inline constexpr u32 r_aarch64_add_abs_lo12_nc    = 277;
    inline constexpr u32 r_aarch64_ldst8_abs_lo12_nc  = 278;
    inline constexpr u32 r_aarch64_jump26             = 282;
    inline constexpr u32 r_aarch64_call26             = 283;
    inline constexpr u32 r_aarch64_ldst16_abs_lo12_nc = 284;
    inline constexpr u32 r_aarch64_ldst32_abs_lo12_nc = 285;
    inline constexpr u32 r_aarch64_ldst64_abs_lo12_nc = 286;

    // MIPS O32 relocation types (ELF for the MIPS Architecture).
    inline constexpr u32 r_mips_none    = 0;
    inline constexpr u32 r_mips_16      = 1;
    inline constexpr u32 r_mips_32      = 2;
    inline constexpr u32 r_mips_rel32   = 3;
    inline constexpr u32 r_mips_26      = 4;
    inline constexpr u32 r_mips_hi16    = 5;
    inline constexpr u32 r_mips_lo16    = 6;
    inline constexpr u32 r_mips_gprel16 = 7;

    struct elf32_ehdr {
        u8  e_ident[ei_nident];
        u16 e_type;
        u16 e_machine;
        u32 e_version;
        u32 e_entry;
        u32 e_phoff;
        u32 e_shoff;
        u32 e_flags;
        u16 e_ehsize;
        u16 e_phentsize;
        u16 e_phnum;
        u16 e_shentsize;
        u16 e_shnum;
        u16 e_shstrndx;
    };

    struct elf32_phdr {
        u32 p_type;
        u32 p_offset;
        u32 p_vaddr;
        u32 p_paddr;
        u32 p_filesz;
        u32 p_memsz;
        u32 p_flags;
        u32 p_align;
    };

    struct elf32_shdr {
        u32 sh_name;
        u32 sh_type;
        u32 sh_flags;
        u32 sh_addr;
        u32 sh_offset;
        u32 sh_size;
        u32 sh_link;
        u32 sh_info;
        u32 sh_addralign;
        u32 sh_entsize;
    };

    struct elf32_sym {
        u32 st_name;
        u32 st_value;
        u32 st_size;
        u8  st_info;
        u8  st_other;
        u16 st_shndx;
    };

    struct elf32_rel {
        u32 r_offset;
        u32 r_info;
    };

    struct elf32_rela {
        u32 r_offset;
        u32 r_info;
        i32 r_addend;
    };

    struct elf32_dyn {
        i32 d_tag;
        u32 d_val;
    };

    static_assert(sizeof(elf32_ehdr) == 52, "Elf32_Ehdr layout");
    static_assert(sizeof(elf32_phdr) == 32, "Elf32_Phdr layout");
    static_assert(sizeof(elf32_shdr) == 40, "Elf32_Shdr layout");
    static_assert(sizeof(elf32_sym) == 16, "Elf32_Sym layout");
    static_assert(sizeof(elf32_rel) == 8, "Elf32_Rel layout");
    static_assert(sizeof(elf32_rela) == 12, "Elf32_Rela layout");
    static_assert(sizeof(elf32_dyn) == 8, "Elf32_Dyn layout");

    struct elf64_ehdr {
        u8  e_ident[ei_nident];
        u16 e_type;
        u16 e_machine;
        u32 e_version;
        u64 e_entry;
        u64 e_phoff;
        u64 e_shoff;
        u32 e_flags;
        u16 e_ehsize;
        u16 e_phentsize;
        u16 e_phnum;
        u16 e_shentsize;
        u16 e_shnum;
        u16 e_shstrndx;
    };

    struct elf64_phdr {
        u32 p_type;
        u32 p_flags;
        u64 p_offset;
        u64 p_vaddr;
        u64 p_paddr;
        u64 p_filesz;
        u64 p_memsz;
        u64 p_align;
    };

    struct elf64_shdr {
        u32 sh_name;
        u32 sh_type;
        u64 sh_flags;
        u64 sh_addr;
        u64 sh_offset;
        u64 sh_size;
        u32 sh_link;
        u32 sh_info;
        u64 sh_addralign;
        u64 sh_entsize;
    };

    struct elf64_sym {
        u32 st_name;
        u8  st_info;
        u8  st_other;
        u16 st_shndx;
        u64 st_value;
        u64 st_size;
    };

    struct elf64_rela {
        u64 r_offset;
        u64 r_info;
        i64 r_addend;
    };

    struct elf64_dyn {
        i64 d_tag;
        u64 d_val;
    };

    static_assert(sizeof(elf64_ehdr) == 64, "Elf64_Ehdr layout");
    static_assert(sizeof(elf64_phdr) == 56, "Elf64_Phdr layout");
    static_assert(sizeof(elf64_shdr) == 64, "Elf64_Shdr layout");
    static_assert(sizeof(elf64_sym) == 24, "Elf64_Sym layout");
    static_assert(sizeof(elf64_rela) == 24, "Elf64_Rela layout");
    static_assert(sizeof(elf64_dyn) == 16, "Elf64_Dyn layout");

    constexpr u8 st_bind(u8 info) {
        return info >> 4;
    }

    constexpr u8 st_type(u8 info) {
        return info & 0x0f;
    }

    constexpr u8 st_visibility(u8 other) {
        return other & 0x03;
    }

    // ELF64 packs r_info as (symbol << 32) | type.
    constexpr u32 r_sym(u64 info) {
        return static_cast<u32>(info >> 32);
    }

    constexpr u32 r_type(u64 info) {
        return static_cast<u32>(info & 0xffffffffu);
    }

    // ELF32 packs r_info as (symbol << 8) | type.  This is the generic ELF32
    // layout, shared by every 32-bit machine (MIPS, ARM, x86, PPC, SPARC).
    constexpr u32 r_sym(u32 info) {
        return info >> 8;
    }

    constexpr u32 r_type(u32 info) {
        return info & 0xffu;
    }

    inline constexpr u8 stb_local  = 0;
    inline constexpr u8 stb_global = 1;
    inline constexpr u8 stb_weak   = 2;
    inline constexpr u8 stt_func   = 2;

    inline bool is_power_of_two(u64 value) {
        return value != 0 && (value & (value - 1)) == 0;
    }

    /// True when `value` fits the kernel's pointer width.  On ILP32 a 64-bit
    /// intermediate address must be range-checked before it is narrowed into
    /// a pointer.
    inline bool fits_pointer(u64 value) {
        return sizeof(void*) == sizeof(u64) || value <= 0xffffffffull;
    }

    inline bool checked_add(u64 left, u64 right, u64& result) {
        if (left > ~u64{0} - right)
            return false;

        result = left + right;

        return true;
    }

    inline bool checked_align_up(u64 value, u64 alignment, u64& result) {
        if (!is_power_of_two(alignment) || value > ~u64{0} - (alignment - 1))
            return false;

        result = (value + alignment - 1) & ~(alignment - 1);

        return true;
    }

    inline bool checked_biased_value(u64 mapped_addr, u64 span_start, i64 addend,
                                     u64& result) {
        if (mapped_addr >= span_start) {
            const u64 bias = mapped_addr - span_start;

            if (addend >= 0)
                return checked_add(bias, static_cast<u64>(addend), result);

            const u64 magnitude = static_cast<u64>(-(addend + 1)) + 1;

            if (bias < magnitude)
                return false;

            result = bias - magnitude;

            return true;
        }

        const u64 magnitude = span_start - mapped_addr;

        if (addend >= 0) {
            const u64 value = static_cast<u64>(addend);
            if (value >= magnitude) {
                result = value - magnitude;

                return true;
            }

            result = 0;

            return false;
        }

        const u64 addend_magnitude = static_cast<u64>(-(addend + 1)) + 1;

        if (magnitude > ~u64{0} - addend_magnitude)
            return false;

        const u64 total = magnitude + addend_magnitude;

        result = 0;

        return total == 0;
    }

    inline bool in_bounds(u64 off, u64 size, usz len) {
        return off <= len && size <= len - off;
    }

    // Field accessors go through the shared endian helper so a big-endian
    // image is read and patched in its own byte order.  The loader only
    // accepts images whose order matches the host, so this is native order.
    inline u16 read_u16_bytes(const u8* source) {
        return core::detail::load<u16>(source, elf_byte_order);
    }

    inline u32 read_u32_bytes(const u8* source) {
        return core::detail::load<u32>(source, elf_byte_order);
    }

    inline u64 read_u64_bytes(const u8* source) {
        return core::detail::load<u64>(source, elf_byte_order);
    }

    inline void write_u16(u8* destination, u16 value) {
        core::detail::store<u16>(destination, value, elf_byte_order);
    }

    inline void write_u32(u8* destination, u32 value) {
        core::detail::store<u32>(destination, value, elf_byte_order);
    }

    inline void write_u64(u8* destination, u64 value) {
        core::detail::store<u64>(destination, value, elf_byte_order);
    }

    constexpr u64 align_down(u64 value) {
        return value & ~(page_size - 1);
    }

    constexpr u64 align_up(u64 value) {
        return (value + page_size - 1) & ~(page_size - 1);
    }

    /// Descriptor for the two ELF classes the loader understands.  Every
    /// layout-dependent field is reached through the nested types so the
    /// loading logic is written once and instantiated per class.
    template <u8 Class>
    struct elf_traits;

    template <>
    struct elf_traits<elfclass64> {
        using ehdr = elf64_ehdr;
        using phdr = elf64_phdr;
        using shdr = elf64_shdr;
        using sym  = elf64_sym;
        using dyn  = elf64_dyn;
        using rel  = elf64_rela;
        using rela = elf64_rela;

        static constexpr u8   elf_class = elfclass64;
        static constexpr u16  machine   = em_native;
        static constexpr bool is_64     = true;
        static constexpr usz  addr_size = sizeof(u64);
    };

    template <>
    struct elf_traits<elfclass32> {
        using ehdr = elf32_ehdr;
        using phdr = elf32_phdr;
        using shdr = elf32_shdr;
        using sym  = elf32_sym;
        using dyn  = elf32_dyn;
        using rel  = elf32_rel;
        using rela = elf32_rela;

        static constexpr u8   elf_class = elfclass32;
        static constexpr u16  machine   = em_native32;
        static constexpr bool is_64     = false;
        static constexpr usz  addr_size = sizeof(u32);
    };

    /// Validate the magic and class, and require the file byte order to match
    /// the host (the loader overlays native structs).
    inline bool ident_class(span<const u8> bytes, u8& class_out) {
        if (bytes.data() == nullptr || bytes.size() < ei_nident)
            return false;

        const u8* ident = bytes.data();

        if (ident[0] != elf_magic[0] || ident[1] != elf_magic[1] ||
            ident[2] != elf_magic[2] || ident[3] != elf_magic[3])
            return false;

        if (ident[ei_class] != elfclass32 && ident[ei_class] != elfclass64)
            return false;

        if (ident[ei_data] != elf_data_native)
            return false;

        class_out = ident[ei_class];

        return true;
    }

    template <u8 Class>
    bool ident_type(span<const u8> bytes, u16& type_out) {
        using traits = elf_traits<Class>;
        using ehdr   = typename traits::ehdr;

        if (bytes.data() == nullptr || bytes.size() < sizeof(ehdr))
            return false;

        const auto* eh = reinterpret_cast<const ehdr*>(bytes.data());

        if (eh->e_ident[0] != elf_magic[0] || eh->e_ident[1] != elf_magic[1] ||
            eh->e_ident[2] != elf_magic[2] || eh->e_ident[3] != elf_magic[3])
            return false;

        if (eh->e_ident[ei_class] != traits::elf_class ||
            eh->e_ident[ei_data] != elf_data_native || eh->e_machine != traits::machine)
            return false;

        type_out = eh->e_type;

        return true;
    }

    template <u8 Class>
    struct basic_view {
        using traits    = elf_traits<Class>;
        using ehdr_type = typename traits::ehdr;
        using shdr_type = typename traits::shdr;
        using sym_type  = typename traits::sym;

        const u8*        base      = nullptr;
        usz              len       = 0;
        const ehdr_type* eh        = nullptr;
        const shdr_type* sh        = nullptr;
        u16              shnum     = 0;
        u16              sym_index = 0;
        const sym_type*  sym       = nullptr;
        usz              symcount  = 0;
        const char*      str       = nullptr;
        usz              strsize   = 0;
        const char*      shstr     = nullptr;
        usz              shstrsize = 0;
    };

    inline relocatable_problem note(relocatable_diagnostic* diagnostic,
                                    relocatable_problem problem, usz observed = 0,
                                    usz limit = 0) {
        if (diagnostic != nullptr) {
            diagnostic->problem  = problem;
            diagnostic->observed = observed;
            diagnostic->limit    = limit;
        }

        return problem;
    }

    inline bool reject(relocatable_diagnostic* diagnostic, relocatable_problem problem,
                       usz observed = 0, usz limit = 0) {
        (void) note(diagnostic, problem, observed, limit);

        return false;
    }

    template <u8 Class>
    bool symbol_name(const basic_view<Class>&               v,
                     const typename elf_traits<Class>::sym& sym, const char*& out) {
        if (sym.st_name >= v.strsize)
            return false;

        const char* name = v.str + sym.st_name;
        string_view name_view;

        if (!string_view{name, v.strsize - sym.st_name}.find_nul(name_view))
            return false;

        out = name_view.data;

        return true;
    }

    template <u8 Class>
    bool section_name(const basic_view<Class>& v, u16 index, const char*& out,
                      usz& out_size) {
        if (index >= v.shnum || v.shstr == nullptr)
            return false;

        const u32 offset = v.sh[index].sh_name;

        if (offset >= v.shstrsize)
            return false;

        const char* name = v.shstr + offset;
        string_view name_view;

        if (!string_view{name, v.shstrsize - offset}.find_nul(name_view))
            return false;

        out      = name_view.data;
        out_size = name_view.size;

        return true;
    }

    /// Validate the section table, then locate the symbol table and its
    /// linked string table. Returns false on anything malformed or truncated.
    template <u8 Class>
    bool parse_relocatable(span<const u8> bytes, basic_view<Class>& v,
                           relocatable_diagnostic* diagnostic = nullptr) {
        using traits = elf_traits<Class>;
        using shdr   = typename traits::shdr;
        using sym    = typename traits::sym;

        const usz len  = bytes.size();
        u16       type = 0;

        if (!ident_type<Class>(bytes, type) || type != et_rel)
            return reject(diagnostic, relocatable_problem::not_relocatable);

        v.base = bytes.data();
        v.len  = bytes.size();
        v.eh   = reinterpret_cast<const typename traits::ehdr*>(v.base);

        const auto& eh = *v.eh;

        if (eh.e_shnum == 0)
            return reject(diagnostic, relocatable_problem::not_relocatable);

        // e_shnum is 16-bit while max_sections is a usz policy value;
        // the cast keeps the check generic if the cap is ever lowered.
        if (static_cast<usz>(eh.e_shnum) > max_sections)
            return reject(diagnostic, relocatable_problem::section_limit, eh.e_shnum,
                          max_sections);

        if (eh.e_phnum > max_program_headers)
            return reject(diagnostic, relocatable_problem::program_header_limit,
                          eh.e_phnum, max_program_headers);

        if (eh.e_shentsize != sizeof(shdr))
            return reject(diagnostic, relocatable_problem::not_relocatable);

        if (!in_bounds(eh.e_shoff, static_cast<u64>(eh.e_shnum) * sizeof(shdr), len))
            return reject(diagnostic, relocatable_problem::not_relocatable);

        v.sh    = reinterpret_cast<const shdr*>(v.base + eh.e_shoff);
        v.shnum = eh.e_shnum;

        if (eh.e_shstrndx >= v.shnum)
            return reject(diagnostic, relocatable_problem::not_relocatable);

        const shdr& shstr = v.sh[eh.e_shstrndx];

        if (shstr.sh_type != sht_strtab)
            return reject(diagnostic, relocatable_problem::not_relocatable);

        if (!in_bounds(shstr.sh_offset, shstr.sh_size, len))
            return reject(diagnostic, relocatable_problem::string_table_limit,
                          static_cast<usz>(shstr.sh_size),
                          shstr.sh_offset <= len ? len - shstr.sh_offset : 0);

        v.shstr     = reinterpret_cast<const char*>(v.base + shstr.sh_offset);
        v.shstrsize = static_cast<usz>(shstr.sh_size);

        // Locate SHT_SYMTAB and follow sh_link to its SHT_STRTAB.
        for (u16 i = 0; i < v.shnum; ++i) {
            const shdr& sh = v.sh[i];

            if (i != 0 && sh.sh_addralign != 0 && !is_power_of_two(sh.sh_addralign))
                return reject(diagnostic, relocatable_problem::not_relocatable);

            if (sh.sh_type != sht_symtab)
                continue;

            if (sh.sh_entsize != sizeof(sym))
                return reject(diagnostic, relocatable_problem::not_relocatable);

            if (sh.sh_size % sizeof(sym) != 0)
                return reject(diagnostic, relocatable_problem::not_relocatable);

            if (!in_bounds(sh.sh_offset, sh.sh_size, len))
                return reject(diagnostic, relocatable_problem::not_relocatable);

            if (sh.sh_link >= v.shnum)
                return reject(diagnostic, relocatable_problem::not_relocatable);

            const shdr& str = v.sh[sh.sh_link];

            if (str.sh_type != sht_strtab)
                return reject(diagnostic, relocatable_problem::not_relocatable);

            if (!in_bounds(str.sh_offset, str.sh_size, len))
                return reject(diagnostic, relocatable_problem::string_table_limit,
                              static_cast<usz>(str.sh_size),
                              str.sh_offset <= len ? len - str.sh_offset : 0);

            v.sym       = reinterpret_cast<const sym*>(v.base + sh.sh_offset);
            v.symcount  = sh.sh_size / sizeof(sym);
            v.str       = reinterpret_cast<const char*>(v.base + str.sh_offset);
            v.strsize   = static_cast<usz>(str.sh_size);
            v.sym_index = i;

            for (usz j = 0; j < v.symcount; ++j) {
                const char* name = nullptr;

                if (!symbol_name(v, v.sym[j], name))
                    return reject(diagnostic, relocatable_problem::not_relocatable);
            }

            return true;
        }

        // No symbol table: nothing to relocate or enter.
        return reject(diagnostic, relocatable_problem::not_relocatable);
    }

    /// Resolve a symbol to its runtime address. `sec_base` holds the load
    /// address of each allocated section (null for non-allocated ones).
    /// Defined symbols fold in their section base; undefined globals go
    /// through the caller's resolver.
    template <u8 Class>
    bool sym_addr(const basic_view<Class>& v, const env& e, const void* const* sec_base,
                  u32 index, u64& out) {
        using traits = elf_traits<Class>;
        using shdr   = typename traits::shdr;
        using sym    = typename traits::sym;

        if (index >= v.symcount)
            return false;

        const sym& symbol = v.sym[index];

        if (symbol.st_shndx == shn_undef) {
            const char* name = nullptr;

            if (!symbol_name(v, symbol, name))
                return false;

            u64 resolved = e.resolve != nullptr ? e.resolve(e.ctx, name) : 0;
            if (resolved == 0) {
                // A weak undefined symbol is allowed to be null; anything
                // else must resolve or the image is unusable.
                if (st_bind(symbol.st_info) == stb_weak) {
                    out = 0;

                    return true;
                }

                return false;
            }

            out = resolved;

            return true;
        }

        if (symbol.st_shndx == shn_abs) {
            out = symbol.st_value;

            return true;
        }

        if (symbol.st_shndx == shn_common) {
            return false; // COMMON not supported in this first cut
        }

        if (symbol.st_shndx >= v.shnum || sec_base[symbol.st_shndx] == nullptr) {
            return false; // symbol lives in a non-allocated section
        }

        const shdr& section = v.sh[symbol.st_shndx];

        if (symbol.st_value >= section.sh_size ||
            symbol.st_value > ~u64{0} - reinterpret_cast<u64>(sec_base[symbol.st_shndx]))
            return false;

        out = reinterpret_cast<u64>(sec_base[symbol.st_shndx]) + symbol.st_value;

        return true;
    }
} // namespace astia::elf::loader::detail
