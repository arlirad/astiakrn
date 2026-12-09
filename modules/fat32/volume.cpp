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
        geo.fat_sectors         = load32(boot + bpb_fat32_offset);
        geo.ext_flags           = load16(boot + bpb_ext_flags_offset);
        geo.fs_version          = load16(boot + bpb_fs_version_offset);
        geo.root_cluster        = load32(boot + bpb_root_cluster_offset);
        geo.fsinfo_sector       = load16(boot + bpb_fsinfo_offset);
        geo.backup_boot_sector  = load16(boot + bpb_backup_boot_offset);
        geo.volume_id           = load32(boot + bpb_volume_id_offset);

        const u16 total16      = load16(boot + bpb_total16_offset);
        const u16 fat16        = load16(boot + bpb_fat16_offset);
        const u16 root_entries = load16(boot + bpb_root_entries_offset);

        geo.total_sectors = total16 != 0 ? total16 : load32(boot + bpb_total32_offset);

        copy_label(geo.volume_label, boot + bpb_volume_label_offset, 11);

        // The FAT32 BPB is the one with no fixed root area and a 32-bit FAT
        // size.  A FAT12/FAT16 volume fills those fields and is not ours.
        if (root_entries != 0 || fat16 != 0 || geo.fat_sectors == 0)
            return false;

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

        if (geo.reserved_sectors == 0 || geo.fat_count == 0 || geo.fat_count > 4)
            return false;

        if (geo.total_sectors == 0 || geo.fs_version != 0)
            return false;

        geo.data_start_sector = geo.reserved_sectors + geo.fat_count * geo.fat_sectors;

        if (geo.data_start_sector >= geo.total_sectors)
            return false;

        geo.cluster_count =
            (geo.total_sectors - geo.data_start_sector) / geo.sectors_per_cluster;

        if (geo.cluster_count == 0 || geo.cluster_count > 0x0FFFFFF5u)
            return false;

        const u64 volume_bytes =
            static_cast<u64>(geo.total_sectors) * geo.bytes_per_sector;
        if (volume_bytes > device_size)
            return false;

        // Every cluster plus the two reserved slots must fit in the FAT.
        if (static_cast<u64>(geo.fat_sectors) * geo.bytes_per_sector / 4 <
            static_cast<u64>(geo.cluster_count) + 2)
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

        geo.mirror_fats         = (geo.ext_flags & 0x80) == 0;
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

        if (!parse_geometry(boot, _io.sector_size, _io.size, geo))
            co_return false;

        _geo = geo;

        _fsinfo_valid  = false;
        _fsinfo_dirty  = false;
        _free_clusters = unknown_count;
        _next_free     = unknown_count;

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

        u64 position  = offset;
        usz remaining = length;

        while (remaining != 0) {
            const u64 sector  = _io.sector_size;
            const u64 aligned = position & ~(sector - 1);
            const u32 within  = static_cast<u32>(position - aligned);
            const u32 span    = _io.sector_size - within;
            const usz amount  = remaining < span ? remaining : span;

            if (within == 0 && amount == sector) {
                auto result = co_await _io.read(
                    _io.context, output, static_cast<u32>(amount), position, token);

                if (!result || result.value != static_cast<i64>(amount))
                    co_return false;
            }
            else {
                u8 scratch[sector_size_max];

                if (!co_await checked(
                        read_sector_async(aligned, _io.sector_size, scratch, token)))
                    co_return false;

                for (usz i = 0; i < amount; ++i) {
                    output[i] = scratch[within + i];
                }
            }

            output += amount;
            position += amount;
            remaining -= amount;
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

        u64 position  = offset;
        usz remaining = length;

        while (remaining != 0) {
            const u64 sector  = _io.sector_size;
            const u64 aligned = position & ~(sector - 1);
            const u32 within  = static_cast<u32>(position - aligned);
            const u32 span    = _io.sector_size - within;
            const usz amount  = remaining < span ? remaining : span;

            if (within == 0 && amount == sector) {
                if (!co_await checked(write_sector_async(
                        aligned, static_cast<u32>(amount), input, token)))
                    co_return false;
            }
            else {
                u64 sector_end = aligned + _io.sector_size;

                if (sector_end > _io.size)
                    co_return false;

                u8 scratch[sector_size_max];

                if (!co_await checked(
                        read_sector_async(aligned, _io.sector_size, scratch, token)))
                    co_return false;

                for (usz i = 0; i < amount; ++i) {
                    scratch[within + i] = input[i];
                }

                if (!co_await checked(
                        write_sector_async(aligned, _io.sector_size, scratch, token)))
                    co_return false;
            }

            input += amount;
            position += amount;
            remaining -= amount;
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

    core::task<bool> volume::read_fat_async(u32 cluster, u32& value,
                                            core::cltoken token) {
        if (!valid_cluster(cluster))
            co_return false;

        const u64 offset =
            fat_entry_offset(_geo, cluster) +
            static_cast<u64>(_geo.active_fat) * _geo.fat_sectors * _geo.bytes_per_sector;

        u8 raw[4];

        if (!co_await checked(read_bytes_async(offset, raw, 4, token)))
            co_return false;

        value = load32(raw) & cluster_mask;

        co_return true;
    }

    core::task<bool> volume::write_fat_async(u32 cluster, u32 value,
                                             core::cltoken token) {
        if (!_writable || !valid_cluster(cluster))
            co_return false;

        const u64 fat_bytes = static_cast<u64>(_geo.fat_sectors) * _geo.bytes_per_sector;
        const u64 active_offset = fat_entry_offset(_geo, cluster) +
                                  static_cast<u64>(_geo.active_fat) * fat_bytes;

        u8 raw[4];

        if (!co_await checked(read_bytes_async(active_offset, raw, 4, token)))
            co_return false;

        store32(raw, (load32(raw) & 0xF0000000u) | (value & cluster_mask));

        const u32 copies = _geo.mirror_fats ? _geo.fat_count : 1;
        const u32 first  = _geo.mirror_fats ? 0 : _geo.active_fat;

        for (u32 copy = first; copy < first + copies; ++copy) {
            const u64 offset =
                fat_entry_offset(_geo, cluster) + static_cast<u64>(copy) * fat_bytes;

            if (!co_await checked(write_bytes_async(offset, raw, 4, token)))
                co_return false;
        }

        co_return true;
    }

    core::task<bool> volume::next_cluster_async(u32 cluster, u32& next,
                                                core::cltoken token) {
        u32 value = 0;

        if (!co_await checked(read_fat_async(cluster, value, token)))
            co_return false;

        if (value < 2 || value >= eoc_min || value == cluster_bad) {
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

    core::task<bool> volume::scan_free_async(u32 first, u32 last, u32& out,
                                             core::cltoken token) {
        const u32 entries_per_sector = _geo.bytes_per_sector / 4;
        const u64 fat_base =
            static_cast<u64>(_geo.reserved_sectors) * _geo.bytes_per_sector +
            static_cast<u64>(_geo.active_fat) * _geo.fat_sectors * _geo.bytes_per_sector;

        u32 cluster = first;

        while (cluster < last) {
            const u32 sector_index = cluster / entries_per_sector;
            const u32 within       = cluster % entries_per_sector;

            u8 sector[sector_size_max];

            if (!co_await checked(read_bytes_async(
                    fat_base + static_cast<u64>(sector_index) * _geo.bytes_per_sector,
                    sector, _geo.bytes_per_sector, token)))
                co_return false;

            for (u32 slot = within; slot < entries_per_sector; ++slot) {
                const u32 candidate = sector_index * entries_per_sector + slot;
                if (candidate >= last)
                    break;

                if ((load32(sector + slot * 4) & cluster_mask) == cluster_free) {
                    out = candidate;

                    co_return true;
                }
            }

            cluster = (sector_index + 1) * entries_per_sector;
        }

        co_return false;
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

        if (!co_await checked(write_fat_async(found, cluster_eoc, token)))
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

        u32 current = start;
        u32 steps   = 0;

        while (valid_cluster(current) && steps < limit) {
            u32 next = 0;

            if (!co_await checked(read_fat_async(current, next, token)))
                co_return false;

            if (!co_await checked(write_fat_async(current, cluster_free, token)))
                co_return false;

            if (_free_clusters != unknown_count && _free_clusters < _geo.cluster_count)
                ++_free_clusters;

            _fsinfo_dirty = true;

            if (next < 2 || next >= eoc_min || next == cluster_bad ||
                !valid_cluster(next))
                break;

            current = next;

            ++steps;
        }

        co_return true;
    }

    core::task<bool> volume::zero_cluster_async(u32 cluster, core::cltoken token) {
        if (!valid_cluster(cluster))
            co_return false;

        u8 zeros[sector_size_max]{};

        const u64 base = cluster_offset(cluster);

        for (u32 done = 0; done < _geo.cluster_bytes;) {
            const u32 span = _geo.cluster_bytes - done;
            const u32 amount =
                span < _geo.bytes_per_sector ? span : _geo.bytes_per_sector;

            if (!co_await checked(write_bytes_async(base + done, zeros, amount, token)))
                co_return false;

            done += amount;
        }

        co_return true;
    }
} // namespace astia::fat
