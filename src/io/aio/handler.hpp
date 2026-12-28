#pragma once

#include <astia/api/aio.h>
#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/handler.hpp>
#include <astia/core/task.hpp>
#include <astia/mapping.hpp>

#include <type_traits>

// GCC 13 ignores section attributes on variables inside templates (PR94342),
// so each handler translation unit publishes its descriptor explicitly.
#define ASTIA_AIO_PUBLISH_HANDLER(stem)                                    \
    [[gnu::used, gnu::retain, gnu::section("astia_aio_handlers")]]         \
    static const operation_descriptor* const stem##_handler_registration = \
        &stem##_descriptor

namespace astia::io::aio {
    namespace ring {
        struct ring_slot;
    }

    enum class opcode : u32 {
        nop            = OP_NOP,
        read           = OP_READ,
        write          = OP_WRITE,
        readv          = OP_READV,
        writev         = OP_WRITEV,
        openat         = OP_OPENAT,
        close          = OP_CLOSE,
        statx          = OP_STATX,
        fsync          = OP_FSYNC,
        unlinkat       = OP_UNLINKAT,
        mkdirat        = OP_MKDIRAT,
        renameat       = OP_RENAMEAT,
        sleep          = OP_SLEEP,
        wait           = OP_WAIT,
        poll_add       = OP_POLL_ADD,
        cancel         = OP_CANCEL,
        accept         = OP_ACCEPT,
        connect        = OP_CONNECT,
        send           = OP_SEND,
        recv           = OP_RECV,
        dup            = OP_DUP,
        dup2           = OP_DUP2,
        readdir        = OP_READDIR,
        ioctl          = OP_IOCTL,
        pipe           = OP_PIPE,
        chmod          = OP_CHMOD,
        utimensat      = OP_UTIMENSAT,
        symlinkat      = OP_SYMLINKAT,
        readlinkat     = OP_READLINKAT,
        chown          = OP_CHOWN,
        socket         = OP_SOCKET,
        bind           = OP_BIND,
        listen         = OP_LISTEN,
        socketpair     = OP_SOCKETPAIR,
        shutdown       = OP_SHUTDOWN,
        fcntl          = OP_FCNTL,
        sendto         = OP_SENDTO,
        recvfrom       = OP_RECVFROM,
        eventfd_create = OP_EVENTFD_CREATE,
        linkat         = OP_LINKAT,
        ftruncate      = OP_FTRUNCATE,
        getsockopt     = OP_GETSOCKOPT,
        sendmsg        = OP_SENDMSG,
        recvmsg        = OP_RECVMSG,
        mkfifo         = OP_MKFIFO,
        getsockname    = OP_GETSOCKNAME,
        getpeername    = OP_GETPEERNAME,
        setsockopt     = OP_SETSOCKOPT,
        fallocate      = OP_FALLOCATE,
        count          = OP_FALLOCATE + 1,
    };

    inline constexpr u32 opcode_count = static_cast<u32>(opcode::count);

    constexpr bool valid_opcode(opcode value) {
        return static_cast<u32>(value) < opcode_count;
    }

    /// What one operation body reports to the dispatcher.  A plain integer
    /// (negative errno or a non-negative result) completes the SQE now; an
    /// `error_t` converts to its negative errno.  `retry` leaves the SQE in
    /// the ring and `pending` consumes it with the completion still to come.
    class aio_result {
        public:
        enum class state : u8 {
            retry,
            pending,
            complete,
        };

        aio_result() = default;

        template <typename T>
            requires(std::is_integral_v<T> && !std::is_same_v<T, bool>)
        aio_result(T value) noexcept
            : _state(state::complete), _value(static_cast<i32>(value)) {}

        template <typename T>
            requires(std::is_enum_v<T> && !std::is_same_v<T, error_t>)
        aio_result(T value) noexcept
            : _state(state::complete), _value(static_cast<i32>(value)) {}

        aio_result(error_t error) noexcept
            : _state(state::complete), _value(static_cast<i32>(-errno_value(error))) {}

        aio_result(bool) = delete;

        static const aio_result retry;
        static const aio_result pending;

        state kind() const noexcept {
            return _state;
        }

        i32 value() const noexcept {
            return _value;
        }

        private:
        constexpr explicit aio_result(state value) noexcept : _state(value), _value(0) {}

        state _state = state::retry;
        i32   _value = 0;
    };

    inline const aio_result aio_result::retry{aio_result::state::retry};
    inline const aio_result aio_result::pending{aio_result::state::pending};

    /// Typed access to the generic SQE slots.  A handler that needs the
    /// per-op meaning of the fields derives a view in its own translation
    /// unit and names them there; the 48-byte ABI stays untouched.
    struct op_view {
        astia_sqe raw;

        constexpr explicit op_view(astia_sqe value) : raw(value) {}

        constexpr int32_t fd() const {
            return raw.fd;
        }

        constexpr u32 op_flags() const {
            return raw.op_flags;
        }

        constexpr u64 offset() const {
            return raw.offset;
        }

        constexpr u64 address() const {
            return raw.address;
        }

        constexpr u32 length() const {
            return raw.length;
        }

        constexpr u32 aux() const {
            return raw.aux;
        }

        constexpr u64 user_data() const {
            return raw.user_data;
        }
    };

    /// Handler domain of AIO opcodes: one dense slot per ABI opcode and a
    /// complete manifest - every opcode must have an entry.
    struct aio_domain {
        using id_type    = opcode;
        using entry_type = core::task<aio_result> (*)(ring::ring_slot&, astia_rings*,
                                                      astia_sqe, core::cltoken) noexcept;

        static constexpr usz  capacity = opcode_count;
        static constexpr bool complete = true;

        static constexpr usz slot(id_type value) {
            return static_cast<usz>(value);
        }

        static constexpr bool valid_id(id_type value) {
            return valid_opcode(value);
        }

        static constexpr bool valid_entry(const entry_type& value) {
            return value != nullptr;
        }

        /// Build the descriptor of one handler.  Defined below, after the
        /// domain is complete.
        template <typename Derived, opcode Op, typename View>
        static constexpr auto make();
    };

    using operation_descriptor = core::handler_descriptor<aio_domain>;

    namespace detail {
        template <typename Derived, typename View>
        core::task<aio_result> invoke_view(ring::ring_slot& slot, astia_rings* ring,
                                           astia_sqe sqe, core::cltoken token) noexcept {
            return Derived::invoke(slot, ring, View{sqe}, token);
        }
    } // namespace detail

    template <typename Derived, opcode Op, typename View>
    constexpr auto aio_domain::make() {
        static_assert(valid_opcode(Op));
        static_assert(std::is_base_of_v<op_view, View>);

        return core::handler_descriptor<aio_domain>{Op,
                                                    &detail::invoke_view<Derived, View>};
    }

    template <typename Derived, opcode Opcode, typename View = op_view>
    struct handler {
        static constexpr opcode opcode_value = Opcode;

        static constexpr operation_descriptor descriptor =
            aio_domain::make<Derived, Opcode, View>();
    };

    constexpr bool validate_manifest(const operation_descriptor* entries, usz count) {
        if (entries == nullptr || count != opcode_count)
            return false;

        core::handler_table<aio_domain> table;

        return table.build(entries, count);
    }

    bool validate_descriptors(const operation_descriptor* entries, usz count);

    template <usz N>
    consteval bool valid_descriptors(const operation_descriptor (&entries)[N]) {
        return validate_manifest(entries, N);
    }
} // namespace astia::io::aio
