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
- A PCI power-state reset does not change that: a guest PMCSR write really
  reaches the passed-through card (D3hot reads back 0x3 in both the GT VM
  and Astia), and D3hot-to-D0 is a device-level reset iwlwifi itself relies
  on for suspend/resume.  Replicating iwlwifi's complete handoff - SCD
  deactivate, FH TX/RX DMA stop with idle waits, MAC access release, master
  stop, software reset, INIT_DONE clear, software reset, power reset, then
  prepare/init/prepare/init - still leaves the CPU in reset: every step
  reports success and the runtime image uploads, but ALIVE never arrives.
- iwlwifi only reaches that handoff after the init image completes
  calibration (INIT_COMPLETE).  Our init image serves TX_ANT and
  PHY_CONFIGURATION right after ALIVE (two TFDs, SCD drains them) but sends
  no CALIB_RES_NOTIF_PHY_DB and no INIT_COMPLETE within 8 seconds.
  NVM_ACCESS reads of sections 0-7 get short error responses and the queue
  stops fetching afterwards; an older run read section 10 (the HW section,
  548 bytes) successfully.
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

## Merged work

- astiakrn: #473 (TFD ring, RX length, queue start after ALIVE, runtime cold
  boot, radio published), #533 (mvm command layer), #557 (ADD_STA v10),
  #570 (calibration collector and stash hand-off), #627 (AP ABI),
  #645 (AP relay ABI), #651/#679 (station addressing in EAPOL),
  #692/#696/#1012/#1014/#1017/#1019/#1020 (mvm payloads, full captured
  sequence, step ids, SMEM decode, final ceiling record).
- wpad: #1 (daemon control), #2 (handshake coverage), #3 (BSS security
  match), #4 (random nonce), #5 (D-Bus scan), #6 (EAPOL group fix + harness),
  #7 (authenticator), #9/#10 (AP daemon and per-station sessions),
  #11 (relay harness), #12 (MIC rejection), #13 (station address), #14
  (session table), #15 (connection state).
- netctl: #8 (AP start/stop).
- astia: #1718 (Wi-Fi stack architecture), #1723 (AP mode design),
  #1724/#1726 (hwsim data-path note and implemented AP pieces).

## Remaining hypothesis and what would unblock it

- Hypothesis: the runtime uCode stops draining the channel-7 command FIFO
  (0x180 bytes, about 3-4 frames) after the first commands because it waits
  for state the init image normally produces (calibration results and DRAM
  hand-off), and the init-to-runtime warm restart cannot substitute for it
  because the CPU never leaves reset after a warm reset.
- Unblock: Intel SCD/CPU power documentation or a supported reset method; a
  way to run the init and runtime images in one cold boot; or a different
  instrumentation point that exposes the SCD's internal state.
