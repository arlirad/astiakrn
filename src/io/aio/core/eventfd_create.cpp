#include <astia/atomic.hpp>
#include <astia/core/wait_queue.hpp>
#include <astia/mapping.hpp>

#include "common.hpp"

namespace astia::io::aio::operations {
    namespace {
        class eventfd_file final : public fs::file,
                                   public fs::readable,
                                   public fs::writable,
                                   public fs::pollable {
            public:
            eventfd_file(u64 value, bool nonblock) : _value(value), _nonblock(nonblock) {}

            optional<fs::readable&> as_readable() override {
                return *this;
            }

            optional<fs::writable&> as_writable() override {
                return *this;
            }

            optional<fs::pollable&> as_pollable() override {
                return *this;
            }

            fs::file_mode mode() const override {
                return fs::file_mode(fs::file_type::character,
                                     fs::default_character_device_permissions);
            }

            // The counter can block (zero on read, overflow on write), so the
            // vector operations wait on the file's own queue instead of
            // parking io::requests.
            core::task<i64> readv(span<const fs::buffer> buffers, u64,
                                  core::cltoken token, bool nonblock) override {
                i64 total = 0;

                for (usz i = 0; i < buffers.size(); ++i) {
                    const fs::buffer& entry = buffers[i];

                    if (entry.length == 0)
                        continue;

                    while (true) {
                        if (token.canceled()) {
                            if (total != 0)
                                co_return total;

                            co_return error_t::ecanceled;
                        }

                        const u64 generation = _waiters.generation();

                        const long moved =
                            read_ready(entry.data, static_cast<u32>(entry.length), 0);

                        if (moved != 0) {
                            if (moved < 0) {
                                if (total != 0)
                                    co_return total;

                                co_return error_from_errno(static_cast<i32>(-moved));
                            }

                            total += moved;

                            break;
                        }

                        if (nonblock || _nonblock) {
                            if (total != 0)
                                co_return total;

                            co_return error_t::eagain;
                        }

                        const auto woke =
                            co_await _waiters.wait(POLLIN, generation, token);
                        if (!woke) {
                            if (total != 0)
                                co_return total;

                            co_return error_t::ecanceled;
                        }
                    }
                }

                co_return total;
            }

            core::task<i64> writev(span<const fs::buffer> buffers, u64,
                                   core::cltoken token, bool nonblock) override {
                i64 total = 0;

                for (usz i = 0; i < buffers.size(); ++i) {
                    const fs::buffer& entry = buffers[i];

                    if (entry.length == 0)
                        continue;

                    while (true) {
                        if (token.canceled()) {
                            if (total != 0)
                                co_return total;

                            co_return error_t::ecanceled;
                        }

                        const u64 generation = _waiters.generation();

                        const long moved =
                            write_ready(entry.data, static_cast<u32>(entry.length), 0);

                        if (moved != 0) {
                            if (moved < 0) {
                                if (total != 0)
                                    co_return total;

                                co_return error_from_errno(static_cast<i32>(-moved));
                            }

                            total += moved;

                            break;
                        }

                        if (nonblock || _nonblock) {
                            if (total != 0)
                                co_return total;

                            co_return error_t::eagain;
                        }

                        const auto woke =
                            co_await _waiters.wait(POLLOUT, generation, token);
                        if (!woke) {
                            if (total != 0)
                                co_return total;

                            co_return error_t::ecanceled;
                        }
                    }
                }

                co_return total;
            }

            long read_ready(void* buffer, u32 length, u64) override {
                if (buffer == nullptr || length != sizeof(u64))
                    return -EINVAL;
                u64 value = _value.exchange(0, astia::memory_order::acq_rel);
                if (value == 0)
                    return 0;
                *static_cast<u64*>(buffer) = value;
                _waiters.wake(POLLIN | POLLOUT);
                io_device_ready_context(this);
                return sizeof(u64);
            }

            long write_ready(const void* buffer, u32 length, u64) override {
                if (buffer == nullptr || length != sizeof(u64))
                    return -EINVAL;
                u64 add = *static_cast<const u64*>(buffer);
                if (add == UINT64_MAX)
                    return -EINVAL;
                u64 old = _value.load(astia::memory_order::relaxed);
                while (true) {
                    if (UINT64_MAX - old < add)
                        return _nonblock ? -EAGAIN : 0;

                    if (_value.compare_exchange_strong(old, old + add,
                                                       astia::memory_order::release,
                                                       astia::memory_order::relaxed)) {
                        _waiters.wake(POLLIN | POLLOUT);
                        io_device_ready_context(this);

                        return sizeof(u64);
                    }
                }
            }

            u32 poll(u32 events, u32) override {
                u32 ready = 0;
                if (_value.load(astia::memory_order::acquire) != 0)
                    ready |= POLLIN;
                if (_value.load(astia::memory_order::acquire) != UINT64_MAX)
                    ready |= POLLOUT;
                return ready & events;
            }

            private:
            alignas(8) astia::atomic<u64> _value;
            bool             _nonblock;
            core::wait_queue _waiters;
        };
    } // namespace

    struct eventfd_create_view : op_view {
        using op_view::op_view;

        u64 initial() const {
            return offset();
        }

        u32 event_flags() const {
            return op_flags();
        }
    };

    struct eventfd_create
        : handler<eventfd_create, opcode::eventfd_create, eventfd_create_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               eventfd_create_view view, [[maybe_unused]] core::cltoken token) noexcept {
            if ((view.event_flags() & ~(ASTIA_EFD_NONBLOCK | ASTIA_EFD_CLOEXEC)) != 0 ||
                view.initial() == UINT64_MAX)
                co_return -EINVAL;

            proc::process* current = proc::current_process();
            if (!current)
                co_return -ESRCH;

            mm::shptr<eventfd_file> event(new eventfd_file(
                view.initial(), (view.event_flags() & ASTIA_EFD_NONBLOCK) != 0));

            if (!event)
                co_return -ENOMEM;

            const u32 status_flags =
                ASTIA_AIO_O_RDWR |
                (view.event_flags() & ASTIA_EFD_NONBLOCK
                     ? static_cast<u32>(fs::open_file_status_flags::nonblock)
                     : 0u);
            const u32 descriptor_flags = view.event_flags() & ASTIA_EFD_CLOEXEC
                                             ? static_cast<u32>(ASTIA_FD_CLOEXEC)
                                             : 0u;

            auto handle = mm::share<fs::open_file>(
                event, static_cast<fs::open_file_status_flags>(status_flags));

            for (i32 fd = 3; fd < (i32) proc::max_process_fds; ++fd) {
                if (!current->descriptor(fd_t{fd}) &&
                    current->set_descriptor(fd_t{fd}, handle, descriptor_flags))
                    co_return fd;
            }

            co_return -EMFILE;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor eventfd_create_descriptor =
        eventfd_create::descriptor;
} // namespace astia::io::aio::operations
