#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/fs/socket.hpp>
#include <astia/resource_limits.hpp>
#include <astia/strings.hpp>

#include "aio_registry_test_support.hpp"
#include "support/aio_test_file.hpp"
#include "support/test.hpp"
#include <io/aio/registry.hpp>
#include <io/aio/ring.hpp>
#include <ipc/unix_socket.hpp>
#include <proc/proc.hpp>

#include <atomic>
#include <thread>

using namespace astia;

namespace {
    namespace aio = astia::io::aio;

    constexpr u32 dgram_queue_capacity  = resource_limits::queue::unix_datagrams;
    constexpr u32 stream_capacity_bytes = 4096;

    template <typename T>
    T drive_task(core::task<T> task) {
        while (!task.done()) {
            ASTIA_CHECK(task.resume());
        }

        ASTIA_CHECK(!task.failed());
        ASTIA_CHECK(task.value() != nullptr);

        return *task.value();
    }

    bool make_dgram_pair(mm::shptr<fs::open_file>& sender,
                         mm::shptr<fs::open_file>& receiver) {
        return fs::unix_socketpair(sender, receiver, SOCK_DGRAM) == 0 && sender &&
               receiver;
    }

    i64 write_datagram(fs::open_file& socket, u8 value) {
        auto task = socket.write(span<const u8>(&value, 1));

        while (!task.done()) {
            task.resume();
        }

        if (task.failed())
            return -1;

        return *task.value();
    }

    i64 read_datagram(fs::open_file& socket, u8& value) {
        auto task = socket.read(span<u8>(&value, 1));

        while (!task.done()) {
            task.resume();
        }

        if (task.failed())
            return -1;

        return *task.value();
    }

    i64 send_empty_datagram(fs::open_file& socket) {
        auto ops = socket.parent()->as_dgram_sock();
        if (!ops)
            return -1;

        return drive_task(ops->sendmsg(span<const u8>{}, nullptr, {}, {}));
    }

    fs::message receive_datagram(fs::open_file& socket, span<u8> output) {
        auto ops = socket.parent()->as_dgram_sock();
        if (!ops)
            return fs::message{-1};

        return drive_task(ops->recvfrom(output));
    }

    bool make_stream_pair(mm::shptr<fs::open_file>& left,
                          mm::shptr<fs::open_file>& right) {
        return fs::unix_socketpair(left, right, SOCK_STREAM) == 0 && left && right;
    }

    i64 fill_stream(fs::open_file& socket) {
        u8 data[stream_capacity_bytes]{};

        for (u32 i = 0; i < stream_capacity_bytes; ++i) {
            data[i] = static_cast<u8>(i);
        }

        auto task = socket.write(span<const u8>(data, sizeof data));

        while (!task.done()) {
            task.resume();
        }

        if (task.failed())
            return -1;

        return *task.value();
    }

    constexpr u32 control_header_bytes = sizeof(astia_cmsghdr);
    constexpr u32 control_alignment    = sizeof(u64);
    constexpr u32 rights_control_bytes =
        (control_header_bytes + sizeof(i32) + control_alignment - 1) &
        ~(control_alignment - 1);

    void write_rights_control(u8* buffer, i32 fd) {
        auto* header = reinterpret_cast<astia_cmsghdr*>(buffer);

        header->cmsg_len   = control_header_bytes + sizeof(i32);
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type  = ASTIA_SCM_RIGHTS;

        __builtin_memcpy(buffer + control_header_bytes, &fd, sizeof fd);
    }

    mm::shptr<fs::unix_control> parse_rights_control(i32 fd) {
        u8 control[rights_control_bytes]{};

        write_rights_control(control, fd);

        mm::shptr<fs::unix_control> parsed;

        if (fs::parse_unix_control(*proc::current_process(),
                                   span<const u8>(control, sizeof control), parsed) < 0)
            return {};

        return parsed;
    }

    i64 send_rights_message(fs::open_file& sender, i32 fd, u8 payload) {
        const auto control = parse_rights_control(fd);
        if (!control)
            return -1;

        auto ops = sender.parent()->as_stream_sock();
        if (!ops)
            return -1;

        return drive_task(ops->sendmsg(span<const u8>(&payload, 1), control));
    }

    struct received_message {
        i64                         length = -1;
        u8                          payload{};
        mm::shptr<fs::unix_control> control{};
    };

    received_message recv_stream_message(fs::stream_sock& socket) {
        received_message result{};

        u8 byte = 0;

        const fs::message message = drive_task(socket.recvmsg(span<u8>(&byte, 1)));

        result.length  = message.length;
        result.payload = byte;
        result.control = message.control;

        return result;
    }

    i32 dispatch_recvmsg(i32 fd, void* data, u32 length, astia_msghdr& header,
                         astia::io::aio::test_support::cq_capture& capture,
                         aio::ring::ring_slot& slot, u32 index) {
        astia_sqe sqe{};

        sqe.op      = OP_RECVMSG;
        sqe.fd      = fd;
        sqe.address = reinterpret_cast<u64>(data);
        sqe.length  = length;
        sqe.offset  = reinterpret_cast<u64>(&header);

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EINVAL;

        return capture.result(index);
    }

    i32 dispatch_sendmsg(i32 fd, const void* data, u32 length, astia_msghdr& header,
                         astia::io::aio::test_support::cq_capture& capture,
                         aio::ring::ring_slot& slot, u32 index) {
        astia_sqe sqe{};

        sqe.op      = OP_SENDMSG;
        sqe.fd      = fd;
        sqe.address = reinterpret_cast<u64>(data);
        sqe.length  = length;
        sqe.offset  = reinterpret_cast<u64>(&header);

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EINVAL;

        return capture.result(index);
    }

    i32 dispatch_recvfrom(i32 fd, void* data, u32 length, astia_sockaddr& address,
                          astia::io::aio::test_support::cq_capture& capture,
                          aio::ring::ring_slot& slot, u32 index) {
        astia_sqe sqe{};

        sqe.op      = OP_RECVFROM;
        sqe.fd      = fd;
        sqe.address = reinterpret_cast<u64>(data);
        sqe.length  = length;
        sqe.offset  = reinterpret_cast<u64>(&address);

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EINVAL;

        return capture.result(index);
    }

    struct dgram_aio_pair {
        mm::shptr<fs::open_file> sender;
        mm::shptr<fs::open_file> receiver;
        i32                      sender_fd   = -1;
        i32                      receiver_fd = -1;
    };

    bool prepare_dgram_aio(dgram_aio_pair& pair) {
        using namespace astia::io::aio::test_support;

        if (!make_dgram_pair(pair.sender, pair.receiver))
            return false;

        pair.sender_fd   = install_descriptor(pair.sender);
        pair.receiver_fd = install_descriptor(pair.receiver);

        return pair.sender_fd >= 3 && pair.receiver_fd >= 3;
    }

    i32 send_rights_datagram(i32 sender_fd, const void* data, u32 length, i32 source_fd) {
        u8 control[rights_control_bytes]{};

        write_rights_control(control, source_fd);

        astia_msghdr header{};

        header.control    = control;
        header.controllen = sizeof control;

        astia::io::aio::test_support::cq_capture capture;
        aio::ring::ring_slot                     slot{};

        return dispatch_sendmsg(sender_fd, data, length, header, capture, slot, 0);
    }

    struct received_rights {
        i32 fd         = -1;
        u32 controllen = 0;
        u32 msg_flags  = 0;
    };

    i32 recv_rights_datagram(i32 receiver_fd, void* data, u32 length, u8* control,
                             u32 capacity, received_rights& result) {
        astia_msghdr header{};

        header.control    = control;
        header.controllen = capacity;

        astia::io::aio::test_support::cq_capture capture;
        aio::ring::ring_slot                     slot{};

        const i32 received =
            dispatch_recvmsg(receiver_fd, data, length, header, capture, slot, 0);

        result.controllen = header.controllen;
        result.msg_flags  = header.msg_flags;

        if (received >= 0 && header.controllen >= control_header_bytes + sizeof(i32))
            __builtin_memcpy(&result.fd, control + control_header_bytes,
                             sizeof result.fd);

        return received;
    }
} // namespace

namespace astia::fs {
    namespace {
        struct path_registration {
            char            path[path_max]{};
            mm::shptr<file> endpoint;
        };

        constexpr u32 registration_capacity = 8;

        path_registration registrations[registration_capacity];
        u32               registration_count;

        std::atomic<bool> lookup_blocked;
        std::atomic<bool> lookup_entered;

        char lookup_last_path[path_max];
        char lookup_required_path[path_max];
        bool lookup_requires_path;
    } // namespace

    mm::shptr<file> unix_lookup_endpoint;

    long register_vfs_socket(const char* path, const mm::shptr<file>& endpoint, uid_t,
                             gid_t, u64*                              generation) {
        for (u32 i = 0; i < registration_count; ++i) {
            if (astia::string_equal(registrations[i].path, path))
                return -EADDRINUSE;
        }

        if (registration_count == registration_capacity)
            return -ENFILE;

        auto& registration = registrations[registration_count++];

        for (u32 i = 0; i < path_max; ++i) {
            registration.path[i] = path[i];

            if (!path[i])
                break;
        }

        registration.endpoint = endpoint;

        if (generation)
            *generation = registration_count;

        return 0;
    }

    long lookup_vfs_socket(const char* path, mm::shptr<file>& endpoint) {
        while (lookup_blocked.load()) {
            lookup_entered.store(true);
            std::this_thread::yield();
        }

        for (u32 i = 0; i < path_max; ++i) {
            lookup_last_path[i] = path[i];

            if (!path[i])
                break;
        }

        if (lookup_requires_path && !astia::string_equal(path, lookup_required_path))
            return -ENOENT;

        if (!unix_lookup_endpoint)
            return -ENOENT;

        endpoint = unix_lookup_endpoint;

        return 0;
    }

    void unregister_vfs_socket(file* endpoint, u64) {
        for (u32 i = 0; i < registration_count; ++i) {
            if (registrations[i].endpoint.get() != endpoint)
                continue;

            for (u32 j = i + 1; j < registration_count; ++j) {
                registrations[j - 1] = registrations[j];
            }

            registrations[--registration_count] = {};

            break;
        }
    }

    long vfs_rename_socket(const char* old_path, const char* new_path, mount*,
                           unix_rename_record* record = nullptr) {
        if (record)
            record->count = 0;

        if (astia::string_equal(old_path, new_path))
            return 0;

        mm::shptr<file> source;

        bool found_target = false;

        for (auto& registration : registrations) {
            if (!registration.endpoint)
                continue;

            if (astia::string_equal(registration.path, old_path))
                source = registration.endpoint;

            if (astia::string_equal(registration.path, new_path))
                found_target = true;
        }

        if (!source)
            return 0;

        if (found_target) {
            for (u32 i = 0; i < registration_count; ++i) {
                if (!astia::string_equal(registrations[i].path, new_path))
                    continue;

                for (u32 j = i + 1; j < registration_count; ++j) {
                    registrations[j - 1] = registrations[j];
                }

                registrations[--registration_count] = {};

                break;
            }
        }

        for (auto& registration : registrations) {
            if (registration.endpoint.get() != source.get())
                continue;

            for (u32 i = 0; i < path_max; ++i) {
                registration.path[i] = new_path[i];

                if (!new_path[i])
                    break;
            }

            break;
        }

        return 1;
    }

    void reset_unix_registrations() {
        for (auto& registration : registrations) {
            registration = {};
        }

        registration_count   = 0;
        unix_lookup_endpoint = {};

        lookup_last_path[0]     = '\0';
        lookup_required_path[0] = '\0';
        lookup_requires_path    = false;

        lookup_blocked.store(false);
        lookup_entered.store(false);
    }

    const char* unix_lookup_path() {
        return lookup_last_path;
    }

    void require_unix_lookup_path(const char* path) {
        lookup_requires_path = path != nullptr;

        for (u32 i = 0; i < path_max; ++i) {
            lookup_required_path[i] = path == nullptr ? '\0' : path[i];

            if (path != nullptr && !path[i])
                break;
        }
    }

    u32 unix_registration_count() {
        return registration_count;
    }

    const char* unix_registration_path(u32 index) {
        return registrations[index].path;
    }
} // namespace astia::fs

namespace {
    namespace fs  = astia::fs;
    namespace aio = astia::io::aio;

    void set_unix_lookup_endpoint(const astia::mm::shptr<fs::file>& endpoint) {
        fs::unix_lookup_endpoint = endpoint;
    }

    void set_jail_directory() {
        astia::io::aio::test_support::set_node_mode(
            "/jail", fs::file_mode(fs::file_type::directory, fs::file_permissions(0755)));
    }

    astia_sqe socket_sqe(u32 op, i32 fd, u64 address = 0) {
        astia_sqe sqe{};

        sqe.op      = op;
        sqe.fd      = fd;
        sqe.address = address;

        return sqe;
    }

    astia_sockaddr socket_address(const char* path = "/") {
        astia_sockaddr address{};

        address.family = AF_UNIX;

        u32 length = 0;

        while (path[length]) {
            ++length;
        }

        address.len = length + 2;

        for (u32 i = 0; i < length; ++i) {
            address.data[i] = static_cast<u8>(path[i]);
        }

        return address;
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

    struct accept_pair {
        mm::shptr<fs::open_file> listener;
        mm::shptr<fs::open_file> client;
        fs::stream_sock*         listener_ops = nullptr;
        fs::stream_sock*         client_ops   = nullptr;
        i32                      listener_fd  = -1;
    };

    bool prepare_accept(accept_pair& pair, const char* client_path) {
        using namespace astia::io::aio::test_support;

        if (fs::create_unix_socket(pair.listener, SOCK_STREAM) != 0 ||
            fs::create_unix_socket(pair.client, SOCK_STREAM) != 0)
            return false;

        if (!pair.listener || !pair.client)
            return false;

        auto listener_socket = pair.listener->parent()->as_stream_sock();
        auto client_socket   = pair.client->parent()->as_stream_sock();

        pair.listener_ops = listener_socket ? &*listener_socket : nullptr;
        pair.client_ops   = client_socket ? &*client_socket : nullptr;

        if (!pair.listener_ops || !pair.client_ops)
            return false;

        set_unix_lookup_endpoint(pair.listener->parent());

        if (client_path != nullptr &&
            pair.client_ops->bind(path_address(client_path), client_path) != 0)
            return false;

        if (pair.listener_ops->listen(1) != 0)
            return false;

        pair.listener_fd = install_descriptor(pair.listener);

        if (pair.listener_fd < 0)
            return false;

        return pair.client_ops->connect(socket_address(), "/") == 0;
    }

    i32 dispatch_accept(accept_pair& pair, astia_sockaddr* peer,
                        astia::io::aio::test_support::cq_capture& capture,
                        aio::ring::ring_slot& slot, u32 index) {
        // A real ring slot names the process that submitted the SQE; this
        // fixture's stack slot does not, so bind it to the installed current
        // process.  The accept path must read the owner from the slot, never
        // from the thread that resumes the completion.
        if (!slot.owner && proc::current_process() != nullptr)
            slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

        astia_sqe sqe{};

        sqe.op      = OP_ACCEPT;
        sqe.fd      = pair.listener_fd;
        sqe.address = reinterpret_cast<u64>(peer);

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EINVAL;

        return capture.result(index);
    }

    bool connect_client(mm::shptr<fs::open_file>& client) {
        if (fs::create_unix_socket(client, SOCK_STREAM) != 0 || !client)
            return false;

        auto operations = client->parent()->as_stream_sock();

        return operations && operations->connect(socket_address(), "/") == 0;
    }

    i32 capture_result_for(const astia::io::aio::test_support::cq_capture& capture,
                           u64                                             user_data) {
        for (u32 i = 0; i < capture.count(); ++i) {
            if (capture.user_data(i) == user_data)
                return capture.result(i);
        }

        return -EINVAL;
    }

    mm::shptr<fs::open_file> make_connect_listener(const char* path) {
        mm::shptr<fs::open_file> listener;

        if (fs::create_unix_socket(listener, SOCK_STREAM) != 0 || !listener)
            return {};

        auto ops = listener->parent()->as_stream_sock();

        if (!ops || ops->listen(1) != 0)
            return {};

        set_unix_lookup_endpoint(listener->parent());
        fs::require_unix_lookup_path(path);

        return listener;
    }

    i32 dispatch_connect(const astia_sockaddr& address, mm::shptr<fs::open_file>& client,
                         astia::io::aio::test_support::cq_capture& capture,
                         aio::ring::ring_slot& slot, u32 index) {
        client = {};

        if (fs::create_unix_socket(client, SOCK_STREAM) != 0 || !client)
            return -1;

        const i32 fd = astia::io::aio::test_support::install_descriptor(client);
        if (fd < 0)
            return fd;

        astia_sqe sqe = socket_sqe(OP_CONNECT, fd, reinterpret_cast<u64>(&address));

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EINVAL;

        return capture.result(index);
    }
} // namespace

ASTIA_TEST(unix_socket_poll_add_second_of_two_fds_becomes_readable) {
    using namespace astia;
    using namespace astia::io::aio;

    test_support::reset_environment();
    test_support::install_current_process();

    mm::shptr<fs::open_file> first_a;
    mm::shptr<fs::open_file> first_b;
    mm::shptr<fs::open_file> second_a;
    mm::shptr<fs::open_file> second_b;

    ASTIA_CHECK(fs::unix_socketpair(first_a, first_b, SOCK_STREAM) == 0);
    ASTIA_CHECK(fs::unix_socketpair(second_a, second_b, SOCK_STREAM) == 0);

    const i32 fd_a = test_support::install_descriptor(first_a);
    const i32 fd_b = test_support::install_descriptor(second_a);

    ASTIA_CHECK(fd_a >= 0);
    ASTIA_CHECK(fd_b >= 0);

    test_support::cq_capture capture;
    ring::ring_slot          slot_a{};
    ring::ring_slot          slot_b{};

    astia_sqe sqe_a{};

    sqe_a.op        = OP_POLL_ADD;
    sqe_a.fd        = fd_a;
    sqe_a.aux       = POLLIN;
    sqe_a.user_data = 0xa1;

    astia_sqe sqe_b = sqe_a;

    sqe_b.fd        = fd_b;
    sqe_b.user_data = 0xb2;

    // One submission batch: both polls park (nothing readable yet).
    ASTIA_CHECK(registry::dispatch(slot_a, &capture.ring, sqe_a));
    ASTIA_CHECK(registry::dispatch(slot_b, &capture.ring, sqe_b));
    ASTIA_CHECK(slot_a.park[0].used);
    ASTIA_CHECK(slot_b.park[0].used);

    const u32 before = test_support::device_ready_count();
    const u8  byte   = 'y';

    auto write = second_b->write(span<const u8>(&byte, 1));

    while (!write.done()) {
        write.resume();
    }

    ASTIA_CHECK(!write.failed());
    ASTIA_CHECK(test_support::device_ready_count() > before);

    // The notification names the second end's device, not the first's.
    const fs::file* device_a = first_a->parent().get();
    const fs::file* device_b = second_a->parent().get();

    ASTIA_CHECK(device_a != device_b);
    ASTIA_CHECK(test_support::device_ready_count(device_b) == 1);
    ASTIA_CHECK(test_support::device_ready_count(device_a) == 0);

    // Only the second end is readable; the first stays empty and parked.
    ASTIA_CHECK(second_a->poll(POLLIN) == POLLIN);
    ASTIA_CHECK(first_a->poll(POLLIN) == 0);
    ASTIA_CHECK(slot_a.park[0].used);
    ASTIA_CHECK(!slot_a.park[0].device_ready);

    test_support::release_parked(slot_a);
    test_support::release_parked(slot_b);
}

ASTIA_TEST(unix_socket_poll_add_wakes_on_peer_write) {
    using namespace astia;
    using namespace astia::io::aio;

    test_support::reset_environment();
    test_support::install_current_process();

    mm::shptr<fs::open_file> first;
    mm::shptr<fs::open_file> second;

    ASTIA_CHECK(fs::unix_socketpair(first, second, SOCK_STREAM) == 0);
    ASTIA_CHECK(first && second);

    const i32 fd = test_support::install_descriptor(first);

    ASTIA_CHECK(fd >= 0);

    astia_sqe sqe{};

    sqe.op        = OP_POLL_ADD;
    sqe.fd        = fd;
    sqe.aux       = POLLIN;
    sqe.user_data = 0x1234;

    test_support::cq_capture capture;
    ring::ring_slot          slot{};

    ASTIA_CHECK(registry::dispatch(slot, &capture.ring, sqe));

    // The empty end parked the waiter instead of completing.
    ASTIA_CHECK(slot.park[0].used);
    ASTIA_CHECK(slot.park[0].poll_events == POLLIN);

    const u32 before = test_support::device_ready_count();
    const u8  byte   = 'x';

    auto write = second->write(span<const u8>(&byte, 1));

    while (!write.done()) {
        write.resume();
    }

    ASTIA_CHECK(!write.failed());

    // The peer write reached the AIO readiness notification - the wake the
    // parked POLL_ADD waits for (the CQE itself needs the runner).
    ASTIA_CHECK(test_support::device_ready_count() > before);

    test_support::release_parked(slot);
}

ASTIA_TEST(unix_socket_accept_retains_queued_connection_when_fds_exhausted) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    mm::shptr<fs::open_file> listener;
    mm::shptr<fs::open_file> client;

    ASTIA_CHECK(fs::create_unix_socket(listener, SOCK_STREAM) == 0);
    ASTIA_CHECK(fs::create_unix_socket(client, SOCK_STREAM) == 0);

    if (!listener || !client)
        return;

    set_unix_lookup_endpoint(listener->parent());

    auto listener_ops = listener->parent()->as_stream_sock();
    auto client_ops   = client->parent()->as_stream_sock();

    ASTIA_CHECK(listener_ops.has_value);
    ASTIA_CHECK(client_ops.has_value);

    if (!listener_ops || !client_ops)
        return;

    ASTIA_CHECK(listener_ops->listen(1) == 0);

    auto filler = aio_test::make_open_file(new aio_test::fake_file);

    while (install_descriptor(filler) >= 0) {
    }

    const astia_sockaddr address = socket_address();

    ASTIA_CHECK(client_ops->connect(address, "/") == 0);
    ASTIA_CHECK(listener->poll(POLLIN) == POLLIN);

    ASTIA_CHECK(drive_task(listener_ops->accept()).fd == -EMFILE);
    ASTIA_CHECK(listener->poll(POLLIN) == POLLIN);

    clear_descriptor(3);

    const fs::accepted accepted = drive_task(listener_ops->accept());

    ASTIA_CHECK(accepted.fd == 3);
    ASTIA_CHECK(descriptor_present(3));

    const auto server = proc::current_process()->descriptor(fd_t{3});

    ASTIA_CHECK(server);

    if (server) {
        char sent = 'x';

        io::request write_request(&sent, 1, 0, 0, io::direction::output);

        char received = 0;

        io::request read_request(&received, 1, 0, 0, io::direction::input);

        ASTIA_CHECK(server->submit(write_request) == 1);
        ASTIA_CHECK(client->submit(read_request) == 1);
        ASTIA_CHECK(received == 'x');
    }
}

ASTIA_TEST(unix_socket_second_bind_is_rejected_without_replacing_first) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    mm::shptr<fs::open_file> socket;

    ASTIA_CHECK(fs::create_unix_socket(socket, SOCK_STREAM) == 0);

    if (!socket)
        return;

    auto ops = socket->parent()->as_stream_sock();

    ASTIA_CHECK(ops.has_value);

    if (!ops)
        return;

    ASTIA_CHECK(ops->bind(socket_address("/tmp/first"), "/tmp/first") == 0);
    ASTIA_CHECK(fs::unix_registration_count() == 1);
    ASTIA_CHECK(astia::string_equal(fs::unix_registration_path(0), "/tmp/first"));

    ASTIA_CHECK(ops->bind(socket_address("/tmp/second"), "/tmp/second") == -EINVAL);
    ASTIA_CHECK(fs::unix_registration_count() == 1);
    ASTIA_CHECK(astia::string_equal(fs::unix_registration_path(0), "/tmp/first"));
}

ASTIA_TEST(unix_socket_rejected_second_bind_keeps_first_binding_until_close) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    mm::shptr<fs::open_file> socket;

    ASTIA_CHECK(fs::create_unix_socket(socket, SOCK_STREAM) == 0);

    if (!socket)
        return;

    auto ops = socket->parent()->as_stream_sock();

    ASTIA_CHECK(ops.has_value);

    if (!ops)
        return;

    ASTIA_CHECK(ops->bind(socket_address("/tmp/keep"), "/tmp/keep") == 0);
    ASTIA_CHECK(ops->bind(socket_address("/tmp/discard"), "/tmp/discard") == -EINVAL);
    ASTIA_CHECK(fs::unix_registration_count() == 1);
    ASTIA_CHECK(astia::string_equal(fs::unix_registration_path(0), "/tmp/keep"));

    socket = {};

    ASTIA_CHECK(fs::unix_registration_count() == 0);
}

ASTIA_TEST(unix_socket_rename_then_close_releases_new_name) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    mm::shptr<fs::open_file> socket;

    ASTIA_CHECK(fs::create_unix_socket(socket, SOCK_STREAM) == 0);

    if (!socket)
        return;

    auto ops = socket->parent()->as_stream_sock();

    ASTIA_CHECK(ops.has_value);

    if (!ops)
        return;

    ASTIA_CHECK(ops->bind(socket_address("/tmp/rename-a"), "/tmp/rename-a") == 0);
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/rename-a", "/tmp/rename-b", nullptr) == 1);
    ASTIA_CHECK(fs::unix_registration_count() == 1);
    ASTIA_CHECK(astia::string_equal(fs::unix_registration_path(0), "/tmp/rename-b"));

    socket = {};

    ASTIA_CHECK(fs::unix_registration_count() == 0);

    mm::shptr<fs::open_file> rebound;

    ASTIA_CHECK(fs::create_unix_socket(rebound, SOCK_STREAM) == 0);

    if (!rebound)
        return;

    auto rebound_ops = rebound->parent()->as_stream_sock();

    ASTIA_CHECK(rebound_ops.has_value);

    if (!rebound_ops)
        return;

    ASTIA_CHECK(rebound_ops->bind(socket_address("/tmp/rename-b"), "/tmp/rename-b") == 0);
}

ASTIA_TEST(unix_socket_rename_frees_old_name_and_keeps_new_name) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    mm::shptr<fs::open_file> renamed;

    ASTIA_CHECK(fs::create_unix_socket(renamed, SOCK_STREAM) == 0);

    if (!renamed)
        return;

    auto renamed_ops = renamed->parent()->as_stream_sock();

    ASTIA_CHECK(renamed_ops.has_value);

    if (!renamed_ops)
        return;

    ASTIA_CHECK(renamed_ops->bind(socket_address("/tmp/rename-old"), "/tmp/rename-old") ==
                0);
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/rename-old", "/tmp/rename-new", nullptr) ==
                1);
    ASTIA_CHECK(fs::unix_registration_count() == 1);
    ASTIA_CHECK(astia::string_equal(fs::unix_registration_path(0), "/tmp/rename-new"));

    mm::shptr<fs::open_file> reuse_old;

    ASTIA_CHECK(fs::create_unix_socket(reuse_old, SOCK_STREAM) == 0);

    if (!reuse_old)
        return;

    auto reuse_old_ops = reuse_old->parent()->as_stream_sock();

    ASTIA_CHECK(reuse_old_ops.has_value);

    if (!reuse_old_ops)
        return;

    ASTIA_CHECK(
        reuse_old_ops->bind(socket_address("/tmp/rename-old"), "/tmp/rename-old") == 0);

    mm::shptr<fs::open_file> conflict;

    ASTIA_CHECK(fs::create_unix_socket(conflict, SOCK_STREAM) == 0);

    if (!conflict)
        return;

    auto conflict_ops = conflict->parent()->as_stream_sock();

    ASTIA_CHECK(conflict_ops.has_value);

    if (!conflict_ops)
        return;

    ASTIA_CHECK(conflict_ops->bind(socket_address("/tmp/rename-new"),
                                   "/tmp/rename-new") == -EADDRINUSE);

    renamed = {};

    mm::shptr<fs::open_file> reuse_new;

    ASTIA_CHECK(fs::create_unix_socket(reuse_new, SOCK_STREAM) == 0);

    if (!reuse_new)
        return;

    auto reuse_new_ops = reuse_new->parent()->as_stream_sock();

    ASTIA_CHECK(reuse_new_ops.has_value);

    if (!reuse_new_ops)
        return;

    ASTIA_CHECK(
        reuse_new_ops->bind(socket_address("/tmp/rename-new"), "/tmp/rename-new") == 0);
}

ASTIA_TEST(unix_socket_two_sockets_rename_in_sequence) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    mm::shptr<fs::open_file> first;
    mm::shptr<fs::open_file> second;

    ASTIA_CHECK(fs::create_unix_socket(first, SOCK_STREAM) == 0);
    ASTIA_CHECK(fs::create_unix_socket(second, SOCK_DGRAM) == 0);

    if (!first || !second)
        return;

    auto first_ops  = first->parent()->as_stream_sock();
    auto second_ops = second->parent()->as_dgram_sock();

    ASTIA_CHECK(first_ops.has_value);
    ASTIA_CHECK(second_ops.has_value);

    if (!first_ops || !second_ops)
        return;

    ASTIA_CHECK(first_ops->bind(socket_address("/tmp/rename-one"), "/tmp/rename-one") ==
                0);
    ASTIA_CHECK(second_ops->bind(socket_address("/tmp/rename-two"), "/tmp/rename-two") ==
                0);
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/rename-one", "/tmp/rename-three", nullptr) ==
                1);
    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/rename-two", "/tmp/rename-four", nullptr) ==
                1);
    ASTIA_CHECK(fs::unix_registration_count() == 2);
    ASTIA_CHECK(astia::string_equal(fs::unix_registration_path(0), "/tmp/rename-three"));
    ASTIA_CHECK(astia::string_equal(fs::unix_registration_path(1), "/tmp/rename-four"));

    first  = {};
    second = {};

    ASTIA_CHECK(fs::unix_registration_count() == 0);
}

ASTIA_TEST(unix_socket_rename_of_unregistered_path_is_unaffected) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    ASTIA_CHECK(fs::vfs_rename_socket("/tmp/plain-a", "/tmp/plain-b", nullptr) == 0);
    ASTIA_CHECK(fs::unix_registration_count() == 0);
}

ASTIA_TEST(unix_socket_second_connect_is_rejected_with_eisconn) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    mm::shptr<fs::open_file> listener;
    mm::shptr<fs::open_file> client;

    ASTIA_CHECK(fs::create_unix_socket(listener, SOCK_STREAM) == 0);
    ASTIA_CHECK(fs::create_unix_socket(client, SOCK_STREAM) == 0);

    if (!listener || !client)
        return;

    set_unix_lookup_endpoint(listener->parent());

    auto listener_ops = listener->parent()->as_stream_sock();
    auto client_ops   = client->parent()->as_stream_sock();

    ASTIA_CHECK(listener_ops.has_value);
    ASTIA_CHECK(client_ops.has_value);

    if (!listener_ops || !client_ops)
        return;

    ASTIA_CHECK(listener_ops->listen(1) == 0);

    const astia_sockaddr address = socket_address("/s");

    ASTIA_CHECK(client_ops->connect(address, "/s") == 0);
    ASTIA_CHECK(client_ops->connect(address, "/s") == -EISCONN);
    ASTIA_CHECK(listener->poll(POLLIN) == POLLIN);

    const fs::accepted accepted = drive_task(listener_ops->accept());

    ASTIA_CHECK(accepted.fd >= 0);

    if (accepted.fd >= 0)
        clear_descriptor(static_cast<i32>(accepted.fd));
}

ASTIA_TEST(unix_socket_connect_in_progress_is_rejected_with_ealready) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    mm::shptr<fs::open_file> listener;
    mm::shptr<fs::open_file> client;

    ASTIA_CHECK(fs::create_unix_socket(listener, SOCK_STREAM) == 0);
    ASTIA_CHECK(fs::create_unix_socket(client, SOCK_STREAM) == 0);

    if (!listener || !client)
        return;

    set_unix_lookup_endpoint(listener->parent());

    auto listener_ops = listener->parent()->as_stream_sock();
    auto client_ops   = client->parent()->as_stream_sock();

    ASTIA_CHECK(listener_ops.has_value);
    ASTIA_CHECK(client_ops.has_value);

    if (!listener_ops || !client_ops)
        return;

    ASTIA_CHECK(listener_ops->listen(1) == 0);

    const astia_sockaddr address = socket_address("/s");

    fs::lookup_blocked.store(true);

    std::atomic<long> first_result{-1};

    std::thread first([&] { first_result.store(client_ops->connect(address, "/s")); });

    while (!fs::lookup_entered.load()) {
        std::this_thread::yield();
    }

    ASTIA_CHECK(client_ops->connect(address, "/s") == -EALREADY);

    fs::lookup_blocked.store(false);
    first.join();

    ASTIA_CHECK(first_result.load() == 0);
    ASTIA_CHECK(listener->poll(POLLIN) == POLLIN);

    ASTIA_CHECK(drive_task(listener_ops->accept()).fd >= 0);
}

ASTIA_TEST(unix_socket_accept_reports_bound_peer_address) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    fs::reset_unix_registrations();

    accept_pair pair;

    ASTIA_CHECK(prepare_accept(pair, "/accepted"));

    if (pair.listener_fd < 0)
        return;

    const astia_sockaddr expected = path_address("/accepted");

    astia_sockaddr       peer{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    const i32 accepted = dispatch_accept(pair, &peer, capture, slot, 0);

    ASTIA_CHECK(accepted >= 4);
    ASTIA_CHECK(descriptor_present(accepted));
    ASTIA_CHECK(peer.family == AF_UNIX);
    ASTIA_CHECK(peer.len == expected.len);
    ASTIA_CHECK(__builtin_memcmp(peer.data, expected.data, expected.len - 2) == 0);

    release_parked(slot);
}

ASTIA_TEST(unix_socket_accept_reports_unnamed_peer) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    fs::reset_unix_registrations();

    accept_pair pair;

    ASTIA_CHECK(prepare_accept(pair, nullptr));

    if (pair.listener_fd < 0)
        return;

    astia_sockaddr       peer{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    const i32 accepted = dispatch_accept(pair, &peer, capture, slot, 0);

    ASTIA_CHECK(accepted >= 4);
    ASTIA_CHECK(peer.family == AF_UNIX);
    ASTIA_CHECK(peer.len == 2);

    release_parked(slot);
}

ASTIA_TEST(unix_socket_accept_without_address_succeeds) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    fs::reset_unix_registrations();

    accept_pair pair;

    ASTIA_CHECK(prepare_accept(pair, "/accepted"));

    if (pair.listener_fd < 0)
        return;

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    const i32 accepted = dispatch_accept(pair, nullptr, capture, slot, 0);

    ASTIA_CHECK(accepted >= 4);
    ASTIA_CHECK(descriptor_present(accepted));

    release_parked(slot);
}

ASTIA_TEST(unix_socket_accept_rejects_unmapped_address_without_consuming) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    fs::reset_unix_registrations();

    accept_pair pair;

    ASTIA_CHECK(prepare_accept(pair, "/accepted"));

    if (pair.listener_fd < 0)
        return;

    astia_sockaddr       peer{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    set_memory_allowed(false);

    ASTIA_CHECK(dispatch_accept(pair, &peer, capture, slot, 0) == -EFAULT);

    set_memory_allowed(true);

    ASTIA_CHECK(pair.listener->poll(POLLIN) == POLLIN);
    ASTIA_CHECK(dispatch_accept(pair, &peer, capture, slot, 1) >= 4);

    release_parked(slot);
}

ASTIA_TEST(unix_socket_accept_read_only_address_does_not_consume_connection) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    fs::reset_unix_registrations();

    accept_pair pair;

    ASTIA_CHECK(prepare_accept(pair, "/accepted"));

    if (pair.listener_fd < 0)
        return;

    const u32 baseline = descriptor_count();

    astia_sockaddr       peer{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    set_memory_writable(false);

    ASTIA_CHECK(dispatch_accept(pair, &peer, capture, slot, 0) == -EFAULT);

    set_memory_writable(true);

    ASTIA_CHECK(descriptor_count() == baseline);
    ASTIA_CHECK(pair.listener->poll(POLLIN) == POLLIN);

    const i32 accepted = dispatch_accept(pair, &peer, capture, slot, 1);

    ASTIA_CHECK(accepted >= 4);
    ASTIA_CHECK(descriptor_present(accepted));
    ASTIA_CHECK(peer.family == AF_UNIX);
    ASTIA_CHECK(descriptor_count() == baseline + 1);

    release_parked(slot);
}

ASTIA_TEST(unix_socket_accept_copy_out_fault_rolls_back_installed_descriptor) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    fs::reset_unix_registrations();

    accept_pair pair;

    ASTIA_CHECK(prepare_accept(pair, "/accepted"));

    if (pair.listener_fd < 0)
        return;

    const u32 baseline = descriptor_count();

    astia_sockaddr       peer{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    set_copy_out_fault(&peer, sizeof peer);

    ASTIA_CHECK(dispatch_accept(pair, &peer, capture, slot, 0) == -EFAULT);

    clear_copy_out_fault();

    ASTIA_CHECK(descriptor_count() == baseline);
    ASTIA_CHECK(descriptor_present(pair.listener_fd));
    ASTIA_CHECK(pair.listener->poll(POLLIN) == 0);
    ASTIA_CHECK((pair.client->poll(POLLIN) & POLLERR) != 0);

    release_parked(slot);
}

ASTIA_TEST(unix_socket_accept_repeated_copy_out_faults_keep_descriptors_available) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    fs::reset_unix_registrations();

    accept_pair pair;

    ASTIA_CHECK(fs::create_unix_socket(pair.listener, SOCK_STREAM) == 0);

    if (!pair.listener)
        return;

    auto listener_ops = pair.listener->parent()->as_stream_sock();

    ASTIA_CHECK(listener_ops.has_value);

    if (!listener_ops)
        return;

    set_unix_lookup_endpoint(pair.listener->parent());

    ASTIA_CHECK(listener_ops->listen(16) == 0);

    pair.listener_fd = install_descriptor(pair.listener);

    ASTIA_CHECK(pair.listener_fd >= 3);

    if (pair.listener_fd < 0)
        return;

    const u32 baseline = descriptor_count();

    astia_sockaddr       peer{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    mm::shptr<fs::open_file> clients[17];

    for (u32 i = 0; i < 16; ++i) {
        ASTIA_CHECK(connect_client(clients[i]));

        if (!clients[i])
            return;

        set_copy_out_fault(&peer, sizeof peer);

        ASTIA_CHECK(dispatch_accept(pair, &peer, capture, slot, i) == -EFAULT);

        clear_copy_out_fault();

        ASTIA_CHECK(descriptor_count() == baseline);
        ASTIA_CHECK(descriptor_present(pair.listener_fd));
    }

    ASTIA_CHECK(pair.listener->poll(POLLIN) == 0);

    ASTIA_CHECK(connect_client(clients[16]));

    if (!clients[16])
        return;

    const i32 accepted = dispatch_accept(pair, &peer, capture, slot, 16);

    ASTIA_CHECK(accepted >= 4);
    ASTIA_CHECK(descriptor_present(accepted));
    ASTIA_CHECK(descriptor_count() == baseline + 1);
    ASTIA_CHECK(peer.family == AF_UNIX);

    release_parked(slot);
}

ASTIA_TEST(aio_unix_bind_registers_inside_caller_root) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();
    set_jail_directory();
    set_process_root("/jail");
    set_process_cwd("/jail");

    mm::shptr<fs::open_file> socket;

    ASTIA_CHECK(fs::create_unix_socket(socket, SOCK_STREAM) == 0);

    if (!socket)
        return;

    const i32 fd = install_descriptor(socket);

    ASTIA_CHECK(fd >= 3);

    astia_sockaddr       address = socket_address("/sock");
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    astia_sqe sqe = socket_sqe(OP_BIND, fd, reinterpret_cast<u64>(&address));

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(fs::unix_registration_count() == 1);
    ASTIA_CHECK(string_equal(fs::unix_registration_path(0), "/jail/sock"));
    release_parked(slot);
}

ASTIA_TEST(aio_unix_connect_uses_caller_root) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();
    set_jail_directory();

    mm::shptr<fs::open_file> listener;

    ASTIA_CHECK(fs::create_unix_socket(listener, SOCK_STREAM) == 0);

    if (!listener)
        return;

    auto listener_ops = listener->parent()->as_stream_sock();

    ASTIA_CHECK(listener_ops.has_value && listener_ops->listen(1) == 0);

    set_unix_lookup_endpoint(listener->parent());
    fs::require_unix_lookup_path("/jail/sock");

    astia_sockaddr address = socket_address("/sock");

    mm::shptr<fs::open_file> outside_client;

    ASTIA_CHECK(fs::create_unix_socket(outside_client, SOCK_STREAM) == 0);

    if (!outside_client)
        return;

    const i32 outside_fd = install_descriptor(outside_client);

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    astia_sqe outside_sqe =
        socket_sqe(OP_CONNECT, outside_fd, reinterpret_cast<u64>(&address));

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, outside_sqe));
    ASTIA_CHECK(capture.result(0) == -ECONNREFUSED);
    ASTIA_CHECK(string_equal(fs::unix_lookup_path(), "/sock"));

    set_process_root("/jail");
    set_process_cwd("/jail");

    mm::shptr<fs::open_file> inside_client;

    ASTIA_CHECK(fs::create_unix_socket(inside_client, SOCK_STREAM) == 0);

    if (!inside_client)
        return;

    const i32 inside_fd = install_descriptor(inside_client);

    astia_sqe inside_sqe =
        socket_sqe(OP_CONNECT, inside_fd, reinterpret_cast<u64>(&address));

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, inside_sqe));
    ASTIA_CHECK(capture.result(1) == 0);
    ASTIA_CHECK(string_equal(fs::unix_lookup_path(), "/jail/sock"));
    ASTIA_CHECK(listener->poll(POLLIN) == POLLIN);
    release_parked(slot);
}

ASTIA_TEST(aio_unix_connect_enforces_socket_node_write_permission) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    const auto listener = make_connect_listener("/sock");

    ASTIA_CHECK(listener);

    if (!listener)
        return;

    const astia_sockaddr address = socket_address("/sock");

    set_node_mode("/sock",
                  fs::file_mode(fs::file_type::socket, fs::file_permissions(0444)));
    set_node_owner("/sock", astia::uid_t{1000}, astia::gid_t{1000});
    set_process_credentials(astia::uid_t{1000}, astia::gid_t{1000});

    mm::shptr<fs::open_file> client;
    cq_capture               capture;
    aio::ring::ring_slot     slot{};

    ASTIA_CHECK(dispatch_connect(address, client, capture, slot, 0) == -EACCES);
    ASTIA_CHECK(fs::unix_lookup_path()[0] == '\0');

    set_node_mode("/sock",
                  fs::file_mode(fs::file_type::socket, fs::file_permissions(0666)));

    ASTIA_CHECK(dispatch_connect(address, client, capture, slot, 1) == 0);
    ASTIA_CHECK(string_equal(fs::unix_lookup_path(), "/sock"));
    ASTIA_CHECK(listener->poll(POLLIN) == POLLIN);
    release_parked(slot);
}

ASTIA_TEST(aio_unix_connect_requires_search_permission_on_parent) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();
    set_jail_directory();

    const auto listener = make_connect_listener("/jail/sock");

    ASTIA_CHECK(listener);

    if (!listener)
        return;

    set_process_root("/jail");
    set_process_cwd("/jail");
    set_node_mode("/jail/sock",
                  fs::file_mode(fs::file_type::socket, fs::file_permissions(0666)));
    set_node_mode("/jail",
                  fs::file_mode(fs::file_type::directory, fs::file_permissions(0666)));
    set_process_credentials(astia::uid_t{1000}, astia::gid_t{1000});

    const astia_sockaddr address = socket_address("/sock");

    mm::shptr<fs::open_file> client;
    cq_capture               capture;
    aio::ring::ring_slot     slot{};

    ASTIA_CHECK(dispatch_connect(address, client, capture, slot, 0) == -EACCES);
    ASTIA_CHECK(fs::unix_lookup_path()[0] == '\0');

    set_node_mode("/jail",
                  fs::file_mode(fs::file_type::directory, fs::file_permissions(0755)));

    ASTIA_CHECK(dispatch_connect(address, client, capture, slot, 1) == 0);
    ASTIA_CHECK(string_equal(fs::unix_lookup_path(), "/jail/sock"));
    ASTIA_CHECK(listener->poll(POLLIN) == POLLIN);
    release_parked(slot);
}

ASTIA_TEST(aio_unix_connect_root_bypasses_pathname_permissions) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    const auto listener = make_connect_listener("/sock");

    ASTIA_CHECK(listener);

    if (!listener)
        return;

    const astia_sockaddr address = socket_address("/sock");

    set_node_mode("/sock",
                  fs::file_mode(fs::file_type::socket, fs::file_permissions(0000)));
    set_node_owner("/sock", astia::uid_t{1000}, astia::gid_t{1000});
    set_process_credentials(astia::uid_t{0}, astia::gid_t{0});

    mm::shptr<fs::open_file> client;
    cq_capture               capture;
    aio::ring::ring_slot     slot{};

    ASTIA_CHECK(dispatch_connect(address, client, capture, slot, 0) == 0);
    ASTIA_CHECK(string_equal(fs::unix_lookup_path(), "/sock"));
    ASTIA_CHECK(listener->poll(POLLIN) == POLLIN);
    release_parked(slot);
}

ASTIA_TEST(aio_unix_bind_requires_search_permission_on_ancestors) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();
    set_jail_directory();

    set_node_mode("/jail/sub",
                  fs::file_mode(fs::file_type::directory, fs::file_permissions(0777)));
    set_node_mode("/jail",
                  fs::file_mode(fs::file_type::directory, fs::file_permissions(0666)));
    set_process_root("/jail");
    set_process_cwd("/jail");
    set_process_credentials(astia::uid_t{1000}, astia::gid_t{1000});

    mm::shptr<fs::open_file> socket;

    ASTIA_CHECK(fs::create_unix_socket(socket, SOCK_STREAM) == 0);

    if (!socket)
        return;

    const i32 fd = install_descriptor(socket);

    astia_sockaddr       address = socket_address("/sub/sock");
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    astia_sqe sqe = socket_sqe(OP_BIND, fd, reinterpret_cast<u64>(&address));

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == -EACCES);
    ASTIA_CHECK(fs::unix_registration_count() == 0);

    set_node_mode("/jail",
                  fs::file_mode(fs::file_type::directory, fs::file_permissions(0777)));

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(1) == 0);
    ASTIA_CHECK(fs::unix_registration_count() == 1);
    ASTIA_CHECK(string_equal(fs::unix_registration_path(0), "/jail/sub/sock"));
    release_parked(slot);
}

ASTIA_TEST(aio_unix_bind_relative_path_uses_caller_root) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();
    set_jail_directory();
    set_process_root("/jail");
    set_process_cwd("/jail");

    mm::shptr<fs::open_file> socket;

    ASTIA_CHECK(fs::create_unix_socket(socket, SOCK_STREAM) == 0);

    if (!socket)
        return;

    const i32 fd = install_descriptor(socket);

    astia_sockaddr       address = socket_address("sock");
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    astia_sqe sqe = socket_sqe(OP_BIND, fd, reinterpret_cast<u64>(&address));

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(fs::unix_registration_count() == 1);
    ASTIA_CHECK(string_equal(fs::unix_registration_path(0), "/jail/sock"));
    release_parked(slot);
}

ASTIA_TEST(aio_unix_bind_rejects_host_path_from_inside_chroot) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();
    set_jail_directory();

    mm::shptr<fs::open_file> host_socket;

    ASTIA_CHECK(fs::create_unix_socket(host_socket, SOCK_STREAM) == 0);

    if (!host_socket)
        return;

    const i32 host_fd = install_descriptor(host_socket);

    astia_sockaddr       address = socket_address("/jail/sock");
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    ASTIA_CHECK(aio::registry::dispatch(
        slot, &capture.ring,
        socket_sqe(OP_BIND, host_fd, reinterpret_cast<u64>(&address))));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(fs::unix_registration_count() == 1);
    ASTIA_CHECK(string_equal(fs::unix_registration_path(0), "/jail/sock"));

    set_process_root("/jail");
    set_process_cwd("/jail");

    mm::shptr<fs::open_file> jailed_socket;

    ASTIA_CHECK(fs::create_unix_socket(jailed_socket, SOCK_STREAM) == 0);

    if (!jailed_socket)
        return;

    const i32 jailed_fd = install_descriptor(jailed_socket);

    ASTIA_CHECK(aio::registry::dispatch(
        slot, &capture.ring,
        socket_sqe(OP_BIND, jailed_fd, reinterpret_cast<u64>(&address))));
    ASTIA_CHECK(capture.result(1) == -EACCES);
    ASTIA_CHECK(fs::unix_registration_count() == 1);
    release_parked(slot);
}

ASTIA_TEST(aio_unix_sendto_uses_caller_root) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();
    set_jail_directory();

    mm::shptr<fs::open_file> target;

    ASTIA_CHECK(fs::create_unix_socket(target, SOCK_DGRAM) == 0);

    if (!target)
        return;

    set_unix_lookup_endpoint(target->parent());
    fs::require_unix_lookup_path("/jail/sock");

    char byte = 'x';

    astia_sockaddr       address = socket_address("/sock");
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    mm::shptr<fs::open_file> outside_client;

    ASTIA_CHECK(fs::create_unix_socket(outside_client, SOCK_DGRAM) == 0);

    if (!outside_client)
        return;

    const i32 outside_fd = install_descriptor(outside_client);

    astia_sqe outside_sqe =
        socket_sqe(OP_SENDTO, outside_fd, reinterpret_cast<u64>(&byte));

    outside_sqe.offset = reinterpret_cast<u64>(&address);
    outside_sqe.length = 1;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, outside_sqe));
    ASTIA_CHECK(capture.result(0) == -ECONNREFUSED);
    ASTIA_CHECK(string_equal(fs::unix_lookup_path(), "/sock"));

    set_process_root("/jail");
    set_process_cwd("/jail");

    mm::shptr<fs::open_file> inside_client;

    ASTIA_CHECK(fs::create_unix_socket(inside_client, SOCK_DGRAM) == 0);

    if (!inside_client)
        return;

    const i32 inside_fd = install_descriptor(inside_client);

    astia_sqe inside_sqe = socket_sqe(OP_SENDTO, inside_fd, reinterpret_cast<u64>(&byte));

    inside_sqe.offset = reinterpret_cast<u64>(&address);
    inside_sqe.length = 1;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, inside_sqe));
    ASTIA_CHECK(capture.result(1) == 1);
    ASTIA_CHECK(string_equal(fs::unix_lookup_path(), "/jail/sock"));
    release_parked(slot);
}

ASTIA_TEST(unix_dgram_sendto_recvfrom_roundtrip) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    ASTIA_CHECK(fs::create_unix_socket(sender, SOCK_DGRAM) == 0);
    ASTIA_CHECK(fs::create_unix_socket(receiver, SOCK_DGRAM) == 0);

    if (!sender || !receiver)
        return;

    auto sender_sock   = sender->parent()->as_dgram_sock();
    auto receiver_sock = receiver->parent()->as_dgram_sock();

    ASTIA_CHECK(sender_sock.has_value);
    ASTIA_CHECK(receiver_sock.has_value);

    if (!sender_sock || !receiver_sock)
        return;

    ASTIA_CHECK(sender_sock->bind(socket_address("/tmp/msg-a")) == 0);
    ASTIA_CHECK(receiver_sock->bind(socket_address("/tmp/msg-b")) == 0);

    set_unix_lookup_endpoint(receiver->parent());

    const u8 payload[] = {'p', 'i', 'n', 'g'};

    const i64 sent = drive_task(sender_sock->sendto(
        astia::span<const u8>(payload, sizeof payload), socket_address("/tmp/msg-b")));

    ASTIA_CHECK(sent == 4);

    u8 output[8]{};

    const fs::message message =
        drive_task(receiver_sock->recvfrom(astia::span<u8>(output, sizeof output)));

    ASTIA_CHECK(message.length == 4);
    ASTIA_CHECK(output[0] == 'p' && output[1] == 'i' && output[2] == 'n' &&
                output[3] == 'g');
    ASTIA_CHECK(message.source.family == AF_UNIX);
}

ASTIA_TEST(unix_dgram_empty_datagram_is_consumed_once) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_dgram_pair(sender, receiver))
        return;

    ASTIA_CHECK(send_empty_datagram(*sender) == 0);

    const fs::message empty = receive_datagram(*receiver, span<u8>());

    ASTIA_CHECK(empty.length == 0);

    receiver->set_status_flags(static_cast<u32>(fs::open_file_status_flags::nonblock));

    u8 value = 0;

    auto next = receiver->read(span<u8>(&value, 1));

    ASTIA_CHECK(next.resume());
    ASTIA_CHECK(next.done());
    ASTIA_CHECK(next.failed());
    ASTIA_CHECK(next.error() == astia::error_t::eagain);
}

ASTIA_TEST(unix_dgram_empty_then_payload_preserves_order) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_dgram_pair(sender, receiver))
        return;

    ASTIA_CHECK(send_empty_datagram(*sender) == 0);
    ASTIA_CHECK(write_datagram(*sender, 0x33) == 1);

    u8 output[1]{};

    const fs::message empty =
        receive_datagram(*receiver, span<u8>(output, sizeof output));

    ASTIA_CHECK(empty.length == 0);

    u8 value = 0;

    ASTIA_CHECK(read_datagram(*receiver, value) == 1);
    ASTIA_CHECK(value == 0x33);
}

ASTIA_TEST(unix_dgram_empty_message_delivers_control) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    dgram_aio_pair pair;

    if (!prepare_dgram_aio(pair))
        return;

    const auto gifted = aio_test::make_open_file(new aio_test::fake_file);

    const i32 source_fd = install_descriptor(gifted);

    ASTIA_CHECK(source_fd >= 3);

    const u32 baseline = descriptor_count();

    ASTIA_CHECK(send_rights_datagram(pair.sender_fd, nullptr, 0, source_fd) == 0);

    u8 control[fs::unix_control_max_bytes]{};

    received_rights rights;

    ASTIA_CHECK(recv_rights_datagram(pair.receiver_fd, nullptr, 0, control,
                                     sizeof control, rights) == 0);
    ASTIA_CHECK(rights.controllen == rights_control_bytes);
    ASTIA_CHECK((rights.msg_flags & ASTIA_MSG_CTRUNC) == 0);
    ASTIA_CHECK(rights.fd >= 3);

    if (rights.fd >= 3) {
        ASTIA_CHECK(proc::current_process()->descriptor(fd_t{rights.fd}).get() ==
                    gifted.get());

        clear_descriptor(rights.fd);
    }

    ASTIA_CHECK(descriptor_count() == baseline);
}

ASTIA_TEST(unix_dgram_blocking_empty_receive_parks_and_wakes) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_dgram_pair(sender, receiver))
        return;

    auto ops = receiver->parent()->as_dgram_sock();

    ASTIA_CHECK(ops.has_value);

    if (!ops)
        return;

    auto blocked = ops->recvfrom(span<u8>());

    ASTIA_CHECK(blocked.resume());
    ASTIA_CHECK(!blocked.done());

    ASTIA_CHECK(send_empty_datagram(*sender) == 0);

    receiver->parent()->pending().service();

    ASTIA_CHECK(blocked.done());
    ASTIA_CHECK(!blocked.failed());
    ASTIA_CHECK(blocked.value()->length == 0);
}

ASTIA_TEST(unix_dgram_nonblocking_full_queue_returns_eagain) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_dgram_pair(sender, receiver))
        return;

    sender->set_status_flags(static_cast<u32>(fs::open_file_status_flags::nonblock));

    for (u32 i = 0; i < dgram_queue_capacity; ++i) {
        ASTIA_CHECK(write_datagram(*sender, static_cast<u8>(i)) == 1);
    }

    const u8 overflow = 0xee;

    auto rejected = sender->write(span<const u8>(&overflow, 1));

    ASTIA_CHECK(rejected.resume());
    ASTIA_CHECK(rejected.done());
    ASTIA_CHECK(rejected.failed());
    ASTIA_CHECK(rejected.error() == astia::error_t::eagain);

    for (u32 i = 0; i < dgram_queue_capacity; ++i) {
        u8 received = 0;

        ASTIA_CHECK(read_datagram(*receiver, received) == 1);
        ASTIA_CHECK(received == static_cast<u8>(i));
    }

    ASTIA_CHECK(write_datagram(*sender, 0x42) == 1);

    u8 received = 0;

    ASTIA_CHECK(read_datagram(*receiver, received) == 1);
    ASTIA_CHECK(received == 0x42);
}

ASTIA_TEST(unix_dgram_blocking_full_queue_waits_for_space) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_dgram_pair(sender, receiver))
        return;

    for (u32 i = 0; i < dgram_queue_capacity; ++i) {
        ASTIA_CHECK(write_datagram(*sender, static_cast<u8>(i)) == 1);
    }

    const u8 overflow = 0x7a;

    auto blocked = sender->write(span<const u8>(&overflow, 1));

    ASTIA_CHECK(blocked.resume());
    ASTIA_CHECK(!blocked.done());

    u8 received = 0;

    ASTIA_CHECK(read_datagram(*receiver, received) == 1);
    ASTIA_CHECK(received == 0);

    sender->parent()->pending().service();

    ASTIA_CHECK(blocked.done());
    ASTIA_CHECK(!blocked.failed());
    ASTIA_CHECK(*blocked.value() == 1);

    for (u32 i = 1; i < dgram_queue_capacity; ++i) {
        ASTIA_CHECK(read_datagram(*receiver, received) == 1);
        ASTIA_CHECK(received == static_cast<u8>(i));
    }

    ASTIA_CHECK(read_datagram(*receiver, received) == 1);
    ASTIA_CHECK(received == overflow);
}

ASTIA_TEST(unix_stream_sendmsg_recvmsg_roundtrip) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    ASTIA_CHECK(fs::unix_socketpair(left, right, SOCK_STREAM) == 0);

    if (!left || !right)
        return;

    auto left_sock  = left->parent()->as_stream_sock();
    auto right_sock = right->parent()->as_stream_sock();

    ASTIA_CHECK(left_sock.has_value);
    ASTIA_CHECK(right_sock.has_value);

    if (!left_sock || !right_sock)
        return;

    const u8 payload[] = {'s', 't', 'r', 'e', 'a', 'm'};

    const i64 sent = drive_task(
        left_sock->sendmsg(astia::span<const u8>(payload, sizeof payload), {}));

    ASTIA_CHECK(sent == 6);

    u8 output[8]{};

    const fs::message message =
        drive_task(right_sock->recvmsg(astia::span<u8>(output, sizeof output)));

    ASTIA_CHECK(message.length == 6);
    ASTIA_CHECK(output[0] == 's' && output[5] == 'm');
    ASTIA_CHECK(!message.control);
    ASTIA_CHECK(message.flags == 0);
}

ASTIA_TEST(aio_unix_stream_recvfrom_reads_without_source) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    auto left_sock = left->parent()->as_stream_sock();

    ASTIA_CHECK(left_sock.has_value);

    if (!left_sock)
        return;

    const i32 fd = install_descriptor(right);

    ASTIA_CHECK(fd >= 3);

    const u8 payload[] = {'s', 't', 'r', 'e', 'a', 'm'};

    ASTIA_CHECK(drive_task(left_sock->sendmsg(
                    astia::span<const u8>(payload, sizeof payload), {})) == 6);

    u8 output[8]{};

    astia_sockaddr       address{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    ASTIA_CHECK(dispatch_recvfrom(fd, output, sizeof output, address, capture, slot, 0) ==
                static_cast<i32>(sizeof payload));
    ASTIA_CHECK(__builtin_memcmp(output, payload, sizeof payload) == 0);
    ASTIA_CHECK(address.family == 0);
    ASTIA_CHECK(address.len == 0);
}

ASTIA_TEST(unix_dgram_sendmsg_recvmsg_transfers_descriptor) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    dgram_aio_pair pair;

    if (!prepare_dgram_aio(pair))
        return;

    const auto gifted = aio_test::make_open_file(new aio_test::fake_file);

    const i32 source_fd = install_descriptor(gifted);

    ASTIA_CHECK(source_fd >= 3);

    const u32 baseline  = descriptor_count();
    const u8  payload[] = {'d', 'g', 'r', 'a', 'm'};

    ASTIA_CHECK(send_rights_datagram(pair.sender_fd, payload, sizeof payload,
                                     source_fd) == static_cast<i32>(sizeof payload));

    u8 data[8]{};
    u8 control[fs::unix_control_max_bytes]{};

    received_rights rights;

    ASTIA_CHECK(recv_rights_datagram(pair.receiver_fd, data, sizeof data, control,
                                     sizeof control,
                                     rights) == static_cast<i32>(sizeof payload));
    ASTIA_CHECK(__builtin_memcmp(data, payload, sizeof payload) == 0);
    ASTIA_CHECK(rights.controllen == rights_control_bytes);
    ASTIA_CHECK((rights.msg_flags & ASTIA_MSG_CTRUNC) == 0);
    ASTIA_CHECK(rights.fd >= 3);

    if (rights.fd >= 3) {
        ASTIA_CHECK(proc::current_process()->descriptor(fd_t{rights.fd}).get() ==
                    gifted.get());
        ASTIA_CHECK((descriptor_flags(rights.fd) & ASTIA_FD_CLOEXEC) == 0);
        ASTIA_CHECK(descriptor_count() == baseline + 1);

        clear_descriptor(rights.fd);
    }

    ASTIA_CHECK(descriptor_count() == baseline);
}

ASTIA_TEST(unix_dgram_sendmsg_keeps_control_per_datagram) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    dgram_aio_pair pair;

    if (!prepare_dgram_aio(pair))
        return;

    const auto first  = aio_test::make_open_file(new aio_test::fake_file);
    const auto second = aio_test::make_open_file(new aio_test::fake_file);

    const i32 first_fd  = install_descriptor(first);
    const i32 second_fd = install_descriptor(second);

    ASTIA_CHECK(first_fd >= 3 && second_fd >= 3);

    const u32 baseline       = descriptor_count();
    const u8  payloads[2][2] = {{'a', 1}, {'b', 2}};

    ASTIA_CHECK(send_rights_datagram(pair.sender_fd, payloads[0], sizeof payloads[0],
                                     first_fd) == 2);
    ASTIA_CHECK(send_rights_datagram(pair.sender_fd, payloads[1], sizeof payloads[1],
                                     second_fd) == 2);

    u8 data[4]{};
    u8 control[fs::unix_control_max_bytes]{};

    received_rights rights;

    ASTIA_CHECK(recv_rights_datagram(pair.receiver_fd, data, sizeof data, control,
                                     sizeof control, rights) == 2);
    ASTIA_CHECK(__builtin_memcmp(data, payloads[0], sizeof payloads[0]) == 0);
    ASTIA_CHECK(rights.fd >= 3 &&
                proc::current_process()->descriptor(fd_t{rights.fd}).get() ==
                    first.get());

    if (rights.fd >= 3)
        clear_descriptor(rights.fd);

    ASTIA_CHECK(recv_rights_datagram(pair.receiver_fd, data, sizeof data, control,
                                     sizeof control, rights) == 2);
    ASTIA_CHECK(__builtin_memcmp(data, payloads[1], sizeof payloads[1]) == 0);
    ASTIA_CHECK(rights.fd >= 3 &&
                proc::current_process()->descriptor(fd_t{rights.fd}).get() ==
                    second.get());

    if (rights.fd >= 3)
        clear_descriptor(rights.fd);

    ASTIA_CHECK(descriptor_count() == baseline);
}

ASTIA_TEST(unix_dgram_recvmsg_truncated_control_reports_ctrunc) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    dgram_aio_pair pair;

    if (!prepare_dgram_aio(pair))
        return;

    const auto gifted = aio_test::make_open_file(new aio_test::fake_file);

    const i32 source_fd = install_descriptor(gifted);

    ASTIA_CHECK(source_fd >= 3);

    const u32 baseline = descriptor_count();

    ASTIA_CHECK(send_rights_datagram(pair.sender_fd, "t", 1, source_fd) == 1);

    u8 data[4]{};
    u8 control[control_header_bytes]{};

    received_rights rights;

    ASTIA_CHECK(recv_rights_datagram(pair.receiver_fd, data, sizeof data, control,
                                     sizeof control, rights) == 1);
    ASTIA_CHECK(data[0] == 't');
    ASTIA_CHECK(rights.controllen == 0);
    ASTIA_CHECK((rights.msg_flags & ASTIA_MSG_CTRUNC) != 0);
    ASTIA_CHECK(descriptor_count() == baseline);
}

ASTIA_TEST(unix_dgram_recvmsg_control_fault_rolls_back_descriptors) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    dgram_aio_pair pair;

    if (!prepare_dgram_aio(pair))
        return;

    const auto gifted = aio_test::make_open_file(new aio_test::fake_file);

    const i32 source_fd = install_descriptor(gifted);

    ASTIA_CHECK(source_fd >= 3);

    const u32 baseline = descriptor_count();

    ASTIA_CHECK(send_rights_datagram(pair.sender_fd, "f", 1, source_fd) == 1);

    u8 data[4]{};
    u8 control[fs::unix_control_max_bytes]{};

    astia_msghdr header{};

    header.control    = control;
    header.controllen = sizeof control;

    astia::io::aio::test_support::cq_capture capture;
    aio::ring::ring_slot                     slot{};

    set_copy_out_fault(control, sizeof control);

    const i32 result =
        dispatch_recvmsg(pair.receiver_fd, data, sizeof data, header, capture, slot, 0);

    clear_copy_out_fault();

    ASTIA_CHECK(result == -EFAULT);
    ASTIA_CHECK(descriptor_count() == baseline);
    ASTIA_CHECK(descriptor_present(source_fd));
    ASTIA_CHECK(descriptor_present(pair.sender_fd));
    ASTIA_CHECK(descriptor_present(pair.receiver_fd));
    ASTIA_CHECK(pair.receiver->poll(POLLIN) == 0);
}

ASTIA_TEST(unix_dgram_sendmsg_rejects_unknown_descriptor_without_queueing) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    dgram_aio_pair pair;

    if (!prepare_dgram_aio(pair))
        return;

    const u32 baseline = descriptor_count();

    ASTIA_CHECK(send_rights_datagram(pair.sender_fd, "r", 1, 99) == -EBADF);
    ASTIA_CHECK(descriptor_count() == baseline);

    ASTIA_CHECK(write_datagram(*pair.sender, 'n') == 1);

    u8 received = 0;

    ASTIA_CHECK(read_datagram(*pair.receiver, received) == 1);
    ASTIA_CHECK(received == 'n');
}

ASTIA_TEST(unix_stream_recvmsg_control_fault_rolls_back_descriptors) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_stream_pair(sender, receiver))
        return;

    const i32 sender_fd   = install_descriptor(sender);
    const i32 receiver_fd = install_descriptor(receiver);
    const i32 source_fd =
        install_descriptor(aio_test::make_open_file(new aio_test::fake_file));

    ASTIA_CHECK(sender_fd >= 3 && receiver_fd >= 3 && source_fd >= 3);

    const u32 baseline = descriptor_count();

    ASTIA_CHECK(send_rights_message(*sender, source_fd, 'f') == 1);

    u8 data[8]{};
    u8 control[fs::unix_control_max_bytes]{};

    astia_msghdr header{};

    header.control    = control;
    header.controllen = sizeof control;
    header.flags      = ASTIA_MSG_CMSG_CLOEXEC;

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    set_copy_out_fault(control, sizeof control);

    const i32 result =
        dispatch_recvmsg(receiver_fd, data, sizeof data, header, capture, slot, 0);

    clear_copy_out_fault();

    ASTIA_CHECK(result == -EFAULT);
    ASTIA_CHECK(descriptor_count() == baseline);
    ASTIA_CHECK(descriptor_present(source_fd));
    ASTIA_CHECK(descriptor_present(sender_fd));
    ASTIA_CHECK(descriptor_present(receiver_fd));

    clear_descriptor(source_fd);

    ASTIA_CHECK(!descriptor_present(source_fd));
}

ASTIA_TEST(unix_stream_recvmsg_control_success_installs_descriptor) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_stream_pair(sender, receiver))
        return;

    const i32 sender_fd   = install_descriptor(sender);
    const i32 receiver_fd = install_descriptor(receiver);

    const auto gifted = aio_test::make_open_file(new aio_test::fake_file);

    const i32 source_fd = install_descriptor(gifted);

    ASTIA_CHECK(sender_fd >= 3 && receiver_fd >= 3 && source_fd >= 3);

    ASTIA_CHECK(send_rights_message(*sender, source_fd, 's') == 1);

    u8 data[8]{};
    u8 control[fs::unix_control_max_bytes]{};

    astia_msghdr header{};

    header.control    = control;
    header.controllen = sizeof control;

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    const i32 result =
        dispatch_recvmsg(receiver_fd, data, sizeof data, header, capture, slot, 0);

    ASTIA_CHECK(result == 1);
    ASTIA_CHECK(data[0] == 's');
    ASTIA_CHECK(header.controllen == rights_control_bytes);
    ASTIA_CHECK((header.msg_flags & ASTIA_MSG_CTRUNC) == 0);

    i32 received_fd = -1;

    __builtin_memcpy(&received_fd, control + control_header_bytes, sizeof received_fd);

    ASTIA_CHECK(received_fd >= 3);
    ASTIA_CHECK(descriptor_present(received_fd));
    ASTIA_CHECK(proc::current_process()->descriptor(fd_t{received_fd}).get() ==
                gifted.get());
    ASTIA_CHECK((descriptor_flags(received_fd) & ASTIA_FD_CLOEXEC) == 0);

    clear_descriptor(received_fd);

    ASTIA_CHECK(!descriptor_present(received_fd));
}

ASTIA_TEST(unix_stream_recvmsg_control_preserves_send_order) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_stream_pair(sender, receiver))
        return;

    const i32 sender_fd   = install_descriptor(sender);
    const i32 receiver_fd = install_descriptor(receiver);

    const auto first  = aio_test::make_open_file(new aio_test::fake_file);
    const auto second = aio_test::make_open_file(new aio_test::fake_file);

    const i32 first_source  = install_descriptor(first);
    const i32 second_source = install_descriptor(second);

    ASTIA_CHECK(sender_fd >= 3 && receiver_fd >= 3);
    ASTIA_CHECK(first_source >= 3 && second_source >= 3);

    const u32 baseline = descriptor_count();

    ASTIA_CHECK(send_rights_message(*sender, first_source, 'a') == 1);
    ASTIA_CHECK(send_rights_message(*sender, second_source, 'b') == 1);

    for (u32 i = 0; i < 2; ++i) {
        u8 data[8]{};
        u8 control[fs::unix_control_max_bytes]{};

        astia_msghdr header{};

        header.control    = control;
        header.controllen = sizeof control;

        cq_capture           capture;
        aio::ring::ring_slot slot{};

        // The fixture's stack slot stands in for a real ring slot, which always
        // names the submitting process; the accept path reads that owner.
        if (proc::current_process() != nullptr)
            slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

        const i32 result =
            dispatch_recvmsg(receiver_fd, data, sizeof data, header, capture, slot, 0);

        ASTIA_CHECK(result == 1);
        ASTIA_CHECK(data[0] == (i == 0 ? 'a' : 'b'));
        ASTIA_CHECK(header.controllen == rights_control_bytes);
        ASTIA_CHECK((header.msg_flags & ASTIA_MSG_CTRUNC) == 0);

        i32 received_fd = -1;

        __builtin_memcpy(&received_fd, control + control_header_bytes,
                         sizeof received_fd);

        ASTIA_CHECK(received_fd >= 3);
        ASTIA_CHECK(proc::current_process()->descriptor(fd_t{received_fd}).get() ==
                    (i == 0 ? first.get() : second.get()));
        ASTIA_CHECK((descriptor_flags(received_fd) & ASTIA_FD_CLOEXEC) == 0);

        clear_descriptor(received_fd);
    }

    ASTIA_CHECK(descriptor_count() == baseline);

    clear_descriptor(first_source);
    clear_descriptor(second_source);
}

ASTIA_TEST(unix_stream_concurrent_sendmsg_keeps_control_per_call) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_stream_pair(sender, receiver))
        return;

    auto sender_sock   = sender->parent()->as_stream_sock();
    auto receiver_sock = receiver->parent()->as_stream_sock();

    ASTIA_CHECK(sender_sock.has_value && receiver_sock.has_value);

    if (!sender_sock || !receiver_sock)
        return;

    const auto first  = aio_test::make_open_file(new aio_test::fake_file);
    const auto second = aio_test::make_open_file(new aio_test::fake_file);

    const i32 first_fd  = install_descriptor(first);
    const i32 second_fd = install_descriptor(second);

    ASTIA_CHECK(first_fd >= 3 && second_fd >= 3);

    const mm::shptr<fs::unix_control> controls[2] = {parse_rights_control(first_fd),
                                                     parse_rights_control(second_fd)};

    ASTIA_CHECK(bool(controls[0]) && bool(controls[1]));

    if (!controls[0] || !controls[1])
        return;

    ASTIA_CHECK(fill_stream(*sender) == stream_capacity_bytes);

    const u8 payloads[2] = {'a', 'b'};

    std::atomic<bool> parked[2]  = {false, false};
    std::atomic<bool> release[2] = {false, false};
    std::atomic<i64>  results[2] = {-1, -1};

    auto run_send = [&](u32 index) {
        auto task =
            sender_sock->sendmsg(span<const u8>(&payloads[index], 1), controls[index]);

        ASTIA_CHECK(task.resume());
        ASTIA_CHECK(!task.done());

        parked[index].store(true, std::memory_order_release);

        while (!release[index].load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }

        ASTIA_CHECK(task.done());
        ASTIA_CHECK(!task.failed());

        if (task.done() && !task.failed() && task.value())
            results[index].store(*task.value());
    };

    std::thread first_thread([&] { run_send(0); });
    std::thread second_thread([&] { run_send(1); });

    for (u32 index = 0; index < 2; ++index) {
        while (!parked[index].load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    }

    u8 drained[stream_capacity_bytes]{};

    ASTIA_CHECK(drive_task(receiver->read(span<u8>(drained, sizeof drained))) ==
                static_cast<i64>(stream_capacity_bytes));

    sender->parent()->pending().service();

    release[0].store(true, std::memory_order_release);
    release[1].store(true, std::memory_order_release);

    first_thread.join();
    second_thread.join();

    ASTIA_CHECK(results[0].load() == 1);
    ASTIA_CHECK(results[1].load() == 1);

    for (u32 index = 0; index < 2; ++index) {
        const received_message message = recv_stream_message(*receiver_sock);

        ASTIA_CHECK(message.length == 1);
        ASTIA_CHECK(bool(message.control));

        if (message.payload == 'a')
            ASTIA_CHECK(message.control &&
                        message.control->files[0].get() == first.get());
        else if (message.payload == 'b')
            ASTIA_CHECK(message.control &&
                        message.control->files[0].get() == second.get());
        else
            ASTIA_CHECK(false);
    }
}

ASTIA_TEST(unix_stream_plain_write_ignores_parked_sendmsg_control) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_stream_pair(sender, receiver))
        return;

    auto sender_sock   = sender->parent()->as_stream_sock();
    auto receiver_sock = receiver->parent()->as_stream_sock();

    ASTIA_CHECK(sender_sock.has_value && receiver_sock.has_value);

    if (!sender_sock || !receiver_sock)
        return;

    const auto gifted = aio_test::make_open_file(new aio_test::fake_file);

    const i32 source_fd = install_descriptor(gifted);

    ASTIA_CHECK(source_fd >= 3);

    const auto control = parse_rights_control(source_fd);

    ASTIA_CHECK(bool(control));

    if (!control)
        return;

    ASTIA_CHECK(fill_stream(*sender) == stream_capacity_bytes);

    const u8 parked_payload = 'a';

    auto parked = sender_sock->sendmsg(span<const u8>(&parked_payload, 1), control);

    ASTIA_CHECK(parked.resume());
    ASTIA_CHECK(!parked.done());

    u8 drained[stream_capacity_bytes]{};

    ASTIA_CHECK(drive_task(receiver->read(span<u8>(drained, sizeof drained))) ==
                static_cast<i64>(stream_capacity_bytes));

    const u8 plain_payload = 'w';

    ASTIA_CHECK(drive_task(sender->write(span<const u8>(&plain_payload, 1))) == 1);

    sender->parent()->pending().service();

    ASTIA_CHECK(parked.done());
    ASTIA_CHECK(!parked.failed());
    ASTIA_CHECK(parked.value() != nullptr);

    if (parked.value())
        ASTIA_CHECK(*parked.value() == 1);

    // The parked sendmsg resumes as soon as the drain frees space, so its
    // own bytes carry the control and the later plain call follows without
    // it - the isolation this pins is that a control never rides another
    // call's bytes.
    const received_message queued = recv_stream_message(*receiver_sock);

    ASTIA_CHECK(queued.length == 1);
    ASTIA_CHECK(queued.payload == 'a');
    ASTIA_CHECK(bool(queued.control));

    if (queued.control)
        ASTIA_CHECK(queued.control->files[0].get() == gifted.get());

    const received_message plain = recv_stream_message(*receiver_sock);

    ASTIA_CHECK(plain.length == 1);
    ASTIA_CHECK(plain.payload == 'w');
    ASTIA_CHECK(!plain.control);
}

ASTIA_TEST(unix_stream_blocked_sendmsg_keeps_control_for_its_own_bytes) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_stream_pair(sender, receiver))
        return;

    auto sender_sock   = sender->parent()->as_stream_sock();
    auto receiver_sock = receiver->parent()->as_stream_sock();

    ASTIA_CHECK(sender_sock.has_value && receiver_sock.has_value);

    if (!sender_sock || !receiver_sock)
        return;

    const auto gifted = aio_test::make_open_file(new aio_test::fake_file);

    const i32 source_fd = install_descriptor(gifted);

    ASTIA_CHECK(source_fd >= 3);

    const auto control = parse_rights_control(source_fd);

    ASTIA_CHECK(bool(control));

    if (!control)
        return;

    ASTIA_CHECK(fill_stream(*sender) == stream_capacity_bytes);

    const u8 parked_payload = 'a';

    auto parked = sender_sock->sendmsg(span<const u8>(&parked_payload, 1), control);

    ASTIA_CHECK(parked.resume());
    ASTIA_CHECK(!parked.done());

    u8 drained[stream_capacity_bytes]{};

    ASTIA_CHECK(drive_task(receiver->read(span<u8>(drained, sizeof drained))) ==
                static_cast<i64>(stream_capacity_bytes));

    const mm::shptr<fs::unix_control> no_control{};

    const u8 plain_payload = 'b';

    ASTIA_CHECK(drive_task(sender_sock->sendmsg(span<const u8>(&plain_payload, 1),
                                                no_control)) == 1);

    sender->parent()->pending().service();

    ASTIA_CHECK(parked.done());
    ASTIA_CHECK(!parked.failed());
    ASTIA_CHECK(parked.value() != nullptr);

    if (parked.value())
        ASTIA_CHECK(*parked.value() == 1);

    // The parked sendmsg resumes as soon as the drain frees space, so its
    // own bytes carry the control and the later plain call follows without
    // it - the isolation this pins is that a control never rides another
    // call's bytes.
    const received_message queued = recv_stream_message(*receiver_sock);

    ASTIA_CHECK(queued.length == 1);
    ASTIA_CHECK(queued.payload == 'a');
    ASTIA_CHECK(bool(queued.control));

    if (queued.control)
        ASTIA_CHECK(queued.control->files[0].get() == gifted.get());

    const received_message plain = recv_stream_message(*receiver_sock);

    ASTIA_CHECK(plain.length == 1);
    ASTIA_CHECK(plain.payload == 'b');
    ASTIA_CHECK(!plain.control);
}

ASTIA_TEST(unix_stream_recvmsg_control_waits_for_anchor_byte) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_stream_pair(sender, receiver))
        return;

    const i32 sender_fd   = install_descriptor(sender);
    const i32 receiver_fd = install_descriptor(receiver);

    const auto gifted = aio_test::make_open_file(new aio_test::fake_file);

    const i32 source_fd = install_descriptor(gifted);

    ASTIA_CHECK(sender_fd >= 3 && receiver_fd >= 3 && source_fd >= 3);

    const u32 baseline = descriptor_count();
    const u8  prefix[] = {'a', 'b', 'c', 'd'};

    ASTIA_CHECK(drive_task(sender->write(span<const u8>(prefix, sizeof prefix))) == 4);
    ASTIA_CHECK(send_rights_message(*sender, source_fd, 'x') == 1);

    {
        u8 data[8]{};
        u8 control[fs::unix_control_max_bytes]{};

        astia_msghdr header{};

        header.control    = control;
        header.controllen = sizeof control;

        cq_capture           capture;
        aio::ring::ring_slot slot{};

        // The fixture's stack slot stands in for a real ring slot, which always
        // names the submitting process; the accept path reads that owner.
        if (proc::current_process() != nullptr)
            slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

        const i32 result =
            dispatch_recvmsg(receiver_fd, data, sizeof data, header, capture, slot, 0);

        ASTIA_CHECK(result == 4);
        ASTIA_CHECK(data[0] == 'a' && data[3] == 'd');
        ASTIA_CHECK(header.controllen == 0);
        ASTIA_CHECK(header.msg_flags == 0);
        ASTIA_CHECK(descriptor_count() == baseline);
    }

    {
        u8 data[8]{};
        u8 control[fs::unix_control_max_bytes]{};

        astia_msghdr header{};

        header.control    = control;
        header.controllen = sizeof control;

        cq_capture           capture;
        aio::ring::ring_slot slot{};

        // The fixture's stack slot stands in for a real ring slot, which always
        // names the submitting process; the accept path reads that owner.
        if (proc::current_process() != nullptr)
            slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

        const i32 result =
            dispatch_recvmsg(receiver_fd, data, sizeof data, header, capture, slot, 0);

        ASTIA_CHECK(result == 1);
        ASTIA_CHECK(data[0] == 'x');
        ASTIA_CHECK(header.controllen == rights_control_bytes);
        ASTIA_CHECK((header.msg_flags & ASTIA_MSG_CTRUNC) == 0);

        i32 received_fd = -1;

        __builtin_memcpy(&received_fd, control + control_header_bytes,
                         sizeof received_fd);

        ASTIA_CHECK(received_fd >= 3);
        ASTIA_CHECK(proc::current_process()->descriptor(fd_t{received_fd}).get() ==
                    gifted.get());

        clear_descriptor(received_fd);
    }

    ASTIA_CHECK(descriptor_count() == baseline);

    clear_descriptor(source_fd);
}

ASTIA_TEST(unix_stream_recvmsg_control_truncation_reports_ctrunc) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> sender;
    mm::shptr<fs::open_file> receiver;

    if (!make_stream_pair(sender, receiver))
        return;

    const i32 sender_fd   = install_descriptor(sender);
    const i32 receiver_fd = install_descriptor(receiver);

    const auto gifted = aio_test::make_open_file(new aio_test::fake_file);

    const i32 source_fd = install_descriptor(gifted);

    ASTIA_CHECK(sender_fd >= 3 && receiver_fd >= 3 && source_fd >= 3);

    const u32 baseline = descriptor_count();

    ASTIA_CHECK(send_rights_message(*sender, source_fd, 't') == 1);

    u8 data[8]{};
    u8 control[sizeof(astia_cmsghdr)]{};

    astia_msghdr header{};

    header.control    = control;
    header.controllen = sizeof control;

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    const i32 result =
        dispatch_recvmsg(receiver_fd, data, sizeof data, header, capture, slot, 0);

    ASTIA_CHECK(result == 1);
    ASTIA_CHECK(data[0] == 't');
    ASTIA_CHECK(header.controllen == 0);
    ASTIA_CHECK(header.msg_flags == ASTIA_MSG_CTRUNC);
    ASTIA_CHECK(descriptor_count() == baseline);

    clear_descriptor(source_fd);
}

ASTIA_TEST(unix_stream_nonblocking_empty_read_returns_eagain) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    right->set_status_flags(static_cast<u32>(fs::open_file_status_flags::nonblock));

    u8 value = 0;

    auto read = right->read(span<u8>(&value, 1));

    ASTIA_CHECK(read.resume());
    ASTIA_CHECK(read.done());
    ASTIA_CHECK(read.failed());
    ASTIA_CHECK(read.error() == astia::error_t::eagain);
}

ASTIA_TEST(unix_stream_nonblocking_full_write_returns_eagain) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    ASTIA_CHECK(fill_stream(*left) == stream_capacity_bytes);

    left->set_status_flags(static_cast<u32>(fs::open_file_status_flags::nonblock));

    const u8 overflow = 0xee;

    auto write = left->write(span<const u8>(&overflow, 1));

    ASTIA_CHECK(write.resume());
    ASTIA_CHECK(write.done());
    ASTIA_CHECK(write.failed());
    ASTIA_CHECK(write.error() == astia::error_t::eagain);
}

ASTIA_TEST(unix_stream_blocking_read_parks_and_wakes) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    u8 value = 0;

    auto blocked = left->read(span<u8>(&value, 1));

    ASTIA_CHECK(blocked.resume());
    ASTIA_CHECK(!blocked.done());
    ASTIA_CHECK(!left->parent()->pending().full());

    const u8 payload = 0x5a;

    auto sent = right->write(span<const u8>(&payload, 1));

    ASTIA_CHECK(sent.resume());
    ASTIA_CHECK(sent.done());
    ASTIA_CHECK(!sent.failed());

    left->parent()->pending().service();

    ASTIA_CHECK(blocked.done());
    ASTIA_CHECK(!blocked.failed());
    ASTIA_CHECK(*blocked.value() == 1);
    ASTIA_CHECK(value == payload);
}

ASTIA_TEST(unix_stream_shutdown_shut_rd_completes_parked_read_with_eof) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    auto left_sock = left->parent()->as_stream_sock();

    ASTIA_CHECK(left_sock.has_value);

    if (!left_sock)
        return;

    u8 value = 0;

    auto blocked = left->read(span<u8>(&value, 1));

    ASTIA_CHECK(blocked.resume());
    ASTIA_CHECK(!blocked.done());

    ASTIA_CHECK(left_sock->shutdown(SHUT_RD) == 0);

    for (u32 attempt = 0; attempt < 4 && !blocked.done(); ++attempt) {
        left->parent()->pending().service();
    }

    ASTIA_CHECK(blocked.done());
    ASTIA_CHECK(!blocked.failed());
    ASTIA_CHECK(*blocked.value() == 0);

    auto eof = left->read(span<u8>(&value, 1));

    ASTIA_CHECK(eof.resume());
    ASTIA_CHECK(eof.done());
    ASTIA_CHECK(!eof.failed());
    ASTIA_CHECK(*eof.value() == 0);
}

ASTIA_TEST(unix_stream_peer_shutdown_shut_wr_completes_parked_read_with_eof) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    auto left_sock  = left->parent()->as_stream_sock();
    auto right_sock = right->parent()->as_stream_sock();

    ASTIA_CHECK(left_sock.has_value);
    ASTIA_CHECK(right_sock.has_value);

    if (!left_sock || !right_sock)
        return;

    u8 value = 0;

    auto blocked = left->read(span<u8>(&value, 1));

    ASTIA_CHECK(blocked.resume());
    ASTIA_CHECK(!blocked.done());

    ASTIA_CHECK(right_sock->shutdown(SHUT_WR) == 0);

    for (u32 attempt = 0; attempt < 4 && !blocked.done(); ++attempt) {
        left->parent()->pending().service();
    }

    ASTIA_CHECK(blocked.done());
    ASTIA_CHECK(!blocked.failed());
    ASTIA_CHECK(*blocked.value() == 0);
}

ASTIA_TEST(unix_stream_peer_shutdown_shut_rd_fails_write_with_epipe) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    auto left_sock = left->parent()->as_stream_sock();

    ASTIA_CHECK(left_sock.has_value);

    if (!left_sock)
        return;

    ASTIA_CHECK(left_sock->shutdown(SHUT_RD) == 0);

    const u8 payload = 0x33;

    auto write = right->write(span<const u8>(&payload, 1));

    ASTIA_CHECK(write.resume());
    ASTIA_CHECK(write.done());
    ASTIA_CHECK(write.failed());
    ASTIA_CHECK(write.error() == astia::error_t::epipe);
}

ASTIA_TEST(unix_stream_shutdown_both_directions_wakes_readers_and_writers) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    auto left_sock = left->parent()->as_stream_sock();

    ASTIA_CHECK(left_sock.has_value);

    if (!left_sock)
        return;

    ASTIA_CHECK(fill_stream(*left) == stream_capacity_bytes);

    const u8 overflow = 0x44;

    auto blocked_write = left->write(span<const u8>(&overflow, 1));

    ASTIA_CHECK(blocked_write.resume());
    ASTIA_CHECK(!blocked_write.done());

    u8 value = 0;

    auto blocked_read = left->read(span<u8>(&value, 1));

    ASTIA_CHECK(blocked_read.resume());
    ASTIA_CHECK(!blocked_read.done());

    ASTIA_CHECK(left_sock->shutdown(SHUT_RDWR) == 0);

    for (u32 attempt = 0; attempt < 4 && (!blocked_read.done() || !blocked_write.done());
         ++attempt) {
        left->parent()->pending().service();
    }

    ASTIA_CHECK(blocked_read.done());
    ASTIA_CHECK(!blocked_read.failed());
    ASTIA_CHECK(*blocked_read.value() == 0);

    ASTIA_CHECK(blocked_write.done());
    ASTIA_CHECK(blocked_write.failed());
    ASTIA_CHECK(blocked_write.error() == astia::error_t::epipe);
}

ASTIA_TEST(unix_stream_blocking_full_write_parks_and_wakes) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    ASTIA_CHECK(fill_stream(*left) == stream_capacity_bytes);

    const u8 overflow = 0x77;

    auto blocked = left->write(span<const u8>(&overflow, 1));

    ASTIA_CHECK(blocked.resume());
    ASTIA_CHECK(!blocked.done());

    u8 drained = 0;

    auto read = right->read(span<u8>(&drained, 1));

    ASTIA_CHECK(read.resume());
    ASTIA_CHECK(read.done());
    ASTIA_CHECK(!read.failed());

    left->parent()->pending().service();

    ASTIA_CHECK(blocked.done());
    ASTIA_CHECK(!blocked.failed());
    ASTIA_CHECK(*blocked.value() == 1);
}

ASTIA_TEST(unix_stream_poll_tracks_readiness) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    ASTIA_CHECK(left->poll(POLLIN) == 0);
    ASTIA_CHECK(left->poll(POLLOUT) == POLLOUT);

    const u8 payload = 0x11;

    auto sent = right->write(span<const u8>(&payload, 1));

    ASTIA_CHECK(sent.resume());
    ASTIA_CHECK(sent.done());
    ASTIA_CHECK(!sent.failed());

    ASTIA_CHECK(left->poll(POLLIN) == POLLIN);

    ASTIA_CHECK(fill_stream(*left) == stream_capacity_bytes);
    ASTIA_CHECK(left->poll(POLLOUT) == 0);

    u8 drained = 0;

    auto read = right->read(span<u8>(&drained, 1));

    ASTIA_CHECK(read.resume());
    ASTIA_CHECK(read.done());
    ASTIA_CHECK(!read.failed());

    ASTIA_CHECK(left->poll(POLLOUT) == POLLOUT);
}

ASTIA_TEST(unix_stream_poll_wakes_after_empty_registration) {
    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    ASTIA_CHECK(left->poll(POLLIN) == 0);

    const u8 payload = 0x22;

    auto sent = right->write(span<const u8>(&payload, 1));

    ASTIA_CHECK(sent.resume());
    ASTIA_CHECK(sent.done());
    ASTIA_CHECK(!sent.failed());
    ASTIA_CHECK(left->poll(POLLIN) == POLLIN);
}

ASTIA_TEST(unix_stream_poll_is_ready_when_registered_after_write) {
    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    if (!make_stream_pair(left, right))
        return;

    const u8 payload = 0x33;

    auto sent = right->write(span<const u8>(&payload, 1));

    ASTIA_CHECK(sent.resume());
    ASTIA_CHECK(sent.done());
    ASTIA_CHECK(!sent.failed());
    ASTIA_CHECK(left->poll(POLLIN) == POLLIN);
}

ASTIA_TEST(unix_stream_poll_reports_the_second_ready_descriptor) {
    mm::shptr<fs::open_file> first_left;
    mm::shptr<fs::open_file> first_right;
    mm::shptr<fs::open_file> second_left;
    mm::shptr<fs::open_file> second_right;

    if (!make_stream_pair(first_left, first_right) ||
        !make_stream_pair(second_left, second_right))
        return;

    const u8 payload = 0x44;

    auto sent = second_right->write(span<const u8>(&payload, 1));

    ASTIA_CHECK(sent.resume());
    ASTIA_CHECK(sent.done());
    ASTIA_CHECK(!sent.failed());
    ASTIA_CHECK(first_left->poll(POLLIN) == 0);
    ASTIA_CHECK(second_left->poll(POLLIN) == POLLIN);
}

ASTIA_TEST(aio_accept_cancel_completes_e_canceled_and_listener_survives) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    accept_pair pair;

    ASTIA_CHECK(prepare_accept(pair, nullptr));

    if (pair.listener_fd < 0)
        return;

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    astia_sockaddr peer{};

    const i32 first = dispatch_accept(pair, &peer, capture, slot, 0);

    ASTIA_CHECK(first >= 4);
    ASTIA_CHECK(descriptor_present(first));

    capture.consume(capture.count());
    clear_descriptor(first);

    astia_sqe accept_sqe =
        socket_sqe(OP_ACCEPT, pair.listener_fd, reinterpret_cast<u64>(&peer));

    accept_sqe.user_data = 0x987;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, accept_sqe));
    ASTIA_CHECK(capture.count() == 0);
    ASTIA_CHECK(slot.detached_ops.load() == 1);

    astia_sqe cancel_sqe = socket_sqe(OP_CANCEL, -1);

    cancel_sqe.offset    = 0x987;
    cancel_sqe.user_data = 0x988;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel_sqe));
    ASTIA_CHECK(capture.count() == 2);
    ASTIA_CHECK(capture_result_for(capture, 0x987) == -ECANCELED);
    ASTIA_CHECK(capture_result_for(capture, 0x988) == 0);
    ASTIA_CHECK(slot.detached_ops.load() == 0);

    mm::shptr<fs::open_file> extra;

    ASTIA_CHECK(connect_client(extra));
    ASTIA_CHECK(pair.listener->poll(POLLIN) == POLLIN);

    const i32 accepted = dispatch_accept(pair, &peer, capture, slot, capture.count());

    ASTIA_CHECK(accepted >= 4);
    ASTIA_CHECK(descriptor_present(accepted));
}

ASTIA_TEST(aio_accept_cancel_race_keeps_queued_connection) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    accept_pair pair;

    ASTIA_CHECK(prepare_accept(pair, nullptr));

    if (pair.listener_fd < 0)
        return;

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    astia_sockaddr peer{};

    const i32 first = dispatch_accept(pair, &peer, capture, slot, 0);

    ASTIA_CHECK(first >= 4);

    capture.consume(capture.count());
    clear_descriptor(first);

    set_defer_resumes(true);

    astia_sqe accept_sqe =
        socket_sqe(OP_ACCEPT, pair.listener_fd, reinterpret_cast<u64>(&peer));

    accept_sqe.user_data = 0xa1;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, accept_sqe));
    ASTIA_CHECK(slot.detached_ops.load() == 1);

    mm::shptr<fs::open_file> extra;

    ASTIA_CHECK(connect_client(extra));
    ASTIA_CHECK(capture.count() == 0);

    astia_sqe cancel_sqe = socket_sqe(OP_CANCEL, -1);

    cancel_sqe.offset    = 0xa1;
    cancel_sqe.user_data = 0xa2;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel_sqe));
    ASTIA_CHECK(capture_result_for(capture, 0xa2) == 0);

    ASTIA_CHECK(drain_deferred_resumes() >= 1);

    set_defer_resumes(false);

    ASTIA_CHECK(capture_result_for(capture, 0xa1) == -ECANCELED);
    ASTIA_CHECK(slot.detached_ops.load() == 0);
    ASTIA_CHECK(pair.listener->poll(POLLIN) == POLLIN);

    const i32 accepted = dispatch_accept(pair, &peer, capture, slot, capture.count());

    ASTIA_CHECK(accepted >= 4);
    ASTIA_CHECK(descriptor_present(accepted));
}

ASTIA_TEST(aio_accept_with_queued_connection_survives_late_cancel) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();
    fs::reset_unix_registrations();

    accept_pair pair;

    ASTIA_CHECK(prepare_accept(pair, nullptr));

    if (pair.listener_fd < 0)
        return;

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    // The fixture's stack slot stands in for a real ring slot, which always
    // names the submitting process; the accept path reads that owner.
    if (proc::current_process() != nullptr)
        slot.owner = mm::shptr<proc::process>::borrowed(proc::current_process());

    astia_sockaddr peer{};
    astia_sqe      accept_sqe =
        socket_sqe(OP_ACCEPT, pair.listener_fd, reinterpret_cast<u64>(&peer));

    accept_sqe.user_data = 0xb1;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, accept_sqe));

    const i32 accepted = capture_result_for(capture, 0xb1);

    ASTIA_CHECK(accepted >= 4);
    ASTIA_CHECK(descriptor_present(accepted));
    ASTIA_CHECK(slot.detached_ops.load() == 0);

    astia_sqe cancel_sqe = socket_sqe(OP_CANCEL, -1);

    cancel_sqe.offset    = 0xb1;
    cancel_sqe.user_data = 0xb2;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, cancel_sqe));
    ASTIA_CHECK(capture_result_for(capture, 0xb2) == -ENOENT);
    ASTIA_CHECK(capture_result_for(capture, 0xb1) == accepted);
}

ASTIA_TEST(unix_socket_refuses_unenforced_timeouts) {
    mm::shptr<fs::open_file> first;
    mm::shptr<fs::open_file> second;

    ASTIA_CHECK(fs::unix_socketpair(first, second, SOCK_DGRAM) == 0);
    ASTIA_CHECK(first && second);

    auto ops = first->parent()->as_dgram_sock();

    ASTIA_CHECK(ops);

    if (!ops)
        return;

    const i64 timeout[2] = {1, 0};

    ASTIA_CHECK(ops->setsockopt(SOL_SOCKET, SO_RCVTIMEO,
                                span<const u8>(reinterpret_cast<const u8*>(timeout),
                                               sizeof timeout)) == -ENOPROTOOPT);
    ASTIA_CHECK(ops->setsockopt(SOL_SOCKET, SO_SNDTIMEO,
                                span<const u8>(reinterpret_cast<const u8*>(timeout),
                                               sizeof timeout)) == -ENOPROTOOPT);

    i64 value  = 0;
    u32 length = sizeof value;

    ASTIA_CHECK(ops->getsockopt(SOL_SOCKET, SO_RCVTIMEO,
                                span<u8>(reinterpret_cast<u8*>(&value), sizeof value),
                                length) == -ENOPROTOOPT);
}

ASTIA_TEST(unix_socketpair_reports_peer_credentials) {
    using namespace astia::io::aio::test_support;

    reset_environment();
    install_current_process();

    mm::shptr<fs::open_file> left;
    mm::shptr<fs::open_file> right;

    ASTIA_CHECK(fs::unix_socketpair(left, right, SOCK_STREAM) == 0);

    if (!left || !right)
        return;

    auto socket = left->parent()->as_stream_sock();

    ASTIA_CHECK(socket.has_value);

    if (!socket)
        return;

    astia_ucred cred{};

    u32 length = sizeof cred;

    ASTIA_CHECK(socket->getsockopt(SOL_SOCKET, SO_PEERCRED,
                                   span<u8>(reinterpret_cast<u8*>(&cred), sizeof cred),
                                   length) == 0);
    ASTIA_CHECK(length == sizeof cred);
    ASTIA_CHECK(cred.pid == static_cast<i32>(raw_id(proc::current_process()->pid())));
    ASTIA_CHECK(cred.uid == proc::current_process()->euid());
    ASTIA_CHECK(cred.gid == proc::current_process()->egid());
}
