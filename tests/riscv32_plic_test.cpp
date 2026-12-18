#include "../src/arch/riscv32/plic.hpp"
#include "arena.hpp"
#include "support/test.hpp"

// PLIC routing for claimed source lines: the boot stage initializes the UART
// line only, so a driver that registers its IRQ must get priority + enable
// programmed for the S-mode context, or its handler is never delivered.
namespace {
    using namespace astia;
    namespace plic = astia::arch::riscv32::plic;

    constexpr u32 priority_base = 0x000000;
    constexpr u32 enable_base   = 0x002000;
    constexpr u32 enable_stride = 0x80;
    constexpr u32 context       = 1;

    ASTIA_TEST(riscv32_plic_routes_a_claimed_line) {
        astia_test::map_arena();

        auto* words =
            reinterpret_cast<volatile u32*>(static_cast<usz>(astia_test::arena_base));

        plic::set_route(static_cast<u32>(astia_test::arena_base), context);

        const u32 enable_word = (enable_base + context * enable_stride) / sizeof(u32);

        words[enable_word] = 0;

        plic::route_irq(32);

        // Priority one for the source, and its bit set in the context's
        // enable word (32 is the first bit of the second word).
        ASTIA_CHECK(words[(priority_base + 32 * 4) / sizeof(u32)] == 1);
        ASTIA_CHECK(words[enable_word] == 0);     // first word untouched
        ASTIA_CHECK(words[enable_word + 1] == 1); // irq 32 -> bit 0

        plic::route_irq(33);

        ASTIA_CHECK(words[enable_word + 1] == 3); // bit 1 added
    }

    ASTIA_TEST(riscv32_plic_routing_is_inert_before_the_route) {
        astia_test::map_arena();

        auto* words =
            reinterpret_cast<volatile u32*>(static_cast<usz>(astia_test::arena_base));

        // A fresh route of 0 (the static initial state) ignores the line.
        plic::set_route(0, context);

        const u32 enable_word = (enable_base + context * enable_stride) / sizeof(u32);

        words[enable_word] = 0;

        plic::route_irq(32);

        ASTIA_CHECK(words[enable_word] == 0);
    }
} // namespace
