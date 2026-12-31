#pragma once

#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/sem.hpp>
#include <astia/core/task.hpp>
#include <astia/error.hpp>
#include <astia/fs/filesystem.hpp>
#include <astia/fs/open_file.hpp>
#include <astia/mm/share.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/optional.hpp>

#include <type_traits>

#include <coroutine>

// FAT32 filesystem module (the FAT variant an EFI System Partition uses).
// The on-disk layer lives in volume.cpp, the name space in directory.cpp,
// the VFS adapter in mount.cpp and the data file object in file.cpp.

namespace astia::fat {
    inline constexpr u32 sector_size_min   = 512;
    inline constexpr u32 sector_size_max   = 4096;
    inline constexpr u32 max_cluster_bytes = 64 * 1024;
    inline constexpr u32 max_name_units    = 255;
    inline constexpr u32 dir_entry_bytes   = 32;
    inline constexpr u32 invalid_index     = ~u32{0};
    inline constexpr u64 invalid_offset    = ~u64{0};

    // FAT32 cluster values.  A slot keeps 28 significant bits; the top nibble
    // is reserved and must be preserved on write.
    inline constexpr u32 cluster_mask  = 0x0FFFFFFF;
    inline constexpr u32 cluster_free  = 0x00000000;
    inline constexpr u32 cluster_bad   = 0x0FFFFFF7;
    inline constexpr u32 cluster_eoc   = 0x0FFFFFFF;
    inline constexpr u32 eoc_min       = 0x0FFFFFF8;
    inline constexpr u32 unknown_count = 0xFFFFFFFF;

    inline constexpr u8 attr_read_only = 0x01;
    inline constexpr u8 attr_hidden    = 0x02;
    inline constexpr u8 attr_system    = 0x04;
    inline constexpr u8 attr_volume    = 0x08;
    inline constexpr u8 attr_directory = 0x10;
    inline constexpr u8 attr_archive   = 0x20;
    inline constexpr u8 attr_lfn       = 0x0F;

    inline constexpr u8  fsinfo_lead_signature   = 0x52;
    inline constexpr u8  fsinfo_struct_signature = 0x61;
    inline constexpr u8  fsinfo_trail_signature  = 0xAA;
    inline constexpr u32 fsinfo_lead_offset      = 0x000;
    inline constexpr u32 fsinfo_struct_offset    = 0x1E4;
    inline constexpr u32 fsinfo_free_offset      = 0x1E8;
    inline constexpr u32 fsinfo_next_offset      = 0x1EC;
    inline constexpr u32 fsinfo_trail_offset     = 0x1FC;
    inline constexpr u32 fsinfo_lead_magic       = 0x41615252;
    inline constexpr u32 fsinfo_struct_magic     = 0x61417272;
    inline constexpr u32 fsinfo_trail_magic      = 0xAA550000;

    inline constexpr u32 boot_sector_bytes     = 512;
    inline constexpr u32 boot_signature_offset = 510;
    inline constexpr u16 boot_signature_value  = 0xAA55;

    inline constexpr u16 bpb_bytes_per_sector_offset    = 0x0B;
    inline constexpr u16 bpb_sectors_per_cluster_offset = 0x0D;
    inline constexpr u16 bpb_reserved_sectors_offset    = 0x0E;
    inline constexpr u16 bpb_fat_count_offset           = 0x10;
    inline constexpr u16 bpb_root_entries_offset        = 0x11;
    inline constexpr u16 bpb_total16_offset             = 0x13;
    inline constexpr u16 bpb_media_offset               = 0x15;
    inline constexpr u16 bpb_fat16_offset               = 0x16;
    inline constexpr u16 bpb_total32_offset             = 0x20;
    inline constexpr u16 bpb_fat32_offset               = 0x24;
    inline constexpr u16 bpb_ext_flags_offset           = 0x28;
    inline constexpr u16 bpb_fs_version_offset          = 0x2A;
    inline constexpr u16 bpb_root_cluster_offset        = 0x2C;
    inline constexpr u16 bpb_fsinfo_offset              = 0x30;
    inline constexpr u16 bpb_backup_boot_offset         = 0x32;
    inline constexpr u16 bpb_volume_id_offset           = 0x43;
    inline constexpr u16 bpb_volume_label_offset        = 0x47;
    inline constexpr u16 bpb_fs_type_offset             = 0x52;

    inline constexpr u16 dirent_name_offset        = 0x00;
    inline constexpr u16 dirent_attr_offset        = 0x0B;
    inline constexpr u16 dirent_ntres_offset       = 0x0C;
    inline constexpr u16 dirent_crt_tenths_offset  = 0x0D;
    inline constexpr u16 dirent_crt_time_offset    = 0x0E;
    inline constexpr u16 dirent_crt_date_offset    = 0x10;
    inline constexpr u16 dirent_access_date_offset = 0x12;
    inline constexpr u16 dirent_cluster_hi_offset  = 0x14;
    inline constexpr u16 dirent_write_time_offset  = 0x16;
    inline constexpr u16 dirent_write_date_offset  = 0x18;
    inline constexpr u16 dirent_cluster_lo_offset  = 0x1A;
    inline constexpr u16 dirent_size_offset        = 0x1C;

    inline constexpr u8 dirent_deleted   = 0xE5;
    inline constexpr u8 dirent_end       = 0x00;
    inline constexpr u8 lfn_last_flag    = 0x40;
    inline constexpr u8 ntres_lower_base = 0x08;
    inline constexpr u8 ntres_lower_ext  = 0x10;

    /// Unwrap the awaited result of a module coroutine.  A disengaged result
    /// (a task that returned an error_t) maps to the operation's failure value:
    /// a negative errno for integer results, false for bool, and an empty
    /// object otherwise.  This keeps call sites identical to awaits of
    /// non-fallible coroutines while still propagating the reason.
    template <typename T>
    class checked_task {
        public:
        explicit checked_task(core::task<T> task)
            : _task(static_cast<core::task<T>&&>(task)) {}

        class awaiter {
            public:
            explicit awaiter(typename core::task<T>::awaiter inner)
                : _inner(static_cast<typename core::task<T>::awaiter&&>(inner)) {}

            bool await_ready() {
                return _inner.await_ready();
            }

            /// Preserve the parent link `promise_type::await_transform`
            /// normally installs for a direct `co_await task`: the resume
            /// queue uses it to keep a synchronously completing chain
            /// iterative instead of recursing one C++ frame per await.
            template <typename Promise>
            auto await_suspend(std::coroutine_handle<Promise> caller) {
                if constexpr (requires(Promise& promise) { promise.link; })
                    _inner.parent_link = &caller.promise().link;

                return _inner.await_suspend(caller);
            }

            T await_resume() {
                optional<T> result = _inner.await_resume();
                if (result)
                    return static_cast<T&&>(result.value);

                if constexpr (std::is_same_v<T, bool>)
                    return false;
                else if constexpr (std::is_integral_v<T>)
                    return static_cast<T>(error_errno(result.error));
                else
                    return T{};
            }

            private:
            typename core::task<T>::awaiter _inner;
        };

        awaiter operator co_await() && {
            return awaiter(static_cast<core::task<T>&&>(_task).operator co_await());
        }

        private:
        core::task<T> _task;
    };

    template <typename T>
    checked_task<T> checked(core::task<T> task) {
        return checked_task<T>(static_cast<core::task<T>&&>(task));
    }

    inline u16 load16(const void* source) {
        const auto* bytes = static_cast<const u8*>(source);

        return static_cast<u16>(bytes[0] | (static_cast<u16>(bytes[1]) << 8));
    }

    inline u32 load32(const void* source) {
        const auto* bytes = static_cast<const u8*>(source);

        return static_cast<u32>(bytes[0]) | (static_cast<u32>(bytes[1]) << 8) |
               (static_cast<u32>(bytes[2]) << 16) | (static_cast<u32>(bytes[3]) << 24);
    }

    inline void store16(void* destination, u16 value) {
        auto* bytes = static_cast<u8*>(destination);

        bytes[0] = static_cast<u8>(value);
        bytes[1] = static_cast<u8>(value >> 8);
    }

    inline void store32(void* destination, u32 value) {
        auto* bytes = static_cast<u8*>(destination);

        bytes[0] = static_cast<u8>(value);
        bytes[1] = static_cast<u8>(value >> 8);
        bytes[2] = static_cast<u8>(value >> 16);
        bytes[3] = static_cast<u8>(value >> 24);
    }

    /// Sector-aligned source used by the on-disk layer.  `read`/`write`
    /// address the raw block device; `service` drives pending device work for
    /// the synchronous adapters that cannot suspend.
    using io_read_fn  = core::task<i64> (*)(void* context, void* buffer, u32 length,
                                           u64 offset, core::cltoken token);
    using io_write_fn = core::task<i64> (*)(void* context, const void* buffer, u32 length,
                                            u64 offset, core::cltoken token);

    struct device_io {
        io_read_fn  read               = nullptr;
        io_write_fn write              = nullptr;
        void (*service)(void* context) = nullptr;
        void* context                  = nullptr;
        u64   size                     = 0;
        u32   sector_size              = 0;
        u32   max_transfer             = 0;
    };

    /// Validated BPB geometry plus the derived layout of one FAT32 volume.
    struct geometry {
        u32  bytes_per_sector    = 0;
        u32  sectors_per_cluster = 0;
        u32  reserved_sectors    = 0;
        u32  fat_count           = 0;
        u32  fat_sectors         = 0;
        u32  total_sectors       = 0;
        u32  root_cluster        = 0;
        u32  fsinfo_sector       = 0;
        u32  backup_boot_sector  = 0;
        u16  ext_flags           = 0;
        u16  fs_version          = 0;
        u32  media               = 0;
        u32  volume_id           = 0;
        char volume_label[12]{};
        u32  root_entries        = 0;
        u32  root_dir_sectors    = 0;
        u32  root_dir_start      = 0;
        u32  data_start_sector   = 0;
        u32  cluster_count       = 0;
        u32  cluster_bytes       = 0;
        u32  entries_per_cluster = 0;
        u32  active_fat          = 0;
        u32  fat_bits            = 32;
        bool mirror_fats         = true;
    };

    /// One name-space object as found on disk.  `dir_cluster`/`entry_index`
    /// locate the short directory entry; a directory is addressed by its
    /// first cluster instead (`entry_index == invalid_index`), because a
    /// directory can be renamed while a descriptor is open.
    struct node_record {
        u32  dir_cluster   = 0;
        u32  entry_index   = invalid_index;
        u32  start_cluster = 0;
        u32  size          = 0;
        u8   attributes    = 0;
        u8   create_tenths = 0;
        u16  create_time   = 0;
        u16  create_date   = 0;
        u16  access_date   = 0;
        u16  write_time    = 0;
        u16  write_date    = 0;
        bool valid         = false;

        bool is_directory() const {
            return (attributes & attr_directory) != 0;
        }

        bool is_volume() const {
            return (attributes & attr_volume) != 0;
        }

        bool read_only() const {
            return (attributes & attr_read_only) != 0;
        }

        /// Stable identity across renames: a directory is its first cluster,
        /// a non-directory is its containing directory plus entry slot.
        u64 identity() const {
            if (is_directory())
                return (static_cast<u64>(start_cluster) << 32) |
                       static_cast<u64>(invalid_index);

            return (static_cast<u64>(dir_cluster) << 32) | entry_index;
        }
    };

    bool parse_geometry(const u8* boot, u32 device_sector_size, u64 device_size,
                        geometry& out);

    inline u64 cluster_offset(const geometry& geo, u32 cluster) {
        return (static_cast<u64>(geo.data_start_sector) +
                static_cast<u64>(cluster - 2) * geo.sectors_per_cluster) *
               geo.bytes_per_sector;
    }

    inline bool valid_cluster(const geometry& geo, u32 cluster) {
        return cluster >= 2 && cluster < geo.cluster_count + 2;
    }

    inline u64 fat_entry_offset(const geometry& geo, u32 cluster) {
        return static_cast<u64>(geo.bytes_per_sector) * geo.reserved_sectors +
               static_cast<u64>(cluster) * 4;
    }

    inline u32 clusters_for(u64 bytes, u32 cluster_bytes) {
        if (bytes == 0 || cluster_bytes == 0)
            return 0;

        return static_cast<u32>((bytes + cluster_bytes - 1) / cluster_bytes);
    }

    /// Convert a FAT date/time pair to Unix seconds (UTC).  Returns zero for
    /// an impossible date, which callers treat as "no timestamp".
    u64 fat_timestamp(u16 date, u16 time, u8 tenths = 0);

    /// Convert Unix seconds to a FAT date/time pair, clamped to the
    /// representable range 1980..2107.
    void unix_timestamp(u64 seconds, u16& date, u16& time, u8& tenths);

    class volume {
        public:
        bool open(const device_io& io, bool writable);

        core::task<bool> open_async(const device_io& io, bool writable,
                                    core::cltoken token = {});

        bool writable() const {
            return _writable;
        }

        bool failed() const {
            return _failed;
        }

        /// True when the mount recovered the geometry from the backup boot
        /// sector because the primary one was unusable.
        bool used_backup_boot() const {
            return _used_backup;
        }

        void mark_failed() {
            _failed = true;
        }

        void service() const {
            if (_io.service != nullptr)
                _io.service(_io.context);
        }

        const geometry& geo() const {
            return _geo;
        }

        u32 cluster_bytes() const {
            return _geo.cluster_bytes;
        }

        u32 bytes_per_sector() const {
            return _geo.bytes_per_sector;
        }

        u32 cluster_count() const {
            return _geo.cluster_count;
        }

        u32 root_cluster() const {
            return _geo.root_cluster;
        }

        u32 fat_bits() const {
            return _geo.fat_bits;
        }

        bool is_fat32() const {
            return _geo.fat_bits == 32;
        }

        /// First valid FAT marker (end of chain).
        u32 eoc_min() const {
            return _geo.fat_bits == 12   ? 0xFF8u
                   : _geo.fat_bits == 16 ? 0xFFF8u
                                         : 0x0FFFFFF8u;
        }

        u32 eoc_value() const {
            return _geo.fat_bits == 12   ? 0xFFFu
                   : _geo.fat_bits == 16 ? 0xFFFFu
                                         : 0x0FFFFFFFu;
        }

        u32 bad_value() const {
            return _geo.fat_bits == 12   ? 0xFF7u
                   : _geo.fat_bits == 16 ? 0xFFF7u
                                         : 0x0FFFFFF7u;
        }

        /// Byte offset of the root directory (the fixed area for FAT12/16).
        u64 root_directory_offset() const {
            return _geo.fat_bits == 32
                       ? fat::cluster_offset(_geo, _geo.root_cluster)
                       : static_cast<u64>(_geo.root_dir_start) * _geo.bytes_per_sector;
        }

        u32 root_directory_bytes() const {
            return _geo.fat_bits == 32 ? _geo.bytes_per_sector
                                       : _geo.root_dir_sectors * _geo.bytes_per_sector;
        }

        bool valid_cluster(u32 cluster) const {
            return fat::valid_cluster(_geo, cluster);
        }

        u64 cluster_offset(u32 cluster) const {
            return fat::cluster_offset(_geo, cluster);
        }

        core::task<bool> read_bytes_async(u64 offset, void* buffer, usz length,
                                          core::cltoken token);
        core::task<bool> write_bytes_async(u64 offset, const void* buffer, usz length,
                                           core::cltoken token);

        bool read_bytes(u64 offset, void* buffer, usz length);
        bool write_bytes(u64 offset, const void* buffer, usz length);

        core::task<bool> read_fat_async(u32 cluster, u32& value, core::cltoken token);
        core::task<bool> write_fat_async(u32 cluster, u32 value, core::cltoken token);
        core::task<bool> next_cluster_async(u32 cluster, u32& next, core::cltoken token);
        core::task<bool> chain_cluster_async(u32 start, u32 ordinal, u32& out,
                                             core::cltoken token);

        core::task<bool> allocate_cluster_async(u32 hint, u32& out, core::cltoken token);

        /// Allocate up to `requested` contiguous free clusters and link them as
        /// one FAT chain. The data area is left untouched for the caller.
        core::task<bool> allocate_cluster_run_async(u32 hint, u32 requested, u32& first,
                                                    u32& count, core::cltoken token);
        core::task<bool> append_cluster_async(u32 tail, u32& out, core::cltoken token);
        core::task<bool> free_chain_async(u32 start, core::cltoken token);
        core::task<bool> zero_cluster_async(u32 cluster, core::cltoken token);

        bool sync();

        /// Drive a coroutine to completion for the synchronous ABI adapters.
        /// The device seam services parked requests while the task waits.
        template <typename T>
        optional<T> run_io(core::task<T> task) {
            constexpr u32 max_pumps = 50'000'000;

            if (!task.valid())
                return task.error() != error_t::enone ? optional<T>(task.error())
                                                      : optional<T>(error_t::eio);

            task.resume();

            u32 pumps = 0;

            while (!task.done() && pumps < max_pumps) {
                service();

                arch::cpu::relax();

                ++pumps;
            }

            if (!task.done()) {
                // A device that never completes is fatal to the caller.  Move
                // the suspended frame to a deliberate heap grave so the parked
                // request's completion handle stays valid.
                auto* grave =
                    new (std::nothrow) core::task<T>(static_cast<core::task<T>&&>(task));
                if (grave == nullptr)
                    __builtin_trap();

                return error_t::etimedout;
            }

            if (task.failed())
                return task.error();

            return *task.value();
        }

        core::task<bool> update_fsinfo_async(core::cltoken token);

        private:
        core::task<bool> read_sector_async(u64 aligned, u32 length, u8* scratch,
                                           core::cltoken token);
        core::task<bool> write_sector_async(u64 aligned, u32 length, const u8* source,
                                            core::cltoken token);
        core::task<bool> scan_free_async(u32 first, u32 last, u32& out,
                                         core::cltoken token);
        core::task<bool> scan_free_run_async(u32 first, u32 last, u32 max_run, u32& out,
                                             u32& count, core::cltoken token);
        core::task<bool> ensure_fat_cache_async(u64 offset, core::cltoken token);
        core::task<bool> write_fat_range_async(u32 first, u32 count, bool link,
                                               core::cltoken token);
        core::task<bool> read_fsinfo_async(core::cltoken token);

        device_io _io{};
        geometry  _geo{};
        bool      _writable         = false;
        bool      _failed           = false;
        bool      _used_backup      = false;
        bool      _fsinfo_valid     = false;
        bool      _fsinfo_dirty     = false;
        u32       _free_clusters    = unknown_count;
        u32       _next_free        = unknown_count;
        u64       _fat_cache_sector = ~u64{0};
        u8        _fat_cache[sector_size_max]{};
    };

    class mount;

    class file final : public fs::file,
                       public fs::readable,
                       public fs::writable,
                       public fs::truncatable,
                       public fs::syncable {
        public:
        file(mount* owner, const node_record& node) : _owner(owner), _node(node) {}

        ~file() override;

        static mm::shptr<file> create(mount* owner, const node_record& node);

        optional<fs::readable&>    as_readable() override;
        optional<fs::writable&>    as_writable() override;
        optional<fs::truncatable&> as_truncatable() override;
        optional<fs::syncable&>    as_syncable() override;

        core::task<i64> readv(span<const fs::buffer> buffers, u64 offset,
                              core::cltoken token, bool nonblock) override;
        core::task<i64> writev(span<const fs::buffer> buffers, u64 offset,
                               core::cltoken token, bool nonblock) override;
        core::task<i64> truncate(u64 length, core::cltoken token) override;
        core::task<i64> sync(core::cltoken token) override;

        long          size() const override;
        u32           block_size() const override;
        u64           inode() const override;
        u32           nlink() const override;
        fs::file_mode mode() const override;

        uid_t uid() const override {
            return uid_t(0);
        }

        gid_t gid() const override {
            return gid_t(0);
        }

        fs::file_timestamps timestamps() const override;
        u64                 mtime_sec() const override;
        u64                 mtime_nsec() const override;

        long chmod(fs::file_permissions permissions) override;
        long chown(uid_t owner, gid_t group) override;
        long touch(const fs::file_timestamps& times) override;

        core::task<long> chmod_async(fs::file_permissions permissions) override;
        core::task<long> chown_async(uid_t owner, gid_t group) override;
        core::task<long> touch_async(const fs::file_timestamps& times) override;

        private:
        long read_ready(void* buffer, u32 length, u64 offset) override;
        long write_ready(const void* buffer, u32 length, u64 offset) override;

        mount*      _owner;
        node_record _node;
    };

    class mount final : public fs::mount {
        public:
        explicit mount(const char* source);
        ~mount() override;

        bool             initialize();
        core::task<bool> initialize_async();

        bool read_only() const override {
            return !_writable;
        }

        void service_io() override;

        core::task<mm::shptr<fs::open_file>> open(const char* path, u32 flags,
                                                  long*         error = nullptr,
                                                  core::cltoken token = {}) override;
        core::task<mm::shptr<fs::open_file>>
        open_verified(const char* path, u32 flags, u64 inode, long* error = nullptr,
                      core::cltoken token = {}) override;
        core::task<mm::shptr<fs::open_file>>
        open_creating(const char* path, u32 flags,
                      const fs::creation_attributes& attributes, long* error = nullptr,
                      core::cltoken token = {}) override;
        core::task<mm::shptr<fs::open_file>>
        open_creating_verified(const char* path, u32 flags, u64 inode,
                               const fs::creation_attributes& attributes,
                               long* error = nullptr, core::cltoken token = {}) override;

        mm::shptr<fs::open_file> open_sync(const char* path, u32 flags,
                                           long* error = nullptr) override;

        core::task<long> read_directory(const char* path, u64 index, char* name,
                                        u32 capacity, fs::file_type* type, u64* inode,
                                        core::cltoken token = {}) override;
        core::task<long> read_directory_node(u64 inode, u64 index, char* name,
                                             u32 capacity, fs::file_type* type,
                                             u64*          out_inode,
                                             core::cltoken token = {}) override;
        long read_directory_sync(const char* path, u64 index, char* name, u32 capacity,
                                 fs::file_type* type, u64* inode) override;

        core::task<fs::file_type> node_type(const char*   path,
                                            core::cltoken token = {}) const override;
        core::task<long>          node_info(const char* path, fs::node_metadata& info,
                                            core::cltoken token = {}) const override;
        core::task<long> read_symlink(const char* path, char* buffer, u32 capacity,
                                      core::cltoken token = {}) const override;

        fs::file_mode node_mode(const char* path) const override;
        u64           node_inode(const char* path) const override;
        long          node_path(u64 inode, char* buffer, u32 capacity) const override;
        uid_t         node_uid(const char* path) const override;
        gid_t         node_gid(const char* path) const override;
        fs::file_timestamps node_timestamps(const char* path) const override;

        core::task<long> mkdir(const char*                    path,
                               const fs::creation_attributes& attributes,
                               core::cltoken                  token = {}) override;
        long             mkdir_sync(const char*                    path,
                                    const fs::creation_attributes& attributes) override;

        core::task<long> unlink(const char* path, bool directory,
                                core::cltoken token = {}) override;
        core::task<long> unlink_verified(const char* path, bool directory, u64 inode,
                                         core::cltoken token = {}) override;
        long             unlink_sync(const char* path, bool directory) override;

        core::task<long> rename(const char* old_path, const char* new_path,
                                core::cltoken token = {}) override;
        core::task<long> rename_verified(const char* old_path, const char* new_path,
                                         u64 inode, core::cltoken token = {}) override;
        long             rename_sync(const char* old_path, const char* new_path) override;

        core::task<long> chmod(const char* path, fs::file_permissions permissions,
                               core::cltoken token = {}) override;
        core::task<long> chown(const char* path, uid_t uid, gid_t gid,
                               core::cltoken token = {}) override;

        core::task<i64> read_file_async(node_record& node, void* buffer, u32 length,
                                        u64 offset, core::cltoken token);
        core::task<i64> write_file_async(node_record& node, const void* buffer,
                                         u32 length, u64 offset, core::cltoken token);
        core::task<i64> truncate_file_async(node_record& node, u64 length,
                                            core::cltoken token);
        core::task<i64> sync_async(core::cltoken token);

        core::task<long> chmod_node_async(node_record&         node,
                                          fs::file_permissions permissions);
        long             chmod_node(node_record& node, fs::file_permissions permissions);
        core::task<long> chown_node_async(node_record& node, uid_t uid, gid_t gid);
        long             chown_node(node_record& node, uid_t uid, gid_t gid);
        core::task<long> touch_node_async(node_record&               node,
                                          const fs::file_timestamps& times);
        long             touch_node(node_record& node, const fs::file_timestamps& times);

        private:
        friend class file;

        static core::task<i64> source_read(void* context, void* buffer, u32 length,
                                           u64 offset, core::cltoken token);
        static core::task<i64> source_write(void* context, const void* buffer, u32 length,
                                            u64 offset, core::cltoken token);
        static void            source_service(void* context);

        core::task<long> lookup_async(const char* path, node_record& node,
                                      core::cltoken token) const;
        core::task<long> resolve_parent_async(const char* path, u32& parent_cluster,
                                              char* name, u32 capacity,
                                              core::cltoken token) const;
        core::task<long> read_node_async(u32 dir_cluster, u32 entry_index,
                                         node_record& node, core::cltoken token);
        core::task<bool> refresh_node_async(node_record& node, core::cltoken token);
        core::task<long> write_node_async(const node_record& node, core::cltoken token);
        core::task<long> read_directory_at_async(const node_record& node, u64 index,
                                                 char* name, u32 capacity,
                                                 fs::file_type* type, u64* inode,
                                                 core::cltoken token);
        core::task<long> node_path_async(u64 inode, char* buffer, u32 capacity,
                                         core::cltoken token) const;
        core::task<fs::file_mode> node_mode_async(const char*   path,
                                                  core::cltoken token) const;
        core::task<u64> node_inode_async(const char* path, core::cltoken token) const;
        core::task<fs::file_timestamps> node_timestamps_async(const char*   path,
                                                              core::cltoken token) const;
        core::task<long>                truncate_locked(node_record& node, u64 length,
                                                        core::cltoken token);
        core::task<i64>  write_locked(node_record& node, const void* buffer, u32 length,
                                      u64 offset, core::cltoken token);
        core::task<long> ensure_chain(node_record& node, u64 byte_end,
                                      core::cltoken token);
        core::task<bool> descends_from_async(u32 ancestor, u32 node,
                                             core::cltoken token) const;
        core::task<mm::shptr<fs::open_file>>
        open_impl(const char* path, u32 flags, u64 expected, bool verified,
                  const fs::creation_attributes* attributes, long* error,
                  core::cltoken token);
        core::task<long> unlink_impl(const char* path, bool directory, u64 expected,
                                     bool verified, core::cltoken token);
        core::task<long> rename_impl(const char* old_path, const char* new_path,
                                     u64 expected, bool verified, core::cltoken token);
        core::task<long> mkdir_impl(const char*                    path,
                                    const fs::creation_attributes& attributes,
                                    core::cltoken                  token);
        core::task<long> chmod_impl(const char* path, u64 expected, bool verified,
                                    fs::file_permissions permissions,
                                    core::cltoken        token);
        core::task<long> chown_impl(const char* path, u64 expected, bool verified,
                                    uid_t uid, gid_t gid, core::cltoken token);
        core::task<bool> zero_range_async(const node_record& node, u64 from, u64 to,
                                          core::cltoken token);

        static fs::file_type       vfs_type(const node_record& node);
        static fs::file_mode       vfs_mode(const node_record& node);
        static fs::file_timestamps timestamps_of(const node_record& node);

        // Open-file bookkeeping for deferred unlink.  A chain unlinked while
        // a descriptor still reads it stays allocated until the last close;
        // FAT has no orphan list, so the table lives in the mounted instance.
        static constexpr u32 open_cluster_capacity = 64;

        struct open_cluster {
            u32  cluster      = 0;
            u32  count        = 0;
            u32  size         = 0;
            bool orphan       = false;
            bool pending_free = false;
        };

        bool             acquire_cluster(u32 cluster, u32 size);
        void             release_cluster(u32 cluster);
        void             drop_cluster(u32 cluster);
        bool             orphan_cluster(u32 cluster, u32 size);
        void             note_size(u32 cluster, u32 size);
        bool             orphan_size(u32 cluster, u32& size);
        bool             is_orphan(u32 cluster);
        core::task<long> release_pending_orphans(core::cltoken token);

        template <typename T>
        optional<T> run_io(core::task<T> task) const {
            return _volume.run_io(static_cast<core::task<T>&&>(task));
        }

        char                     _source_path[fs::path_max]{};
        mm::shptr<fs::open_file> _source;
        mutable volume           _volume;
        mutable core::mutex      _mutation_lock;
        open_cluster             _open_clusters[open_cluster_capacity]{};
        mutable core::spinlock   _open_lock;
        bool                     _writable = false;
    };

    class filesystem final : public fs::filesystem {
        public:
        const char* name() const override {
            return "fat";
        }

        fs::mount*             mount(const char* source) const override;
        core::task<fs::mount*> mount_async(const char* source) const override;

        bool owns_mount() const override {
            return true;
        }

        void destroy_mount(fs::mount* value) const override {
            delete static_cast<fat::mount*>(value);
        }
    };

    filesystem& type();

    bool register_filesystem();
    void unregister_filesystem();
} // namespace astia::fat
