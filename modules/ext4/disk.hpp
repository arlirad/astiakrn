#pragma once

#include <astia/core/cancellation.hpp>
#include <astia/core/endian.hpp>
#include <astia/core/task.hpp>
#include <astia/optional.hpp>

#include "reader.hpp"

namespace astia::ext4 {
    class journal;
    class volume;

    struct journal_hooks {
        void* context                                         = nullptr;
        bool (*active)(const void*)                           = nullptr;
        bool (*crashed)(const void*)                          = nullptr;
        bool (*stage)(void*, volume&, u64, const void*)       = nullptr;
        bool (*has_staged)(const void*, u64)                  = nullptr;
        bool (*read_staged)(const void*, volume&, u64, void*) = nullptr;
        bool (*commit)(void*, volume&)                        = nullptr;
        bool (*abort)(void*, volume&)                         = nullptr;
    };

    inline constexpr u16 super_magic = 0xEF53;

    inline constexpr u32 compat_has_journal      = 0x0004;
    inline constexpr u32 compat_dir_index        = 0x0020;
    inline constexpr u32 compat_sparse_super2    = 0x0200;
    inline constexpr u32 compat_orphan_file      = 0x1000;
    inline constexpr u32 incompat_filetype       = 0x0002;
    inline constexpr u32 incompat_recover        = 0x0004;
    inline constexpr u32 incompat_journal_device = 0x0008;
    inline constexpr u32 incompat_meta_bg        = 0x0010;
    inline constexpr u32 incompat_mmp            = 0x0100;
    inline constexpr u32 incompat_extents        = 0x0040;
    inline constexpr u32 incompat_64bit          = 0x0080;
    inline constexpr u32 incompat_flex_bg        = 0x0200;
    inline constexpr u32 incompat_csum_seed      = 0x2000;
    inline constexpr u32 incompat_largedir       = 0x4000;
    inline constexpr u32 incompat_inline_data    = 0x8000;
    inline constexpr u32 ro_sparse_super         = 0x0001;
    inline constexpr u32 ro_large_file           = 0x0002;
    inline constexpr u32 ro_huge_file            = 0x0008;
    inline constexpr u32 ro_gdt_csum             = 0x0010;
    inline constexpr u32 ro_dir_nlink            = 0x0020;
    inline constexpr u32 ro_extra_isize          = 0x0040;
    inline constexpr u32 ro_quota                = 0x0100;
    inline constexpr u32 ro_bigalloc             = 0x0200;
    inline constexpr u32 ro_metadata_csum        = 0x0400;
    inline constexpr u32 ro_readonly             = 0x1000;
    inline constexpr u32 ro_project              = 0x2000;
    inline constexpr u32 ro_verity               = 0x8000;
    inline constexpr u32 ro_orphan_present       = 0x10000;

    inline constexpr u32 orphan_file_magic = 0x0B10CA04;

    inline constexpr u32 mmp_magic            = 0x004D4D50;
    inline constexpr u32 mmp_seq_clean        = 0xFF4D4D50;
    inline constexpr u32 mmp_seq_fsck         = 0xE24D4D50;
    inline constexpr u32 mmp_sequence_limit   = 0xE24D4D50;
    inline constexpr u32 mmp_checksum_offset  = 0x3FC;
    inline constexpr u32 mmp_nodename_offset  = 0x010;
    inline constexpr u32 mmp_bdevname_offset  = 0x050;
    inline constexpr u32 mmp_interval_offset  = 0x070;
    inline constexpr u32 mmp_nodename_size    = 64;
    inline constexpr u32 mmp_bdevname_size    = 32;
    inline constexpr u16 mmp_default_interval = 5;

    inline constexpr u32 inode_extents      = 0x00080000;
    inline constexpr u32 inode_verity       = 0x00100000;
    inline constexpr u32 inode_index        = 0x00001000;
    inline constexpr u32 inode_inline_data  = 0x10000000;
    inline constexpr u32 inode_immutable    = 0x00000010;
    inline constexpr u32 inode_flag_deleted = 0x00000004;

    inline constexpr u16 extent_magic = 0xF30A;

    inline constexpr u8 dirent_unknown   = 0;
    inline constexpr u8 dirent_regular   = 1;
    inline constexpr u8 dirent_directory = 2;
    inline constexpr u8 dirent_character = 3;
    inline constexpr u8 dirent_block     = 4;
    inline constexpr u8 dirent_fifo      = 5;
    inline constexpr u8 dirent_socket    = 6;
    inline constexpr u8 dirent_symlink   = 7;

    inline constexpr u16 group_flag_inode_uninit = 0x0001;
    inline constexpr u16 group_flag_block_uninit = 0x0002;
    inline constexpr u16 group_flag_inode_zeroed = 0x0004;

    inline constexpr u32 sector_size_min = 512;
    inline constexpr u32 sector_size_max = 4096;

    inline u16 load16(const void* source) {
        return core::le<u16>::load(source);
    }

    inline u32 load32(const void* source) {
        return core::le<u32>::load(source);
    }

    inline u64 load64(const void* source) {
        return core::le<u64>::load(source);
    }

    inline void store16(void* destination, u16 value) {
        const core::le<u16> encoded(value);

        encoded.store(destination);
    }

    inline void store32(void* destination, u32 value) {
        const core::le<u32> encoded(value);

        encoded.store(destination);
    }

    inline void store64(void* destination, u64 value) {
        const core::le<u64> encoded(value);

        encoded.store(destination);
    }

    u32 crc32c(u32 seed, const void* data, usz length);

    u32 orphan_block_checksum(u32 seed, u32 inode_number, u32 generation, u64 physical,
                              const void* block, u32 block_size);

    /// CRC32C over the MMP block up to (not including) its checksum field.
    u32 mmp_block_checksum(u32 seed, const void* block);

    /// Fill a zeroed MMP block with `sequence`, `time`, the fixed node and
    /// device names, and the check interval.  The checksum is written only for
    /// a metadata_csum filesystem.
    void mmp_encode(void* block, u32 block_size, u32 sequence, u64 time, u16 interval,
                    const char* nodename, const char* bdevname, u32 seed,
                    bool metadata_csum);

    /// True when the block has the MMP magic and, on a metadata_csum
    /// filesystem, a matching checksum.
    bool mmp_valid(const void* block, u32 block_size, u32 seed, bool metadata_csum);

    /// True when `sequence`/`time` look like a writer that is still mounted.
    bool mmp_writer_active(u32 sequence, u64 time, u16 interval, u64 now, bool have_now);

    using io_read_fn  = core::task<i64> (*)(void* context, void* buffer, u32 length,
                                           u64 offset, core::cltoken token);
    using io_write_fn = core::task<i64> (*)(void* context, const void* buffer, u32 length,
                                            u64 offset, core::cltoken token);

    /// One buffer of a scatter request.  `offset` is the device offset of
    /// `buffer`, so entries are independent and may be submitted together.
    struct io_scatter {
        void* buffer;
        u32   length;
        u64   offset;
    };

    using io_read_batch_fn = core::task<i64> (*)(void* context, const io_scatter* entries,
                                                 u32 count, core::cltoken token);
    using io_write_batch_fn = core::task<i64> (*)(void*             context,
                                                  const io_scatter* entries, u32 count,
                                                  core::cltoken token);

    struct device_io {
        io_read_fn  read;
        io_write_fn write;
        void (*service)(void* context);
        void* context;
        u64   size;
        u32   sector_size;
        /// Optional scatter operations.  A device that provides them lets
        /// independent metadata blocks reach the hardware together instead
        /// of one round trip at a time; callers fall back to read/write.
        io_read_batch_fn  read_batch  = nullptr;
        io_write_batch_fn write_batch = nullptr;
        /// Largest transfer the backing device accepts; 0 means one block.
        u32 max_transfer = 0;
    };

    class superblock {
        public:
        bool parse(const u8* bytes);
        void compute_checksum();
        bool verify_checksum() const;
        void store(u8* output) const;

        u32       inodes_count() const;
        void      set_inodes_count(u32 value);
        u64       blocks_count() const;
        void      set_blocks_count(u64 value);
        u64       free_blocks_count() const;
        void      set_free_blocks_count(u64 value);
        u32       free_inodes_count() const;
        void      set_free_inodes_count(u32 value);
        u32       first_data_block() const;
        void      set_first_data_block(u32 value);
        u32       log_block_size() const;
        void      set_log_block_size(u32 value);
        u32       log_cluster_size() const;
        void      set_log_cluster_size(u32 value);
        u32       blocks_per_group() const;
        void      set_blocks_per_group(u32 value);
        u32       clusters_per_group() const;
        void      set_clusters_per_group(u32 value);
        u32       inodes_per_group() const;
        void      set_inodes_per_group(u32 value);
        u32       mtime() const;
        void      set_mtime(u32 value);
        u32       wtime() const;
        void      set_wtime(u32 value);
        u16       mnt_count() const;
        void      set_mnt_count(u16 value);
        u16       max_mnt_count() const;
        void      set_max_mnt_count(u16 value);
        u16       magic() const;
        void      set_magic(u16 value);
        u16       state() const;
        void      set_state(u16 value);
        u16       errors() const;
        void      set_errors(u16 value);
        u32       lastcheck() const;
        void      set_lastcheck(u32 value);
        u32       checkinterval() const;
        void      set_checkinterval(u32 value);
        u32       rev_level() const;
        void      set_rev_level(u32 value);
        u32       first_ino() const;
        void      set_first_ino(u32 value);
        u16       inode_size() const;
        void      set_inode_size(u16 value);
        u16       block_group_nr() const;
        void      set_block_group_nr(u16 value);
        u32       feature_compat() const;
        void      set_feature_compat(u32 value);
        u32       feature_incompat() const;
        void      set_feature_incompat(u32 value);
        u32       feature_ro_compat() const;
        void      set_feature_ro_compat(u32 value);
        const u8* uuid() const;
        void      set_uuid(const u8* value);
        const u8* volume_name() const;
        void      set_volume_name(const u8* value);
        const u8* last_mounted() const;
        void      set_last_mounted(const u8* value);
        u32       journal_inum() const;
        void      set_journal_inum(u32 value);
        u32       journal_dev() const;
        void      set_journal_dev(u32 value);
        u32       last_orphan() const;
        void      set_last_orphan(u32 value);
        u32       orphan_file_inum() const;
        void      set_orphan_file_inum(u32 value);
        u32       user_quota_inum() const;
        u32       group_quota_inum() const;
        u32       project_quota_inum() const;
        const u8* journal_uuid() const;
        void      set_journal_uuid(const u8* value);
        u32       hash_seed(u32 index) const;
        void      set_hash_seed(u32 index, u32 value);
        u8        def_hash_version() const;
        void      set_def_hash_version(u8 value);
        u16       desc_size() const;
        void      set_desc_size(u16 value);
        u32       default_mount_opts() const;
        void      set_default_mount_opts(u32 value);
        u32       first_meta_bg() const;
        void      set_first_meta_bg(u32 value);
        u32       reserved_gdt_blocks() const;
        u32       backup_bgs(u32 index) const;
        u32       mkfs_time() const;
        void      set_mkfs_time(u32 value);
        u16       want_extra_isize() const;
        void      set_want_extra_isize(u16 value);
        u64       kbytes_written() const;
        void      set_kbytes_written(u64 value);
        void      add_kbytes_written(u64 amount);
        u32       flags() const;
        void      set_flags(u32 value);
        u8        checksum_type() const;
        void      set_checksum_type(u8 value);
        u32       checksum_seed() const;
        void      set_checksum_seed(u32 value);
        u32       checksum() const;
        void      set_checksum(u32 value);
        u16       mmp_update_interval() const;
        void      set_mmp_update_interval(u16 value);
        u64       mmp_block() const;
        void      set_mmp_block(u64 value);

        u8   raw[1024]{};
        bool valid = false;

        private:
        u16  get16(u32 offset) const;
        void set16(u32 offset, u16 value);
        u32  get32(u32 offset) const;
        void set32(u32 offset, u32 value);
        u64  get64(u32 offset) const;
        void set64(u32 offset, u64 value);
        void get_bytes(u32 offset, u8* destination, u32 length) const;
        void set_bytes(u32 offset, const u8* source, u32 length);
    };

    struct group_descriptor {
        bool parse(const u8* bytes);
        void compute_checksum(u32 group, u32 seed, u32 desc_size);
        bool verify_checksum(u32 group, u32 seed, u32 desc_size) const;

        static u32 block_bitmap_checksum(u32 seed, const void* bitmap, u32 bytes);
        static u32 inode_bitmap_checksum(u32 seed, const void* bitmap, u32 bytes);

        u64  block_bitmap() const;
        void set_block_bitmap(u64 value);
        u64  inode_bitmap() const;
        void set_inode_bitmap(u64 value);
        u64  inode_table() const;
        void set_inode_table(u64 value);
        u32  free_blocks_count() const;
        void set_free_blocks_count(u32 value);
        u32  free_inodes_count() const;
        void set_free_inodes_count(u32 value);
        u32  used_dirs_count() const;
        void set_used_dirs_count(u32 value);
        u16  flags() const;
        void set_flags(u16 value);
        u32  exclude_bitmap() const;
        void set_exclude_bitmap(u32 value);
        u16  block_bitmap_csum_lo() const;
        void set_block_bitmap_csum_lo(u16 value);
        u16  block_bitmap_csum_hi() const;
        void set_block_bitmap_csum_hi(u16 value);
        u16  inode_bitmap_csum_lo() const;
        void set_inode_bitmap_csum_lo(u16 value);
        u16  inode_bitmap_csum_hi() const;
        void set_inode_bitmap_csum_hi(u16 value);
        u16  itable_unused() const;
        void set_itable_unused(u16 value);
        u16  itable_unused_hi() const;
        void set_itable_unused_hi(u16 value);
        u16  checksum() const;
        void set_checksum(u16 value);

        u8 raw[64]{};

        private:
        u16  get16(u32 offset) const;
        void set16(u32 offset, u16 value);
        u32  get32(u32 offset) const;
        void set32(u32 offset, u32 value);
    };

    struct inode_time {
        u64 seconds     = 0;
        u32 nanoseconds = 0;
    };

    struct inode_record {
        bool           parse(const u8* bytes, u32 size, u32 inode_number);
        node_type_sync type() const;
        bool           is_directory() const;
        bool           is_regular() const;
        bool           is_inline() const;
        bool           inline_system_data(u32& offset, u32& size) const;
        u32            inline_parent() const;

        u64       logical_block_at(u32 index) const;
        bool      set_block_pointer(u32 index, u64 block);
        u8*       block_area();
        const u8* block_area() const;
        /// Zero the 60 inline/block area and write an empty extent root.
        void init_extent_root();

        void compute_checksum(u32 seed);
        bool verify_checksum(u32 seed) const;
        u32  checksum() const;

        u16        mode() const;
        void       set_mode(u16 value);
        u32        uid() const;
        void       set_uid(u32 value);
        u32        gid() const;
        void       set_gid(u32 value);
        u64        size() const;
        void       set_size(u64 value);
        u32        atime() const;
        void       set_atime(u32 value);
        u32        ctime() const;
        void       set_ctime(u32 value);
        u32        mtime() const;
        void       set_mtime(u32 value);
        u32        dtime() const;
        void       set_dtime(u32 value);
        u32        atime_extra() const;
        void       set_atime_extra(u32 value);
        u32        ctime_extra() const;
        void       set_ctime_extra(u32 value);
        u32        mtime_extra() const;
        void       set_mtime_extra(u32 value);
        u32        crtime() const;
        void       set_crtime(u32 value);
        u32        crtime_extra() const;
        void       set_crtime_extra(u32 value);
        inode_time atime_time() const;
        inode_time ctime_time() const;
        inode_time mtime_time() const;
        inode_time crtime_time() const;
        bool       set_atime_time(u64 seconds, u32 nanoseconds);
        bool       set_ctime_time(u64 seconds, u32 nanoseconds);
        bool       set_mtime_time(u64 seconds, u32 nanoseconds);
        bool       set_crtime_time(u64 seconds, u32 nanoseconds);
        u16        links_count() const;
        void       set_links_count(u16 value);
        u64        blocks() const;
        void       set_blocks(u64 value);
        u32        flags() const;
        void       set_flags(u32 value);
        u32        osd1() const;
        void       set_osd1(u32 value);
        u32        generation() const;
        void       set_generation(u32 value);
        u64        file_acl() const;
        void       set_file_acl(u64 value);
        u16        extra_isize() const;
        void       set_extra_isize(u16 value);
        u32        projid() const;
        void       set_projid(u32 value);
        u16        checksum_lo() const;
        void       set_checksum_lo(u16 value);
        u16        checksum_hi() const;
        void       set_checksum_hi(u16 value);

        u32 number     = 0;
        u32 inode_size = 0;
        u8  raw[512]{};

        private:
        u16        get16(u32 offset) const;
        void       set16(u32 offset, u16 value);
        u32        get32(u32 offset) const;
        void       set32(u32 offset, u32 value);
        bool       time_extra_fits(u32 offset) const;
        inode_time read_time(u32 seconds_offset, u32 extra_offset) const;
        bool       write_time(u32 seconds_offset, u32 extra_offset, u64 seconds,
                              u32 nanoseconds);
        u32        checksum_value(u32 seed) const;
        bool       has_checksum_hi() const;
    };

    /// State for the ext4 multi-mount protection block.  MMP is owned by the
    /// kernel's mount, not by a journal transaction: acquisition, activity
    /// refresh and the clean release all write the home block directly.
    class multi_mount_protection {
        public:
        using clock_fn = bool (*)(u64& seconds, u64& nanoseconds);

        void set_clock(clock_fn clock) {
            _clock = clock;
        }

        bool acquire(volume& target);
        bool release(volume& target);
        bool refresh(volume& target);

        bool acquired() const {
            return _acquired;
        }

        private:
        bool write(volume& target, u32 sequence, u64 time);
        bool now(u64& seconds) const;

        clock_fn _clock      = nullptr;
        bool     _acquired   = false;
        u32      _sequence   = 0;
        u64      _last_write = 0;
        u16      _interval   = mmp_default_interval;
    };

    class volume {
        public:
        volume();
        ~volume();
        volume(const volume&)            = delete;
        volume& operator=(const volume&) = delete;

        bool             open(const device_io& io, bool writable);
        core::task<bool> open_async(const device_io& io, bool writable,
                                    core::cltoken token = {});
        bool             reset_io(const device_io& io);
        bool             validate_superblock(bool writable);

        bool writable() const {
            return _writable;
        }

        bool failed() const {
            return _failed;
        }

        /// Fail-stop the mount after an unrecoverable write-path failure.
        /// Reads stay available; every later write and sync is refused.
        void mark_failed() {
            _failed = true;
        }

        bool dirty() const {
            return _dirty;
        }

        u32  block_size() const;
        u64  blocks_count() const;
        u32  inodes_count() const;
        u32  inode_size() const;
        u32  blocks_per_group() const;
        u32  inodes_per_group() const;
        u32  group_count() const;
        u32  desc_size() const;
        u32  first_data_block() const;
        u32  features() const;
        u32  feature_compat() const;
        u32  feature_incompat() const;
        u32  feature_ro_compat() const;
        u32  checksum_seed() const;
        bool metadata_csum() const;

        bool has_journal() const;
        bool has_bigalloc() const;
        bool has_inline_data() const;
        bool has_meta_bg() const;
        u32  first_meta_bg() const;
        bool has_backup_super(u32 group) const;
        u32  cluster_ratio() const;
        /// Blocks covered by one allocation unit: one cluster on a bigalloc
        /// volume, otherwise one block.
        u32       allocation_unit() const;
        u32       journal_inum() const;
        const u8* journal_uuid() const;
        bool      journal_clean() const;
        bool      has_extents_feature() const;
        bool      has_filetype_feature() const;
        bool      has_mmp() const;
        u64       mmp_block() const;

        /// Acquire, refresh and release the multi-mount protection block.
        /// Acquisition refuses a foreign active writer or a corrupt block.
        /// The clock is supplied by the mount so the on-disk layer has no VFS
        /// dependency; a null clock means "no realtime source".
        bool acquire_mmp(multi_mount_protection::clock_fn clock);
        bool refresh_mmp();
        bool release_mmp();
        void set_mmp_clock(multi_mount_protection::clock_fn clock);

        bool mmp_acquired() const {
            return _mmp.acquired();
        }

        bool orphan_present() const;

        bool read_bytes(u64 offset, void* buffer, usz length);
        bool write_bytes(u64 offset, const void* buffer, usz length);

        /// Coroutine form of the sector-aware read and read-modify-write
        /// paths.  Synchronous VFS entry points use the wrappers above, which
        /// drive these tasks with the seam's service pump; the token reaches
        /// the source device request so a cancel is observed at the device.
        core::task<bool> read_bytes_async(u64 offset, void* buffer, usz length,
                                          core::cltoken token = {});
        core::task<bool> write_bytes_async(u64 offset, const void* buffer, usz length,
                                           core::cltoken token = {});

        bool read_block(u64 block, void* output);
        bool write_block(u64 block, const void* input);
        bool read_home_block(u64 block, void* output);
        bool read_home_block_uncached(u64 block, void* output);
        bool write_home_block(u64 block, const void* input);
        bool write_data_block(u64 block, const void* input);
        /// Account one filesystem block written to its home location in
        /// `s_kbytes_written`, saturating at the field width.
        void count_written_block();

        void attach_journal(journal* value);

        void set_writeback(bool enabled) {
            _writeback = enabled;
        }

        /// While deferred, a journal write that cannot fit in the current
        /// transaction fails instead of auto-committing.  A namespace
        /// operation holds this so its metadata changes commit together or
        /// are aborted with the transaction.  A mount without a journal
        /// ignores it.
        void set_deferred_auto_commit(bool deferred);

        journal* attached_journal() const {
            return _journal;
        }

        bool journaling() const;
        bool commit();
        bool abort_transaction();

        /// Finish the current operation while keeping a journal transaction
        /// open for later coalesced commit.  Operations that stage metadata
        /// open a savepoint automatically; failure aborts only that savepoint.
        void finish_operation();

        /// True when the caller must commit now: there is no active journal
        /// transaction, or the accumulated transaction is nearing capacity.
        bool should_commit_after_operation() const;

        bool read_group(u32 group, group_descriptor& result);
        bool write_group(u32 group, group_descriptor& value);

        bool read_inode(u32 number, inode_record& result, bool verify = true);
        bool write_inode(inode_record& value);

        /// Coroutine forms of the metadata reads.  A storage-backed VFS
        /// operation awaits these instead of driving the service pump from
        /// the synchronous wrappers.
        core::task<bool> read_block_async(u64 block, void* output,
                                          core::cltoken token = {});
        core::task<bool> read_home_block_async(u64 block, void* output,
                                               core::cltoken token = {});
        core::task<bool> read_home_block_uncached_async(u64 block, void* output,
                                                        core::cltoken token = {});
        core::task<bool> read_group_async(u32 group, group_descriptor& result,
                                          core::cltoken token = {});
        core::task<bool> read_inode_async(u32 number, inode_record& result,
                                          bool verify = true, core::cltoken token = {});

        /// Batched block reads and home-location writes: `count` blocks into
        /// (or from) one contiguous `count * block_size()` buffer.  A device
        /// that provides batch callbacks gets every entry submitted before
        /// the first completion is awaited; otherwise the blocks run one at
        /// a time.
        core::task<bool> read_blocks_async(const u64* blocks, u8* output, u32 count,
                                           core::cltoken token = {});
        core::task<bool> write_home_blocks_async(const u64* blocks, const u8* input,
                                                 u32 count, core::cltoken token = {});
        bool             read_blocks(const u64* blocks, u8* output, u32 count);
        bool             write_home_blocks(const u64* blocks, const u8* input, u32 count);

        core::task<bool> write_home_block_async(u64 block, const void* input,
                                                core::cltoken token = {});
        core::task<bool> write_superblock_home_async(core::cltoken token = {});
        core::task<bool> write_block_async(u64 block, const void* input,
                                           core::cltoken token = {});
        core::task<bool> write_group_async(u32 group, group_descriptor& value,
                                           core::cltoken token = {});
        core::task<bool> write_inode_async(inode_record& value, core::cltoken token = {});

        core::task<bool> write_superblock_async(core::cltoken token = {});
        core::task<bool> commit_async(core::cltoken token = {});
        core::task<bool> abort_transaction_async(core::cltoken token = {});

        bool             read_superblock();
        core::task<bool> read_superblock_async(core::cltoken token = {});
        bool             write_superblock();
        bool             write_superblock_home();
        bool             sync();

        void mark_superblock_dirty();
        bool superblock_dirty() const;
        void restore_superblock(const superblock& value);

        superblock& sb() {
            return _sb;
        }

        const superblock& sb() const {
            return _sb;
        }

        void* reader_context() {
            return this;
        }

        static bool read_thunk(void* context, u64 offset, void* buffer, usz length);
        static bool write_thunk(void* context, u64 offset, const void* buffer,
                                usz length);

        private:
        /// Drive a coroutine to completion by pumping the seam's parked
        /// completions in task context.  The VFS metadata ABI is synchronous,
        /// so open/create/unlink/stat/readdir complete their block I/O this
        /// way; coroutine entry points await directly.
        template <typename T>
        optional<T> run_io(core::task<T> task);

        struct block_cache_slot {
            u64  block;
            bool dirty;
            u8   data[4096];
        };

        static constexpr u32 block_cache_sets  = 256;
        static constexpr u32 block_cache_slots = block_cache_sets * 2;

        bool             cache_get(u64 block, void* output, u32 size) const;
        void             cache_put(u64 block, const void* input, u32 size);
        bool             cache_store_dirty(u64 block, const void* input, u32 size);
        void             cache_patch_full(u64 block, const void* input, u32 size);
        void             cache_patch_range(u64 offset, const void* input, usz length);
        void             cache_clear();
        bool             flush_dirty_cache();
        core::task<bool> cache_modify_async(u64 offset, const void* buffer, usz length,
                                            core::cltoken token);

        core::task<bool> read_sector_async(u64 aligned, u32 length, u8* scratch,
                                           core::cltoken token);
        bool             write_direct_bytes(u64 offset, const void* buffer, usz length);
        core::task<bool> write_direct_bytes_async(u64 offset, const void* buffer,
                                                  usz length, core::cltoken token);
        bool             write_superblock_impl(bool direct);
        bool             valid_sector_size(u32 size) const;
        u64              descriptor_block(u32 group) const;
        u32              descriptor_offset(u32 group) const;

        device_io              _io{};
        block_cache_slot*      _cache = nullptr;
        superblock             _sb{};
        multi_mount_protection _mmp{};
        journal*               _journal = nullptr;
        journal_hooks          _hooks{};
        bool                   _writable      = false;
        bool                   _writeback     = false;
        bool                   _dirty         = false;
        bool                   _failed        = false;
        bool                   _metadata_csum = false;
        u32                    _checksum_seed = 0;
        u32                    _group_count   = 0;
    };
} // namespace astia::ext4
