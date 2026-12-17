#include "internal.hpp"

namespace astia::elf::loader {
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

        // ====================================================================
        //  Section relocation application
        // ====================================================================

        // ELF64 module ABI: SHT_RELA with an explicit addend.
        bool apply_relocations_64(const basic_view<elfclass64>& v, const env& e,
                                  const void* const* sec_base,
                                  void* const* sec_base_storage, usz len) {
            for (u16 i = 0; i < v.shnum; ++i) {
                const auto& sh = v.sh[i];

                if (sh.sh_type != sht_rela)
                    continue;

                if (sh.sh_info >= v.shnum)
                    return false;

                if (sh.sh_link != v.sym_index || sh.sh_entsize != sizeof(elf64_rela) ||
                    sh.sh_size % sizeof(elf64_rela) != 0 ||
                    !in_bounds(sh.sh_offset, sh.sh_size, len))
                    return false;

                // A relocation against a section we did not load (.comment,
                // .debug_*, ...) patches data that is not in memory; skip it.
                if (sec_base[sh.sh_info] == nullptr)
                    continue;

                u8* target = static_cast<u8*>(sec_base_storage[sh.sh_info]);

                u64 target_size = v.sh[sh.sh_info].sh_size;
                usz count       = sh.sh_size / sizeof(elf64_rela);

                const elf64_rela* rela =
                    reinterpret_cast<const elf64_rela*>(v.base + sh.sh_offset);

                for (usz k = 0; k < count; ++k) {
                    const elf64_rela& r = rela[k];

                    u32 type = r_type(r.r_info);

                    if (type == r_x86_64_none || type == r_aarch64_none)
                        continue;

                    // The widest store below is 8 bytes; make sure the slot
                    // lies inside the section it patches.
                    u64 wsize = 4;

                    if (type == r_x86_64_64 || type == r_aarch64_abs64 ||
                        type == r_aarch64_prel64)
                        wsize = 8;

                    if (r.r_offset > target_size || wsize > target_size - r.r_offset)
                        return false;

                    u64 s = 0;

                    if (!sym_addr(v, e, sec_base, r_sym(r.r_info), s))
                        return false;

                    u64 p = reinterpret_cast<u64>(target) + r.r_offset;
                    i64 a = r.r_addend;

                    if (!fits_pointer(p))
                        return false;

                    u8* const slot = reinterpret_cast<u8*>(static_cast<usz>(p));

                    switch (type) {
                    case r_x86_64_64: {
                        write_u64(slot, s + static_cast<u64>(a));
                        break;
                    }
                    case r_x86_64_pc32:
                    case r_x86_64_plt32: {
                        i64 rel = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if (rel < -2147483648LL || rel > 2147483647LL) {
                            return false; // does not fit signed 32-bit
                        }

                        write_u32(slot, static_cast<u32>(rel));
                        break;
                    }
                    case r_x86_64_32: {
                        u64 val = s + static_cast<u64>(a);
                        if (val > 0xffffffffull)
                            return false;

                        write_u32(slot, static_cast<u32>(val));
                        break;
                    }
                    case r_x86_64_32s: {
                        i64 val = static_cast<i64>(s) + a;

                        if (val < -2147483648LL || val > 2147483647LL)
                            return false;

                        write_u32(slot, static_cast<u32>(val));
                        break;
                    }
                    case r_aarch64_abs64:
                        write_u64(slot, s + static_cast<u64>(a));
                        break;
                    case r_aarch64_abs32: {
                        const u64 val = s + static_cast<u64>(a);
                        if (val > 0xffffffffull)
                            return false;

                        write_u32(slot, static_cast<u32>(val));
                        break;
                    }
                    case r_aarch64_prel64:
                        write_u64(slot, s + static_cast<u64>(a) - p);
                        break;
                    case r_aarch64_prel32: {
                        const i64 rel = static_cast<i64>(s) + a - static_cast<i64>(p);

                        if (rel < -2147483648LL || rel > 2147483647LL)
                            return false;

                        write_u32(slot, static_cast<u32>(rel));
                        break;
                    }
                    case r_aarch64_adr_prel_pg_hi21: {
                        const u64 sa = s + static_cast<u64>(a);

                        const i64 page_delta =
                            static_cast<i64>(sa >> 12) - static_cast<i64>(p >> 12);

                        if (page_delta < -(1LL << 20) || page_delta >= (1LL << 20))
                            return false;

                        const u32 imm = static_cast<u32>(page_delta) & 0x1fffffu;

                        u32 instr = read_u32_bytes(slot);

                        instr &= ~((0x3u << 29) | (0x7ffffu << 5));
                        instr |= ((imm & 0x3u) << 29) | (((imm >> 2) & 0x7ffffu) << 5);

                        write_u32(slot, instr);
                        break;
                    }
                    case r_aarch64_add_abs_lo12_nc:
                    case r_aarch64_ldst8_abs_lo12_nc: {
                        const u32 imm =
                            static_cast<u32>(s + static_cast<u64>(a)) & 0xfffu;

                        u32 instr = read_u32_bytes(slot);

                        instr &= ~(0xfffu << 10);
                        instr |= imm << 10;

                        write_u32(slot, instr);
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

                        u32 instr = read_u32_bytes(slot);

                        instr &= ~(0xfffu << 10);
                        instr |= imm << 10;

                        write_u32(slot, instr);
                        break;
                    }
                    case r_aarch64_call26:
                    case r_aarch64_jump26: {
                        const i64 delta = static_cast<i64>(s + static_cast<u64>(a)) -
                                          static_cast<i64>(p);

                        if ((delta & 3) != 0)
                            return false;

                        const i64 words = delta >> 2;

                        if (words < -(1LL << 25) || words >= (1LL << 25))
                            return false;

                        u32 instr = read_u32_bytes(slot);

                        instr &= ~0x03ffffffu;
                        instr |= static_cast<u32>(words) & 0x03ffffffu;

                        write_u32(slot, instr);
                        break;
                    }
                    default:
                        return false;
                    }
                }
            }

            return true;
        }

        // ELF32 MIPS O32: SHT_REL (implicit addend in the patched field), with
        // SHT_RELA accepted for other 32-bit machines.  HI16/LO16 pairs are
        // accumulated until their LO16 arrives, mirroring the MIPS ABI's AHL.
        bool apply_relocations_32(const basic_view<elfclass32>& v, const env& e,
                                  const void* const* sec_base,
                                  void* const* sec_base_storage, usz len) {
            constexpr usz max_pending_hi16 = 64;

            struct hi16_pending {
                u8* address;
                u64 symbol;
                u32 instruction;
            };

            for (u16 i = 0; i < v.shnum; ++i) {
                const auto& sh = v.sh[i];

                if (sh.sh_type != sht_rel && sh.sh_type != sht_rela)
                    continue;

                if (sh.sh_info >= v.shnum)
                    return false;

                const bool is_rela    = sh.sh_type == sht_rela;
                const usz  entry_size = is_rela ? sizeof(elf32_rela) : sizeof(elf32_rel);

                if (sh.sh_link != v.sym_index || sh.sh_entsize != entry_size ||
                    sh.sh_size % entry_size != 0 ||
                    !in_bounds(sh.sh_offset, sh.sh_size, len))
                    return false;

                // A relocation against a section we did not load patches data
                // that is not in memory; skip it.
                if (sec_base[sh.sh_info] == nullptr)
                    continue;

                u8* target = static_cast<u8*>(sec_base_storage[sh.sh_info]);

                const u64 target_size = v.sh[sh.sh_info].sh_size;
                const usz count       = sh.sh_size / entry_size;

                const u8* entries = v.base + sh.sh_offset;

                hi16_pending pending[max_pending_hi16];

                usz pending_count = 0;

                for (usz k = 0; k < count; ++k) {
                    const u8* entry = entries + k * entry_size;

                    const u32 r_offset = read_u32_bytes(entry);
                    const u32 r_info   = read_u32_bytes(entry + 4);
                    const i32 r_addend =
                        is_rela ? static_cast<i32>(read_u32_bytes(entry + 8)) : 0;

                    const u32 type = r_type(r_info);

                    if (type == r_mips_none || type == r_sparc_none)
                        continue;

                    // Every MIPS O32 relocation below patches one 32-bit word.
                    if (r_offset > target_size || 4 > target_size - r_offset)
                        return false;

                    u64 s = 0;

                    if (!sym_addr(v, e, sec_base, r_sym(r_info), s))
                        return false;

                    const u64 address = reinterpret_cast<u64>(target) + r_offset;

                    // ILP32: never narrow a 64-bit intermediate into a pointer
                    // without proving it fits first.
                    if (!fits_pointer(address))
                        return false;

                    u8* const location = reinterpret_cast<u8*>(static_cast<usz>(address));

                    switch (type) {
#if defined(__sparc__)
                    case r_sparc_32: {
                        const u64 value = s + static_cast<u32>(r_addend);
                        if (value > 0xffffffffull)
                            return false;

                        write_u32(location, static_cast<u32>(value));
                        break;
                    }
                    case r_sparc_wdisp30: {
                        const i64 value =
                            static_cast<i64>(s) + r_addend - static_cast<i64>(address);

                        if ((value & 3) != 0 || value < -(1ll << 32) ||
                            value > ((1ll << 32) - 4))
                            return false;

                        const u32 instruction = read_u32_bytes(location);
                        const u32 disp = static_cast<u32>(value >> 2) & 0x3fffffffu;

                        // WDISP30 occupies bits [29:0]; the top two opcode
                        // bits are retained from the instruction template.
                        write_u32(location, (instruction & 0xc0000000u) | disp);
                        break;
                    }
                    case r_sparc_hi22: {
                        const u64 value       = s + static_cast<u32>(r_addend);
                        const u32 instruction = read_u32_bytes(location);

                        write_u32(location,
                                  (instruction & ~0x3fffffu) |
                                      ((static_cast<u32>(value >> 10)) & 0x3fffffu));
                        break;
                    }
                    case r_sparc_lo10: {
                        const u64 value       = s + static_cast<u32>(r_addend);
                        const u32 instruction = read_u32_bytes(location);

                        write_u32(location, (instruction & ~0x3ffu) |
                                                (static_cast<u32>(value) & 0x3ffu));
                        break;
                    }
#endif
                    case r_mips_32: {
                        const u32 addend = is_rela ? static_cast<u32>(r_addend)
                                                   : read_u32_bytes(location);
                        const u64 value  = s + addend;

                        if (value > 0xffffffffull)
                            return false;

                        write_u32(location, static_cast<u32>(value));
                        break;
                    }
                    case r_mips_26: {
                        u32 instruction = read_u32_bytes(location);

                        const u64 addend =
                            is_rela ? static_cast<u32>(r_addend)
                                    : (static_cast<u64>(instruction & 0x03ffffffu) << 2);

                        const u64 value = s + addend;

                        instruction = (instruction & ~0x03ffffffu) |
                                      (static_cast<u32>(value >> 2) & 0x03ffffffu);

                        write_u32(location, instruction);
                        break;
                    }
                    case r_mips_hi16: {
                        if (is_rela) {
                            const u32 value =
                                static_cast<u32>(s + static_cast<u32>(r_addend));
                            const u32 instruction = read_u32_bytes(location);

                            write_u32(location,
                                      (instruction & ~0xffffu) |
                                          (((value + 0x8000u) >> 16) & 0xffffu));
                            break;
                        }

                        if (pending_count == max_pending_hi16)
                            return false;

                        pending[pending_count++] = {location, s,
                                                    read_u32_bytes(location)};

                        break;
                    }
                    case r_mips_lo16: {
                        const u32 instruction = read_u32_bytes(location);
                        const i32 lo          = static_cast<i16>(instruction & 0xffffu);

                        if (!is_rela) {
                            for (usz p = 0; p < pending_count; ++p) {
                                const u32 hi_field = pending[p].instruction & 0xffffu;
                                const u32 ahl = (hi_field << 16) | static_cast<u32>(lo);
                                const u32 value =
                                    ahl + static_cast<u32>(pending[p].symbol);

                                const u32 patched = (pending[p].instruction & ~0xffffu) |
                                                    (((value + 0x8000u) >> 16) & 0xffffu);

                                write_u32(pending[p].address, patched);
                            }

                            pending_count = 0;
                        }

                        const u32 value = static_cast<u32>(s) + static_cast<u32>(lo);

                        write_u32(location, (instruction & ~0xffffu) | (value & 0xffffu));
                        break;
                    }
#if !defined(__sparc__)
                    case r_mips_gprel16: {
                        u64 gp = e.resolve != nullptr ? e.resolve(e.ctx, "_gp") : 0;

                        if (gp == 0 && e.resolve != nullptr)
                            gp = e.resolve(e.ctx, "__global_pointer");

                        if (gp == 0)
                            return false;

                        const u32 instruction = read_u32_bytes(location);
                        const i32 addend =
                            is_rela ? r_addend : static_cast<i16>(instruction & 0xffffu);

                        const i64 value =
                            static_cast<i64>(s) + addend - static_cast<i64>(gp);

                        if (value < -32768 || value > 32767)
                            return false;

                        write_u32(location, (instruction & ~0xffffu) |
                                                (static_cast<u32>(value) & 0xffffu));
                        break;
                    }
#endif
                    default:
                        return false;
                    }
                }

                // A HI16 with no matching LO16 in this relocation section is
                // malformed (the ABI pairs them within one section).
                if (pending_count != 0)
                    return false;
            }

            return true;
        }

        template <u8 Class>
        bool apply_section_relocations(const basic_view<Class>& v, const env& e,
                                       const void* const* sec_base,
                                       void* const* sec_base_storage, usz len) {
            if constexpr (Class == elfclass64)
                return apply_relocations_64(v, e, sec_base, sec_base_storage, len);
            else
                return apply_relocations_32(v, e, sec_base, sec_base_storage, len);
        }

        // ====================================================================
        //  Relocatable (ET_REL) loader
        // ====================================================================

        template <u8 Class>
        bool load_relocatable_impl(span<const u8> bytes, const env& e, image& out,
                                   relocatable_diagnostic* diagnostic) {
            using traits = elf_traits<Class>;

            const usz len = bytes.size();

            if (diagnostic != nullptr)
                *diagnostic = {};

            if (e.map == nullptr || e.unmap == nullptr)
                return false;

            // Defence in depth: every ET_REL entry point re-checks the
            // relocation contract, so a direct caller cannot map an image the
            // registry would have refused.
            if (audit_relocatable(bytes, diagnostic) != relocatable_problem::none)
                return false;

            out = {};

            basic_view<Class> v;

            if (!parse_relocatable<Class>(bytes, v, diagnostic))
                return false;

            // --- Pass 1: compute a contiguous layout for the SHF_ALLOC sections.
            // Keeping every section in one block guarantees internal PC32
            // relocations stay within 32-bit range, and gives us a single
            // allocation to hand back for later unload.
            //
            // The block is split into two page-aligned permission groups:
            // executable sections first, everything else after.  Modules execute
            // straight out of the direct map, so the registry flips the text group
            // to read-only executable once relocations are done.
            constexpr u64 permission_page = 4096;

            // Per-section base table, sized by the image instead of a fixed cap:
            // a large module must not overflow the kernel stack.  It comes from
            // the same map/unmap contract as the image block itself.
            const usz sec_base_bytes = static_cast<usz>(v.shnum) * sizeof(void*);

            void* sec_base_raw = e.map(e.ctx, 0, sec_base_bytes, alignof(void*), false);

            if (sec_base_raw == nullptr)
                return false;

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

            u64  offset    = 0;
            u64  max_align = 1;
            bool any_alloc = false;
            u64  exec_size = 0;

            for (u32 group = 0; group < 2; ++group) {
                const bool executable = group == 0;

                if (executable && !checked_align_up(offset, permission_page, offset))
                    return false;

                for (u16 i = 0; i < v.shnum; ++i) {
                    const auto& sh = v.sh[i];

                    if ((sh.sh_flags & shf_alloc) == 0)
                        continue;

                    if (((sh.sh_flags & shf_execinstr) != 0) != executable)
                        continue;

                    const u64 align = sh.sh_addralign == 0 ? 1 : sh.sh_addralign;

                    if (!is_power_of_two(align))
                        return false;

                    if (align > max_align)
                        max_align = align;

                    u64 aligned = 0;

                    if (!checked_align_up(offset, align, aligned) ||
                        !checked_add(aligned, sh.sh_size, offset))
                        return false;

                    any_alloc = true;
                }

                if (executable) {
                    if (!checked_align_up(offset, permission_page, offset))
                        return false;

                    exec_size = offset;
                }
            }

            if (!any_alloc || offset == 0)
                return false;

            if (!checked_align_up(offset, permission_page, offset))
                return false;

            if (offset > static_cast<u64>(~usz{0}))
                return false;

            void* block = e.map(e.ctx, 0, static_cast<usz>(offset),
                                static_cast<usz>(max_align), false);
            if (block == nullptr)
                return false;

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
                    const auto& sh = v.sh[i];

                    if ((sh.sh_flags & shf_alloc) == 0) {
                        if (group == 0)
                            sec_base_storage[i] = nullptr;

                        continue;
                    }

                    if (((sh.sh_flags & shf_execinstr) != 0) != executable)
                        continue;

                    const u64 align   = sh.sh_addralign == 0 ? 1 : sh.sh_addralign;
                    u64       aligned = 0;

                    if (!checked_align_up(offset, align, aligned))
                        return false;

                    offset = aligned;

                    u8* dst = static_cast<u8*>(block) + offset;

                    sec_base_storage[i] = dst;

                    // SHT_NOBITS (.bss) occupies memory but has no file bytes;
                    // the block was zeroed above, so nothing to copy.
                    if (sh.sh_type != sht_nobits) {
                        if (!in_bounds(sh.sh_offset, sh.sh_size, len))
                            return false;

                        const u8* src = v.base + sh.sh_offset;

                        for (u64 k = 0; k < sh.sh_size; ++k) {
                            dst[k] = src[k];
                        }
                    }

                    if (!checked_add(offset, sh.sh_size, offset))
                        return false;
                }

                if (executable)
                    offset = exec_size;
            }

            const void* const* sec_base = sec_base_storage;

            // --- Apply relocations.
            if (!apply_section_relocations(v, e, sec_base, sec_base_storage, len))
                return false;

            constexpr const char* module_entry_symbol = "_Z11module_mainv";

            u32 entry_index = ~u32{0};

            for (usz i = 0; i < v.symcount; ++i) {
                const auto& sym = v.sym[i];

                const char* name = nullptr;

                if (!symbol_name(v, sym, name))
                    return false;

                if (!str_eq(name, module_entry_symbol))
                    continue;

                if (entry_index != ~u32{0} || sym.st_shndx == shn_undef ||
                    sym.st_shndx >= v.shnum || st_type(sym.st_info) != stt_func ||
                    st_bind(sym.st_info) != stb_global ||
                    st_visibility(sym.st_other) != 0 ||
                    (v.sh[sym.st_shndx].sh_flags & (shf_alloc | shf_execinstr)) !=
                        (shf_alloc | shf_execinstr) ||
                    sym.st_value >= v.sh[sym.st_shndx].sh_size ||
                    sym.st_size > v.sh[sym.st_shndx].sh_size - sym.st_value)
                    return false;

                entry_index = static_cast<u32>(i);
            }

            if (entry_index == ~u32{0})
                return false;

            bool coroutine_entry = false;

            for (usz i = 0; i < v.symcount; ++i) {
                const auto& sym = v.sym[i];

                if (sym.st_shndx == shn_undef || sym.st_shndx >= v.shnum)
                    continue;

                const char* name = nullptr;

                if (!symbol_name(v, sym, name))
                    return false;

                if (!is_coroutine_frame_symbol(name))
                    continue;

                if ((v.sh[sym.st_shndx].sh_flags & shf_execinstr) == 0)
                    continue;

                coroutine_entry = true;

                break;
            }

            if (!coroutine_entry)
                return false;

            auto executable_address = [&](u64 address) {
                for (u16 i = 0; i < v.shnum; ++i) {
                    const auto& section = v.sh[i];

                    if ((section.sh_flags & (shf_alloc | shf_execinstr)) !=
                            (shf_alloc | shf_execinstr) ||
                        sec_base[i] == nullptr)
                        continue;

                    const u64 base = reinterpret_cast<u64>(sec_base[i]);

                    if (address >= base && address - base < section.sh_size)
                        return true;
                }

                return false;
            };

            array_section init_sections[max_init_array_entries] = {};
            array_section fini_sections[max_init_array_entries] = {};

            usz init_section_count = 0;
            usz fini_section_count = 0;
            usz init_entry_count   = 0;
            usz fini_entry_count   = 0;

            for (u16 i = 0; i < v.shnum; ++i) {
                const auto& section = v.sh[i];

                const char* name = nullptr;

                usz name_size = 0;

                if (!section_name(v, i, name, name_size))
                    return false;

                if (str_eq(name, ".preinit_array") || str_eq(name, ".init") ||
                    str_eq(name, ".fini") || str_eq(name, ".ctors") ||
                    str_eq(name, ".dtors"))
                    return false;

                if (section.sh_type != sht_init_array &&
                    section.sh_type != sht_fini_array)
                    continue;

                if ((section.sh_flags & (shf_alloc | shf_write)) !=
                        (shf_alloc | shf_write) ||
                    (section.sh_entsize != 0 &&
                     section.sh_entsize != traits::addr_size) ||
                    section.sh_size % traits::addr_size != 0)
                    return false;

                const usz count    = section.sh_size / traits::addr_size;
                u16       priority = 0;

                const char* base =
                    section.sh_type == sht_init_array ? ".init_array" : ".fini_array";

                if (!array_priority(name, name_size, base, priority))
                    return false;

                if (count == 0)
                    continue;

                array_section* sections =
                    section.sh_type == sht_init_array ? init_sections : fini_sections;
                usz* section_count = section.sh_type == sht_init_array
                                         ? &init_section_count
                                         : &fini_section_count;
                usz* entry_count   = section.sh_type == sht_init_array ? &init_entry_count
                                                                       : &fini_entry_count;

                if (*section_count == max_init_array_entries ||
                    count > max_init_array_entries - *entry_count) {
                    if (diagnostic != nullptr) {
                        diagnostic->problem  = relocatable_problem::init_array_limit;
                        diagnostic->observed = *entry_count + count;
                        diagnostic->limit    = max_init_array_entries;
                    }

                    return false;
                }

                sections[*section_count] = {static_cast<const u8*>(sec_base[i]), count, i,
                                            priority};

                ++*section_count;

                *entry_count += count;
            }

            sort_array_sections(init_sections, init_section_count);
            sort_array_sections(fini_sections, fini_section_count);

            const auto append_array = [&](const array_section* sections,
                                          usz section_count, init_fn* destination,
                                          usz& destination_count) {
                for (usz i = 0; i < section_count; ++i) {
                    const array_section& section = sections[i];

                    for (usz j = 0; j < section.count; ++j) {
                        const u8* entry = section.data + j * traits::addr_size;

                        u64 address = 0;

                        if constexpr (Class == elfclass64)
                            address = read_u64_bytes(entry);
                        else
                            address = read_u32_bytes(entry);

                        if ((address != 0 && !executable_address(address)) ||
                            !fits_pointer(address))
                            return false;

                        destination[destination_count++] =
                            reinterpret_cast<init_fn>(static_cast<usz>(address));
                    }
                }

                return true;
            };

            if (!append_array(init_sections, init_section_count, out.init_array,
                              out.init_count) ||
                !append_array(fini_sections, fini_section_count, out.fini_array,
                              out.fini_count))
                return false;

            u64 addr = 0;

            if (!sym_addr(v, e, sec_base, entry_index, addr) ||
                !executable_address(addr) || !fits_pointer(addr))
                return false;

            out.entry       = reinterpret_cast<void*>(static_cast<usz>(addr));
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
    } // namespace

    bool load_relocatable(span<const u8> bytes, const env& e, image& out,
                          relocatable_diagnostic* diagnostic) {
        u8 class_tag = 0;

        if (!ident_class(bytes, class_tag)) {
            if (diagnostic != nullptr)
                *diagnostic = {};

            return false;
        }

        if (class_tag == elfclass32)
            return load_relocatable_impl<elfclass32>(bytes, e, out, diagnostic);

        return load_relocatable_impl<elfclass64>(bytes, e, out, diagnostic);
    }
} // namespace astia::elf::loader
