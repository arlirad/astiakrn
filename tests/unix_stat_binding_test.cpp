#include "support/arena.hpp"
#include "support/test.hpp"

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif

#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/fs.hpp>
#include <astia/fs/socket.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/strings.hpp>

#include "../src/fs/filesystem.hpp"
#include "../src/fs/node.hpp"
#include "../src/io/aio/handler.hpp"
#include "../src/io/aio/ring.hpp"
#include "../src/ipc/unix_socket.hpp"
#include "../src/proc/proc.hpp"
#include "../src/proc/process.hpp"

namespace astia::proc {
    namespace {
        process* host_current = nullptr;
    }

    void set_host_current_process(process* value) {
        host_current = value;
    }

    process* current_process() {
        return host_current;
    }

    thread* current_thread() {
        return nullptr;
    }

    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }
} // namespace astia::proc

namespace astia::io::aio {
    namespace {
        user_memory_adapter host_memory_adapter{};
    }

    void set_user_memory_adapter(const user_memory_adapter& adapter) {
        host_memory_adapter = adapter;
    }

    const user_memory_adapter& user_memory() {
        return host_memory_adapter;
    }
} // namespace astia::io::aio

namespace astia::io::aio::operations {
    extern const operation_descriptor statx_descriptor;
} // namespace astia::io::aio::operations

namespace {
    using namespace astia;

    namespace aio = astia::io::aio;

    constexpr char socket_path[] = "/tmp/statx_socket_binding";

    alignas(16) u8 heap_storage[256_kib];

    bool no_mapping(u64, u64) {
        return true;
    }

    void initialize_runtime() {
        static bool initialized = false;
        if (initialized)
            return;

        astia_test::map_arena();

        mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size, mm::memory_type::usable);
        mm::kernel_frames().init(map);
        mm::heap::configure(heap_storage, sizeof heap_storage, no_mapping);
        ASTIA_CHECK(mm::heap::init());

        initialized = true;
    }

    struct host_process_storage {
        alignas(proc::process) unsigned char bytes[sizeof(proc::process)];
    };

    host_process_storage process_storage;
    proc::process*       host_process = nullptr;

    void install_host_process() {
        static bool installed = false;
        if (installed)
            return;

        auto* value = ::new (static_cast<void*>(process_storage.bytes))
            proc::process(pid_from_raw(1), pid_from_raw(0), "unix-stat-binding-test");

        host_process = value;

        proc::set_host_current_process(value);

        installed = true;
    }

    void initialize_user_memory() {
        static bool initialized = false;
        if (initialized)
            return;

        aio::user_memory_adapter adapter{};

        adapter.user_span_ok = [](proc::process*, span<u8> range) {
            return range.data() != nullptr;
        };
        adapter.user_span_writable_ok = [](proc::process*, span<u8> range) {
            return range.data() != nullptr;
        };
        adapter.kernel_span_ok = [](span<u8> range) { return range.data() != nullptr; };
        adapter.copy_in        = [](proc::process*, void* destination, span<u8> source) {
            __builtin_memcpy(destination, source.data(), source.size());

            return true;
        };
        adapter.copy_in_string = [](proc::process*, span<char> destination,
                                    span<u8> source) {
            if (source.data() == nullptr || destination.data() == nullptr ||
                destination.empty())
                return false;

            const usz limit = source.empty() ? destination.size() : source.size();

            const char* text = reinterpret_cast<const char*>(source.data());

            for (usz i = 0; i < limit && i < destination.size(); ++i) {
                destination.data()[i] = text[i];

                if (text[i] == '\0')
                    return true;
            }

            return false;
        };
        adapter.copy_out = [](proc::process*, span<u8> destination, const void* source) {
            __builtin_memcpy(destination.data(), source, destination.size());

            return true;
        };

        aio::set_user_memory_adapter(adapter);

        initialized = true;
    }

    astia_sockaddr path_address(const char* path) {
        astia_sockaddr address{};

        u32 length = 0;

        while (path[length] != '\0' && length < sizeof(address.data) - 1) {
            ++length;
        }

        address.family = AF_UNIX;
        address.len    = 2 + length + 1;

        for (u32 i = 0; i <= length; ++i) {
            address.data[i] = static_cast<u8>(path[i]);
        }

        return address;
    }

    i32 stat_path(const char* path, u32 flags, astia_stat* out) {
        aio::ring::ring_slot slot{};
        astia_sqe            sqe{};

        sqe.op       = OP_STATX;
        sqe.fd       = -1;
        sqe.address  = reinterpret_cast<u64>(path);
        sqe.offset   = reinterpret_cast<u64>(out);
        sqe.length   = sizeof *out;
        sqe.op_flags = flags;

        auto task = aio::operations::statx_descriptor.entry(slot, nullptr, sqe, {});

        while (!task.done()) {
            ASTIA_CHECK(task.resume());
        }

        ASTIA_CHECK(!task.failed());
        ASTIA_CHECK(task.value() != nullptr);

        return task.value()->value();
    }

    i32 stat_fd(i32 fd, astia_stat* out) {
        aio::ring::ring_slot slot{};
        astia_sqe            sqe{};

        sqe.op     = OP_STATX;
        sqe.fd     = fd;
        sqe.offset = reinterpret_cast<u64>(out);
        sqe.length = sizeof *out;

        auto task = aio::operations::statx_descriptor.entry(slot, nullptr, sqe, {});

        while (!task.done()) {
            ASTIA_CHECK(task.resume());
        }

        ASTIA_CHECK(!task.failed());
        ASTIA_CHECK(task.value() != nullptr);

        return task.value()->value();
    }

    mm::shptr<fs::open_file> make_listener() {
        mm::shptr<fs::open_file> listener;

        if (fs::create_unix_socket(listener, SOCK_STREAM) != 0 || !listener)
            return {};

        auto operations = listener->parent()->as_stream_sock();
        if (!operations)
            return {};

        const astia_sockaddr address = path_address(socket_path);

        if (operations->bind(address, socket_path) != 0 || operations->listen(1) != 0)
            return {};

        return listener;
    }

    bool binding_present() {
        mm::shptr<fs::file> endpoint;

        return fs::lookup_vfs_socket(socket_path, endpoint) == 0 && endpoint;
    }

    bool connect_once() {
        mm::shptr<fs::open_file> client;

        if (fs::create_unix_socket(client, SOCK_STREAM) != 0 || !client)
            return false;

        auto operations = client->parent()->as_stream_sock();

        return operations &&
               operations->connect(path_address(socket_path), socket_path) == 0;
    }
} // namespace

ASTIA_TEST(unix_socketpair_ends_identify_distinctly) {
    initialize_runtime();
    initialize_user_memory();
    install_host_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    ASTIA_CHECK(fs::unix_socketpair(left, right, SOCK_STREAM) == 0);
    ASTIA_CHECK(left && right);
    ASTIA_CHECK(left->parent() && right->parent());

    // fstat(2) through the real statx handler: a real inode and S_IFSOCK,
    // different for the two ends.
    const auto left_fd  = host_process->allocate_descriptor(left, 0);
    const auto right_fd = host_process->allocate_descriptor(right, 0);

    ASTIA_CHECK(left_fd && right_fd);

    astia_stat left_stat{};
    astia_stat right_stat{};

    ASTIA_CHECK(stat_fd(left_fd.value.value, &left_stat) == 0);
    ASTIA_CHECK(stat_fd(right_fd.value.value, &right_stat) == 0);
    ASTIA_CHECK(left_stat.ino != 0);
    ASTIA_CHECK(left_stat.ino != right_stat.ino);
    ASTIA_CHECK((left_stat.mode & 0170000u) == 0140000u);

    // A duplicated descriptor is the same socket.
    auto copy = mm::share<fs::open_file>(*left);

    ASTIA_CHECK(copy && copy->parent()->inode() == left->parent()->inode());

    // getsockname/getpeername succeed on socketpair ends with AF_UNIX.
    auto operations = left->parent()->as_stream_sock();

    ASTIA_CHECK(operations);

    astia_sockaddr local{};
    astia_sockaddr peer{};

    ASTIA_CHECK(operations->local_address(local) == 0);
    ASTIA_CHECK(operations->peer_address(peer) == 0);
    ASTIA_CHECK(local.family == AF_UNIX);
    ASTIA_CHECK(peer.family == AF_UNIX);
    ASTIA_CHECK(local.len == sizeof(u16));

    ASTIA_CHECK(host_process->clear_descriptor(left_fd.value));
    ASTIA_CHECK(host_process->clear_descriptor(right_fd.value));
}

ASTIA_TEST(unix_unconnected_datagram_has_no_peer) {
    initialize_runtime();
    install_host_process();

    mm::shptr<fs::open_file> handle;

    ASTIA_CHECK(fs::create_unix_socket(handle, SOCK_DGRAM) == 0);
    ASTIA_CHECK(handle);

    auto operations = handle->parent()->as_dgram_sock();

    ASTIA_CHECK(operations);

    astia_sockaddr local{};
    astia_sockaddr peer{};

    ASTIA_CHECK(operations->local_address(local) == 0);
    ASTIA_CHECK(local.family == AF_UNIX);
    ASTIA_CHECK(local.len == sizeof(u16));
    ASTIA_CHECK(operations->peer_address(peer) == -ENOTCONN);
}

ASTIA_TEST(unix_bound_socket_reports_its_path) {
    initialize_runtime();
    initialize_user_memory();
    install_host_process();

    ASTIA_CHECK(fs::init());

    auto listener = make_listener();

    ASTIA_CHECK(listener);

    if (!listener) {
        ASTIA_CHECK(fs::unmount_type("/tmp") == 0);

        return;
    }

    auto operations = listener->parent()->as_stream_sock();

    ASTIA_CHECK(operations);

    astia_sockaddr local{};
    astia_sockaddr peer{};

    ASTIA_CHECK(operations->local_address(local) == 0);
    // A listening socket has no peer.
    ASTIA_CHECK(operations->peer_address(peer) == -ENOTCONN);
    ASTIA_CHECK(local.family == AF_UNIX);
    ASTIA_CHECK(local.len == 2 + sizeof(socket_path) - 1 + 1);

    for (u32 i = 0; i < sizeof(socket_path) - 1; ++i) {
        ASTIA_CHECK(local.data[i] == static_cast<u8>(socket_path[i]));
    }

    // fstat on the bound endpoint is a socket with an inode too.
    const auto installed = host_process->allocate_descriptor(listener, 0);

    ASTIA_CHECK(installed);

    astia_stat info{};

    ASTIA_CHECK(stat_fd(installed.value.value, &info) == 0);
    ASTIA_CHECK(info.ino != 0);
    ASTIA_CHECK((info.mode & 0170000u) == 0140000u);
    ASTIA_CHECK(host_process->clear_descriptor(installed.value));

    listener = {};

    ASTIA_CHECK(fs::unmount_type("/tmp") == 0);
}

ASTIA_TEST(unix_stat_binding_survives_metadata_queries) {
    initialize_runtime();
    initialize_user_memory();
    install_host_process();

    ASTIA_CHECK(fs::init());

    auto listener = make_listener();

    ASTIA_CHECK(listener);
    ASTIA_CHECK(binding_present());

    astia_stat info{};

    ASTIA_CHECK(stat_path(socket_path, 0, &info) == 0);
    ASTIA_CHECK((info.mode & 0170000u) == 0140000u);
    ASTIA_CHECK(binding_present());

    ASTIA_CHECK(stat_path(socket_path, STATX_NOFOLLOW, &info) == 0);
    ASTIA_CHECK(binding_present());

    ASTIA_CHECK(connect_once());

    listener = {};

    ASTIA_CHECK(fs::unmount_type("/tmp") == 0);
}

ASTIA_TEST(unix_binding_survives_open_close_of_bound_endpoint) {
    initialize_runtime();
    initialize_user_memory();
    install_host_process();

    ASTIA_CHECK(fs::init());

    auto listener = make_listener();

    ASTIA_CHECK(listener);
    ASTIA_CHECK(binding_present());

    {
        long error = 0;

        auto extra = fs::open(socket_path, 0, &error);

        ASTIA_CHECK(extra);
        ASTIA_CHECK(error == 0);
    }

    ASTIA_CHECK(binding_present());
    ASTIA_CHECK(connect_once());

    listener = {};

    ASTIA_CHECK(fs::unmount_type("/tmp") == 0);
}

ASTIA_TEST(unix_readdir_merges_backend_and_socket_nodes) {
    initialize_runtime();
    initialize_user_memory();
    install_host_process();

    ASTIA_CHECK(fs::init());

    const char backend_path[] = "/tmp/statx_backend_entry";

    (void) fs::remove_path_sync(backend_path, false);

    auto backend =
        fs::open_creating_sync(backend_path, ASTIA_AIO_O_CREAT | ASTIA_AIO_O_WRONLY, {});

    ASTIA_CHECK(backend);

    auto listener = make_listener();

    ASTIA_CHECK(listener);

    bool saw_backend = false;
    bool saw_socket  = false;

    for (u64 index = 0; index < 16; ++index) {
        char name[64]{};

        fs::file_type type = fs::directory_unknown;

        const long rc =
            fs::read_directory_sync("/tmp", index, name, sizeof name, &type, nullptr);
        if (rc == 0)
            break;

        ASTIA_CHECK(rc == 1);

        if (string_equal(name, "statx_backend_entry"))
            saw_backend = true;

        if (string_equal(name, "statx_socket_binding"))
            saw_socket = true;
    }

    ASTIA_CHECK(saw_backend);
    ASTIA_CHECK(saw_socket);

    listener = {};
    backend  = {};

    ASTIA_CHECK(fs::remove_path_sync(backend_path, false) == 0);
    ASTIA_CHECK(fs::unmount_type("/tmp") == 0);
}
