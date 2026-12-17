#include <astia/api/termios.h>

#include "../serial.hpp"
#include "../tty.hpp"

#include <cassert>
#include <coroutine>
#include <cstring>

namespace astia::core {
    bool schedule_resume(std::coroutine_handle<>, astia::u64) {
        return false;
    }

    void cancel_resume(std::coroutine_handle<>, astia::u64) {}
} // namespace astia::core

namespace {
    using astia::i64;
    using astia::span;
    using astia::u16;
    using astia::u32;
    using astia::u64;
    using astia::u8;
    using astia::usz;

    using astia::ppp::serial;
    using astia::ppp::tty_port;

    template <typename T>
    T drive(astia::core::task<T> task) {
        while (!task.done()) {
            task.resume();
        }

        assert(!task.failed());
        assert(task.value() != nullptr);

        return *task.value();
    }

    class fake_tty final : public astia::fs::file,
                           public astia::fs::readable,
                           public astia::fs::writable,
                           public astia::fs::ioctlable {
        public:
        astia::fs::file_mode mode() const override {
            return astia::fs::file_mode(astia::fs::file_type::character,
                                        astia::fs::default_file_permissions);
        }

        u64 inode() const override {
            return 1;
        }

        long size() const override {
            return 0;
        }

        u64 timestamps_dummy = 0;

        astia::fs::file_timestamps timestamps() const override {
            return {};
        }

        astia::uid_t uid() const override {
            return {};
        }

        astia::gid_t gid() const override {
            return {};
        }

        long chmod(astia::fs::file_permissions) override {
            return 0;
        }

        long chown(astia::uid_t, astia::gid_t) override {
            return 0;
        }

        long submit(astia::io::request&) override {
            return -ENOSYS;
        }

        astia::optional<astia::fs::readable&> as_readable() override {
            return *this;
        }

        astia::optional<astia::fs::writable&> as_writable() override {
            return *this;
        }

        astia::optional<astia::fs::ioctlable&> as_ioctlable() override {
            return *this;
        }

        astia::core::task<i64> readv(span<const astia::fs::buffer> buffers, u64,
                                     astia::core::cltoken, bool) override {
            if (read_result < 0)
                co_return read_result;

            u32 moved = 0;

            for (usz b = 0; b < buffers.size(); ++b) {
                const astia::fs::buffer& buffer = buffers.data()[b];

                for (u32 index = 0; index < buffer.length && input_at < input_length;
                     ++index) {
                    static_cast<u8*>(buffer.data)[index] = input[input_at++];

                    ++moved;
                }
            }

            co_return moved;
        }

        astia::core::task<i64> writev(span<const astia::fs::buffer> buffers, u64,
                                      astia::core::cltoken, bool) override {
            if (write_result < 0)
                co_return write_result;

            u32 moved = 0;

            for (usz b = 0; b < buffers.size(); ++b) {
                const astia::fs::buffer& buffer = buffers.data()[b];

                for (u32 index = 0; index < buffer.length; ++index) {
                    if (write_result != 0 && moved >= static_cast<u32>(write_result))
                        co_return moved;

                    output[output_length++] = static_cast<const u8*>(buffer.data)[index];

                    ++moved;
                }
            }

            co_return moved;
        }

        astia::core::task<i64> ioctl(u64 request, void* argp, usz size,
                                     astia::core::cltoken) override {
            ++ioctl_calls;

            if (ioctl_result < 0)
                co_return ioctl_result;

            if (argp == nullptr || size != sizeof(struct termios))
                co_return -EINVAL;

            auto& value = *static_cast<struct termios*>(argp);

            if (request == TCGETS) {
                value.c_iflag = ICRNL | IXON;
                value.c_oflag = OPOST | ONLCR;
                value.c_lflag = ISIG | ICANON | ECHO;
                value.c_cflag = CS7 | PARENB;

                co_return 0;
            }

            if (request == TCSETS) {
                configured = value;

                co_return 0;
            }

            co_return -ENOTTY;
        }

        u8  input[128]{};
        u32 input_length = 0;
        u32 input_at     = 0;
        i64 read_result  = 0;
        u8  output[1024]{};
        u32 output_length = 0;
        i64 write_result  = 0;
        i64 ioctl_result  = 0;
        u32 ioctl_calls   = 0;

        struct termios configured {};
    };

    astia::mm::shptr<astia::fs::file> make_tty(fake_tty* value) {
        return astia::mm::shptr<astia::fs::file>(value);
    }

    void test_attach_sets_raw_mode() {
        auto* tty = new fake_tty;

        tty_port port;

        assert(drive(port.attach(make_tty(tty), {})));
        assert(port.attached());
        assert(tty->ioctl_calls == 2);
        assert(tty->configured.c_iflag == 0);
        assert(tty->configured.c_oflag == 0);
        assert(tty->configured.c_lflag == 0);
        assert((tty->configured.c_cflag & CSIZE) == CS8);
        assert((tty->configured.c_cflag & PARENB) == 0);
        assert((tty->configured.c_cflag & CREAD) != 0);
        assert(tty->configured.c_cc[VMIN] == 1);
        assert(tty->configured.c_cc[VTIME] == 0);
    }

    void test_attach_rejects_non_tty() {
        auto* tty = new fake_tty;

        tty->ioctl_result = -ENOTTY;

        tty_port port;

        assert(!drive(port.attach(make_tty(tty), {})));
        assert(!port.attached());
    }

    void test_read_through_the_port() {
        auto* tty = new fake_tty;

        tty->input[0]     = 0x11;
        tty->input[1]     = 0x22;
        tty->input[2]     = 0x33;
        tty->input_length = 3;

        tty_port port;

        assert(drive(port.attach(make_tty(tty), {})));

        serial stream;

        port.bind(stream);

        u8 buffer[8]{};

        const auto received = drive(stream.read(span<u8>(buffer, sizeof buffer), {}));

        assert(received == 3);
        assert(buffer[0] == 0x11 && buffer[1] == 0x22 && buffer[2] == 0x33);
    }

    void test_write_queues_and_flushes() {
        auto* tty = new fake_tty;

        tty_port port;

        assert(drive(port.attach(make_tty(tty), {})));

        serial stream;

        port.bind(stream);

        const u8 frame[] = {0x7e, 0xff, 0x03, 0x21};

        assert(stream.write(span<const u8>(frame, sizeof frame)) ==
               astia::error_t::enone);

        // A short write keeps the remainder queued.
        tty->write_result = 2;

        const auto first = drive(stream.flush({}));

        assert(first == 2);
        assert(tty->output_length == 2);
        assert(tty->output[0] == 0x7e && tty->output[1] == 0xff);

        tty->write_result = 0;

        const auto second = drive(stream.flush({}));

        assert(second == 2);
        assert(tty->output_length == 4);
        assert(tty->output[2] == 0x03 && tty->output[3] == 0x21);

        // Nothing left to flush.
        assert(drive(stream.flush({})) == 0);
    }

    void test_write_queue_is_bounded() {
        auto* tty = new fake_tty;

        tty_port port;

        assert(drive(port.attach(make_tty(tty), {})));

        serial stream;

        port.bind(stream);

        static u8 bytes[tty_port::tx_capacity]{};

        assert(stream.write(span<const u8>(bytes, sizeof bytes)) ==
               astia::error_t::enone);
        assert(stream.write(span<const u8>(bytes, 1)) == astia::error_t::eagain);
    }
} // namespace

int main() {
    test_attach_sets_raw_mode();
    test_attach_rejects_non_tty();
    test_read_through_the_port();
    test_write_queues_and_flushes();
    test_write_queue_is_bounded();

    return 0;
}
