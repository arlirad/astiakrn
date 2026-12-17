#pragma once

#include <astia/elf.hpp>

namespace astia::elf::loader::detail {
    using u8  = astia::u8;
    using u16 = astia::u16;
    using u32 = astia::u32;
    using u64 = astia::u64;
    using i64 = astia::i64;

    inline constexpr usz ei_nident    = elf_ident_size;
    inline constexpr u32 ei_class     = 4;
    inline constexpr u32 ei_data      = 5;
    inline constexpr u8  elfclass32   = 1;
    inline constexpr u8  elfclass64   = 2;
    inline constexpr u8  elfdatal2lsb = 1;

    inline constexpr u16 et_rel     = 1;
    inline constexpr u16 et_exec    = 2;
    inline constexpr u16 et_dyn     = 3;
    inline constexpr u16 em_arm     = 40;
    inline constexpr u16 em_x86_64  = 62;
    inline constexpr u16 em_aarch64 = 183;
    inline constexpr u16 em_riscv   = 243;

#if defined(__arm__)
    inline constexpr u16 em_native         = em_arm;
    inline constexpr u8  elfclass_native   = elfclass32;
    inline constexpr u32 r_native_none     = 0;  // R_ARM_NONE
    inline constexpr u32 r_native_relative = 23; // R_ARM_RELATIVE
#elif defined(__aarch64__)
    inline constexpr u16 em_native         = em_aarch64;
    inline constexpr u8  elfclass_native   = elfclass64;
    inline constexpr u32 r_native_none     = 0;    // R_AARCH64_NONE
    inline constexpr u32 r_native_relative = 1027; // R_AARCH64_RELATIVE
#elif defined(__riscv)
    inline constexpr u16 em_native         = em_riscv;
    inline constexpr u8  elfclass_native   = __riscv_xlen == 32 ? elfclass32 : elfclass64;
    inline constexpr u32 r_native_none     = 0; // R_RISCV_NONE
    inline constexpr u32 r_native_relative = 3; // R_RISCV_RELATIVE
#else
    inline constexpr u16 em_native         = em_x86_64;
    inline constexpr u8  elfclass_native   = elfclass64;
    inline constexpr u32 r_native_none     = 0;
    inline constexpr u32 r_native_relative = 8;
#endif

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

    // 32-bit ARM ELF relocation types (ELF for the Arm Architecture, REL
    // form: the addend is read from the field being patched).
    inline constexpr u32 r_arm_none         = 0;
    inline constexpr u32 r_arm_pc24         = 1;
    inline constexpr u32 r_arm_abs32        = 2;
    inline constexpr u32 r_arm_rel32        = 3;
    inline constexpr u32 r_arm_call         = 28;
    inline constexpr u32 r_arm_jump24       = 29;
    inline constexpr u32 r_arm_target1      = 38;
    inline constexpr u32 r_arm_v4bx         = 40;
    inline constexpr u32 r_arm_prel31       = 42;
    inline constexpr u32 r_arm_movw_abs_nc  = 43;
    inline constexpr u32 r_arm_movt_abs     = 44;
    inline constexpr u32 r_arm_movw_prel_nc = 45;
    inline constexpr u32 r_arm_movt_prel    = 46;

    // RISC-V relocation types (RISC-V ELF psABI).
    inline constexpr u32 r_riscv_none         = 0;
    inline constexpr u32 r_riscv_32           = 1;
    inline constexpr u32 r_riscv_64           = 2;
    inline constexpr u32 r_riscv_relative     = 3;
    inline constexpr u32 r_riscv_branch       = 16;
    inline constexpr u32 r_riscv_jal          = 17;
    inline constexpr u32 r_riscv_call         = 18;
    inline constexpr u32 r_riscv_call_plt     = 19;
    inline constexpr u32 r_riscv_pcrel_hi20   = 23;
    inline constexpr u32 r_riscv_pcrel_lo12_i = 24;
    inline constexpr u32 r_riscv_pcrel_lo12_s = 25;
    inline constexpr u32 r_riscv_hi20         = 26;
    inline constexpr u32 r_riscv_lo12_i       = 27;
    inline constexpr u32 r_riscv_lo12_s       = 28;
    inline constexpr u32 r_riscv_align        = 43;
    inline constexpr u32 r_riscv_rvc_branch   = 44;
    inline constexpr u32 r_riscv_rvc_jump     = 45;
    inline constexpr u32 r_riscv_relax        = 51;
    inline constexpr u32 r_riscv_32_pcrel     = 57;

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

    static_assert(sizeof(elf64_ehdr) == 64, "Elf64_Ehdr layout");
    static_assert(sizeof(elf64_phdr) == 56, "Elf64_Phdr layout");
    static_assert(sizeof(elf64_shdr) == 64, "Elf64_Shdr layout");
    static_assert(sizeof(elf64_sym) == 24, "Elf64_Sym layout");
    static_assert(sizeof(elf64_rela) == 24, "Elf64_Rela layout");
    static_assert(sizeof(elf64_dyn) == 16, "Elf64_Dyn layout");
    static_assert(sizeof(elf32_ehdr) == 52, "Elf32_Ehdr layout");
    static_assert(sizeof(elf32_phdr) == 32, "Elf32_Phdr layout");
    static_assert(sizeof(elf32_shdr) == 40, "Elf32_Shdr layout");
    static_assert(sizeof(elf32_sym) == 16, "Elf32_Sym layout");
    static_assert(sizeof(elf32_rel) == 8, "Elf32_Rel layout");
    static_assert(sizeof(elf32_rela) == 12, "Elf32_Rela layout");
    static_assert(sizeof(elf32_dyn) == 8, "Elf32_Dyn layout");

    // Native ELF view: 32-bit targets use the short structures above, the
    // 64-bit ones the long structures.  The field names match, so consumers
    // read offsets, sizes and values through u64 without caring.  ARM's 32-bit
    // ABI is REL-only; RISC-V 32-bit modules use RELA.
#if defined(__arm__)
    using elf_ehdr = elf32_ehdr;
    using elf_phdr = elf32_phdr;
    using elf_shdr = elf32_shdr;
    using elf_sym  = elf32_sym;
    using elf_rel  = elf32_rel;
    using elf_rela = elf32_rel;
    using elf_dyn  = elf32_dyn;
#elif defined(__riscv) && __riscv_xlen == 32
    using elf_ehdr = elf32_ehdr;
    using elf_phdr = elf32_phdr;
    using elf_shdr = elf32_shdr;
    using elf_sym  = elf32_sym;
    using elf_rel  = elf32_rel;
    using elf_rela = elf32_rela;
    using elf_dyn  = elf32_dyn;
#else
    using elf_ehdr = elf64_ehdr;
    using elf_phdr = elf64_phdr;
    using elf_shdr = elf64_shdr;
    using elf_sym  = elf64_sym;
    using elf_rel  = elf64_rela;
    using elf_rela = elf64_rela;
    using elf_dyn  = elf64_dyn;
#endif

    constexpr u8 st_bind(u8 info) {
        return info >> 4;
    }

    constexpr u8 st_type(u8 info) {
        return info & 0x0f;
    }

    constexpr u8 st_visibility(u8 other) {
        return other & 0x03;
    }

#if defined(__arm__) || (defined(__riscv) && __riscv_xlen == 32)
    // ELF32 r_info packs the symbol in the high 24 bits and the type in the
    // low 8.  RISC-V 32-bit uses the same split as ARM even though its
    // relocation types are RELA-based.
    constexpr u32 r_sym(u32 info) {
        return info >> 8;
    }

    constexpr u32 r_type(u32 info) {
        return info & 0xffu;
    }
#else
    constexpr u32 r_sym(u64 info) {
        return static_cast<u32>(info >> 32);
    }

    constexpr u32 r_type(u64 info) {
        return static_cast<u32>(info & 0xffffffffu);
    }
#endif

    inline constexpr u8 stb_local  = 0;
    inline constexpr u8 stb_global = 1;
    inline constexpr u8 stb_weak   = 2;
    inline constexpr u8 stt_func   = 2;

    inline bool is_power_of_two(u64 value) {
        return value != 0 && (value & (value - 1)) == 0;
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

    inline void write_u32(u8* destination, u32 value) {
        for (usz i = 0; i < 4; ++i) {
            destination[i] = static_cast<u8>(value >> (i * 8));
        }
    }

    inline void write_u64(u8* destination, u64 value) {
        for (usz i = 0; i < 8; ++i) {
            destination[i] = static_cast<u8>(value >> (i * 8));
        }
    }

    inline u64 read_u64_bytes(const u8* source) {
        u64 value = 0;

        for (usz i = 0; i < 8; ++i) {
            value |= static_cast<u64>(source[i]) << (i * 8);
        }

        return value;
    }

    inline u16 read_u16_bytes(const u8* source) {
        return static_cast<u16>(static_cast<u16>(source[0]) |
                                (static_cast<u16>(source[1]) << 8));
    }

    inline void write_u16(u8* destination, u16 value) {
        destination[0] = static_cast<u8>(value & 0xff);
        destination[1] = static_cast<u8>((value >> 8) & 0xff);
    }

    inline u32 read_u32_bytes(const u8* source) {
        u32 value = 0;

        for (usz i = 0; i < 4; ++i) {
            value |= static_cast<u32>(source[i]) << (i * 8);
        }

        return value;
    }

#if defined(__arm__) || (defined(__riscv) && __riscv_xlen == 32)
    inline u64 elf_pointer(const u8* source) {
        return read_u32_bytes(source);
    }
#else
    inline u64 elf_pointer(const u8* source) {
        return read_u64_bytes(source);
    }
#endif

    constexpr u64 align_down(u64 value) {
        return value & ~(page_size - 1);
    }

    constexpr u64 align_up(u64 value) {
        return (value + page_size - 1) & ~(page_size - 1);
    }

    inline bool ident_type(span<const u8> bytes, u16& type_out) {
        if (bytes.data() == nullptr || bytes.size() < sizeof(elf_ehdr))
            return false;

        const auto* eh = reinterpret_cast<const elf_ehdr*>(bytes.data());

        if (eh->e_ident[0] != elf_magic[0] || eh->e_ident[1] != elf_magic[1] ||
            eh->e_ident[2] != elf_magic[2] || eh->e_ident[3] != elf_magic[3])
            return false;

        if (eh->e_ident[ei_class] != elfclass_native ||
            eh->e_ident[ei_data] != elfdatal2lsb || eh->e_machine != em_native)
            return false;

        type_out = eh->e_type;

        return true;
    }

    struct view {
        const u8*       base      = nullptr;
        usz             len       = 0;
        const elf_ehdr* eh        = nullptr;
        const elf_shdr* sh        = nullptr;
        u16             shnum     = 0;
        u16             sym_index = 0;
        const elf_sym*  sym       = nullptr;
        usz             symcount  = 0;
        const char*     str       = nullptr;
        usz             strsize   = 0;
        const char*     shstr     = nullptr;
        usz             shstrsize = 0;
    };

    bool symbol_name(const view& v, const elf_sym& sym, const char*& out);
    bool section_name(const view& v, u16 index, const char*& out, usz& out_size);
    bool parse_relocatable(span<const u8> bytes, view& v,
                           relocatable_diagnostic* diagnostic = nullptr);
    bool sym_addr(const view& v, const env& e, const void* const* sec_base, u32 index,
                  u64& out);
} // namespace astia::elf::loader::detail
