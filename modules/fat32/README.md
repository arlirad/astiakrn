# FAT32 module (`fat.km`)

A loadable FAT32 filesystem for Astia: the FAT variant an EFI System
Partition uses. The module owns the on-disk layer (`volume.cpp`), the name
space (`directory.cpp`), the VFS adapter (`mount.cpp`) and the data file
object (`file.cpp`), and registers one `astia::fat::filesystem` factory with
the kernel filesystem registry from `module_main.cpp`.

## Contract

- `module_main()` calls `astia::fat::register_filesystem()`, which registers a
  static `fs::filesystem` instance through `fs::register_type()`. It logs
  `fat: ready` on success and returns `enone`.
- The filesystem factory accepts a block-device source path. `initialize()`
  opens it read-write, retrying read-only, validates the BPB, and mounts the
  root directory. A source that cannot be opened read-write still mounts
  read-only instead of failing.
- Unloading unregisters the type; a live mount keeps the module resident.
- The BPB shape selects the family: a zero fixed root entry count, a zero
  16-bit FAT size and a nonzero 32-bit FAT size is FAT32; a nonzero 16-bit
  FAT size is FAT12 or FAT16, distinguished by the cluster count exactly as
  the Microsoft specification defines it. All three mount, so a small ESP
  formatted as FAT16 works. Bytes per sector 512..4096, a power-of-two
  cluster size up to 64 KiB, 1..4 FATs and the volume size fitting the
  device are validated before any I/O.
- When the primary boot sector is unusable the geometry is recovered from
  the backup boot sector (its BPB pointer, or sector 6), so a damaged sector
  zero does not lose the ESP.
- The FAT12/16 root directory is the fixed area between the FATs and the
  data region; it is enumerated normally but cannot grow. New entries there
  fail with `-ENOSPC` once it is full.

## Operations

Read: directory enumeration of 8.3 and long (VFAT) names, file data, and
metadata. Write: create, write and truncate files, mkdir, rmdir, unlink and
rename, through the kernel VFS `fs::mount` interface.

- Both FAT copies are updated unless `BPB_ExtFlags` disables mirroring; then
  only the active FAT is written, as the specification requires.
- Clusters are allocated from the FAT itself and the FSInfo free count and
  next-free hint are kept in memory and written on `sync()`/unmount. An
  invalid FSInfo is advisory only: the counts stay unknown and are not
  trusted, never preventing a mount.
- Long file names are read and written (UTF-16 on disk, UTF-8 in the VFS),
  including surrogate pairs; short aliases are generated `NAME~N.EXT` and
  collisions are probed against the directory.
- Directories grow by appending clusters when no free slot run exists.
- `rename` moves the entry (and rewrites `..` for a moved directory), and
  replaces an existing target of the same kind, refusing a non-empty
  directory, a root target, and moving a directory into its own subtree.
- Timestamps are FAT local-time fields interpreted as UTC, with the
  documented 2-second write granularity. `touch`/`utimensat` set the write
  time from mtime, the access date from atime, and the creation fields from
  ctime (FAT has no separate change time).

## Async model

Block I/O is coroutine-based. `volume` exposes coroutine read/write paths
(`read_bytes_async`/`write_bytes_async`) that `co_await` the device seam;
file data paths await them directly and never hold a lock across an await.
The mount uses a `core::mutex` for the whole name-space operation, acquired
with `co_await`, so a second operation suspends instead of spinning.

The VFS metadata ABI also has synchronous entry points (`open_sync`,
`read_directory_sync`, `mkdir_sync`, `unlink_sync`, `rename_sync` and the
`node_*` metadata queries). They drive the coroutine with a bounded service
pump that calls the source device's `service_ready()` and resumes the task
only when that completion fires.

## Limits

- No symbolic links, hard links, FIFOs, sockets or owners: FAT has none.
  `symlink`/`link`/`mkfifo` report `-ENOSYS`; `chown` succeeds as a no-op.
- `chmod` maps the owner-write bit onto the FAT read-only attribute; other
  permission bits have no on-disk representation.
- There is no journal. Rename publishes the new entry before removing the
  old one, so a crash can leave a duplicate name for `fsck.fat` to settle.
- `unlink` defers the chain free while a descriptor still holds it: the
  directory entry is removed, the chain stays allocated, reads keep working
  through the open handle, and the last close queues it for release at the
  next mount operation or unmount. The table is bounded to 64 open chains.
- Shrinking a file publishes the new size before cutting the FAT, and
  unlinking removes the entry before freeing, so a crash leaves reclaimable
  clusters rather than a directory entry pointing at freed blocks. There is
  still no journal: a crash can require `fsck.fat`, which the test suite
  runs on the written images.
- The FAT entry neighbours and the FAT32 high nibble are preserved on write.
  Cluster chains are walked with a cycle guard and a count bound.

## Tests

- `fat_unit` (host) formats in-memory FAT32, FAT16 and FAT12 images, then
  exercises BPB validation (all three families, undersized images), FAT
  reads, cluster allocation/free, short and long-name lookup, enumeration
  with and without LFN records, directory growth, the fixed FAT12/16 root,
  `"."`/`".."` initialization and removal, backup-boot recovery, timestamp
  round-trips, and a parking device: a request suspends the coroutine and is
  resumed only from `service()`, proving the async path really parks instead
  of blocking.
- `astia_fat_vfs_test` (host) mounts through the kernel VFS and exercises
  read/stat/readdir lifetime, async mount, create/write/rename/remove,
  mkdir/rmdir, timestamp updates, unlink-while-open, backup-boot recovery, a
  FAT16 mount with a fixed root, and broken-boot rejection.
- `fat_vfs_fsck`/`fat_vfs_fsck16` run the VFS tool, dump the FAT32 and FAT16
  images it wrote, and require `fsck.fat -n` to report them clean.
