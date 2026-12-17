// x86-64 ELF format parsing and validation.
//
// Structure layouts and constants below are taken verbatim from the System V
// ABI x86-64 supplement (mirrored by glibc's <elf.h>). They are redeclared
// locally so the kernel build stays freestanding and the host test does not
// depend on a system header.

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

        bool symbol_name(const view& v, const elf_sym& sym, const char*& out) {
            if (sym.st_name >= v.strsize)
                return false;

            const char* name = v.str + sym.st_name;
            string_view name_view;

            if (!string_view{name, v.strsize - sym.st_name}.find_nul(name_view))
                return false;

            out = name_view.data;

            return true;
        }

        bool section_name(const view& v, u16 index, const char*& out, usz& out_size) {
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

        // Validate the section table, then locate the symbol table and its
        // linked string table. Returns false on anything malformed or
        // truncated.
        bool parse_relocatable(span<const u8> bytes, view& v,
                               relocatable_diagnostic* diagnostic) {
            const usz len  = bytes.size();
            u16       type = 0;

            if (!ident_type(bytes, type) || type != et_rel)
                return reject(diagnostic, relocatable_problem::not_relocatable);

            v.base = bytes.data();
            v.len  = bytes.size();
            v.eh   = reinterpret_cast<const elf_ehdr*>(v.base);

            const elf_ehdr& eh = *v.eh;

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

            if (eh.e_shentsize != sizeof(elf_shdr))
                return reject(diagnostic, relocatable_problem::not_relocatable);

            if (!in_bounds(eh.e_shoff, static_cast<u64>(eh.e_shnum) * sizeof(elf_shdr),
                           len))
                return reject(diagnostic, relocatable_problem::not_relocatable);

            v.sh    = reinterpret_cast<const elf_shdr*>(v.base + eh.e_shoff);
            v.shnum = eh.e_shnum;

            if (eh.e_shstrndx >= v.shnum)
                return reject(diagnostic, relocatable_problem::not_relocatable);

            const elf_shdr& shstr = v.sh[eh.e_shstrndx];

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
                const elf_shdr& sh = v.sh[i];

                if (i != 0 && sh.sh_addralign != 0 && !is_power_of_two(sh.sh_addralign))
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                if (sh.sh_type != sht_symtab)
                    continue;

                if (sh.sh_entsize != sizeof(elf_sym))
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                if (sh.sh_size % sizeof(elf_sym) != 0)
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                if (!in_bounds(sh.sh_offset, sh.sh_size, len))
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                if (sh.sh_link >= v.shnum)
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                const elf_shdr& str = v.sh[sh.sh_link];

                if (str.sh_type != sht_strtab)
                    return reject(diagnostic, relocatable_problem::not_relocatable);

                if (!in_bounds(str.sh_offset, str.sh_size, len))
                    return reject(diagnostic, relocatable_problem::string_table_limit,
                                  static_cast<usz>(str.sh_size),
                                  str.sh_offset <= len ? len - str.sh_offset : 0);

                v.sym       = reinterpret_cast<const elf_sym*>(v.base + sh.sh_offset);
                v.symcount  = sh.sh_size / sizeof(elf_sym);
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

        // Resolve a symbol to its runtime address. `sec_base` holds the load
        // address of each allocated section (null for non-allocated ones).
        // Defined symbols fold in their section base; undefined globals go
        // through the caller's resolver.
        bool sym_addr(const view& v, const env& e, const void* const* sec_base, u32 index,
                      u64& out) {
            if (index >= v.symcount)
                return false;

            const elf_sym& sym = v.sym[index];

            if (sym.st_shndx == shn_undef) {
                const char* name = nullptr;

                if (!symbol_name(v, sym, name))
                    return false;

                u64 resolved = e.resolve != nullptr ? e.resolve(e.ctx, name) : 0;
                if (resolved == 0) {
                    // A weak undefined symbol is allowed to be null; anything
                    // else must resolve or the image is unusable.
                    if (st_bind(sym.st_info) == stb_weak) {
                        out = 0;

                        return true;
                    }

                    return false;
                }

                out = resolved;

                return true;
            }

            if (sym.st_shndx == shn_abs) {
                out = sym.st_value;

                return true;
            }

            if (sym.st_shndx == shn_common) {
                return false; // COMMON not supported in this first cut
            }

            if (sym.st_shndx >= v.shnum || sec_base[sym.st_shndx] == nullptr) {
                return false; // symbol lives in a non-allocated section
            }

            const elf_shdr& section = v.sh[sym.st_shndx];

            if (sym.st_value >= section.sh_size ||
                sym.st_value > ~u64{0} - reinterpret_cast<u64>(sec_base[sym.st_shndx]))
                return false;

            out = reinterpret_cast<u64>(sec_base[sym.st_shndx]) + sym.st_value;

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

        for (u16 i = 0; i < v.shnum; ++i) {
            const elf_shdr& sh = v.sh[i];

            // The 64-bit module ABI applies RELA only: every arithmetic path
            // uses the explicit addend. 32-bit ARM has no RELA form, so there
            // REL is the ABI and each type is audited below.
            if (sh.sh_type == sht_rel) {
                if (sh.sh_info >= v.shnum)
                    return detail::note(diagnostic, relocatable_problem::not_relocatable);

                if ((v.sh[sh.sh_info].sh_flags & shf_alloc) == 0)
                    continue;

#if !defined(__arm__)
                return detail::note(diagnostic,
                                    relocatable_problem::unsupported_relocation);
#else
                if (sh.sh_link != v.sym_index || sh.sh_entsize != sizeof(elf_rel) ||
                    sh.sh_size % sizeof(elf_rel) != 0)
                    return detail::note(diagnostic, relocatable_problem::not_relocatable);

                if (!in_bounds(sh.sh_offset, sh.sh_size, v.len))
                    return detail::note(diagnostic, relocatable_problem::relocation_limit,
                                        static_cast<usz>(sh.sh_size),
                                        sh.sh_offset <= v.len ? v.len - sh.sh_offset : 0);

                const elf_rel* rel =
                    reinterpret_cast<const elf_rel*>(v.base + sh.sh_offset);

                const usz count = sh.sh_size / sizeof(elf_rel);

                for (usz k = 0; k < count; ++k) {
                    switch (r_type(rel[k].r_info)) {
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
                        return detail::note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                    }
                }

                continue;
#endif
            }

            if (sh.sh_type == sht_init_array || sh.sh_type == sht_fini_array) {
                if (sh.sh_size % sizeof(void*) != 0)
                    return detail::note(diagnostic, relocatable_problem::not_relocatable);

                const usz count = sh.sh_size / sizeof(void*);

                usz& total = sh.sh_type == sht_init_array ? init_entries : fini_entries;

                if (count > max_init_array_entries - total)
                    return detail::note(diagnostic, relocatable_problem::init_array_limit,
                                        total + count, max_init_array_entries);

                total += count;

                continue;
            }

            if (sh.sh_type != sht_rela)
                continue;

            if (sh.sh_info >= v.shnum || sh.sh_link != v.sym_index ||
                sh.sh_entsize != sizeof(elf_rela) || sh.sh_size % sizeof(elf_rela) != 0)
                return detail::note(diagnostic, relocatable_problem::not_relocatable);

            if (!in_bounds(sh.sh_offset, sh.sh_size, v.len))
                return detail::note(diagnostic, relocatable_problem::relocation_limit,
                                    static_cast<usz>(sh.sh_size),
                                    sh.sh_offset <= v.len ? v.len - sh.sh_offset : 0);

            if ((v.sh[sh.sh_info].sh_flags & shf_alloc) == 0)
                continue;

            const elf_rela* rela =
                reinterpret_cast<const elf_rela*>(v.base + sh.sh_offset);

            const usz count = sh.sh_size / sizeof(elf_rela);

            for (usz k = 0; k < count; ++k) {
                switch (r_type(rela[k].r_info)) {
#if defined(__x86_64__)
                case r_x86_64_none:
                case r_x86_64_64:
                case r_x86_64_pc32:
                case r_x86_64_plt32:
#endif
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
#if defined(__riscv)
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
#endif
                    break;
#if defined(__x86_64__)
                case r_x86_64_32:
                case r_x86_64_32s:
#endif
                case r_aarch64_abs32:
                    return detail::note(diagnostic,
                                        relocatable_problem::incompatible_code_model);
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

        if (!ident_type(bytes, type))
            return kind::none;

        switch (type) {
        case et_rel:
            return kind::relocatable;
        case et_exec:
            return kind::executable;
        case et_dyn:
            return kind::dyn;
        default:
            return kind::none;
        }
    }

    bool load(span<const u8> bytes, const env& e, image& out) {
        switch (kind_of(bytes)) {
        case kind::relocatable:
            return load_relocatable(bytes, e, out);
        case kind::executable:
        case kind::dyn:
            return load_executable(bytes, e, out);
        default:
            return false;
        }
    }
} // namespace astia::elf::loader
