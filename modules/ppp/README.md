# PPP module

Point-to-Point Protocol over asynchronous serial ports, so the network stack
works without a card driver: a PPP link only needs a full-duplex byte stream.

Planned pieces, built in order:

- `hdlc.{hpp,cpp}` - RFC 1662 HDLC-like framing: FCS-16, octet stuffing with
  the async control character map, and an incremental receiver that handles
  aborted, oversized and bad-FCS frames plus address/control and protocol
  field compression on input.
- LCP (RFC 1661): link configuration, MRU and ACCM negotiation, echo.
- IPCP (RFC 1332): IPv4 address (and DNS) negotiation.
- `net::link` over a tty: sends dispatch to the serial device, received
  frames feed the IPv4 protocol, and netctl configures the `ppp0` interface.

`ppp_hdlc_unit` is the host unit for the framing codec.
