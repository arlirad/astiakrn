# RTL8188CU USB Wi-Fi driver

USB class driver for the Realtek RTL8188CU/RTL8192CU family
(`0bda:8176`) - the A10 tablet's internal Wi-Fi module on EHCI1.

Compiled into `wifi.km`; the driver binds the vendor-specific USB function
the USB host publishes and registers the radio with the Wi-Fi control plane.

## Firmware

No firmware is vendored in this repository.  The image must provide

    /mod/firmware/rtl8192cufw.bin

either from linux-firmware's `rtlwifi/rtl8192cufw.bin` (the
`firmwarertl8188cu` package), or extracted from a vendor driver you are
licensed to use.  The vendor images for this module are embedded in the Android
`8192cu` driver; the four arrays (`TSMC`, `UMC A-cut`, `UMC B-cut`, `UMC 8723`)
are selected at runtime by the chip version read from `REG_SYS_CFG`.

Without the file the module still loads (hwsim and the other radios keep
working) but this driver logs `firmware missing` and refuses to bind the USB
function.

## Layout

- `registers.hpp` - the RTL8192C register subset the bring-up touches.
- `chip.hpp/.cpp` - `REG_SYS_CFG`/`REG_HPON_FSM` decoding.
- `firmware.hpp/.cpp` - rtlwifi firmware header and MCU page iteration.
- `transport.hpp/.cpp` - register I/O over the Realtek vendor request, and
  the `register_io` seam host tests use.
- `loader.hpp/.cpp` - MCU download sequence.
- `driver.hpp/.cpp` - USB class driver, power-on, chip ID, firmware, radio.
- `tests/` - host units (`rtl8188cu_chip_unit`, `rtl8188cu_firmware_unit`,
  `rtl8188cu_loader_unit`).

## Bring-up status

- [x] USB function bind, chip identification, power-on sequence
- [x] MCU firmware download and ready handshake
- [x] Register transport over the vendor request
- [ ] LLT table and TX/RX buffer/queue init
- [ ] BB/RF configuration tables
- [ ] EFUSE: MAC address, crystal cap, TX power
- [ ] RX/TX data path, scan/connect via `wifi::device`, `net::link`

Reference: the Linux `rtlwifi/rtl8192cu` driver and the Realtek vendor
driver.
