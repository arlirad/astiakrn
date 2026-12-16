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
#include <astia/fs/socketer.hpp>
#include <astia/mm/share.hpp>

#include <io/aio/registry.hpp>
#include <io/aio/ring.hpp>

#include <atomic>
#include <cstdio>
#include <thread>

using namespace astia;

namespace {
    namespace aio = astia::io::aio;

    astia_sqe sqe_for(u32 op, i32 fd = -1) {
        astia_sqe sqe{};

        sqe.op = op;
        sqe.fd = fd;

        return sqe;
    }
} // namespace

ASTIA_TEST(aio_socket_pipe_installs_production_endpoints) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_pipe_files(aio_test::make_open_file(new aio_test::fake_file),
                   aio_test::make_open_file(new aio_test::fake_file));

    i32 fds[2] = {-1, -1};

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_PIPE);

    sqe.address = reinterpret_cast<u64>(fds);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(fds[0] >= 3 && fds[1] >= 3);
    ASTIA_CHECK(descriptor_present(fds[0]));
    ASTIA_CHECK(descriptor_present(fds[1]));
}

ASTIA_TEST(aio_socket_creates_production_socket_descriptor) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_socket_file(aio_test::make_open_file(new aio_test::fake_file));

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SOCKET, AF_UNIX);

    sqe.op_flags = SOCK_STREAM;
    sqe.aux      = 0;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) >= 3);
    ASTIA_CHECK(descriptor_present(capture.result(0)));
}

ASTIA_TEST(aio_socket_honours_type_flags) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_socket_file(aio_test::make_open_file(new aio_test::fake_file));

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SOCKET, AF_UNIX);

    // libc advertises SOCK_CLOEXEC/SOCK_NONBLOCK and callers such as libcurl
    // pack them into the type word.
    constexpr astia::u32 sock_cloexec = 0x80000;

    sqe.op_flags = SOCK_STREAM | sock_cloexec;
    sqe.aux      = 0;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));

    const i32 fd = capture.result(0);

    ASTIA_CHECK(fd >= 3);
    ASTIA_CHECK((descriptor_flags(fd) & ASTIA_FD_CLOEXEC) != 0);
}

ASTIA_TEST(aio_socket_reuses_lowest_free_descriptor) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    clear_descriptor(0);
    set_socket_file(aio_test::make_open_file(new aio_test::fake_file));

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SOCKET, AF_UNIX);

    sqe.op_flags = SOCK_STREAM;
    sqe.aux      = 0;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(descriptor_present(0));
}

ASTIA_TEST(aio_socket_rejects_unsupported_domain_and_protocol) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SOCKET, AF_UNIX);

    sqe.op_flags = SOCK_STREAM;
    sqe.aux      = 1;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == -EPROTONOSUPPORT);

    astia_sqe pair = sqe_for(OP_SOCKETPAIR, AF_UNIX);

    pair.op_flags = SOCK_STREAM;
    pair.length   = 2 * sizeof(i32);

    i32 fds[2] = {-1, -1};

    pair.address = reinterpret_cast<u64>(fds);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, pair));
    ASTIA_CHECK(capture.result(1) == -EMFILE);
}

ASTIA_TEST(aio_socketpair_installs_production_descriptor_pair) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_socketpair_files(aio_test::make_open_file(new aio_test::fake_file),
                         aio_test::make_open_file(new aio_test::fake_file));

    i32 fds[2] = {-1, -1};

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SOCKETPAIR, AF_UNIX);

    sqe.op_flags = SOCK_STREAM;
    sqe.aux      = 0;
    sqe.length   = 2 * sizeof(i32);
    sqe.address  = reinterpret_cast<u64>(fds);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(fds[0] >= 3 && fds[1] >= 3);
    ASTIA_CHECK(descriptor_present(fds[0]));
    ASTIA_CHECK(descriptor_present(fds[1]));
}

ASTIA_TEST(aio_socketpair_reuses_lowest_free_descriptors) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    clear_descriptor(0);
    clear_descriptor(1);
    set_socketpair_files(aio_test::make_open_file(new aio_test::fake_file),
                         aio_test::make_open_file(new aio_test::fake_file));

    i32 fds[2] = {-1, -1};

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SOCKETPAIR, AF_UNIX);

    sqe.op_flags = SOCK_STREAM;
    sqe.aux      = 0;
    sqe.length   = 2 * sizeof(i32);
    sqe.address  = reinterpret_cast<u64>(fds);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(fds[0] == 0 && fds[1] == 1);
    ASTIA_CHECK(descriptor_present(0));
    ASTIA_CHECK(descriptor_present(1));
}

ASTIA_TEST(aio_socket_bind_listen_shutdown_use_production_file) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();
    set_node_mode(astia::fs::file_mode(astia::fs::file_type::directory,
                                       astia::fs::default_directory_permissions));

    const i32 fd = install_descriptor(aio_test::make_open_file(new aio_test::fake_file));

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    astia_sockaddr address{};

    address.family  = AF_UNIX;
    address.len     = 3;
    address.data[0] = '/';

    astia_sqe bind = sqe_for(OP_BIND, fd);

    bind.address = reinterpret_cast<u64>(&address);

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, bind));
    ASTIA_CHECK(capture.result(0) == -EOPNOTSUPP);

    astia_sqe listen = sqe_for(OP_LISTEN, fd);

    listen.aux = 1;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, listen));
    ASTIA_CHECK(capture.result(1) == -EOPNOTSUPP);

    astia_sqe shutdown = sqe_for(OP_SHUTDOWN, fd);

    shutdown.op_flags = 1;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, shutdown));
    ASTIA_CHECK(capture.result(2) == -EOPNOTSUPP);
}

ASTIA_TEST(aio_socket_recvfrom_zero_length_completes_zero) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    const i32 fd = install_descriptor(aio_test::make_open_file(new aio_test::fake_file));

    char byte = 0;

    astia_sockaddr       address{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_RECVFROM, fd);

    sqe.address = reinterpret_cast<u64>(&byte);
    sqe.offset  = reinterpret_cast<u64>(&address);
    sqe.length  = 0;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
}

namespace {
    struct registered_socketer final : astia::fs::socketer {
        u16 family() const override {
            return AF_INET;
        }

        u32 type() const override {
            return SOCK_STREAM;
        }

        astia::core::task<astia::mm::shptr<astia::fs::file>>
        create(astia::u32, astia::core::cltoken) override {
            auto handle = aio_test::make_open_file(new aio_test::fake_file);

            co_return handle->parent();
        }
    };

    /// Datagram socket double that mirrors the UDP view contract: it copies at
    /// most the caller's buffer and always reports the real datagram size.
    struct fake_dgram_sock final : astia::fs::dgram_sock {
        astia_sockaddr source{};
        u8             payload[256]{};
        u32            payload_length   = 0;
        u32            received         = 0;
        u32            last_level       = 0;
        u32            last_name        = 0;
        u32            last_value       = 0;
        u32            last_length      = 0;
        u32            option_count     = 0;
        bool           delegate_options = false;

        u16 family() const override {
            return AF_INET;
        }

        u32 socket_type() const override {
            return SOCK_DGRAM;
        }

        long getsockopt(u32 level, u32 name, astia::span<u8> value,
                        u32& length) override {
            if (delegate_options)
                return astia::fs::socket::getsockopt(level, name, value, length);

            return -ENOPROTOOPT;
        }

        long setsockopt(u32 level, u32 name, astia::span<const u8> value) override {
            if (delegate_options)
                return astia::fs::socket::setsockopt(level, name, value);

            last_level  = level;
            last_name   = name;
            last_length = static_cast<u32>(value.size());
            last_value  = 0;

            const usz copied = value.size() < sizeof(u32) ? value.size() : sizeof(u32);

            for (usz index = 0; index < copied; ++index) {
                last_value |= static_cast<u32>(value.data()[index]) << (index * 8);
            }

            ++option_count;

            return 0;
        }

        long bind(const astia_sockaddr&, const char*) override {
            return 0;
        }

        long connect(const astia_sockaddr&, const char*) override {
            return 0;
        }

        astia::core::task<i64> sendto(astia::span<const u8>, const astia_sockaddr&,
                                      astia::core::cltoken, bool) override {
            co_return -EOPNOTSUPP;
        }

        astia::core::task<astia::fs::message> recvfrom(astia::span<u8> data,
                                                       astia::core::cltoken) override {
            co_return copy_out(data);
        }

        astia::core::task<i64> sendmsg(astia::span<const u8>, const astia_sockaddr*,
                                       const astia::mm::shptr<astia::fs::unix_control>&,
                                       const astia::fs::ip_pktinfo&, astia::core::cltoken,
                                       bool) override {
            co_return -EOPNOTSUPP;
        }

        astia::core::task<astia::fs::message> recvmsg(astia::span<u8> data,
                                                      astia::core::cltoken) override {
            co_return copy_out(data);
        }

        private:
        astia::fs::message copy_out(astia::span<u8> data) {
            astia::fs::message result{};

            const usz copied =
                data.size() < payload_length ? data.size() : payload_length;

            for (usz index = 0; index < copied; ++index) {
                data.data()[index] = payload[index];
            }

            result.length          = static_cast<i64>(copied);
            result.datagram_length = payload_length;
            result.source          = source;

            ++received;

            return result;
        }
    };

    i32 install_dgram(fake_dgram_sock* socket, u32 payload_length) {
        for (u32 index = 0; index < payload_length; ++index) {
            socket->payload[index] = static_cast<u8>(index);
        }

        socket->payload_length = payload_length;

        return aio::test_support::install_descriptor(
            astia::mm::share<astia::fs::open_file>(
                astia::mm::shptr<astia::fs::file>(socket), 0));
    }

    struct fake_stream_sock final : astia::fs::stream_sock {
        astia_sockaddr source{};
        u8             payload[256]{};
        u32            payload_length = 0;
        u32            received       = 0;
        u32            last_level     = 0;
        u32            last_name      = 0;
        u32            last_value     = 0;
        u32            last_length    = 0;
        u32            option_count   = 0;

        u16 family() const override {
            return AF_INET;
        }

        u32 socket_type() const override {
            return SOCK_STREAM;
        }

        long getsockopt(u32, u32, astia::span<u8>, u32&) override {
            return -ENOPROTOOPT;
        }

        long setsockopt(u32 level, u32 name, astia::span<const u8> value) override {
            last_level  = level;
            last_name   = name;
            last_length = static_cast<u32>(value.size());
            last_value  = 0;

            const usz copied = value.size() < sizeof(u32) ? value.size() : sizeof(u32);

            for (usz index = 0; index < copied; ++index) {
                last_value |= static_cast<u32>(value.data()[index]) << (index * 8);
            }

            ++option_count;

            return 0;
        }

        long bind(const astia_sockaddr&, const char*) override {
            return 0;
        }

        long listen(u32) override {
            return 0;
        }

        astia::core::task<astia::fs::accepted> accept(astia::core::cltoken) override {
            co_return astia::fs::accepted{};
        }

        long connect(const astia_sockaddr&, const char*) override {
            return 0;
        }

        long shutdown(u32) override {
            return 0;
        }

        astia::core::task<i64> sendmsg(astia::span<const u8>,
                                       const astia::mm::shptr<astia::fs::unix_control>&,
                                       astia::core::cltoken) override {
            co_return -EOPNOTSUPP;
        }

        astia::core::task<astia::fs::message> recvmsg(astia::span<u8> data,
                                                      astia::core::cltoken) override {
            astia::fs::message result{};

            const usz copied =
                data.size() < payload_length ? data.size() : payload_length;

            for (usz index = 0; index < copied; ++index) {
                data.data()[index] = payload[index];
            }

            result.length = static_cast<i64>(copied);
            result.source = source;

            ++received;

            co_return result;
        }
    };

    i32 install_stream(fake_stream_sock* socket, u32 payload_length) {
        for (u32 index = 0; index < payload_length; ++index) {
            socket->payload[index] = static_cast<u8>(index);
        }

        socket->payload_length = payload_length;

        return aio::test_support::install_descriptor(
            astia::mm::share<astia::fs::open_file>(
                astia::mm::shptr<astia::fs::file>(socket), 0));
    }

    astia_sockaddr dgram_address() {
        astia_sockaddr address{};

        address.family  = AF_INET;
        address.len     = 8;
        address.data[0] = 0x12;
        address.data[1] = 0x34;

        return address;
    }

    astia_sockaddr dgram_source() {
        astia_sockaddr source{};

        source.family  = AF_INET;
        source.len     = 8;
        source.data[0] = 0x12;
        source.data[1] = 0x34;
        source.data[2] = 127;
        source.data[3] = 0;
        source.data[4] = 0;
        source.data[5] = 1;

        return source;
    }

    void set_header_name(astia_msghdr& header, const void* name) {
        header.name = const_cast<void*>(name);
    }
} // namespace

ASTIA_TEST(aio_socket_uses_registered_socketer) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    registered_socketer factory;

    ASTIA_CHECK(astia::fs::register_socketer(factory));

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SOCKET, AF_INET);

    sqe.op_flags = SOCK_STREAM;
    sqe.aux      = 0;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) >= 0);
    ASTIA_CHECK(descriptor_present(capture.result(0)));

    astia::fs::unregister_socketer(factory);
}

ASTIA_TEST(aio_socket_create_after_unregister_returns_eafnosupport) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    registered_socketer factory;

    ASTIA_CHECK(astia::fs::register_socketer(factory));
    astia::fs::unregister_socketer(factory);

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SOCKET, AF_INET);

    sqe.op_flags = SOCK_STREAM;
    sqe.aux      = 0;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == -EAFNOSUPPORT);
}

ASTIA_TEST(socketer_registry_rejects_duplicate_family_and_type) {
    registered_socketer first;
    registered_socketer second;

    ASTIA_CHECK(astia::fs::register_socketer(first));
    ASTIA_CHECK(astia::fs::register_socketer(first));
    ASTIA_CHECK(!astia::fs::register_socketer(second));
    ASTIA_CHECK(astia::fs::find_socketer(AF_INET, SOCK_STREAM).get() == &first);

    astia::fs::unregister_socketer(second);
    ASTIA_CHECK(astia::fs::find_socketer(AF_INET, SOCK_STREAM).get() == &first);

    astia::fs::unregister_socketer(first);
    ASTIA_CHECK(!astia::fs::find_socketer(AF_INET, SOCK_STREAM));
}

ASTIA_TEST(socketer_registry_unregister_waits_for_retained_handle) {
    registered_socketer factory;

    ASTIA_CHECK(astia::fs::register_socketer(factory));

    auto held = astia::fs::find_socketer(AF_INET, SOCK_STREAM);

    ASTIA_CHECK(held);

    std::atomic<bool> entered{false};
    std::atomic<bool> finished{false};

    std::thread unloader([&] {
        entered.store(true, std::memory_order_release);
        astia::fs::unregister_socketer(factory);
        finished.store(true, std::memory_order_release);
    });

    while (!entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    while (astia::fs::find_socketer(AF_INET, SOCK_STREAM)) {
        std::this_thread::yield();
    }

    // The registry entry is gone, but the retained handle still pins the
    // factory and its module image.
    ASTIA_CHECK(!finished.load(std::memory_order_acquire));

    auto created = held->create(0);

    created.resume();
    ASTIA_CHECK(created.done());
    ASTIA_CHECK(created.error() == astia::error_t::enone);

    held = {};

    unloader.join();

    ASTIA_CHECK(finished.load(std::memory_order_acquire));
    ASTIA_CHECK(!astia::fs::find_socketer(AF_INET, SOCK_STREAM));
}

ASTIA_TEST(aio_socket_recvfrom_short_buffer_returns_copied_length) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    const i32 fd = install_dgram(dgram, 100);

    char buffer[8]{};

    astia_sockaddr       address = dgram_address();
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_RECVFROM, fd);

    sqe.address = reinterpret_cast<u64>(buffer);
    sqe.offset  = reinterpret_cast<u64>(&address);
    sqe.length  = sizeof buffer;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 8);
    ASTIA_CHECK(buffer[0] == 0 && buffer[7] == 7);
    ASTIA_CHECK(dgram->received == 1);
}

ASTIA_TEST(aio_socket_recvfrom_msg_trunc_returns_datagram_length) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    const i32 fd = install_dgram(dgram, 100);

    char buffer[8]{};

    astia_sockaddr       address = dgram_address();
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_RECVFROM, fd);

    sqe.address = reinterpret_cast<u64>(buffer);
    sqe.offset  = reinterpret_cast<u64>(&address);
    sqe.length  = sizeof buffer;
    sqe.aux     = ASTIA_MSG_TRUNC;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 100);
    ASTIA_CHECK(buffer[0] == 0 && buffer[7] == 7);
    ASTIA_CHECK(dgram->received == 1);
}

ASTIA_TEST(aio_socket_recvfrom_reads_stream_without_source) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* stream = new fake_stream_sock;

    stream->source = dgram_source();

    const i32 fd = install_stream(stream, 6);

    char buffer[8]{};

    astia_sockaddr       address = dgram_address();
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_RECVFROM, fd);

    sqe.address = reinterpret_cast<u64>(buffer);
    sqe.offset  = reinterpret_cast<u64>(&address);
    sqe.length  = sizeof buffer;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 6);
    ASTIA_CHECK(buffer[0] == 0 && buffer[5] == 5);
    ASTIA_CHECK(stream->received == 1);
    ASTIA_CHECK(address.family == 0);
    ASTIA_CHECK(address.len == 0);
}

ASTIA_TEST(aio_socket_recvfrom_reports_datagram_source) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    dgram->source = dgram_source();

    const i32 fd = install_dgram(dgram, 6);

    char buffer[8]{};

    astia_sockaddr       address{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_RECVFROM, fd);

    sqe.address = reinterpret_cast<u64>(buffer);
    sqe.offset  = reinterpret_cast<u64>(&address);
    sqe.length  = sizeof buffer;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 6);
    ASTIA_CHECK(buffer[0] == 0 && buffer[5] == 5);
    ASTIA_CHECK(address.family == AF_INET);
    ASTIA_CHECK(address.len == 8);
    ASTIA_CHECK(address.data[0] == 0x12 && address.data[1] == 0x34);
    ASTIA_CHECK(address.data[2] == 127 && address.data[5] == 1);
    ASTIA_CHECK(dgram->received == 1);
}

ASTIA_TEST(aio_socket_recvmsg_reports_truncation) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    const i32 fd = install_dgram(dgram, 100);

    char buffer[8]{};

    astia_msghdr         header{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_RECVMSG, fd);

    sqe.address = reinterpret_cast<u64>(buffer);
    sqe.offset  = reinterpret_cast<u64>(&header);
    sqe.length  = sizeof buffer;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 8);
    ASTIA_CHECK(header.msg_flags == ASTIA_MSG_TRUNC);
    ASTIA_CHECK(buffer[0] == 0 && buffer[7] == 7);

    header.flags = ASTIA_MSG_TRUNC;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(1) == 100);
    ASTIA_CHECK(header.msg_flags == ASTIA_MSG_TRUNC);
    ASTIA_CHECK(dgram->received == 2);
}

ASTIA_TEST(aio_socket_recvmsg_exact_fit_is_not_truncated) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    const i32 fd = install_dgram(dgram, 8);

    char buffer[8]{};

    astia_msghdr         header{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_RECVMSG, fd);

    sqe.address = reinterpret_cast<u64>(buffer);
    sqe.offset  = reinterpret_cast<u64>(&header);
    sqe.length  = sizeof buffer;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 8);
    ASTIA_CHECK(header.msg_flags == 0);
    ASTIA_CHECK(buffer[0] == 0 && buffer[7] == 7);
}

ASTIA_TEST(aio_socket_recvmsg_reports_source_address) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    dgram->source = dgram_source();

    const i32 fd = install_dgram(dgram, 6);

    char buffer[8]{};

    astia_sockaddr       name{};
    astia_msghdr         header{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_RECVMSG, fd);

    set_header_name(header, &name);

    sqe.address = reinterpret_cast<u64>(buffer);
    sqe.offset  = reinterpret_cast<u64>(&header);
    sqe.length  = sizeof buffer;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 6);
    ASTIA_CHECK(buffer[0] == 0 && buffer[5] == 5);
    ASTIA_CHECK(name.family == AF_INET);
    ASTIA_CHECK(name.len == 8);
    ASTIA_CHECK(name.data[0] == 0x12 && name.data[1] == 0x34);
    ASTIA_CHECK(name.data[2] == 127 && name.data[5] == 1);
    ASTIA_CHECK(dgram->received == 1);
}

ASTIA_TEST(aio_socket_recvmsg_without_name_still_receives) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    dgram->source = dgram_source();

    const i32 fd = install_dgram(dgram, 4);

    char buffer[8]{};

    astia_msghdr         header{};
    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_RECVMSG, fd);

    sqe.address = reinterpret_cast<u64>(buffer);
    sqe.offset  = reinterpret_cast<u64>(&header);
    sqe.length  = sizeof buffer;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 4);
    ASTIA_CHECK(buffer[0] == 0 && buffer[3] == 3);
    ASTIA_CHECK(dgram->received == 1);
}

ASTIA_TEST(aio_socket_setsockopt_forwards_word_option) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    const i32 fd = install_dgram(dgram, 0);

    u32 value = 7;

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SETSOCKOPT, fd);

    sqe.address  = reinterpret_cast<u64>(&value);
    sqe.length   = sizeof value;
    sqe.op_flags = SOL_SOCKET;
    sqe.aux      = SO_KEEPALIVE;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(dgram->option_count == 1);
    ASTIA_CHECK(dgram->last_level == SOL_SOCKET);
    ASTIA_CHECK(dgram->last_name == SO_KEEPALIVE);
    ASTIA_CHECK(dgram->last_value == 7);
}

ASTIA_TEST(aio_socket_setsockopt_forwards_wide_option) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* stream = new fake_stream_sock;

    const i32 fd = install_stream(stream, 0);

    struct {
        u32 on_off;
        u32 linger;
    } value{1, 0};

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SETSOCKOPT, fd);

    sqe.address  = reinterpret_cast<u64>(&value);
    sqe.length   = sizeof value;
    sqe.op_flags = SOL_SOCKET;
    sqe.aux      = SO_LINGER;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == 0);
    ASTIA_CHECK(stream->option_count == 1);
    ASTIA_CHECK(stream->last_level == SOL_SOCKET);
    ASTIA_CHECK(stream->last_name == SO_LINGER);
    ASTIA_CHECK(stream->last_length == sizeof value);
}

namespace {
    i32 option_set(aio::ring::ring_slot& slot, aio::test_support::cq_capture& capture,
                   i32 fd, u32 name, const void* value, u32 length) {
        astia_sqe sqe = sqe_for(OP_SETSOCKOPT, fd);

        sqe.address  = reinterpret_cast<u64>(value);
        sqe.length   = length;
        sqe.op_flags = SOL_SOCKET;
        sqe.aux      = name;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(capture.count() - 1);
    }

    i32 option_get(aio::ring::ring_slot& slot, aio::test_support::cq_capture& capture,
                   i32 fd, u32 name, void* value, u32& length) {
        astia_sqe sqe = sqe_for(OP_GETSOCKOPT, fd);

        sqe.address  = reinterpret_cast<u64>(value);
        sqe.offset   = reinterpret_cast<u64>(&length);
        sqe.op_flags = SOL_SOCKET;
        sqe.aux      = name;

        if (!aio::registry::dispatch(slot, &capture.ring, sqe))
            return -EIO;

        return capture.result(capture.count() - 1);
    }

    i32 install_option_dgram(fake_dgram_sock* socket) {
        socket->delegate_options = true;

        return install_dgram(socket, 0);
    }
} // namespace

ASTIA_TEST(aio_socket_socket_options_round_trip) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    const i32 fd = install_option_dgram(dgram);

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    const i32 set_linger[2] = {1, 4};

    ASTIA_CHECK(option_set(slot, capture, fd, SO_LINGER, set_linger, sizeof set_linger) ==
                0);

    i32 linger[2] = {};

    u32 length = sizeof linger;

    ASTIA_CHECK(option_get(slot, capture, fd, SO_LINGER, linger, length) == 0);
    ASTIA_CHECK(length == sizeof linger);
    ASTIA_CHECK(linger[0] == 1 && linger[1] == 4);

    const i64 set_timeout[2] = {2, 250000};

    ASTIA_CHECK(
        option_set(slot, capture, fd, SO_RCVTIMEO, set_timeout, sizeof set_timeout) == 0);

    i64 timeout[2] = {};

    length = sizeof timeout;

    ASTIA_CHECK(option_get(slot, capture, fd, SO_RCVTIMEO, timeout, length) == 0);
    ASTIA_CHECK(length == sizeof timeout);
    ASTIA_CHECK(timeout[0] == 2 && timeout[1] == 250000);

    ASTIA_CHECK(
        option_set(slot, capture, fd, SO_SNDTIMEO, set_timeout, sizeof set_timeout) == 0);

    length = sizeof timeout;

    ASTIA_CHECK(option_get(slot, capture, fd, SO_SNDTIMEO, timeout, length) == 0);
    ASTIA_CHECK(timeout[0] == 2 && timeout[1] == 250000);

    const i32 buffer = 65536;

    ASTIA_CHECK(option_set(slot, capture, fd, SO_RCVBUF, &buffer, sizeof buffer) == 0);
    ASTIA_CHECK(option_set(slot, capture, fd, SO_SNDBUF, &buffer, sizeof buffer) == 0);

    i32 value = 0;

    length = sizeof value;

    ASTIA_CHECK(option_get(slot, capture, fd, SO_RCVBUF, &value, length) == 0);
    ASTIA_CHECK(length == sizeof value && value == buffer);

    length = sizeof value;

    ASTIA_CHECK(option_get(slot, capture, fd, SO_SNDBUF, &value, length) == 0);
    ASTIA_CHECK(length == sizeof value && value == buffer);
}

ASTIA_TEST(aio_socket_socket_options_reject_wrong_length) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    const i32 fd = install_option_dgram(dgram);

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    i32 value[4] = {1, 2, 3, 4};

    ASTIA_CHECK(option_set(slot, capture, fd, SO_LINGER, value, sizeof(i32)) == -EINVAL);
    ASTIA_CHECK(option_set(slot, capture, fd, SO_RCVTIMEO, value, 2 * sizeof(i32)) ==
                -EINVAL);
    ASTIA_CHECK(option_set(slot, capture, fd, SO_SNDTIMEO, value, 2 * sizeof(i32)) ==
                -EINVAL);
    ASTIA_CHECK(option_set(slot, capture, fd, SO_RCVBUF, value, 2 * sizeof(i32)) ==
                -EINVAL);
    ASTIA_CHECK(option_set(slot, capture, fd, SO_SNDBUF, value, 2 * sizeof(i32)) ==
                -EINVAL);
    ASTIA_CHECK(option_set(slot, capture, fd, SO_RCVTIMEO, value, sizeof(value)) ==
                -EINVAL);
}

ASTIA_TEST(aio_socket_socket_options_truncate_short_get_buffer) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    const i32 fd = install_option_dgram(dgram);

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    const i32 set_linger[2] = {1, 7};

    ASTIA_CHECK(option_set(slot, capture, fd, SO_LINGER, set_linger, sizeof set_linger) ==
                0);

    i32 value  = 0;
    u32 length = sizeof value;

    ASTIA_CHECK(option_get(slot, capture, fd, SO_LINGER, &value, length) == 0);
    ASTIA_CHECK(length == sizeof set_linger);
    ASTIA_CHECK(value == 1);
}

ASTIA_TEST(aio_socket_unsupported_options_stay_enoprotoopt) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    const i32 fd = install_option_dgram(dgram);

    cq_capture           capture;
    aio::ring::ring_slot slot{};

    i32 value  = 1;
    u32 length = sizeof value;

    ASTIA_CHECK(option_set(slot, capture, fd, SO_REUSEADDR, &value, sizeof value) ==
                -ENOPROTOOPT);
    ASTIA_CHECK(option_set(slot, capture, fd, SO_REUSEPORT, &value, sizeof value) ==
                -ENOPROTOOPT);
    ASTIA_CHECK(option_set(slot, capture, fd, SO_BROADCAST, &value, sizeof value) ==
                -ENOPROTOOPT);
    ASTIA_CHECK(option_get(slot, capture, fd, SO_REUSEADDR, &value, length) ==
                -ENOPROTOOPT);
}

ASTIA_TEST(aio_socket_setsockopt_rejects_empty_option) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    auto* dgram = new fake_dgram_sock;

    const i32 fd = install_dgram(dgram, 0);

    u32 value = 1;

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SETSOCKOPT, fd);

    sqe.address  = reinterpret_cast<u64>(&value);
    sqe.length   = 0;
    sqe.op_flags = SOL_SOCKET;
    sqe.aux      = SO_KEEPALIVE;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == -EINVAL);
    ASTIA_CHECK(dgram->option_count == 0);
}

ASTIA_TEST(aio_socket_setsockopt_rejects_non_socket) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    const i32 fd = install_descriptor(aio_test::make_open_file(new aio_test::fake_file));

    u32 value = 1;

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SETSOCKOPT, fd);

    sqe.address  = reinterpret_cast<u64>(&value);
    sqe.length   = sizeof value;
    sqe.op_flags = SOL_SOCKET;
    sqe.aux      = SO_SNDBUF;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == -ENOTSOCK);
}

ASTIA_TEST(aio_socket_setsockopt_rejects_closed_descriptor) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    u32 value = 1;

    cq_capture           capture;
    aio::ring::ring_slot slot{};
    astia_sqe            sqe = sqe_for(OP_SETSOCKOPT, 9999);

    sqe.address  = reinterpret_cast<u64>(&value);
    sqe.length   = sizeof value;
    sqe.op_flags = SOL_SOCKET;
    sqe.aux      = SO_SNDBUF;

    ASTIA_CHECK(aio::registry::dispatch(slot, &capture.ring, sqe));
    ASTIA_CHECK(capture.result(0) == -EBADF);
}
