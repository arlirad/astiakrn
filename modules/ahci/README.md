# AHCI foundation module

This module is the first AHCI storage cut. It matches PCI programming
interface `01/06/01`, enables bus mastering, maps the AHCI BAR5, selects the
first implemented SATA device, and performs the AHCI 1.3.1 minimal port
initialization sequence.

The probe allocates one page each for the command list, received FIS area,
command table, and IDENTIFY data. It issues ATA `IDENTIFY DEVICE` through
command slot zero and polls `PxCI` for completion. The reported ATA serial,
sector count, and logical sector size are logged. One read-only block device
node is then published as `/dev/ahci<N>` with the identified capacity.

Block data movement is deliberately deferred to the next change. The block
device rejects reads with `ENOSYS` and writes with `EROFS`, so this module
establishes controller ownership, DMA layout, IDENTIFY parsing, and block
device registration without claiming working disk I/O.

`ahci_protocol_test` covers the register layout, port offset calculation, and
ATA IDENTIFY geometry parsing. The implementation follows AHCI 1.3.1
sections 3.1, 3.3, 5.5.3, 6.2.2, and 10.2--10.3 for this initialization path.
