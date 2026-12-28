#include "module_symbols.hpp"

#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

namespace astia::mod {
    namespace {
        constexpr usz symbol_max = 256;
        constexpr usz import_max = 64;
        constexpr usz name_max   = 96;

        /// ELF64 constants (the module ABI is 64-bit little-endian).
        constexpr u32 sht_symtab      = 2;
        constexpr u64 shf_alloc       = 0x2;
        constexpr u16 shn_undef       = 0;
        constexpr u8  stb_global      = 1;
        constexpr u8  stb_weak        = 2;
        constexpr u8  stv_default     = 0;
        constexpr u64 sym_entry_bytes = 24;
        constexpr usz shdr_entsize    = 64;

        struct entry {
            char      name[name_max]{};
            u64       address = 0;
            module_id owner{};
        };

        struct import_record {
            module_id importer{};
            module_id provider{};
            u32       count = 0;
        };

        entry          entries[symbol_max];
        usz            entry_count = 0;
        import_record  imports[import_max];
        usz            import_count = 0;
        core::spinlock symbols_lock;

        u16 read_u16(const u8* p) {
            return static_cast<u16>(p[0]) | (static_cast<u16>(p[1]) << 8);
        }

        u32 read_u32(const u8* p) {
            return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
                   (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
        }

        u64 read_u64(const u8* p) {
            u64 value = 0;

            for (usz i = 0; i < 8; ++i) {
                value |= static_cast<u64>(p[i]) << (i * 8);
            }

            return value;
        }

        bool same_name(const char* a, const char* b) {
            usz i = 0;

            while (a[i] != 0 && b[i] != 0) {
                if (a[i] != b[i])
                    return false;

                ++i;
            }

            return a[i] == b[i];
        }

        void copy_name(char* out, const char* in) {
            usz i = 0;

            while (i + 1 < name_max && in[i] != 0) {
                out[i] = in[i];

                ++i;
            }

            out[i] = 0;
        }

        entry* find_export(const char* name) {
            for (usz i = 0; i < entry_count; ++i) {
                if (same_name(entries[i].name, name))
                    return &entries[i];
            }

            return nullptr;
        }

        /// Walk the image's symbol table.  Calls `defined(shndx, value, name)`
        /// for each symbol with a section index and `undefined(name)` for each
        /// undefined global/weak symbol.
        template <typename Defined, typename Undefined>
        void walk_symbols(span<const u8> image, Defined defined, Undefined undefined) {
            if (image.data() == nullptr || image.size() < 64)
                return;

            const u8* data = image.data();

            const u64 shoff     = read_u64(data + 0x28);
            const u16 shentsize = read_u16(data + 0x3a);
            const u16 shnum     = read_u16(data + 0x3c);

            if (shentsize != shdr_entsize || shnum == 0 || shoff > image.size() ||
                static_cast<u64>(shnum) * shentsize > image.size() - shoff)
                return;

            for (u16 index = 0; index < shnum; ++index) {
                const u8* sh = data + shoff + static_cast<usz>(index) * shentsize;

                if (read_u32(sh + 4) != sht_symtab)
                    continue;

                const u64 sym_off     = read_u64(sh + 24);
                const u64 sym_size    = read_u64(sh + 32);
                const u32 sym_link    = read_u32(sh + 40);
                const u64 entry_bytes = read_u64(sh + 56);

                if (sym_link >= shnum || entry_bytes != sym_entry_bytes ||
                    sym_off > image.size() || sym_size > image.size() - sym_off)
                    continue;

                const u8* strsh = data + shoff + static_cast<usz>(sym_link) * shentsize;

                const u64 str_off  = read_u64(strsh + 24);
                const u64 str_size = read_u64(strsh + 32);

                if (str_off > image.size() || str_size > image.size() - str_off)
                    continue;

                const u8* strings = data + str_off;

                const usz count = static_cast<usz>(sym_size / sym_entry_bytes);

                for (usz sym = 1; sym < count; ++sym) {
                    const u8* p = data + sym_off + sym * sym_entry_bytes;

                    const u32 name_offset = read_u32(p);
                    const u8  info        = p[4];
                    const u8  other       = p[5];
                    const u16 shndx       = read_u16(p + 6);
                    const u64 value       = read_u64(p + 8);
                    const u8  bind        = static_cast<u8>(info >> 4);

                    if (name_offset >= str_size || (other & 0x3) != stv_default)
                        continue;

                    if (bind != stb_global && bind != stb_weak)
                        continue;

                    const char* name =
                        reinterpret_cast<const char*>(strings + name_offset);

                    if (shndx == shn_undef) {
                        undefined(name);
                        continue;
                    }

                    if (shndx >= shnum)
                        continue;

                    const u8* sh_sym = data + shoff + static_cast<usz>(shndx) * shentsize;

                    if ((read_u64(sh_sym + 8) & shf_alloc) == 0)
                        continue;

                    defined(shndx, value, name);
                }
            }
        }

        import_record* find_import(module_id importer, module_id provider) {
            for (usz i = 0; i < import_count; ++i) {
                if (imports[i].importer == importer && imports[i].provider == provider)
                    return &imports[i];
            }

            return nullptr;
        }
    } // namespace

    void register_module_symbols(module_id owner, span<const u8> image,
                                 span<const module_section_address> sections) {
        if (!owner.valid())
            return;

        arch::interrupt_spinlock_guard guard(symbols_lock);

        walk_symbols(
            image,
            [&](u16 shndx, u64 value, const char* name) {
                if (entry_count >= symbol_max || find_export(name) != nullptr)
                    return;

                u64  base   = 0;
                bool placed = false;

                for (usz i = 0; i < sections.size(); ++i) {
                    if (sections[i].shndx == shndx) {
                        base   = sections[i].address;
                        placed = true;

                        break;
                    }
                }

                if (!placed)
                    return;

                entry& added = entries[entry_count++];

                copy_name(added.name, name);

                added.address = base + value;
                added.owner   = owner;
            },
            [&](const char* name) {
                entry* provider = find_export(name);

                if (provider == nullptr || provider->owner == owner)
                    return;

                import_record* record = find_import(owner, provider->owner);
                if (record == nullptr) {
                    if (import_count >= import_max)
                        return;

                    record           = &imports[import_count++];
                    record->importer = owner;
                    record->provider = provider->owner;
                    record->count    = 0;
                }

                ++record->count;
            });
    }

    void remove_module_symbols(module_id owner) {
        arch::interrupt_spinlock_guard guard(symbols_lock);

        for (usz i = 0; i < entry_count;) {
            if (!(entries[i].owner == owner)) {
                ++i;
                continue;
            }

            entries[i] = entries[entry_count - 1];

            --entry_count;
        }

        for (usz i = 0; i < import_count;) {
            if (!(imports[i].importer == owner)) {
                ++i;
                continue;
            }

            imports[i] = imports[import_count - 1];

            --import_count;
        }
    }

    u64 resolve_module_symbol(const char* name) {
        if (name == nullptr)
            return 0;

        arch::interrupt_spinlock_guard guard(symbols_lock);

        const entry* found = find_export(name);

        return found != nullptr ? found->address : 0;
    }

    bool module_symbols_in_use(module_id owner) {
        arch::interrupt_spinlock_guard guard(symbols_lock);

        for (usz i = 0; i < import_count; ++i) {
            if (imports[i].provider == owner)
                return true;
        }

        return false;
    }

    void reset_module_symbols() {
        arch::interrupt_spinlock_guard guard(symbols_lock);

        entry_count  = 0;
        import_count = 0;
    }
} // namespace astia::mod
