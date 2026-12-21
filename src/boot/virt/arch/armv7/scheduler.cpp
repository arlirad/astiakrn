#include "scheduler.hpp"

#include "board.hpp"
#include "context.hpp"
#include "pl011.hpp"
#include "vfp.hpp"

namespace astia::boot::armv7::virt::sched {
    namespace {
        using namespace astia::plat::armv7_virt;
        using astia::arch::armv7::context;
        using astia::arch::armv7::context_prepare;

        constexpr u32 rounds      = 3;
        constexpr u32 stack_words = 1024;

        pl011_uart console{pl011_base};

        context boot_context;
        context context_a;
        context context_b;

        alignas(8) u32 stack_a[stack_words];
        alignas(8) u32 stack_b[stack_words];

        u32 count_a = 0;
        u32 count_b = 0;

        // Times a thread found its pinned VFP file clobbered after a switch.
        u32 vfp_bad_a = 0;
        u32 vfp_bad_b = 0;

        [[noreturn]] void entry_a(void*) {
            const vfp::file pinned = vfp::scheduler_value(0);

            vfp::load(pinned);

            while (true) {
                ++count_a;

                console.write("sched: A run=0x");
                console.write_hex(count_a, 8);
                console.write_line("");

                // A always hands over to B; B decides when the ping-pong ends.
                astia::arch::armv7::armv7_context_switch(&context_a, &context_b);

                // B ran with a different file in d0/d8/d16.  If the switch
                // did not restore ours, the compare fails here.
                if (!vfp::matches(pinned))
                    ++vfp_bad_a;

                vfp::load(pinned);
            }
        }

        [[noreturn]] void entry_b(void*) {
            const vfp::file pinned = vfp::scheduler_value(1);

            vfp::load(pinned);

            while (true) {
                ++count_b;

                console.write("sched: B run=0x");
                console.write_hex(count_b, 8);
                console.write_line("");

                if (count_b < rounds) {
                    astia::arch::armv7::armv7_context_switch(&context_b, &context_a);

                    if (!vfp::matches(pinned))
                        ++vfp_bad_b;

                    vfp::load(pinned);
                }
                else {
                    console.write_line("sched: B done");
                    astia::arch::armv7::armv7_context_switch(&context_b, &boot_context);
                }
            }
        }
    } // namespace

    void run() {
        console.initialize(static_cast<u32>(pl011_clock));

        if (!context_prepare(context_a, stack_a + stack_words, entry_a, nullptr) ||
            !context_prepare(context_b, stack_b + stack_words, entry_b, nullptr)) {
            console.write_line("sched: prepare failed");

            return;
        }

        console.write_line("ASTIA ARMV7 VIRT BOOT: SCHEDULER ARMED");

        astia::arch::armv7::armv7_context_switch(&boot_context, &context_a);

        console.write("sched: vfp clobber a=0x");
        console.write_hex(vfp_bad_a, 8);
        console.write(" b=0x");
        console.write_hex(vfp_bad_b, 8);
        console.write_line("");

        if (vfp_bad_a == 0 && vfp_bad_b == 0)
            console.write_line("vfp: switch ok");
        else
            console.write_line("vfp: switch FAIL");
    }

    u32 runs_a() {
        return count_a;
    }

    u32 runs_b() {
        return count_b;
    }
} // namespace astia::boot::armv7::virt::sched
