# Intel 8265 bring-up status

## Working on real hardware (8265 passed through to the Astia VM)

- PCI probe, BAR0 mapping, APM init, FH RX/TX queues.
- Firmware TLV parse and upload; the runtime image boots cold, its ALIVE
  notification is parsed, the MAC address comes from the WFMP registers, the
  SCD base is applied, and the radio is published to the Wi-Fi control plane.
- Host commands with the wide header are answered by the runtime firmware:
  TX_ANT, PHY_CONFIGURATION and MCC_UPDATE (the MCC reply carries the same
  51-channel world domain as iwlwifi).

## Host-side mvm layer (unit-tested)

- Payload builders: TX_ANT, PHY_CONFIGURATION, MCC_UPDATE, DQA_ENABLE,
  SCD_QUEUE_CFG, PHY_DB, paging block, BT config.
- Captured boot and interface command order.
- Init engine: sends one command at a time, matches RX replies, fails on error
  or timeout.
- Calibration hand-off: NVM and PHY DB section models, NVM_ACCESS and
  CALIB_RES_NOTIF_PHY_DB parsers, and stash/restore across cold boots.

## Hardware blockers

- The SCD command queue stops after at most two fetched TFDs. Every
  comparable register matches a healthy iwlwifi run, the firmware's last
  handled command is PHY_CONFIGURATION with no error recorded, and a full
  queue restart does not revive it.
- A warm restart of a running uCode never releases the CPU again, so the init
  and runtime images cannot be chained in one boot. Parked after the full
  tx_stop/rx_stop with FH idle waits still failed to boot init.
- PCIe FLR is not advertised by the device, and iwlwifi register ground truth
  needs root on the host.

## Next steps

- Ground truth for SCD-internal state: a root Linux VM with the card passed
  through (the harness lives in `~/hw-run/gt` on the test laptop) or Intel SCD
  documentation.
- Full mvm init (paging block, shared-memory config, PHY DB, DQA, MAC
  context, calibration hand-off) once the command queue can drain it.
- Then validate the control plane against the prepared AR9271 hotspot
  (WPA2-PSK `astia-secure` / `secret123`, configs in `~/hw-run/hotspot`).
