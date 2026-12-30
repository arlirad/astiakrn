#include "fat32.hpp"

namespace astia::fat {
    namespace {
        bool power_of_two(u32 value) {
            return value != 0 && (value & (value - 1)) == 0;
        }

        void copy_label(char* destination, const u8* source, u32 length) {
            u32 i = 0;

            for (; i < length && i + 1 < 12; ++i) {
                const char c = static_cast<char>(source[i]);

                destination[i] = c;
            }

            destination[i] = '\0';
        }

        // Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm,
        // integer only: the kernel compiles with -mgeneral-regs-only).
        void civil_from_days(i64 days, i32& year, u32& month, u32& day) {
            days += 719468;

            const i64 era = (days >= 0 ? days : days - 146096) / 146097;
            const u32 doe = static_cast<u32>(days - era * 146097);
            const u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
            const i32 y   = static_cast<i32>(yoe) + static_cast<i32>(era) * 400;
            const u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
            const u32 mp  = (5 * doy + 2) / 153;

            day   = doy - (153 * mp + 2) / 5 + 1;
            month = mp < 10 ? mp + 3 : mp - 9;
            year  = y + (month <= 2 ? 1 : 0);
        }

        i64 days_from_civil(i32 year, u32 month, u32 day) {
            year -= month <= 2 ? 1 : 0;

            const i64 era = (year >= 0 ? year : year - 399) / 400;
            const u32 yoe = static_cast<u32>(year - era * 400);
            const u32 doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
            const u32 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;

            return era * 146097 + static_cast<i64>(doe) - 719468;
        }

        bool valid_date(u16 date) {
            if (date == 0)
                return false;

            const u32 month = (date >> 5) & 0x0F;
            const u32 day   = date & 0x1F;

            return month >= 1 && month <= 12 && day >= 1 && day <= 31;
        }

        u64 fat_base_offset(const geometry& geo, u32 copy) {
            return static_cast<u64>(geo.reserved_sectors) * geo.bytes_per_sector +
                   static_cast<u64>(copy) * geo.fat_sectors * geo.bytes_per_sector;
        }

        u64 fat_entry_byte(const geometry& geo, u32 cluster) {
            if (geo.fat_bits == 12)
                return cluster + cluster / 2;

            if (geo.fat_bits == 16)
                return static_cast<u64>(cluster) * 2;

            return static_cast<u64>(cluster) * 4;
        }

        u32 fat_entry_width(const geometry& geo) {
            return geo.fat_bits == 12 ? 2 : geo.fat_bits / 8;
        }

        u32 decode_fat_entry(const geometry& geo, const u8* raw, u32 cluster) {
            if (geo.fat_bits == 12) {
                const u16 word = load16(raw);

                return (cluster & 1) ? ((word >> 4) & 0xFFF) : (word & 0xFFF);
            }

            if (geo.fat_bits == 16)
                return load16(raw);

            return load32(raw) & cluster_mask;
        }
    } // namespace

    bool parse_geometry(const u8* boot, u32 device_sector_size, u64 device_size,
                        geometry& out) {
        if (boot == nullptr)
            return false;

        (void) device_sector_size;

        if (load16(boot + boot_signature_offset) != boot_signature_value)
            return false;

        geometry geo{};

        geo.bytes_per_sector    = load16(boot + bpb_bytes_per_sector_offset);
        geo.sectors_per_cluster = boot[bpb_sectors_per_cluster_offset];
        geo.reserved_sectors    = load16(boot + bpb_reserved_sectors_offset);
        geo.fat_count           = boot[bpb_fat_count_offset];
        geo.media               = boot[bpb_media_offset];
        geo.ext_flags           = load16(boot + bpb_ext_flags_offset);
        geo.fs_version          = load16(boot + bpb_fs_version_offset);
        geo.root_cluster        = load32(boot + bpb_root_cluster_offset);
        geo.fsinfo_sector       = load16(boot + bpb_fsinfo_offset);
        geo.backup_boot_sector  = load16(boot + bpb_backup_boot_offset);
        geo.volume_id           = load32(boot + bpb_volume_id_offset);

        const u16 total16      = load16(boot + bpb_total16_offset);
        const u16 fat16        = load16(boot + bpb_fat16_offset);
        const u16 root_entries = load16(boot + bpb_root_entries_offset);
        const u32 fat32        = load32(boot + bpb_fat32_offset);

        geo.root_entries  = root_entries;
        geo.total_sectors = total16 != 0 ? total16 : load32(boot + bpb_total32_offset);
        geo.fat_sectors   = fat16 != 0 ? fat16 : fat32;

        if (!power_of_two(geo.bytes_per_sector) ||
            geo.bytes_per_sector < sector_size_min ||
            geo.bytes_per_sector > sector_size_max)
            return false;

        if (!power_of_two(geo.sectors_per_cluster))
            return false;

        geo.cluster_bytes = geo.bytes_per_sector * geo.sectors_per_cluster;

        if (geo.cluster_bytes < geo.bytes_per_sector ||
            geo.cluster_bytes > max_cluster_bytes)
            return false;

        if (geo.reserved_sectors == 0 || geo.fat_count == 0 || geo.fat_count > 4 ||
            geo.fat_sectors == 0 || geo.total_sectors == 0)
            return false;

        geo.root_dir_sectors = (static_cast<u32>(root_entries) * dir_entry_bytes +
                                geo.bytes_per_sector - 1) /
                               geo.bytes_per_sector;
        geo.root_dir_start    = geo.reserved_sectors + geo.fat_count * geo.fat_sectors;
        geo.data_start_sector = geo.root_dir_start + geo.root_dir_sectors;

        if (geo.data_start_sector >= geo.total_sectors)
            return false;

        geo.cluster_count =
            (geo.total_sectors - geo.data_start_sector) / geo.sectors_per_cluster;

        if (geo.cluster_count == 0)
            return false;

        // The BPB layout decides FAT32 versus the FAT12/16 family; the
        // cluster count then distinguishes FAT12 from FAT16, exactly as the
        // Microsoft specification defines it.
        const bool fat32_shape = root_entries == 0 && fat16 == 0 && fat32 != 0;
        if (fat32_shape)
            geo.fat_bits = 32;
        else if (fat16 != 0)
            geo.fat_bits = geo.cluster_count < 4085 ? 12 : 16;
        else
            return false;

        if (geo.fat_bits == 12 && geo.cluster_count > 4084)
            return false;

        if (geo.fat_bits == 16 && geo.cluster_count > 65524)
            return false;

        if (geo.fat_bits == 32) {
            if (geo.fs_version != 0 || geo.cluster_count > 0x0FFFFFF5u)
                return false;

            if (!valid_cluster(geo, geo.root_cluster))
                return false;

            if (geo.fsinfo_sector >= geo.reserved_sectors)
                geo.fsinfo_sector = 0;

            if (geo.backup_boot_sector >= geo.reserved_sectors)
                geo.backup_boot_sector = 0;

            geo.active_fat = geo.ext_flags & 0x0F;

            if (geo.active_fat >= geo.fat_count)
                geo.active_fat = 0;

            geo.mirror_fats = (geo.ext_flags & 0x80) == 0;
        }
        else {
            // FAT12/16 have no root cluster, FSInfo or mirrored-FAT control:
            // the fixed root area follows the FATs and every FAT is kept.
            geo.root_cluster       = 0;
            geo.fsinfo_sector      = 0;
            geo.backup_boot_sector = 0;
            geo.active_fat         = 0;
            geo.mirror_fats        = true;
        }

        // The volume label lives at 0x47 on FAT32 and at 0x2B on FAT12/16.
        copy_label(geo.volume_label,
                   boot + (geo.fat_bits == 32 ? bpb_volume_label_offset : 0x2B), 11);

        const u64 volume_bytes =
            static_cast<u64>(geo.total_sectors) * geo.bytes_per_sector;
        if (volume_bytes > device_size)
            return false;

        // Every cluster plus the two reserved slots must fit in the FAT.
        const u64 fat_bytes = static_cast<u64>(geo.fat_sectors) * geo.bytes_per_sector;
        const u64 fat_entries =
            geo.fat_bits == 12 ? fat_bytes * 2 / 3 : fat_bytes / (geo.fat_bits / 8);

        if (fat_entries < static_cast<u64>(geo.cluster_count) + 2)
            return false;

        geo.entries_per_cluster = geo.cluster_bytes / dir_entry_bytes;

        out = geo;

        return true;
    }

    u64 fat_timestamp(u16 date, u16 time, u8 tenths) {
        if (!valid_date(date))
            return 0;

        const i32 year   = 1980 + (date >> 9);
        const u32 month  = (date >> 5) & 0x0F;
        const u32 day    = date & 0x1F;
        const u32 hour   = (time >> 11) & 0x1F;
        const u32 minute = (time >> 5) & 0x3F;
        u32       second = static_cast<u32>(time & 0x1F) * 2;

        if (hour > 23 || minute > 59 || second > 59)
            return 0;

        if (tenths != 0)
            second += tenths / 100;

        const i64 days = days_from_civil(year, month, day);
        if (days < 0)
            return 0;

        return static_cast<u64>(days) * 86400 + hour * 3600 + minute * 60 + second;
    }

    void unix_timestamp(u64 seconds, u16& date, u16& time, u8& tenths) {
        u64 days = seconds / 86400;
        u32 rest = static_cast<u32>(seconds % 86400);

        i32 year  = 1980;
        u32 month = 1;
        u32 day   = 1;

        civil_from_days(static_cast<i64>(days), year, month, day);

        if (year < 1980) {
            date = static_cast<u16>((0 << 9) | (1 << 5) | 1);
            time = 0;
        }
        else if (year > 2107) {
            date = static_cast<u16>((127 << 9) | (12 << 5) | 31);
            time = static_cast<u16>((23 << 11) | (59 << 5) | 29);
        }
        else {
            const u32 hour   = rest / 3600;
            const u32 minute = (rest % 3600) / 60;
            const u32 second = rest % 60;

            date = static_cast<u16>(((year - 1980) << 9) | (month << 5) | day);
            time = static_cast<u16>((hour << 11) | (minute << 5) | (second / 2));
        }

        tenths = 0;
    }

    bool volume::open(const device_io& io, bool writable) {
        _io = io;

        auto result = run_io(open_async(io, writable, {}));

        return result && result.value;
    }

    core::task<bool> volume::open_async(const device_io& io, bool writable,
                                        core::cltoken token) {
        if (io.read == nullptr || io.size == 0 || io.sector_size < sector_size_min ||
            io.sector_size > sector_size_max)
            co_return false;

        _io       = io;
        _failed   = false;
        _writable = writable && io.write != nullptr;

        u8 boot[sector_size_max]{};

        if (!co_await checked(read_bytes_async(0, boot, _io.sector_size, token)))
            co_return false;

        geometry geo{};

        _used_backup = false;

        if (!parse_geometry(boot, _io.sector_size, _io.size, geo)) {
            // The primary boot sector is damaged.  The specification keeps a
            // backup copy; its location comes from the (possibly still
            // readable) BPB field, with the conventional sector 6 as fallback.
            u16 backup = load16(boot + bpb_backup_boot_offset);

            if (backup == 0 || backup == 0xFFFF)
                backup = 6;

            u32 unit = load16(boot + bpb_bytes_per_sector_offset);

            if (unit < sector_size_min || unit > sector_size_max ||
                (unit & (unit - 1)) != 0)
                unit = _io.sector_size;

            const u64 offset = static_cast<u64>(backup) * unit;

            u8 backup_boot[sector_size_max]{};

            if (offset + unit > _io.size ||
                !co_await checked(read_bytes_async(offset, backup_boot, unit, token)) ||
                !parse_geometry(backup_boot, _io.sector_size, _io.size, geo))
                co_return false;

            geo.backup_boot_sector = backup;
            _used_backup           = true;
        }

        _geo = geo;

        _fsinfo_valid     = false;
        _fsinfo_dirty     = false;
        _free_clusters    = unknown_count;
        _next_free        = unknown_count;
        _fat_cache_sector = ~u64{0};

        if (_geo.fsinfo_sector != 0) {
            if (!co_await checked(read_fsinfo_async(token))) {
                // An invalid FSInfo is advisory only: keep the counts unknown
                // and rebuild them lazily from the FAT on allocation.
                _fsinfo_valid  = false;
                _free_clusters = unknown_count;
                _next_free     = unknown_count;
            }
        }

        co_return true;
    }

    core::task<bool> volume::read_fsinfo_async(core::cltoken token) {
        if (_geo.fsinfo_sector == 0)
            co_return false;

        u8 sector[sector_size_max]{};

        const u64 offset = static_cast<u64>(_geo.fsinfo_sector) * _geo.bytes_per_sector;

        if (!co_await checked(
                read_bytes_async(offset, sector, _geo.bytes_per_sector, token)))
            co_return false;

        if (load32(sector + fsinfo_lead_offset) != fsinfo_lead_magic ||
            load32(sector + fsinfo_struct_offset) != fsinfo_struct_magic ||
            load32(sector + fsinfo_trail_offset) != fsinfo_trail_magic)
            co_return false;

        u32 free = load32(sector + fsinfo_free_offset);
        u32 next = load32(sector + fsinfo_next_offset);

        if (free > _geo.cluster_count)
            free = unknown_count;

        if (!valid_cluster(next))
            next = unknown_count;

        _free_clusters = free;
        _next_free     = next;
        _fsinfo_valid  = true;

        co_return true;
    }

    core::task<bool> volume::update_fsinfo_async(core::cltoken token) {
        if (!_fsinfo_dirty || !_fsinfo_valid || !_writable)
            co_return true;

        u8 sector[sector_size_max]{};

        const u64 offset = static_cast<u64>(_geo.fsinfo_sector) * _geo.bytes_per_sector;

        if (!co_await checked(
                read_bytes_async(offset, sector, _geo.bytes_per_sector, token)))
            co_return false;

        store32(sector + fsinfo_free_offset, _free_clusters);
        store32(sector + fsinfo_next_offset, _next_free);

        if (!co_await checked(
                write_bytes_async(offset, sector, _geo.bytes_per_sector, token)))
            co_return false;

        // Keep the backup boot sector's FSInfo copy in step when the volume
        // publishes one.
        if (_geo.backup_boot_sector != 0 &&
            _geo.backup_boot_sector + _geo.fsinfo_sector < _geo.reserved_sectors) {
            const u64 backup =
                static_cast<u64>(_geo.backup_boot_sector + _geo.fsinfo_sector) *
                _geo.bytes_per_sector;

            if (co_await checked(
                    read_bytes_async(backup, sector, _geo.bytes_per_sector, token))) {
                store32(sector + fsinfo_free_offset, _free_clusters);
                store32(sector + fsinfo_next_offset, _next_free);

                (void) co_await checked(
                    write_bytes_async(backup, sector, _geo.bytes_per_sector, token));
            }
        }

        _fsinfo_dirty = false;

        co_return true;
    }

    bool volume::sync() {
        if (!_fsinfo_dirty)
            return true;

        auto result = run_io(update_fsinfo_async({}));

        return result && result.value;
    }

    core::task<bool> volume::read_sector_async(u64 aligned, u32 length, u8* scratch,
                                               core::cltoken token) {
        if (length == 0 || length > _io.sector_size || scratch == nullptr)
            co_return false;

        for (u32 i = 0; i < length; ++i) {
            scratch[i] = 0;
        }

        if (aligned >= _io.size)
            co_return false;

        const u64 available = _io.size - aligned;
        const u32 amount    = available < length ? static_cast<u32>(available) : length;

        if (amount != 0) {
            auto result = co_await _io.read(_io.context, scratch, amount, aligned, token);

            if (!result || result.value != static_cast<i64>(amount))
                co_return false;
        }

        co_return true;
    }

    core::task<bool> volume::write_sector_async(u64 aligned, u32 length, const u8* source,
                                                core::cltoken token) {
        if (_failed || _io.write == nullptr || length == 0 || length > _io.sector_size ||
            source == nullptr)
            co_return false;

        if (aligned >= _io.size || length > _io.size - aligned) {
            _failed = true;

            co_return false;
        }

        auto result = co_await _io.write(_io.context, source, length, aligned, token);

        if (!result || result.value != static_cast<i64>(length)) {
            _failed = true;

            co_return false;
        }

        co_return true;
    }

    core::task<bool> volume::read_bytes_async(u64 offset, void* buffer, usz length,
                                              core::cltoken token) {
        if (_io.read == nullptr || (buffer == nullptr && length != 0))
            co_return false;

        if (offset > _io.size || length > _io.size - offset)
            co_return false;

        auto* output = static_cast<u8*>(buffer);

        const u32 sector = _io.sector_size;
        u32       burst  = _io.max_transfer >= sector ? _io.max_transfer : sector;

        burst = (burst / sector) * sector;

        if (burst == 0)
            burst = sector;

        u64 position  = offset;
        usz remaining = length;

        while (remaining != 0) {
            const u64 aligned = position & ~(static_cast<u64>(sector) - 1);
            const u32 within  = static_cast<u32>(position - aligned);

            if (within == 0 && remaining >= sector) {
                const usz want  = remaining < burst ? remaining : burst;
                const u32 chunk = static_cast<u32>((want / sector) * sector);

                auto result =
                    co_await _io.read(_io.context, output, chunk, position, token);

                if (!result || result.value != static_cast<i64>(chunk))
                    co_return false;

                output += chunk;
                position += chunk;
                remaining -= chunk;
            }
            else {
                const u32 span   = sector - within;
                const usz amount = remaining < span ? remaining : span;
                u8        scratch[sector_size_max];

                if (!co_await checked(read_sector_async(aligned, sector, scratch, token)))
                    co_return false;

                for (usz i = 0; i < amount; ++i) {
                    output[i] = scratch[within + i];
                }

                output += amount;
                position += amount;
                remaining -= amount;
            }
        }

        co_return true;
    }

    core::task<bool> volume::write_bytes_async(u64 offset, const void* buffer, usz length,
                                               core::cltoken token) {
        if (_failed || _io.write == nullptr || (buffer == nullptr && length != 0))
            co_return false;

        if (offset > _io.size || length > _io.size - offset)
            co_return false;

        const auto* input = static_cast<const u8*>(buffer);

        const u32 sector = _io.sector_size;
        u32       burst  = _io.max_transfer >= sector ? _io.max_transfer : sector;

        burst = (burst / sector) * sector;

        if (burst == 0)
            burst = sector;

        u64 position  = offset;
        usz remaining = length;

        while (remaining != 0) {
            const u64 aligned = position & ~(static_cast<u64>(sector) - 1);
            const u32 within  = static_cast<u32>(position - aligned);

            if (within == 0 && remaining >= sector) {
                const usz want  = remaining < burst ? remaining : burst;
                const u32 chunk = static_cast<u32>((want / sector) * sector);

                auto result =
                    co_await _io.write(_io.context, input, chunk, position, token);

                if (!result || result.value != static_cast<i64>(chunk)) {
                    _failed = true;

                    co_return false;
                }

                input += chunk;
                position += chunk;
                remaining -= chunk;
            }
            else {
                const u64 sector_end = aligned + sector;

                if (sector_end > _io.size)
                    co_return false;

                const u32 span   = sector - within;
                const usz amount = remaining < span ? remaining : span;
                u8        scratch[sector_size_max];

                if (!co_await checked(read_sector_async(aligned, sector, scratch, token)))
                    co_return false;

                for (usz i = 0; i < amount; ++i) {
                    scratch[within + i] = input[i];
                }

                if (!co_await checked(
                        write_sector_async(aligned, sector, scratch, token)))
                    co_return false;

                input += amount;
                position += amount;
                remaining -= amount;
            }
        }

        co_return true;
    }

    bool volume::read_bytes(u64 offset, void* buffer, usz length) {
        auto result = run_io(read_bytes_async(offset, buffer, length, {}));

        return result && result.value;
    }

    bool volume::write_bytes(u64 offset, const void* buffer, usz length) {
        auto result = run_io(write_bytes_async(offset, buffer, length, {}));

        return result && result.value;
    }

    core::task<bool> volume::ensure_fat_cache_async(u64 offset, core::cltoken token) {
        const u32 bps     = _geo.bytes_per_sector;
        const u64 sector  = offset / bps;
        const u64 aligned = sector * bps;

        if (_fat_cache_sector == sector)
            co_return true;

        if (!co_await checked(read_bytes_async(aligned, _fat_cache, bps, token)))
            co_return false;

        _fat_cache_sector = sector;

        co_return true;
    }

    core::task<bool> volume::read_fat_async(u32 cluster, u32& value,
                                            core::cltoken token) {
        if (!valid_cluster(cluster))
            co_return false;

        const u64 offset =
            fat_base_offset(_geo, _geo.active_fat) + fat_entry_byte(_geo, cluster);
        const u32 width  = fat_entry_width(_geo);
        const u32 bps    = _geo.bytes_per_sector;
        const u32 within = static_cast<u32>(offset % bps);

        u8 raw[4]{};

        if (within + width <= bps) {
            if (!co_await checked(ensure_fat_cache_async(offset, token)))
                co_return false;

            for (u32 i = 0; i < width; ++i) {
                raw[i] = _fat_cache[within + i];
            }
        }
        else if (!co_await checked(read_bytes_async(offset, raw, width, token))) {
            co_return false;
        }

        value = decode_fat_entry(_geo, raw, cluster);

        co_return true;
    }

    core::task<bool> volume::write_fat_async(u32 cluster, u32 value,
                                             core::cltoken token) {
        if (!_writable || !valid_cluster(cluster))
            co_return false;

        const u32 width = fat_entry_width(_geo);
        const u64 active_offset =
            fat_base_offset(_geo, _geo.active_fat) + fat_entry_byte(_geo, cluster);
        const u32  bps    = _geo.bytes_per_sector;
        const u32  within = static_cast<u32>(active_offset % bps);
        const bool cached = within + width <= bps;

        u8 raw[4]{};

        if (cached) {
            if (!co_await checked(ensure_fat_cache_async(active_offset, token)))
                co_return false;

            for (u32 i = 0; i < width; ++i) {
                raw[i] = _fat_cache[within + i];
            }
        }
        else if (!co_await checked(read_bytes_async(active_offset, raw, width, token))) {
            co_return false;
        }

        if (_geo.fat_bits == 12) {
            u16 word = load16(raw);

            if ((cluster & 1) != 0)
                word = static_cast<u16>((word & 0x000F) | ((value & 0xFFF) << 4));
            else
                word = static_cast<u16>((word & 0xF000) | (value & 0xFFF));

            store16(raw, word);
        }
        else if (_geo.fat_bits == 16) {
            store16(raw, static_cast<u16>(value));
        }
        else {
            store32(raw, (load32(raw) & 0xF0000000u) | (value & cluster_mask));
        }

        const u32 copies = _geo.mirror_fats ? _geo.fat_count : 1;
        const u32 first  = _geo.mirror_fats ? 0 : _geo.active_fat;

        for (u32 copy = first; copy < first + copies; ++copy) {
            const u64 offset =
                fat_base_offset(_geo, copy) + fat_entry_byte(_geo, cluster);

            if (!co_await checked(write_bytes_async(offset, raw, width, token)))
                co_return false;
        }

        if (cached) {
            for (u32 i = 0; i < width; ++i) {
                _fat_cache[within + i] = raw[i];
            }
        }
        else {
            _fat_cache_sector = ~u64{0};
        }

        co_return true;
    }

    core::task<bool> volume::write_fat_range_async(u32 first, u32 count, bool link,
                                                   core::cltoken token) {
        if (!_writable || count == 0 || !valid_cluster(first))
            co_return false;

        const u32 last = first + count - 1;

        if (!valid_cluster(last))
            co_return false;

        if (_geo.fat_bits == 12) {
            for (u32 i = 0; i < count; ++i) {
                const u32 cluster = first + i;
                const u32 value =
                    link ? (cluster == last ? eoc_value() : cluster + 1) : cluster_free;

                if (!co_await checked(write_fat_async(cluster, value, token)))
                    co_return false;
            }

            co_return true;
        }

        const u32 bps         = _geo.bytes_per_sector;
        const u64 active_base = fat_base_offset(_geo, _geo.active_fat);
        const u32 copies      = _geo.mirror_fats ? _geo.fat_count : 1;
        const u32 copy_first  = _geo.mirror_fats ? 0 : _geo.active_fat;

        u32 cluster = first;

        while (cluster <= last) {
            const u64 entry_byte    = fat_entry_byte(_geo, cluster);
            const u64 sector_in_fat = (entry_byte / bps) * bps;
            const u64 sector_base   = active_base + sector_in_fat;
            const u64 sector_end    = sector_in_fat + bps;
            u8        sector[sector_size_max];

            if (!co_await checked(read_bytes_async(sector_base, sector, bps, token)))
                co_return false;

            while (cluster <= last && fat_entry_byte(_geo, cluster) < sector_end) {
                const u32 value =
                    link ? (cluster == last ? eoc_value() : cluster + 1) : cluster_free;
                const u64 within = fat_entry_byte(_geo, cluster) - sector_in_fat;

                if (_geo.fat_bits == 16)
                    store16(sector + within, static_cast<u16>(value));
                else
                    store32(sector + within, (load32(sector + within) & 0xF0000000u) |
                                                 (value & cluster_mask));

                ++cluster;
            }

            for (u32 copy = copy_first; copy < copy_first + copies; ++copy) {
                const u64 offset = fat_base_offset(_geo, copy) + sector_in_fat;

                if (!co_await checked(write_bytes_async(offset, sector, bps, token)))
                    co_return false;
            }

            if (sector_base % bps == 0) {
                _fat_cache_sector = sector_base / bps;

                for (u32 i = 0; i < bps; ++i) {
                    _fat_cache[i] = sector[i];
                }
            }
        }

        co_return true;
    }

    core::task<bool> volume::next_cluster_async(u32 cluster, u32& next,
                                                core::cltoken token) {
        u32 value = 0;

        if (!co_await checked(read_fat_async(cluster, value, token)))
            co_return false;

        if (value < 2 || value >= eoc_min() || value == bad_value()) {
            next = 0;

            co_return false;
        }

        next = value;

        co_return true;
    }

    core::task<bool> volume::chain_cluster_async(u32 start, u32 ordinal, u32& out,
                                                 core::cltoken token) {
        if (!valid_cluster(start))
            co_return false;

        u32       current = start;
        u32       steps   = 0;
        const u32 limit   = _geo.cluster_count + 2;

        while (steps < ordinal) {
            u32 next = 0;

            if (!co_await checked(next_cluster_async(current, next, token)))
                co_return false;

            current = next;

            ++steps;

            if (steps > limit)
                co_return false;
        }

        out = current;

        co_return true;
    }

    core::task<bool> volume::scan_free_run_async(u32 first, u32 last, u32 max_run,
                                                 u32& out, u32& count,
                                                 core::cltoken token) {
        if (max_run == 0 || first >= last)
            co_return false;

        const u32 bps   = _geo.bytes_per_sector;
        const u64 base  = fat_base_offset(_geo, _geo.active_fat);
        const u32 width = fat_entry_width(_geo);

        u32 cached_sector = ~u32{0};
        u8  sector[sector_size_max];

        u32 run_start  = 0;
        u32 run_length = 0;

        for (u32 cluster = first; cluster < last; ++cluster) {
            const u64 byte         = fat_entry_byte(_geo, cluster);
            const u32 sector_index = static_cast<u32>(byte / bps);
            const u32 within       = static_cast<u32>(byte % bps);

            u32 value = 0;

            if (within + width <= bps) {
                if (cached_sector != sector_index) {
                    if (!co_await checked(
                            read_bytes_async(base + static_cast<u64>(sector_index) * bps,
                                             sector, bps, token)))
                        co_return false;

                    cached_sector = sector_index;
                }

                value = decode_fat_entry(_geo, sector + within, cluster);
            }
            else {
                u8 raw[4]{};

                if (!co_await checked(read_bytes_async(base + byte, raw, width, token)))
                    co_return false;

                value = decode_fat_entry(_geo, raw, cluster);
            }

            if (value == cluster_free) {
                if (run_length == 0)
                    run_start = cluster;

                ++run_length;

                if (run_length >= max_run) {
                    out   = run_start;
                    count = run_length;

                    co_return true;
                }
            }
            else if (run_length != 0) {
                out   = run_start;
                count = run_length;

                co_return true;
            }
        }

        if (run_length != 0) {
            out   = run_start;
            count = run_length;

            co_return true;
        }

        co_return false;
    }

    core::task<bool> volume::scan_free_async(u32 first, u32 last, u32& out,
                                             core::cltoken token) {
        u32 count = 0;

        co_return co_await checked(
            scan_free_run_async(first, last, 1, out, count, token));
    }

    core::task<bool> volume::allocate_cluster_run_async(u32 hint, u32 requested,
                                                        u32& first, u32& count,
                                                        core::cltoken token) {
        if (!_writable || requested == 0)
            co_return false;

        const u32 limit = _geo.cluster_count + 2;
        const u32 start = valid_cluster(hint) ? hint : 2;

        u32 found = 0;
        u32 run   = 0;

        if (!co_await checked(
                scan_free_run_async(start, limit, requested, found, run, token))) {
            if (start <= 2 || !co_await checked(scan_free_run_async(2, start, requested,
                                                                    found, run, token)))
                co_return false;
        }

        if (run == 0 || run > requested)
            co_return false;

        if (!co_await checked(write_fat_range_async(found, run, true, token)))
            co_return false;

        if (_free_clusters != unknown_count)
            _free_clusters = _free_clusters >= run ? _free_clusters - run : 0;

        const u32 last_cluster = found + run - 1;

        _next_free    = last_cluster + 1 < limit ? last_cluster + 1 : 2;
        _fsinfo_dirty = true;
        first         = found;
        count         = run;

        co_return true;
    }

    core::task<bool> volume::allocate_cluster_async(u32 hint, u32& out,
                                                    core::cltoken token) {
        if (!_writable)
            co_return false;

        const u32 limit = _geo.cluster_count + 2;
        const u32 start = valid_cluster(hint) ? hint : 2;

        u32 found = 0;

        if (!co_await checked(scan_free_async(start, limit, found, token))) {
            if (start <= 2 || !co_await checked(scan_free_async(2, start, found, token)))
                co_return false;
        }

        if (!co_await checked(write_fat_async(found, eoc_value(), token)))
            co_return false;

        if (!co_await checked(zero_cluster_async(found, token))) {
            (void) co_await checked(write_fat_async(found, cluster_free, token));

            co_return false;
        }

        if (_free_clusters != unknown_count && _free_clusters > 0)
            --_free_clusters;

        _next_free    = found + 1 < limit ? found + 1 : 2;
        _fsinfo_dirty = true;
        out           = found;

        co_return true;
    }

    core::task<bool> volume::append_cluster_async(u32 tail, u32& out,
                                                  core::cltoken token) {
        if (!valid_cluster(tail))
            co_return false;

        if (!co_await checked(allocate_cluster_async(tail + 1, out, token)))
            co_return false;

        if (!co_await checked(write_fat_async(tail, out, token))) {
            (void) co_await checked(write_fat_async(out, cluster_free, token));

            co_return false;
        }

        co_return true;
    }

    core::task<bool> volume::free_chain_async(u32 start, core::cltoken token) {
        if (!_writable || !valid_cluster(start))
            co_return true;

        const u32 limit = _geo.cluster_count + 2;

        u32  current   = start;
        u32  steps     = 0;
        u32  run_start = start;
        u32  run_count = 1;
        bool pending   = true;

        while (valid_cluster(current) && steps < limit) {
            u32 next = 0;

            if (!co_await checked(read_fat_async(current, next, token)))
                co_return false;

            const bool end = next < 2 || next >= eoc_min() || next == bad_value() ||
                             !valid_cluster(next);
            const bool contiguous = !end && next == current + 1;

            if (contiguous) {
                current = next;

                ++run_count;
                ++steps;

                continue;
            }

            if (!co_await checked(
                    write_fat_range_async(run_start, run_count, false, token)))
                co_return false;

            pending = false;

            if (_free_clusters != unknown_count) {
                const u64 total = static_cast<u64>(_free_clusters) + run_count;

                _free_clusters = total > _geo.cluster_count ? _geo.cluster_count
                                                            : static_cast<u32>(total);
            }

            _fsinfo_dirty = true;

            if (end)
                break;

            current   = next;
            run_start = next;
            run_count = 1;
            pending   = true;

            ++steps;
        }

        if (pending) {
            if (!co_await checked(
                    write_fat_range_async(run_start, run_count, false, token)))
                co_return false;

            if (_free_clusters != unknown_count) {
                const u64 total = static_cast<u64>(_free_clusters) + run_count;

                _free_clusters = total > _geo.cluster_count ? _geo.cluster_count
                                                            : static_cast<u32>(total);
            }

            _fsinfo_dirty = true;
        }

        co_return true;
    }

    core::task<bool> volume::zero_cluster_async(u32 cluster, core::cltoken token) {
        if (!valid_cluster(cluster))
            co_return false;

        u8 zeros[sector_size_max]{};

        const u64 base = cluster_offset(cluster);

        for (u32 done = 0; done < _geo.cluster_bytes;) {
            const u32 span   = _geo.cluster_bytes - done;
            const u32 amount = span < sector_size_max ? span : sector_size_max;

            if (!co_await checked(write_bytes_async(base + done, zeros, amount, token)))
                co_return false;

            done += amount;
        }

        co_return true;
    }
} // namespace astia::fat
