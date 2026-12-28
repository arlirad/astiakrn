// ELF format parsing and validation.
//
// Structure layouts and constants below are taken from the System V ABI
// (ELF32 and ELF64, mirrored by glibc's <elf.h>) and the per-machine
// relocation supplements. They are redeclared locally so the kernel build
// stays freestanding and the host test does not depend on a system header.

#include <astia/strings.hpp>

#include "loader/internal.hpp"

namespace astia::elf::loader {
    using namespace detail;

    namespace detail {
        namespace {
            relocatable_problem note(relocatable_diagnostic* diagnostic,
                                     relocatable_problem problem, usz observed = 0,
                                     usz limit = 0) {
                if (diagnostic != nullptr) {
                    diagnostic->problem  = problem;
                    diagnostic->observed = observed;
                    diagnostic->limit    = limit;
                }

                return problem;
            }

            bool reject(relocatable_diagnostic* diagnostic, relocatable_problem problem,
                        usz observed = 0, usz limit = 0) {
                (void) note(diagnostic, problem, observed, limit);

                return false;
            }
        } // namespace

        // ====================================================================
        //  Relocatable (ET_REL) path
        // ====================================================================

        bool symbol_name(const view& v, usz index, const char*& out) {
            if (index >= v.symcount)
                return false;

            const u32 name_offset = sym_name(v, index);

            if (name_offset >= v.strsize)
                return false;

            const char* name = v.str + name_offset;
            string_view name_view;

            if (!string_view{name, v.strsize - name_offset}.find_nul(name_view))
                return false;

            out = name_view.data;

            return true;
        }

        bool section_name(const view& v, u16 index, const char*& out, usz& out_size) {
            if (index >= v.shnum || v.shstr == nullptr)
                return false;

            const u32 offset = sh_name(v, index);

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

        // Validate the section table, then locate the symbol table and its
        // linked string table. Returns false on anything malformed or
        // truncated.  Works for ELF32 and ELF64, either byte order.
        bool parse_relocatable(span<const u8> bytes, view& v,
                               relocatable_diagnostic* diagnostic) {
            const usz len  = bytes.size();
            u16       type = 0;

            if (!ident_relocatable(bytes, type) || type != et_rel)
                return reject(diagnostic, relocatable_problem::not_relocatable);

            v.base = bytes.data();
            v.len  = bytes.size();
            v.eh   = bytes.data();
            v.is64 = v.eh[ei_class] == elfclass64;
            v.big  = v.eh[ei_data] == elfdatal2msb;

            if (len < ehdr_size(v))
                return reject(diagnostic, relocatable_problem::not_relocatable);

            v.shnum = eh_shnum(v);

            if (v.shnum == 0)
                return reject(diagnostic, relocatable_problem::not_relocatable);

            // e_shnum is 16-bit while max_sections is a usz policy value;
            // the cast keeps the check generic if the cap is ever lowered.
            if (static_cast<usz>(v.shnum) > max_sections)
                return reject(diagnostic, relocatable_problem::section_limit, v.shnum,
                              max_sections);

            if (eh_phnum(v) > max_program_headers)
                return reject(diagnostic, relocatable_problem::program_header_limit,
                              eh_phnum(v), max_program_headers);

            v.shentsize = eh_shentsize(v);

            const u16 expected_shentsize =
                static_cast<u16>(v.is64 ? sizeof(elf64_shdr) : 40);

            if (v.shentsize != expected_shentsize)
                return reject(diagnostic, relocatable_problem::not_relocatable);

            if (!in_bounds(eh_shoff(v), static_cast<u64>(v.shnum) * v.shentsize, len))
                return reject(diagnostic, relocatable_problem::not_relocatable);

            v.sh = v.base + eh_shoff(v);

            const u16 shstrndx = eh_shstrndx(v);

            if (shstrndx >= v.shnum)
                return reject(diagnostic, relocatable_problem::not_relocatable);

            if (sh_type(v, shstrndx) != sht_strtab)
                return reject(diagnostic, relocatable_problem::not_relocatable);

            const u64 shstr_offset = sh_offset(v, shstrndx);
            const u64 shstr_size   = sh_size(v, shstrndx);

            if (!in_bounds(shstr_offset, shstr_size, len))
                return reject(diagnostic, relocatable_problem::string_table_limit,
                              static_cast<usz>(shstr_size),
                              shstr_offset <= len ? len - shstr_offset : 0);

            v.shstr     = reinterpret_cast<const char*>(v.base + shstr_offset);
            v.shstrsize = static_cast<usz>(shstr_size);

            // Locate SHT_SYMTAB and follow sh_link to its SHT_STRTAB.
            for (u16 i = 0; i < v.shnum; ++i) {
                const u64 align = sh_addralign(v, i);

                if (i != 0 && align != 0 && !is_power_of_two(align))
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                if (sh_type(v, i) != sht_symtab)
                    continue;

                v.sym_entsize = v.is64 ? sizeof(elf64_sym) : 16;

                if (sh_entsize(v, i) != v.sym_entsize)
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                if (sh_size(v, i) % v.sym_entsize != 0)
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                if (!in_bounds(sh_offset(v, i), sh_size(v, i), len))
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                const u32 str_index = sh_link(v, i);

                if (str_index >= v.shnum)
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                if (sh_type(v, str_index) != sht_strtab)
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                const u64 str_offset = sh_offset(v, str_index);
                const u64 str_size   = sh_size(v, str_index);

                if (!in_bounds(str_offset, str_size, len))
                    return reject(diagnostic, relocatable_problem::string_table_limit,
                                  static_cast<usz>(str_size),
                                  str_offset <= len ? len - str_offset : 0);

                v.sym       = v.base + sh_offset(v, i);
                v.symcount  = sh_size(v, i) / v.sym_entsize;
                v.str       = reinterpret_cast<const char*>(v.base + str_offset);
                v.strsize   = static_cast<usz>(str_size);
                v.sym_index = i;

                for (usz j = 0; j < v.symcount; ++j) {
                    const char* name = nullptr;

                    if (!symbol_name(v, j, name))
                        return reject(diagnostic, relocatable_problem::not_relocatable);
                }

                return true;
            }

            // No symbol table: nothing to relocate or enter.
            return reject(diagnostic, relocatable_problem::not_relocatable);
        }

        // Resolve a symbol to its runtime address. `sec_base` holds the load
        // address of each allocated section (null for non-allocated ones).
        // Defined symbols fold in their section base; undefined globals go
        // through the caller's resolver.
        bool sym_addr(const view& v, const env& e, const void* const* sec_base, u32 index,
                      u64& out) {
            if (index >= v.symcount)
                return false;

            const u16 shndx = sym_shndx(v, index);
            const u64 value = sym_value(v, index);

            if (shndx == shn_undef) {
                const char* name = nullptr;

                if (!symbol_name(v, index, name))
                    return false;

                u64 resolved = e.resolve != nullptr ? e.resolve(e.ctx, name) : 0;
                if (resolved == 0) {
                    // A weak undefined symbol is allowed to be null; anything
                    // else must resolve or the image is unusable.
                    if (st_bind(sym_info(v, index)) == stb_weak) {
                        out = 0;

                        return true;
                    }

                    return false;
                }

                out = resolved;

                return true;
            }

            if (shndx == shn_abs) {
                out = value;

                return true;
            }

            if (shndx == shn_common) {
                return false; // COMMON not supported in this first cut
            }

            if (shndx >= v.shnum || sec_base[shndx] == nullptr) {
                return false; // symbol lives in a non-allocated section
            }

            if (value >= sh_size(v, shndx) ||
                value > ~u64{0} - reinterpret_cast<u64>(sec_base[shndx]))
                return false;

            out = reinterpret_cast<u64>(sec_base[shndx]) + value;

            return true;
        }
    } // namespace detail

    // ========================================================================
    //  Shared entry points
    // ========================================================================

    relocatable_problem audit_relocatable(span<const u8>          bytes,
                                          relocatable_diagnostic* diagnostic) {
        if (diagnostic != nullptr)
            *diagnostic = {};

        view v;

        if (!detail::parse_relocatable(bytes, v, diagnostic)) {
            if (diagnostic == nullptr)
                return relocatable_problem::not_relocatable;

            if (diagnostic->problem == relocatable_problem::none)
                diagnostic->problem = relocatable_problem::not_relocatable;

            return diagnostic->problem;
        }

        usz init_entries = 0;
        usz fini_entries = 0;

        const u16 machine    = eh_machine(v);
        const usz ptr_size   = pointer_size(v);
        const usz rela_entry = rela_entsize(v);

        for (u16 i = 0; i < v.shnum; ++i) {
            const u32 type = sh_type(v, i);

            // REL sections keep the addend in the field being patched. That is
            // the 32-bit ARM ABI; the other supported machines use RELA.
            if (type == sht_rel) {
                const u32 info = sh_info(v, i);

                if (info >= v.shnum)
                    return detail::note(diagnostic, relocatable_problem::not_relocatable);

                if ((sh_flags(v, static_cast<u16>(info)) & shf_alloc) == 0)
                    continue;

                if (machine != em_arm && machine != em_i386 && machine != em_mips &&
                    machine != em_sparc)
                    return detail::note(diagnostic,
                                        relocatable_problem::unsupported_relocation);

                const u64 rel_entry      = rel_entsize(v);
                const u64 rel_sec_offset = sh_offset(v, i);
                const u64 rel_sec_size   = sh_size(v, i);

                if (sh_link(v, i) != v.sym_index || sh_entsize(v, i) != rel_entry ||
                    rel_sec_size % rel_entry != 0)
                    return detail::note(diagnostic, relocatable_problem::not_relocatable);

                if (!in_bounds(rel_sec_offset, rel_sec_size, v.len))
                    return detail::note(diagnostic, relocatable_problem::relocation_limit,
                                        static_cast<usz>(rel_sec_size),
                                        rel_sec_offset <= v.len ? v.len - rel_sec_offset
                                                                : 0);

                const u8* rel = v.base + rel_sec_offset;

                const usz count = static_cast<usz>(rel_sec_size / rel_entry);

                for (usz k = 0; k < count; ++k) {
                    const u32 entry_type = rel_type(v, rel + k * rel_entry);

                    switch (machine) {
                    case em_arm:
                        switch (entry_type) {
                        case r_arm_none:
                        case r_arm_abs32:
                        case r_arm_rel32:
                        case r_arm_call:
                        case r_arm_jump24:
                        case r_arm_pc24:
                        case r_arm_target1:
                        case r_arm_v4bx:
                        case r_arm_prel31:
                        case r_arm_movw_abs_nc:
                        case r_arm_movt_abs:
                        case r_arm_movw_prel_nc:
                        case r_arm_movt_prel:
                            break;
                        default:
                            return detail::note(
                                diagnostic, relocatable_problem::unsupported_relocation);
                        }

                        break;
                    case em_i386:
                        switch (entry_type) {
                        case r_386_none:
                        case r_386_32:
                        case r_386_pc32:
                        case r_386_plt32:
                            break;
                        default:
                            return detail::note(
                                diagnostic, relocatable_problem::unsupported_relocation);
                        }

                        break;
                    case em_mips:
                        switch (entry_type) {
                        case r_mips_none:
                        case r_mips_32:
                        case r_mips_26:
                        case r_mips_hi16:
                        case r_mips_lo16:
                        case r_mips_gprel16:
                        case r_mips_pc16:
                        case r_mips_64:
                        case r_mips_higher:
                        case r_mips_highest:
                            break;
                        default:
                            return detail::note(
                                diagnostic, relocatable_problem::unsupported_relocation);
                        }

                        break;
                    default:
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }
                }

                continue;
            }

            if (type == sht_init_array || type == sht_fini_array) {
                const u64 size = sh_size(v, i);

                if (size % ptr_size != 0)
                    return detail::note(diagnostic, relocatable_problem::not_relocatable);

                const usz count = static_cast<usz>(size / ptr_size);

                usz& total = type == sht_init_array ? init_entries : fini_entries;

                if (count > max_init_array_entries - total)
                    return detail::note(diagnostic, relocatable_problem::init_array_limit,
                                        total + count, max_init_array_entries);

                total += count;

                continue;
            }

            if (type != sht_rela)
                continue;

            const u32 info   = sh_info(v, i);
            const u64 size   = sh_size(v, i);
            const u64 offset = sh_offset(v, i);

            if (info >= v.shnum || sh_link(v, i) != v.sym_index ||
                sh_entsize(v, i) != rela_entry || size % rela_entry != 0)
                return detail::note(diagnostic, relocatable_problem::not_relocatable);

            if (!in_bounds(offset, size, v.len))
                return detail::note(diagnostic, relocatable_problem::relocation_limit,
                                    static_cast<usz>(size),
                                    offset <= v.len ? v.len - offset : 0);

            if ((sh_flags(v, static_cast<u16>(info)) & shf_alloc) == 0)
                continue;

            const u8* rela = v.base + offset;

            const usz count = static_cast<usz>(size / rela_entry);

            for (usz k = 0; k < count; ++k) {
                const u32 reloc = rela_type(v, rela + k * rela_entry);

                switch (machine) {
                case em_x86_64:
                    switch (reloc) {
                    case r_x86_64_none:
                    case r_x86_64_64:
                    case r_x86_64_pc32:
                    case r_x86_64_plt32:
                        break;
                    case r_x86_64_32:
                    case r_x86_64_32s:
                        return detail::note(diagnostic,
                                            relocatable_problem::incompatible_code_model);
                    default:
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }

                    break;
                case em_aarch64:
                    switch (reloc) {
                    case r_aarch64_none:
                    case r_aarch64_abs64:
                    case r_aarch64_prel64:
                    case r_aarch64_prel32:
                    case r_aarch64_adr_prel_pg_hi21:
                    case r_aarch64_add_abs_lo12_nc:
                    case r_aarch64_ldst8_abs_lo12_nc:
                    case r_aarch64_ldst16_abs_lo12_nc:
                    case r_aarch64_ldst32_abs_lo12_nc:
                    case r_aarch64_ldst64_abs_lo12_nc:
                    case r_aarch64_call26:
                    case r_aarch64_jump26:
                        break;
                    case r_aarch64_abs32:
                        return detail::note(diagnostic,
                                            relocatable_problem::incompatible_code_model);
                    default:
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }

                    break;
                case em_riscv:
                    switch (reloc) {
                    case r_riscv_none:
                    case r_riscv_64:
                    case r_riscv_32:
                    case r_riscv_relative:
                    case r_riscv_branch:
                    case r_riscv_jal:
                    case r_riscv_call:
                    case r_riscv_call_plt:
                    case r_riscv_pcrel_hi20:
                    case r_riscv_pcrel_lo12_i:
                    case r_riscv_pcrel_lo12_s:
                    case r_riscv_hi20:
                    case r_riscv_lo12_i:
                    case r_riscv_lo12_s:
                    case r_riscv_32_pcrel:
                    case r_riscv_align:
                    case r_riscv_rvc_branch:
                    case r_riscv_rvc_jump:
                    case r_riscv_relax:
                        break;
                    default:
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }

                    break;
                case em_i386:
                    switch (reloc) {
                    case r_386_none:
                    case r_386_32:
                    case r_386_pc32:
                    case r_386_plt32:
                        break;
                    default:
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }

                    break;
                case em_mips:
                    switch (reloc) {
                    case r_mips_none:
                    case r_mips_32:
                    case r_mips_26:
                    case r_mips_hi16:
                    case r_mips_lo16:
                    case r_mips_gprel16:
                    case r_mips_pc16:
                    case r_mips_64:
                    case r_mips_higher:
                    case r_mips_highest:
                        break;
                    default:
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }

                    break;
                case em_sparc:
                    switch (reloc) {
                    case r_sparc_none:
                    case r_sparc_32:
                    case r_sparc_wdisp30:
                    case r_sparc_hi22:
                    case r_sparc_lo10:
                        break;
                    default:
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }

                    break;
                case em_sparcv9:
                    switch (reloc) {
                    case r_sparc_none:
                    case r_sparc_wdisp30:
                    case r_sparc_64:
                    case r_sparc_h44:
                    case r_sparc_m44:
                    case r_sparc_l44:
                        break;
                    default:
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }

                    break;
                case em_ppc:
                    switch (reloc) {
                    case r_ppc_none:
                    case r_ppc_addr32:
                    case r_ppc_uaddr32:
                    case r_ppc_addr16:
                    case r_ppc_uaddr16:
                    case r_ppc_addr16_lo:
                    case r_ppc_addr16_hi:
                    case r_ppc_addr16_ha:
                    case r_ppc_rel24:
                    case r_ppc_pltrel24:
                    case r_ppc_rel14:
                    case r_ppc_rel32:
                    case r_ppc_plt32:
                    case r_ppc_pltrel32:
                        break;
                    default:
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }

                    break;
                case em_ppc64:
                    switch (reloc) {
                    case r_ppc64_none:
                    case r_ppc64_addr64:
                    case r_ppc64_toc16_lo:
                    case r_ppc64_toc16_ha:
                    case r_ppc64_toc16_lo_ds:
                    case r_ppc64_rel16_lo:
                    case r_ppc64_rel16_ha:
                    case r_ppc64_rel24:
                        break;
                    default:
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }

                    break;
                default:
                    return detail::note(diagnostic,
                                        relocatable_problem::unsupported_relocation);
                }
            }
        }

        return relocatable_problem::none;
    }

    const char* relocatable_problem_text(relocatable_problem problem) {
        switch (problem) {
        case relocatable_problem::none:
            return "compatible";
        case relocatable_problem::not_relocatable:
            return "not a well-formed relocatable module";
        case relocatable_problem::section_limit:
            return "section count exceeds the loader limit";
        case relocatable_problem::program_header_limit:
            return "program header count exceeds the loader limit";
        case relocatable_problem::init_array_limit:
            return "init/fini array entry count exceeds the loader limit";
        case relocatable_problem::string_table_limit:
            return "string table extends past the image";
        case relocatable_problem::relocation_limit:
            return "relocation table extends past the image";
        case relocatable_problem::incompatible_code_model:
            return "R_X86_64_32/32S cannot address the direct-map image; "
                   "rebuild with -mcmodel=large";
        case relocatable_problem::unsupported_relocation:
            return "unsupported relocation type";
        }

        return "unknown";
    }

    namespace {
        usz append(char* out, usz capacity, usz position, const char* text) {
            while (*text != '\0') {
                if (position + 1 < capacity)
                    out[position] = *text;

                ++position;
                ++text;
            }

            return position;
        }

        usz append_char(char* out, usz capacity, usz position, char value) {
            if (position + 1 < capacity)
                out[position] = value;

            return position + 1;
        }

        usz append_number(char* out, usz capacity, usz position, usz value) {
            char digits[32];
            usz  count = 0;

            do {
                digits[count++] = static_cast<char>('0' + value % 10);
                value /= 10;
            } while (value != 0);

            while (count != 0) {
                position = append_char(out, capacity, position, digits[--count]);
            }

            return position;
        }
    } // namespace

    usz relocatable_diagnostic_text(const relocatable_diagnostic& diagnostic, char* out,
                                    usz capacity) {
        usz position =
            append(out, capacity, 0, relocatable_problem_text(diagnostic.problem));

        if (diagnostic.observed == 0 && diagnostic.limit == 0) {
            if (capacity != 0)
                out[position < capacity ? position : capacity - 1] = '\0';

            return position;
        }

        position = append(out, capacity, position, " (observed ");
        position = append_number(out, capacity, position, diagnostic.observed);
        position = append(out, capacity, position, ", limit ");
        position = append_number(out, capacity, position, diagnostic.limit);
        position = append(out, capacity, position, ")");

        if (capacity != 0)
            out[position < capacity ? position : capacity - 1] = '\0';

        return position;
    }

    kind kind_of(span<const u8> bytes) {
        u16 type = 0;

        // Module images may be ELF32 or ELF64, either byte order; linked
        // executables must match the running machine's class and byte order.
        if (ident_relocatable(bytes, type) && type == et_rel)
            return kind::relocatable;

        view v{};

        if (!ident_executable(bytes, v))
            return kind::none;

        switch (eh_type(v)) {
        case et_exec:
            return kind::executable;
        case et_dyn:
            return kind::dyn;
        default:
            return kind::none;
        }
    }

    bool load(span<const u8> bytes, const env& e, image& out) {
        return load(bytes, e, out, nullptr);
    }

    bool load(span<const u8> bytes, const env& e, image& out,
              relocatable_diagnostic* diagnostic) {
        switch (kind_of(bytes)) {
        case kind::relocatable:
            return load_relocatable(bytes, e, out, diagnostic);
        case kind::executable:
        case kind::dyn:
            return load_executable(bytes, e, out);
        default:
            return false;
        }
    }
} // namespace astia::elf::loader
