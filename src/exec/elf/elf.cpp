// Class-generic ELF format parsing and validation.
//
// Structure layouts and constants below are taken verbatim from the System V
// ABI (and its MIPS/x86-64/AArch64 supplements, mirrored by glibc's <elf.h>).
// They are redeclared locally so the kernel build stays freestanding and the
// host test does not depend on a system header.
//
// Both ELF32 and ELF64 are accepted; the class-specific pieces live behind the
// elf_traits descriptor so the loading logic is written once.

#include <astia/strings.hpp>

#include "loader/internal.hpp"

namespace astia::elf::loader {
    using namespace detail;

    namespace {
        template <u8 Class>
        relocatable_problem audit_bytes(span<const u8>          bytes,
                                        relocatable_diagnostic* diagnostic) {
            using traits = elf_traits<Class>;
            using shdr   = typename traits::shdr;

            basic_view<Class> v;

            if (!parse_relocatable<Class>(bytes, v, diagnostic)) {
                if (diagnostic == nullptr)
                    return relocatable_problem::not_relocatable;

                if (diagnostic->problem == relocatable_problem::none)
                    diagnostic->problem = relocatable_problem::not_relocatable;

                return diagnostic->problem;
            }

            usz init_entries = 0;
            usz fini_entries = 0;

            for (u16 i = 0; i < v.shnum; ++i) {
                const shdr& sh = v.sh[i];

                if (sh.sh_type == sht_rel || sh.sh_type == sht_rela) {
                    if (sh.sh_info >= v.shnum)
                        return note(diagnostic, relocatable_problem::not_relocatable);

                    const bool is_rela = sh.sh_type == sht_rela;

                    // The ELF64 module ABI applies RELA only: every arithmetic
                    // path uses the explicit addend.  ELF32 MIPS O32 uses REL,
                    // where the addend lives in the relocated field, so both
                    // forms are supported there.
                    if constexpr (Class == elfclass64) {
                        if (!is_rela) {
                            if ((v.sh[sh.sh_info].sh_flags & shf_alloc) != 0)
                                return note(diagnostic,
                                            relocatable_problem::unsupported_relocation);

                            continue;
                        }
                    }

                    if (sh.sh_link != v.sym_index)
                        return note(diagnostic, relocatable_problem::not_relocatable);

                    const usz entry_size = is_rela ? sizeof(typename traits::rela)
                                                   : sizeof(typename traits::rel);

                    if (sh.sh_entsize != entry_size || sh.sh_size % entry_size != 0)
                        return note(diagnostic, relocatable_problem::not_relocatable);

                    if (!in_bounds(sh.sh_offset, sh.sh_size, v.len))
                        return note(diagnostic, relocatable_problem::relocation_limit,
                                    static_cast<usz>(sh.sh_size),
                                    sh.sh_offset <= v.len ? v.len - sh.sh_offset : 0);

                    if ((v.sh[sh.sh_info].sh_flags & shf_alloc) == 0)
                        continue;

                    const u8* entries = v.base + sh.sh_offset;

                    const usz count = sh.sh_size / entry_size;

                    for (usz k = 0; k < count; ++k) {
                        const u8* entry = entries + k * entry_size;

                        if constexpr (Class == elfclass64) {
                            const u64 info = read_u64_bytes(entry + 8);

                            switch (r_type(info)) {
                            case r_x86_64_none:
                            case r_x86_64_64:
                            case r_x86_64_pc32:
                            case r_x86_64_plt32:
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
                            case r_x86_64_32:
                            case r_x86_64_32s:
                            case r_aarch64_abs32:
                                return note(diagnostic,
                                            relocatable_problem::incompatible_code_model);
                            default:
                                return note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                            }
                        }
                        else {
                            const u32 info = read_u32_bytes(entry + 4);

                            // 32-bit x86 modules are REL with 32-bit
                            // absolute/PC-relative words; the image lives
                            // below 4 GiB on ILP32, so no code-model limit.
                            if (v.eh->e_machine == em_i386) {
                                switch (r_type(info)) {
                                case r_386_none:
                                case r_386_32:
                                case r_386_pc32:
                                    break;
                                default:
                                    return note(
                                        diagnostic,
                                        relocatable_problem::unsupported_relocation);
                                }

                                continue;
                            }

                            switch (r_type(info)) {
                            case r_mips_none:
                            case r_mips_32:
                            case r_mips_26:
                            case r_mips_hi16:
                            case r_mips_lo16:
                            case r_mips_gprel16:
                                break;
                            default:
                                return note(diagnostic,
                                            relocatable_problem::unsupported_relocation);
                            }
                        }
                    }

                    continue;
                }

                if (sh.sh_type == sht_init_array || sh.sh_type == sht_fini_array) {
                    if (sh.sh_size % traits::addr_size != 0)
                        return note(diagnostic, relocatable_problem::not_relocatable);

                    const usz count = sh.sh_size / traits::addr_size;

                    usz& total =
                        sh.sh_type == sht_init_array ? init_entries : fini_entries;

                    if (count > max_init_array_entries - total)
                        return note(diagnostic, relocatable_problem::init_array_limit,
                                    total + count, max_init_array_entries);

                    total += count;
                }
            }

            return relocatable_problem::none;
        }
    } // namespace

    // ========================================================================
    //  Shared entry points
    // ========================================================================

    relocatable_problem audit_relocatable(span<const u8>          bytes,
                                          relocatable_diagnostic* diagnostic) {
        if (diagnostic != nullptr)
            *diagnostic = {};

        u8 class_tag = 0;

        if (!ident_class(bytes, class_tag)) {
            if (diagnostic != nullptr)
                diagnostic->problem = relocatable_problem::not_relocatable;

            return relocatable_problem::not_relocatable;
        }

        if (class_tag == elfclass32)
            return audit_bytes<elfclass32>(bytes, diagnostic);

        return audit_bytes<elfclass64>(bytes, diagnostic);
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
        u8 class_tag = 0;

        if (!ident_class(bytes, class_tag))
            return kind::none;

        u16 type = 0;

        const bool known = class_tag == elfclass32 ? ident_type<elfclass32>(bytes, type)
                                                   : ident_type<elfclass64>(bytes, type);

        if (!known)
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
