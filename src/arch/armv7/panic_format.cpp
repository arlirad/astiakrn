#include "panic_format.hpp"

#include "../../dbg/record.hpp"

namespace astia::arch::armv7 {
    namespace {
        void footer(dbg::sink_fn sink, void* context, dbg::record& line) {
            sink(context, line.text, line.length);
            line.clear();
        }

        void add_r_name(dbg::record& line, u32 index) {
            char name[5]{};

            name[0] = 'r';

            if (index >= 10) {
                name[1] = static_cast<char>('0' + index / 10);
                name[2] = static_cast<char>('0' + index % 10);
                name[3] = ':';
            }
            else {
                name[1] = static_cast<char>('0' + index);
                name[2] = ':';
            }

            line.add_padded(name, 3);
            line.add(' ');
        }

        void row(dbg::record& line, dbg::sink_fn sink, void* context,
                 const exception_frame& frame, u32 first, u32 count) {
            line.add("[PANIC]  ");

            for (u32 slot = 0; slot < 4; ++slot) {
                const u32 index = first + slot;

                if (slot < count) {
                    add_r_name(line, index);
                    line.add_hex_padded(frame.r[index], 8);
                }
                else {
                    line.add_padded("", 3);
                    line.add_padded("", 10);
                }

                if (slot != 3)
                    line.add("  ");
            }

            footer(sink, context, line);
        }
    } // namespace

    void format_panic_registers(const exception_frame& frame, u32 interrupted_sp,
                                u32 ttbr0, u32 vector_kind, dbg::sink_fn sink,
                                void* context) {
        dbg::record line{};

        line.add("[PANIC] fault vector-kind=");
        line.add_dec(vector_kind);
        line.add(" pc=");
        line.add_hex_padded(frame.pc, 8);
        line.add(" cpsr=");
        line.add_hex_padded(frame.cpsr, 8);
        footer(sink, context, line);

        line.add("[PANIC] registers:");
        footer(sink, context, line);

        for (u32 first = 0; first < exception_frame_gpr_count; first += 4) {
            const u32 remaining = exception_frame_gpr_count - first;

            row(line, sink, context, frame, first, remaining < 4 ? remaining : 4);
        }

        line.add("[PANIC]  ");
        line.add_padded("sp:", 3);
        line.add(' ');
        line.add_hex_padded(interrupted_sp, 8);
        line.add("  ");
        line.add_padded("lr:", 3);
        line.add(' ');
        line.add_hex_padded(frame.lr, 8);
        line.add("  ");
        line.add_padded("usp:", 4);
        line.add(' ');
        line.add_hex_padded(frame.usr_sp, 8);
        footer(sink, context, line);

        line.add("[PANIC]  ");
        line.add_padded("ulr:", 4);
        line.add(' ');
        line.add_hex_padded(frame.usr_lr, 8);
        line.add("  ");
        line.add_padded("ttbr0:", 6);
        line.add(' ');
        line.add_hex_padded(ttbr0, 8);
        footer(sink, context, line);
    }
} // namespace astia::arch::armv7

namespace astia::arch {
    const char* panic_arch_name() {
        return "armv7";
    }

    u64 panic_address_space_root() {
        u32 value = 0;

        __asm__ volatile("mrc p15, 0, %0, c2, c0, 0" : "=r"(value));

        return value;
    }

    void panic_report_registers(dbg::sink_fn sink, void* context, const void* frame) {
        if (frame == nullptr)
            return;

        const auto& value = *static_cast<const armv7::exception_frame*>(frame);

        armv7::format_panic_registers(value, value.usr_sp,
                                      static_cast<u32>(panic_address_space_root()), 0,
                                      sink, context);
    }
} // namespace astia::arch
