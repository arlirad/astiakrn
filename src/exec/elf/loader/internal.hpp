#pragma once

#include <astia/elf.hpp>

// Port selection for the ELF loader.  Normally the compiler's target macros
// pick the port, but host tests build the shipping loader sources for a port
// other than the one they run on: ASTIA_ELF_TEST_RISCV32 selects the RISC-V32
// port on an x86_64 host so the shared RISC-V relocation code is testable.
// ASTIA_ELF_TEST_MIPS32, ASTIA_ELF_TEST_MIPS64, ASTIA_ELF_TEST_SPARC32,
// ASTIA_ELF_TEST_PPC32 and ASTIA_ELF_TEST_PPC64 do the same for the MIPS O32,
// MIPS N64, SPARC V8, PPC32 and PPC64 ports, and ASTIA_ELF_TEST_AARCH64 for the
// AArch64 port.
#if defined(ASTIA_ELF_TEST_RISCV32)
#define ASTIA_ELF_RISCV 1
#define ASTIA_ELF_RISCV_XLEN 32
#elif defined(ASTIA_ELF_TEST_MIPS32)
#define ASTIA_ELF_MIPS 1
#define ASTIA_ELF_MIPS_XLEN 32
#elif defined(ASTIA_ELF_TEST_MIPS64)
#define ASTIA_ELF_MIPS 1
#define ASTIA_ELF_MIPS_XLEN 64
#elif defined(ASTIA_ELF_TEST_SPARC32)
#define ASTIA_ELF_SPARC 1
#define ASTIA_ELF_SPARC_XLEN 32
#elif defined(ASTIA_ELF_TEST_PPC32)
#define ASTIA_ELF_PPC 1
#elif defined(ASTIA_ELF_TEST_PPC64)
#define ASTIA_ELF_PPC 1
#define ASTIA_ELF_PPC64 1
#elif defined(ASTIA_ELF_TEST_AARCH64)
#define ASTIA_ELF_AARCH64 1
#elif defined(__riscv)
#define ASTIA_ELF_RISCV 1
#define ASTIA_ELF_RISCV_XLEN __riscv_xlen
#elif defined(__mips__)
#define ASTIA_ELF_MIPS 1
#if defined(__mips64__)
#define ASTIA_ELF_MIPS_XLEN 64
#else
#define ASTIA_ELF_MIPS_XLEN 32
#endif
#elif defined(__sparc__)
#define ASTIA_ELF_SPARC 1
#if defined(__sparc_v9__) || defined(__arch64__)
#define ASTIA_ELF_SPARC_XLEN 64
#else
#define ASTIA_ELF_SPARC_XLEN 32
#endif
#elif defined(__powerpc64__) || defined(__powerpc__)
#define ASTIA_ELF_PPC 1
#if defined(__powerpc64__)
#define ASTIA_ELF_PPC64 1
#endif
#elif defined(__aarch64__)
#define ASTIA_ELF_AARCH64 1
#endif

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

    // ELF data encoding of the target: ppc64 images are big-endian.
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    inline constexpr u8 elfdata_native = elfdatal2msb;
#else
    inline constexpr u8 elfdata_native = elfdatal2lsb;
#endif

    inline constexpr u16 et_rel     = 1;
    inline constexpr u16 et_exec    = 2;
    inline constexpr u16 et_dyn     = 3;
    inline constexpr u16 em_sparc   = 2;
    inline constexpr u16 em_sparcv9 = 43;
    inline constexpr u16 em_i386    = 3;
    inline constexpr u16 em_mips    = 8;
    inline constexpr u16 em_arm     = 40;
    inline constexpr u16 em_x86_64  = 62;
    inline constexpr u16 em_aarch64 = 183;
    inline constexpr u16 em_riscv   = 243;
    inline constexpr u16 em_ppc     = 20;
    inline constexpr u16 em_ppc64   = 21;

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
#elif defined(ASTIA_ELF_RISCV)
    inline constexpr u16 em_native = em_riscv;
    inline constexpr u8  elfclass_native =
        ASTIA_ELF_RISCV_XLEN == 32 ? elfclass32 : elfclass64;
    inline constexpr u32 r_native_none     = 0; // R_RISCV_NONE
    inline constexpr u32 r_native_relative = 3; // R_RISCV_RELATIVE
#elif defined(ASTIA_ELF_MIPS)
    inline constexpr u16 em_native = em_mips;
    inline constexpr u8  elfclass_native =
        ASTIA_ELF_MIPS_XLEN == 32 ? elfclass32 : elfclass64;
    inline constexpr u32 r_native_none     = 0; // R_MIPS_NONE
    inline constexpr u32 r_native_relative = 3; // R_MIPS_REL32
#elif defined(ASTIA_ELF_SPARC)
    inline constexpr u16 em_native = ASTIA_ELF_SPARC_XLEN == 64 ? em_sparcv9 : em_sparc;
    inline constexpr u8  elfclass_native =
        ASTIA_ELF_SPARC_XLEN == 32 ? elfclass32 : elfclass64;
    inline constexpr u32 r_native_none     = 0;  // R_SPARC_NONE
    inline constexpr u32 r_native_relative = 22; // R_SPARC_RELATIVE
#elif defined(ASTIA_ELF_TEST_PPC32)
    inline constexpr u16 em_native         = em_ppc;
    inline constexpr u8  elfclass_native   = elfclass32;
    inline constexpr u32 r_native_none     = 0;
    inline constexpr u32 r_native_relative = 22; // R_PPC_RELATIVE
#elif defined(ASTIA_ELF_TEST_PPC64)
    inline constexpr u16 em_native         = em_ppc64;
    inline constexpr u8  elfclass_native   = elfclass64;
    inline constexpr u32 r_native_none     = 0;
    inline constexpr u32 r_native_relative = 22; // R_PPC64_RELATIVE
#elif defined(__powerpc64__)
    inline constexpr u16 em_native         = em_ppc64;
    inline constexpr u8  elfclass_native   = elfclass64;
    inline constexpr u32 r_native_none     = 0;
    inline constexpr u32 r_native_relative = 22; // R_PPC64_RELATIVE
#elif defined(__powerpc__)
    inline constexpr u16 em_native         = em_ppc;
    inline constexpr u8  elfclass_native   = elfclass64;
    inline constexpr u32 r_native_none     = 0;
    inline constexpr u32 r_native_relative = 22; // R_PPC_RELATIVE
#elif defined(__i386__)
    inline constexpr u16 em_native         = em_i386;
    inline constexpr u8  elfclass_native   = elfclass32;
    inline constexpr u32 r_native_none     = 0; // R_386_NONE
    inline constexpr u32 r_native_relative = 8; // R_386_RELATIVE
#else
    inline constexpr u16 em_native         = em_x86_64;
    inline constexpr u8  elfclass_native   = elfclass64;
    inline constexpr u32 r_native_none     = 0;
    inline constexpr u32 r_native_relative = 8;
#endif

    /// MIPS packs up to three relocation types into r_info (for example
    /// R_MIPS_REL32/R_MIPS_64 is 0x1203); the primary type is the low byte.
    /// Every other native ABI uses the whole field.
    inline u32 native_primary_relocation(u32 type) {
#if defined(ASTIA_ELF_MIPS)
        return type & 0xffu;
#else
        return type;
#endif
    }

    inline bool native_is_none(u32 type) {
        return native_primary_relocation(type) == r_native_none;
    }

    inline bool native_is_relative(u32 type) {
        return native_primary_relocation(type) == r_native_relative;
    }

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

    inline constexpr u32 r_ppc64_none        = 0;
    inline constexpr u32 r_ppc64_rel24       = 10;
    inline constexpr u32 r_ppc64_addr64      = 38;
    inline constexpr u32 r_ppc64_toc16_lo    = 48;
    inline constexpr u32 r_ppc64_toc16_ha    = 50;
    inline constexpr u32 r_ppc64_toc16_lo_ds = 64;
    inline constexpr u32 r_ppc64_rel16_lo    = 250;
    inline constexpr u32 r_ppc64_rel16_ha    = 252;

    inline constexpr u32 r_x86_64_none     = 0;
    inline constexpr u32 r_x86_64_64       = 1;
    inline constexpr u32 r_x86_64_pc32     = 2;
    inline constexpr u32 r_x86_64_plt32    = 4;
    inline constexpr u32 r_x86_64_relative = 8;
    inline constexpr u32 r_x86_64_32       = 10;
    inline constexpr u32 r_x86_64_32s      = 11;

    // 32-bit x86 relocation types (ELF psABI, R_386_*).
    inline constexpr u32 r_386_none     = 0;
    inline constexpr u32 r_386_32       = 1;
    inline constexpr u32 r_386_pc32     = 2;
    inline constexpr u32 r_386_got32    = 3;
    inline constexpr u32 r_386_plt32    = 4;
    inline constexpr u32 r_386_relative = 8;

    // SPARC V9 relocation types; the numbers shared with V8 are listed in
    // the SPARC block below.
    inline constexpr u32 r_sparc_64  = 32;
    inline constexpr u32 r_sparc_h44 = 50;
    inline constexpr u32 r_sparc_m44 = 51;
    inline constexpr u32 r_sparc_l44 = 52;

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

    // MIPS O32 relocation types (ELF for the MIPS Architecture).

    // SPARC V8 relocation types (SPARC ELF ABI).
    inline constexpr u32 r_sparc_none    = 0;
    inline constexpr u32 r_sparc_32      = 3;
    inline constexpr u32 r_sparc_wdisp30 = 7;
    inline constexpr u32 r_sparc_hi22    = 9;
    inline constexpr u32 r_sparc_lo10    = 12;

    // 32-bit PowerPC ELF relocation types (PowerPC ELF ABI, R_PPC_*).
    inline constexpr u32 r_ppc_none           = 0;
    inline constexpr u32 r_ppc_addr32         = 1;
    inline constexpr u32 r_ppc_addr24         = 2;
    inline constexpr u32 r_ppc_addr16         = 3;
    inline constexpr u32 r_ppc_addr16_lo      = 4;
    inline constexpr u32 r_ppc_addr16_hi      = 5;
    inline constexpr u32 r_ppc_addr16_ha      = 6;
    inline constexpr u32 r_ppc_addr14         = 7;
    inline constexpr u32 r_ppc_rel24          = 10;
    inline constexpr u32 r_ppc_rel14          = 11;
    inline constexpr u32 r_ppc_rel14_brtaken  = 12;
    inline constexpr u32 r_ppc_rel14_brntaken = 13;
    inline constexpr u32 r_ppc_got16          = 14;
    inline constexpr u32 r_ppc_got16_lo       = 15;
    inline constexpr u32 r_ppc_got16_hi       = 16;
    inline constexpr u32 r_ppc_got16_ha       = 17;
    inline constexpr u32 r_ppc_pltrel24       = 18;
    inline constexpr u32 r_ppc_uaddr32        = 24;
    inline constexpr u32 r_ppc_uaddr16        = 25;
    inline constexpr u32 r_ppc_rel32          = 26;
    inline constexpr u32 r_ppc_plt32          = 27;
    inline constexpr u32 r_ppc_pltrel32       = 28;
    inline constexpr u32 r_ppc_relative       = 22;
    inline constexpr u32 r_ppc_emb_sda21      = 109;
    inline constexpr u32 r_ppc_emb_sda16_sda1 = 110;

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

    struct elf64_rel {
        u64 r_offset;
        u64 r_info;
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
    static_assert(sizeof(elf64_rel) == 16, "Elf64_Rel layout");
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
    // ABI is REL-only; RISC-V, MIPS O32 and SPARC V8 32-bit modules may use
    // REL (MIPS, ARM) or RELA.
#if defined(__arm__)
    using elf_ehdr = elf32_ehdr;
    using elf_phdr = elf32_phdr;
    using elf_shdr = elf32_shdr;
    using elf_sym  = elf32_sym;
    using elf_rel  = elf32_rel;
    using elf_rela = elf32_rel;
    using elf_dyn  = elf32_dyn;
#elif (defined(ASTIA_ELF_RISCV) && ASTIA_ELF_RISCV_XLEN == 32) || \
    (defined(ASTIA_ELF_MIPS) && ASTIA_ELF_MIPS_XLEN == 32) ||     \
    (defined(ASTIA_ELF_SPARC) && ASTIA_ELF_SPARC_XLEN == 32)
    using elf_ehdr = elf32_ehdr;
    using elf_phdr = elf32_phdr;
    using elf_shdr = elf32_shdr;
    using elf_sym  = elf32_sym;
    using elf_rel  = elf32_rel;
    using elf_rela = elf32_rela;
    using elf_dyn  = elf32_dyn;
#elif defined(__i386__)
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
#if defined(ASTIA_ELF_MIPS) && ASTIA_ELF_MIPS_XLEN == 64
    // MIPS64 N64 objects may carry SHT_REL entries (Elf64_Rel); every other
    // 64-bit module ABI supported here is RELA-only.
    using elf_rel = elf64_rel;
#else
    using elf_rel = elf64_rela;
#endif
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

#if defined(__arm__) || defined(__i386__) ||                    \
    (defined(ASTIA_ELF_RISCV) && ASTIA_ELF_RISCV_XLEN == 32) || \
    (defined(ASTIA_ELF_MIPS) && ASTIA_ELF_MIPS_XLEN == 32) ||   \
    (defined(ASTIA_ELF_SPARC) && ASTIA_ELF_SPARC_XLEN == 32)
    // ELF32 r_info packs the symbol in the high 24 bits and the type in the
    // low 8.  RISC-V 32-bit uses the same split as ARM even though its
    // relocation types are RELA-based; MIPS O32 and SPARC V8 share the split.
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

    inline constexpr u32 r_mips_none    = 0;
    inline constexpr u32 r_mips_16      = 1;
    inline constexpr u32 r_mips_32      = 2;
    inline constexpr u32 r_mips_rel32   = 3;
    inline constexpr u32 r_mips_26      = 4;
    inline constexpr u32 r_mips_hi16    = 5;
    inline constexpr u32 r_mips_lo16    = 6;
    inline constexpr u32 r_mips_gprel16 = 7;
    inline constexpr u32 r_mips_pc16    = 10;
    inline constexpr u32 r_mips_64      = 18;
    inline constexpr u32 r_mips_higher  = 28;
    inline constexpr u32 r_mips_highest = 29;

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

    /// Byte-order aware integer access.  ELF images carry their own endianness
    /// in e_ident[EI_DATA]; the host running the loader need not match it (the
    /// kernel is big-endian on ppc32, the host unit tests little-endian).
    inline u16 read_u16_bytes(const u8* source, bool big_endian) {
        if (big_endian)
            return static_cast<u16>((static_cast<u16>(source[0]) << 8) | source[1]);

        return static_cast<u16>(source[0] | (static_cast<u16>(source[1]) << 8));
    }

    inline u32 read_u32_bytes(const u8* source, bool big_endian = false) {
        u32 value = 0;

        for (usz i = 0; i < 4; ++i) {
            const usz shift = big_endian ? 3 - i : i;

            value |= static_cast<u32>(source[i]) << (shift * 8);
        }

        return value;
    }

    inline u64 read_u64_bytes(const u8* source, bool big_endian = false) {
        u64 value = 0;

        for (usz i = 0; i < 8; ++i) {
            const usz shift = big_endian ? 7 - i : i;

            value |= static_cast<u64>(source[i]) << (shift * 8);
        }

        return value;
    }

    inline void write_u16(u8* destination, u16 value, bool big_endian) {
        for (usz i = 0; i < 2; ++i) {
            const usz shift = big_endian ? 1 - i : i;

            destination[i] = static_cast<u8>(value >> (shift * 8));
        }
    }

    inline void write_u32(u8* destination, u32 value, bool big_endian = false) {
        for (usz i = 0; i < 4; ++i) {
            const usz shift = big_endian ? 3 - i : i;

            destination[i] = static_cast<u8>(value >> (shift * 8));
        }
    }

    inline void write_u64(u8* destination, u64 value, bool big_endian = false) {
        for (usz i = 0; i < 8; ++i) {
            const usz shift = big_endian ? 7 - i : i;

            destination[i] = static_cast<u8>(value >> (shift * 8));
        }
    }

#if defined(__arm__) || defined(__i386__) ||                    \
    (defined(ASTIA_ELF_RISCV) && ASTIA_ELF_RISCV_XLEN == 32) || \
    (defined(ASTIA_ELF_MIPS) && ASTIA_ELF_MIPS_XLEN == 32) ||   \
    (defined(ASTIA_ELF_SPARC) && ASTIA_ELF_SPARC_XLEN == 32)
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

    /// Header identity used by the linked-executable path: ELF64, little
    /// endian, native machine.
    inline bool ident_type(span<const u8> bytes, u16& type_out) {
        if (bytes.data() == nullptr || bytes.size() < sizeof(elf_ehdr))
            return false;

        const auto* eh = reinterpret_cast<const elf_ehdr*>(bytes.data());

        if (eh->e_ident[0] != elf_magic[0] || eh->e_ident[1] != elf_magic[1] ||
            eh->e_ident[2] != elf_magic[2] || eh->e_ident[3] != elf_magic[3])
            return false;

        if (eh->e_ident[ei_class] != elfclass_native ||
            eh->e_ident[ei_data] != elfdata_native || eh->e_machine != em_native)
            return false;

        type_out = eh->e_type;

        return true;
    }

    /// Header identity used by the relocatable (module) path.  ET_REL images
    /// may be ELF32 or ELF64 and either byte order; the machine must still be
    /// the one this kernel runs on.
    inline bool ident_relocatable(span<const u8> bytes, u16& type_out) {
        if (bytes.data() == nullptr || bytes.size() < 52)
            return false;

        const u8* ident = bytes.data();

        if (ident[0] != elf_magic[0] || ident[1] != elf_magic[1] ||
            ident[2] != elf_magic[2] || ident[3] != elf_magic[3])
            return false;

        const u8 elf_class = ident[ei_class];
        const u8 elf_data  = ident[ei_data];

        if ((elf_class != elfclass32 && elf_class != elfclass64) ||
            (elf_data != elfdatal2lsb && elf_data != elfdatal2msb))
            return false;

        const bool big = elf_data == elfdatal2msb;

        if (read_u16_bytes(bytes.data() + 18, big) != em_native)
            return false;

        type_out = read_u16_bytes(bytes.data() + 16, big);

        return true;
    }

    /// Class- and byte-order-agnostic view of an ELF image.  All structure
    /// fields are read through the accessors below, so ELF32 and ELF64 share
    /// one loader for both the relocatable and the executable paths.
    struct view {
        const u8*   base        = nullptr;
        usz         len         = 0;
        bool        is64        = false;
        bool        big         = false;
        const u8*   eh          = nullptr;
        const u8*   sh          = nullptr;
        u16         shentsize   = 0;
        u16         shnum       = 0;
        u16         sym_index   = 0;
        const u8*   sym         = nullptr;
        usz         sym_entsize = 0;
        usz         symcount    = 0;
        const char* str         = nullptr;
        usz         strsize     = 0;
        const char* shstr       = nullptr;
        usz         shstrsize   = 0;
    };

    inline usz ehdr_size(const view& v) {
        return v.is64 ? sizeof(elf64_ehdr) : 52;
    }

    inline u16 eh_shnum(const view& v) {
        return read_u16_bytes(v.eh + (v.is64 ? 60 : 48), v.big);
    }

    inline u16 eh_phnum(const view& v) {
        return read_u16_bytes(v.eh + (v.is64 ? 56 : 44), v.big);
    }

    inline u16 eh_shentsize(const view& v) {
        return read_u16_bytes(v.eh + (v.is64 ? 58 : 46), v.big);
    }

    inline u16 eh_shstrndx(const view& v) {
        return read_u16_bytes(v.eh + (v.is64 ? 62 : 50), v.big);
    }

    inline u64 eh_shoff(const view& v) {
        return v.is64 ? read_u64_bytes(v.eh + 40, v.big)
                      : read_u32_bytes(v.eh + 32, v.big);
    }

    inline u16 eh_machine(const view& v) {
        return read_u16_bytes(v.eh + 18, v.big);
    }

    inline u32 sh_name(const view& v, u16 index) {
        return read_u32_bytes(v.sh + static_cast<usz>(index) * v.shentsize, v.big);
    }

    inline u32 sh_type(const view& v, u16 index) {
        return read_u32_bytes(v.sh + static_cast<usz>(index) * v.shentsize + 4, v.big);
    }

    inline u64 sh_flags(const view& v, u16 index) {
        const u8* p = v.sh + static_cast<usz>(index) * v.shentsize;

        return v.is64 ? read_u64_bytes(p + 8, v.big) : read_u32_bytes(p + 8, v.big);
    }

    inline u64 sh_offset(const view& v, u16 index) {
        const u8* p = v.sh + static_cast<usz>(index) * v.shentsize;

        return v.is64 ? read_u64_bytes(p + 24, v.big) : read_u32_bytes(p + 16, v.big);
    }

    inline u64 sh_size(const view& v, u16 index) {
        const u8* p = v.sh + static_cast<usz>(index) * v.shentsize;

        return v.is64 ? read_u64_bytes(p + 32, v.big) : read_u32_bytes(p + 20, v.big);
    }

    inline u32 sh_link(const view& v, u16 index) {
        const u8* p = v.sh + static_cast<usz>(index) * v.shentsize;

        return read_u32_bytes(p + (v.is64 ? 40 : 24), v.big);
    }

    inline u32 sh_info(const view& v, u16 index) {
        const u8* p = v.sh + static_cast<usz>(index) * v.shentsize;

        return read_u32_bytes(p + (v.is64 ? 44 : 28), v.big);
    }

    inline u64 sh_addralign(const view& v, u16 index) {
        const u8* p = v.sh + static_cast<usz>(index) * v.shentsize;

        return v.is64 ? read_u64_bytes(p + 48, v.big) : read_u32_bytes(p + 32, v.big);
    }

    inline u64 sh_entsize(const view& v, u16 index) {
        const u8* p = v.sh + static_cast<usz>(index) * v.shentsize;

        return v.is64 ? read_u64_bytes(p + 56, v.big) : read_u32_bytes(p + 36, v.big);
    }

    inline u32 sym_name(const view& v, usz index) {
        return read_u32_bytes(v.sym + index * v.sym_entsize, v.big);
    }

    inline u8 sym_info(const view& v, usz index) {
        const u8* p = v.sym + index * v.sym_entsize;

        return v.is64 ? p[4] : p[12];
    }

    inline u8 sym_other(const view& v, usz index) {
        const u8* p = v.sym + index * v.sym_entsize;

        return v.is64 ? p[5] : p[13];
    }

    inline u16 sym_shndx(const view& v, usz index) {
        const u8* p = v.sym + index * v.sym_entsize;

        return read_u16_bytes(p + (v.is64 ? 6 : 14), v.big);
    }

    inline u64 sym_value(const view& v, usz index) {
        const u8* p = v.sym + index * v.sym_entsize;

        return v.is64 ? read_u64_bytes(p + 8, v.big) : read_u32_bytes(p + 4, v.big);
    }

    inline u64 sym_size(const view& v, usz index) {
        const u8* p = v.sym + index * v.sym_entsize;

        return v.is64 ? read_u64_bytes(p + 16, v.big) : read_u32_bytes(p + 8, v.big);
    }

    inline usz rela_entsize(const view& v) {
        return v.is64 ? sizeof(elf64_rela) : 12;
    }

    inline u64 rela_offset(const view& v, const u8* entry) {
        return v.is64 ? read_u64_bytes(entry, v.big) : read_u32_bytes(entry, v.big);
    }

    inline u32 rela_type(const view& v, const u8* entry) {
        if (v.is64)
            return static_cast<u32>(read_u64_bytes(entry + 8, v.big));

        return read_u32_bytes(entry + 4, v.big) & 0xffu;
    }

    inline u32 rela_symbol(const view& v, const u8* entry) {
        if (v.is64)
            return static_cast<u32>(read_u64_bytes(entry + 8, v.big) >> 32);

        return read_u32_bytes(entry + 4, v.big) >> 8;
    }

    inline i64 rela_addend(const view& v, const u8* entry) {
        if (v.is64)
            return static_cast<i64>(read_u64_bytes(entry + 16, v.big));

        return static_cast<i64>(static_cast<i32>(read_u32_bytes(entry + 8, v.big)));
    }

    /// SHT_REL entries (32-bit ARM, ELF32 in general) carry no explicit
    /// addend: it lives in the field being patched.
    inline usz rel_entsize(const view& v) {
        return v.is64 ? 16 : 8;
    }

    inline u64 rel_offset(const view& v, const u8* entry) {
        return v.is64 ? read_u64_bytes(entry, v.big) : read_u32_bytes(entry, v.big);
    }

    inline u32 rel_type(const view& v, const u8* entry) {
        if (v.is64)
            return static_cast<u32>(read_u64_bytes(entry + 8, v.big));

        return read_u32_bytes(entry + 4, v.big) & 0xffu;
    }

    inline u32 rel_symbol(const view& v, const u8* entry) {
        if (v.is64)
            return static_cast<u32>(read_u64_bytes(entry + 8, v.big) >> 32);

        return read_u32_bytes(entry + 4, v.big) >> 8;
    }

    inline usz pointer_size(const view& v) {
        return v.is64 ? 8 : 4;
    }

    inline bool read_pointer(const view& v, const u8* source, u64& out) {
        if (v.is64) {
            out = read_u64_bytes(source, v.big);

            return true;
        }

        out = read_u32_bytes(source, v.big);

        return true;
    }

    /// Write a relocated pointer of the image's class and byte order.
    inline void write_pointer(const view& v, u8* destination, u64 value) {
        if (v.is64)
            write_u64(destination, value, v.big);
        else
            write_u32(destination, static_cast<u32>(value), v.big);
    }

    /// True when `value` fits the image's pointer width.
    inline bool pointer_fits(const view& v, u64 value) {
        return v.is64 || value <= 0xffffffffull;
    }

    /// Header identity used by the linked-executable path: any ELF class and
    /// byte order the machine can actually run, native machine.
    inline bool ident_executable(span<const u8> bytes, view& v) {
        if (bytes.data() == nullptr || bytes.size() < 52)
            return false;

        const u8* ident = bytes.data();

        if (ident[0] != elf_magic[0] || ident[1] != elf_magic[1] ||
            ident[2] != elf_magic[2] || ident[3] != elf_magic[3])
            return false;

        const u8 elf_class = ident[ei_class];
        const u8 elf_data  = ident[ei_data];

        if ((elf_class != elfclass32 && elf_class != elfclass64) ||
            (elf_data != elfdatal2lsb && elf_data != elfdatal2msb))
            return false;

        v      = view{};
        v.base = bytes.data();
        v.len  = bytes.size();
        v.eh   = bytes.data();
        v.is64 = elf_class == elfclass64;
        v.big  = elf_data == elfdatal2msb;

        // The header accessors read up to the native header size; the 52-byte
        // floor above only covers ELF32.
        if (bytes.size() < ehdr_size(v))
            return false;

        // A linked executable is entered directly, so its class must match
        // the pointer width and its byte order must match the CPU.
        if (v.is64 != (sizeof(void*) == 8))
            return false;

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        constexpr bool native_big = true;
#else
        constexpr bool native_big = false;
#endif
        if (v.big != native_big)
            return false;

        return eh_machine(v) == em_native;
    }

    inline usz ehdr_native_size(const view& v) {
        return v.is64 ? sizeof(elf64_ehdr) : 52;
    }

    inline usz phdr_native_size(const view& v) {
        return v.is64 ? sizeof(elf64_phdr) : 32;
    }

    inline u16 eh_type(const view& v) {
        return read_u16_bytes(v.eh + 16, v.big);
    }

    inline u64 eh_entry(const view& v) {
        return v.is64 ? read_u64_bytes(v.eh + 24, v.big)
                      : read_u32_bytes(v.eh + 24, v.big);
    }

    inline u64 eh_phoff(const view& v) {
        return v.is64 ? read_u64_bytes(v.eh + 32, v.big)
                      : read_u32_bytes(v.eh + 28, v.big);
    }

    inline u16 eh_ehsize(const view& v) {
        return read_u16_bytes(v.eh + (v.is64 ? 52 : 40), v.big);
    }

    inline u16 eh_phentsize(const view& v) {
        return read_u16_bytes(v.eh + (v.is64 ? 54 : 42), v.big);
    }

    inline u32 eh_flags(const view& v) {
        return read_u32_bytes(v.eh + (v.is64 ? 48 : 36), v.big);
    }

    /// Class- and byte-order-neutral program header, so the executable
    /// loader reads ELF32 and ELF64 through one code path.
    struct program_header {
        u32 p_type   = 0;
        u32 p_flags  = 0;
        u64 p_offset = 0;
        u64 p_vaddr  = 0;
        u64 p_paddr  = 0;
        u64 p_filesz = 0;
        u64 p_memsz  = 0;
        u64 p_align  = 0;
    };

    inline program_header read_phdr(const view& v, const u8* entry) {
        program_header out{};

        out.p_type = read_u32_bytes(entry, v.big);

        if (v.is64) {
            out.p_flags  = read_u32_bytes(entry + 4, v.big);
            out.p_offset = read_u64_bytes(entry + 8, v.big);
            out.p_vaddr  = read_u64_bytes(entry + 16, v.big);
            out.p_paddr  = read_u64_bytes(entry + 24, v.big);
            out.p_filesz = read_u64_bytes(entry + 32, v.big);
            out.p_memsz  = read_u64_bytes(entry + 40, v.big);
            out.p_align  = read_u64_bytes(entry + 48, v.big);
        }
        else {
            out.p_offset = read_u32_bytes(entry + 4, v.big);
            out.p_vaddr  = read_u32_bytes(entry + 8, v.big);
            out.p_paddr  = read_u32_bytes(entry + 12, v.big);
            out.p_filesz = read_u32_bytes(entry + 16, v.big);
            out.p_memsz  = read_u32_bytes(entry + 20, v.big);
            out.p_flags  = read_u32_bytes(entry + 24, v.big);
            out.p_align  = read_u32_bytes(entry + 28, v.big);
        }

        return out;
    }

    /// Dynamic entry size and field accessors, shared by both ELF classes.
    inline usz dyn_entsize(const view& v) {
        return v.is64 ? sizeof(elf64_dyn) : 8;
    }

    inline i64 dyn_tag(const view& v, const u8* entry) {
        if (v.is64)
            return static_cast<i64>(read_u64_bytes(entry, v.big));

        return static_cast<i64>(static_cast<i32>(read_u32_bytes(entry, v.big)));
    }

    inline u64 dyn_val(const view& v, const u8* entry) {
        return v.is64 ? read_u64_bytes(entry + 8, v.big)
                      : read_u32_bytes(entry + 4, v.big);
    }

    bool symbol_name(const view& v, usz index, const char*& out);
    bool section_name(const view& v, u16 index, const char*& out, usz& out_size);
    bool parse_relocatable(span<const u8> bytes, view& v,
                           relocatable_diagnostic* diagnostic = nullptr);
    bool sym_addr(const view& v, const env& e, const void* const* sec_base, u32 index,
                  u64& out);
} // namespace astia::elf::loader::detail
