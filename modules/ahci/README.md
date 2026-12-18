# AHCI storage module

This module is the AHCI storage foundation. It matches PCI programming
interface `01/06/01`, enables bus mastering, maps the AHCI BAR5, selects the
first implemented SATA device, and performs the AHCI 1.3.1 minimal port
initialization sequence.

The probe allocates one page each for the command list, received FIS area,
command table, and IDENTIFY data. It issues ATA `IDENTIFY DEVICE` through
command slot zero and polls `PxCI` for completion. The reported ATA serial,
sector count, and logical sector size are logged. One read-only block device
node is then published as `/dev/ahci<N>` with the identified capacity.

Read requests up to one DMA page are issued with ATA `READ DMA EXT` through
slot zero. The controller serializes the bounded synchronous path, checks
completion status and PRDBC, and copies the DMA page into the caller's
buffer. Writes remain read-only and return `EROFS`.

The `ahci_qemu_module_load` test boots QEMU's ICH9 AHCI controller with a raw
fixture containing `ASTIA_AHCI_READ` and verifies module loading plus the
controller read selftest. Larger transfers, writes, interrupt-driven
completion, timer waits, and recovery remain later work.

`ahci_protocol_test` covers the register layout, port offset calculation, and
ATA IDENTIFY geometry parsing. The implementation follows AHCI 1.3.1
sections 3.1, 3.3, 5.5.3, 6.2.2, and 10.2--10.3 for this initialization path.
