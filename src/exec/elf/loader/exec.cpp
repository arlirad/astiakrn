#include "internal.hpp"

#include <astia/log.hpp>

#include <new>

namespace astia::elf::loader {
    using namespace detail;

    // Bring-up probe: name the check that rejects an image.
    inline void log_einval(int line) {
        astia::log::context<"dl">::error("elf einval line=%d", line);
    }

#define RETURN_EINVAL()                                                        \
    do {                                                                       \
        log_einval(__LINE__);                                                  \
        co_return error_t::einval;                                             \
    } while (0)

#define RETURN_FAIL_EINVAL()                                                   \
    do {                                                                       \
        log_einval(__LINE__);                                                  \
        co_return fail(error_t::einval);                                       \
    } while (0)

    // ========================================================================
    //  Linked executable (ET_EXEC / ET_DYN) loader
    // ========================================================================

    namespace {
        struct async_mapping {
            const async_env& env;
            void*            address;
            usz              size;

            void reset() {
                if (address != nullptr) {
                    env.unmap(env.ctx, address, size);

                    address = nullptr;
                }
            }

            void dismiss() {
                address = nullptr;
            }

            ~async_mapping() {
                reset();
            }
        };

        constexpr usz stream_read_chunk_size = 4096;
        constexpr usz stream_rela_chunk_size = sizeof(elf_rela) * 170;

        struct loader_scratch {
            program_header ph[max_program_headers]{};
            u8             buffer[stream_read_chunk_size]{};
            u8             zero[stream_read_chunk_size]{};
            u8             rela_buffer[stream_rela_chunk_size]{};
        };

        struct loader_scratch_owner {
            loader_scratch* value = nullptr;

            ~loader_scratch_owner() {
                delete value;
            }
        };

        bool validate_load_phdr(const program_header& ph, usz file_size,
                                u64& map_alignment) {
            if (ph.p_memsz < ph.p_filesz || ph.p_vaddr > ~u64{0} - ph.p_memsz ||
                !in_bounds(ph.p_offset, ph.p_filesz, file_size))
                return false;

            if (ph.p_align > 1) {
                if (!is_power_of_two(ph.p_align) ||
                    (ph.p_vaddr & (ph.p_align - 1)) != (ph.p_offset & (ph.p_align - 1)))
                    return false;

                if (ph.p_align > static_cast<u64>(~usz{0}))
                    return false;

                if (ph.p_align > map_alignment)
                    map_alignment = ph.p_align;
            }

            return true;
        }

        bool load_bias_alignment_ok(const program_header* ph, u16 phnum, u64 mapped_addr,
                                    u64 span_start) {
            for (u16 i = 0; i < phnum; ++i) {
                if (ph[i].p_type == pt_load && ph[i].p_align > 1 &&
                    (mapped_addr & (ph[i].p_align - 1)) !=
                        (span_start & (ph[i].p_align - 1)))
                    return false;
            }

            return true;
        }

        bool vaddr_range_to_off(const program_header* ph, u16 phnum, u64 vaddr, u64 size,
                                usz len, u64& off) {
            for (u16 i = 0; i < phnum; ++i) {
                if (ph[i].p_type != pt_load ||
                    !in_bounds(ph[i].p_offset, ph[i].p_filesz, len) ||
                    vaddr < ph[i].p_vaddr || vaddr - ph[i].p_vaddr > ph[i].p_filesz ||
                    size > ph[i].p_filesz - (vaddr - ph[i].p_vaddr))
                    continue;

                off = ph[i].p_offset + (vaddr - ph[i].p_vaddr);

                return true;
            }

            return false;
        }

        bool vaddr_range_in_load(const program_header* ph, u16 phnum, u64 vaddr,
                                 u64 size) {
            for (u16 i = 0; i < phnum; ++i) {
                if (ph[i].p_type != pt_load || vaddr < ph[i].p_vaddr ||
                    vaddr - ph[i].p_vaddr > ph[i].p_memsz ||
                    size > ph[i].p_memsz - (vaddr - ph[i].p_vaddr))
                    continue;

                return true;
            }

            return false;
        }

        /// Inverse of vaddr_range_to_off: the in-memory virtual address a
        /// file range is loaded at (AT_PHDR for the startup vector).
        bool offset_range_to_vaddr(const program_header* ph, u16 phnum, u64 off, u64 size,
                                   u64& vaddr) {
            for (u16 i = 0; i < phnum; ++i) {
                if (ph[i].p_type != pt_load || off < ph[i].p_offset ||
                    off - ph[i].p_offset > ph[i].p_filesz ||
                    size > ph[i].p_filesz - (off - ph[i].p_offset))
                    continue;

                vaddr = ph[i].p_vaddr + (off - ph[i].p_offset);

                return true;
            }

            return false;
        }

        /// Record the phdr table address and the interpreter request the
        /// image exposes.  A malformed or duplicated PT_INTERP is a load
        /// error, not something the consumer should have to notice.
        bool fill_image_tables(const program_header* ph, u16 phnum, u64 phoff,
                               u64 phbytes, usz phent, u64 filesize, u64 bias,
                               image& out) {
            bool interp_seen = false;

            for (u16 i = 0; i < phnum; ++i) {
                if (ph[i].p_type != pt_interp)
                    continue;

                if (interp_seen || ph[i].p_filesz == 0 ||
                    !in_bounds(ph[i].p_offset, ph[i].p_filesz, filesize))
                    return false;

                interp_seen       = true;
                out.interp_offset = ph[i].p_offset;
                out.interp_size   = ph[i].p_filesz;
            }

            out.phnum = phnum;
            out.phent = static_cast<u16>(phent);

            u64 phdr_vaddr = 0;

            if (offset_range_to_vaddr(ph, phnum, phoff, phbytes, phdr_vaddr) &&
                phdr_vaddr <= ~u64{0} - bias)
                out.phdr_vaddr = phdr_vaddr + bias;

            return true;
        }

        // Translate a virtual address to a file offset using the PT_LOAD
        // segments (the only segments whose bytes live in the file).
        bool vaddr_to_off(const program_header* ph, u16 phnum, u64 vaddr, usz len,
                          u64& off) {
            for (u16 i = 0; i < phnum; ++i) {
                if (ph[i].p_type != pt_load)
                    continue;

                if (vaddr < ph[i].p_vaddr)
                    continue;

                const u64 delta = vaddr - ph[i].p_vaddr;

                if (delta >= ph[i].p_filesz ||
                    !in_bounds(ph[i].p_offset, ph[i].p_filesz, len) ||
                    delta > len - ph[i].p_offset)
                    continue;

                off = ph[i].p_offset + delta;

                return true;
            }

            return false;
        }

        // Apply the native R_*_RELATIVE dynamic relocations named by
        // .dynamic.  A PIE's link-time absolute pointers are stored
        // link-time-relative; each needs `*loc = bias + addend` to be usable
        // at its run address.  Any other dynamic relocation type means real
        // dynamic linking, which this loader deliberately does not do, so we
        // reject it.
        bool apply_relative_relocs(span<const u8> bytes, const view& v,
                                   const program_header* ph, u16 phnum, u64 mapped_addr,
                                   u64 span_start, u64 span_end) {
            // With an interpreter, symbol relocations are its job: leave
            // them in place instead of failing the load.
            bool has_interp = false;

            for (u16 i = 0; i < phnum; ++i) {
                if (ph[i].p_type == pt_interp)
                    has_interp = true;
            }

            const usz len             = bytes.size();
            const usz dyn_entry       = dyn_entsize(v);
            const usz rela_size_bytes = rela_entsize(v);
            const usz ptr_size        = pointer_size(v);

            // Find PT_DYNAMIC; a fully static ET_EXEC has none, which is fine.
            const u8* dyn = nullptr;

            u64 dyn_count = 0;

            for (u16 i = 0; i < phnum; ++i) {
                if (ph[i].p_type == pt_dynamic) {
                    if (ph[i].p_filesz == 0 || ph[i].p_filesz % dyn_entry != 0 ||
                        !in_bounds(ph[i].p_offset, ph[i].p_filesz, len))
                        return false;

                    dyn       = bytes.data() + ph[i].p_offset;
                    dyn_count = ph[i].p_filesz / dyn_entry;

                    break;
                }
            }

            if (dyn == nullptr) {
                return true; // nothing to relocate
            }

            // Locate DT_RELA (a virtual address) and its size.
            u64  rela_vaddr = 0;
            u64  rela_size  = 0;
            bool rela_tag   = false;
            bool relasz_tag = false;
            bool terminated = false;
            // MIPS64 (N64) uses Elf64_Rel: the addend lives at the target word.
            bool rel_in_field = false;

            for (u64 i = 0; i < dyn_count; ++i) {
                const u8* entry = dyn + i * dyn_entry;

                const i64 tag   = dyn_tag(v, entry);
                const u64 value = dyn_val(v, entry);

                if (tag == dt_null) {
                    terminated = true;

                    break;
                }

                if (tag == dt_rela) {
                    if (rela_tag && rel_in_field)
                        return false;

                    rela_vaddr = value;
                    rela_tag   = true;
                }
                else if (tag == dt_relasz) {
                    rela_size  = value;
                    relasz_tag = true;
                }
                else if (tag == dt_relaent) {
                    if (value != rela_size_bytes) {
                        return false; // unexpected RELA entry size
                    }
                }
                else if (tag == dt_rel) {
                    if (rela_tag && !rel_in_field)
                        return false;

                    rela_vaddr   = value;
                    rela_tag     = true;
                    rel_in_field = true;
                }
                else if (tag == dt_relsz) {
                    rela_size  = value;
                    relasz_tag = true;
                }
                else if (tag == dt_relent) {
                    if (value != rel_entsize(v)) {
                        return false; // unexpected REL entry size
                    }
                }
            }

            const usz reloc_entry = rel_in_field ? rel_entsize(v) : rela_size_bytes;

            if (!terminated || rela_tag != relasz_tag || rela_size % reloc_entry != 0 ||
                (rela_size != 0 && rela_vaddr == 0) ||
                (rela_size == 0 && rela_vaddr != 0))
                return false;

            if (rela_size == 0) {
                return true; // no dynamic relocations
            }

            u64 rela_off = 0;

            if (!vaddr_to_off(ph, phnum, rela_vaddr, len, rela_off))
                return false;

            if (!in_bounds(rela_off, rela_size, len))
                return false;

            u64 count = rela_size / reloc_entry;

            const u8* rela = bytes.data() + rela_off;

            for (u64 k = 0; k < count; ++k) {
                const u8* entry = rela + k * reloc_entry;

                const u32 type = rela_type(v, entry);

                if (native_is_none(type))
                    continue;

                if (!native_is_relative(type)) {
                    if (has_interp)
                        continue; // the interpreter resolves it

                    return false;
                }

                // The patched slot lives in the mapped image at vaddr + bias.
                const u64 loc_vaddr = rela_offset(v, entry);

                if (loc_vaddr < span_start || loc_vaddr > span_end ||
                    ptr_size > span_end - loc_vaddr ||
                    !vaddr_range_in_load(ph, phnum, loc_vaddr, ptr_size) ||
                    loc_vaddr - span_start > ~u64{0} - mapped_addr)
                    return false;

                i64 addend = 0;

                if (rel_in_field) {
                    // REL keeps the addend at the target word.
                    u64 target_off = 0;

                    if (!vaddr_to_off(ph, phnum, loc_vaddr, len, target_off) ||
                        !in_bounds(target_off, ptr_size, len))
                        return false;

                    const u8* current = bytes.data() + target_off;

                    addend = v.is64 ? static_cast<i64>(read_u64_bytes(current, v.big))
                                    : static_cast<i64>(static_cast<i32>(
                                          read_u32_bytes(current, v.big)));
                }
                else {
                    addend = rela_addend(v, entry);
                }

                u64 value = 0;

                if (!checked_biased_value(mapped_addr, span_start, addend, value) ||
                    !pointer_fits(v, value))
                    return false;

                write_pointer(
                    v, reinterpret_cast<u8*>(mapped_addr + (loc_vaddr - span_start)),
                    value);
            }

            return true;
        }
    } // namespace

    bool load_executable(span<const u8> bytes, const env& e, image& out) {
        const usz len = bytes.size();

        if (e.map == nullptr || e.unmap == nullptr)
            return false;

        u16 type = 0;

        view v{};

        if (!ident_executable(bytes, v) ||
            ((type = eh_type(v)) != et_exec && type != et_dyn))
            return false;

        const usz phent = phdr_native_size(v);

        if (eh_ehsize(v) != ehdr_native_size(v) || eh_phnum(v) == 0 ||
            eh_phnum(v) > max_program_headers || eh_phentsize(v) != phent)
            return false;

        if (!in_bounds(eh_phoff(v), static_cast<u64>(eh_phnum(v)) * phent, bytes.size()))
            return false;

        // PPC e_flags: a relocatable executable expects the loader to apply
        // its dynamic relocations from a section table we do not consume.
        // Reject it instead of entering an image linked for another base.
        if (!v.is64 && eh_machine(v) == em_ppc) {
            constexpr u32 ef_ppc_relocatable     = 0x00010000;
            constexpr u32 ef_ppc_relocatable_lib = 0x00008000;

            if ((eh_flags(v) & (ef_ppc_relocatable | ef_ppc_relocatable_lib)) != 0)
                return false;
        }

        const u16 phnum = eh_phnum(v);

        program_header ph[max_program_headers]{};

        for (u16 i = 0; i < phnum; ++i) {
            ph[i] = read_phdr(v, bytes.data() + eh_phoff(v) + i * phent);
        }

        // --- Pass 1: collect PT_LOAD segments and the total span they cover.
        // Mapped as one contiguous reservation so relative vaddr layout is
        // preserved; the load bias shifts the whole set at once.
        u64 min_vaddr     = ~u64{0};
        u64 max_end       = 0;
        u64 map_alignment = page_size;
        usz nsegs         = 0;

        for (u16 i = 0; i < phnum; ++i) {
            if (ph[i].p_type != pt_load)
                continue;

            if (nsegs >= max_segments) {
                return false; // too many segments for our fixed cap
            }

            if (!validate_load_phdr(ph[i], len, map_alignment))
                return false;

            if (ph[i].p_vaddr < min_vaddr)
                min_vaddr = ph[i].p_vaddr;

            const u64 end = ph[i].p_vaddr + ph[i].p_memsz;
            if (end > max_end)
                max_end = end;

            ++nsegs;
        }

        if (nsegs == 0 || min_vaddr == ~u64{0} || max_end <= min_vaddr)
            return false;

        if (max_end > ~u64{0} - (page_size - 1))
            return false;

        u64 span_start = align_down(min_vaddr);
        u64 span_end   = align_up(max_end);

        if (span_end <= span_start || span_end - span_start > static_cast<u64>(~usz{0}))
            return false;

        u64 span = span_end - span_start;

        // --- Reserve the span. ET_EXEC is linked at fixed addresses and must
        // land exactly there; ET_DYN is position-independent, so the allocator
        // picks the base and we derive the bias from it.
        bool fixed = (type == et_exec);

        void* mapped = e.map(e.ctx, span_start, static_cast<usz>(span),
                             static_cast<usz>(fixed ? page_size : map_alignment), fixed);
        if (mapped == nullptr)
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
        } mapping{e, mapped, static_cast<usz>(span)};

        u64 mapped_addr = reinterpret_cast<u64>(mapped);

        if (fixed && mapped_addr != span_start) {
            return false; // fixed-address map ignored the requested address
        }

        if (!load_bias_alignment_ok(ph, phnum, mapped_addr, span_start))
            return false;

        if (span > ~u64{0} - mapped_addr)
            return false;

        u64 load_bias = mapped_addr - span_start;

        if (e.copy == nullptr) {
            auto* zero = static_cast<u8*>(mapped);

            for (u64 i = 0; i < span; ++i) {
                zero[i] = 0;
            }
        }
        else {
            u8  zero[4096] = {};
            u64 cleared    = 0;

            while (cleared < span) {
                const usz length = span - cleared < sizeof(zero)
                                       ? static_cast<usz>(span - cleared)
                                       : sizeof(zero);

                if (!e.copy(e.ctx, mapped_addr + cleared,
                            astia::span<const u8>(zero, length)))
                    return false;

                cleared += length;
            }
        }

        // --- Pass 2: copy each segment's file bytes into place.
        usz seg_i = 0;

        for (u16 i = 0; i < phnum; ++i) {
            if (ph[i].p_type != pt_load)
                continue;

            if (!in_bounds(ph[i].p_offset, ph[i].p_filesz, len))
                return false;

            if (ph[i].p_vaddr < span_start ||
                ph[i].p_vaddr - span_start > span - ph[i].p_memsz ||
                ph[i].p_vaddr - span_start > ~u64{0} - mapped_addr)
                return false;

            u64 dest = mapped_addr + (ph[i].p_vaddr - span_start);

            const u8* src = bytes.data() + ph[i].p_offset;
            u8*       d   = nullptr;

            for (usz mapped_i = 0; mapped_i < seg_i; ++mapped_i) {
                const segment& mapped_seg = out.segs[mapped_i];

                if (dest >= reinterpret_cast<u64>(mapped_seg.loc) &&
                    dest < reinterpret_cast<u64>(mapped_seg.loc) + mapped_seg.memsz) {
                    d = static_cast<u8*>(mapped_seg.loc) +
                        (dest - reinterpret_cast<u64>(mapped_seg.loc));

                    break;
                }
            }

            if (e.copy != nullptr) {
                if (!e.copy(e.ctx, dest,
                            astia::span<const u8>(src, static_cast<usz>(ph[i].p_filesz))))
                    return false;
            }
            else if (d == nullptr) {
                d = reinterpret_cast<u8*>(dest);
            }

            if (e.copy == nullptr)
                for (u64 k = 0; k < ph[i].p_filesz; ++k) {
                    d[k] = src[k];
                }

            segment& seg = out.segs[seg_i++];

            seg.vaddr  = ph[i].p_vaddr;
            seg.filesz = ph[i].p_filesz;
            seg.memsz  = ph[i].p_memsz;
            seg.flags  = ph[i].p_flags;
            seg.loc    = reinterpret_cast<void*>(dest);
        }

        // --- Apply R_X86_64_RELATIVE dynamic relocations (a PIE needs them to
        // make its internal pointers valid at the run address).
        if (!apply_relative_relocs(bytes, v, ph, phnum, mapped_addr, span_start,
                                   span_end))
            return false;

        out.relative_applied = true;

        // --- Static TLS: record the PT_TLS template for whoever
        // materializes it per thread (the userspace loader).
        bool tls_seen = false;

        for (u16 i = 0; i < phnum; ++i) {
            if (ph[i].p_type != pt_tls)
                continue;

            if (tls_seen)
                return false;

            tls_seen = true;

            if (ph[i].p_filesz > ph[i].p_memsz ||
                !in_bounds(ph[i].p_offset, ph[i].p_filesz, len) ||
                (ph[i].p_align != 0 && !is_power_of_two(ph[i].p_align)) ||
                ph[i].p_memsz > static_cast<u64>(~usz{0}))
                return false;

            if (ph[i].p_memsz != 0) {
                const u64 align    = ph[i].p_align == 0 ? 1 : ph[i].p_align;
                u64       tls_span = 0;

                if (!checked_align_up(ph[i].p_memsz, align, tls_span) ||
                    tls_span > static_cast<u64>(~usz{0}) - page_size)
                    return false;

                out.tls_offset = ph[i].p_offset;
                out.tls_filesz = ph[i].p_filesz;
                out.tls_memsz  = ph[i].p_memsz;
                out.tls_align  = ph[i].p_align;
            }

            break;
        }

        const u64 entry = eh_entry(v);

        if (entry < span_start || entry >= span_end ||
            !vaddr_range_in_load(ph, phnum, entry, 1) ||
            entry - span_start > ~u64{0} - mapped_addr)
            return false;

        if (!fill_image_tables(ph, phnum, eh_phoff(v), static_cast<u64>(phnum) * phent,
                               phent, static_cast<u64>(len), load_bias, out))
            return false;

        out.entry     = reinterpret_cast<void*>(mapped_addr + (entry - span_start));
        out.base      = mapped;
        out.size      = static_cast<usz>(span);
        out.loaded    = (type == et_dyn) ? kind::dyn : kind::executable;
        out.load_bias = load_bias;
        out.nsegs     = seg_i;

        mapping.keep();

        return true;
    }

    core::task<image> load_executable_stream(async_env e, usz file_size) {
        image                result{};
        loader_scratch_owner scratch{new (std::nothrow) loader_scratch{}};

        if (e.map == nullptr || e.unmap == nullptr || e.read == nullptr ||
            file_size < sizeof(elf64_ehdr))
            RETURN_EINVAL();

        if (scratch.value == nullptr)
            co_return error_t::enomem;

        auto& ph = scratch.value->ph;

        // The header is at most an ELF64 one (64 bytes); an ELF32 file only
        // has 52, and the tail is never read through the view accessors.
        u8        header_bytes[sizeof(elf64_ehdr)]{};
        const usz header_capacity =
            file_size < sizeof header_bytes ? file_size : sizeof header_bytes;

        auto header_read =
            co_await e.read(e.ctx, span<u8>(header_bytes, header_capacity), 0);
        if (!header_read)
            co_return header_read.error == error_t::enone ? error_t::eio
                                                          : header_read.error;

        if (header_read.value != static_cast<i64>(header_capacity))
            co_return error_t::eio;

        view v{};

        if (!ident_executable(span<const u8>(header_bytes, header_capacity), v) ||
            file_size < ehdr_native_size(v))
            co_return error_t::einval;

        const u16 type       = eh_type(v);
        const usz phent      = phdr_native_size(v);
        const usz dyn_entry  = dyn_entsize(v);
        const usz rela_entry = rela_entsize(v);

        if ((type != et_exec && type != et_dyn) || eh_ehsize(v) != ehdr_native_size(v) ||
            eh_phnum(v) == 0 || eh_phnum(v) > max_program_headers ||
            eh_phentsize(v) != phent ||
            !in_bounds(eh_phoff(v), static_cast<u64>(eh_phnum(v)) * phent, file_size))
            RETURN_EINVAL();

        if (!v.is64 && eh_machine(v) == em_ppc) {
            constexpr u32 ef_ppc_relocatable     = 0x00010000;
            constexpr u32 ef_ppc_relocatable_lib = 0x00008000;

            if ((eh_flags(v) & (ef_ppc_relocatable | ef_ppc_relocatable_lib)) != 0)
                RETURN_EINVAL();
        }

        const u16 phnum    = eh_phnum(v);
        const usz ph_bytes = static_cast<usz>(phnum) * phent;

        if (ph_bytes > stream_read_chunk_size)
            RETURN_EINVAL();

        auto ph_read = co_await e.read(e.ctx, span<u8>(scratch.value->buffer, ph_bytes),
                                       eh_phoff(v));
        if (!ph_read)
            co_return ph_read.error == error_t::enone ? error_t::eio : ph_read.error;

        if (ph_read.value != static_cast<i64>(ph_bytes))
            co_return error_t::eio;

        for (u16 i = 0; i < phnum; ++i) {
            ph[i] = read_phdr(v, scratch.value->buffer + i * phent);
        }

        u64 min_vaddr     = ~u64{0};
        u64 max_end       = 0;
        u64 map_alignment = page_size;
        usz nsegs         = 0;

        for (u16 i = 0; i < phnum; ++i) {
            if (ph[i].p_type != pt_load)
                continue;

            if (nsegs >= max_segments ||
                !validate_load_phdr(ph[i], file_size, map_alignment))
                RETURN_EINVAL();

            min_vaddr = ph[i].p_vaddr < min_vaddr ? ph[i].p_vaddr : min_vaddr;

            const u64 end = ph[i].p_vaddr + ph[i].p_memsz;

            max_end = end > max_end ? end : max_end;

            ++nsegs;
        }

        if (nsegs == 0 || min_vaddr == ~u64{0} || max_end <= min_vaddr ||
            max_end > ~u64{0} - (page_size - 1))
            RETURN_EINVAL();

        const u64 span_start = align_down(min_vaddr);
        const u64 span_end   = align_up(max_end);
        if (span_end <= span_start)
            RETURN_EINVAL();

        const u64 image_span = span_end - span_start;

        if (image_span > static_cast<u64>(~usz{0}))
            RETURN_EINVAL();

        u64  rela_vaddr = 0;
        u64  rela_size  = 0;
        bool rela_tag   = false;
        bool relasz_tag = false;
        // MIPS64 (N64) uses Elf64_Rel: the addend lives at the target word.
        bool rel_in_field = false;

        for (u16 i = 0; i < phnum; ++i) {
            if (ph[i].p_type != pt_dynamic)
                continue;

            if (ph[i].p_filesz == 0 || ph[i].p_filesz % dyn_entry != 0 ||
                !in_bounds(ph[i].p_offset, ph[i].p_filesz, file_size))
                RETURN_EINVAL();

            u64  offset     = 0;
            bool terminated = false;

            while (offset < ph[i].p_filesz) {
                const u64 remaining = ph[i].p_filesz - offset;
                const usz length    = remaining < stream_read_chunk_size
                                          ? static_cast<usz>(remaining)
                                          : stream_read_chunk_size;

                auto read =
                    co_await e.read(e.ctx, span<u8>(scratch.value->buffer, length),
                                    ph[i].p_offset + offset);
                if (!read)
                    co_return read.error == error_t::enone ? error_t::eio : read.error;

                if (read.value != static_cast<i64>(length))
                    co_return error_t::eio;

                const usz count = length / dyn_entry;

                for (usz k = 0; k < count; ++k) {
                    const u8* entry = scratch.value->buffer + k * dyn_entry;

                    const i64 tag   = dyn_tag(v, entry);
                    const u64 value = dyn_val(v, entry);

                    if (tag == dt_null) {
                        terminated = true;

                        break;
                    }

                    if (tag == dt_rela) {
                        if (rela_tag && rel_in_field)
                            RETURN_EINVAL();

                        rela_vaddr = value;
                        rela_tag   = true;
                    }
                    else if (tag == dt_relasz) {
                        rela_size  = value;
                        relasz_tag = true;
                    }
                    else if (tag == dt_relaent) {
                        if (value != rela_entry)
                            RETURN_EINVAL();
                    }
                    else if (tag == dt_rel) {
                        if (rela_tag && !rel_in_field)
                            RETURN_EINVAL();

                        rela_vaddr   = value;
                        rela_tag     = true;
                        rel_in_field = true;
                    }
                    else if (tag == dt_relsz) {
                        rela_size  = value;
                        relasz_tag = true;
                    }
                    else if (tag == dt_relent) {
                        if (value != rel_entsize(v))
                            RETURN_EINVAL();
                    }
                }

                offset += length;

                if (terminated)
                    break;
            }

            if (!terminated)
                RETURN_EINVAL();

            break;
        }

        const usz reloc_entry = rel_in_field ? rel_entsize(v) : rela_entry;

        if (rela_tag != relasz_tag || rela_size % reloc_entry != 0 ||
            (rela_size != 0 && rela_vaddr == 0) || (rela_size == 0 && rela_vaddr != 0))
            RETURN_EINVAL();

        u64 rela_file_offset = 0;

        if (rela_vaddr != 0 && rela_size != 0) {
            if (!vaddr_range_to_off(ph, phnum, rela_vaddr, rela_size, file_size,
                                    rela_file_offset) ||
                !in_bounds(rela_file_offset, rela_size, file_size))
                RETURN_EINVAL();
        }

        const bool fixed = type == et_exec;

        void* mapped = e.map(e.ctx, span_start, static_cast<usz>(image_span),
                             static_cast<usz>(fixed ? page_size : map_alignment), fixed);
        if (mapped == nullptr)
            co_return error_t::enomem;

        async_mapping mapping{e, mapped, static_cast<usz>(image_span)};
        auto          fail = [&mapping](error_t error) {
            mapping.reset();

            return error;
        };

        const u64 mapped_addr = reinterpret_cast<u64>(mapped);

        if ((fixed && mapped_addr != span_start) ||
            !load_bias_alignment_ok(ph, phnum, mapped_addr, span_start) ||
            image_span > ~u64{0} - mapped_addr)
            RETURN_FAIL_EINVAL();

        const u64 bias = mapped_addr - span_start;

        if (e.copy == nullptr) {
            auto* zero = static_cast<u8*>(mapped);

            for (u64 i = 0; i < image_span; ++i) {
                zero[i] = 0;
            }
        }
        else {
            u64 cleared = 0;

            while (cleared < image_span) {
                const u64 remaining = image_span - cleared;
                const usz length    = remaining < stream_read_chunk_size
                                          ? static_cast<usz>(remaining)
                                          : stream_read_chunk_size;

                if (!e.copy(e.ctx, mapped_addr + cleared,
                            span<const u8>(scratch.value->zero, length)))
                    co_return fail(error_t::eio);

                cleared += length;
            }
        }

        bool has_interp = false;

        for (u16 i = 0; i < phnum; ++i) {
            if (ph[i].p_type == pt_interp)
                has_interp = true;
        }

        const bool defer_symbols = has_interp || e.defer_symbol_relocs;

        usz segment_count = 0;

        for (u16 i = 0; i < phnum; ++i) {
            if (ph[i].p_type != pt_load)
                continue;

            if (ph[i].p_vaddr < span_start ||
                ph[i].p_vaddr - span_start > image_span - ph[i].p_memsz)
                RETURN_FAIL_EINVAL();

            const u64 destination = mapped_addr + (ph[i].p_vaddr - span_start);
            u64       copied      = 0;

            while (copied < ph[i].p_filesz) {
                const u64 remaining  = ph[i].p_filesz - copied;
                const usz length     = remaining < stream_read_chunk_size
                                           ? static_cast<usz>(remaining)
                                           : stream_read_chunk_size;
                i64       read_value = 0;

                if (e.read_to != nullptr) {
                    auto read = co_await e.read_to(e.ctx, destination + copied, length,
                                                   ph[i].p_offset + copied);
                    if (!read)
                        co_return fail(read.error == error_t::enone ? error_t::eio
                                                                    : read.error);

                    read_value = read.value;
                }
                else {
                    u8* destination_buffer =
                        e.copy != nullptr ? scratch.value->buffer
                                          : reinterpret_cast<u8*>(destination + copied);
                    auto read =
                        co_await e.read(e.ctx, span<u8>(destination_buffer, length),
                                        ph[i].p_offset + copied);
                    if (!read)
                        co_return fail(read.error == error_t::enone ? error_t::eio
                                                                    : read.error);

                    read_value = read.value;
                }

                if (read_value != static_cast<i64>(length))
                    co_return fail(error_t::eio);

                if (e.read_to == nullptr && e.copy != nullptr &&
                    !e.copy(e.ctx, destination + copied,
                            span<const u8>(scratch.value->buffer, length)))
                    co_return fail(error_t::eio);

                copied += length;
            }

            result.segs[segment_count++] = {ph[i].p_vaddr, ph[i].p_filesz, ph[i].p_memsz,
                                            ph[i].p_flags,
                                            reinterpret_cast<void*>(destination)};
        }

        if (rela_vaddr != 0 && rela_size != 0) {
            u64 offset = 0;

            while (offset < rela_size) {
                const u64 remaining = rela_size - offset;
                const usz length    = remaining < stream_rela_chunk_size
                                          ? static_cast<usz>(remaining)
                                          : stream_rela_chunk_size;

                auto read =
                    co_await e.read(e.ctx, span<u8>(scratch.value->rela_buffer, length),
                                    rela_file_offset + offset);
                if (!read)
                    co_return fail(read.error == error_t::enone ? error_t::eio
                                                                : read.error);

                if (read.value != static_cast<i64>(length))
                    co_return fail(error_t::eio);

                const usz count = length / reloc_entry;

                for (usz k = 0; k < count; ++k) {
                    const u8* entry = scratch.value->rela_buffer + k * reloc_entry;

                    const u32 relocation_type = rela_type(v, entry);

                    if (native_is_none(relocation_type))
                        continue;

                    if (!native_is_relative(relocation_type)) {
                        if (defer_symbols)
                            continue;

                        RETURN_FAIL_EINVAL();
                    }

                    const u64 location_vaddr = rela_offset(v, entry);
                    const usz ptr_size       = pointer_size(v);

                    if (location_vaddr < span_start || location_vaddr > span_end ||
                        ptr_size > span_end - location_vaddr ||
                        !vaddr_range_in_load(ph, phnum, location_vaddr, ptr_size) ||
                        location_vaddr - span_start > ~u64{0} - mapped_addr)
                        RETURN_FAIL_EINVAL();

                    const u64 location = mapped_addr + (location_vaddr - span_start);
                    i64       addend   = 0;

                    if (rel_in_field) {
                        // REL keeps the addend at the target word: read it
                        // from the file image before writing the biased
                        // value back.
                        u64 target_offset = 0;

                        if (!vaddr_to_off(ph, phnum, location_vaddr, file_size,
                                          target_offset))
                            RETURN_FAIL_EINVAL();

                        u8 current[sizeof(u64)]{};

                        auto read = co_await e.read(e.ctx, span<u8>(current, ptr_size),
                                                    target_offset);

                        if (!read || read.value != static_cast<i64>(ptr_size))
                            co_return fail(error_t::eio);

                        addend = v.is64 ? static_cast<i64>(read_u64_bytes(current, v.big))
                                        : static_cast<i64>(static_cast<i32>(
                                              read_u32_bytes(current, v.big)));
                    }
                    else {
                        addend = rela_addend(v, entry);
                    }

                    u64 value = 0;

                    if (!checked_biased_value(mapped_addr, span_start, addend, value) ||
                        !pointer_fits(v, value))
                        RETURN_FAIL_EINVAL();

                    if (e.copy != nullptr) {
                        u8 value_bytes[sizeof(u64)]{};

                        write_pointer(v, value_bytes, value);

                        if (!e.copy(e.ctx, location,
                                    span<const u8>(value_bytes, ptr_size)))
                            co_return fail(error_t::eio);
                    }
                    else {
                        write_pointer(v, reinterpret_cast<u8*>(location), value);
                    }
                }

                offset += length;
            }

            result.relative_applied = true;
        }

        bool tls_seen = false;

        for (u16 i = 0; i < phnum; ++i) {
            if (ph[i].p_type != pt_tls)
                continue;

            if (ph[i].p_filesz > ph[i].p_memsz ||
                !in_bounds(ph[i].p_offset, ph[i].p_filesz, file_size) ||
                (ph[i].p_align != 0 && !is_power_of_two(ph[i].p_align)) ||
                ph[i].p_memsz > static_cast<u64>(~usz{0}))
                RETURN_FAIL_EINVAL();

            if (tls_seen)
                RETURN_FAIL_EINVAL();

            tls_seen = true;

            if (ph[i].p_memsz == 0)
                continue;

            const u64 align    = ph[i].p_align == 0 ? 1 : ph[i].p_align;
            u64       tls_span = 0;

            if (!checked_align_up(ph[i].p_memsz, align, tls_span) ||
                tls_span > static_cast<u64>(~usz{0}) - page_size)
                RETURN_FAIL_EINVAL();

            result.tls_offset = ph[i].p_offset;
            result.tls_filesz = ph[i].p_filesz;
            result.tls_memsz  = ph[i].p_memsz;
            result.tls_align  = ph[i].p_align;
        }

        const u64 entry = eh_entry(v);

        if (entry < span_start || entry >= span_end ||
            !vaddr_range_in_load(ph, phnum, entry, 1) ||
            entry - span_start > ~u64{0} - mapped_addr)
            RETURN_FAIL_EINVAL();

        if (!fill_image_tables(ph, phnum, eh_phoff(v), ph_bytes, phent, file_size, bias,
                               result))
            RETURN_FAIL_EINVAL();

        result.entry     = reinterpret_cast<void*>(mapped_addr + (entry - span_start));
        result.base      = mapped;
        result.size      = static_cast<usz>(image_span);
        result.loaded    = type == et_dyn ? kind::dyn : kind::executable;
        result.load_bias = bias;
        result.nsegs     = segment_count;

        mapping.dismiss();

        co_return result;
    }
} // namespace astia::elf::loader
