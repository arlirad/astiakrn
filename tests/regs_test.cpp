#include <astia/hw/regs.hpp>

#include <cassert>
#include <cstdint>

namespace {
    struct fake_pio {
        inline static std::uint32_t value = 0;

        static std::uint8_t read8(std::uint16_t) {
            return static_cast<std::uint8_t>(value);
        }

        static std::uint16_t read16(std::uint16_t) {
            return static_cast<std::uint16_t>(value);
        }

        static std::uint32_t read32(std::uint16_t) {
            return value;
        }

        static void write8(std::uint16_t, std::uint8_t next) {
            value = next;
        }

        static void write16(std::uint16_t, std::uint16_t next) {
            value = next;
        }

        static void write32(std::uint16_t, std::uint32_t next) {
            value = next;
        }
    };

    /// Backend whose value only becomes visible after a few polls, so the
    /// retry contract of the polled waits is observable.
    struct retry_pio {
        inline static std::uint32_t value      = 0;
        inline static int           reads_left = 0;

        static std::uint8_t read8(std::uint16_t) {
            if (reads_left > 0) {
                --reads_left;

                return 0;
            }

            return static_cast<std::uint8_t>(value);
        }

        static std::uint16_t read16(std::uint16_t port) {
            return read8(port);
        }

        static std::uint32_t read32(std::uint16_t port) {
            return read8(port);
        }

        static void write8(std::uint16_t, std::uint8_t) {}

        static void write16(std::uint16_t, std::uint16_t) {}

        static void write32(std::uint16_t, std::uint32_t) {}
    };
}

namespace {
    using command_bits = astia::hw::bits<astia::u8>;
    using fifo         = astia::hw::field<8, 2, astia::u32>;
    using upper        = astia::hw::field<12, 4, astia::u32>;

    constexpr command_bits reset{1u << 4};
    constexpr command_bits receive{1u << 3};

    static_assert(static_cast<astia::u8>(reset | receive) == 0x18);
    static_assert(static_cast<astia::u8>((reset | receive) & receive) == 0x08);

    static_assert(fifo::mask == 0x300);
    static_assert(fifo{3} == 0x300);
    static_assert(fifo::get(0x1234) == 0x2);
    static_assert(fifo::update(0x1234, 1) == 0x1134);
    static_assert(fifo{1}.update(0x1234) == 0x1134);
    static_assert(astia::hw::field<0, 32, astia::u32>::mask == 0xffffffffu);
} // namespace

int main() {
    alignas(4) std::uint8_t memory[8]{};
    astia::hw::regs         mmio{memory};

    mmio.at<std::uint32_t>(0) = 0x12345678;

    assert(mmio.at<std::uint32_t>(0) == 0x12345678);
    assert(mmio.base() == memory);

    astia::hw::ports<std::uint16_t, fake_pio> pio{0x3f8};

    pio[2] = 0xabcd;

    assert(static_cast<std::uint16_t>(pio[2]) == 0xabcd);

    fifo threshold{2};

    assert(threshold == 0x200);
    assert(threshold.get(0x1234) == 0x2);

    threshold = fifo{1};

    assert(threshold == 0x100);

    alignas(4) std::uint8_t word[4]{0x34, 0x12, 0x00, 0x00};

    constexpr astia::hw::reg<0, astia::core::le<astia::u32>> word_reg{};
    astia::hw::regs                                          window{word};

    window.ref(word_reg) << fifo{1};

    assert(window.ref(word_reg) == 0x1134u);

    window.ref(word_reg) << fifo{2} << upper{5};

    assert(window.ref(word_reg) == 0x5234u);

    window.ref(word_reg) << fifo{1} << upper{3};

    assert(window.ref(word_reg) == 0x3134u);

    // Polled register waits: the condition is re-read every iteration, and a
    // condition that never holds returns false once the limit expires.
    window.ref(word_reg) = 0x20u;

    assert(window.ref(word_reg).wait_for(0x20u, 0x20u, 4));
    assert(window.ref(word_reg).wait_for(0x30u, 0x30u, 4) == false);
    assert(window.ref(word_reg).wait_while(0x10u, 4));
    assert(window.ref(word_reg).wait_while(0x20u, 4) == false);

    fake_pio::value = 0x20;

    assert(pio[5].wait_for(0x20, 0x20, 4));

    fake_pio::value = 0x00;

    assert(pio[5].wait_while(0x20, 4));
    assert(pio[5].wait_for(0x20, 0x20, 4) == false);

    // The wait retries until the register changes, and stops at the budget.
    astia::hw::ports<std::uint16_t, retry_pio> retrying{0};

    retry_pio::value      = 0x40;
    retry_pio::reads_left = 2;

    assert(retrying[0].wait_for(0x40, 0x40, 4));
    assert(retry_pio::reads_left == 0);

    retry_pio::reads_left = 10;

    assert(retrying[0].wait_for(0x40, 0x40, 4) == false);
    assert(retry_pio::reads_left == 6);

    // Edge semantics: an empty budget never reads, an empty mask holds.
    retry_pio::reads_left = 1;

    assert(retrying[0].wait_for(0x40, 0x40, 0) == false);
    assert(retry_pio::reads_left == 1);
    assert(retrying[0].wait_for(0x00, 0x00, 1));

    // native<T> is a valid wire: same register block, no byte swap.
    constexpr astia::hw::reg<0, astia::core::native<astia::u32>> native_reg{};

    window.ref(native_reg) = 0x1234u;

    assert(window.ref(native_reg) == 0x1234u);

    return 0;
}
