# ext4 module

A loadable ext4 filesystem for Astia. The module owns the on-disk layer
(`reader.*`, `disk.*`, `space.*`, `extent.*`,
`dir.*`) and the VFS adapter (`ext4.hpp`, `mount.cpp`,
`file.cpp`), and registers one `astia::ext4::filesystem` factory with the
kernel filesystem registry from `module_main.cpp`.

## Contract

- `module_main()` calls `astia::ext4::register_filesystem()`, which registers a
  static `fs::filesystem` instance through `fs::register_type()`. The module
  registers through the public `fs::filesystem` / `fs::mount` interfaces from
  `<astia/fs/filesystem.hpp>` (first-class VFS headers moved out of `src/fs`);
  there is no module-specific header. It logs `ext4: ready` on success and
  returns `enone`.
- The filesystem factory accepts a block-device source path. `initialize()`
  opens it read-write, retrying read-only, and rejects images whose feature set
  is unsupported or whose block count exceeds the device. Images with the
  `filetype` feature mount read-write, including legacy ext2/ext3 layouts
  without the extents feature: ext3 (`has_journal`) replays and attaches its
  journal exactly like ext4, while ext2 without a journal writes through the
  direct block path. Bigalloc images (`RO_COMPAT_BIGALLOC`) mount read-write
  when `filetype` and `extents` are present: the block bitmap, allocator and
  group free counts work in clusters, the superblock free count stays in
  blocks (clusters × ratio), and the extent tree stays in block units.
  Inline-data images (`INCOMPAT_INLINE_DATA`) mount read-write when the
  `filetype` and `extents` features are present: reads use the inode-body
  layout (`i_block` plus the `system.data` attribute) directly,
  and the first mutation of an inline inode de-inlines it before the normal
  extent paths run. A filesystem without `filetype` remains read-only, and so
  does inline data without `extents`. MMP images
  (`INCOMPAT_MMP`) mount read-write: the mount takes over a clean
  `s_mmp_block`, refuses an active foreign writer, refreshes the block from
  filesystem activity (no idle timer) and releases it clean on unmount. A
  read-only source skips acquisition.
- Unloading calls `astia::ext4::unregister_filesystem()` (from a destructor),
  which refuses to unregister while any mount or in-flight registry operation
  still references the type.

## Read-write operations

Open/create/truncate, read/write, mkdir, rmdir, unlink, rename, hard link,
symlink/readlink, chmod, chown, touch, directory enumeration, stat metadata,
and `sync()` are implemented through the kernel VFS. Rename inserts or replaces
a name in an HTree-indexed parent through the same hashed insertion path and
re-parents a moved directory. On a journaled mount a rename is one transaction:
the mount defers journal auto-commit for its whole body, so a change that does
not fit fails the metadata write and `mount::finish` aborts the transaction
without applying any of it, while a successful rename still commits normally.
Replacing an empty directory deletes it, so the shared parent loses exactly one
link whether the rename stays in that parent or crosses to it (a directory's
link count is two plus its subdirectories). `node_path` walks the directory
tree, validates that a matched dirent still names a live inode (allocated type
and nonzero links), and is bounded in depth and in entries plus blocks, so an
`openat` through a directory descriptor whose name was renamed and
`getcwd`/`fchdir` resolve to the current path. All metadata writes go
through `volume::write_block` / `volume::write_bytes`, which stage them in the
JBD2 journal while a transaction is active.

Read-write mounts are journaled. Every VFS mutation ends one transaction
(descriptor, staged metadata, commit) and checkpoints it, including the
superblock free counts. File data blocks are written directly to their home
blocks before the metadata transaction commits (data=ordered). A mounted image
without a journal stays writable through the direct block path.

Transactions are published to the journal superblock before their home blocks
are checkpointed; file data is written before the metadata commit and there is
no explicit cache-flush primitive, so the module assumes durable synchronous
writes, and a single operation may span multiple transactions if it exceeds the
48-tag staging bound (partial progress is preserved).

Block I/O is coroutine-based. `volume` exposes coroutine read/write paths
(`read_bytes_async` / `write_bytes_async`) that `co_await` the device seam.
File data paths (`ext4::file::readv`/`writev`) await those directly and never
hold the per-mount spinlock across a `co_await`. The synchronous VFS metadata
entry points (open/create/unlink/stat/readdir) must complete I/O before they
return because the VFS metadata ABI is synchronous; they drive the coroutine
with a bounded service pump that calls the source device's `service_ready()`
and resumes the task only when that completion fires (a device may need
several service attempts). Metadata mutation still serialises under the
per-mount spinlock, which is held only for short metadata pieces (extent
mapping/allocation and inode updates). Cancellation tokens reach the source
device request, and a failed data write aborts the staged transaction instead
of committing newly allocated extents.

`initialize()` opens the journal, replays it when `needs_recovery`
(`INCOMPAT_RECOVER` / a nonzero journal `s_start`) is set, then enables
`CSUM_V3` on journals created without checksum features before attaching the
journal to the volume. A journal that cannot be opened or upgraded makes the
mount read-only (or fails when replay is required). The journal inode of an
ext3 image is indirect-block mapped, and replay reads and writes it through the
legacy mapper. An ext3 image is journaled for writes just like ext4: replay
runs before use, orphans are processed, and every mutation commits through the
attached journal. An ext2 image without a journal writes metadata directly
through `volume::write_block`; it is writable but has the weaker crash
semantics of ext2 (no ordered transaction to replay, so an interrupted
metadata update can require `e2fsck`).

Device write failures are fail-stop. `volume` records a failed source write
and refuses every later `write_block`/`write_bytes`/`write_home_block`,
`commit()` and `sync()` with `-EIO` while reads continue. A journaled volume
keeps the transaction staged, so the operation aborts or a later mount replays
it; an ext2 image has no journal rollback, so an interrupted update is left for
`e2fsck`, exactly as ext2 itself does, and the mount stops writing immediately
to bound the damage. `ext4_disk_test` pins this contract with a device write
injector: after one successful write it fails the next device write and checks
that `volume::failed()` is set, reads still succeed, and every write, commit
and sync entry point returns false.

Before a read-write mount is usable, `initialize()` processes the old-style
orphan list (`s_last_orphan`, which overloads `i_dtime` as the next inode
number) and, when `RO_COMPAT_ORPHAN_PRESENT` is set, the orphan file
(`s_orphan_file_inum`). Unlinked orphans are freed (extents, then the inode);
inodes still linked are treated as interrupted truncates and have `dtime`
cleared. Entries are rewritten with a fresh `ob_checksum`, `orphan_present` is
cleared, the superblock is marked clean, and the whole cleanup commits through
the attached journal. A cleanup failure refuses the mount; a read-only source
mounts read-only and logs that orphans were not processed.

Inodes record all four ext4 timestamps (`atime`, `mtime`, `ctime` and
`crtime`) with the extra-nanosecond encoding: the 32-bit base field holds the
low seconds and the matching `*_extra` word holds the nanoseconds plus the two
high epoch bits. Timestamps are taken from the kernel realtime source when the
inode has room for the extra fields (the usual 256-byte inode does) and fall
back to whole seconds on a 128-byte inode. Every mutation that touches a
timestamp (create, write, truncate, chmod, chown, touch, mkdir, rename,
unlink, link and symlink) applies the full seconds-and-nanoseconds value, and
`touch_node` stores the caller's `file_timestamps` exactly.

A read-write mount increments `s_mnt_count` (wrapping to 1 at
`s_max_mnt_count` or the 16-bit limit), sets `s_mtime` and `s_wtime` to the
current seconds, and publishes the superblock before the mount is used. The
final unmount commits, then writes `s_state = 1` (clean) and a fresh `s_wtime`.
`s_kbytes_written` grows by the block size in KiB for every filesystem block
written to its home location, saturating instead of wrapping.

Unlink follows POSIX deferred-free semantics: while an open handle still
references the inode, `unlink` registers the inode in the orphan file (or the
legacy `s_last_orphan` list when the orphan-file feature is absent), clears
`links_count`, records `dtime` and keeps the bitmap bit and data blocks
allocated. If the kernel crashes before the last close, the next read-write
mount replays the journal and frees the registered orphan. The last handle
close removes the orphan entry, frees the inode's blocks (extent tree or
legacy indirect pointers) and the inode, and commits. The mount keeps a bounded
table of 64 open inodes; opening another inode when it is full fails.

## Limits

- HTree insertion supports hash versions 0 through 5 (legacy, half-MD4 and TEA,
  signed and unsigned). Creating an entry in an indexed directory probes the
  index, splits the selected leaf when it is full, splits interior nodes when
  they fill, and grows the root when its entries are exhausted; every rewritten
  `dx_root`/`dx_node` gets a fresh `dx_tail` checksum and leaf blocks keep the
  normal dirent tail. SipHash (version 6) requires the fscrypt directory key and
  is refused with `-EOPNOTSUPP` instead of writing an index whose hashes differ
  from `e2fsck`'s. Name lookup in an indexed directory recomputes the hash,
  probes the same `dx_root`/`dx_node` tree, and scans the selected leaf; when
  the hash equals the separator of the following index entry the following
  leaf is scanned too, covering a collision range that a split left on both
  sides of a boundary. A miss, an unsupported hash version, or a structural
  failure falls back to the linear block scan, so correctness never depends on
  the index being perfect. Rename into an indexed parent uses that insertion
  path, including replacing an existing name (the destination name is removed
  and the source name inserted), and moving a directory into an indexed parent
  rewrites its `..` and both parents' link counts. A linear directory's `..`
  record may have been split by an earlier insertion, so `set_parent` locates
  it by its fixed dirent rather than assuming it spans the block. Enumeration
  (`iterate`) remains a linear scan, and
  `remove` keeps its linear scan because it needs the entry's block for the
  record merge. Root growth is implemented but no fixture forces it (that needs
  more than 123 interior nodes at 1 KiB blocks). A split writes the new
  leaf/node, then the parent index; a failure before the parent update frees
  the newly allocated block and fails stop, while a failure after a parent
  update never frees and also fails stop. A non-journaled image can therefore
  be left with duplicate or partially split entries for `e2fsck`; the mount
  never silently continues after a mid-split write failure. Journaled volumes
  stage the sequence and apply it atomically.
- No VFS xattrs, ACLs, or encryption. Inline data (`INCOMPAT_INLINE_DATA`) is
  read-write. A regular file keeps the first 60 bytes in `i_block` and the rest
  in the inode-body `system.data` extended attribute, while an inline directory
  keeps the parent inode in `i_block[0]` and its dirents in the following 56
  bytes plus the `system.data` value. Reads and directory lookups/iteration use
  those two regions. The first mutation de-inlines the inode inside the
  caller's transaction: a file copies its bytes into a freshly allocated
  logical block 0 (the extent root then replaces `i_block`), and a directory
  materialises `.`, `..` and its entries into a classic dirent block before the
  normal linear/HTree paths take over. Truncating an inline file to zero drops
  its inline payload for an empty extent tree without allocating a block. The
  stale `system.data` attribute is
  left in place as an ordinary xattr; `e2fsck -fn` accepts it. Moving an inline
  directory across parents only rewrites its inline parent in `i_block[0]`.
- Extents and legacy indirect blocks are both writable layouts. Legacy
  indirect-block inodes (12 direct pointers, single/double/triple indirect) are
  mapped, allocated, truncated and freed through the block-size-derived
  pointer fan-out; writes allocate zeroed pointer blocks and data blocks from
  the group bitmaps and journal the metadata writes like extent inodes.
  Indirect allocation is limited to 32-bit block pointers, so such inodes
  cannot address blocks above 2^32. Images without the extents feature
  (ext2/ext3) mount read-write when `filetype` is present; ext3 uses its
  journal, ext2 uses direct metadata writes. Allocation tracks whether a new
  block's pointer reached a pointer block or the inode before a later write
  failed: before publication the block is freed and `i_blocks` is rolled
  back, after publication the mount fails stop and the block is left
  allocated for `e2fsck`. Truncate clears and writes the parent pointer (or
  the inode) before freeing children, so a failed parent write can never
  leave a reachable pointer to a freed block.
- Bigalloc images mount read-write. `RO_COMPAT_BIGALLOC` is accepted and the
  cluster geometry is validated: `s_log_cluster_size` is at least
  `s_log_block_size` with a ratio of at most 2^16,
  `s_blocks_per_group` is an exact multiple of that ratio, and
  `s_clusters_per_group == s_blocks_per_group / ratio`. `cluster_ratio()`
  exposes that ratio and `allocation_unit()` the number of blocks one
  allocation owns. Space is cluster-granular: one block-bitmap bit covers a
  cluster, the bitmap checksum covers `s_clusters_per_group / 8` bytes, group
  descriptors count free clusters and the superblock keeps its free count in
  blocks (clusters × ratio). `free_block` rejects an unaligned block and
  refuses a cluster that contains reserved metadata; a lazy `BLOCK_UNINIT`
  group is rebuilt in cluster units. The on-disk extent tree remains in block
  units (the cluster-unit extent proposal never landed in ext4 or e2fsprogs)
  and stores exact, contiguously merged block lengths. `i_blocks` charges one
  whole cluster per cluster the inode touches, extent-tree nodes included, and
  a truncate frees whole clusters while keeping the partial tail cluster
  allocated and charged. Writes and frees through an indirect-pointer inode
  are refused, because only extents can describe cluster ownership.
- Stock `mke2fs` layouts mount read-write: `flex_bg` allocation, 64-byte group
  descriptors with the `64bit` feature, and `metadata_csum_seed` are supported.
  `RO_COMPAT_ORPHAN_PRESENT` is accepted and its pending orphans are cleaned up
  before the mount is usable. `RO_COMPAT_QUOTA`, `RO_COMPAT_PROJECT` and
  `RO_COMPAT_VERITY` are accepted too and never force a read-only mount. Quota
  usage is reconciled from the inode table when a writable mount is destroyed
  and after journal replay on a recovered mount, so an accepted quota image
  stays fsck-clean; while mounted the quota files are not updated, and an
  unclean shutdown is reconciled at the next mount or by `e2fsck`. Limits and
  grace times are preserved, but quota enforcement is not implemented. At most
  1024 distinct ids per quota type are reconciled; a failed reconciliation
  aborts its transaction and leaves the filesystem dirty so the next mount
  retries. Verity
  metadata and its Merkle tree live in data blocks past EOF and are neither
  maintained nor verified, so reads of a verity inode are unverified. Content
  changes (`write`, `truncate`, an `O_TRUNC` open) are refused with `-EPERM`
  when the inode carries `EXT4_VERITY_FL` (`0x00100000` in `i_flags`), because
  the module cannot maintain the tree. Metadata operations (`unlink`, `rename`,
  `link`, `chmod`, `chown`) remain allowed. `i_projid` is read and written back
  as part of the raw inode record.
- `INCOMPAT_META_BG` images mount read-write. For descriptor block index
  `i = group / (block_size / desc_size)`, the meta layout stores the block at
  the first block of group `i * desc_per_block` when `i >= s_first_meta_bg`,
  plus one block when that group carries a backup superblock; earlier indices
  keep the contiguous table at `s_first_data_block + 1 + i`. The descriptor
  copy within the block is at `(group % desc_per_block) * desc_size`. Meta
  groups keep descriptor copies in their first, second and last block groups,
  and lazy `BLOCK_UNINIT` initialisation reserves those copy blocks together
  with the backup superblock; `free_block` refuses them as metadata.
  `s_first_meta_bg` is validated against the descriptor block count, and every
  descriptor block is bounds-checked against the block count and device size
  at open. `mke2fs` only creates meta_bg layouts when `resize_inode` is
  disabled (`-O meta_bg,^resize_inode`).
- Block numbers, byte offsets, group counts and descriptor offsets are 64-bit.
  Volumes larger than 16 TiB and block numbers above 2^32 are supported; only
  legacy indirect-block inodes stay limited to 32-bit pointers. Groups marked
  `BLOCK_UNINIT` / `INODE_UNINIT` by `mke2fs` are initialised on first
  allocation (bitmap rebuilt from metadata, counters recomputed, inode table
  zeroed), so lazy-initialised images allocate safely.
- The mount lock serialises metadata mutation. Device I/O is coroutine-based:
  file data paths await the block device directly and release the lock before
  each await, while synchronous VFS metadata entry points drive the coroutine
  through a bounded service pump (`service_ready()`) because the metadata ABI
  is synchronous. A device whose completion needs the scheduler works through
  that pump.

The following need kernel support that the module cannot supply on its own:

| Gap | Why |
| --- | --- |
| xattrs and ACLs | no VFS xattr/ACL syscall surface |
| encryption and case folding | fscrypt keys and keyring |
| external journal | second-device mount option |
| named FIFOs on disk filesystems | the pipe buffer is tmpfs-private |
| SipHash directory hashing (v6) | fscrypt directory key; refused with `-EOPNOTSUPP` |
| legacy indirect inodes above 2^32 | 32-bit on-disk block pointers |
| parallel journal transactions | the journal commits one transaction at a time |

## Tests

- `ext4_unit` builds `tests/test.cpp` against the reader on the host.
- `ext4_disk_test` runs the volume and allocator layers against `mke2fs`
  fixtures and injects device write failures through `tests/run_disk_test.sh`.
  Its `fail` phase performs one successful write, fails the next device write,
  and asserts the fail-stop contract: `volume::failed()` is set, a read still
  succeeds, and `write_block`, `write_bytes`, `write_data_block`,
  `write_home_block`, `sync` and `commit` all return false. Its `indirect`
  phase fails a pointer-block write during a legacy indirect allocation on a
  small ext2 fixture. The failed images are disposable copies and are not
  passed to `e2fsck`; the asserted contract is fail-stop, not repair.
- `astia_ext4_real_test` reads a checked mkfs.ext4 image on the host.
- `astia_ext4_vfs_test` registers this module with the kernel VFS and exercises
  mount, lookup, readdir, symlink, and journal/read-only handling.
- `astia_ext4_rw_vfs_test` mounts a real mkfs.ext4 image through the kernel VFS,
  exercises creation, writes, rename, link, symlink, chmod, truncate and
  removal, then remounts. The CTest entry runs the suite twice through
  `run_rw_vfs_test.sh`: once against a synchronous fake block device and once
  against a parking device (`EXT4_RW_PARKING=1`) whose `submit()` parks every
  request and completes it from the service pump, then runs `e2fsck -fn` and
  `debugfs` assertions on both resulting images.
- `ext4_journal_vfs_test` runs the same tool against a journaled fixture in
  `normal`, `crash` (power loss after commit, before checkpoint) and `recover`
  (real VFS replay on mount) modes, then checks both images with `e2fsck -fn`,
  `dumpe2fs` and `debugfs`, including the replayed 8 KiB file contents.
- `ext4_stock_test` mounts stock `mke2fs` images (1 KiB and 4 KiB blocks,
  default features) through the same tool in `normal` mode and checks the
  output with `e2fsck -fn`, `dumpe2fs` and `debugfs`. It also runs 16 MiB
  fixtures made with `-O quota`, `-O project` and `-O verity`, verifies the
  feature survives on the output, and checks mounted writes and `i_projid`
  preservation. Quota usage is reconciled at unmount, so the quota images are
  fsck-clean without a pre-reconcile drift warning.
- `ext4_quota_test` reads and rebuilds v2 user, group and project quota files
  directly, then mounts a `-O quota,project` image through the VFS, writes,
  chowns, truncates and unlinks files, and requires an fsck-clean output with
  no quota warnings plus an unchanged dump after `e2fsck -fy`. A
  crash/recover phase drops a mount without reconciliation, replays the
  journal on the next mount, and checks that recovery reconciliation leaves
  the image clean.
- `ext4_meta_bg_test` mounts 16 MiB (1 KiB blocks) and 64 MiB (4 KiB blocks)
  `mke2fs -O meta_bg,^resize_inode` images through the RW tool in `normal`
  mode. It asserts `dumpe2fs -h` reports `meta_bg` and a clean state, checks
  `e2fsck -fn` on the fixture and output, and reads `/result/persisted.txt`
  with `debugfs`. A sparse 1 TiB `-b 4096 -O meta_bg,^resize_inode` phase
  mounts through the sparse-image tool, writes and rereads
  `/bigdir/large.txt`, and checks the 8192-byte `debugfs` content and
  `e2fsck -fn` output; the image falls back to `${TMPDIR:-/tmp}` when the build
  filesystem cannot hold it.
- `ext4_big_test` creates a sparse 17 TiB `mke2fs` image, verifies with
  `dumpe2fs` that it has more than 2^32 blocks and the `64bit` feature,
  allocates/writes/frees blocks above 2^32 in the last group and in a
  `BLOCK_UNINIT` group, crosses into an `INODE_UNINIT` group, then mounts
  through the VFS and checks `/bigdir/large.txt` byte for byte. Both phases
  run under `e2fsck -fn`. The image lives on tmpfs when the build filesystem
  cannot hold a 17 TiB sparse file (ext4 caps it at 16 TiB).
- `ext4_legacy_test` mounts `mke2fs -t ext3` and `-t ext2` images (1 KiB blocks,
  128-byte inodes) through the same tool in `legacy-rw-read` mode, reads a
  200 KiB indirect-block file and compares it byte for byte, then unmounts
  with `e2fsck -fn` over both the fixture and the written image. A
  filetype-less phase reads `plain.txt` read-only. A bigalloc phase
  (`-b 4096 -O bigalloc -C 16384`) mounts read-write and reads the same
  200 KiB patterned file and `plain.txt`; a second run creates a 200 KiB
  patterned file (spanning clusters), appends 50 KiB, rereads the 250 KiB,
  truncates to 100 KiB and verifies the prefix, then exercises
  `mkdir`/create/read/unlink in a new directory. `e2fsck -fn` accepts every
  written image, `debugfs stat` shows a cluster-aligned extent and an
  `i_blocks` count of seven 16 KiB clusters, and the dumped 100 KiB file
  compares equal to the expected pattern. A verity phase writes
  `/verity.bin`, sets `EXT4_VERITY_FL` on the inode, and checks that `write`,
  `truncate` and `O_TRUNC` all return `-EPERM` while reads and `chmod` still
  succeed. A lazy `BLOCK_UNINIT` phase on a 192 MiB, three-group bigalloc
  image marks group 1 uninitialised, fills it across the group-0 boundary,
  and verifies the rebuilt bitmap, free counts and cleared flag with
  `e2fsck -fn` and `debugfs`.
  An `inline_data` phase (`-O inline_data`) creates a 30-byte
  inline file, a 100-byte inline file whose tail lives in `system.data`, a
  200-byte file that spills to normal blocks, and the inline directories
  `/inl` and `/dir`; `debugfs` checks the inline flag and value size, the tool
  reads all three files and both nested files and enumerates `/inl`. A second
  run mounts the result read-write: it overwrites the 100-byte file with 300
  patterned bytes, truncates the 30-byte file to zero and rewrites 10 patterned
  bytes, creates and rereads
  `/inl/new.txt` (de-inlining the directory), appends to `/block.txt` and
  unlinks `/dir/nested.txt`. `e2fsck -fn` accepts the written image, and
  `debugfs` proves the inline flags are gone, the sizes/content match, `/inl`
  lists both entries and the output differs from its input. A separate
  truncate-to-zero run must also leave an fsck-clean image with no inline flag.
  A final phase clears an ext4 inode's
  extents flag with `debugfs`, mounts read-write, reads the file and unlinks
  it, then checks the freed image with `e2fsck -fn` and `debugfs`.
- `ext4_ext3_rw_test` mounts a 32 MiB `mke2fs -t ext3 -b 1024 -I 128` image
  read-write. The tool writes 300 KiB, reads it back byte-exact, appends
  100 KiB, rereads 400 KiB, truncates to 100 KiB and verifies the prefix and
  size, then exercises mkdir/rename/link/symlink/unlink. The script dumps
  `/big.bin` with `debugfs` and `cmp`s it against the expected 100 KiB,
  asserts `Size: 102400`, `Block count: 202` and a single `(IND)` pointer with
  no `(DIND)` left after truncate, checks `/sub2` is gone, and runs
  `e2fsck -fn`. An ext2 (no journal) 16 MiB phase creates, writes 200 KiB,
  rereads and unlinks a file, then runs `e2fsck -fn`. A crash/recover phase
  reuses the journal tool hooks on an ext3 fixture: the crash image reports
  `needs_recovery`, the real VFS replay mounts it, and the recovered
  `/crash/keep.txt` matches the 8 KiB pattern with a clean `e2fsck -fn`.
- `ext4_orphan_test` builds an unlinked `/victim` fixture, plants it on the old
  orphan list and in the orphan file, then mounts read-write through the same
  tool and checks with `e2fsck -fn` and `dumpe2fs` that exactly one inode was
  freed and `orphan_present` is cleared.
- `ext4_indexed_test` builds an `e2fsck -D` HTree-indexed `/big` directory,
  renames it into `/other`, and inserts 200 files through the same tool in
  `indexed` mode. Before the run the script reads `debugfs htree` and samples
  one name from every distinct leaf; the tool reopens those names after all
  insertions and asserts `/other/big/does-not-exist` is not found. A second
  1 KiB fixture with 700 long names starts at `Indirect levels: 1`. The script
  checks with `e2fsck -fn` (pass 5), `debugfs htree`/`stat` that the index
  flag is still set, the reported count and depth are plausible, every
  original and new name is listed, every new file's content matches, and the
  rename across parents survived. A final `indexed-unlink` pass removes
  entries from the indexed directory, reopens the survivors and neighbouring
  names, and verifies with `e2fsck -fn` and `debugfs` that only the removed
  names are gone. An `indexed-rename` pass against that output renames a root
  file into `/other/big`, replaces an indexed entry by renaming over it, moves
  a populated directory into the indexed parent and checks its `..` through
  `directory::parent_inode`, resolves the moved directory with `node_path`,
  rejects an unlinked inode with `node_path`, and renames an open directory
  before asserting `directory_path`/`node_path` report the new name. A
  same-parent pass replaces an empty directory and requires the shared parent
  to drop from four links to three with one subdirectory left; `e2fsck -fn`,
  `debugfs` content checks and the HTree depth/version checks run again.
- `ext4_qemu_module_load` boots `astiakrn_module_runtime` with `ext4.km` in
  `mod/` and checks the serial log.
