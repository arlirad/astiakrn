#include "srmmu_access.hpp"
#include "test.hpp"

// The SRMMU does not have a single "user" bit: user mode is denied by the
// access field as a whole, and its remaining bits are interpreted differently
// for user and supervisor accesses.  These tests pin the access encodings the
// identity map and the page map install against QEMU's SRMMU permission
// tables, so a kernel mapping can never silently become reachable from user
// mode.

namespace {
    using namespace astia;
    using astia::arch::page_flags;
    namespace sparc = astia::arch::sparc;

    // QEMU's SRMMU access_table (target/sparc/mmu_helper.c), restricted to the
    // six access kinds a CPU can issue.  A zero entry is allowed; 8 is an
    // access error and 12 a privilege violation.
    //   row 0 user load,       1 supervisor load,
    //   row 2 user fetch,      3 supervisor fetch,
    //   row 4 user store,      5 supervisor store.
    constexpr int qemu_access_table[6][8] = {
        {0, 0, 0, 0, 8, 0, 12, 12}, {0, 0, 0, 0, 8, 0, 0, 0},
        {8, 8, 0, 0, 0, 8, 12, 12}, {8, 8, 0, 0, 0, 8, 0, 0},
        {8, 0, 8, 0, 8, 8, 12, 12}, {8, 0, 8, 0, 8, 0, 8, 0},
    };

    constexpr int user_load        = 0;
    constexpr int supervisor_load  = 1;
    constexpr int user_fetch       = 2;
    constexpr int supervisor_fetch = 3;
    constexpr int user_store       = 4;
    constexpr int supervisor_store = 5;

    constexpr bool qemu_allows(int row, u32 access) {
        return qemu_access_table[row][access] == 0;
    }

    void check_user_denied(u32 access) {
        ASTIA_CHECK(!sparc::user_accessible(access));
        ASTIA_CHECK(!qemu_allows(user_load, access));
        ASTIA_CHECK(!qemu_allows(user_fetch, access));
        ASTIA_CHECK(!qemu_allows(user_store, access));
    }
} // namespace

ASTIA_TEST(sparc_user_mapping_stays_user_accessible) {
    constexpr u32 access =
        sparc::access_for(page_flags::present | page_flags::writable | page_flags::user);

    ASTIA_CHECK(sparc::user_accessible(access));
    ASTIA_CHECK(qemu_allows(user_load, access));
    ASTIA_CHECK(qemu_allows(user_fetch, access));
    ASTIA_CHECK(qemu_allows(user_store, access));
}

ASTIA_TEST(sparc_kernel_ram_mapping_denies_user) {
    // The identity map encodes RAM with the supervisor read/write/execute
    // access field.
    constexpr u32 access = sparc::access_supervisor_read_write_execute;

    check_user_denied(access);

    // The supervisor keeps read/write/execute, so the kernel can run from and
    // write to the RAM it identity-maps.
    ASTIA_CHECK(qemu_allows(supervisor_load, access));
    ASTIA_CHECK(qemu_allows(supervisor_fetch, access));
    ASTIA_CHECK(qemu_allows(supervisor_store, access));
}

ASTIA_TEST(sparc_kernel_mmio_mapping_denies_user) {
    // The identity map's device window is writable, so it uses the same
    // ACC=7: no encoding gives supervisor read/write without execute while
    // also denying user mode.
    constexpr u32 access = sparc::access_for(page_flags::present | page_flags::writable |
                                             page_flags::cache_disable);

    ASTIA_CHECK(access == sparc::access_supervisor_read_write_execute);
    check_user_denied(access);
    ASTIA_CHECK(qemu_allows(supervisor_load, access));
    ASTIA_CHECK(qemu_allows(supervisor_store, access));
}

ASTIA_TEST(sparc_no_read_alone_does_not_deny_user) {
    // ACC=5 sets no-read but QEMU (and the SPARC V8 access table) still
    // permits a user load, so it is not safe for kernel-only memory.
    constexpr u32 access = sparc::access_no_read | sparc::access_write;

    ASTIA_CHECK(sparc::user_accessible(access));
    ASTIA_CHECK(qemu_allows(user_load, access));
    ASTIA_CHECK(!qemu_allows(user_store, access));
    ASTIA_CHECK(qemu_allows(supervisor_load, access));
    ASTIA_CHECK(qemu_allows(supervisor_store, access));
}

ASTIA_TEST(sparc_read_only_supervisor_encoding_cannot_write) {
    // ACC=6 denies user access, but it is read/execute-only for the
    // supervisor: QEMU faults a supervisor store.  It cannot map writable
    // kernel memory - the reason the identity map uses ACC=7.
    constexpr u32 access = sparc::access_supervisor_read_execute;

    check_user_denied(access);
    ASTIA_CHECK(qemu_allows(supervisor_load, access));
    ASTIA_CHECK(qemu_allows(supervisor_fetch, access));
    ASTIA_CHECK(!qemu_allows(supervisor_store, access));
}

ASTIA_TEST(sparc_page_map_kernel_flags_deny_user) {
    // A heap page: present, writable, non-executable, no user flag.
    constexpr u32 heap = sparc::access_for(page_flags::present | page_flags::writable |
                                           page_flags::no_execute);

    check_user_denied(heap);
    ASTIA_CHECK(qemu_allows(supervisor_load, heap));
    ASTIA_CHECK(qemu_allows(supervisor_store, heap));

    // A read-only kernel page keeps supervisor read/execute without write.
    constexpr u32 read_only = sparc::access_for(page_flags::present);

    check_user_denied(read_only);
    ASTIA_CHECK(qemu_allows(supervisor_load, read_only));
    ASTIA_CHECK(!qemu_allows(supervisor_store, read_only));
}
