#pragma once

#include <astia/common.hpp>
#include <astia/core/task.hpp>
#include <astia/span.hpp>

// A freestanding ELF loader, generic over the two shapes the kernel
// actually consumes:
//
//   - Relocatable objects (ET_REL, `gcc -c`): kernel modules. The image may
//     be ELF32 or ELF64 in either byte order, as long as it targets the
//     machine this kernel runs on. The loader lays out the SHF_ALLOC
//     sections, resolves undefined symbols against the caller, and applies
//     the section relocations.
//   - Linked executables (ET_EXEC and PIE ET_DYN): userspace programs. The
//     loader maps the PT_LOAD segments, picks a load bias (0 for the fixed
//     ET_EXEC case, allocator-chosen for ET_DYN), applies the
//     R_X86_64_RELATIVE dynamic relocations a PIE needs, and hands back
//     e_entry + bias.
//
// Both paths are policy-free: where memory comes from and how symbols are
// resolved are supplied by the caller as function pointers, so the identical
// code runs against the kernel's frame allocator (identity-mapped) with the
// export table as resolver, and against a host mmap arena in tests.
//
// Out of scope (rejected rather than silently mishandled): the executable
// path accepts only the running machine's ELF class, byte order and machine
// (never a foreign image), ET_REL uses RELA only, and executables may contain
// only the native R_*_RELATIVE dynamic relocations — full dynamic linking
// (GOT/PLT symbol binding against a runtime libc) is a separate, larger
// concern. COMMON symbols are likewise rejected.

namespace astia::elf::loader {
    /// ELF identification bytes required by the System V ELF format.
    inline constexpr u8 elf_magic[] = {0x7f, 'E', 'L', 'F'};

    /// Number of bytes in the ELF identification array.
    inline constexpr usz elf_ident_size = 16;

    /// Sanity cap on the ELF section count. Real modules built as C++20
    /// coroutines carry many COMDAT function sections; a task-shaped entry can
    /// take a hardware driver past 320 headers. The shared PCI BAR owner adds
    /// one COMDAT group per inline method, so the NVMe driver needs headroom
    /// above 640 (`nvme.km` currently uses 800).
    ///
    /// The loader's per-section base table is allocated through the image's
    /// map/unmap contract and sized by the image, so this cap is not a stack
    /// budget: `e_shnum` is a 16-bit field, making 65536 effectively unlimited
    /// while still rejecting a malformed header early with a named diagnostic.
    inline constexpr usz max_sections           = 65536;
    inline constexpr usz max_program_headers    = 64;
    inline constexpr usz max_init_array_entries = 64;

    /// Why an ET_REL image is not loadable into the kernel direct map.
    enum class relocatable_problem : u8 {
        none,                    ///< Only direct-map-safe relocations.
        not_relocatable,         ///< Not a well-formed ET_REL image.
        section_limit,           ///< Section count exceeds `max_sections`.
        program_header_limit,    ///< Program header count exceeds its cap.
        init_array_limit,        ///< Init/fini entry count exceeds its cap.
        string_table_limit,      ///< A string table extends past the image.
        relocation_limit,        ///< A relocation table extends past the image.
        incompatible_code_model, ///< R_X86_64_32/32S cannot address the image.
        unsupported_relocation,  ///< Relocation type outside the module ABI.
    };

    /// Numeric detail for a rejected image. `observed` is the value the image
    /// declared and `limit` is the loader cap or the bytes available in the
    /// image; both are zero for problems that have no comparable numbers.
    struct relocatable_diagnostic {
        relocatable_problem problem  = relocatable_problem::none;
        usz                 observed = 0;
        usz                 limit    = 0;
    };

    /// Validate an ET_REL image's relocation contract before any memory is
    /// mapped. Kernel modules are placed above 4 GiB through the direct map,
    /// so 32-bit absolute relocations are rejected rather than applied with a
    /// truncated address. Build modules with `-mcmodel=large`.
    relocatable_problem audit_relocatable(span<const u8>          bytes,
                                          relocatable_diagnostic* diagnostic = nullptr);
    const char*         relocatable_problem_text(relocatable_problem problem);

    /// Render `diagnostic` as the detail text of a module rejection log line.
    /// Writes at most `capacity` bytes, NUL-terminating when `capacity` is
    /// nonzero, and returns the length written without the terminator.
    usz relocatable_diagnostic_text(const relocatable_diagnostic& diagnostic, char* out,
                                    usz capacity);

    /// What kind of ELF image this is (from the header's e_type, after
    /// validating the ELF64/x86-64 identity).
    enum class kind : u8 {
        none,        ///< Not a supported ELF image.
        relocatable, ///< ET_REL: a linkable object (kernel module).
        executable,  ///< ET_EXEC: a fixed-address executable.
        dyn,         ///< ET_DYN: a PIE / shared object (load-biased).
    };

    /// Page size the executable loader aligns segment spans to (x86-64).
    inline constexpr u64 page_size = mm::page_size;

    /// Map `size` bytes aligned to `align` (a power of two). When `fixed` is
    /// true the region must begin exactly at `hint` (an ET_EXEC's link
    /// address). Otherwise the callback may choose the address, but it must
    /// preserve `hint`'s congruence class modulo `align`; this lets ET_DYN
    /// retain PT_LOAD load-bias congruence without requiring the hint itself
    /// to be aligned to `align`. Returns null on failure.
    using map_fn = void* (*) (void* ctx, u64 hint, usz size, usz align, bool fixed);

    /// Resolve an undefined global symbol by name to its runtime address.
    /// Returns 0 if the name is unknown. (Integer, not pointer, so neither side
    /// has to cast function pointers through object pointers.) Only the
    /// relocatable path consults this.
    using resolve_fn = u64 (*)(void* ctx, const char* name);

    using copy_fn       = bool (*)(void* ctx, u64 address, span<const u8> source);
    using unmap_fn      = void (*)(void* ctx, void* address, usz size);
    using async_read_fn = core::task<i64> (*)(void* ctx, span<u8> destination,
                                              u64 offset);
    /// Read file bytes into the final mapped image backing at `destination`.
    /// Completion must not be reported while the destination is still in use.
    using async_read_to_fn = core::task<i64> (*)(void* ctx, u64 destination, usz length,
                                                 u64 offset);

    /// Reports where one allocated section was placed, so callers that need
    /// per-symbol runtime addresses (the module symbol registry) can reuse the
    /// loader's layout instead of duplicating it.
    using section_fn = void (*)(void* ctx, u16 shndx, u64 address, u64 size);

    /// Caller-supplied environment: where memory comes from and how symbols
    /// are resolved.
    struct env {
        void*      ctx         = nullptr;
        map_fn     map         = nullptr;
        unmap_fn   unmap       = nullptr;
        resolve_fn resolve     = nullptr;
        copy_fn    copy        = nullptr;
        section_fn section     = nullptr;
        void*      section_ctx = nullptr;
    };

    struct async_env {
        void*         ctx     = nullptr;
        map_fn        map     = nullptr;
        resolve_fn    resolve = nullptr;
        async_read_fn read    = nullptr;
        copy_fn       copy    = nullptr;
        unmap_fn      unmap   = nullptr;
        /// Optional direct PT_LOAD reader; falls back to `read` plus `copy`.
        async_read_to_fn read_to = nullptr;
        /// Leave GLOB_DAT/JUMP_SLOT/64 relocations for a userspace linker
        /// instead of rejecting the image.  Set for shared objects mapped by
        /// dlmap; the executable loader derives the same rule from PT_INTERP.
        bool defer_symbol_relocs = false;
    };

    /// ELF64 `p_flags` permission bits (PF_X/PF_W/PF_R), in the ABI's order.
    inline constexpr u32 pf_execute = 1u << 0;
    inline constexpr u32 pf_write   = 1u << 1;
    inline constexpr u32 pf_read    = 1u << 2;

    /// One loaded PT_LOAD segment of an executable (relocatable images leave
    /// this list empty).
    struct segment {
        u64   vaddr  = 0;       ///< Link-time virtual address (p_vaddr).
        u64   filesz = 0;       ///< Bytes copied from the file.
        u64   memsz  = 0;       ///< Bytes occupied in memory (>= filesz; tail is zeroed).
        u32   flags  = 0;       ///< PF_{R,W,X} permissions the segment declares.
        void* loc    = nullptr; ///< Runtime address (vaddr + load_bias).
    };

    using init_fn = void (*)();

    /// Upper bound on PT_LOAD segments we track. A typical binary has 4; the
    /// fixed cap keeps the list off the heap, mirroring memory_map / init.
    inline constexpr usz max_segments = 8;

    /// A successfully loaded image, common to both loaders.
    struct image {
        void* entry = nullptr; ///< Entry point (module_main for ET_REL, e_entry + bias
                               ///< for executables).
        void* base = nullptr;  ///< Base of the loaded allocation (lowest mapped address).
        usz   size = 0;        ///< Total bytes spanned by the image.
        kind  loaded = kind::none; ///< Which loader produced this.
        u64   load_bias =
            0;         ///< Relocation bias (0 for ET_REL and ET_EXEC; chosen for ET_DYN).
        usz nsegs = 0; ///< PT_LOAD segment count (executables only).
        /// ET_REL: page-aligned executable section group at the start of the
        /// image, as an offset from `base`.  Zero when the object has no text.
        u64     exec_offset                        = 0;
        u64     exec_size                          = 0;
        segment segs[max_segments]                 = {};
        init_fn init_array[max_init_array_entries] = {};
        usz     init_count                         = 0;
        init_fn fini_array[max_init_array_entries] = {};
        usz     fini_count                         = 0;

        // Program header table as it is visible to the running image.
        u64 phdr_vaddr = 0;
        u16 phnum      = 0;
        u16 phent      = 0;

        // PT_INTERP bounds inside the file (0 = static executable).  The
        // consumer reads the NUL-terminated path from the image file.
        u64 interp_offset = 0;
        u64 interp_size   = 0;

        /// The loader applied the image's RELATIVE dynamic relocations
        /// (published to userspace as AT_ASTIA_EXEC_RELOCATED).
        bool relative_applied = false;

        // Static TLS template (PT_TLS), materialized per thread by the
        // consumer of this image: file offset and sizes of [tdata][tbss],
        // plus the alignment the thread pointer is derived from.
        u64 tls_offset = 0;
        u64 tls_filesz = 0;
        u64 tls_memsz  = 0;
        u64 tls_align  = 0;
    };

    /// Identify an ELF image's kind from its header, validating the ELF64
    /// little-endian x86-64 identity. Returns kind::none for anything else.
    kind kind_of(span<const u8> bytes);

    inline kind kind_of(const void* bytes, usz len) {
        return kind_of(span<const u8>(static_cast<const u8*>(bytes), len));
    }

    /// Load a relocatable (ET_REL) object: lay out its SHF_ALLOC sections in
    /// one contiguous block, resolve undefined symbols through `env::resolve`,
    /// apply the section relocations, and set `entry` to the defined
    /// `module_main` symbol. Requires `env::map` and `env::unmap`; failed
    /// loads release the mapped block, while successful loads transfer
    /// ownership to the caller. When `diagnostic` is non-null it receives the
    /// named reason and numeric detail of a rejected image.
    bool load_relocatable(span<const u8> bytes, const env& e, image& out,
                          relocatable_diagnostic* diagnostic = nullptr);

    inline bool load_relocatable(const void* bytes, usz len, const env& e, image& out,
                                 relocatable_diagnostic* diagnostic = nullptr) {
        return load_relocatable(span<const u8>(static_cast<const u8*>(bytes), len), e,
                                out, diagnostic);
    }

    /// Load a linked executable (ET_EXEC or ET_DYN): map the PT_LOAD segments
    /// (one contiguous span, at a fixed address for ET_EXEC or an
    /// allocator-chosen one for ET_DYN), zero the bss, apply the
    /// R_X86_64_RELATIVE dynamic relocations, and set `entry` to e_entry +
    /// load_bias. Requires `env::map` and `env::unmap`; failed loads release
    /// the mapped span, while successful loads transfer ownership to the
    /// caller.
    bool load_executable(span<const u8> bytes, const env& e, image& out);

    inline bool load_executable(const void* bytes, usz len, const env& e, image& out) {
        return load_executable(span<const u8>(static_cast<const u8*>(bytes), len), e,
                               out);
    }

    /// Streaming executable loader. Reads only the ELF header/PHDR table and
    /// then fetches PT_LOAD file ranges through the async environment.
    /// The callback context must remain valid until the returned task is done.
    /// The callback table itself is copied into the coroutine frame.
    core::task<image> load_executable_stream(async_env e, usz file_size);

    /// Dispatch to the right loader based on kind_of(). Returns false for
    /// anything that is not a supported ELF image.
    bool load(span<const u8> bytes, const env& e, image& out);

    /// As above; a rejected relocatable image fills `diagnostic`.
    bool load(span<const u8> bytes, const env& e, image& out,
              relocatable_diagnostic* diagnostic);

    inline bool load(const void* bytes, usz len, const env& e, image& out) {
        return load(span<const u8>(static_cast<const u8*>(bytes), len), e, out);
    }
} // namespace astia::elf::loader
