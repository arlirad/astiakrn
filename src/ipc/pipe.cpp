#include "pipe.hpp"

#include <astia/api/errno.h>
#include <astia/mm/share.hpp>

#include "pipe_buffer.hpp"

namespace astia::fs {
    namespace {
        class pipe_file final : public file,
                                public readable,
                                public writable,
                                public pollable {
            public:
            pipe_file() {
                _buffer.attach(this);
                _buffer.open_endpoint(true, true);
            }

            optional<readable&> as_readable() override {
                return *this;
            }

            optional<writable&> as_writable() override {
                return *this;
            }

            optional<pollable&> as_pollable() override {
                return *this;
            }

            file_mode mode() const override {
                return file_mode(file_type::fifo, default_file_permissions);
            }

            core::task<i64> readv(span<const buffer> buffers, u64 offset,
                                  core::cltoken token, bool nonblock) override {
                return submit_readv(buffers, offset, token, nonblock);
            }

            core::task<i64> writev(span<const buffer> buffers, u64 offset,
                                   core::cltoken token, bool nonblock) override {
                return submit_writev(buffers, offset, token, nonblock);
            }

            long read_ready(void* buffer, u32 length, u64) override {
                return _buffer.read(buffer, length);
            }

            long write_ready(const void* buffer, u32 length, u64) override {
                return _buffer.write(buffer, length, true);
            }

            u32 poll(u32 events, u32 flags) override {
                return _buffer.poll(events, pipe_read_endpoint(flags),
                                    pipe_write_endpoint(flags));
            }

            void close(u32 flags) override {
                _buffer.close_endpoint(pipe_read_endpoint(flags),
                                       pipe_write_endpoint(flags));
            }

            void duplicate(u32 flags) override {
                _buffer.open_endpoint(pipe_read_endpoint(flags),
                                      pipe_write_endpoint(flags));
            }

            long submit(io::request& request) override {
                return _buffer.submit(request);
            }

            private:
            pipe_buffer _buffer;
        };
    }

    optional<pipe_endpoints> create_pipe() {
        mm::shptr<pipe_file> file(new pipe_file{});

        if (!file)
            return error_t::enomem;

        auto read_end  = mm::share<open_file>(file, pipe_read_endpoint_flag);
        auto write_end = mm::share<open_file>(file, pipe_write_endpoint_flag);

        if (read_end && write_end)
            return pipe_endpoints{static_cast<mm::shptr<open_file>&&>(read_end),
                                  static_cast<mm::shptr<open_file>&&>(write_end)};

        return error_t::enomem;
    }
}
