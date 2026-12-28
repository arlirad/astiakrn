# Wi-Fi module

Control plane for wireless interfaces. Data frames stay on the normal
`net::link` path; this module owns the radio state and the netlink messages
that configure it.

- `include/wifi.hpp` - driver-facing core API: `device`, scan results, connect.
- `core.cpp` - the device registry.
- `hwsim.cpp` - a virtual radio, so the core and the future netlink family
  can be developed and tested without hardware.
- `module_main.cpp` - module entry.

Next steps: the netlink message range and attribute layer, then a real
driver (Intel 8265 on the laptop, or a USB dongle).
