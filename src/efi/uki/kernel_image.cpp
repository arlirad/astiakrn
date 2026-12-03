#include "kernel_image.hpp"

namespace astia::uki {
    namespace {
        using u8  = unsigned char;
        using u16 = unsigned short;
        using u32 = unsigned int;
        using u64 = unsigned long long;

        constexpr u32 elf_program_load   = 1;
        constexpr u16 elf_machine_x86_64 = 62;

        struct elf64_header {
            u8  ident[16];
            u16 type;
            u16 machine;
            u32 version;
            u64 entry;
            u64 program_offset;
            u64 section_offset;
            u32 flags;
            u16 header_size;
            u16 program_entry_size;
            u16 program_count;
            u16 section_entry_size;
            u16 section_count;
            u16 section_names;
        };

        struct elf64_program_header {
            u32 type;
            u32 flags;
            u64 offset;
            u64 virtual_address;
            u64 physical_address;
            u64 file_size;
            u64 memory_size;
            u64 align;
        };

        static_assert(sizeof(elf64_header) == 64);
        static_assert(sizeof(elf64_program_header) == 56);

        bool range_within(u64 offset, u64 size, u64 limit) {
            return offset <= limit && size <= limit - offset;
        }

        bool range_is_representable(u64 base, u64 size) {
            return size <= ~u64{0} - base;
        }

        void read_program(const u8* table, u16 entry_size, u16 index,
                          elf64_program_header& program) {
            __builtin_memcpy(&program, table + static_cast<u64>(index) * entry_size,
                             sizeof(program));
        }
    } // namespace

    kernel_load_result load_kernel_image(const void* image, kernel_size image_size,
                                         const kernel_load_target& target) {
        kernel_load_result result;

        if (image == nullptr || target.range_usable == nullptr ||
            target.copy == nullptr || target.zero == nullptr ||
            image_size < sizeof(elf64_header))
            return result;

        const auto* bytes = static_cast<const kernel_byte*>(image);

        elf64_header header{};

        __builtin_memcpy(&header, bytes, sizeof(header));

        if (header.ident[0] != 0x7f || header.ident[1] != 'E' || header.ident[2] != 'L' ||
            header.ident[3] != 'F')
            return result;

        if (header.ident[4] != 2 || header.machine != elf_machine_x86_64 ||
            header.program_entry_size != sizeof(elf64_program_header) ||
            header.program_count == 0)
            return result;

        const u64 table_bytes =
            static_cast<u64>(header.program_count) * header.program_entry_size;

        if (!range_within(header.program_offset, table_bytes, image_size))
            return result;

        const u8* table = bytes + header.program_offset;

        kernel_address entry = 0;

        for (u16 index = 0; index < header.program_count; ++index) {
            elf64_program_header program{};

            read_program(table, header.program_entry_size, index, program);

            if (program.type != elf_program_load)
                continue;

            if (!range_within(program.offset, program.file_size, image_size) ||
                program.memory_size < program.file_size)
                return result;

            if (program.memory_size == 0)
                continue;

            if (!range_is_representable(program.physical_address, program.memory_size)) {
                result.rejected_address = program.physical_address;
                result.rejected_size    = program.memory_size;

                return result;
            }

            if (!target.range_usable(target.context, program.physical_address,
                                     program.memory_size)) {
                result.status           = kernel_image_result::unusable_range;
                result.rejected_address = program.physical_address;
                result.rejected_size    = program.memory_size;

                return result;
            }

            if (header.entry >= program.virtual_address &&
                header.entry - program.virtual_address < program.memory_size)
                entry =
                    program.physical_address + (header.entry - program.virtual_address);
        }

        if (entry == 0)
            return result;

        for (u16 index = 0; index < header.program_count; ++index) {
            elf64_program_header program{};

            read_program(table, header.program_entry_size, index, program);

            if (program.type != elf_program_load || program.memory_size == 0)
                continue;

            if (!range_within(program.offset, program.file_size, image_size))
                return result;

            if (program.file_size != 0)
                target.copy(target.context, program.physical_address,
                            bytes + program.offset, program.file_size);

            if (program.memory_size > program.file_size)
                target.zero(target.context, program.physical_address + program.file_size,
                            program.memory_size - program.file_size);
        }

        result.status = kernel_image_result::ok;
        result.entry  = entry;

        return result;
    }
} // namespace astia::uki
