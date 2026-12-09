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
- The BPB must be the FAT32 shape: zero fixed root entries, a zero 16-bit FAT
  size and a 32-bit FAT size. FAT12/FAT16 volumes are rejected (an ESP
  smaller than ~33 MiB formatted as FAT16 is not mounted). Bytes per sector
  512..4096, a power-of-two cluster size up to 64 KiB, 1..4 FATs and the
  volume size fitting the device are validated before any I/O.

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
  documented 2-second write granularity.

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
- There is no journal. A crash between a directory update and a chain update
  can need `fsck.fat`; the module writes the entry before freeing data and the
  new entry before removing the old one on rename.
- `unlink` frees the chain immediately. An open descriptor to the removed file
  must not be used afterwards; POSIX deferred-free needs an orphan table the
  FAT format does not provide (documented limitation, not a crash).
- The FAT entry high nibble is preserved on write. Cluster chains are walked
  with a cycle guard and a count bound.

## Tests

- `fat_unit` (host) formats an in-memory FAT32 image, then exercises BPB
  validation (including FAT16-shaped and undersized images), FAT reads,
  cluster allocation/free, short and long-name lookup, enumeration with and
  without LFN records, directory growth, `"."`/`".."` initialization and
  removal, timestamp round-trips, and a parking device: a request suspends the
  coroutine and is resumed only from `service()`, proving the async path
  really parks instead of blocking.
