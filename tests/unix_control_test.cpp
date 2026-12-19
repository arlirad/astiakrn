#include <astia/api/aio.h>
#include <astia/api/errno.h>

#include "aio_registry_test_support.hpp"
#include "proc.hpp"
#include "process.hpp"
#include "support/aio_test_file.hpp"
#include "support/test.hpp"
#include "unix_control.hpp"

using namespace astia;

namespace {
    namespace aio = astia::io::aio;

    constexpr u32 cmsg_header_bytes = sizeof(astia_cmsghdr);
    constexpr u32 cmsg_align        = sizeof(u64);

    constexpr u32 aligned(u32 value) {
        return (value + cmsg_align - 1) & ~(cmsg_align - 1);
    }

    constexpr u32 rights_control_bytes = aligned(cmsg_header_bytes + sizeof(i32));

    void write_rights(u8* buffer, i32 fd) {
        auto* header = reinterpret_cast<astia_cmsghdr*>(buffer);

        header->cmsg_len   = cmsg_header_bytes + sizeof(i32);
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type  = ASTIA_SCM_RIGHTS;

        __builtin_memcpy(buffer + cmsg_header_bytes, &fd, sizeof fd);
    }

    // The pre-fix ILP32 header: 32-bit cmsg_len and 4-byte alignment.
    struct legacy_cmsghdr {
        u32 cmsg_len;
        i32 cmsg_level;
        i32 cmsg_type;
    };

    constexpr u32 legacy_rights_bytes = sizeof(legacy_cmsghdr) + sizeof(i32);

    void write_legacy_rights(u8* buffer, u32 offset, u32 length, i32 level, i32 type) {
        legacy_cmsghdr header{length, level, type};

        __builtin_memcpy(buffer + offset, &header, sizeof header);
    }

    mm::shptr<fs::open_file> fake_file() {
        return aio_test::make_open_file(new aio_test::fake_file);
    }
} // namespace

ASTIA_TEST(unix_control_parses_one_descriptor) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    const i32 source = install_descriptor(fake_file());

    u8 control[rights_control_bytes]{};

    write_rights(control, source);

    mm::shptr<fs::unix_control> parsed;

    ASTIA_CHECK(fs::parse_unix_control(*proc::current_process(),
                                       span<const u8>(control, sizeof control),
                                       parsed) == 0);
    ASTIA_CHECK(parsed);
    ASTIA_CHECK(parsed && parsed->count == 1);
    ASTIA_CHECK(parsed && parsed->files[0].get() ==
                              proc::current_process()->descriptor(fd_t{source}).get());
}

ASTIA_TEST(unix_control_rejects_malformed_headers) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    const i32 source = install_descriptor(fake_file());

    u8 control[rights_control_bytes]{};

    write_rights(control, source);

    auto* header = reinterpret_cast<astia_cmsghdr*>(control);

    header->cmsg_len = cmsg_header_bytes - 1;

    mm::shptr<fs::unix_control> parsed;

    ASTIA_CHECK(fs::parse_unix_control(*proc::current_process(),
                                       span<const u8>(control, sizeof control),
                                       parsed) == -EINVAL);

    write_rights(control, source);

    header->cmsg_len = sizeof control + 1;

    ASTIA_CHECK(fs::parse_unix_control(*proc::current_process(),
                                       span<const u8>(control, sizeof control),
                                       parsed) == -EINVAL);

    write_rights(control, source);

    header->cmsg_level = 0x7fff;

    ASTIA_CHECK(fs::parse_unix_control(*proc::current_process(),
                                       span<const u8>(control, sizeof control),
                                       parsed) == -EINVAL);

    write_rights(control, source);

    header->cmsg_type = ASTIA_SCM_CREDENTIALS;

    ASTIA_CHECK(fs::parse_unix_control(*proc::current_process(),
                                       span<const u8>(control, sizeof control),
                                       parsed) == -EINVAL);
}

ASTIA_TEST(unix_control_detects_legacy_ilp32_header) {
    u8 control[32]{};

    write_legacy_rights(control, 0, legacy_rights_bytes, SOL_SOCKET, ASTIA_SCM_RIGHTS);

    ASTIA_CHECK(fs::is_legacy_ilp32_cmsg(span<const u8>(control, sizeof control), 0));

    // The same header after unrelated leading bytes is still detected.
    u8 shifted[40]{};

    write_legacy_rights(shifted, 8, legacy_rights_bytes, SOL_SOCKET, ASTIA_SCM_RIGHTS);

    ASTIA_CHECK(fs::is_legacy_ilp32_cmsg(span<const u8>(shifted, sizeof shifted), 8));

    // The native 64-bit header is never mistaken for the legacy layout.
    u8 native[rights_control_bytes]{};

    write_rights(native, 3);

    ASTIA_CHECK(!fs::is_legacy_ilp32_cmsg(span<const u8>(native, sizeof native), 0));
}

ASTIA_TEST(unix_control_rejects_malformed_legacy_headers) {
    u8 control[32]{};

    const span<const u8> bytes(control, sizeof control);

    // Wrong level.
    write_legacy_rights(control, 0, legacy_rights_bytes, 0x7fff, ASTIA_SCM_RIGHTS);
    ASTIA_CHECK(!fs::is_legacy_ilp32_cmsg(bytes, 0));

    // Wrong type.
    write_legacy_rights(control, 0, legacy_rights_bytes, SOL_SOCKET,
                        ASTIA_SCM_CREDENTIALS);
    ASTIA_CHECK(!fs::is_legacy_ilp32_cmsg(bytes, 0));

    // Length shorter than the header itself.
    write_legacy_rights(control, 0, sizeof(legacy_cmsghdr) - sizeof(i32), SOL_SOCKET,
                        ASTIA_SCM_RIGHTS);
    ASTIA_CHECK(!fs::is_legacy_ilp32_cmsg(bytes, 0));

    // Length past the end of the control bytes.
    write_legacy_rights(control, 0, sizeof control + sizeof(i32), SOL_SOCKET,
                        ASTIA_SCM_RIGHTS);
    ASTIA_CHECK(!fs::is_legacy_ilp32_cmsg(bytes, 0));

    // Length not a multiple of the 4-byte ILP32 alignment.
    write_legacy_rights(control, 0, legacy_rights_bytes + 2, SOL_SOCKET,
                        ASTIA_SCM_RIGHTS);
    ASTIA_CHECK(!fs::is_legacy_ilp32_cmsg(bytes, 0));

    // Too few bytes left for a header.
    ASTIA_CHECK(!fs::is_legacy_ilp32_cmsg(
        span<const u8>(control, sizeof(legacy_cmsghdr) - 1), 0));

    // Offset past the end.
    ASTIA_CHECK(!fs::is_legacy_ilp32_cmsg(bytes, sizeof control + 1));
}

ASTIA_TEST(unix_control_rejects_unknown_descriptor) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    u8 control[rights_control_bytes]{};

    write_rights(control, 99);

    mm::shptr<fs::unix_control> parsed;

    ASTIA_CHECK(fs::parse_unix_control(*proc::current_process(),
                                       span<const u8>(control, sizeof control),
                                       parsed) == -EBADF);
}

ASTIA_TEST(unix_control_build_installs_and_flags_cloexec) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto control = mm::share<fs::unix_control>();

    ASTIA_CHECK(control);

    control->count    = 1;
    control->files[0] = fake_file();

    u8 destination[fs::unix_control_max_bytes]{};

    u32 used      = 0;
    u32 msg_flags = 0;

    fs::unix_control_installation installation;

    ASTIA_CHECK(fs::build_unix_control(*proc::current_process(), *control,
                                       ASTIA_MSG_CMSG_CLOEXEC,
                                       span<u8>(destination, sizeof destination), used,
                                       msg_flags, installation) == 0);
    ASTIA_CHECK(msg_flags == 0);
    ASTIA_CHECK(used == rights_control_bytes);
    ASTIA_CHECK(installation.count == 1);

    auto* header = reinterpret_cast<astia_cmsghdr*>(destination);

    ASTIA_CHECK(header->cmsg_level == SOL_SOCKET);
    ASTIA_CHECK(header->cmsg_type == ASTIA_SCM_RIGHTS);

    i32 received = -1;

    __builtin_memcpy(&received, destination + cmsg_header_bytes, sizeof received);

    ASTIA_CHECK(received >= 3);
    ASTIA_CHECK(descriptor_present(received));

    if (received >= 3)
        ASTIA_CHECK((proc::current_process()->descriptor_flags(fd_t{received}) &
                     ASTIA_FD_CLOEXEC) != 0);
}

ASTIA_TEST(unix_control_build_reports_truncation_without_installing) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto control = mm::share<fs::unix_control>();

    ASTIA_CHECK(control);

    control->count    = 1;
    control->files[0] = fake_file();

    u8 destination[cmsg_header_bytes]{};

    u32 used      = 0;
    u32 msg_flags = 0;

    fs::unix_control_installation installation;

    ASTIA_CHECK(fs::build_unix_control(*proc::current_process(), *control, 0,
                                       span<u8>(destination, sizeof destination), used,
                                       msg_flags, installation) == 0);
    ASTIA_CHECK(used == 0);
    ASTIA_CHECK((msg_flags & ASTIA_MSG_CTRUNC) != 0);
    ASTIA_CHECK(installation.count == 0);

    for (i32 fd = 3; fd < static_cast<i32>(proc::max_process_fds); ++fd) {
        ASTIA_CHECK(!descriptor_present(fd));
    }
}

ASTIA_TEST(unix_control_build_rolls_back_on_descriptor_exhaustion) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    for (i32 fd = 3; fd < static_cast<i32>(proc::max_process_fds); ++fd) {
        ASTIA_CHECK(install_descriptor(fake_file()) >= 0);
    }

    const i32 free_fd = 4;

    clear_descriptor(free_fd);

    ASTIA_CHECK(!descriptor_present(free_fd));

    auto control = mm::share<fs::unix_control>();

    ASTIA_CHECK(control);

    control->count    = 2;
    control->files[0] = fake_file();
    control->files[1] = fake_file();

    u8 destination[fs::unix_control_max_bytes]{};

    u32 used      = 0;
    u32 msg_flags = 0;

    fs::unix_control_installation installation;

    ASTIA_CHECK(fs::build_unix_control(*proc::current_process(), *control, 0,
                                       span<u8>(destination, sizeof destination), used,
                                       msg_flags, installation) == -EMFILE);
    ASTIA_CHECK(used == 0);
    ASTIA_CHECK(!descriptor_present(free_fd));
    ASTIA_CHECK(installation.count == 0);
}
