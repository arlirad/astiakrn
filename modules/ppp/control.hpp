#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

#include "protocol.hpp"

namespace astia::ppp {
    /// PPP control protocol codes (RFC 1661 section 5).
    enum class code : u8 {
        configure_request = 1,
        configure_ack     = 2,
        configure_nak     = 3,
        configure_reject  = 4,
        terminate_request = 5,
        terminate_ack     = 6,
        code_reject       = 7,
        protocol_reject   = 8,
        echo_request      = 9,
        echo_reply        = 10,
        discard_request   = 11,
    };

    inline constexpr usz control_header_bytes = 4;
    inline constexpr usz max_options_bytes    = 1500;

    /// One option inside a Configure packet.
    struct control_option {
        u8 type   = 0;
        u8 length = 0;
        u8 data[32]{};
    };

    enum class option_verdict : u8 {
        accept,
        nak,
        reject,
    };

    /// What the negotiation drives: frame transmission and link events.
    class control_owner {
        public:
        virtual ~control_owner() = default;

        virtual void control_transmit(u16 protocol, span<const u8> packet) = 0;

        virtual void control_opened(u16) {}

        virtual void control_closed(u16) {}
    };

    /// One side of a PPP control protocol exchange (RFC 1661 section 4.1),
    /// shared by LCP and IPCP: send a Configure-Request, acknowledge or
    /// refuse the peer's, retransmit on timeout and terminate on request.
    /// The owner calls start(), feeds complete frames to receive() and
    /// calls tick() from a timer.
    class negotiator {
        public:
        enum class state : u8 {
            closed,
            req_sent,
            ack_rcvd,
            ack_sent,
            opened,
        };

        static constexpr u8 max_configure = 10;

        negotiator(control_owner& owner, u16 protocol);

        negotiator(const negotiator&)            = delete;
        negotiator& operator=(const negotiator&) = delete;

        void set_magic(u32 value) {
            _magic = value;
        }

        u32 magic() const {
            return _magic;
        }

        u16 protocol() const {
            return _protocol;
        }

        state current() const {
            return _state;
        }

        bool opened() const {
            return _state == state::opened;
        }

        /// Begin negotiation: send the first Configure-Request.
        void start();

        /// Terminate an open exchange with a Terminate-Request.
        void stop();

        /// One complete control frame (code, identifier, length, data).
        void receive(span<const u8> packet);

        /// Retransmission tick.  True when a request was (re)sent.
        bool tick();

        protected:
        /// Append our Configure-Request options; returns the byte count.
        virtual usz build_options(u8* out, usz capacity) = 0;

        /// Judge one peer option.  On nak/reject `counter` is the option to
        /// answer with (for nak: the value we would accept).
        virtual option_verdict judge(const control_option& value,
                                     control_option&       counter) = 0;

        /// One of our options came back Nak'd or Rejected.
        virtual void revise(const control_option& value, bool rejected) {
            (void) value;
            (void) rejected;
        }

        /// The peer accepted our request (our half is up).
        virtual void local_up() {}

        /// The peer's request was accepted by us.
        virtual void remote_up() {}

        /// The exchange closed; reset negotiated values.
        virtual void reset() {}

        void send(code value, u8 identifier, span<const u8> data);
        void send_request();
        void open();
        void close();

        private:
        void handle_configure_request(u8 identifier, span<const u8> data);
        void handle_configure_reply(code value, u8 identifier, span<const u8> data);

        control_owner& _owner;
        u16            _protocol;
        state          _state      = state::closed;
        u8             _identifier = 0;
        u8             _configure  = 0;
        u32            _magic      = 0;
    };

    /// LCP: link configuration for asynchronous HDLC links.
    class lcp final : public negotiator {
        public:
        struct settings {
            u16  mru                  = 1500;
            u32  accm                 = 0;
            bool address_compression  = true;
            bool protocol_compression = true;
        };

        explicit lcp(control_owner& owner);

        void configure(const settings& value);

        /// What the peer asked us to send it: escape these control octets.
        u32 peer_accm() const {
            return _peer_accm;
        }

        u16 peer_mru() const {
            return _peer_mru;
        }

        bool peer_address_compression() const {
            return _peer_acfc;
        }

        bool peer_protocol_compression() const {
            return _peer_pfc;
        }

        /// The receive ACCM we asked the peer to use.
        u32 local_accm() const {
            return _settings.accm;
        }

        protected:
        usz            build_options(u8* out, usz capacity) override;
        option_verdict judge(const control_option& value,
                             control_option&       counter) override;
        void           revise(const control_option& value, bool rejected) override;
        void           reset() override;

        private:
        settings _settings{};
        u16      _peer_mru  = 1500;
        u32      _peer_accm = 0xffffffff;
        bool     _peer_acfc = false;
        bool     _peer_pfc  = false;
    };

    /// IPCP: IPv4 address configuration (RFC 1332).
    class ipcp final : public negotiator {
        public:
        explicit ipcp(control_owner& owner);

        /// Address we ask for; zero asks the peer to suggest one.
        void set_local_address(u32 address) {
            _local_address = address;
        }

        /// Address reached through the peer, once it is negotiated.
        u32 local_address() const {
            return _local_address;
        }

        u32 peer_address() const {
            return _peer_address;
        }

        u32 primary_dns() const {
            return _primary_dns;
        }

        u32 secondary_dns() const {
            return _secondary_dns;
        }

        protected:
        usz            build_options(u8* out, usz capacity) override;
        option_verdict judge(const control_option& value,
                             control_option&       counter) override;
        void           revise(const control_option& value, bool rejected) override;
        void           reset() override;

        private:
        u32 _local_address = 0;
        u32 _peer_address  = 0;
        u32 _primary_dns   = 0;
        u32 _secondary_dns = 0;
    };
} // namespace astia::ppp
