# IP stack module

Loadable IPv4 layer built on the async link bus.

- `module_main()` registers the canonical `protocol_id::ipv4` handler;
  teardown removes it synchronously through the validated `.fini_array` path,
  so the module stays unloadable.
- `proto/ipv4.cpp` validates incoming datagrams (version, IHL, total length,
  header checksum, local destination) and dispatches by IP protocol.
- `proto/icmp.cpp` answers ICMP echo requests with echo replies, preserving
  identifier, sequence, and payload.
- `headers/` holds the wire structs; `types/` the typed fields (addresses,
  ports, protocol/ICMP numbers).

The local address defaults to `10.0.2.15/24` from `config.hpp` when a link is
bound without one. `netctl` (or the legacy `SIOCSIFADDR`/`SIOCSIFNETMASK`
ioctls) replaces it at runtime through `net::control`; the module only seeds a
link that has no IPv4 address yet. ARP resolution (requests, replies, and
neighbour learning) lives in `discoverers/arp.cpp`; echo replies go straight to
the request's link-layer source.
