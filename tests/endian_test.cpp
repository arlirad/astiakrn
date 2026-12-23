#include <astia/core/endian.hpp>

#include "support/test.hpp"

ASTIA_TEST(endian_wire_encoding_and_decoding) {
    astia::u8 little[4]{};
    astia::u8 big[4]{};

    astia::core::le<astia::u32>(0x12345678u).store(little);
    astia::core::be<astia::u32>(0x12345678u).store(big);
    ASTIA_CHECK(little[0] == 0x78 && little[1] == 0x56 && little[2] == 0x34 &&
                little[3] == 0x12);
    ASTIA_CHECK(big[0] == 0x12 && big[1] == 0x34 && big[2] == 0x56 && big[3] == 0x78);
    ASTIA_CHECK(astia::core::le<astia::u32>::load(little) == 0x12345678u);
    ASTIA_CHECK(astia::core::be<astia::u32>::load(big) == 0x12345678u);
}

ASTIA_TEST(endian_unaligned_wire_load) {
    const astia::u8 bytes[] = {0xff, 0x78, 0x56, 0x34, 0x12, 0xee};

    ASTIA_CHECK(astia::core::le<astia::u32>::load(bytes + 1) == 0x12345678u);
}

ASTIA_TEST(native_wire_matches_the_host_byte_order) {
    const astia::u32 value = 0x12345678u;

    astia::u8 stored[4]{};

    astia::core::native<astia::u32>{value}.store(stored);

    const auto* raw = reinterpret_cast<const astia::u8*>(&value);

    for (astia::usz index = 0; index < sizeof value; ++index) {
        ASTIA_CHECK(stored[index] == raw[index]);
    }

    ASTIA_CHECK(astia::core::native<astia::u32>::load(stored) == value);
}

ASTIA_TEST(native_wire_volatile_access) {
    alignas(4) astia::u8 memory[4]{};
    auto* reg = reinterpret_cast<volatile astia::core::native<astia::u32>*>(memory);

    *reg = 0x11223344u;

    ASTIA_CHECK(*reg == 0x11223344u);

    const astia::u32 expected = 0x11223344u;
    const auto*      raw      = reinterpret_cast<const astia::u8*>(&expected);

    for (astia::usz index = 0; index < sizeof expected; ++index) {
        ASTIA_CHECK(memory[index] == raw[index]);
    }
}

ASTIA_TEST(endian_wire_storage_alignment) {
    // The MMIO forms reinterpret the storage as the wire type, so the
    // wrappers must carry that alignment instead of byte alignment.
    ASTIA_CHECK(alignof(astia::core::le<astia::u16>) == alignof(astia::u16));
    ASTIA_CHECK(alignof(astia::core::le<astia::u32>) == alignof(astia::u32));
    ASTIA_CHECK(alignof(astia::core::be<astia::u32>) == alignof(astia::u32));
    ASTIA_CHECK(alignof(astia::core::be<astia::u64>) == alignof(astia::u64));
    ASTIA_CHECK(alignof(astia::core::native<astia::u32>) == alignof(astia::u32));
    ASTIA_CHECK(alignof(astia::core::native<astia::u64>) == alignof(astia::u64));
}
