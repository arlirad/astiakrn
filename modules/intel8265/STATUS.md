# Intel 8265 bring-up status

## Working on real hardware (8265 passed through to the Astia VM)

- PCI probe, BAR0 mapping, APM init, FH RX/TX queues.
- Firmware TLV parse and upload; the runtime image boots cold, its ALIVE
  notification is parsed, the MAC address comes from the WFMP registers, the
  SCD base is applied, and the radio is published to the Wi-Fi control plane.
- Host commands with the wide header (group != 0 uses the 8-byte
  `iwl_cmd_header_wide`) are answered by the runtime firmware: TX_ANT,
  PHY_CONFIGURATION, MCC_UPDATE (the reply carries the same 51-channel world
  domain as iwlwifi), FW_PAGING_BLOCK and SHARED_MEM_CFG (104-byte config
  reply).

## Fixed along the way

- TFD ring sized like iwlwifi: 128-byte TFDs, 256 slots, byte-count duplicate
  entries only for the first 64 slots, reclaimed entries left as one.
- RX frame length semantics: the length field counts the command header and
  payload, not itself.
- The command queue is started only after the ALIVE notification is consumed
  (`iwl_trans_fw_alive`), which removed the single-TFD stall.

## Host-side mvm layer (unit-tested)

- Payload builders: TX_ANT, PHY_CONFIGURATION, MCC_UPDATE, DQA_ENABLE,
  SCD_QUEUE_CFG, PHY_DB, paging block, BT config, MAC context (STA), ADD_STA.
- Captured boot and interface command order, the init engine (one command at a
  time, reply matching, error and timeout handling), and the calibration
  hand-off: NVM and PHY DB section models, NVM_ACCESS and
  CALIB_RES_NOTIF_PHY_DB parsers, a collector that copies both into owned
  storage, stash/restore across cold boots, and the captured SF_CFG payload.
- The runtime boot reads `/firmware/calibration.bin`, restores it, uses its
  PHY values for PHY_CONFIGURATION and re-uploads each PHY DB section; without
  a stash it keeps the fixed bring-up values.
- Full iwlwifi command payloads for this card were captured from the
  ground-truth VM with a kprobe module on `iwl_pcie_enqueue_hcmd`.

## Hardware blockers

- The command queue stops after a few fetched TFDs. Every comparable register
  matches a healthy iwlwifi run, the firmware's last handled command is
  PHY_CONFIGURATION with no error recorded, and no queue restart, kick or
  re-arm revives it. iwlwifi itself has no SCD revive path: a stuck queue is
  handled by a firmware NMI and restart.
- A warm restart of a running uCode never releases the CPU again. Closed for
  good after plain resets, a full tx_stop/rx_stop with FH idle waits, and an
  NMI-first variant all failed to boot even the init image.
- The init image also stops serving the queue once the NVM sequence has run,
  so calibration cannot yet be collected for the two-cold-boot hand-off.
- PCIe FLR is not advertised by the device.

## Next steps

- SCD-internal state is not readable: debugfs, sysfs BAR0, host vfio access
  and a custom GT kernel module all fail (access races or EIO). Intel SCD
  documentation or a different instrumentation point is needed.
- Full mvm init (paging block, shared-memory config, PHY DB, DQA, MAC
  context, calibration hand-off) once the command queue can drain it.
- Then validate the control plane against the prepared AR9271 hotspot
  (WPA2-PSK `astia-secure` / `secret123`, configs in `~/hw-run/hotspot`).

## Evaluated and dropped

- Checkpoint/restore of uCode DRAM across cold boots: the driver's DMA
  allocations are not deterministic across boots (TFD ring and byte-count
  bases differ per run), so a restored snapshot would keep stale pointers
  into a previous boot's rings.
- Exact same-progress SCD SRAM diff against iwlwifi: GT cannot be frozen at
  the 2-command point, and device-internal SCD SRAM is not readable from
  userspace (debugfs, sysfs BAR0 or host vfio).
- uCode revision sweep: only 8265-34 and -36 are still published, and both
  stall identically.

## SCD ceiling: final state

- Symptom: after a clean iwlmvm init the command queue serves 3-4 host
  commands (1 when the uCode state is dirty) and then the SCD stops fetching.
  No error is recorded and every comparable register matches a healthy
  iwlwifi run.
- Concrete device resource: the firmware reports the channel-7 (host
  command) TX FIFO as 0x180 bytes versus 0x1c00 for channel 0 - the same
  magnitude as the observed command budget - so the uCode stops draining the
  command FIFO after a few frames. Queue counts are iwlwifi's: 31 queues,
  command queue 0 mapped to FIFO 7.
- The card state persists across VM boots and warm reboots; a stock iwlwifi
  init clears it.
- Ruled out: TFD size and ring, RX length semantics, queue-start ordering,
  byte-count table, queue context, SCD registers, GP_CTRL, aggregation and
  chain selects, scheduler kicks and per-command re-arm, SCD context
  clearing, FH TX credits, paging alignment, command group and header,
  firmware revision (34 and 36 behave the same), and warm restart in every
  variant including NMI-first.
- Not obtainable: SCD-internal state (debugfs, sysfs BAR0, host vfio and a
  custom ground-truth kernel module all fail), and firmware log decoding
  (current iwlwifi carries no decoder or event strings).
- iwlwifi itself has no revive path: a stuck queue is handled by a firmware
  NMI and restart.
- Conclusion: the remaining limit is uCode-internal. The hardware path is
  parked pending Intel SCD documentation or a different instrumentation
  point.
