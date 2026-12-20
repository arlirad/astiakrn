#include "handoff.hpp"

#include <astia/core/endian.hpp>

namespace astia::boot::pseries {
    namespace {
        constexpr u32 fdt_magic       = 0xd00dfeed;
        constexpr u32 fdt_min_size    = 40;
        constexpr u32 fdt_min_version = 17;

        // IEEE 1275 client interface argument block.  SLOF is a 32-bit
        // firmware, so every cell is a big-endian 32-bit word even on a
        // 64-bit client.
        constexpr u32 prom_args_words    = 8;
        constexpr u32 prom_args_capacity = 4 * (3 + prom_args_words);

        struct prom_args {
            u8 bytes[prom_args_capacity]{};
        };

        void store_be32(u8* destination, u32 value) {
            astia::core::be<u32> field{value};

            field.store(destination);
        }

        /// One IEEE 1275 client-interface call.  `service` names the OF
        /// method; `arguments`/`results` are the big-endian argument and
        /// return cells of the call.
        bool prom_call(u64 entry, const char* service, u32 nargs, u32 nret,
                       const u32* arguments, u32* results) {
            if (entry == 0 || service == nullptr || nargs > prom_args_words ||
                nret > prom_args_words)
                return false;

            prom_args args{};

            store_be32(args.bytes + 0, static_cast<u32>(reinterpret_cast<usz>(service)));
            store_be32(args.bytes + 4, nargs);
            store_be32(args.bytes + 8, nret);

            for (u32 index = 0; index < nargs; ++index) {
                store_be32(args.bytes + 12 + index * 4, arguments[index]);
            }

            using entry_function = void (*)(void*);
            const auto call = reinterpret_cast<entry_function>(static_cast<usz>(entry));

            call(&args);

            for (u32 index = 0; index < nret; ++index) {
                const u32 value =
                    astia::core::be<u32>::load(args.bytes + 12 + (nargs + index) * 4);

                if (results != nullptr)
                    results[index] = value;
            }

            return true;
        }

        bool fdt_header_valid(const u8* blob, u32 window) {
            if (blob == nullptr || window < fdt_min_size)
                return false;

            const u32 magic     = astia::core::be<u32>::load(blob);
            const u32 totalsize = astia::core::be<u32>::load(blob + 4);
            const u32 version   = astia::core::be<u32>::load(blob + 20);

            return magic == fdt_magic && totalsize >= fdt_min_size &&
                   totalsize <= window && version >= fdt_min_version;
        }

        /// Fetch the flattened tree through the OF client interface.  The
        /// "fdt-fetch" service takes (buffer, length) and returns 0 on
        /// success or -1 when the buffer is too small.
        bool fetch_through_client_interface(u64 entry, u8* buffer, u32 capacity,
                                            u32& size) {
            if (entry == 0 || buffer == nullptr || capacity == 0)
                return false;

            const u32 arguments[2] = {static_cast<u32>(reinterpret_cast<usz>(buffer)),
                                      capacity};
            u32       results[1]{0};

            if (!prom_call(entry, "fdt-fetch", 2, 1, arguments, results) ||
                results[0] != 0)
                return false;

            if (!fdt_header_valid(buffer, capacity))
                return false;

            size = astia::core::be<u32>::load(buffer + 4);

            return true;
        }
    } // namespace

    bool looks_like_fdt(const u8* blob, u32 window) {
        return fdt_header_valid(blob, window);
    }

    bool fetch_device_tree(const handoff& registers, u8* buffer, u32 capacity,
                           device_tree& tree) {
        if (registers.of_entry == 0 && registers.initrd_start == 0)
            return false;

        const auto* from_register =
            reinterpret_cast<const u8*>(static_cast<usz>(registers.initrd_start));

        if (from_register != nullptr && fdt_header_valid(from_register, 0x100000)) {
            tree.blob   = from_register;
            tree.size   = astia::core::be<u32>::load(from_register + 4);
            tree.source = dtb_source::handoff_register;

            return true;
        }

        u32 size = 0;

        if (!fetch_through_client_interface(registers.of_entry, buffer, capacity, size))
            return false;

        tree.blob   = buffer;
        tree.size   = size;
        tree.source = dtb_source::client_interface;

        return true;
    }

    bool instantiate_rtas(const handoff& registers, u8* buffer, u32 capacity,
                          u32 rtas_size, u64& base, u64& entry) {
        base  = 0;
        entry = 0;

        const u64 address = reinterpret_cast<usz>(buffer);

        if (registers.of_entry == 0 || buffer == nullptr || rtas_size == 0 ||
            rtas_size > capacity || address > 0xffffffffull)
            return false;

        const u32 path = static_cast<u32>(reinterpret_cast<usz>("/rtas"));
        u32       results[2]{};

        const u32 open_args[1] = {path};

        if (!prom_call(registers.of_entry, "open", 1, 1, open_args, results) ||
            results[0] == 0 || results[0] == 0xffffffffu)
            return false;

        const u32 instantiate_args[3] = {
            static_cast<u32>(reinterpret_cast<usz>("instantiate-rtas")), results[0],
            static_cast<u32>(address)};

        if (!prom_call(registers.of_entry, "call-method", 3, 2, instantiate_args,
                       results) ||
            results[0] != 0 || results[1] == 0)
            return false;

        base  = address;
        entry = results[1];

        return true;
    }
} // namespace astia::boot::pseries
