# TCP module

Loadable `protocol_id::tcp` implementation on the async IPv4 path.

- `headers/tcp.hpp` owns the RFC 9293 header, flag helpers, the IPv4
  pseudo-header and the checksum (via `net::acc_checksum`). The receive path
  always verifies the checksum over the pseudo-header and segment: unlike
  UDP there is no zero-checksum omission encoding, so a zero field is
  verified like any other value. An invalid segment is dropped silently,
  without a RST.
- `proto/tcp.cpp` keeps a fixed TCB table plus listeners and implements:
  - passive/active open (SYN, SYN-ACK, ACK) with a listener backlog
    (`listen(..., backlog)`); an accepted child is handed out once and a
    full backlog drops new SYNs,
  - per-connection randomised initial sequence numbers,
  - a persist timer probes a zero peer window with an out-of-window ACK
    (1 s doubling to 60 s) until the window reopens,
  - in-order receive ring with out-of-order reassembly; a zero-window
    probe is answered with the space the application has drained,
  - a 128 KiB receive ring advertised with RFC 7323 window scaling
    (shift 1) when the peer negotiates it, falling back to the 16-bit
    window otherwise,
  - peer window tracking and blocking async send,
  - RFC 5681 slow start, congestion avoidance, and fast retransmit/fast
    recovery on three duplicate ACKs,
  - RFC 6298 SRTT/RTTVAR estimation with Karn's algorithm, a 1 s floor,
    60 s ceiling, and exponential backoff on timeout; when timestamps are
    negotiated every ACK provides a sample,
  - RFC 7323 timestamps: negotiation in SYN/SYN-ACK, TSecr echoing,
    PAWS duplicate rejection and per-ACK RTT measurement,
  - ICMP frag-needed feedback shrinks the path MSS for matching
    connections; a queued segment larger than the new MSS is retransmitted
    in MSS-sized pieces with the remainder kept at the advanced sequence,
  - RFC 2018 SACK: SACK-permitted negotiation, receiver SACK blocks
    (recent block first, up to three with timestamps), sender-side
    marking of selectively acknowledged segments, and next-hole repair
    on partial or extra duplicate ACKs; a timeout clears the marks and
    always retransmits the left edge,
  - an eight-segment retransmission queue; sends are bounded by `cwnd`, the
    peer window, and free queue slots so no emitted byte is untracked,
  - graceful FIN_WAIT_1/2, CLOSING (simultaneous close), CLOSE_WAIT,
    LAST_ACK, and a TIME_WAIT linger of 2xMSL (60 s, MSL taken as 30 s);
    a duplicate segment restarts the timer,
  - SO_KEEPALIVE with TCP_KEEPIDLE/TCP_KEEPINTVL/TCP_KEEPCNT: idle
    out-of-window probes that reset on any inbound segment and abort after
    the configured number of unanswered probes,
  - RST for unknown segments and hard abort; sockets retain the TCB so a
    closed connection slot is not recycled under a live descriptor,
  - when the 32-entry table is full, an unreferenced TIME_WAIT TCB is
    reclaimed for the new connection.
- MSS is negotiated in SYN/SYN-ACK and caps outgoing segments.

`connection` exposes the async-native surface:

```cpp
core::task<i64>         send(span<const u8> data, core::cltoken token = {});
core::task<i64>         receive(span<u8> data, core::cltoken token = {});
core::task<connection*> accept(core::cltoken token = {});
core::task<i64>         wait_established(core::cltoken token = {});
```

`tcp_protocol::try_send`/`try_receive` are the non-blocking helpers.

`module_main()` registers the protocol; `.fini_array` unregisters it
synchronously, so the module stays unloadable. `run-qemu-load.sh` stages
`mod/tcp.km` and checks `mod: mod/tcp.km rc=0`.

Host tests drive synthetic segments through the protocol, inspect the
captured IPv4 sends and advance the fake timer for retransmission/backoff.
