#include "tmpfs.hpp"

namespace astia::fs::filesystems {
    optional<tmpfs_fifo&> tmpfs_file::as_fifo() {
        return {};
    }

    tmpfs_fifo::tmpfs_fifo(file_mode mode) : tmpfs_file(0, mode) {
        _pipe.attach(this);
    }

    u32 tmpfs_fifo::poll(u32 events, u32 flags) {
        return _pipe.poll(events, pipe_read_endpoint(flags), pipe_write_endpoint(flags));
    }

    void tmpfs_fifo::close(u32 flags) {
        _pipe.close_endpoint(pipe_read_endpoint(flags), pipe_write_endpoint(flags));
    }

    void tmpfs_fifo::duplicate(u32 flags) {
        _pipe.open_endpoint(pipe_read_endpoint(flags), pipe_write_endpoint(flags));
    }

    core::task<i64> tmpfs_fifo::readv(span<const buffer> buffers, u64,
                                      core::cltoken token, bool nonblock) {
        return _pipe.read_vector(buffers, token, nonblock);
    }

    core::task<i64> tmpfs_fifo::writev(span<const buffer> buffers, u64,
                                       core::cltoken token, bool nonblock) {
        return _pipe.write_vector(buffers, token, nonblock);
    }

    long tmpfs_fifo::read_ready(void* buffer, u32 length, u64) {
        return _pipe.read(buffer, length);
    }

    long tmpfs_fifo::write_ready(const void* buffer, u32 length, u64) {
        return _pipe.write(buffer, length, true);
    }
} // namespace astia::fs::filesystems
