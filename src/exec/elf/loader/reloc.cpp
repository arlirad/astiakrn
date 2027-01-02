#include "internal.hpp"

extern "C" {
astia::u32 astia_elf_load_failure = 0;
}

namespace astia::elf::loader {
    namespace {
        bool fail(int line) {
            if (astia_elf_load_failure == 0)
                astia_elf_load_failure = static_cast<u32>(line);

            return false;
        }
    } // namespace

    using namespace detail;

    namespace {
        bool str_eq(const char* a, const char* b) {
            while (*a != '\0' && *a == *b) {
                ++a;
                ++b;
            }

            return *a == *b;
        }

        bool starts_with(const char* value, const char* prefix) {
            while (*prefix != '\0') {
                if (*value != *prefix)
                    return false;

                ++value;
                ++prefix;
            }

            return true;
        }

        bool ends_with(const char* value, const char* suffix) {
            usz value_len = 0;

            while (value[value_len] != '\0') {
                ++value_len;
            }

            usz suffix_len = 0;

            while (suffix[suffix_len] != '\0') {
                ++suffix_len;
            }

            if (suffix_len > value_len)
                return false;

            return str_eq(value + value_len - suffix_len, suffix);
        }

        bool contains(const char* value, const char* needle) {
            for (usz i = 0; value[i] != '\0'; ++i) {
                if (starts_with(value + i, needle))
                    return true;
            }

            return false;
        }

        /// Coroutine lowering leaves compiler-generated frame helpers beside
        /// the entrypoint. GCC names them `<entry>.Frame.actor`/`.destroy`,
        /// Clang `<entry>.resume`/`.destroy`; both survive optimization. This
        /// is the strongest ABI evidence an ET_REL object exposes without
        /// executing it: a plain `int module_main()` has none of them.
        bool is_coroutine_frame_symbol(const char* name) {
            constexpr const char* entry_symbol = "_Z11module_mainv";
            constexpr const char* markers[]    = {".resume", ".destroy", ".Frame.actor",
                                                  ".Frame.destroy"};

            if (!contains(name, entry_symbol))
                return false;

            for (const char* marker : markers) {
                if (ends_with(name, marker))
                    return true;
            }

            return false;
        }

        bool array_priority(const char* name, usz name_size, const char* base,
                            u16& priority) {
            usz i = 0;

            while (base[i] != '\0') {
                if (i == name_size || name[i] != base[i])
                    return false;

                ++i;
            }

            if (i == name_size) {
                priority = 65535;

                return true;
            }

            if (name[i] != '.' || i + 1 == name_size)
                return false;

            ++i;

            u32 value = 0;

            for (; i != name_size; ++i) {
                if (name[i] < '0' || name[i] > '9')
                    return false;

                const u32 digit = static_cast<u32>(name[i] - '0');

                if (value > (65535u - digit) / 10u)
                    return false;

                value = value * 10u + digit;
            }

            priority = static_cast<u16>(value);

            return true;
        }

        struct array_section {
            const u8* data;
            usz       count;
            u16       index;
            u16       priority;
        };

#if defined(__arm__)
        /// ARM REL relocations keep their addend in the patched field; read
        /// it back with the encoding the relocation type defines.
        i64 implicit_addend(u32 type, const u8* field) {
            switch (type) {
            case r_arm_abs32:
            case r_arm_rel32:
            case r_arm_target1:
                return static_cast<i64>(read_u32_bytes(field));
            case r_arm_prel31: {
                u32 value = read_u32_bytes(field) & 0x7fffffffu;

                if ((value & 0x40000000u) != 0)
                    value |= 0x80000000u;

                return static_cast<i64>(value);
            }
            case r_arm_call:
            case r_arm_jump24:
            case r_arm_pc24: {
                const u32 instr = read_u32_bytes(field);
                i64       imm   = static_cast<i64>(instr & 0x00ffffffu) << 2;

                if ((imm & 0x02000000) != 0)
                    imm -= 0x04000000;

                return imm;
            }
            case r_arm_movw_abs_nc:
            case r_arm_movw_prel_nc: {
                const u32 instr = read_u32_bytes(field);

                return static_cast<i64>(((instr >> 4) & 0xf000u) | (instr & 0xfffu));
            }
            case r_arm_movt_abs:
            case r_arm_movt_prel: {
                const u32 instr = read_u32_bytes(field);
                const u32 imm   = ((instr >> 4) & 0xf000u) | (instr & 0xfffu);

                return static_cast<i64>(imm << 16);
            }
            default:
                return 0;
            }
        }
#endif

        void sort_array_sections(array_section* sections, usz count) {
            for (usz i = 1; i < count; ++i) {
                const array_section current = sections[i];

                usz j = i;

                while (j != 0 && (current.priority < sections[j - 1].priority ||
                                  (current.priority == sections[j - 1].priority &&
                                   current.index < sections[j - 1].index))) {
                    sections[j] = sections[j - 1];

                    --j;
                }

                sections[j] = current;
            }
        }

#if defined(ASTIA_ELF_RISCV)
        /// Section index of a symbol in this image's symbol table.
        [[nodiscard]] u16 symbol_section(const view& v, u32 index) {
            const u8* entry = v.sym + static_cast<usz>(index) * v.sym_entsize;

            return reinterpret_cast<const elf_sym*>(entry)->st_shndx;
        }

        // RISC-V immediate field patchers.  Each keeps the instruction's
        // opcode, registers and function bits and rewrites only the immediate.
        u32 riscv_patch_u(u32 instr, i64 value) {
            return (instr & 0xfffu) | (static_cast<u32>(value + 0x800) & 0xfffff000u);
        }

        u32 riscv_patch_i(u32 instr, i64 value) {
            return (instr & 0x000fffffu) | ((static_cast<u32>(value) & 0xfffu) << 20);
        }

        u32 riscv_patch_s(u32 instr, i64 value) {
            const u32 imm = static_cast<u32>(value) & 0xfffu;

            instr &= ~((0x7fu << 25) | (0x1fu << 7));
            instr |= ((imm >> 5) & 0x7fu) << 25;
            instr |= (imm & 0x1fu) << 7;

            return instr;
        }

        u32 riscv_patch_b(u32 instr, i64 value) {
            const u32 imm = static_cast<u32>(value) & 0x1fffu;

            instr &= ~((1u << 31) | (0x3fu << 25) | (0xfu << 8) | (1u << 7));
            instr |= ((imm >> 12) & 1u) << 31;
            instr |= ((imm >> 5) & 0x3fu) << 25;
            instr |= ((imm >> 1) & 0xfu) << 8;
            instr |= ((imm >> 11) & 1u) << 7;

            return instr;
        }

        u32 riscv_patch_j(u32 instr, i64 value) {
            const u32 imm = static_cast<u32>(value) & 0x1fffffu;

            instr &= ~((1u << 31) | (0x3ffu << 21) | (1u << 20) | (0xffu << 12));
            instr |= ((imm >> 20) & 1u) << 31;
            instr |= ((imm >> 1) & 0x3ffu) << 21;
            instr |= ((imm >> 11) & 1u) << 20;
            instr |= ((imm >> 12) & 0xffu) << 12;

            return instr;
        }

        u16 riscv_patch_cb(u16 instr, i64 value) {
            const u32 imm = static_cast<u32>(value) & 0x1ffu;

            instr &= static_cast<u16>(
                ~((1u << 12) | (3u << 10) | (3u << 5) | (3u << 3) | (1u << 2)));
            instr |= static_cast<u16>(((imm >> 8) & 1u) << 12);
            instr |= static_cast<u16>(((imm >> 3) & 3u) << 10);
            instr |= static_cast<u16>(((imm >> 6) & 3u) << 5);
            instr |= static_cast<u16>(((imm >> 1) & 3u) << 3);
            instr |= static_cast<u16>(((imm >> 5) & 1u) << 2);

            return instr;
        }

        u16 riscv_patch_cj(u16 instr, i64 value) {
            const u32 imm = static_cast<u32>(value) & 0xfffu;

            instr &= static_cast<u16>(~((1u << 12) | (1u << 11) | (3u << 9) | (1u << 8) |
                                        (1u << 7) | (1u << 6) | (7u << 3) | (1u << 2)));
            instr |= static_cast<u16>(((imm >> 11) & 1u) << 12);
            instr |= static_cast<u16>(((imm >> 4) & 1u) << 11);
            instr |= static_cast<u16>(((imm >> 8) & 3u) << 9);
            instr |= static_cast<u16>(((imm >> 10) & 1u) << 8);
            instr |= static_cast<u16>(((imm >> 6) & 1u) << 7);
            instr |= static_cast<u16>(((imm >> 7) & 1u) << 6);
            instr |= static_cast<u16>(((imm >> 1) & 7u) << 3);
            instr |= static_cast<u16>(((imm >> 5) & 1u) << 2);

            return instr;
        }
#endif
    } // namespace

    // ========================================================================
    //  Relocatable (ET_REL) loader
    // ========================================================================

    bool load_relocatable(span<const u8> bytes, const env& e, image& out,
                          relocatable_diagnostic* diagnostic) {
        const usz len = bytes.size();

        if (diagnostic != nullptr)
            *diagnostic = {};

        if (e.map == nullptr || e.unmap == nullptr)
            return fail(__LINE__);

        // Defence in depth: every ET_REL entry point re-checks the relocation
        // contract, so a direct caller cannot map an image the registry would
        // have refused.
        if (audit_relocatable(bytes, diagnostic) != relocatable_problem::none)
            return fail(__LINE__);

        out = {};

        view v;

        if (!parse_relocatable(bytes, v, diagnostic))
            return fail(__LINE__);

        // --- Pass 1: compute a contiguous layout for the SHF_ALLOC sections.
        // Keeping every section in one block guarantees internal PC32
        // relocations stay within 32-bit range, and gives us a single
        // allocation to hand back for later unload.
        //
        // The block is split into two page-aligned permission groups:
        // executable sections first, everything else after. Modules execute
        // from the owned mapping, so the registry flips the text group to
        // read-only executable once relocations are done.
        constexpr u64 permission_page = 4096;

        // Per-section base table, sized by the image instead of a fixed cap:
        // a large module must not overflow the kernel stack.  It comes from
        // the same map/unmap contract as the image block itself.
        const usz sec_base_bytes = static_cast<usz>(v.shnum) * sizeof(void*);

        void* sec_base_raw = e.map(e.ctx, 0, sec_base_bytes, alignof(void*), false);

        if (sec_base_raw == nullptr)
            return fail(__LINE__);

        struct section_base_table {
            const env& environment;
            void*      address;
            usz        size;

            ~section_base_table() {
                if (address != nullptr)
                    environment.unmap(environment.ctx, address, size);
            }
        } sec_base_guard{e, sec_base_raw, sec_base_bytes};

        void** const sec_base_storage = static_cast<void**>(sec_base_raw);

        for (usz i = 0; i < v.shnum; ++i) {
            sec_base_storage[i] = nullptr;
        }

#if defined(ASTIA_ELF_PPC)
        // An external call needs a cross-TOC (ppc64) or out-of-range branch
        // (ppc32) stub in executable memory: the callee's entry sequence is
        // absolute, and a direct REL24 leaves no room for a distant kernel
        // symbol.  The stub is `lis r12, hi; ori r12, r12, lo; mtctr r12;
        // bctr`, which preserves LR so the callee returns to the call site.
        //
        // The count must cover every relocation the apply pass below will
        // bounce through a stub: both RELA and REL section forms (ppc32
        // modules may use either) and the same `.TOC.` exclusion.  Counting
        // more than needed only wastes stub space; counting less would let
        // the apply pass run past the reservation.
        u64 branch_stub_count = 0;

        for (u16 i = 0; i < v.shnum; ++i) {
            const u32 section_type = sh_type(v, i);

            const bool is_rela = section_type == sht_rela;

            if (!is_rela && section_type != sht_rel)
                continue;

            if (sh_info(v, i) >= v.shnum ||
                (sh_flags(v, static_cast<u16>(sh_info(v, i))) & shf_alloc) == 0)
                continue;

            const usz entry_size = is_rela ? rela_entsize(v) : rel_entsize(v);

            if (sh_size(v, i) % entry_size != 0 ||
                !in_bounds(sh_offset(v, i), sh_size(v, i), len))
                continue;

            const u8* entries = v.base + sh_offset(v, i);

            const usz count = sh_size(v, i) / entry_size;

            for (usz k = 0; k < count; ++k) {
                const u8* entry = entries + k * entry_size;

                const u32 type = is_rela ? rela_type(v, entry) : rel_type(v, entry);

#if defined(ASTIA_ELF_PPC64)
                if (type != r_ppc64_rel24)
                    continue;
#else
                if (type != r_ppc_rel24 && type != r_ppc_pltrel24)
                    continue;
#endif

                const u32 symbol_index =
                    is_rela ? rela_symbol(v, entry) : rel_symbol(v, entry);

                if (symbol_index >= v.symcount || sym_shndx(v, symbol_index) != shn_undef)
                    continue;

                const char* name = nullptr;

                // `.TOC.` resolves to the module's own TOC base and never
                // takes a stub on either arch (both apply passes skip it),
                // so it is not counted here either.
                if (symbol_name(v, symbol_index, name) && str_eq(name, ".TOC."))
                    continue;

                ++branch_stub_count;
            }
        }
#elif defined(ASTIA_ELF_AARCH64)
        // A module executes from the kernel-mapping window, which is nowhere
        // near the kernel image, so a CALL26/JUMP26 (+/-128 MiB) to a kernel
        // symbol usually cannot reach.  Reserve one veneer per external
        // branch; the apply pass only routes a branch through it when the
        // direct encoding is out of range.  Internal branches stay inside the
        // single image block and never need one.
        u64 branch_stub_count = 0;

        for (u16 i = 0; i < v.shnum; ++i) {
            if (sh_type(v, i) != sht_rela)
                continue;

            if (sh_info(v, i) >= v.shnum ||
                (sh_flags(v, static_cast<u16>(sh_info(v, i))) & shf_alloc) == 0)
                continue;

            const usz entry_size = rela_entsize(v);

            if (sh_size(v, i) % entry_size != 0 ||
                !in_bounds(sh_offset(v, i), sh_size(v, i), len))
                continue;

            const u8* entries = v.base + sh_offset(v, i);

            const usz count = sh_size(v, i) / entry_size;

            for (usz k = 0; k < count; ++k) {
                const u8* entry = entries + k * entry_size;

                const u32 type = rela_type(v, entry);

                if (type != r_aarch64_call26 && type != r_aarch64_jump26)
                    continue;

                const u32 symbol_index = rela_symbol(v, entry);

                if (symbol_index >= v.symcount || sym_shndx(v, symbol_index) != shn_undef)
                    continue;

                ++branch_stub_count;
            }
        }
#else
        constexpr u64 branch_stub_count = 0;
#endif

        u64  offset      = 0;
        u64  stub_offset = 0;
        u64  max_align   = 1;
        bool any_alloc   = false;
        u64  exec_size   = 0;

        for (u32 group = 0; group < 2; ++group) {
            const bool executable = group == 0;

            if (executable && !checked_align_up(offset, permission_page, offset))
                return fail(__LINE__);

            for (u16 i = 0; i < v.shnum; ++i) {
                const u64 flags = sh_flags(v, i);

                if ((flags & shf_alloc) == 0)
                    continue;

                if (((flags & shf_execinstr) != 0) != executable)
                    continue;

                const u64 declared = sh_addralign(v, i);
                const u64 align    = declared == 0 ? 1 : declared;

                if (!is_power_of_two(align))
                    return fail(__LINE__);

                if (align > max_align)
                    max_align = align;

                u64 aligned = 0;

                if (!checked_align_up(offset, align, aligned) ||
                    !checked_add(aligned, sh_size(v, i), offset))
                    return false;

                any_alloc = true;
            }

            if (executable) {
                if (!checked_align_up(offset, 16, offset))
                    return false;

#if defined(ASTIA_ELF_PPC) || defined(ASTIA_ELF_AARCH64)
                stub_offset = offset;

                if (!checked_add(offset, branch_stub_count * 16, offset))
                    return false;
#else
                (void) branch_stub_count;
#endif

                if (!checked_align_up(offset, permission_page, offset))
                    return fail(__LINE__);

                exec_size = offset;
            }
        }

        if (!any_alloc || offset == 0)
            return fail(__LINE__);

        if (!checked_align_up(offset, permission_page, offset))
            return fail(__LINE__);

        if (offset > static_cast<u64>(~usz{0}))
            return fail(__LINE__);

        void* block =
            e.map(e.ctx, 0, static_cast<usz>(offset), static_cast<usz>(max_align), false);
        if (block == nullptr)
            return fail(__LINE__);

        struct mapped_block {
            const env& environment;
            void*      address;
            usz        size;

            ~mapped_block() {
                if (address != nullptr)
                    environment.unmap(environment.ctx, address, size);
            }

            void keep() {
                address = nullptr;
            }
        } mapped{e, block, static_cast<usz>(offset)};

        // Zero the whole block up front so .bss (SHT_NOBITS) and any padding
        // are already cleared without a separate pass.
        {
            u8* p = static_cast<u8*>(block);

            for (u64 i = 0; i < offset; ++i) {
                p[i] = 0;
            }
        }

        // --- Pass 2: place each allocated section and copy its contents.
        offset = 0;

        for (u32 group = 0; group < 2; ++group) {
            const bool executable = group == 0;

            for (u16 i = 0; i < v.shnum; ++i) {
                const u64 flags = sh_flags(v, i);

                if ((flags & shf_alloc) == 0) {
                    if (group == 0)
                        sec_base_storage[i] = nullptr;

                    continue;
                }

                if (((flags & shf_execinstr) != 0) != executable)
                    continue;

                const u64 declared = sh_addralign(v, i);
                const u64 align    = declared == 0 ? 1 : declared;
                u64       aligned  = 0;

                if (!checked_align_up(offset, align, aligned))
                    return fail(__LINE__);

                offset = aligned;

                u8* dst = static_cast<u8*>(block) + offset;

                sec_base_storage[i] = dst;

                // SHT_NOBITS (.bss) occupies memory but has no file bytes;
                // the block was zeroed above, so nothing to copy.
                if (sh_type(v, i) != sht_nobits) {
                    const u64 section_offset = sh_offset(v, i);
                    const u64 section_size   = sh_size(v, i);

                    if (!in_bounds(section_offset, section_size, len))
                        return false;

                    const u8* src = v.base + section_offset;

                    for (u64 k = 0; k < section_size; ++k) {
                        dst[k] = src[k];
                    }
                }

                if (!checked_add(offset, sh_size(v, i), offset))
                    return false;
            }

            if (executable)
                offset = exec_size;
        }

        // Hand the real section placements to an interested caller (the
        // module symbol registry) before the temporary table is released.
        if (e.section != nullptr) {
            for (u16 index = 0; index < v.shnum; ++index) {
                if (sec_base_storage[index] != nullptr)
                    e.section(e.section_ctx, index,
                              reinterpret_cast<u64>(sec_base_storage[index]),
                              sh_size(v, index));
            }
        }

        const void* const* sec_base = sec_base_storage;

        // ELFv2 TOC base: .toc + 0x8000.  `.TOC.` is an undefined global in
        // the module object and must resolve to the module's own TOC, not a
        // kernel symbol.
        u64 toc_base = 0;

        for (u16 i = 0; i < v.shnum; ++i) {
            const char* name = nullptr;

            usz size = 0;

            if (section_name(v, i, name, size) && str_eq(name, ".toc") &&
                sec_base[i] != nullptr) {
                toc_base = reinterpret_cast<u64>(sec_base[i]) + 0x8000;

                break;
            }
        }

        // --- Apply relocations. Each SHT_RELA/SHT_REL section names the
        // section it patches (sh_info) and the symbol table it uses
        // (sh_link).  RELA carries the addend explicitly; REL - the only form
        // 32-bit ARM emits - stores it in the field being patched.
        u64 next_stub = 0;

        for (u16 i = 0; i < v.shnum; ++i) {
            const u32 section_type = sh_type(v, i);

            const bool is_rela = section_type == sht_rela;

            if (!is_rela && section_type != sht_rel)
                continue;

            const u32 info = sh_info(v, i);

            if (info >= v.shnum)
                return false;

            const usz entry_size = is_rela ? rela_entsize(v) : rel_entsize(v);

            if (sh_link(v, i) != v.sym_index || sh_entsize(v, i) != entry_size ||
                sh_size(v, i) % entry_size != 0 ||
                !in_bounds(sh_offset(v, i), sh_size(v, i), len))
                return false;

            // A relocation against a section we did not load (.comment,
            // .debug_*, ...) patches data that is not in memory; skip it.
            if (sec_base[info] == nullptr)
                continue;

            u8* target = static_cast<u8*>(sec_base_storage[info]);

            const u64 target_size = sh_size(v, static_cast<u16>(info));
            const usz count       = static_cast<usz>(sh_size(v, i) / entry_size);

            const u8* entries = v.base + sh_offset(v, i);

#if defined(ASTIA_ELF_MIPS)
            // R_MIPS_HI16/R_MIPS_LO16 pairs are accumulated per relocation
            // section: each HI16 waits for the LO16 that supplies the low
            // half of the addend (AHL).
            constexpr usz max_pending_hi16 = 64;

            struct hi16_pending {
                u8* address;
                u64 symbol;
                u32 instruction;
                u64 addend; ///< RELA: this entry's own r_addend.
            };

            hi16_pending pending_hi16[max_pending_hi16];

            usz pending_hi16_count = 0;
#endif

            for (usz k = 0; k < count; ++k) {
                const u8* const entry = entries + k * entry_size;

                u64 r_offset  = 0;
                u32 sym_index = 0;
                u32 type      = 0;
                i64 a         = 0;

                if (is_rela) {
                    if (eh_machine(v) == em_arm)
                        return false; // The 32-bit ARM ABI has no RELA form.

                    r_offset  = rela_offset(v, entry);
                    sym_index = rela_symbol(v, entry);
                    type      = rela_type(v, entry);
                    a         = rela_addend(v, entry);
                }
                else {
                    r_offset  = rel_offset(v, entry);
                    sym_index = rel_symbol(v, entry);
                    type      = rel_type(v, entry);
                }

                if (type == r_native_none ||
                    (eh_machine(v) == em_aarch64 && type == r_aarch64_none))
                    continue;

#if defined(ASTIA_ELF_RISCV)
                // RELAX/ALIGN carry no symbol: RELAX only allows the linker
                // to shrink a sequence and ALIGN only pads it, so a
                // non-relaxing loader ignores both.
                if (type == r_riscv_relax || type == r_riscv_align)
                    continue;
#endif

                // The widest store below is 8 bytes; make sure the slot lies
                // inside the section it patches.  Relocation type numbers are
                // machine-specific, so the width is chosen per machine.
                u64 wsize = 4;

                // Relocation type numbers are architecture-specific, so each
                // width test is guarded by the machine that defines the
                // constant (R_RISCV_32 and R_X86_64_64 are both 1).
                switch (eh_machine(v)) {
                case em_x86_64:
                    if (type == r_x86_64_64)
                        wsize = 8;

                    break;
                case em_aarch64:
                    if (type == r_aarch64_abs64 || type == r_aarch64_prel64)
                        wsize = 8;

                    break;
                case em_riscv:
                    if (type == r_riscv_64 || type == r_riscv_call ||
                        type == r_riscv_call_plt)
                        wsize = 8;
                    else if (type == r_riscv_rvc_branch || type == r_riscv_rvc_jump)
                        wsize = 2;

                    break;
                case em_ppc:
                    if (type == r_ppc_addr16 || type == r_ppc_uaddr16 ||
                        type == r_ppc_addr16_lo || type == r_ppc_addr16_hi ||
                        type == r_ppc_addr16_ha)
                        wsize = 2;

                    break;
                case em_ppc64:
                    if (type == r_ppc64_addr64)
                        wsize = 8;

                    break;
                case em_arm:
                case em_i386:
                    break;
                case em_mips:
#if defined(ASTIA_ELF_MIPS) && ASTIA_ELF_MIPS_XLEN == 64
                    if (type == r_mips_64)
                        wsize = 8;
#endif
                    // Every other MIPS relocation implemented here patches
                    // one 32-bit instruction word or data word.
                    break;
                case em_sparc:
                    // Every SPARC V8 relocation implemented here patches one
                    // 32-bit instruction word or data word.
                    break;
                case em_sparcv9:
                    if (type == r_sparc_64)
                        wsize = 8;

                    break;
                default:
                    return false;
                }

                if (r_offset > target_size || wsize > target_size - r_offset)
                    return false;

                u64 s = 0;

                const u16 symbol_shndx = sym_shndx(v, sym_index);

                const char* symbol_text = nullptr;

                if (symbol_shndx == shn_undef && symbol_name(v, sym_index, symbol_text) &&
                    str_eq(symbol_text, ".TOC.")) {
                    if (toc_base == 0)
                        return false;

                    s = toc_base;
                }
                else if (!sym_addr(v, e, sec_base, sym_index, s)) {
                    return false;
                }

                const u64 p = reinterpret_cast<u64>(target) + r_offset;

                if (!is_rela) {
#if defined(__arm__)
                    a = implicit_addend(type, reinterpret_cast<const u8*>(p));
#elif defined(__i386__)
                    // R_386_* REL relocations carry the addend in the
                    // patched 32-bit word (ELF psABI).
                    a = static_cast<i64>(read_u32_bytes(reinterpret_cast<const u8*>(p)));
#elif defined(ASTIA_ELF_MIPS)
                    // MIPS modules may be REL (O32) or REL (N64) as well as
                    // RELA: the addend lives in the field, and each case below
                    // knows how to read it.
                    if (eh_machine(v) != em_mips)
                        return false;
#else
                    // REL is not part of the 64-bit module ABI.
                    return false;
#endif
                }

                switch (eh_machine(v)) {
                case em_i386:
                    switch (type) {
                    case r_386_32: {
                        const u64 value = s + static_cast<u64>(a);
                        if (value > 0xffffffffull)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(value));
                        break;
                    }
                    case r_386_pc32:
                    case r_386_plt32: {
                        // 32-bit x86 PC-relative arithmetic wraps modulo
                        // 2^32: a call from the low direct map to a
                        // kernel-half symbol is a valid negative
                        // displacement, so no signed-range check.
                        write_u32(reinterpret_cast<u8*>(p),
                                  static_cast<u32>(s + static_cast<u64>(a) - p));
                        break;
                    }
                    default:
                        return false;
                    }

                    break;
                case em_x86_64:
                    switch (type) {
                    case r_x86_64_64: {
                        write_u64(reinterpret_cast<u8*>(p), s + static_cast<u64>(a));
                        break;
                    }
                    case r_x86_64_pc32:
                    case r_x86_64_plt32: {
                        i64 rel = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if (rel < -2147483648LL || rel > 2147483647LL) {
                            return false; // does not fit signed 32-bit
                        }

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(rel));
                        break;
                    }
                    case r_x86_64_32: {
                        u64 val = s + static_cast<u64>(a);
                        if (val > 0xffffffffull)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(val));
                        break;
                    }
                    case r_x86_64_32s: {
                        i64 val = static_cast<i64>(s) + a;

                        if (val < -2147483648LL || val > 2147483647LL)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(val));
                        break;
                    }
                    default:
                        return false;
                    }

                    break;
                case em_aarch64:
                    switch (type) {
                    case r_aarch64_abs64:
                        write_u64(reinterpret_cast<u8*>(p), s + static_cast<u64>(a));
                        break;
                    case r_aarch64_abs32: {
                        const u64 val = s + static_cast<u64>(a);
                        if (val > 0xffffffffull)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(val));
                        break;
                    }
                    case r_aarch64_prel64:
                        write_u64(reinterpret_cast<u8*>(p), s + static_cast<u64>(a) - p);
                        break;
                    case r_aarch64_prel32: {
                        const i64 rel = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if (rel < -2147483648LL || rel > 2147483647LL)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(rel));
                        break;
                    }
                    case r_aarch64_adr_prel_pg_hi21: {
                        const u64 sa = s + static_cast<u64>(a);

                        const i64 page_delta =
                            static_cast<i64>(sa >> 12) - static_cast<i64>(p >> 12);

                        if (page_delta < -(1LL << 20) || page_delta >= (1LL << 20))
                            return false;

                        const u32 imm = static_cast<u32>(page_delta) & 0x1fffffu;

                        u32 instr = read_u32_bytes(reinterpret_cast<const u8*>(p));

                        instr &= ~((0x3u << 29) | (0x7ffffu << 5));
                        instr |= ((imm & 0x3u) << 29) | (((imm >> 2) & 0x7ffffu) << 5);

                        write_u32(reinterpret_cast<u8*>(p), instr);
                        break;
                    }
                    case r_aarch64_add_abs_lo12_nc:
                    case r_aarch64_ldst8_abs_lo12_nc: {
                        const u32 imm =
                            static_cast<u32>(s + static_cast<u64>(a)) & 0xfffu;

                        u32 instr = read_u32_bytes(reinterpret_cast<const u8*>(p));

                        instr &= ~(0xfffu << 10);
                        instr |= imm << 10;

                        write_u32(reinterpret_cast<u8*>(p), instr);
                        break;
                    }
                    case r_aarch64_ldst16_abs_lo12_nc:
                    case r_aarch64_ldst32_abs_lo12_nc:
                    case r_aarch64_ldst64_abs_lo12_nc: {
                        const u32 shift = type == r_aarch64_ldst16_abs_lo12_nc   ? 1
                                          : type == r_aarch64_ldst32_abs_lo12_nc ? 2
                                                                                 : 3;

                        const u32 imm =
                            (static_cast<u32>(s + static_cast<u64>(a)) & 0xfffu) >> shift;

                        u32 instr = read_u32_bytes(reinterpret_cast<const u8*>(p));

                        instr &= ~(0xfffu << 10);
                        instr |= imm << 10;

                        write_u32(reinterpret_cast<u8*>(p), instr);
                        break;
                    }
                    case r_aarch64_call26:
                    case r_aarch64_jump26: {
                        const u64 destination = s + static_cast<u64>(a);

                        i64 delta = static_cast<i64>(destination) - static_cast<i64>(p);

                        if ((delta & 3) != 0)
                            return false;

                        i64 words = delta >> 2;

                        const bool in_range =
                            words >= -(1LL << 25) && words < (1LL << 25);

#if defined(ASTIA_ELF_AARCH64)
                        // Out of reach: branch to a veneer that loads the
                        // full destination and jumps through IP0 (x16),
                        // which AAPCS64 reserves for veneers.  BR keeps LR,
                        // so a BL still returns to its call site.  The
                        // counting pass reserved one veneer per external
                        // branch; the veneer block sits in the executable
                        // group, well inside the +/-128 MiB window.
                        if (!in_range && symbol_shndx == shn_undef) {
                            if (next_stub >= branch_stub_count)
                                return false;

                            u8* stub =
                                static_cast<u8*>(block) + stub_offset + next_stub * 16;

                            ++next_stub;

                            write_u32(stub + 0, 0x58000050u); // ldr x16, #8
                            write_u32(stub + 4, 0xd61f0200u); // br  x16
                            write_u64(stub + 8, destination);

                            delta = static_cast<i64>(reinterpret_cast<u64>(stub)) -
                                    static_cast<i64>(p);
                            words = delta >> 2;
                        }
                        else if (!in_range) {
                            return false;
                        }
#else
                        if (!in_range)
                            return false;
#endif

                        if (words < -(1LL << 25) || words >= (1LL << 25))
                            return false;

                        u32 instr = read_u32_bytes(reinterpret_cast<const u8*>(p));

                        instr &= ~0x03ffffffu;
                        instr |= static_cast<u32>(words) & 0x03ffffffu;

                        write_u32(reinterpret_cast<u8*>(p), instr);
                        break;
                    }
                    default:
                        return false;
                    }

                    break;
                case em_ppc:
                    switch (type) {
                    case r_ppc_addr32:
                    case r_ppc_uaddr32: {
                        const u64 val = s + static_cast<u64>(a);
                        if (val > 0xffffffffull)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(val), v.big);
                        break;
                    }
                    case r_ppc_addr16:
                    case r_ppc_uaddr16:
                    case r_ppc_addr16_lo:
                        write_u16(reinterpret_cast<u8*>(p),
                                  static_cast<u16>(s + static_cast<u64>(a)), v.big);
                        break;
                    case r_ppc_addr16_hi:
                        write_u16(reinterpret_cast<u8*>(p),
                                  static_cast<u16>((s + static_cast<u64>(a)) >> 16),
                                  v.big);
                        break;
                    case r_ppc_addr16_ha: {
                        const u64 val = s + static_cast<u64>(a) + 0x8000u;

                        write_u16(reinterpret_cast<u8*>(p), static_cast<u16>(val >> 16),
                                  v.big);
                        break;
                    }
                    case r_ppc_rel24:
                    case r_ppc_pltrel24: {
                        u64 branch_target = s;
                        i64 branch_addend = a;

                        // An external call may be farther than the 24-bit
                        // branch field reaches: bounce through the reserved
                        // stub, which branches absolutely and keeps LR.
                        // `.TOC.` is resolved to the TOC base above and never
                        // takes a stub - the counting pass reserves against
                        // the same rule.
                        if (symbol_shndx == shn_undef &&
                            !(symbol_text != nullptr && str_eq(symbol_text, ".TOC."))) {
                            if (s > 0xffffffffull)
                                return false;

                            // The stub branches absolutely, so it must carry
                            // the full target s + a: the delta below is taken
                            // against the stub, and a nonzero addend (bl
                            // ext+4, PLTREL24 offsets) would land mid-stub.
                            const i64 target = static_cast<i64>(s) + a;

                            if (target < 0 || target > 0xffffffffLL)
                                return false;

                            if (next_stub >= branch_stub_count)
                                return false;

                            u8* stub =
                                static_cast<u8*>(block) + stub_offset + next_stub * 16;

                            ++next_stub;

                            write_u32(stub + 0,
                                      0x3d800000u |
                                          (static_cast<u32>(target >> 16) & 0xffffu),
                                      v.big);
                            write_u32(stub + 4,
                                      0x618c0000u | (static_cast<u32>(target) & 0xffffu),
                                      v.big);
                            write_u32(stub + 8, 0x7d8903a6u, v.big);  // mtctr r12
                            write_u32(stub + 12, 0x4e800420u, v.big); // bctr

                            branch_target = reinterpret_cast<u64>(stub);
                            branch_addend = 0; // already in the stub
                        }

                        const i64 delta = static_cast<i64>(branch_target) +
                                          branch_addend - static_cast<i64>(p);

                        if (delta < -0x02000000LL || delta > 0x01fffffcLL ||
                            (delta & 3) != 0)
                            return false;

                        u32 instr = read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        instr = (instr & 0xfc000003u) |
                                (static_cast<u32>(delta) & 0x03fffffcu);

                        write_u32(reinterpret_cast<u8*>(p), instr, v.big);
                        break;
                    }
                    case r_ppc_rel14:
                    case r_ppc_rel14_brtaken:
                    case r_ppc_rel14_brntaken: {
                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if (delta < -0x8000LL || delta > 0x7ffcLL || (delta & 3) != 0)
                            return false;

                        u32 instr = read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        instr = (instr & 0xffff0003u) |
                                (static_cast<u32>(delta) & 0x0000fffc);

                        if (type == r_ppc_rel14_brtaken)
                            instr |= 0x00200000u;
                        else if (type == r_ppc_rel14_brntaken)
                            instr &= ~0x00200000u;

                        write_u32(reinterpret_cast<u8*>(p), instr, v.big);
                        break;
                    }
                    case r_ppc_rel32:
                    case r_ppc_plt32:
                    case r_ppc_pltrel32: {
                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if (delta < -2147483648LL || delta > 2147483647LL)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(delta),
                                  v.big);
                        break;
                    }
                    default:
                        return false;
                    }

                    break;
                case em_ppc64:
                    switch (type) {
                    case r_ppc64_addr64:
                        write_u64(reinterpret_cast<u8*>(p), s + static_cast<u64>(a));
                        break;
                    case r_ppc64_rel24: {
                        const bool cross_toc =
                            symbol_shndx == shn_undef &&
                            !(symbol_text != nullptr && str_eq(symbol_text, ".TOC."));

                        u64 branch_target = s;
                        u64 branch_addend = static_cast<u64>(a);

                        if (cross_toc) {
                            // The stub carries the full target (symbol plus
                            // addend); the branch to it gets no addend.
                            const u64 stub_value = s + static_cast<u64>(a);
                            if (stub_value > 0xffffffffull)
                                return false;

                            if (next_stub >= branch_stub_count)
                                return false;

                            u8* stub =
                                static_cast<u8*>(block) + stub_offset + next_stub * 16;

                            ++next_stub;

                            write_u32(stub + 0,
                                      0x3d800000u |
                                          (static_cast<u32>(stub_value >> 16) & 0xffffu),
                                      v.big);
                            write_u32(stub + 4,
                                      0x618c0000u |
                                          (static_cast<u32>(stub_value) & 0xffffu),
                                      v.big);
                            write_u32(stub + 8, 0x7d8903a6u, v.big);  // mtctr r12
                            write_u32(stub + 12, 0x4e800420u, v.big); // bctr

                            branch_target = reinterpret_cast<u64>(stub);
                            branch_addend = 0;
                        }

                        const i64 delta =
                            static_cast<i64>(branch_target + branch_addend) -
                            static_cast<i64>(p);

                        // The LI field holds a 24-bit signed BYTE displacement
                        // (bits 2..25): +-2^25 bytes, like ppc32.
                        if (delta < -0x02000000LL || delta > 0x01fffffcLL ||
                            (delta & 3) != 0)
                            return false;

                        u32 instr = read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        instr &= 0xfc000003u;
                        instr |= static_cast<u32>(delta) & 0x03fffffcu;

                        write_u32(reinterpret_cast<u8*>(p), instr, v.big);
                        break;
                    }
                    case r_ppc64_rel16_ha:
                    case r_ppc64_rel16_lo: {
                        // r_offset names the halfword field: P is that field
                        // address (ELFv2 ABI 3.5, and the assembler's +2/+6
                        // addends cancel it).  The instruction word carrying
                        // the field starts at the aligned address.
                        const u64 place = p & ~u64{3};

                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        u32 instr =
                            read_u32_bytes(reinterpret_cast<const u8*>(place), v.big);

                        if (type == r_ppc64_rel16_ha) {
                            const u32 high = static_cast<u32>(
                                ((delta >> 16) + ((delta & 0x8000) != 0)) & 0xffff);

                            instr = (instr & ~0xffffu) | high;
                        }
                        else {
                            instr =
                                (instr & ~0xffffu) | (static_cast<u32>(delta) & 0xffff);
                        }

                        write_u32(reinterpret_cast<u8*>(place), instr, v.big);
                        break;
                    }
                    case r_ppc64_toc16_ha:
                    case r_ppc64_toc16_lo: {
                        if (toc_base == 0)
                            return false;

                        const i64 delta =
                            static_cast<i64>(s) + a - static_cast<i64>(toc_base);

                        const u64 place = p & ~u64{3};

                        u32 instr =
                            read_u32_bytes(reinterpret_cast<const u8*>(place), v.big);

                        if (type == r_ppc64_toc16_ha) {
                            const u32 high = static_cast<u32>(
                                ((delta >> 16) + ((delta & 0x8000) != 0)) & 0xffff);

                            instr = (instr & ~0xffffu) | high;
                        }
                        else {
                            instr =
                                (instr & ~0xffffu) | (static_cast<u32>(delta) & 0xffff);
                        }

                        write_u32(reinterpret_cast<u8*>(place), instr, v.big);
                        break;
                    }
                    case r_ppc64_toc16_lo_ds: {
                        if (toc_base == 0)
                            return false;

                        const i64 delta =
                            static_cast<i64>(s) + a - static_cast<i64>(toc_base);

                        const u64 place = p & ~u64{3};

                        u32 instr =
                            read_u32_bytes(reinterpret_cast<const u8*>(place), v.big);

                        if ((delta & 3) != (instr & 3))
                            return false;

                        instr =
                            (instr & 0xffff0003u) | (static_cast<u32>(delta) & 0xfffcu);

                        write_u32(reinterpret_cast<u8*>(place), instr, v.big);
                        break;
                    }
                    default:
                        return false;
                    }

                    break;
#if defined(__arm__)
                case em_arm:
                    switch (type) {
                    case r_arm_v4bx:
                        break;
                    case r_arm_abs32:
                    case r_arm_target1:
                        write_u32(reinterpret_cast<u8*>(p),
                                  static_cast<u32>(s + static_cast<u64>(a)));
                        break;
                    case r_arm_rel32:
                        write_u32(reinterpret_cast<u8*>(p),
                                  static_cast<u32>(s + static_cast<u64>(a) - p));
                        break;
                    case r_arm_call:
                    case r_arm_jump24:
                    case r_arm_pc24: {
                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if ((delta & 3) != 0)
                            return false;

                        const i64 words = delta >> 2;

                        if (words < -(1LL << 23) || words >= (1LL << 23))
                            return false;

                        u32 instr = read_u32_bytes(reinterpret_cast<const u8*>(p));

                        instr &= 0xff000000u;
                        instr |= static_cast<u32>(words) & 0x00ffffffu;

                        write_u32(reinterpret_cast<u8*>(p), instr);
                        break;
                    }
                    case r_arm_prel31:
                        write_u32(reinterpret_cast<u8*>(p),
                                  static_cast<u32>(static_cast<i64>(s) + a -
                                                   static_cast<i64>(p)) &
                                      0x7fffffffu);
                        break;
                    case r_arm_movw_abs_nc:
                    case r_arm_movw_prel_nc: {
                        const u64 value = type == r_arm_movw_prel_nc
                                              ? s + static_cast<u64>(a) - p
                                              : s + static_cast<u64>(a);

                        const u32 imm   = static_cast<u32>(value) & 0xffffu;
                        u32       instr = read_u32_bytes(reinterpret_cast<const u8*>(p));

                        instr &= ~((0xfu << 16) | 0xfffu);
                        instr |= ((imm >> 12) & 0xfu) << 16;
                        instr |= imm & 0xfffu;

                        write_u32(reinterpret_cast<u8*>(p), instr);
                        break;
                    }
                    case r_arm_movt_abs:
                    case r_arm_movt_prel: {
                        const u64 value = type == r_arm_movt_prel
                                              ? s + static_cast<u64>(a) - p
                                              : s + static_cast<u64>(a);

                        const u32 imm   = static_cast<u32>(value >> 16) & 0xffffu;
                        u32       instr = read_u32_bytes(reinterpret_cast<const u8*>(p));

                        instr &= ~((0xfu << 16) | 0xfffu);
                        instr |= ((imm >> 12) & 0xfu) << 16;
                        instr |= imm & 0xfffu;

                        write_u32(reinterpret_cast<u8*>(p), instr);
                        break;
                    }
                    default:
                        return false;
                    }

                    break;
#endif
                case em_riscv:
                    switch (type) {
#if defined(ASTIA_ELF_RISCV)
                    case r_riscv_relax:
                    case r_riscv_align:
                        break;
                    case r_riscv_64:
                        write_u64(reinterpret_cast<u8*>(p), s + static_cast<u64>(a));
                        break;
                    case r_riscv_32: {
                        const u64 value = s + static_cast<u64>(a);
                        if (value > 0xffffffffull)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(value));
                        break;
                    }
                    case r_riscv_32_pcrel: {
                        const i64 rel = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if (rel < -2147483648LL || rel > 2147483647LL)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(rel));
                        break;
                    }
                    case r_riscv_branch: {
                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if ((delta & 1) != 0 || delta < -4096 || delta > 4094)
                            return false;

                        write_u32(
                            reinterpret_cast<u8*>(p),
                            riscv_patch_b(read_u32_bytes(reinterpret_cast<const u8*>(p)),
                                          delta));
                        break;
                    }
                    case r_riscv_jal: {
                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if ((delta & 1) != 0 || delta < -(1LL << 20) ||
                            delta >= (1LL << 20))
                            return false;

                        write_u32(
                            reinterpret_cast<u8*>(p),
                            riscv_patch_j(read_u32_bytes(reinterpret_cast<const u8*>(p)),
                                          delta));
                        break;
                    }
                    case r_riscv_call:
                    case r_riscv_call_plt: {
                        if (r_offset > target_size || 8 > target_size - r_offset)
                            return false;

                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);
                        const i64 hi20  = (delta + 0x800) >> 12;
                        const i64 lo12  = delta - (hi20 << 12);

                        u8* const location = reinterpret_cast<u8*>(p);

                        const u32 auipc = read_u32_bytes(location);
                        const u32 jalr  = read_u32_bytes(location + 4);

                        write_u32(location,
                                  (auipc & 0xfffu) |
                                      ((static_cast<u32>(hi20) & 0xfffffu) << 12));
                        write_u32(location + 4, riscv_patch_i(jalr, lo12));
                        break;
                    }
                    case r_riscv_pcrel_hi20: {
                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        write_u32(
                            reinterpret_cast<u8*>(p),
                            riscv_patch_u(read_u32_bytes(reinterpret_cast<const u8*>(p)),
                                          delta));
                        break;
                    }
                    case r_riscv_pcrel_lo12_i:
                    case r_riscv_pcrel_lo12_s: {
                        // The LO12 symbol names the matching HI20 site; recover
                        // the value that HI20 encoded.  The pair is matched on
                        // the symbol's section plus the offset inside it, so
                        // equal offsets in two sections cannot mispair.
                        const u16 lo_section = symbol_section(v, sym_index);

                        if (lo_section >= v.shnum)
                            return false;

                        // A LO12 pairs with a HI20 in the same code sequence,
                        // so its symbol must point into the section this
                        // relocation table patches.  The HI20's own symbol is
                        // often an undefined external, so it cannot be used
                        // for the section match.
                        if (lo_section != static_cast<u16>(info))
                            return false;

                        const u64 lo_section_base = reinterpret_cast<u64>(target);

                        i64  hi_delta = 0;
                        bool found_hi = false;

                        if (s >= lo_section_base) {
                            const u64 label_offset = s - lo_section_base;

                            for (usz j = 0; j < count; ++j) {
                                const u8* entry = entries + j * entry_size;

                                const u32 e_offset = read_u32_bytes(entry);
                                const u64 e_info =
                                    sizeof(elf_rela) == sizeof(elf64_rela)
                                        ? read_u64_bytes(entry + __builtin_offsetof(
                                                                     elf_rela, r_info))
                                        : read_u32_bytes(entry + __builtin_offsetof(
                                                                     elf_rela, r_info));

                                if (r_type(e_info) != r_riscv_pcrel_hi20 ||
                                    e_offset != label_offset)
                                    continue;

                                i64 e_addend = 0;

                                if (is_rela) {
                                    const u8* addend =
                                        entry + __builtin_offsetof(elf_rela, r_addend);

                                    e_addend =
                                        sizeof(elf_rela) == sizeof(elf64_rela)
                                            ? static_cast<i64>(read_u64_bytes(addend))
                                            : static_cast<i32>(read_u32_bytes(addend));
                                }

                                u64 hi_s = 0;

                                if (!sym_addr(v, e, sec_base, r_sym(e_info), hi_s))
                                    return false;

                                hi_delta = static_cast<i64>(hi_s) + e_addend -
                                           static_cast<i64>(lo_section_base + e_offset);
                                found_hi = true;

                                break;
                            }
                        }

                        if (!found_hi)
                            return false;

                        const u32 instr = read_u32_bytes(reinterpret_cast<const u8*>(p));

                        write_u32(reinterpret_cast<u8*>(p),
                                  type == r_riscv_pcrel_lo12_i
                                      ? riscv_patch_i(instr, hi_delta)
                                      : riscv_patch_s(instr, hi_delta));
                        break;
                    }
                    case r_riscv_hi20:
                        write_u32(
                            reinterpret_cast<u8*>(p),
                            riscv_patch_u(read_u32_bytes(reinterpret_cast<const u8*>(p)),
                                          static_cast<i64>(s) + a));
                        break;
                    case r_riscv_lo12_i:
                        write_u32(
                            reinterpret_cast<u8*>(p),
                            riscv_patch_i(read_u32_bytes(reinterpret_cast<const u8*>(p)),
                                          static_cast<i64>(s) + a));
                        break;
                    case r_riscv_lo12_s:
                        write_u32(
                            reinterpret_cast<u8*>(p),
                            riscv_patch_s(read_u32_bytes(reinterpret_cast<const u8*>(p)),
                                          static_cast<i64>(s) + a));
                        break;
                    case r_riscv_rvc_branch: {
                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if ((delta & 1) != 0 || delta < -256 || delta > 254)
                            return false;

                        u16* const location = reinterpret_cast<u16*>(p);

                        *location = riscv_patch_cb(*location, delta);

                        break;
                    }
                    case r_riscv_rvc_jump: {
                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if ((delta & 1) != 0 || delta < -2048 || delta > 2046)
                            return false;

                        u16* const location = reinterpret_cast<u16*>(p);

                        *location = riscv_patch_cj(*location, delta);

                        break;
                    }
#endif
                    default:
                        return false;
                    }

                    break;
                case em_mips:
                    switch (type) {
#if defined(ASTIA_ELF_MIPS)
                    case r_mips_64: {
                        if (ASTIA_ELF_MIPS_XLEN != 64)
                            return false;

                        // N64 data pointer: the widest MIPS relocation.
                        const u64 addend =
                            is_rela
                                ? static_cast<u64>(a)
                                : read_u64_bytes(reinterpret_cast<const u8*>(p), v.big);

                        write_u64(reinterpret_cast<u8*>(p), s + addend, v.big);
                        break;
                    }
                    case r_mips_32: {
                        // O32 is ILP32: a KSEG0 symbol may arrive
                        // sign-extended on a 64-bit host, but the
                        // relocation writes only the low 32 bits.
                        const u32 addend =
                            is_rela
                                ? static_cast<u32>(a)
                                : read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(s + addend),
                                  v.big);
                        break;
                    }
                    case r_mips_26: {
                        u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        const u64 addend =
                            is_rela ? static_cast<u32>(a)
                                    : (static_cast<u64>(instruction & 0x03ffffffu) << 2);

                        const u64 value = s + addend;

                        // J/JAL keep the 256 MiB region of the delay-slot
                        // address; the field carries the low 26 bits.
                        if ((static_cast<u32>(value) & 0xf0000000u) !=
                            (static_cast<u32>(p + 4) & 0xf0000000u))
                            return false;

                        instruction = (instruction & ~0x03ffffffu) |
                                      (static_cast<u32>(value >> 2) & 0x03ffffffu);

                        write_u32(reinterpret_cast<u8*>(p), instruction, v.big);
                        break;
                    }
                    case r_mips_pc16: {
                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        // REL stores the branch displacement in the field as
                        // a signed 16-bit word count.
                        const i64 addend = is_rela ? a
                                                   : (static_cast<i64>(static_cast<i16>(
                                                          instruction & 0xffffu))
                                                      << 2);

                        const i64 value =
                            static_cast<i64>(s) + addend - static_cast<i64>(p);

                        if ((value & 3) != 0 || value < -0x20000 || value > 0x1fffc)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & ~0xffffu) |
                                      (static_cast<u32>(value >> 2) & 0xffffu),
                                  v.big);
                        break;
                    }
                    case r_mips_hi16: {
                        if (pending_hi16_count == max_pending_hi16)
                            return false;

                        pending_hi16[pending_hi16_count++] = {
                            reinterpret_cast<u8*>(p), s,
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big),
                            is_rela ? static_cast<u64>(a) : 0};

                        break;
                    }
                    case r_mips_lo16: {
                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        const i32 lo = is_rela ? static_cast<i32>(a)
                                               : static_cast<i16>(instruction & 0xffffu);

                        for (usz j = 0; j < pending_hi16_count; ++j) {
                            u32 value = 0;

                            if (is_rela) {
                                // binutils resolves each RELA entry with its
                                // own r_addend: the HI16 carries its own
                                // addend and does not inherit the LO16 one.
                                value = static_cast<u32>(pending_hi16[j].symbol) +
                                        static_cast<u32>(pending_hi16[j].addend);
                            }
                            else {
                                const u32 ahl =
                                    ((pending_hi16[j].instruction & 0xffffu) << 16) +
                                    static_cast<u32>(lo);

                                value = static_cast<u32>(pending_hi16[j].symbol) + ahl;
                            }

                            const u32 patched = (pending_hi16[j].instruction & ~0xffffu) |
                                                (((value + 0x8000u) >> 16) & 0xffffu);

                            write_u32(pending_hi16[j].address, patched, v.big);
                        }

                        pending_hi16_count = 0;

                        const u32 value = static_cast<u32>(s) + static_cast<u32>(lo);

                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & ~0xffffu) | (value & 0xffffu), v.big);
                        break;
                    }
                    case r_mips_higher: {
                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        // binutils reads the REL addend as the unsigned
                        // 16-bit field, not a sign-extended value.
                        const u64 addend = is_rela
                                               ? static_cast<u64>(a)
                                               : static_cast<u64>(instruction & 0xffffu);

                        // binutils propagates the carry out of the lower
                        // fields before extracting bits 32..47.
                        const u64 value = s + addend + 0x80008000ull;

                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & ~0xffffu) |
                                      (static_cast<u32>(value >> 32) & 0xffffu),
                                  v.big);
                        break;
                    }
                    case r_mips_highest: {
                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        // binutils reads the REL addend as the unsigned
                        // 16-bit field, not a sign-extended value.
                        const u64 addend = is_rela
                                               ? static_cast<u64>(a)
                                               : static_cast<u64>(instruction & 0xffffu);

                        // Bits 48..63 with the carries from every lower field.
                        const u64 value = s + addend + 0x800080008000ull;

                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & ~0xffffu) |
                                      (static_cast<u32>(value >> 48) & 0xffffu),
                                  v.big);
                        break;
                    }
                    case r_mips_gprel16: {
                        u64 gp = e.resolve != nullptr ? e.resolve(e.ctx, "_gp") : 0;

                        if (gp == 0 && e.resolve != nullptr)
                            gp = e.resolve(e.ctx, "__global_pointer");

                        if (gp == 0)
                            return false;

                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        const i32 addend = is_rela
                                               ? static_cast<i32>(a)
                                               : static_cast<i16>(instruction & 0xffffu);

                        const i64 value =
                            static_cast<i64>(s) + addend - static_cast<i64>(gp);

                        if (value < -32768 || value > 32767)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & ~0xffffu) |
                                      (static_cast<u32>(value) & 0xffffu),
                                  v.big);
                        break;
                    }
#endif
                    default:
                        return false;
                    }

                    break;
                case em_sparc:
                    switch (type) {
#if defined(ASTIA_ELF_SPARC)
                    case r_sparc_32: {
                        const u64 value = s + static_cast<u32>(a);
                        if (value > 0xffffffffull)
                            return false;

                        write_u32(reinterpret_cast<u8*>(p), static_cast<u32>(value),
                                  v.big);
                        break;
                    }
                    case r_sparc_wdisp30: {
                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if ((delta & 3) != 0 || delta < -2147483648LL ||
                            delta > 2147483647LL)
                            return false;

                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        // WDISP30 occupies bits [29:0]; bits [31:30] are
                        // the call opcode and must survive.
                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & 0xc0000000u) |
                                      ((static_cast<u32>(delta) >> 2) & 0x3fffffffu),
                                  v.big);
                        break;
                    }
                    case r_sparc_hi22: {
                        const u64 value = s + static_cast<u64>(static_cast<u32>(a));
                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & ~0x3fffffu) |
                                      (static_cast<u32>(value >> 10) & 0x3fffffu),
                                  v.big);
                        break;
                    }
                    case r_sparc_lo10: {
                        const u64 value = s + static_cast<u64>(static_cast<u32>(a));
                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        // No carry from bit 9 into HI22: the pair encodes
                        // disjoint fields.
                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & ~0x3ffu) |
                                      (static_cast<u32>(value) & 0x3ffu),
                                  v.big);
                        break;
                    }
#endif
                    default:
                        return false;
                    }

                    break;
                case em_sparcv9:
                    switch (type) {
#if defined(ASTIA_ELF_SPARC) && ASTIA_ELF_SPARC_XLEN == 64
                    case r_sparc_64: {
                        write_u64(reinterpret_cast<u8*>(p), s + static_cast<u64>(a),
                                  v.big);
                        break;
                    }
                    case r_sparc_wdisp30: {
                        const i64 delta = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if ((delta & 3) != 0 || delta < -2147483648LL ||
                            delta > 2147483647LL)
                            return false;

                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        // WDISP30 occupies bits [29:0]; bits [31:30] are
                        // the call opcode and must survive.
                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & 0xc0000000u) |
                                      ((static_cast<u32>(delta) >> 2) & 0x3fffffffu),
                                  v.big);
                        break;
                    }
                    // The 44-bit sequence (H44/M44/L44) can only encode a
                    // 44-bit absolute value; anything wider would be silently
                    // truncated.
                    case r_sparc_h44: {
                        const u64 value = s + static_cast<u64>(a);

                        if ((value >> 44) != 0)
                            return false;

                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & ~0x3fffffu) |
                                      (static_cast<u32>(value >> 22) & 0x3fffffu),
                                  v.big);
                        break;
                    }
                    case r_sparc_m44: {
                        const u64 value = s + static_cast<u64>(a);

                        if ((value >> 44) != 0)
                            return false;

                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & ~0x3ffu) |
                                      (static_cast<u32>(value >> 12) & 0x3ffu),
                                  v.big);
                        break;
                    }
                    case r_sparc_l44: {
                        const u64 value = s + static_cast<u64>(a);

                        if ((value >> 44) != 0)
                            return false;

                        const u32 instruction =
                            read_u32_bytes(reinterpret_cast<const u8*>(p), v.big);

                        write_u32(reinterpret_cast<u8*>(p),
                                  (instruction & ~0xfffu) |
                                      (static_cast<u32>(value) & 0xfffu),
                                  v.big);
                        break;
                    }
#endif
                    default:
                        return false;
                    }

                    break;
                default:
                    return fail(__LINE__);
                }
            }

#if defined(ASTIA_ELF_MIPS)
            // A HI16 with no matching LO16 in the same relocation section
            // is malformed (the ABI pairs them within one section).
            if (pending_hi16_count != 0)
                return false;
#endif
        }

#if defined(__powerpc64__)
        // PowerPC requires an instruction-cache flush after text is copied and
        // relocated: the module executes the patched words through the same
        // mapping it wrote them to.
        {
            u8* const text = static_cast<u8*>(block);

            for (u64 line = 0; line < exec_size; line += 64) {
                asm volatile("dcbf 0, %0" : : "r"(text + line) : "memory");
                asm volatile("icbi 0, %0" : : "r"(text + line) : "memory");
            }

            asm volatile("sync" : : : "memory");
            asm volatile("isync" : : : "memory");
        }
#endif

#if defined(__mips__)
        // MIPS modules execute relocated text too: write back the data lines,
        // sync, invalidate the instruction lines, then ehb.
        {
            u8* const text = static_cast<u8*>(block);

            for (u64 line = 0; line < exec_size; line += astia::cache_line_bytes) {
                asm volatile("cache 0x15, 0(%0)" : : "r"(text + line) : "memory");
            }

            asm volatile("sync" : : : "memory");

            for (u64 line = 0; line < exec_size; line += astia::cache_line_bytes) {
                asm volatile("cache 0x10, 0(%0)" : : "r"(text + line) : "memory");
            }

            asm volatile("ehb" : : : "memory");
        }
#endif

        constexpr const char* module_entry_symbol = "_Z11module_mainv";

        u32 entry_index = ~u32{0};

        for (usz i = 0; i < v.symcount; ++i) {
            const char* name = nullptr;

            if (!symbol_name(v, i, name))
                return false;

            if (!str_eq(name, module_entry_symbol))
                continue;

            const u16 shndx = sym_shndx(v, i);
            const u64 size  = shndx < v.shnum ? sh_size(v, shndx) : 0;
            const u64 value = sym_value(v, i);

            if (entry_index != ~u32{0} || shndx == shn_undef || shndx >= v.shnum ||
                st_type(sym_info(v, i)) != stt_func ||
                st_bind(sym_info(v, i)) != stb_global ||
                st_visibility(sym_other(v, i)) != 0 ||
                (sh_flags(v, shndx) & (shf_alloc | shf_execinstr)) !=
                    (shf_alloc | shf_execinstr) ||
                value >= size || sym_size(v, i) > size - value)
                return false;

            entry_index = static_cast<u32>(i);
        }

        if (entry_index == ~u32{0})
            return fail(__LINE__);

        bool coroutine_entry = false;

        for (usz i = 0; i < v.symcount; ++i) {
            const u16 shndx = sym_shndx(v, i);

            if (shndx == shn_undef || shndx >= v.shnum)
                continue;

            const char* name = nullptr;

            if (!symbol_name(v, i, name))
                return false;

            if (!is_coroutine_frame_symbol(name))
                continue;

            if ((sh_flags(v, shndx) & shf_execinstr) == 0)
                continue;

            coroutine_entry = true;

            break;
        }

        if (!coroutine_entry)
            return fail(__LINE__);

        auto executable_address = [&](u64 address) {
            for (u16 i = 0; i < v.shnum; ++i) {
                if ((sh_flags(v, i) & (shf_alloc | shf_execinstr)) !=
                        (shf_alloc | shf_execinstr) ||
                    sec_base[i] == nullptr)
                    continue;

                const u64 base = reinterpret_cast<u64>(sec_base[i]);

                if (address >= base && address - base < sh_size(v, i))
                    return true;
            }

            return fail(__LINE__);
        };

        array_section init_sections[max_init_array_entries] = {};
        array_section fini_sections[max_init_array_entries] = {};

        usz init_section_count = 0;
        usz fini_section_count = 0;
        usz init_entry_count   = 0;
        usz fini_entry_count   = 0;

        const usz ptr_size = pointer_size(v);

        for (u16 i = 0; i < v.shnum; ++i) {
            const u32 section_type = sh_type(v, i);

            const char* name = nullptr;

            usz name_size = 0;

            if (!section_name(v, i, name, name_size))
                return fail(__LINE__);

            if (str_eq(name, ".preinit_array") || str_eq(name, ".init") ||
                str_eq(name, ".fini") || str_eq(name, ".ctors") || str_eq(name, ".dtors"))
                return fail(__LINE__);

            if (section_type != sht_init_array && section_type != sht_fini_array)
                continue;

            const u64 section_size = sh_size(v, i);

            if ((sh_flags(v, i) & (shf_alloc | shf_write)) != (shf_alloc | shf_write) ||
                (sh_entsize(v, i) != 0 && sh_entsize(v, i) != ptr_size) ||
                section_size % ptr_size != 0)
                return false;

            const usz count    = static_cast<usz>(section_size / ptr_size);
            u16       priority = 0;

            const char* base =
                section_type == sht_init_array ? ".init_array" : ".fini_array";

            if (!array_priority(name, name_size, base, priority))
                return fail(__LINE__);

            if (count == 0)
                continue;

            array_section* sections =
                section_type == sht_init_array ? init_sections : fini_sections;
            usz* section_count = section_type == sht_init_array ? &init_section_count
                                                                : &fini_section_count;
            usz* entry_count =
                section_type == sht_init_array ? &init_entry_count : &fini_entry_count;

            if (*section_count == max_init_array_entries ||
                count > max_init_array_entries - *entry_count) {
                if (diagnostic != nullptr) {
                    diagnostic->problem  = relocatable_problem::init_array_limit;
                    diagnostic->observed = *entry_count + count;
                    diagnostic->limit    = max_init_array_entries;
                }

                return fail(__LINE__);
            }

            sections[*section_count] = {static_cast<const u8*>(sec_base[i]), count, i,
                                        priority};

            ++*section_count;

            *entry_count += count;
        }

        sort_array_sections(init_sections, init_section_count);
        sort_array_sections(fini_sections, fini_section_count);

        const auto append_array = [&](const array_section* sections, usz section_count,
                                      init_fn* destination, usz& destination_count) {
            for (usz i = 0; i < section_count; ++i) {
                const array_section& section = sections[i];

                for (usz j = 0; j < section.count; ++j) {
                    u64 address = 0;

                    if (!read_pointer(v, section.data + j * ptr_size, address))
                        return false;

                    if (address != 0 && !executable_address(address))
                        return fail(__LINE__);

                    destination[destination_count++] = reinterpret_cast<init_fn>(address);
                }
            }

            return true;
        };

        if (!append_array(init_sections, init_section_count, out.init_array,
                          out.init_count) ||
            !append_array(fini_sections, fini_section_count, out.fini_array,
                          out.fini_count))
            return fail(__LINE__);

        u64 addr = 0;

        if (!sym_addr(v, e, sec_base, entry_index, addr) || !executable_address(addr))
            return fail(__LINE__);

        out.entry       = reinterpret_cast<void*>(addr);
        out.base        = block;
        out.size        = static_cast<usz>(offset);
        out.exec_offset = 0;
        out.exec_size   = exec_size;
        out.loaded      = kind::relocatable;
        out.load_bias   = 0;
        out.nsegs       = 0;

        mapped.keep();

        return true;
    }
} // namespace astia::elf::loader
