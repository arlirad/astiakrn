#pragma once

#include "fat32.hpp"

namespace astia::fat::directory {
    inline constexpr u8 end_marker     = 0x00;
    inline constexpr u8 deleted_marker = 0xE5;

    /// Sequential reader over one directory's cluster chain.  It caches the
    /// device sector under the cursor, so a linear scan costs one block read
    /// per sector instead of one per 32-byte entry.  Every call is a
    /// coroutine: a parked block device suspends the caller instead of
    /// spinning, and the mount's service pump resumes it.
    class cursor {
        public:
        explicit cursor(volume& source) : _volume(source) {}

        core::task<long> start(u32 dir_cluster, core::cltoken token);
        core::task<long> seek(u32 index, core::cltoken token);
        /// Read the entry at index() and advance.  Returns 1 on success,
        /// 0 at the end of the chain.
        core::task<long> read(u8 entry[dir_entry_bytes], core::cltoken token);
        /// Read one entry without moving the cursor.
        core::task<long> peek(u32 index, u8 entry[dir_entry_bytes], core::cltoken token);
        /// Overwrite one entry with a read-modify-write of its sector.
        core::task<long> write(u32 index, const u8 entry[dir_entry_bytes],
                               core::cltoken token);
        /// Grow the chain until it holds at least `count` entries.
        core::task<long> ensure_entries(u32 count, core::cltoken token);

        u32 index() const {
            return _index;
        }

        u32 dir_cluster() const {
            return _dir;
        }

        bool at_end() const {
            return _chain_end;
        }

        private:
        core::task<long> advance_cluster(core::cltoken token);
        core::task<long> load_sector(u32 entry_index, core::cltoken token);

        volume& _volume;
        u32     _dir           = 0;
        u32     _cluster       = 0;
        u32     _ordinal       = 0;
        u32     _index         = 0;
        u32     _sector_number = ~u32{0};
        u32     _fixed_entries = 0;
        u8      _sector[sector_size_max]{};
        bool    _chain_end = false;
        bool    _fixed     = false;
    };

    /// Case-insensitive name lookup in `dir`.  Exposes `out` on a match.
    core::task<long> find(volume& source, u32 dir, const char* name, node_record& out,
                          core::cltoken token);

    /// Read the `index`-th live entry (LFN, deleted and volume-label records
    /// skipped) as UTF-8.  Index 0 is the first on-disk entry, not ".".
    core::task<long> read_at(volume& source, u32 dir, u64 index, char* name, u32 capacity,
                             fs::file_type& type, u64& inode, core::cltoken token);

    /// Read one short entry by its slot index.
    core::task<long> read_node(volume& source, u32 dir, u32 entry_index, node_record& out,
                               core::cltoken token);

    /// Write back the mutable fields of an existing short entry.
    core::task<long> update(volume& source, const node_record& node, core::cltoken token);

    /// Create a name.  `out` names the new short entry.
    core::task<long> add(volume& source, u32 dir, const char* name, u8 attributes,
                         u32 start_cluster, u32 size, node_record& out,
                         core::cltoken token);

    /// Delete the short entry at `entry_index` together with its LFN records.
    core::task<long> remove(volume& source, u32 dir, u32 entry_index,
                            core::cltoken token);

    /// True when the directory has no entry besides "." and "..".
    core::task<bool> empty(volume& source, u32 dir, core::cltoken token);

    /// Write the initial "." and ".." records of a new directory cluster.
    core::task<long> initialize(volume& source, u32 cluster, u32 parent,
                                core::cltoken token);

    /// UTF-16 long-name units decoded into UTF-8.  Returns the byte count or
    /// a negative errno when the buffer is too small.
    long encode_name(const u16* units, u32 count, char* out, u32 capacity);
} // namespace astia::fat::directory
