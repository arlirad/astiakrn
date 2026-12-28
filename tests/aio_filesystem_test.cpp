#include "aio_registry_test_support.hpp"
#include "support/aio_test_file.hpp"
#include "support/test.hpp"

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif
#ifdef RENAME_WHITEOUT
#undef RENAME_WHITEOUT
#endif

#include <astia/api/aio.h>

#include <fs/events.hpp>
#include <io/aio/dispatch.hpp>
#include <io/aio/registry.hpp>
#include <io/aio/ring.hpp>

using namespace astia;

namespace {
    namespace aio = astia::io::aio;

    astia_sqe sqe_for(u32 op, i32 fd = -1) {
        astia_sqe sqe{};

        sqe.op = op;
        sqe.fd = fd;

        return sqe;
    }

    i32 submit_readdir(i32 fd, astia_dirent* out, u64 index) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_READDIR, fd);

        sqe.offset   = index;
        sqe.address  = reinterpret_cast<u64>(out);
        sqe.op_flags = ASTIA_AIO_READDIR_FD;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_openat(char* path, u32 flags, u32 mode = 0) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_OPENAT);

        sqe.address  = reinterpret_cast<u64>(path);
        sqe.op_flags = flags;
        sqe.aux      = mode;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_ioctl(i32 fd, u64 request, void* arg, u32 length) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_IOCTL, fd);

        sqe.offset  = request;
        sqe.address = reinterpret_cast<u64>(arg);
        sqe.length  = length;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    constexpr u64 module_ioctl_request         = 0xCAFE6400u;
    constexpr u64 module_ioctl_default_request = 0xCAFE6401u;
    constexpr u64 module_ioctl_unknown         = 0xCAFEBEEFu;

    struct module_ioctl_payload {
        u32 input;
        u32 output;
        u64 input_pointer;
        u64 output_pointer;
    };

    class module_ioctl_file final : public astia::fs::file, public astia::fs::ioctlable {
        public:
        astia::optional<astia::fs::ioctlable&> as_ioctlable() override {
            return *this;
        }

        astia::core::task<astia::i64> ioctl(astia::u64, void*, astia::usz,
                                            astia::core::cltoken) override {
            co_return -ENOSYS;
        }

        bool ioctl_layout(astia::u64               request,
                          astia::fs::ioctl_layout& layout) const override {
            if (request != module_ioctl_request)
                return false;

            layout.size   = sizeof(module_ioctl_payload);
            layout.input  = true;
            layout.output = true;

            return true;
        }

        astia::core::task<astia::i64>
        ioctl_with_user(astia::u64 request, void* argp, astia::usz size,
                        astia::fs::ioctl_user_access& access,
                        astia::core::cltoken) override {
            if (request != module_ioctl_request || size != sizeof(module_ioctl_payload))
                co_return -EINVAL;

            auto* payload = static_cast<module_ioctl_payload*>(argp);

            astia::u32 nested = 0;
            if (!access.copy_in(payload->input_pointer, &nested, sizeof nested))
                co_return -EFAULT;

            payload->output = payload->input + nested;

            const astia::u32 reply = payload->output + 1;
            if (!access.copy_out(payload->output_pointer, &reply, sizeof reply))
                co_return -EFAULT;

            co_return 0;
        }
    };

    class module_default_ioctl_file final : public astia::fs::file,
                                            public astia::fs::ioctlable {
        public:
        astia::optional<astia::fs::ioctlable&> as_ioctlable() override {
            return *this;
        }

        astia::core::task<astia::i64> ioctl(astia::u64 request, void* argp,
                                            astia::usz size,
                                            astia::core::cltoken) override {
            if (request == module_ioctl_default_request &&
                size == sizeof(module_ioctl_payload)) {
                auto* payload = static_cast<module_ioctl_payload*>(argp);

                payload->output = payload->input + 100;

                co_return 77;
            }

            co_return -ENOSYS;
        }

        bool ioctl_layout(astia::u64               request,
                          astia::fs::ioctl_layout& layout) const override {
            if (request != module_ioctl_default_request)
                return false;

            layout.size   = sizeof(module_ioctl_payload);
            layout.input  = true;
            layout.output = true;

            return true;
        }
    };

    i32 submit_data(u32 op, i32 fd, void* buffer, u32 length) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(op, fd);

        sqe.address = reinterpret_cast<u64>(buffer);
        sqe.length  = length;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_ftruncate(i32 fd, u64 length) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_FTRUNCATE, fd);

        sqe.offset = length;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_linkat(char* old_path, char* new_path, u32 flags = 0) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_LINKAT);

        sqe.address  = reinterpret_cast<u64>(old_path);
        sqe.offset   = reinterpret_cast<u64>(new_path);
        sqe.op_flags = flags;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_statx(char* path, i32 dirfd, u32 op_flags, astia_stat* out) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_STATX, dirfd);

        sqe.address  = reinterpret_cast<u64>(path);
        sqe.offset   = reinterpret_cast<u64>(out);
        sqe.length   = sizeof(astia_stat);
        sqe.op_flags = op_flags;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_unlinkat(char* path, u32 flags = 0) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_UNLINKAT);

        sqe.address  = reinterpret_cast<u64>(path);
        sqe.op_flags = flags;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_renameat(char* old_path, char* new_path) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_RENAMEAT);

        sqe.address = reinterpret_cast<u64>(old_path);
        sqe.offset  = reinterpret_cast<u64>(new_path);
        sqe.length  = 0;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_mkdirat(char* path, u32 mode) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_MKDIRAT);

        sqe.address = reinterpret_cast<u64>(path);
        sqe.aux     = mode;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_mkfifo(char* path, u32 mode) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_MKFIFO);

        sqe.address = reinterpret_cast<u64>(path);
        sqe.aux     = mode;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_symlinkat(char* target, char* path) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_SYMLINKAT);

        sqe.address = reinterpret_cast<u64>(target);
        sqe.offset  = reinterpret_cast<u64>(path);

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_readlinkat(char* path, char* buffer, u32 capacity) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_READLINKAT);

        sqe.address = reinterpret_cast<u64>(path);
        sqe.offset  = reinterpret_cast<u64>(buffer);
        sqe.length  = capacity;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_utimensat(char* path) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_UTIMENSAT);

        sqe.address = reinterpret_cast<u64>(path);

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_readdir_path(char* path, u64 index, astia_dirent* out) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_READDIR, static_cast<i32>(index));

        sqe.address = reinterpret_cast<u64>(out);
        sqe.offset  = reinterpret_cast<u64>(path);
        sqe.length  = sizeof *out;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_chown_path(char* path, u32 owner, u64 group, u32 flags = 0) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_CHOWN);

        sqe.address  = reinterpret_cast<u64>(path);
        sqe.aux      = owner;
        sqe.offset   = group;
        sqe.op_flags = flags;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_fchown(i32 fd, u32 owner, u64 group) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_CHOWN, fd);

        sqe.aux    = owner;
        sqe.offset = group;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_chmod_path(char* path, u32 mode) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_CHMOD);

        sqe.address = reinterpret_cast<u64>(path);
        sqe.aux     = mode;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_fchmod(i32 fd, u32 mode) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_CHMOD, fd);

        sqe.aux = mode;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    i32 submit_utimensat_times(char* path, i32 dirfd, const astia_timespec* times,
                               u32 flags) {
        using namespace aio::test_support;

        cq_capture           capture;
        aio::ring::ring_slot slot{};
        astia_sqe            sqe = sqe_for(OP_UTIMENSAT, dirfd);

        sqe.address  = reinterpret_cast<u64>(path);
        sqe.offset   = reinterpret_cast<u64>(times);
        sqe.op_flags = flags;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(0);
    }

    void set_directory(const char* path, u16 permissions, uid_t owner, gid_t group) {
        using namespace aio::test_support;

        set_node_mode(path, fs::file_mode(fs::file_type::directory,
                                          fs::file_permissions(permissions)));
        set_node_owner(path, owner, group);
    }

    void set_file(const char* path, u16 permissions, uid_t owner, gid_t group) {
        using namespace aio::test_support;

        set_node_mode(path, fs::file_mode(fs::file_type::regular,
                                          fs::file_permissions(permissions)));
        set_node_owner(path, owner, group);
    }

    mm::shptr<fs::open_file> path_only_directory(const char* path) {
        return mm::share<fs::open_file>(
            path,
            fs::file_mode(fs::file_type::directory, fs::default_directory_permissions));
    }

    void restore_credentials() {
        aio::test_support::set_process_credentials(uid_t{0}, gid_t{0});
    }

    bool swap_armed       = false;
    bool chown_swap_armed = false;
    bool chmod_swap_armed = false;

    bool same_text(const char* left, const char* right) {
        while (*left != '\0' && *left == *right) {
            ++left;
            ++right;
        }

        return *left == *right;
    }

    void make_tmp_path(char* buffer, usz length, char fill = 'a') {
        constexpr char prefix[] = "/tmp/";

        usz at = 0;

        for (; prefix[at] != '\0' && at < length; ++at) {
            buffer[at] = prefix[at];
        }

        while (at < length) {
            buffer[at++] = fill;
        }

        buffer[length] = '\0';
    }

    void expect_path_handlers_reject(char* path) {
        char target[] = "t";

        ASTIA_CHECK(submit_openat(path, 0) == -ENAMETOOLONG);
        ASTIA_CHECK(submit_chmod_path(path, 0644) == -ENAMETOOLONG);
        ASTIA_CHECK(submit_chown_path(path, 0, 0) == -ENAMETOOLONG);
        ASTIA_CHECK(submit_utimensat(path) == -ENAMETOOLONG);
        ASTIA_CHECK(submit_mkdirat(path, 0755) == -ENAMETOOLONG);
        ASTIA_CHECK(submit_mkfifo(path, 0010644u) == -ENAMETOOLONG);
        ASTIA_CHECK(submit_unlinkat(path) == -ENAMETOOLONG);
        ASTIA_CHECK(submit_renameat(path, path) == -ENAMETOOLONG);
        ASTIA_CHECK(submit_linkat(path, path) == -ENAMETOOLONG);
        ASTIA_CHECK(submit_symlinkat(target, path) == -ENAMETOOLONG);

        astia_stat stat_out{};

        ASTIA_CHECK(submit_statx(path, AT_FDCWD, 0, &stat_out) == -ENAMETOOLONG);

        astia_dirent entry{};

        ASTIA_CHECK(submit_readdir_path(path, 0, &entry) == -ENAMETOOLONG);
    }

    core::hook::outcome swap_open_target(const char* path) {
        if (!swap_armed || path == nullptr || !same_text(path, "/tmp/slot"))
            return core::hook::outcome::pass;

        swap_armed = false;

        aio::test_support::set_node_identity(path, 7, 99);

        auto* substituted = new aio_test::fake_file;

        substituted->inode_value = 99;

        aio::test_support::set_open_file(aio_test::make_open_file(substituted));

        return core::hook::outcome::pass;
    }

    bool unlink_swap_armed = false;

    core::hook::outcome swap_unlink_target(const char* path) {
        if (!unlink_swap_armed || path == nullptr ||
            !same_text(path, "/tmp/shared/victim"))
            return core::hook::outcome::pass;

        unlink_swap_armed = false;

        aio::test_support::set_node_identity(path, 7, 99);

        return core::hook::outcome::pass;
    }

    bool rename_swap_armed = false;

    core::hook::outcome swap_rename_source(const char* path) {
        if (!rename_swap_armed || path == nullptr || !same_text(path, "/tmp/src/victim"))
            return core::hook::outcome::pass;

        rename_swap_armed = false;

        aio::test_support::set_node_identity(path, 7, 99);

        return core::hook::outcome::pass;
    }

    core::hook::outcome swap_chown_target(const char* path) {
        if (!chown_swap_armed || path == nullptr || !same_text(path, "/tmp/slot"))
            return core::hook::outcome::pass;

        chown_swap_armed = false;

        aio::test_support::set_node_owner(path, uid_t{0}, gid_t{0});
        aio::test_support::set_node_identity(path, 7, 99);

        return core::hook::outcome::pass;
    }

    core::hook::outcome swap_chmod_target(const char* path) {
        if (!chmod_swap_armed || path == nullptr || !same_text(path, "/tmp/slot"))
            return core::hook::outcome::pass;

        chmod_swap_armed = false;

        aio::test_support::set_node_owner(path, uid_t{0}, gid_t{0});
        aio::test_support::set_node_identity(path, 7, 99);
        aio::test_support::set_node_mode(
            path, fs::file_mode(fs::file_type::regular, fs::file_permissions(0777)));

        return core::hook::outcome::pass;
    }

    bool mkdir_swap_armed = false;

    core::hook::outcome swap_mkdir_target(const char* path) {
        if (!mkdir_swap_armed || path == nullptr || !same_text(path, "/shared/slot"))
            return core::hook::outcome::pass;

        mkdir_swap_armed = false;

        aio::test_support::set_node_mode(
            path, fs::file_mode(fs::file_type::symlink, fs::default_symlink_permissions));
        aio::test_support::set_node_owner(path, uid_t{4096}, gid_t{4242});

        return core::hook::outcome::pass;
    }

    bool mkfifo_swap_armed = false;

    core::hook::outcome swap_mkfifo_target(const char* path) {
        if (!mkfifo_swap_armed || path == nullptr ||
            !same_text(path, "/shared/fifo-slot"))
            return core::hook::outcome::pass;

        mkfifo_swap_armed = false;

        aio::test_support::set_node_mode(
            path, fs::file_mode(fs::file_type::symlink, fs::default_symlink_permissions));
        aio::test_support::set_node_owner(path, uid_t{4096}, gid_t{4242});

        return core::hook::outcome::pass;
    }

    bool symlink_swap_armed = false;

    core::hook::outcome swap_symlink_target(const char* path) {
        if (!symlink_swap_armed || path == nullptr ||
            !same_text(path, "/shared/symlink-slot"))
            return core::hook::outcome::pass;

        symlink_swap_armed = false;

        aio::test_support::set_node_mode(
            path, fs::file_mode(fs::file_type::symlink, fs::default_symlink_permissions));
        aio::test_support::set_node_owner(path, uid_t{4096}, gid_t{4242});

        return core::hook::outcome::pass;
    }

    void check_device_access_mode(astia::fs::file_type type) {
        using namespace aio::test_support;

        reset_environment();
        install_current_process();

        auto* ro_node = new aio_test::fake_file(type);
        auto* wo_node = new aio_test::fake_file(type);
        auto* rw_node = new aio_test::fake_file(type);

        ro_node->submit_result = 1;
        wo_node->submit_result = 1;
        rw_node->submit_result = 1;

        const i32 ro =
            install_descriptor(aio_test::make_open_file(ro_node, ASTIA_AIO_O_RDONLY));
        const i32 wo =
            install_descriptor(aio_test::make_open_file(wo_node, ASTIA_AIO_O_WRONLY));
        const i32 rw =
            install_descriptor(aio_test::make_open_file(rw_node, ASTIA_AIO_O_RDWR));

        char byte = 0;

        ASTIA_CHECK(submit_data(OP_READ, ro, &byte, 1) == 1);
        ASTIA_CHECK(submit_data(OP_WRITE, ro, &byte, 1) == -EBADF);
        ASTIA_CHECK(submit_data(OP_READ, wo, &byte, 1) == -EBADF);
        ASTIA_CHECK(submit_data(OP_WRITE, wo, &byte, 1) == 1);
        ASTIA_CHECK(submit_data(OP_READ, rw, &byte, 1) == 1);
        ASTIA_CHECK(submit_data(OP_WRITE, rw, &byte, 1) == 1);

        clear_descriptor(ro);
        clear_descriptor(wo);
        clear_descriptor(rw);
    }
} // namespace

ASTIA_TEST(aio_filesystem_openat_installs_production_descriptor) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::regular));

    auto* node = new aio_test::fake_file;

    set_open_file(aio_test::make_open_file(node));

    char path[] = "/tmp/aio";

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_OPENAT);

    sqe.address  = reinterpret_cast<u64>(path);
    sqe.op_flags = 0;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 3);
    ASTIA_CHECK(descriptor_present(3));
}

ASTIA_TEST(aio_filesystem_openat_resumes_with_slot_owner_in_foreign_context) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::regular));

    auto* node = new aio_test::fake_file;

    set_open_file(aio_test::make_open_file(node));

    astia::core::completion<long> gate;

    set_node_info_gate(&gate);

    char path[] = "/tmp/aio-foreign";

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    bind_slot_owner(slot);

    astia_sqe sqe = sqe_for(OP_OPENAT);

    sqe.address  = reinterpret_cast<u64>(path);
    sqe.op_flags = 0;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.count() == 0);

    set_defer_resumes(true);
    ASTIA_CHECK(gate.complete_deferred(0));
    clear_current_process();
    ASTIA_CHECK(drain_deferred_resumes() >= 1);

    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.result(0) == 3);
    ASTIA_CHECK(descriptor_present(3));

    clear_node_info_gate();
}

ASTIA_TEST(aio_filesystem_openat_rejects_reserved_access_mode) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_file("/tmp/aio", 0644, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/aio";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_ACCMODE) == -EINVAL);
    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CLOEXEC | ASTIA_AIO_O_ACCMODE) ==
                -EINVAL);
}

ASTIA_TEST(aio_filesystem_openat_reserved_access_mode_create_is_einval) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode(fs::file_mode{});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/shared/reserved";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_ACCMODE, 0666) ==
                -EINVAL);
    ASTIA_CHECK(!last_creation().called);
    ASTIA_CHECK(!descriptor_present(3));

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_reserved_access_mode_directory_is_einval) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0755, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/shared";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_ACCMODE) == -EINVAL);
    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_DIRECTORY | ASTIA_AIO_O_ACCMODE) ==
                -EINVAL);
}

ASTIA_TEST(aio_filesystem_openat_accepts_defined_access_modes) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_file("/tmp/aio", 0666, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/aio";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDONLY) == 3);
    clear_descriptor(3);
    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_WRONLY) == 3);
    clear_descriptor(3);
    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDWR) == 3);
    clear_descriptor(3);
}

ASTIA_TEST(aio_filesystem_open_file_access_helpers_reserve_mode_three) {
    ASTIA_CHECK(fs::open_file_readable(ASTIA_AIO_O_RDONLY));
    ASTIA_CHECK(!fs::open_file_readable(ASTIA_AIO_O_WRONLY));
    ASTIA_CHECK(fs::open_file_readable(ASTIA_AIO_O_RDWR));
    ASTIA_CHECK(!fs::open_file_readable(ASTIA_AIO_O_ACCMODE));
    ASTIA_CHECK(!fs::open_file_writable(ASTIA_AIO_O_RDONLY));
    ASTIA_CHECK(fs::open_file_writable(ASTIA_AIO_O_WRONLY));
    ASTIA_CHECK(fs::open_file_writable(ASTIA_AIO_O_RDWR));
    ASTIA_CHECK(!fs::open_file_writable(ASTIA_AIO_O_ACCMODE));
    ASTIA_CHECK(fs::open_file_readable(fs::pipe_read_endpoint_flag));
    ASTIA_CHECK(fs::open_file_writable(fs::pipe_write_endpoint_flag));
}

ASTIA_TEST(aio_filesystem_character_device_access_mode_matches_open) {
    check_device_access_mode(astia::fs::file_type::character);
}

ASTIA_TEST(aio_filesystem_block_device_access_mode_matches_open) {
    check_device_access_mode(astia::fs::file_type::block);
}

ASTIA_TEST(aio_filesystem_read_destination_must_be_writable) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* node = new aio_test::fake_file;

    node->submit_result = 4;

    const i32 fd = install_descriptor(aio_test::make_open_file(node, ASTIA_AIO_O_RDWR));

    char buffer[4] = {'a', 'b', 'c', 'd'};

    set_memory_writable(false);

    ASTIA_CHECK(submit_data(OP_READ, fd, buffer, sizeof buffer) == -EFAULT);
    ASTIA_CHECK(buffer[0] == 'a' && buffer[1] == 'b' && buffer[2] == 'c' &&
                buffer[3] == 'd');

    ASTIA_CHECK(submit_data(OP_WRITE, fd, buffer, sizeof buffer) == 4);

    set_memory_writable(true);

    ASTIA_CHECK(submit_data(OP_READ, fd, buffer, sizeof buffer) == 4);
    ASTIA_CHECK(buffer[0] == 0x5a && buffer[1] == 0x5a && buffer[2] == 0x5a &&
                buffer[3] == 0x5a);

    clear_descriptor(fd);
}

ASTIA_TEST(aio_filesystem_openat_tty_without_controlling_terminal_is_enxio) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode("/dev", astia::fs::file_mode(astia::fs::file_type::directory,
                                               astia::fs::default_directory_permissions));

    char path[] = "/dev/tty";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDWR) == -ENXIO);
}

ASTIA_TEST(aio_filesystem_openat_reuses_lowest_free_descriptor) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    clear_descriptor(0);
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::regular));
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/aio";

    ASTIA_CHECK(submit_openat(path, 0) == 0);
    ASTIA_CHECK(descriptor_present(0));
}

ASTIA_TEST(aio_filesystem_openat_preserves_close_on_exec) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    clear_descriptor(0);
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::regular));
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/aio";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CLOEXEC) == 0);
    ASTIA_CHECK(descriptor_flags(0) == ASTIA_FD_CLOEXEC);
}

ASTIA_TEST(aio_filesystem_openat_reports_emfile_when_table_full) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::regular));
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    for (i32 fd = 3; fd < static_cast<i32>(proc::max_process_fds); ++fd) {
        ASTIA_CHECK(
            install_descriptor(aio_test::make_open_file(new aio_test::fake_file)) == fd);
    }

    char path[] = "/tmp/aio";

    ASTIA_CHECK(submit_openat(path, 0) == -EMFILE);
}

ASTIA_TEST(aio_filesystem_openat_create_requires_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode(fs::file_mode{});
    set_directory("/root", 0755, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/root/planted";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_create_allows_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode(fs::file_mode{});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/shared/new";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT, 0666) == 3);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_create_passes_final_metadata) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_process_umask(0027);
    set_node_mode(fs::file_mode{});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/shared/private";

    ASTIA_CHECK(submit_openat(path,
                              ASTIA_AIO_O_CREAT | ASTIA_AIO_O_EXCL | ASTIA_AIO_O_WRONLY,
                              0666) == 3);

    const creation_record& call = last_creation();

    ASTIA_CHECK(call.called);
    ASTIA_CHECK(__builtin_strcmp(call.path, path) == 0);
    ASTIA_CHECK(call.attributes.permissions.raw() == 0640);
    ASTIA_CHECK(call.attributes.uid == uid_t{1000});
    ASTIA_CHECK(call.attributes.gid == gid_t{1000});

    set_process_umask(0);
    restore_credentials();
}

ASTIA_TEST(aio_filesystem_directory_creation_uses_effective_credentials) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_process_umask(0);
    set_node_mode(fs::file_mode{});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});

    char dir[] = "/shared/euid-directory";

    ASTIA_CHECK(submit_mkdirat(dir, 0755) == 0);
    ASTIA_CHECK(last_mkdir().called);
    ASTIA_CHECK(last_mkdir().attributes.uid == uid_t{1000});
    ASTIA_CHECK(last_mkdir().attributes.gid == gid_t{1000});
    ASTIA_CHECK(!last_chown_path().called);

    char fifo[] = "/shared/euid-fifo";

    ASTIA_CHECK(submit_mkfifo(fifo, 0010666u) == 0);
    ASTIA_CHECK(last_mkfifo().called);
    ASTIA_CHECK(last_mkfifo().attributes.uid == uid_t{1000});
    ASTIA_CHECK(last_mkfifo().attributes.gid == gid_t{1000});
    ASTIA_CHECK(!last_chown_path().called);

    char target[] = "/shared/euid-directory";
    char link[]   = "/shared/euid-link";

    ASTIA_CHECK(submit_symlinkat(target, link) == 0);
    ASTIA_CHECK(last_symlink().called);
    ASTIA_CHECK(last_symlink().attributes.uid == uid_t{1000});
    ASTIA_CHECK(last_symlink().attributes.gid == gid_t{1000});
    ASTIA_CHECK(!last_chown_path().called);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_create_mode_zero_uses_requested_permissions) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_process_umask(0);
    set_node_mode(fs::file_mode{});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});

    auto* node = new aio_test::fake_file;

    node->mode_value = fs::file_mode(fs::file_type::regular, fs::file_permissions(0000));

    set_open_file(aio_test::make_open_file(node));

    char path[] = "/shared/secret";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_RDONLY, 0) == 3);

    const creation_record& call = last_creation();

    ASTIA_CHECK(call.called);
    ASTIA_CHECK(__builtin_strcmp(call.path, path) == 0);
    ASTIA_CHECK(call.attributes.permissions.raw() == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_create_mode_applies_umask) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_umask(0027);
    set_node_mode(fs::file_mode{});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/shared/wide";

    ASTIA_CHECK(submit_openat(path,
                              ASTIA_AIO_O_CREAT | ASTIA_AIO_O_EXCL | ASTIA_AIO_O_WRONLY,
                              0777) == 3);
    ASTIA_CHECK(last_creation().attributes.permissions.raw() == 0750);

    set_process_umask(0);
}

ASTIA_TEST(aio_filesystem_openat_create_leaves_existing_mode_unchanged) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/shared/existing", 0640, uid_t{0}, gid_t{0});

    auto* node = new aio_test::fake_file;

    node->mode_value = fs::file_mode(fs::file_type::regular, fs::file_permissions(0640));

    set_open_file(aio_test::make_open_file(node));

    char path[] = "/shared/existing";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY, 0600) == 3);
    ASTIA_CHECK(!last_creation().called);
}

ASTIA_TEST(aio_filesystem_openat_mode_zero_file_reopen_requires_read_permission) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/shared/secret", 0000, uid_t{1000}, gid_t{1000});

    auto* node = new aio_test::fake_file;

    node->mode_value = fs::file_mode(fs::file_type::regular, fs::file_permissions(0000));

    set_open_file(aio_test::make_open_file(node));

    char path[] = "/shared/secret";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDONLY) == 3);

    clear_descriptor(3);
    set_process_credentials(uid_t{1000}, gid_t{1000});

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDONLY) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_create_excl_skips_creation_metadata) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/shared/existing", 0666, uid_t{0}, gid_t{0});

    char path[] = "/shared/existing";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_EXCL, 0600) ==
                -EEXIST);
    ASTIA_CHECK(!last_creation().called);
}

ASTIA_TEST(aio_filesystem_openat_create_allows_root_in_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(fs::file_mode{});
    set_directory("/root", 0755, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/root/new";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT, 0666) == 3);
}

ASTIA_TEST(aio_filesystem_openat_create_requires_parent_search) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode(fs::file_mode{});
    set_directory("/private", 0600, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/private/new";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_create_keeps_existing_file_access) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/root", 0755, uid_t{0}, gid_t{0});
    set_node_mode("/root/existing",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0666)));
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/root/existing";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY) == 3);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_create_excl_rejects_existing_file) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/shared/existing", 0666, uid_t{0}, gid_t{0});

    char path[] = "/shared/existing";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_EXCL) == -EEXIST);
}

ASTIA_TEST(aio_filesystem_openat_create_excl_rejects_symlink_to_existing_file) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/shared/target", 0666, uid_t{0}, gid_t{0});
    set_node_mode("/shared/link",
                  fs::file_mode(fs::file_type::symlink, fs::default_symlink_permissions));
    set_readlink_target("/shared/target");

    char path[] = "/shared/link";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_EXCL) == -EEXIST);
}

ASTIA_TEST(aio_filesystem_openat_create_excl_rejects_dangling_symlink) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_node_mode(fs::file_mode{});
    set_node_mode("/shared/link",
                  fs::file_mode(fs::file_type::symlink, fs::default_symlink_permissions));
    set_readlink_target("/shared/missing");

    char path[] = "/shared/link";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_EXCL) == -EEXIST);
}

ASTIA_TEST(aio_filesystem_openat_create_excl_creates_new_file) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(fs::file_mode{});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/shared/new";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_EXCL, 0666) == 3);
}

ASTIA_TEST(aio_filesystem_openat_directory_create_rejects_missing_path) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(fs::file_mode{});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});

    char path[] = "/shared/missing";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_DIRECTORY) ==
                -EINVAL);
}

ASTIA_TEST(aio_filesystem_openat_directory_create_rejects_existing_file) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/shared/existing", 0666, uid_t{0}, gid_t{0});

    char path[] = "/shared/existing";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_DIRECTORY) ==
                -EINVAL);
}

ASTIA_TEST(aio_filesystem_openat_directory_create_rejects_existing_directory) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_directory("/shared/sub", 0755, uid_t{0}, gid_t{0});

    char path[] = "/shared/sub";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_DIRECTORY) ==
                -EINVAL);
}

ASTIA_TEST(aio_filesystem_openat_directory_alone_rejects_existing_file) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/shared/existing", 0666, uid_t{0}, gid_t{0});

    char path[] = "/shared/existing";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_DIRECTORY) == -ENOTDIR);
}

ASTIA_TEST(aio_filesystem_openat_write_directory_is_eisdir) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0755, uid_t{0}, gid_t{0});

    char path[] = "/shared";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_WRONLY) == -EISDIR);
    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_DIRECTORY) ==
                -EISDIR);
    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDWR) == -EISDIR);
    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDWR | ASTIA_AIO_O_DIRECTORY) == -EISDIR);
}

ASTIA_TEST(aio_filesystem_openat_non_directory_component_is_enotdir) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_resolve_error(-ENOTDIR);

    char path[] = "/tmp/file/child";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDONLY) == -ENOTDIR);

    set_resolve_error(0);
}

ASTIA_TEST(aio_filesystem_openat_missing_file_is_enoent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode("/tmp/missing", fs::file_mode{});

    char path[] = "/tmp/missing";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDONLY) == -ENOENT);
}

ASTIA_TEST(aio_filesystem_openat_create_on_read_only_mount_is_erofs) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/rom", 0777, uid_t{0}, gid_t{0});
    set_node_mode("/rom/new", fs::file_mode{});
    set_read_only(true);

    char path[] = "/rom/new";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY) == -EROFS);

    set_read_only(false);
}

ASTIA_TEST(aio_filesystem_openat_create_reports_backend_error) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_node_mode("/shared/new", fs::file_mode{});
    set_open_error(-ENOSPC);

    char path[] = "/shared/new";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY) == -ENOSPC);

    set_open_error(0);
}

ASTIA_TEST(aio_filesystem_openat_create_excl_existing_file_is_eexist) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/shared/existing", 0666, uid_t{0}, gid_t{0});

    char path[] = "/shared/existing";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_EXCL |
                                        ASTIA_AIO_O_WRONLY) == -EEXIST);
}

ASTIA_TEST(aio_filesystem_openat_unsearchable_parent_is_eacces) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/private", 0700, uid_t{0}, gid_t{0});
    set_file("/private/file", 0644, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/private/file";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDONLY) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_requires_search_on_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/secret", 0700, uid_t{0}, gid_t{0});
    set_file("/secret/file", 0644, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/secret/file";

    ASTIA_CHECK(submit_openat(path, 0) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_requires_search_on_every_ancestor) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/locked", 0700, uid_t{0}, gid_t{0});
    set_directory("/locked/open", 0755, uid_t{0}, gid_t{0});
    set_file("/locked/open/file", 0644, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/locked/open/file";

    ASTIA_CHECK(submit_openat(path, 0) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_allows_searchable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/shared", 0755, uid_t{0}, gid_t{0});
    set_file("/shared/file", 0644, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/shared/file";

    ASTIA_CHECK(submit_openat(path, 0) == 3);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_root_bypasses_search) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/secret", 0600, uid_t{0}, gid_t{0});
    set_file("/secret/file", 0644, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/secret/file";

    ASTIA_CHECK(submit_openat(path, 0) == 3);
}

ASTIA_TEST(aio_filesystem_statx_requires_search_on_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/secret", 0700, uid_t{0}, gid_t{0});
    set_file("/secret/file", 0644, uid_t{0}, gid_t{0});

    astia_stat stat{};

    char path[] = "/secret/file";

    ASTIA_CHECK(submit_statx(path, -1, 0, &stat) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_write_only_requires_write_permission) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/readonly", 0644, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/readonly";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_WRONLY) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_read_write_requires_write_permission) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/readonly", 0644, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/readonly";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDWR) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_read_write_requires_read_permission) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/writeonly", 0200, uid_t{1000}, gid_t{1000});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/writeonly";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDWR) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_read_only_requires_read_permission) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/writeonly", 0200, uid_t{1000}, gid_t{1000});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/writeonly";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDONLY) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_read_only_allows_read_permission) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/readable", 0004, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/readable";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDONLY) == 3);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_rejects_target_swapped_after_check) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/slot", 0644, uid_t{0}, gid_t{0});
    set_node_identity("/tmp/slot", 7, 42);
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    swap_armed = true;

    ASTIA_CHECK(fs::events::open_checked::add("issue933", core::hook::priority::normal,
                                              &swap_open_target));

    char path[] = "/tmp/slot";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDONLY) == -EAGAIN);
    ASTIA_CHECK(!descriptor_present(3));

    ASTIA_CHECK(fs::events::open_checked::remove("issue933"));

    swap_armed = false;

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_write_only_allows_owner_write_permission) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/owned", 0200, uid_t{1000}, gid_t{1000});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/owned";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_WRONLY) == 3);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_write_only_allows_group_write_permission) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/shared", 0020, uid_t{0}, gid_t{1000});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/shared";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_WRONLY) == 3);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_openat_write_only_allows_root) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_file("/tmp/protected", 0444, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[] = "/tmp/protected";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_WRONLY) == 3);
}

ASTIA_TEST(aio_filesystem_linkat_allows_read_only_source_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode(fs::file_mode{});
    set_directory("/src", 0555, uid_t{0}, gid_t{0});
    set_node_mode("/src/file",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0644)));
    set_directory("/dst", 0755, uid_t{1000}, gid_t{1000});

    char old_path[] = "/src/file";
    char new_path[] = "/dst/link";

    ASTIA_CHECK(submit_linkat(old_path, new_path) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_linkat_requires_source_parent_search) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode(fs::file_mode{});
    set_directory("/src", 0644, uid_t{0}, gid_t{0});
    set_node_mode("/src/file",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0644)));
    set_directory("/dst", 0755, uid_t{1000}, gid_t{1000});

    char old_path[] = "/src/file";
    char new_path[] = "/dst/link";

    ASTIA_CHECK(submit_linkat(old_path, new_path) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_linkat_requires_writable_destination_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode(fs::file_mode{});
    set_directory("/src", 0755, uid_t{0}, gid_t{0});
    set_node_mode("/src/file",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0644)));
    set_directory("/dst", 0555, uid_t{1000}, gid_t{1000});

    char old_path[] = "/src/file";
    char new_path[] = "/dst/link";

    ASTIA_CHECK(submit_linkat(old_path, new_path) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_linkat_default_links_the_symlink_itself) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode(fs::file_mode{});
    set_directory("/src", 0755, uid_t{1000}, gid_t{1000});
    set_node_mode("/src/link",
                  fs::file_mode(fs::file_type::symlink, fs::default_symlink_permissions));
    set_directory("/dst", 0755, uid_t{1000}, gid_t{1000});

    char old_path[] = "/src/link";
    char new_path[] = "/dst/link";

    ASTIA_CHECK(submit_linkat(old_path, new_path) == 0);

    const link_record& record = last_link();

    ASTIA_CHECK(record.called);
    ASTIA_CHECK(__builtin_strcmp(record.old_path, old_path) == 0);
    ASTIA_CHECK(__builtin_strcmp(record.new_path, new_path) == 0);
    ASTIA_CHECK(!record.follow_old);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_linkat_symlink_follow_flag_dereferences_old_path) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode(fs::file_mode{});
    set_directory("/src", 0755, uid_t{1000}, gid_t{1000});
    set_node_mode("/src/link",
                  fs::file_mode(fs::file_type::symlink, fs::default_symlink_permissions));
    set_directory("/dst", 0755, uid_t{1000}, gid_t{1000});

    char old_path[] = "/src/link";
    char new_path[] = "/dst/link";

    ASTIA_CHECK(submit_linkat(old_path, new_path, AT_SYMLINK_FOLLOW) == 0);

    const link_record& record = last_link();

    ASTIA_CHECK(record.called);
    ASTIA_CHECK(record.follow_old);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_linkat_rejects_unknown_flags) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/src", 0755, uid_t{0}, gid_t{0});
    set_node_mode("/src/file",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0644)));
    set_directory("/dst", 0755, uid_t{0}, gid_t{0});

    char old_path[] = "/src/file";
    char new_path[] = "/dst/link";

    ASTIA_CHECK(submit_linkat(old_path, new_path, AT_SYMLINK_NOFOLLOW) == -EINVAL);
    ASTIA_CHECK(!last_link().called);
}

ASTIA_TEST(aio_filesystem_unlinkat_requires_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/root", 0755, uid_t{0}, gid_t{0});
    set_file("/root/victim", 0644, uid_t{0}, gid_t{0});

    char path[] = "/root/victim";

    ASTIA_CHECK(submit_unlinkat(path) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_unlinkat_removedir_requires_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/root", 0755, uid_t{0}, gid_t{0});
    set_directory("/root/child", 0755, uid_t{0}, gid_t{0});

    char path[] = "/root/child";

    ASTIA_CHECK(submit_unlinkat(path, UNLINKAT_REMOVEDIR) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_unlinkat_allows_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/shared/victim", 0644, uid_t{0}, gid_t{0});

    char path[] = "/shared/victim";

    ASTIA_CHECK(submit_unlinkat(path) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_unlinkat_root_bypasses_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/root", 0444, uid_t{0}, gid_t{0});
    set_file("/root/victim", 0644, uid_t{0}, gid_t{0});

    char path[] = "/root/victim";

    ASTIA_CHECK(submit_unlinkat(path) == 0);
}

ASTIA_TEST(aio_filesystem_unlinkat_sticky_directory_rejects_other_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/shared", 01777, uid_t{0}, gid_t{0});
    set_file("/tmp/shared/victim", 0644, uid_t{2000}, gid_t{2000});

    char path[] = "/tmp/shared/victim";

    ASTIA_CHECK(submit_unlinkat(path) == -EPERM);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_unlinkat_sticky_directory_allows_file_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/shared", 01777, uid_t{0}, gid_t{0});
    set_file("/tmp/shared/owned", 0644, uid_t{1000}, gid_t{1000});

    char path[] = "/tmp/shared/owned";

    ASTIA_CHECK(submit_unlinkat(path) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_unlinkat_sticky_directory_allows_directory_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/shared", 01777, uid_t{1000}, gid_t{1000});
    set_file("/tmp/shared/victim", 0644, uid_t{2000}, gid_t{2000});

    char path[] = "/tmp/shared/victim";

    ASTIA_CHECK(submit_unlinkat(path) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_unlinkat_sticky_directory_allows_root) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/tmp/shared", 01777, uid_t{2000}, gid_t{2000});
    set_file("/tmp/shared/victim", 0644, uid_t{2000}, gid_t{2000});

    char path[] = "/tmp/shared/victim";

    ASTIA_CHECK(submit_unlinkat(path) == 0);
}

ASTIA_TEST(aio_filesystem_unlinkat_non_sticky_directory_ignores_entry_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/tmp/shared/victim", 0644, uid_t{2000}, gid_t{2000});

    char path[] = "/tmp/shared/victim";

    ASTIA_CHECK(submit_unlinkat(path) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_unlinkat_rejects_target_swapped_after_check) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/shared", 0777, uid_t{0}, gid_t{0});
    set_file("/tmp/shared/victim", 0644, uid_t{2000}, gid_t{2000});
    set_node_identity("/tmp/shared/victim", 7, 42);

    unlink_swap_armed = true;

    ASTIA_CHECK(fs::events::unlink_checked::add("issue1003", core::hook::priority::normal,
                                                &swap_unlink_target));

    char path[] = "/tmp/shared/victim";

    ASTIA_CHECK(submit_unlinkat(path) == -EAGAIN);
    ASTIA_CHECK(!last_remove_path().called);

    ASTIA_CHECK(fs::events::unlink_checked::remove("issue1003"));

    unlink_swap_armed = false;

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_renameat_sticky_source_rejects_other_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/src", 01777, uid_t{0}, gid_t{0});
    set_file("/tmp/src/victim", 0644, uid_t{2000}, gid_t{2000});
    set_directory("/tmp/dst", 0777, uid_t{1000}, gid_t{1000});

    char old_path[] = "/tmp/src/victim";
    char new_path[] = "/tmp/dst/moved";

    ASTIA_CHECK(submit_renameat(old_path, new_path) == -EPERM);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_renameat_sticky_destination_rejects_other_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/src", 0777, uid_t{1000}, gid_t{1000});
    set_file("/tmp/src/mine", 0644, uid_t{1000}, gid_t{1000});
    set_directory("/tmp/dst", 01777, uid_t{0}, gid_t{0});
    set_file("/tmp/dst/theirs", 0644, uid_t{2000}, gid_t{2000});

    char old_path[] = "/tmp/src/mine";
    char new_path[] = "/tmp/dst/theirs";

    ASTIA_CHECK(submit_renameat(old_path, new_path) == -EPERM);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_renameat_sticky_source_allows_directory_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/src", 01777, uid_t{1000}, gid_t{1000});
    set_file("/tmp/src/victim", 0644, uid_t{2000}, gid_t{2000});
    set_directory("/tmp/dst", 0777, uid_t{1000}, gid_t{1000});

    char old_path[] = "/tmp/src/victim";
    char new_path[] = "/tmp/dst/moved";

    ASTIA_CHECK(submit_renameat(old_path, new_path) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_renameat_sticky_source_allows_root) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/tmp/src", 01777, uid_t{2000}, gid_t{2000});
    set_file("/tmp/src/victim", 0644, uid_t{2000}, gid_t{2000});
    set_directory("/tmp/dst", 0777, uid_t{2000}, gid_t{2000});

    char old_path[] = "/tmp/src/victim";
    char new_path[] = "/tmp/dst/moved";

    ASTIA_CHECK(submit_renameat(old_path, new_path) == 0);
}

ASTIA_TEST(aio_filesystem_renameat_renames_the_checked_source) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/src", 0777, uid_t{0}, gid_t{0});
    set_file("/tmp/src/victim", 0644, uid_t{1000}, gid_t{1000});
    set_node_identity("/tmp/src/victim", 7, 42);
    set_directory("/tmp/dst", 0777, uid_t{0}, gid_t{0});

    char old_path[] = "/tmp/src/victim";
    char new_path[] = "/tmp/dst/moved";

    ASTIA_CHECK(submit_renameat(old_path, new_path) == 0);
    ASTIA_CHECK(last_rename_path().called);
    ASTIA_CHECK(same_text(last_rename_path().old_path, old_path));
    ASTIA_CHECK(same_text(last_rename_path().new_path, new_path));

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_renameat_rejects_source_swapped_after_check) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/src", 0777, uid_t{0}, gid_t{0});
    set_file("/tmp/src/victim", 0644, uid_t{1000}, gid_t{1000});
    set_node_identity("/tmp/src/victim", 7, 42);
    set_directory("/tmp/dst", 0777, uid_t{0}, gid_t{0});

    rename_swap_armed = true;

    ASTIA_CHECK(fs::events::rename_checked::add("issue1268", core::hook::priority::normal,
                                                &swap_rename_source));

    char old_path[] = "/tmp/src/victim";
    char new_path[] = "/tmp/dst/moved";

    ASTIA_CHECK(submit_renameat(old_path, new_path) == -EAGAIN);
    ASTIA_CHECK(!last_rename_path().called);

    ASTIA_CHECK(fs::events::rename_checked::remove("issue1268"));

    rename_swap_armed = false;

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_renameat_non_sticky_directory_ignores_entry_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/src", 0777, uid_t{0}, gid_t{0});
    set_file("/tmp/src/victim", 0644, uid_t{2000}, gid_t{2000});
    set_directory("/tmp/dst", 0777, uid_t{0}, gid_t{0});

    char old_path[] = "/tmp/src/victim";
    char new_path[] = "/tmp/dst/moved";

    ASTIA_CHECK(submit_renameat(old_path, new_path) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_mkdirat_requires_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/root", 0755, uid_t{0}, gid_t{0});

    char path[] = "/root/planted";

    ASTIA_CHECK(submit_mkdirat(path, 0755) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_mkdirat_allows_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});

    char path[] = "/shared/new";

    ASTIA_CHECK(submit_mkdirat(path, 0755) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_mkdirat_mode_zero_uses_requested_permissions) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_umask(0);
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});

    char path[] = "/shared/empty";

    ASTIA_CHECK(submit_mkdirat(path, 0) == 0);

    const mkdir_record& call = last_mkdir();

    ASTIA_CHECK(call.called);
    ASTIA_CHECK(__builtin_strcmp(call.path, path) == 0);
    ASTIA_CHECK(call.attributes.permissions.raw() == 0);
}

ASTIA_TEST(aio_filesystem_mkdirat_mode_applies_umask) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_umask(0027);
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});

    char path[] = "/shared/wide";

    ASTIA_CHECK(submit_mkdirat(path, 0777) == 0);
    ASTIA_CHECK(last_mkdir().attributes.permissions.raw() == 0750);

    set_process_umask(0);
}

ASTIA_TEST(aio_filesystem_mkdirat_root_bypasses_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/root", 0444, uid_t{0}, gid_t{0});

    char path[] = "/root/new";

    ASTIA_CHECK(submit_mkdirat(path, 0755) == 0);
}

ASTIA_TEST(aio_filesystem_mkdirat_does_not_follow_final_symlink) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_node_mode(fs::file_mode(fs::file_type::symlink, fs::default_symlink_permissions));

    char path[] = "/shared/link";

    ASTIA_CHECK(submit_mkdirat(path, 0755) == -EEXIST);
    ASTIA_CHECK(!last_resolve_follow_final());
}

ASTIA_TEST(aio_filesystem_mkdirat_refuses_replacement_planted_after_check) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_node_mode(fs::file_mode{});

    mkdir_swap_armed = true;

    ASTIA_CHECK(fs::events::mkdir_checked::add("issue1267", core::hook::priority::normal,
                                               &swap_mkdir_target));

    char path[] = "/shared/slot";

    // The hook replaces the name after the handler checked it.  Creation
    // observes the replacement and refuses it; no pathname chown follows, so
    // the planted node keeps its owner.
    ASTIA_CHECK(submit_mkdirat(path, 0755) == -EEXIST);
    ASTIA_CHECK(last_mkdir().called);
    ASTIA_CHECK(!last_chown_path().called);
    ASTIA_CHECK(fs::node_uid(path) == uid_t{4096});
    ASTIA_CHECK(fs::node_gid(path) == gid_t{4242});

    ASTIA_CHECK(fs::events::mkdir_checked::remove("issue1267"));

    mkdir_swap_armed = false;

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_mkfifo_refuses_replacement_planted_after_check) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_node_mode(fs::file_mode{});

    mkfifo_swap_armed = true;

    ASTIA_CHECK(fs::events::mkfifo_checked::add("issue1267", core::hook::priority::normal,
                                                &swap_mkfifo_target));

    char path[] = "/shared/fifo-slot";

    ASTIA_CHECK(submit_mkfifo(path, 0010666u) == -EEXIST);
    ASTIA_CHECK(last_mkfifo().called);
    ASTIA_CHECK(!last_chown_path().called);
    ASTIA_CHECK(fs::node_uid(path) == uid_t{4096});
    ASTIA_CHECK(fs::node_gid(path) == gid_t{4242});

    ASTIA_CHECK(fs::events::mkfifo_checked::remove("issue1267"));

    mkfifo_swap_armed = false;

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_mkfifo_mode_applies_umask) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_umask(0027);
    set_node_mode(fs::file_mode{});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});

    char path[] = "/shared/fifo-wide";

    ASTIA_CHECK(submit_mkfifo(path, 0010777u) == 0);
    ASTIA_CHECK(last_mkfifo().attributes.permissions.raw() == 0750);

    set_process_umask(0);
}

ASTIA_TEST(aio_filesystem_symlinkat_requires_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/root", 0755, uid_t{0}, gid_t{0});

    char target[] = "/etc/passwd";
    char path[]   = "/root/planted";

    ASTIA_CHECK(submit_symlinkat(target, path) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_symlinkat_allows_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});

    char target[] = "/etc/passwd";
    char path[]   = "/shared/link";

    ASTIA_CHECK(submit_symlinkat(target, path) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_symlinkat_applies_creation_attributes) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1001});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});

    char target[] = "/etc/passwd";
    char path[]   = "/shared/owned-link";

    ASTIA_CHECK(submit_symlinkat(target, path) == 0);

    const symlink_record& record = last_symlink();

    ASTIA_CHECK(record.called);
    ASTIA_CHECK(record.attributes.permissions.raw() ==
                fs::default_symlink_permissions.raw());
    ASTIA_CHECK(record.attributes.uid == uid_t{1000});
    ASTIA_CHECK(record.attributes.gid == gid_t{1001});

    // The ownership is part of the creation itself; nothing chowns by name.
    ASTIA_CHECK(!last_chown_path().called);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_symlinkat_refuses_replacement_planted_after_check) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});
    set_node_mode(fs::file_mode{});

    symlink_swap_armed = true;

    ASTIA_CHECK(fs::events::symlink_checked::add("issue16", core::hook::priority::normal,
                                                 &swap_symlink_target));

    char target[] = "/etc/shadow";
    char path[]   = "/shared/symlink-slot";

    // The hook replaces the name after the handler checked it.  Creation
    // observes the replacement and refuses it; no pathname chown follows, so
    // the planted node keeps its owner.
    ASTIA_CHECK(submit_symlinkat(target, path) == -EEXIST);
    ASTIA_CHECK(last_symlink().called);
    ASTIA_CHECK(!last_chown_path().called);
    ASTIA_CHECK(fs::node_mode(path).type() == fs::directory_lnk);
    ASTIA_CHECK(fs::node_uid(path) == uid_t{4096});
    ASTIA_CHECK(fs::node_gid(path) == gid_t{4242});

    ASTIA_CHECK(fs::events::symlink_checked::remove("issue16"));

    symlink_swap_armed = false;

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_symlinkat_root_bypasses_writable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/root", 0444, uid_t{0}, gid_t{0});

    char target[] = "/etc/passwd";
    char path[]   = "/root/link";

    ASTIA_CHECK(submit_symlinkat(target, path) == 0);
}

ASTIA_TEST(aio_filesystem_symlinkat_copies_long_target) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/tmp", 0777, uid_t{0}, gid_t{0});

    char target[300];
    char path[] = "/tmp/long-target";

    for (usz i = 0; i + 1 < sizeof target; ++i) {
        target[i] = static_cast<char>('a' + i % 26);
    }

    target[sizeof target - 1] = '\0';

    ASTIA_CHECK(submit_symlinkat(target, path) == 0);

    const symlink_record& record = last_symlink();

    ASTIA_CHECK(record.called);
    ASTIA_CHECK(__builtin_strcmp(record.target, target) == 0);
    ASTIA_CHECK(__builtin_strcmp(record.path, path) == 0);
}

ASTIA_TEST(aio_filesystem_symlinkat_rejects_overlong_target) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/tmp", 0777, uid_t{0}, gid_t{0});

    char target[fs::path_max + 1];
    char path[] = "/tmp/long-target";

    for (usz i = 0; i + 1 < sizeof target; ++i) {
        target[i] = 'x';
    }

    target[sizeof target - 1] = '\0';

    ASTIA_CHECK(submit_symlinkat(target, path) == -ENAMETOOLONG);
    ASTIA_CHECK(!last_symlink().called);
}

ASTIA_TEST(aio_filesystem_readlinkat_returns_long_target) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    char target[300];
    char path[] = "/tmp/long-target";

    for (usz i = 0; i + 1 < sizeof target; ++i) {
        target[i] = static_cast<char>('a' + i % 26);
    }

    target[sizeof target - 1] = '\0';

    set_readlink_target(target);

    char buffer[fs::path_max];

    ASTIA_CHECK(submit_readlinkat(path, buffer, sizeof buffer) == 299);
    ASTIA_CHECK(__builtin_memcmp(buffer, target, 299) == 0);

    __builtin_memset(buffer, 0x5A, sizeof buffer);

    ASTIA_CHECK(submit_readlinkat(path, buffer, 64) == 64);
    ASTIA_CHECK(__builtin_memcmp(buffer, target, 64) == 0);
    ASTIA_CHECK(buffer[64] == 0x5A);
}

ASTIA_TEST(aio_filesystem_readlinkat_rejects_overlong_path) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    char path[fs::path_max + 1];
    char buffer[8];

    for (usz i = 0; i + 1 < sizeof path; ++i) {
        path[i] = 'x';
    }

    path[sizeof path - 1] = '\0';

    ASTIA_CHECK(submit_readlinkat(path, buffer, sizeof buffer) == -ENAMETOOLONG);
}

ASTIA_TEST(aio_filesystem_300_byte_path_reaches_handler) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/tmp", 0777, uid_t{0}, gid_t{0});
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::regular,
                                       astia::fs::default_file_permissions));
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    char path[301];

    make_tmp_path(path, 300);

    ASTIA_CHECK(submit_openat(path, 0) == 3);
    ASTIA_CHECK(descriptor_present(3));
}

ASTIA_TEST(aio_filesystem_max_path_minus_one_is_accepted) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/tmp", 0777, uid_t{0}, gid_t{0});
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::regular,
                                       astia::fs::default_file_permissions));

    char path[fs::path_max];
    char other[fs::path_max];

    make_tmp_path(path, fs::path_max - 1, 'a');
    make_tmp_path(other, fs::path_max - 1, 'b');

    set_open_file(mm::share<fs::open_file>(
        path, astia::fs::file_mode(astia::fs::file_type::regular,
                                   astia::fs::default_file_permissions)));

    ASTIA_CHECK(submit_openat(path, 0) == 3);
    ASTIA_CHECK(submit_chmod_path(path, 0644) == 0);
    ASTIA_CHECK(submit_chown_path(path, 0, 0) == 0);
    ASTIA_CHECK(submit_utimensat(path) == 0);
    ASTIA_CHECK(submit_mkdirat(path, 0755) == 0);
    ASTIA_CHECK(submit_unlinkat(path) == 0);
    ASTIA_CHECK(submit_renameat(path, other) == 0);
    ASTIA_CHECK(submit_linkat(path, other) == 0);

    astia_dirent entry{};

    ASTIA_CHECK(submit_readdir_path(path, 0, &entry) == 1);

    astia_stat info{};

    ASTIA_CHECK(submit_statx(path, AT_FDCWD, 0, &info) == 0);
}

ASTIA_TEST(aio_filesystem_path_handlers_reject_overlong_path) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    char at_limit[fs::path_max + 1];
    char beyond[fs::path_max + 2];

    make_tmp_path(at_limit, fs::path_max, 'x');
    make_tmp_path(beyond, fs::path_max + 1, 'y');

    expect_path_handlers_reject(at_limit);
    expect_path_handlers_reject(beyond);
}

ASTIA_TEST(aio_filesystem_unreadable_path_stays_efault) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    char path[301];

    make_tmp_path(path, 300);

    set_memory_allowed(false);

    ASTIA_CHECK(submit_openat(path, 0) == -EFAULT);

    set_memory_allowed(true);
}

ASTIA_TEST(aio_filesystem_utimensat_requires_owner_or_write) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/victim", 0644, uid_t{0}, gid_t{0});

    char path[] = "/tmp/victim";

    ASTIA_CHECK(submit_utimensat(path) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_utimensat_allows_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/owned", 0444, uid_t{1000}, gid_t{1000});

    char path[] = "/tmp/owned";

    ASTIA_CHECK(submit_utimensat(path) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_utimensat_allows_group_write) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/shared", 0020, uid_t{0}, gid_t{1000});

    char path[] = "/tmp/shared";

    ASTIA_CHECK(submit_utimensat(path) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_utimensat_allows_root) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_file("/tmp/protected", 0444, uid_t{0}, gid_t{0});

    char path[] = "/tmp/protected";

    ASTIA_CHECK(submit_utimensat(path) == 0);
}

ASTIA_TEST(aio_filesystem_readdir_requires_read_permission) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/unreadable", 0711, uid_t{0}, gid_t{0});

    astia_dirent entry{};

    char path[] = "/unreadable";

    ASTIA_CHECK(submit_readdir_path(path, 0, &entry) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_readdir_requires_search_permission) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/noexec", 0744, uid_t{0}, gid_t{0});

    astia_dirent entry{};

    char path[] = "/noexec";

    ASTIA_CHECK(submit_readdir_path(path, 0, &entry) == -EACCES);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_readdir_allows_listable_directory) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/shared", 0755, uid_t{0}, gid_t{0});

    astia_dirent entry{};

    char path[] = "/shared";

    ASTIA_CHECK(submit_readdir_path(path, 0, &entry) == 1);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_readdir_root_bypasses_permissions) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/root", 0600, uid_t{0}, gid_t{0});

    astia_dirent entry{};

    char path[] = "/root";

    ASTIA_CHECK(submit_readdir_path(path, 0, &entry) == 1);
}

ASTIA_TEST(aio_filesystem_statx_allows_searchable_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/shared", 0755, uid_t{0}, gid_t{0});
    set_node_mode(fs::file_mode(fs::file_type::regular, fs::file_permissions(0644)));
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    astia_stat stat{};

    char path[] = "/shared/file";

    ASTIA_CHECK(submit_statx(path, -1, 0, &stat) == 0);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_statx_root_bypasses_search) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/secret", 0600, uid_t{0}, gid_t{0});
    set_node_mode(fs::file_mode(fs::file_type::regular, fs::file_permissions(0644)));
    set_open_file(aio_test::make_open_file(new aio_test::fake_file));

    astia_stat stat{};

    char path[] = "/secret/file";

    ASTIA_CHECK(submit_statx(path, -1, 0, &stat) == 0);
}

ASTIA_TEST(aio_filesystem_chmod_requires_search_on_parent) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/secret", 0700, uid_t{0}, gid_t{0});
    set_file("/secret/file", 0644, uid_t{1000}, gid_t{1000});

    char path[] = "/secret/file";

    ASTIA_CHECK(submit_chmod_path(path, 0600) == -EACCES);
    ASTIA_CHECK(!last_chmod_path().called);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_chmod_allows_after_parent_search_granted) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/secret", 0700, uid_t{0}, gid_t{0});
    set_file("/secret/file", 0644, uid_t{1000}, gid_t{1000});

    char path[] = "/secret/file";

    ASTIA_CHECK(submit_chmod_path(path, 0600) == -EACCES);

    set_directory("/secret", 0755, uid_t{0}, gid_t{0});

    ASTIA_CHECK(submit_chmod_path(path, 0600) == 0);

    const chmod_record& call = last_chmod_path();

    ASTIA_CHECK(call.called);
    ASTIA_CHECK(call.permissions.raw() == 0600);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_chmod_root_bypasses_search) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/secret", 0600, uid_t{0}, gid_t{0});
    set_file("/secret/file", 0644, uid_t{1000}, gid_t{1000});

    char path[] = "/secret/file";

    ASTIA_CHECK(submit_chmod_path(path, 0600) == 0);
    ASTIA_CHECK(last_chmod_path().called);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_chmod_changes_the_checked_target) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/slot", 0644, uid_t{1000}, gid_t{1000});
    set_node_identity("/tmp/slot", 7, 42);

    char path[] = "/tmp/slot";

    ASTIA_CHECK(submit_chmod_path(path, 0600) == 0);

    const chmod_record& call = last_chmod_path();

    ASTIA_CHECK(call.called);
    ASTIA_CHECK(same_text(call.path, path));
    ASTIA_CHECK(call.permissions.raw() == 0600);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_chmod_rejects_target_swapped_after_check) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/slot", 0644, uid_t{1000}, gid_t{1000});
    set_node_identity("/tmp/slot", 7, 42);
    set_file("/tmp/original", 0644, uid_t{1000}, gid_t{1000});
    set_node_identity("/tmp/original", 7, 42);

    chmod_swap_armed = true;

    ASTIA_CHECK(fs::events::chmod_checked::add("issue1266", core::hook::priority::normal,
                                               &swap_chmod_target));

    char path[] = "/tmp/slot";

    ASTIA_CHECK(submit_chmod_path(path, 0666) == -EAGAIN);
    ASTIA_CHECK(!last_chmod_path().called);

    ASTIA_CHECK(fs::node_mode("/tmp/original").permissions().raw() == 0644);
    ASTIA_CHECK(fs::node_mode("/tmp/slot").permissions().raw() == 0777);

    ASTIA_CHECK(fs::events::chmod_checked::remove("issue1266"));

    chmod_swap_armed = false;

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_chmod_denies_non_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/slot", 0644, uid_t{2000}, gid_t{2000});
    set_node_identity("/tmp/slot", 7, 42);

    char path[] = "/tmp/slot";

    ASTIA_CHECK(submit_chmod_path(path, 0666) == -EPERM);
    ASTIA_CHECK(!last_chmod_path().called);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_chmod_follows_final_symlink) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode("/tmp/link",
                  fs::file_mode(fs::file_type::symlink, fs::file_permissions(0777)));
    set_node_owner("/tmp/link", uid_t{1000}, gid_t{1000});
    set_node_identity("/tmp/link", 7, 42);

    char path[] = "/tmp/link";

    ASTIA_CHECK(submit_chmod_path(path, 0600) == 0);
    ASTIA_CHECK(last_resolve_follow_final());
    ASTIA_CHECK(last_chmod_path().called);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_chmod_changes_directory_mode) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_directory("/tmp/dir", 0755, uid_t{1000}, gid_t{1000});
    set_node_identity("/tmp/dir", 7, 42);

    char path[] = "/tmp/dir";

    ASTIA_CHECK(submit_chmod_path(path, 0700) == 0);
    ASTIA_CHECK(last_chmod_path().called);
    ASTIA_CHECK(last_chmod_path().permissions.raw() == 0700);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_fchmod_ignores_search_on_path) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});

    auto* node = new aio_test::fake_file;

    node->uid_value = uid_t{1000};
    node->gid_value = gid_t{1000};

    const i32 fd = install_descriptor(aio_test::make_open_file(node, ASTIA_AIO_O_RDWR));

    ASTIA_CHECK(fd >= 3);
    ASTIA_CHECK(submit_fchmod(fd, 0600) == 0);
    ASTIA_CHECK(node->chmod_called);
    ASTIA_CHECK(node->chmod_permissions.raw() == 0600);
    ASTIA_CHECK(!last_chmod_path().called);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_close_releases_descriptor) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    const i32 fd = install_descriptor(aio_test::make_open_file(new aio_test::fake_file));

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_CLOSE, fd);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(!descriptor_present(fd));
}

ASTIA_TEST(aio_filesystem_fsync_and_ftruncate_use_production_file) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* node = new aio_test::fake_file;

    node->sync_result = 0;

    const auto file = aio_test::make_open_file(node, ASTIA_AIO_O_RDWR);

    const i32 fd = install_descriptor(file);

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sync = sqe_for(OP_FSYNC, fd);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sync));
    ASTIA_CHECK(capture.result(0) == 0);

    astia_sqe truncate = sqe_for(OP_FTRUNCATE, fd);

    truncate.offset = 9;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, truncate));
    ASTIA_CHECK(capture.result(1) == 0);
    ASTIA_CHECK(node->size_value == 9);
}

ASTIA_TEST(aio_filesystem_ftruncate_directory_is_eisdir) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* node = new aio_test::fake_file(fs::file_type::directory);

    const i32 fd = install_descriptor(aio_test::make_open_file(node));

    ASTIA_CHECK(submit_ftruncate(fd, 0) == -EISDIR);
    ASTIA_CHECK(node->size_value == 0);
}

ASTIA_TEST(aio_filesystem_ftruncate_fifo_is_einval) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* node = new aio_test::fake_file(fs::file_type::fifo);

    const i32 fd = install_descriptor(aio_test::make_open_file(node, ASTIA_AIO_O_RDWR));

    ASTIA_CHECK(submit_ftruncate(fd, 0) == -EINVAL);
}

ASTIA_TEST(aio_filesystem_ftruncate_regular_file_grows_and_shrinks) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* node = new aio_test::fake_file;

    node->size_value = 5;

    const i32 fd = install_descriptor(aio_test::make_open_file(node, ASTIA_AIO_O_RDWR));

    ASTIA_CHECK(submit_ftruncate(fd, 12) == 0);
    ASTIA_CHECK(node->size_value == 12);
    ASTIA_CHECK(submit_ftruncate(fd, 3) == 0);
    ASTIA_CHECK(node->size_value == 3);
}

ASTIA_TEST(aio_filesystem_openat_truncate_directory_is_eisdir) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/shared", 0777, uid_t{0}, gid_t{0});

    char path[] = "/shared";

    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_TRUNC) == -EISDIR);
    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_RDONLY | ASTIA_AIO_O_TRUNC) == -EISDIR);
    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_DIRECTORY) ==
                -EISDIR);
    ASTIA_CHECK(submit_openat(path, ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_TRUNC |
                                        ASTIA_AIO_O_DIRECTORY) == -EISDIR);
}

ASTIA_TEST(aio_filesystem_statx_parks_metadata_and_another_sqe_completes) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::regular));

    auto* node = new aio_test::fake_file;

    set_open_file(aio_test::make_open_file(node));

    astia::core::completion<long> gate;

    set_node_info_gate(&gate);

    char path[] = "/tmp/parked-statx";

    astia_stat           out{};
    cq_capture           first;
    aio::ring::ring_slot first_slot{};
    astia_sqe            statx = sqe_for(OP_STATX);

    statx.address = reinterpret_cast<u64>(path);
    statx.offset  = reinterpret_cast<u64>(&out);
    statx.length  = sizeof out;

    ASTIA_CHECK(aio::registry::dispatch(first_slot, &first.ring, statx));
    ASTIA_CHECK(first.count() == 0);

    char other_path[] = "/tmp/other";

    cq_capture           other;
    aio::ring::ring_slot other_slot{};
    astia_sqe            open = sqe_for(OP_OPENAT);

    open.address = reinterpret_cast<u64>(other_path);

    ASTIA_CHECK(aio::registry::dispatch(other_slot, &other.ring, open));
    ASTIA_CHECK(other.count() == 1);

    ASTIA_CHECK(gate.complete(0));
    ASTIA_CHECK(first.count() == 1);
    ASTIA_CHECK(first.result(0) == 0);

    clear_node_info_gate();
}

ASTIA_TEST(aio_filesystem_statx_resumes_with_slot_owner_in_foreign_context) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::regular));

    auto* node = new aio_test::fake_file;

    set_open_file(aio_test::make_open_file(node));

    astia::core::completion<long> gate;

    set_node_info_gate(&gate);

    astia_stat out{};

    char path[] = "/tmp/aio-foreign-statx";

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    bind_slot_owner(slot);
    expect_memory_owner_from_current();

    astia_sqe statx = sqe_for(OP_STATX);

    statx.address = reinterpret_cast<u64>(path);
    statx.offset  = reinterpret_cast<u64>(&out);
    statx.length  = sizeof out;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, statx));
    ASTIA_CHECK(capture.count() == 0);

    set_defer_resumes(true);
    ASTIA_CHECK(gate.complete_deferred(0));
    clear_current_process();
    ASTIA_CHECK(drain_deferred_resumes() >= 1);

    ASTIA_CHECK(capture.count() == 1);
    ASTIA_CHECK(capture.result(0) == 0);

    clear_expected_memory_owner();
    clear_node_info_gate();
}

ASTIA_TEST(aio_filesystem_statx_cancel_reaches_parked_metadata) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::regular));

    auto* node = new aio_test::fake_file;

    set_open_file(aio_test::make_open_file(node));

    astia::core::completion<long> gate;

    set_node_info_gate(&gate);

    char path[] = "/tmp/canceled-statx";

    astia_stat           out{};
    cq_capture           first;
    aio::ring::ring_slot first_slot{};
    astia_sqe            statx = sqe_for(OP_STATX);

    statx.address   = reinterpret_cast<u64>(path);
    statx.offset    = reinterpret_cast<u64>(&out);
    statx.length    = sizeof out;
    statx.user_data = 0x1234;

    ASTIA_CHECK(aio::registry::dispatch(first_slot, &first.ring, statx));
    ASTIA_CHECK(first.count() == 0);

    astia_sqe cancel_sqe{};

    cancel_sqe.op        = OP_CANCEL;
    cancel_sqe.offset    = 0x1234;
    cancel_sqe.user_data = 0x5678;

    // The same ring and slot: cancel finds its target in this slot's parked
    // operation table.
    ASTIA_CHECK(aio::registry::dispatch(first_slot, &first.ring, cancel_sqe));

    // Resume the parked metadata read: the operation's cancellation token
    // must have reached the filesystem entry point.
    ASTIA_CHECK(gate.complete(0));
    ASTIA_CHECK(node_info_token_was_canceled());

    clear_node_info_gate();
}

ASTIA_TEST(aio_filesystem_statx_reports_directory_identity) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(
        fs::file_mode(fs::file_type::directory, fs::default_directory_permissions));
    set_directory("/tmp/first", 0755, uid_t{0}, gid_t{0});
    set_node_identity("/tmp/first", 7, 4242);
    set_directory("/tmp/second", 0755, uid_t{0}, gid_t{0});
    set_node_identity("/tmp/second", 7, 9001);

    char first_path[]  = "/tmp/first";
    char second_path[] = "/tmp/second";

    astia_stat first{};
    astia_stat second{};

    ASTIA_CHECK(submit_statx(first_path, -1, 0, &first) == 0);
    ASTIA_CHECK(submit_statx(second_path, -1, 0, &second) == 0);
    ASTIA_CHECK(first.dev == 7);
    ASTIA_CHECK(first.ino == 4242);
    ASTIA_CHECK(second.dev == 7);
    ASTIA_CHECK(second.ino == 9001);
    ASTIA_CHECK(first.ino != second.ino);
}

ASTIA_TEST(aio_filesystem_statx_reports_implicit_directory_identity) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_identity("/tmp/implicit", 5, 123);

    char path[] = "/tmp/implicit";

    astia_stat stat{};

    ASTIA_CHECK(submit_statx(path, -1, 0, &stat) == 0);
    ASTIA_CHECK(stat.dev == 5);
    ASTIA_CHECK(stat.ino == 123);
}

ASTIA_TEST(aio_filesystem_statx_reports_symlink_identity) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(fs::file_mode(fs::file_type::symlink, fs::default_symlink_permissions));
    set_node_identity("/tmp/link", 3, 77);

    char path[] = "/tmp/link";

    astia_stat stat{};

    ASTIA_CHECK(submit_statx(path, -1, STATX_NOFOLLOW, &stat) == 0);
    ASTIA_CHECK(stat.dev == 3);
    ASTIA_CHECK(stat.ino == 77);
}

ASTIA_TEST(aio_filesystem_statx_socket_node_never_opens_endpoint) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(fs::file_mode(fs::file_type::socket, fs::file_permissions(0777)));
    set_node_identity("/tmp/stat_socket", 5, 91);

    char path[] = "/tmp/stat_socket";

    astia_stat followed{};
    astia_stat unfollowed{};

    ASTIA_CHECK(submit_statx(path, -1, 0, &followed) == 0);
    ASTIA_CHECK(submit_statx(path, -1, STATX_NOFOLLOW, &unfollowed) == 0);
    ASTIA_CHECK(open_path_calls() == 0);

    ASTIA_CHECK((followed.mode & 0170000u) == 0140000u);
    ASTIA_CHECK((followed.mode & 0777u) == 0777u);
    ASTIA_CHECK(followed.dev == 5);
    ASTIA_CHECK(followed.ino == 91);
    ASTIA_CHECK(unfollowed.mode == followed.mode);
    ASTIA_CHECK(unfollowed.dev == followed.dev);
    ASTIA_CHECK(unfollowed.ino == followed.ino);
}

ASTIA_TEST(aio_filesystem_statx_fstat_uses_handle_device) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_identity("/tmp/node", 9, 123);

    auto file = aio_test::make_open_file(new aio_test::fake_file);

    file->set_path("/tmp/node");

    const i32 fd = install_descriptor(file);

    astia_stat           stat{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_STATX, fd);

    sqe.offset = reinterpret_cast<u64>(&stat);
    sqe.length = sizeof(stat);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(stat.dev == 9);
    ASTIA_CHECK(stat.ino == 123);
}

ASTIA_TEST(aio_filesystem_statx_fstat_unseekable_reports_zero_size) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* node = new aio_test::fake_file;

    // A tty, pipe or socket has no byte size: the base file reports ESPIPE,
    // which fstat must treat as metadata (st_size 0), not an error.
    node->size_value = -ESPIPE;

    const i32 fd = install_descriptor(aio_test::make_open_file(node));

    astia_stat           stat{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_STATX, fd);

    sqe.offset = reinterpret_cast<u64>(&stat);
    sqe.length = sizeof(stat);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(stat.size == 0);
    ASTIA_CHECK(stat.blocks == 0);
}

ASTIA_TEST(aio_filesystem_statx_fstat_path_only_handle_uses_node_identity) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_owner("/dev/pts", uid_t{1000}, gid_t{2000});
    set_node_identity("/dev/pts", 4, 4242);

    const i32 fd = install_descriptor(path_only_directory("/dev/pts"));

    astia_stat           stat{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_STATX, fd);

    sqe.offset = reinterpret_cast<u64>(&stat);
    sqe.length = sizeof(stat);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(stat.dev == 4);
    ASTIA_CHECK(stat.ino == 4242);
    ASTIA_CHECK(stat.nlink == 1);
    ASTIA_CHECK(stat.uid == 1000);
    ASTIA_CHECK(stat.gid == 2000);
    ASTIA_CHECK(stat.size == 0);
}

ASTIA_TEST(aio_filesystem_statx_fstat_path_only_handle_without_path_is_rejected) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    const i32 fd =
        install_descriptor(mm::share<fs::open_file>(mm::shptr<fs::file>{}, 0u));

    astia_stat           stat{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_STATX, fd);

    sqe.offset = reinterpret_cast<u64>(&stat);
    sqe.length = sizeof(stat);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == -ENOSYS);
}

ASTIA_TEST(aio_filesystem_statx_reports_production_size) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* node = new aio_test::fake_file;

    node->size_value          = 37;
    node->recorded_timestamps = fs::file_timestamps{11, 12, 21, 22, 31, 32};

    const auto file = aio_test::make_open_file(node, ASTIA_AIO_O_RDWR);

    const i32 fd = install_descriptor(file);

    astia_stat           stat{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_STATX, fd);

    sqe.offset = reinterpret_cast<u64>(&stat);
    sqe.length = sizeof(stat);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(stat.size == 37);
    ASTIA_CHECK(stat.atime_sec == 11 && stat.atime_nsec == 12);
    ASTIA_CHECK(stat.mtime_sec == 21 && stat.mtime_nsec == 22);
    ASTIA_CHECK(stat.ctime_sec == 31 && stat.ctime_nsec == 32);
}

ASTIA_TEST(aio_filesystem_statx_reports_device_rdev) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode("/tmp/probe", fs::file_mode(fs::file_type::character,
                                              fs::default_character_device_permissions));
    set_node_identity("/tmp/probe", 7, 0x55);
    set_open_file(
        aio_test::make_open_file(new aio_test::fake_file(fs::file_type::character)));

    char probe[] = "/tmp/probe";

    astia_stat device{};

    ASTIA_CHECK(submit_statx(probe, -1, 0, &device) == 0);
    ASTIA_CHECK(device.rdev == 0x55);

    set_node_mode("/tmp/plain",
                  fs::file_mode(fs::file_type::regular, fs::default_file_permissions));
    set_node_identity("/tmp/plain", 7, 0x56);
    set_open_file(
        aio_test::make_open_file(new aio_test::fake_file(fs::file_type::regular)));

    char plain[] = "/tmp/plain";

    astia_stat regular{};

    ASTIA_CHECK(submit_statx(plain, -1, 0, &regular) == 0);
    ASTIA_CHECK(regular.rdev == 0);
}

ASTIA_TEST(aio_filesystem_readdir_descriptor_requires_read_access) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    astia_dirent entry{};

    const i32 write_only = install_descriptor(aio_test::make_open_file(
        new aio_test::fake_file(fs::file_type::directory), ASTIA_AIO_O_WRONLY));

    ASTIA_CHECK(submit_readdir(write_only, &entry, 0) == -EBADF);

    clear_descriptor(write_only);

    const i32 read_only = install_descriptor(aio_test::make_open_file(
        new aio_test::fake_file(fs::file_type::directory), ASTIA_AIO_O_RDONLY));

    ASTIA_CHECK(submit_readdir(read_only, &entry, 0) == 1);
    ASTIA_CHECK(entry.namelen == 1);
    ASTIA_CHECK(entry.name[0] == 'x');

    clear_descriptor(read_only);

    const i32 read_write = install_descriptor(aio_test::make_open_file(
        new aio_test::fake_file(fs::file_type::directory), ASTIA_AIO_O_RDWR));

    ASTIA_CHECK(submit_readdir(read_write, &entry, 0) == 1);

    clear_descriptor(read_write);

    const i32 regular = install_descriptor(aio_test::make_open_file(
        new aio_test::fake_file(fs::file_type::regular), ASTIA_AIO_O_RDONLY));

    ASTIA_CHECK(submit_readdir(regular, &entry, 0) == -ENOTDIR);

    clear_descriptor(regular);

    const i32 write_regular = install_descriptor(aio_test::make_open_file(
        new aio_test::fake_file(fs::file_type::regular), ASTIA_AIO_O_WRONLY));

    ASTIA_CHECK(submit_readdir(write_regular, &entry, 0) == -ENOTDIR);

    clear_descriptor(write_regular);

    ASTIA_CHECK(submit_readdir(regular, &entry, 0) == -EBADF);
}

ASTIA_TEST(aio_filesystem_openat_directory_read_only_readdir) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(fs::file_mode(fs::file_type::directory, fs::file_permissions(0755)));
    set_directory("/shared", 0755, uid_t{0}, gid_t{0});
    set_open_file(aio_test::make_open_file(
        new aio_test::fake_file(fs::file_type::directory), ASTIA_AIO_O_RDONLY));

    char path[] = "/shared";

    const i32 fd = submit_openat(path, ASTIA_AIO_O_RDONLY | ASTIA_AIO_O_DIRECTORY);

    ASTIA_CHECK(fd >= 3);

    astia_dirent entry{};

    ASTIA_CHECK(submit_readdir(fd, &entry, 0) == 1);
}

ASTIA_TEST(aio_filesystem_readdir_reports_posix_d_type_values) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    const i32 fd = install_descriptor(
        aio_test::make_open_file(new aio_test::fake_file(fs::file_type::directory)));

    struct type_case {
        fs::file_type type;
        u32           d_type;
    };

    const type_case cases[] = {
        {fs::file_type::unknown, 0},   {fs::file_type::fifo, 1},
        {fs::file_type::character, 2}, {fs::file_type::directory, 4},
        {fs::file_type::block, 6},     {fs::file_type::regular, 8},
        {fs::file_type::symlink, 10},  {fs::file_type::socket, 12},
    };

    for (const type_case& item : cases) {
        set_node_mode(fs::file_mode(item.type, fs::default_file_permissions));

        astia_dirent entry{};

        ASTIA_CHECK(submit_readdir(fd, &entry, 0) == 1);
        ASTIA_CHECK(entry.type == item.d_type);
        ASTIA_CHECK(entry.namelen == 1);
        ASTIA_CHECK(entry.name[0] == 'x' && entry.name[1] == '\0');
    }
}

ASTIA_TEST(aio_filesystem_readdir_reports_entry_inode) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory_entry_inode(4242);

    const auto file =
        aio_test::make_open_file(new aio_test::fake_file(fs::file_type::directory));

    const i32 fd = install_descriptor(file);

    astia_dirent         entry{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_READDIR, fd);

    sqe.address  = reinterpret_cast<u64>(&entry);
    sqe.op_flags = ASTIA_AIO_READDIR_FD;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 1);
    ASTIA_CHECK(entry.ino == 4242);
}

ASTIA_TEST(aio_filesystem_chown_owner_sentinel_keeps_existing_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1234});
    set_node_owner("/owned", uid_t{1000}, gid_t{4242});

    char path[] = "/owned";

    ASTIA_CHECK(submit_chown_path(path, 0xffffffffu, 1234) == 0);

    const chown_record& call = last_chown_path();

    ASTIA_CHECK(call.called);
    ASTIA_CHECK(call.uid == uid_t{1000});
    ASTIA_CHECK(call.gid == gid_t{1234});
}

ASTIA_TEST(aio_filesystem_chown_group_sentinel_keeps_existing_group) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_owner("/owned", uid_t{1000}, gid_t{4242});

    char path[] = "/owned";

    ASTIA_CHECK(submit_chown_path(path, 1000, 0xffffffffull) == 0);

    const chown_record& call = last_chown_path();

    ASTIA_CHECK(call.called);
    ASTIA_CHECK(call.uid == uid_t{1000});
    ASTIA_CHECK(call.gid == gid_t{4242});
}

ASTIA_TEST(aio_filesystem_chown_rejects_ids_above_32_bits) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_owner("/owned", uid_t{1000}, gid_t{1000});

    char path[] = "/owned";

    ASTIA_CHECK(submit_chown_path(path, 1000, 0x100000000ull) == -EINVAL);
    ASTIA_CHECK(!last_chown_path().called);
}

ASTIA_TEST(aio_filesystem_chown_rejects_target_swapped_after_check) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_file("/tmp/slot", 0644, uid_t{1000}, gid_t{1000});
    set_node_identity("/tmp/slot", 7, 42);
    set_file("/tmp/original", 0644, uid_t{1000}, gid_t{1000});
    set_node_identity("/tmp/original", 7, 42);

    chown_swap_armed = true;

    ASTIA_CHECK(fs::events::chown_checked::add("issue1002", core::hook::priority::normal,
                                               &swap_chown_target));

    char path[] = "/tmp/slot";

    ASTIA_CHECK(submit_chown_path(path, 0xffffffffu, 0xffffffffull) == -EAGAIN);
    ASTIA_CHECK(!last_chown_path().called);

    ASTIA_CHECK(fs::node_uid("/tmp/original") == uid_t{1000});
    ASTIA_CHECK(fs::node_gid("/tmp/original") == gid_t{1000});
    ASTIA_CHECK(fs::node_uid("/tmp/slot") == uid_t{0});
    ASTIA_CHECK(fs::node_gid("/tmp/slot") == gid_t{0});

    ASTIA_CHECK(fs::events::chown_checked::remove("issue1002"));

    chown_swap_armed = false;

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_fchown_owner_sentinel_keeps_existing_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1234});

    auto* node = new aio_test::fake_file;

    node->uid_value = uid_t{1000};
    node->gid_value = gid_t{4242};

    const i32 fd = install_descriptor(aio_test::make_open_file(node, ASTIA_AIO_O_RDWR));

    ASTIA_CHECK(fd >= 3);
    ASTIA_CHECK(submit_fchown(fd, 0xffffffffu, 1234) == 0);
    ASTIA_CHECK(node->chown_called);
    ASTIA_CHECK(node->chown_uid == uid_t{1000});
    ASTIA_CHECK(node->chown_gid == gid_t{1234});
}

ASTIA_TEST(aio_filesystem_fchown_group_sentinel_keeps_existing_group) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});

    auto* node = new aio_test::fake_file;

    node->uid_value = uid_t{1000};
    node->gid_value = gid_t{4242};

    const i32 fd = install_descriptor(aio_test::make_open_file(node, ASTIA_AIO_O_RDWR));

    ASTIA_CHECK(fd >= 3);
    ASTIA_CHECK(submit_fchown(fd, 1000, 0xffffffffull) == 0);
    ASTIA_CHECK(node->chown_called);
    ASTIA_CHECK(node->chown_uid == uid_t{1000});
    ASTIA_CHECK(node->chown_gid == gid_t{4242});
}

ASTIA_TEST(aio_filesystem_fchown_path_only_handle_uses_node_owner) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1234});
    set_node_owner("/dev/pts", uid_t{1000}, gid_t{4242});

    const i32 fd = install_descriptor(path_only_directory("/dev/pts"));

    ASTIA_CHECK(fd >= 3);
    ASTIA_CHECK(submit_fchown(fd, 0xffffffffu, 1234) == 0);

    const chown_record& call = last_chown_path();

    ASTIA_CHECK(call.called);
    ASTIA_CHECK(call.uid == uid_t{1000});
    ASTIA_CHECK(call.gid == gid_t{1234});
    ASTIA_CHECK(call.follow_final);
}

ASTIA_TEST(aio_filesystem_fchown_path_only_handle_checks_node_permissions) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_owner("/dev/pts", uid_t{0}, gid_t{0});

    const i32 fd = install_descriptor(path_only_directory("/dev/pts"));

    ASTIA_CHECK(fd >= 3);
    ASTIA_CHECK(submit_fchown(fd, 0xffffffffu, 0xffffffffull) == -EPERM);
    ASTIA_CHECK(!last_chown_path().called);
}

ASTIA_TEST(aio_filesystem_fchown_path_only_handle_without_path_is_rejected) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});

    const i32 fd =
        install_descriptor(mm::share<fs::open_file>(mm::shptr<fs::file>{}, 0u));

    ASTIA_CHECK(fd >= 3);
    ASTIA_CHECK(submit_fchown(fd, 0xffffffffu, 0xffffffffull) == -ENOSYS);
    ASTIA_CHECK(!last_chown_path().called);
}

ASTIA_TEST(aio_filesystem_utimensat_applies_requested_times) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode("/file",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0644)));
    set_node_owner("/file", uid_t{0}, gid_t{0});

    astia_timespec times[2] = {{1234, 111}, {5678, 222}};

    char path[] = "/file";

    clear_touch_record();

    ASTIA_CHECK(submit_utimensat_times(path, AT_FDCWD, times, 0) == 0);
    ASTIA_CHECK(touch_called());
    ASTIA_CHECK(__builtin_strcmp(last_touch().path, "/file") == 0);
    ASTIA_CHECK(last_touch().follow_final);
    ASTIA_CHECK(last_touch().times.atime_sec == 1234);
    ASTIA_CHECK(last_touch().times.atime_nsec == 111);
    ASTIA_CHECK(last_touch().times.mtime_sec == 5678);
    ASTIA_CHECK(last_touch().times.mtime_nsec == 222);
}

ASTIA_TEST(aio_filesystem_utimensat_null_times_use_realtime) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode("/file",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0644)));
    set_node_owner("/file", uid_t{0}, gid_t{0});

    char path[] = "/file";

    clear_touch_record();

    ASTIA_CHECK(submit_utimensat_times(path, AT_FDCWD, nullptr, 0) == 0);
    ASTIA_CHECK(touch_called());
    ASTIA_CHECK(last_touch().times.atime_sec == 100);
    ASTIA_CHECK(last_touch().times.mtime_sec == 100);
}

ASTIA_TEST(aio_filesystem_utimensat_honours_omit) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode("/file",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0000)));
    set_node_owner("/file", uid_t{0}, gid_t{0});
    set_process_credentials(uid_t{1000}, gid_t{1000});

    char path[] = "/file";

    astia_timespec omit_both[2] = {
        {0, ASTIA_UTIME_OMIT},
        {0, ASTIA_UTIME_OMIT},
    };

    clear_touch_record();

    ASTIA_CHECK(submit_utimensat_times(path, AT_FDCWD, omit_both, 0) == 0);
    ASTIA_CHECK(!touch_called());

    astia_timespec omit_atime[2] = {
        {0, ASTIA_UTIME_OMIT},
        {4321, 7},
    };

    clear_touch_record();

    ASTIA_CHECK(submit_utimensat_times(path, AT_FDCWD, omit_atime, 0) == -EPERM);

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_utimensat_accepts_dirfd_and_nofollow) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_directory("/base", 0755, uid_t{0}, gid_t{0});
    set_node_mode("/base/file",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0644)));
    set_node_owner("/base/file", uid_t{0}, gid_t{0});

    auto directory =
        aio_test::make_open_file(new aio_test::fake_file(fs::file_type::directory));

    directory->set_path("/base");

    const i32 fd = install_descriptor(directory);

    ASTIA_CHECK(fd >= 3);

    astia_timespec times[2] = {{1111, 0}, {2222, 0}};

    char path[] = "file";

    clear_touch_record();

    ASTIA_CHECK(submit_utimensat_times(path, fd, times, AT_SYMLINK_NOFOLLOW) == 0);
    ASTIA_CHECK(__builtin_strcmp(last_touch().path, "/base/file") == 0);
    ASTIA_CHECK(!last_touch().follow_final);

    ASTIA_CHECK(submit_utimensat_times(path, 0x40000000, times, 0) == -EBADF);
}

ASTIA_TEST(aio_filesystem_utimensat_checks_permissions) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_process_credentials(uid_t{1000}, gid_t{1000});
    set_node_mode("/private",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0600)));
    set_node_owner("/private", uid_t{0}, gid_t{0});
    set_node_mode("/shared",
                  fs::file_mode(fs::file_type::regular, fs::file_permissions(0666)));
    set_node_owner("/shared", uid_t{0}, gid_t{0});

    astia_timespec explicit_times[2] = {{10, 0}, {20, 0}};

    char private_path[] = "/private";
    char shared_path[]  = "/shared";

    clear_touch_record();

    ASTIA_CHECK(submit_utimensat_times(private_path, AT_FDCWD, explicit_times, 0) ==
                -EPERM);
    ASTIA_CHECK(!touch_called());

    clear_touch_record();

    ASTIA_CHECK(submit_utimensat_times(private_path, AT_FDCWD, nullptr, 0) == -EACCES);
    ASTIA_CHECK(!touch_called());

    clear_touch_record();

    ASTIA_CHECK(submit_utimensat_times(shared_path, AT_FDCWD, nullptr, 0) == 0);
    ASTIA_CHECK(touch_called());

    astia_timespec omit_both[2] = {
        {0, ASTIA_UTIME_OMIT},
        {0, ASTIA_UTIME_OMIT},
    };

    clear_touch_record();

    ASTIA_CHECK(submit_utimensat_times(private_path, AT_FDCWD, omit_both, 0) == 0);
    ASTIA_CHECK(!touch_called());

    restore_credentials();
}

ASTIA_TEST(aio_filesystem_errors_stay_on_production_path) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            close = sqe_for(OP_CLOSE, 99);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, close));
    ASTIA_CHECK(capture.result(0) == -EBADF);

    set_memory_allowed(false);

    char path[] = "/tmp/aio";

    astia_sqe openat = sqe_for(OP_OPENAT);

    openat.address = reinterpret_cast<u64>(path);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, openat));
    ASTIA_CHECK(capture.result(1) == -EFAULT);
}

ASTIA_TEST(aio_parent_permission_handles_long_paths) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    char parent[400]{};

    parent[0] = '/';

    for (u32 i = 1; i < 301; ++i) {
        parent[i] = 'a';
    }

    set_directory(parent, 0755, uid_t{0}, gid_t{0});

    char path[420]{};

    for (u32 i = 0; i < 301; ++i) {
        path[i] = parent[i];
    }

    const char suffix[] = "/child";

    for (u32 i = 0; i < sizeof(suffix); ++i) {
        path[301 + i] = suffix[i];
    }

    ASTIA_CHECK(
        aio::dispatch::parent_writable_sync(astia::proc::current_process(), path));
    ASTIA_CHECK(
        aio::dispatch::parent_searchable_sync(astia::proc::current_process(), path));
}

ASTIA_TEST(aio_filesystem_ioctl_describes_driver_requests) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* node = new module_ioctl_file;

    const i32 fd = install_descriptor(
        mm::share<fs::open_file>(mm::shptr<fs::file>(node), ASTIA_AIO_O_RDWR));

    ASTIA_CHECK(fd >= 0);

    astia::u32 nested_input  = 7;
    astia::u32 nested_output = 0;

    module_ioctl_payload payload{};

    payload.input          = 5;
    payload.output         = 0;
    payload.input_pointer  = reinterpret_cast<astia::u64>(&nested_input);
    payload.output_pointer = reinterpret_cast<astia::u64>(&nested_output);

    ASTIA_CHECK(submit_ioctl(fd, module_ioctl_request, &payload, sizeof payload) == 0);
    ASTIA_CHECK(payload.output == 12);
    ASTIA_CHECK(nested_output == 13);

    auto* default_node = new module_default_ioctl_file;

    const i32 default_fd = install_descriptor(
        mm::share<fs::open_file>(mm::shptr<fs::file>(default_node), ASTIA_AIO_O_RDWR));

    ASTIA_CHECK(default_fd >= 0);

    module_ioctl_payload default_payload{};

    default_payload.input = 9;

    ASTIA_CHECK(submit_ioctl(default_fd, module_ioctl_default_request, &default_payload,
                             sizeof default_payload) == 77);
    ASTIA_CHECK(default_payload.output == 109);

    module_ioctl_payload bad_size = payload;

    ASTIA_CHECK(submit_ioctl(fd, module_ioctl_request, &bad_size, sizeof bad_size - 1) ==
                -EFAULT);
    ASTIA_CHECK(submit_ioctl(fd, module_ioctl_unknown, &payload, sizeof payload) ==
                -ENOTTY);

    payload.input_pointer = 0;

    ASTIA_CHECK(submit_ioctl(fd, module_ioctl_request, &payload, sizeof payload) ==
                -EFAULT);

    clear_descriptor(fd);
    clear_descriptor(default_fd);
}
