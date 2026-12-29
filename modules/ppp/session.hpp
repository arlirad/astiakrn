#pragma once

#include <astia/api/ppp.h>
#include <astia/core/cancellation.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/fs/device_node.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/net/netdev.hpp>

#include "device.hpp"
#include "link.hpp"
#include "serial.hpp"
#include "tty.hpp"

namespace astia::ppp {
    /// One PPP interface: the tty port, the link and the control protocols,
    /// driven by a kernel thread.  At most one session runs at a time.
    class session final {
        public:
        static session& instance();

        /// Start a session on the tty named in `request`.
        long start(const astia_ppp_up& request);

        /// Stop the running session.  Teardown happens in the session thread.
        long stop(const astia_ppp_down& request);

        /// Write one ASTIA_NL_PPP_GET dump row; 0 past the last.
        i32 status(usz index, span<u8> payload);

        bool running();

        private:
        session() = default;

        static void    thread_entry(void* context);
        static error_t transmit(void* context, span<const u8> data);

        core::task<i64> run();
        void            teardown();
        void            publish_state(u32 value);

        core::spinlock _lock{};
        bool           _running  = false;
        bool           _stopping = false;
        u32            _state    = ASTIA_PPP_STATE_DOWN;

        link        _link{};
        tty_port    _port{};
        serial      _serial{};
        device      _device{_link};
        net::netdev _netdev{"ppp0"};

        mm::shptr<fs::file>              _node{};
        mm::shptr<fs::device_node_lease> _lease{};
        core::clsource                   _source{};
        u32                              _local_request = 0;
        u32                              _peer_request  = 0;
        u32                              _flags         = 0;
        u32                              _local_address = 0;
        u32                              _peer_address  = 0;
        u32                              _primary_dns   = 0;
        u32                              _secondary_dns = 0;
        char                             _tty[ASTIA_PPP_TTY_MAX]{};
    };

    /// Whether a session thread is running (module unload must not unmap it).
    bool session_active();
} // namespace astia::ppp
