#pragma once

#include <astia/api/errno.h>
#include <astia/fs/socket.hpp>
#include <astia/mapping.hpp>

#include "../../fs/mapping.hpp"
#include "../../io/aio/dispatch.hpp"
#include "../../io/aio/memory.hpp"
#include "../../io/aio/ring.hpp"
#include "../../ipc/pipe.hpp"
#include "../../ipc/unix_socket.hpp"
#include "../../proc/mapping.hpp"
#include "../../proc/proc.hpp"
#include "../../proc/search_permission.hpp"

namespace astia::io::aio::operations {
    using namespace ::astia::io::aio::ring;
    using ::astia::io::aio::dispatch::file_for;
    using ::astia::io::aio::dispatch::parent_writable;
    using ::astia::io::aio::dispatch::submit_socket_request;

    inline constexpr usz max_operation_bytes = ASTIA_AIO_MAX_OPERATION_BYTES;

    inline fs::dgram_sock* dgram_for(const mm::shptr<fs::open_file>& handle) {
        if (!handle)
            return nullptr;

        auto socket = handle->parent()->as_dgram_sock();

        return socket ? &*socket : nullptr;
    }

    inline fs::stream_sock* stream_for(const mm::shptr<fs::open_file>& handle) {
        if (!handle)
            return nullptr;

        auto socket = handle->parent()->as_stream_sock();

        return socket ? &*socket : nullptr;
    }

    inline long unix_path_search(proc::process* current, const char* path) {
        if (current == nullptr || path == nullptr)
            return -EINVAL;

        char root[fs::path_max]{};

        const i64 copied = current->copy_root(root, sizeof root);

        if (copied < 0)
            return static_cast<long>(copied);

        const proc::process_search_permission search(*current);

        return fs::check_search(root, path, &search, false);
    }

    inline long unix_socket_node_access(proc::process* current, const char* path,
                                        fs::permission_bits want) {
        if (current == nullptr || path == nullptr)
            return -EINVAL;

        const fs::file_mode mode = fs::node_mode(path);

        if (!mode.exists() || !mode.is_socket())
            return 0;

        return current->can_access(mode, fs::node_uid(path), fs::node_gid(path), want)
                   ? 0
                   : -EACCES;
    }

    inline bool socket_node_writable(proc::process* current, const char* path) {
        return unix_socket_node_access(current, path, fs::permission_bits::write) == 0;
    }

    inline long unix_connect_permission(proc::process* current, const char* path) {
        const long search = unix_path_search(current, path);
        if (search < 0)
            return search;

        return unix_socket_node_access(current, path, fs::permission_bits::write);
    }

    inline long unix_bind_permission(proc::process* current, const char* path) {
        const long search = unix_path_search(current, path);
        if (search < 0)
            return search;

        return parent_writable(current, path) ? 0 : -EACCES;
    }

    inline long decode_unix_path(const astia_sockaddr& address, char* path,
                                 usz capacity) {
        if (address.family != AF_UNIX || address.len < 3 ||
            address.len > sizeof(address.data) + 2)
            return -EINVAL;

        const u32 length = address.len - 2;
        if (length >= capacity)
            return -EINVAL;

        for (u32 i = 0; i < length; ++i) {
            if (address.data[i] == '\0')
                return -EINVAL;

            path[i] = static_cast<char>(address.data[i]);
        }

        path[length] = '\0';

        return 0;
    }

    inline u64 msghdr_destination(const astia_msghdr& header) {
        u64 value = 0;

        __builtin_memcpy(&value, &header.msg_flags, sizeof value);

        return value;
    }

    /// One datagram receive resolved to the ABI contract: copy no more than
    /// the caller's buffer, report the real datagram length when the caller
    /// asked for it with MSG_TRUNC, and surface MSG_TRUNC whenever the
    /// trailing bytes were discarded.
    struct datagram_receive final {
        i32 reported  = 0;
        usz copied    = 0;
        u32 msg_flags = 0;
    };

    inline datagram_receive resolve_datagram_receive(const fs::message& message,
                                                     usz capacity, u32 flags) {
        datagram_receive result{};

        const usz length = static_cast<usz>(message.length);

        result.copied = length < capacity ? length : capacity;

        if (static_cast<i64>(message.datagram_length) > message.length) {
            result.msg_flags |= ASTIA_MSG_TRUNC;

            result.reported = (flags & ASTIA_MSG_TRUNC) != 0
                                  ? static_cast<i32>(message.datagram_length)
                                  : static_cast<i32>(message.length);
        }
        else {
            result.reported = static_cast<i32>(message.length);
        }

        return result;
    }

    /// Decode the caller's sockaddr and resolve it once against the caller's
    /// root and working directory.  The result is a host-canonical pathname
    /// that the socket layer registers and looks up verbatim, so a chrooted
    /// process cannot name an endpoint outside its own tree.
    inline long resolve_unix_path(const astia_sockaddr& address, char* path,
                                  usz capacity) {
        const long decoded = decode_unix_path(address, path, capacity);
        if (decoded < 0)
            return decoded;

        auto* current = proc::current_process();
        if (current == nullptr)
            return -ESRCH;

        return static_cast<long>(current->resolve_path(path, path, capacity, false));
    }
} // namespace astia::io::aio::operations
