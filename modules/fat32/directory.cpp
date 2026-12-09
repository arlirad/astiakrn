#include "directory.hpp"

namespace astia::fat::directory {
    namespace {
        constexpr u32 lfn_units_per_entry = 13;
        constexpr u32 lfn_max_entries =
            (max_name_units + lfn_units_per_entry - 1) / lfn_units_per_entry;
        constexpr u16 lfn_pad = 0xFFFF;

        u8 lfn_checksum(const u8 short_name[11]) {
            u8 sum = 0;

            for (u32 i = 0; i < 11; ++i) {
                sum = static_cast<u8>(((sum & 1) << 7) + (sum >> 1) + short_name[i]);
            }

            return sum;
        }

        char upper_ascii(char c) {
            return c >= 'a' && c <= 'z' ? static_cast<char>(c - ('a' - 'A')) : c;
        }

        bool equal_folded(const char* left, const char* right) {
            while (*left != '\0' && *right != '\0') {
                if (upper_ascii(*left) != upper_ascii(*right))
                    return false;

                ++left;
                ++right;
            }

            return *left == '\0' && *right == '\0';
        }

        bool is_dot_name(const u8 name[11]) {
            if (name[0] != '.')
                return false;

            for (u32 i = 1; i < 11; ++i) {
                if (name[i] != ' ')
                    return false;
            }

            return true;
        }

        bool is_dotdot_name(const u8 name[11]) {
            if (name[0] != '.' || name[1] != '.')
                return false;

            for (u32 i = 2; i < 11; ++i) {
                if (name[i] != ' ')
                    return false;
            }

            return true;
        }

        void short_text(const u8 name[11], u8 ntres, char out[13]) {
            u32 length = 0;

            for (u32 i = 0; i < 8; ++i) {
                u8 c = name[i];
                if (c == ' ')
                    break;

                if (i == 0 && c == 0x05)
                    c = 0xE5;

                if ((ntres & ntres_lower_base) != 0 && c >= 'A' && c <= 'Z')
                    c = static_cast<u8>(c + ('a' - 'A'));

                out[length++] = static_cast<char>(c);
            }

            u32  ext_length = 0;
            char ext[3]{};

            for (u32 i = 8; i < 11; ++i) {
                u8 c = name[i];
                if (c == ' ')
                    break;

                if ((ntres & ntres_lower_ext) != 0 && c >= 'A' && c <= 'Z')
                    c = static_cast<u8>(c + ('a' - 'A'));

                ext[ext_length++] = static_cast<char>(c);
            }

            if (ext_length != 0) {
                out[length++] = '.';

                for (u32 i = 0; i < ext_length; ++i) {
                    out[length++] = ext[i];
                }
            }

            out[length] = '\0';
        }

        /// Decode one UTF-8 name into UTF-16 units (surrogate pairs for
        /// astral code points).  Returns the unit count or -EINVAL.
        long decode_units(const char* text, u16* units, u32 capacity) {
            if (text == nullptr || units == nullptr)
                return -EINVAL;

            u32 count = 0;
            u32 i     = 0;

            while (text[i] != '\0') {
                const auto lead = static_cast<u8>(text[i]);

                u32 code  = 0;
                u32 extra = 0;

                if (lead < 0x80) {
                    code  = lead;
                    extra = 0;
                }
                else if ((lead & 0xE0) == 0xC0) {
                    code  = lead & 0x1F;
                    extra = 1;
                }
                else if ((lead & 0xF0) == 0xE0) {
                    code  = lead & 0x0F;
                    extra = 2;
                }
                else if ((lead & 0xF8) == 0xF0) {
                    code  = lead & 0x07;
                    extra = 3;
                }
                else {
                    return -EINVAL;
                }

                ++i;

                for (u32 j = 0; j < extra; ++j, ++i) {
                    const auto continuation = static_cast<u8>(text[i]);

                    if ((continuation & 0xC0) != 0x80)
                        return -EINVAL;

                    code = (code << 6) | (continuation & 0x3F);
                }

                if (code == 0 || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF))
                    return -EINVAL;

                if (code < 0x10000) {
                    if (count >= capacity)
                        return -ENAMETOOLONG;

                    units[count++] = static_cast<u16>(code);
                }
                else {
                    if (count + 2 > capacity)
                        return -ENAMETOOLONG;

                    code -= 0x10000;
                    units[count++] = static_cast<u16>(0xD800 | (code >> 10));
                    units[count++] = static_cast<u16>(0xDC00 | (code & 0x3FF));
                }
            }

            return static_cast<long>(count);
        }

        bool same_units(const u16* left, u32 left_count, const u16* right,
                        u32 right_count) {
            if (left_count != right_count)
                return false;

            for (u32 i = 0; i < left_count; ++i) {
                u16 a = left[i];
                u16 b = right[i];

                if (a < 0x80)
                    a = static_cast<u16>(upper_ascii(static_cast<char>(a)));

                if (b < 0x80)
                    b = static_cast<u16>(upper_ascii(static_cast<char>(b)));

                if (a != b)
                    return false;
            }

            return true;
        }

        bool valid_short_char(u8 c) {
            if (c < 0x20)
                return false;

            switch (c) {
            case ' ':
            case '"':
            case '*':
            case '+':
            case ',':
            case '/':
            case ':':
            case ';':
            case '<':
            case '=':
            case '>':
            case '?':
            case '[':
            case '\\':
            case ']':
            case '|':
                return false;
            default:
                return true;
            }
        }

        struct short_name {
            u8   name[11]{};
            u8   ntres     = 0;
            bool needs_lfn = false;
        };

        /// Build a short name for `units`.  When the long name is already a
        /// legal 8.3 name the short entry is used alone (with NT lowercase
        /// flags); otherwise a `NAME~N.EXT` alias is generated and the long
        /// name is stored in LFN entries.
        core::task<long> make_short_name(volume& source, u32 dir, const u16* units,
                                         u32 count, short_name& out,
                                         core::cltoken token) {
            char text[4 * max_name_units + 4]{};

            const long encoded = encode_name(units, count, text, sizeof text);

            if (encoded <= 0)
                co_return -EINVAL;

            u32 length = static_cast<u32>(encoded);

            // Split at the last dot that is not the leading character.
            u32 dot = length;

            for (u32 i = length; i > 1; --i) {
                if (text[i - 1] == '.') {
                    dot = i - 1;

                    break;
                }
            }

            char base[9]{};
            char ext[4]{};
            u32  base_length = 0;
            u32  ext_length  = 0;

            for (u32 i = 0; i < dot && base_length < 8; ++i) {
                char c = text[i];

                if ((i == 0 && c == '.') || !valid_short_char(static_cast<u8>(c)))
                    c = '_';

                base[base_length++] = upper_ascii(c);
            }

            if (base_length == 0)
                base[base_length++] = '_';

            for (u32 i = dot + 1; i < length && ext_length < 3; ++i) {
                char c = text[i];

                if (!valid_short_char(static_cast<u8>(c)))
                    c = '_';

                ext[ext_length++] = upper_ascii(c);
            }

            // Is the long name exactly the 8.3 name (ignoring case)?
            bool exact = true;

            if (dot < length) {
                if (length - dot - 1 != ext_length)
                    exact = false;
            }
            else if (ext_length != 0) {
                exact = false;
            }

            if (dot < length) {
                if (base_length != dot)
                    exact = false;
            }
            else if (base_length != length) {
                exact = false;
            }

            if (exact) {
                for (u32 i = 0; i < base_length; ++i) {
                    const char original = i < length ? text[i] : '_';

                    if (upper_ascii(original) != base[i])
                        exact = false;
                }

                for (u32 i = 0; i < ext_length; ++i) {
                    const char original = dot + 1 + i < length ? text[dot + 1 + i] : '_';

                    if (upper_ascii(original) != ext[i])
                        exact = false;
                }
            }

            if (exact) {
                out.needs_lfn = false;

                for (u32 i = 0; i < 8; ++i) {
                    out.name[i] = i < base_length ? static_cast<u8>(base[i]) : ' ';
                }

                for (u32 i = 0; i < 3; ++i) {
                    out.name[8 + i] = i < ext_length ? static_cast<u8>(ext[i]) : ' ';
                }

                // FAT records the display case separately; only an all-lower
                // part can be represented.
                bool base_lower = false;
                bool base_upper = false;
                bool ext_lower  = false;
                bool ext_upper  = false;

                for (u32 i = 0; i < base_length; ++i) {
                    const char c = text[i];

                    if (c >= 'a' && c <= 'z')
                        base_lower = true;
                    else if (c >= 'A' && c <= 'Z')
                        base_upper = true;
                }

                for (u32 i = 0; i < ext_length; ++i) {
                    const char c = text[dot + 1 + i];

                    if (c >= 'a' && c <= 'z')
                        ext_lower = true;
                    else if (c >= 'A' && c <= 'Z')
                        ext_upper = true;
                }

                if (base_lower && !base_upper)
                    out.ntres |= ntres_lower_base;

                if (ext_lower && !ext_upper)
                    out.ntres |= ntres_lower_ext;

                char probe[13];

                short_text(out.name, out.ntres, probe);

                node_record existing;

                const long taken =
                    co_await checked(find(source, dir, probe, existing, token));

                if (taken != 0)
                    co_return 0;
            }

            out.needs_lfn = true;

            // Probe NAME~N.EXT until a free slot exists.  The scan is bounded:
            // a directory cannot hold more than ~4 billion entries, and the
            // practical limit here is a readable failure, not a hang.
            for (u32 suffix = 1; suffix < 1'000'000; ++suffix) {
                char digits[8]{};
                u32  digit_count = 0;
                u32  value       = suffix;

                do {
                    digits[digit_count++] = static_cast<char>('0' + value % 10);
                    value /= 10;
                } while (value != 0);

                for (u32 i = 0; i < digit_count / 2; ++i) {
                    const char swap = digits[i];

                    digits[i]                   = digits[digit_count - 1 - i];
                    digits[digit_count - 1 - i] = swap;
                }

                u8 candidate[11];

                for (u32 i = 0; i < 11; ++i) {
                    candidate[i] = ' ';
                }

                const u32 prefix = 8 - digit_count - 1;

                for (u32 i = 0; i < prefix && i < base_length; ++i) {
                    candidate[i] = static_cast<u8>(base[i]);
                }

                candidate[prefix] = '~';

                for (u32 i = 0; i < digit_count; ++i) {
                    candidate[prefix + 1 + i] = static_cast<u8>(digits[i]);
                }

                for (u32 i = 0; i < ext_length; ++i) {
                    candidate[8 + i] = static_cast<u8>(ext[i]);
                }

                node_record existing;

                char probe[13];

                short_text(candidate, 0, probe);

                const long found =
                    co_await checked(find(source, dir, probe, existing, token));
                if (found != 0) {
                    for (u32 i = 0; i < 11; ++i) {
                        out.name[i] = candidate[i];
                    }

                    co_return 0;
                }
            }

            co_return -ENOSPC;
        }

        struct lfn_accumulator {
            u16  units[max_name_units + 1]{};
            u32  count    = 0;
            u8   checksum = 0;
            u8   expected = 0;
            bool active   = false;
            bool broken   = false;

            void reset() {
                count    = 0;
                checksum = 0;
                expected = 0;
                active   = false;
                broken   = false;
            }
        };

        void consume_lfn(lfn_accumulator& state, const u8 entry[dir_entry_bytes]) {
            const u8 order    = entry[0];
            const u8 sequence = order & 0x1F;

            if (sequence == 0 || sequence > lfn_max_entries) {
                state.reset();

                return;
            }

            if ((order & lfn_last_flag) != 0) {
                state.reset();

                state.active   = true;
                state.expected = sequence;
                state.checksum = entry[13];
            }
            else if (!state.active || sequence + 1 != state.expected) {
                state.reset();

                return;
            }

            const u32 base = (static_cast<u32>(sequence) - 1) * lfn_units_per_entry;

            if (base + lfn_units_per_entry > max_name_units + 1) {
                state.broken = true;

                return;
            }

            static constexpr u32 offsets[13] = {1,  3,  5,  7,  9,  14, 16,
                                                18, 20, 22, 24, 28, 30};

            for (u32 i = 0; i < lfn_units_per_entry; ++i) {
                state.units[base + i] = load16(entry + offsets[i]);
            }

            if (base + lfn_units_per_entry > state.count)
                state.count = base + lfn_units_per_entry;

            state.expected = sequence;
        }

        /// Trim the LFN buffer at its terminator and drop padding.
        void finish_lfn(lfn_accumulator& state) {
            u32 count = 0;

            for (u32 i = 0; i < state.count; ++i) {
                if (state.units[i] == 0x0000 || state.units[i] == lfn_pad)
                    break;

                count = i + 1;
            }

            state.count = count;
        }

        void fill_node(node_record& node, u32 dir, u32 index,
                       const u8 entry[dir_entry_bytes]) {
            node.dir_cluster = dir;
            node.entry_index = index;
            node.start_cluster =
                (static_cast<u32>(load16(entry + dirent_cluster_hi_offset)) << 16) |
                load16(entry + dirent_cluster_lo_offset);
            node.size          = load32(entry + dirent_size_offset);
            node.attributes    = entry[dirent_attr_offset];
            node.create_tenths = entry[dirent_crt_tenths_offset];
            node.create_time   = load16(entry + dirent_crt_time_offset);
            node.create_date   = load16(entry + dirent_crt_date_offset);
            node.access_date   = load16(entry + dirent_access_date_offset);
            node.write_time    = load16(entry + dirent_write_time_offset);
            node.write_date    = load16(entry + dirent_write_date_offset);
            node.valid         = true;
        }

        bool matches_name(const char* query, const lfn_accumulator& lfn,
                          const u8 entry[dir_entry_bytes]) {
            u16        query_units[max_name_units + 1]{};
            const long query_count = decode_units(query, query_units, max_name_units + 1);

            if (query_count < 0)
                return false;

            if (lfn.active && !lfn.broken && lfn.expected == 1 &&
                lfn.checksum == lfn_checksum(entry)) {
                lfn_accumulator trimmed = lfn;

                finish_lfn(trimmed);

                if (same_units(trimmed.units, trimmed.count, query_units,
                               static_cast<u32>(query_count)))
                    return true;
            }

            char text[13];

            short_text(entry, entry[dirent_ntres_offset], text);

            return equal_folded(text, query);
        }
    } // namespace

    long encode_name(const u16* units, u32 count, char* out, u32 capacity) {
        if (units == nullptr || out == nullptr)
            return -EINVAL;

        u32 written = 0;

        for (u32 i = 0; i < count; ++i) {
            u32 code = units[i];

            if (code >= 0xD800 && code <= 0xDBFF) {
                if (i + 1 >= count)
                    return -EINVAL;

                const u32 low = units[i + 1];

                if (low < 0xDC00 || low > 0xDFFF)
                    return -EINVAL;

                code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);

                ++i;
            }
            else if (code >= 0xDC00 && code <= 0xDFFF) {
                return -EINVAL;
            }

            u8  bytes[4];
            u32 length = 0;

            if (code < 0x80) {
                bytes[length++] = static_cast<u8>(code);
            }
            else if (code < 0x800) {
                bytes[length++] = static_cast<u8>(0xC0 | (code >> 6));
                bytes[length++] = static_cast<u8>(0x80 | (code & 0x3F));
            }
            else if (code < 0x10000) {
                bytes[length++] = static_cast<u8>(0xE0 | (code >> 12));
                bytes[length++] = static_cast<u8>(0x80 | ((code >> 6) & 0x3F));
                bytes[length++] = static_cast<u8>(0x80 | (code & 0x3F));
            }
            else {
                bytes[length++] = static_cast<u8>(0xF0 | (code >> 18));
                bytes[length++] = static_cast<u8>(0x80 | ((code >> 12) & 0x3F));
                bytes[length++] = static_cast<u8>(0x80 | ((code >> 6) & 0x3F));
                bytes[length++] = static_cast<u8>(0x80 | (code & 0x3F));
            }

            if (written + length + 1 > capacity)
                return -ENAMETOOLONG;

            for (u32 j = 0; j < length; ++j) {
                out[written++] = static_cast<char>(bytes[j]);
            }
        }

        if (written + 1 > capacity)
            return -ENAMETOOLONG;

        out[written] = '\0';

        return static_cast<long>(written);
    }

    core::task<long> cursor::start(u32 dir_cluster, core::cltoken) {
        // Cluster zero is the fixed root area of a FAT12/16 volume; no data
        // cluster is ever allocated there.
        _fixed         = dir_cluster == 0 && !_volume.is_fat32();
        _fixed_entries = _fixed ? _volume.root_directory_bytes() / dir_entry_bytes : 0;

        if (!_fixed && !_volume.valid_cluster(dir_cluster))
            co_return -EINVAL;

        _dir           = dir_cluster;
        _cluster       = _fixed ? 0 : dir_cluster;
        _ordinal       = 0;
        _index         = 0;
        _sector_number = ~u32{0};
        _chain_end     = false;

        co_return 0;
    }

    core::task<long> cursor::advance_cluster(core::cltoken token) {
        u32 next = 0;

        if (!co_await checked(_volume.next_cluster_async(_cluster, next, token))) {
            _chain_end = true;

            co_return -ENOENT;
        }

        _cluster = next;

        ++_ordinal;

        co_return 0;
    }

    core::task<long> cursor::seek(u32 index, core::cltoken token) {
        (void) token;

        if (index < _index) {
            _cluster   = _dir;
            _ordinal   = 0;
            _chain_end = false;
        }

        _index = index;

        co_return 0;
    }

    core::task<long> cursor::load_sector(u32 entry_index, core::cltoken token) {
        if (_fixed) {
            const u64 absolute = _volume.root_directory_offset() +
                                 static_cast<u64>(entry_index) * dir_entry_bytes;
            const u32 sector = static_cast<u32>(absolute / _volume.bytes_per_sector());

            if (_sector_number != sector) {
                if (!co_await checked(_volume.read_bytes_async(
                        static_cast<u64>(sector) * _volume.bytes_per_sector(), _sector,
                        _volume.bytes_per_sector(), token)))
                    co_return -EIO;

                _sector_number = sector;
            }

            co_return 0;
        }

        const u32 entries_per_cluster = _volume.geo().entries_per_cluster;
        const u32 ordinal             = entry_index / entries_per_cluster;

        if (ordinal < _ordinal) {
            _cluster   = _dir;
            _ordinal   = 0;
            _chain_end = false;
        }

        while (_ordinal < ordinal) {
            if (co_await checked(advance_cluster(token)) < 0)
                co_return -ENOENT;
        }

        const u32 within_cluster = (entry_index % entries_per_cluster) * dir_entry_bytes;
        const u64 absolute       = _volume.cluster_offset(_cluster) + within_cluster;
        const u32 sector = static_cast<u32>(absolute / _volume.bytes_per_sector());

        if (_sector_number != sector) {
            if (!co_await checked(_volume.read_bytes_async(
                    static_cast<u64>(sector) * _volume.bytes_per_sector(), _sector,
                    _volume.bytes_per_sector(), token)))
                co_return -EIO;

            _sector_number = sector;
        }

        co_return 0;
    }

    core::task<long> cursor::read(u8 entry[dir_entry_bytes], core::cltoken token) {
        if (_chain_end || (_fixed && _index >= _fixed_entries))
            co_return 0;

        if (co_await checked(load_sector(_index, token)) < 0)
            co_return 0;

        const u32 within_cluster =
            (_index % _volume.geo().entries_per_cluster) * dir_entry_bytes;
        const u32 in_sector = within_cluster % _volume.bytes_per_sector();

        for (u32 i = 0; i < dir_entry_bytes; ++i) {
            entry[i] = _sector[in_sector + i];
        }

        ++_index;

        co_return 1;
    }

    core::task<long> cursor::peek(u32 index, u8 entry[dir_entry_bytes],
                                  core::cltoken token) {
        const u32 saved = _index;

        (void) co_await checked(seek(index, token));

        const long result = co_await checked(read(entry, token));

        _index = saved;

        co_return result;
    }

    core::task<long> cursor::write(u32 index, const u8 entry[dir_entry_bytes],
                                   core::cltoken token) {
        if (co_await checked(load_sector(index, token)) < 0)
            co_return -EIO;

        const u32 within_cluster =
            (index % _volume.geo().entries_per_cluster) * dir_entry_bytes;
        const u32 in_sector = within_cluster % _volume.bytes_per_sector();
        const u64 sector_offset =
            static_cast<u64>(_sector_number) * _volume.bytes_per_sector();

        for (u32 i = 0; i < dir_entry_bytes; ++i) {
            _sector[in_sector + i] = entry[i];
        }

        if (!co_await checked(_volume.write_bytes_async(
                sector_offset, _sector, _volume.bytes_per_sector(), token)))
            co_return -EIO;

        co_return 0;
    }

    core::task<long> cursor::ensure_entries(u32 count, core::cltoken token) {
        // The FAT12/16 root area is fixed at format time and cannot grow.
        if (_fixed)
            co_return count <= _fixed_entries ? 0 : -ENOSPC;

        const u32 entries_per_cluster = _volume.geo().entries_per_cluster;
        const u32 limit               = _volume.cluster_count() + 2;

        u32 cluster = _dir;
        u32 entries = entries_per_cluster;
        u32 steps   = 0;

        while (entries < count) {
            u32 next = 0;

            if (!co_await checked(_volume.next_cluster_async(cluster, next, token))) {
                u32 added = 0;

                if (!co_await checked(
                        _volume.append_cluster_async(cluster, added, token)))
                    co_return -ENOSPC;

                cluster = added;
            }
            else {
                cluster = next;
            }

            entries += entries_per_cluster;

            ++steps;

            if (steps > limit)
                co_return -EIO;
        }

        co_return 0;
    }

    core::task<long> find(volume& source, u32 dir, const char* name, node_record& out,
                          core::cltoken token) {
        if (name == nullptr || name[0] == '\0')
            co_return -EINVAL;

        cursor position(source);

        if (co_await checked(position.start(dir, token)) < 0)
            co_return -EIO;

        lfn_accumulator lfn;

        u8 entry[dir_entry_bytes];

        while (true) {
            const long status = co_await checked(position.read(entry, token));
            if (status <= 0) {
                if (status < 0)
                    co_return -EIO;

                break;
            }

            if (entry[0] == dirent_end)
                break;

            if (entry[0] == deleted_marker) {
                lfn.reset();

                continue;
            }

            const u8 attr = entry[dirent_attr_offset];
            if (attr == attr_lfn) {
                consume_lfn(lfn, entry);

                continue;
            }

            if ((attr & attr_volume) != 0) {
                lfn.reset();

                continue;
            }

            if (matches_name(name, lfn, entry)) {
                fill_node(out, dir, position.index() - 1, entry);

                if (out.is_directory() && out.start_cluster == 0)
                    out.start_cluster = source.root_cluster();

                co_return 0;
            }

            lfn.reset();
        }

        co_return -ENOENT;
    }

    core::task<long> read_at(volume& source, u32 dir, u64 index, char* name, u32 capacity,
                             fs::file_type& type, u64& inode, core::cltoken token) {
        cursor position(source);

        if (co_await checked(position.start(dir, token)) < 0)
            co_return -EIO;

        lfn_accumulator lfn;

        u8  entry[dir_entry_bytes];
        u64 seen = 0;

        while (true) {
            const long status = co_await checked(position.read(entry, token));
            if (status <= 0) {
                if (status < 0)
                    co_return -EIO;

                break;
            }

            if (entry[0] == dirent_end)
                break;

            if (entry[0] == deleted_marker) {
                lfn.reset();

                continue;
            }

            const u8 attr = entry[dirent_attr_offset];
            if (attr == attr_lfn) {
                consume_lfn(lfn, entry);

                continue;
            }

            if ((attr & attr_volume) != 0) {
                lfn.reset();

                continue;
            }

            const u8* short_name = entry + dirent_name_offset;

            if (is_dot_name(short_name) || is_dotdot_name(short_name)) {
                lfn.reset();

                continue;
            }

            if (seen == index) {
                char text[13];
                long length = 0;

                if (lfn.active && !lfn.broken && lfn.expected == 1 &&
                    lfn.checksum == lfn_checksum(short_name)) {
                    lfn_accumulator trimmed = lfn;

                    finish_lfn(trimmed);

                    length = encode_name(trimmed.units, trimmed.count, name, capacity);
                }

                if (length <= 0) {
                    short_text(short_name, entry[dirent_ntres_offset], text);

                    length = 0;

                    while (text[length] != '\0') {
                        if (static_cast<u32>(length) + 1 >= capacity)
                            co_return -ENAMETOOLONG;

                        name[length] = text[length];

                        ++length;
                    }

                    name[length] = '\0';
                }

                node_record node;

                fill_node(node, dir, position.index() - 1, entry);

                type  = node.is_directory() ? fs::directory_dir : fs::directory_reg;
                inode = node.identity();

                co_return 1;
            }

            ++seen;
            lfn.reset();
        }

        co_return 0;
    }

    core::task<long> read_node(volume& source, u32 dir, u32 entry_index, node_record& out,
                               core::cltoken token) {
        cursor position(source);

        if (co_await checked(position.start(dir, token)) < 0)
            co_return -EIO;

        u8 entry[dir_entry_bytes];

        const long status = co_await checked(position.peek(entry_index, entry, token));

        if (status <= 0)
            co_return -ENOENT;

        if (entry[0] == deleted_marker || entry[0] == dirent_end ||
            entry[dirent_attr_offset] == attr_lfn ||
            (entry[dirent_attr_offset] & attr_volume) != 0)
            co_return -ENOENT;

        fill_node(out, dir, entry_index, entry);

        if (out.is_directory() && out.start_cluster == 0)
            out.start_cluster = source.root_cluster();

        co_return 0;
    }

    core::task<long> update(volume& source, const node_record& node,
                            core::cltoken token) {
        if (node.entry_index == invalid_index)
            co_return 0;

        cursor position(source);

        if (co_await checked(position.start(node.dir_cluster, token)) < 0)
            co_return -EIO;

        u8 entry[dir_entry_bytes];

        const long status =
            co_await checked(position.peek(node.entry_index, entry, token));

        if (status <= 0)
            co_return -ENOENT;

        if (entry[0] == deleted_marker || entry[0] == dirent_end)
            co_return -ENOENT;

        entry[dirent_attr_offset] = node.attributes;

        store16(entry + dirent_cluster_hi_offset,
                static_cast<u16>(node.start_cluster >> 16));
        store16(entry + dirent_cluster_lo_offset, static_cast<u16>(node.start_cluster));
        store32(entry + dirent_size_offset, node.size);

        store16(entry + dirent_write_time_offset, node.write_time);
        store16(entry + dirent_write_date_offset, node.write_date);
        store16(entry + dirent_access_date_offset, node.access_date);

        if (!node.is_directory()) {
            store16(entry + dirent_crt_time_offset, node.create_time);
            store16(entry + dirent_crt_date_offset, node.create_date);

            entry[dirent_crt_tenths_offset] = node.create_tenths;
        }

        co_return co_await checked(position.write(node.entry_index, entry, token));
    }

    core::task<long> add(volume& source, u32 dir, const char* name, u8 attributes,
                         u32 start_cluster, u32 size, node_record& out,
                         core::cltoken token) {
        u16        units[max_name_units + 1]{};
        const long unit_count = decode_units(name, units, max_name_units + 1);

        if (unit_count <= 0)
            co_return -EINVAL;

        short_name short_entry;

        if (co_await checked(make_short_name(source, dir, units,
                                             static_cast<u32>(unit_count), short_entry,
                                             token)) < 0)
            co_return -EINVAL;

        const u32 lfn_entries =
            short_entry.needs_lfn
                ? (static_cast<u32>(unit_count) + lfn_units_per_entry - 1) /
                      lfn_units_per_entry
                : 0;
        if (lfn_entries > lfn_max_entries)
            co_return -ENAMETOOLONG;

        const u32 needed = lfn_entries + 1;

        cursor position(source);

        if (co_await checked(position.start(dir, token)) < 0)
            co_return -EIO;

        // Locate the first run of `needed` free slots.  A 0x00 entry marks the
        // rest of the directory free, so the run can be completed by growing.
        u32 run_start  = invalid_index;
        u32 run_length = 0;
        u8  entry[dir_entry_bytes];

        while (true) {
            const long status = co_await checked(position.read(entry, token));
            if (status <= 0) {
                // End of the current chain.  Keep a run that reaches the end,
                // otherwise start a fresh one at the first new entry.
                if (run_length == 0 || run_start + run_length != position.index()) {
                    run_start  = position.index();
                    run_length = 0;
                }

                break;
            }

            if (entry[0] == dirent_end) {
                if (run_length == 0 || run_start + run_length != position.index() - 1) {
                    run_start  = position.index() - 1;
                    run_length = 1;
                }
                else {
                    ++run_length;
                }

                break;
            }

            if (entry[0] == deleted_marker) {
                if (run_length == 0)
                    run_start = position.index() - 1;

                ++run_length;

                if (run_length >= needed)
                    break;
            }
            else {
                run_start  = invalid_index;
                run_length = 0;
            }
        }

        if (run_start == invalid_index)
            co_return -EIO;

        if (run_length < needed) {
            if (co_await checked(position.ensure_entries(run_start + needed, token)) < 0)
                co_return -ENOSPC;
        }

        const u8 checksum = lfn_checksum(short_entry.name);

        for (u32 slot = 0; slot < lfn_entries; ++slot) {
            u8        lfn_entry[dir_entry_bytes]{};
            const u32 sequence = lfn_entries - slot;

            lfn_entry[0]  = static_cast<u8>(sequence | (slot == 0 ? lfn_last_flag : 0));
            lfn_entry[11] = attr_lfn;
            lfn_entry[13] = checksum;

            static constexpr u32 offsets[13] = {1,  3,  5,  7,  9,  14, 16,
                                                18, 20, 22, 24, 28, 30};

            for (u32 i = 0; i < lfn_units_per_entry; ++i) {
                const u32 index = (sequence - 1) * lfn_units_per_entry + i;
                u16       unit  = lfn_pad;

                if (index < static_cast<u32>(unit_count))
                    unit = units[index];
                else if (index == static_cast<u32>(unit_count))
                    unit = 0x0000;

                store16(lfn_entry + offsets[i], unit);
            }

            if (co_await checked(position.write(run_start + slot, lfn_entry, token)) < 0)
                co_return -EIO;
        }

        u16 fat_date   = 0;
        u16 fat_time   = 0;
        u8  fat_tenths = 0;

        const fs::file_timestamps now = fs::current_timestamps();

        unix_timestamp(now.mtime_sec, fat_date, fat_time, fat_tenths);

        u8 short_raw[dir_entry_bytes]{};

        for (u32 i = 0; i < 11; ++i) {
            short_raw[i] = short_entry.name[i];
        }

        if (short_raw[0] == 0xE5)
            short_raw[0] = 0x05;

        short_raw[dirent_attr_offset]       = attributes;
        short_raw[dirent_ntres_offset]      = short_entry.ntres;
        short_raw[dirent_crt_tenths_offset] = fat_tenths;

        store16(short_raw + dirent_crt_time_offset, fat_time);
        store16(short_raw + dirent_crt_date_offset, fat_date);
        store16(short_raw + dirent_access_date_offset, fat_date);
        store16(short_raw + dirent_write_time_offset, fat_time);
        store16(short_raw + dirent_write_date_offset, fat_date);
        store16(short_raw + dirent_cluster_hi_offset,
                static_cast<u16>(start_cluster >> 16));
        store16(short_raw + dirent_cluster_lo_offset, static_cast<u16>(start_cluster));
        store32(short_raw + dirent_size_offset, size);

        const u32 entry_index = run_start + lfn_entries;

        if (co_await checked(position.write(entry_index, short_raw, token)) < 0)
            co_return -EIO;

        out.dir_cluster   = dir;
        out.entry_index   = entry_index;
        out.start_cluster = start_cluster;
        out.size          = size;
        out.attributes    = attributes;
        out.create_tenths = fat_tenths;
        out.create_time   = fat_time;
        out.create_date   = fat_date;
        out.access_date   = fat_date;
        out.write_time    = fat_time;
        out.write_date    = fat_date;
        out.valid         = true;

        co_return 0;
    }

    core::task<long> remove(volume& source, u32 dir, u32 entry_index,
                            core::cltoken token) {
        cursor position(source);

        if (co_await checked(position.start(dir, token)) < 0)
            co_return -EIO;

        u8 entry[dir_entry_bytes];

        if (co_await checked(position.peek(entry_index, entry, token)) <= 0)
            co_return -ENOENT;

        if (entry[0] == deleted_marker || entry[0] == dirent_end)
            co_return -ENOENT;

        entry[0] = deleted_marker;

        if (co_await checked(position.write(entry_index, entry, token)) < 0)
            co_return -EIO;

        // Delete the preceding long-name records that belong to this entry.
        u32 index = entry_index;

        while (index > 0) {
            u8 previous[dir_entry_bytes];

            if (co_await checked(position.peek(index - 1, previous, token)) <= 0)
                break;

            if (previous[0] == deleted_marker || previous[0] == dirent_end ||
                previous[dirent_attr_offset] != attr_lfn)
                break;

            previous[0] = deleted_marker;

            if (co_await checked(position.write(index - 1, previous, token)) < 0)
                co_return -EIO;

            --index;
        }

        co_return 0;
    }

    core::task<bool> empty(volume& source, u32 dir, core::cltoken token) {
        cursor position(source);

        if (co_await checked(position.start(dir, token)) < 0)
            co_return false;

        u8 entry[dir_entry_bytes];

        while (true) {
            const long status = co_await checked(position.read(entry, token));
            if (status <= 0) {
                if (status < 0)
                    co_return false;

                break;
            }

            if (entry[0] == dirent_end)
                break;

            if (entry[0] == deleted_marker)
                continue;

            if (entry[dirent_attr_offset] == attr_lfn)
                continue;

            if ((entry[dirent_attr_offset] & attr_volume) != 0)
                continue;

            const u8* name = entry + dirent_name_offset;

            if (is_dot_name(name) || is_dotdot_name(name))
                continue;

            co_return false;
        }

        co_return true;
    }

    core::task<long> initialize(volume& source, u32 cluster, u32 parent,
                                core::cltoken token) {
        if (!co_await checked(source.zero_cluster_async(cluster, token)))
            co_return -EIO;

        // The ".." record of a directory directly below the root holds zero,
        // even on FAT32 where the root itself has a cluster.  mtools and
        // dosfsck agree on that convention.
        if (parent == source.root_cluster())
            parent = 0;

        u16 fat_date   = 0;
        u16 fat_time   = 0;
        u8  fat_tenths = 0;

        unix_timestamp(fs::current_timestamps().mtime_sec, fat_date, fat_time,
                       fat_tenths);

        u8 entries[2 * dir_entry_bytes]{};

        u8* dot = entries;

        dot[0] = '.';

        for (u32 i = 1; i < 11; ++i) {
            dot[i] = ' ';
        }

        dot[dirent_attr_offset] = attr_directory;

        store16(dot + dirent_crt_time_offset, fat_time);
        store16(dot + dirent_crt_date_offset, fat_date);
        store16(dot + dirent_write_time_offset, fat_time);
        store16(dot + dirent_write_date_offset, fat_date);
        store16(dot + dirent_cluster_hi_offset, static_cast<u16>(cluster >> 16));
        store16(dot + dirent_cluster_lo_offset, static_cast<u16>(cluster));

        u8* dotdot = entries + dir_entry_bytes;

        dotdot[0] = '.';
        dotdot[1] = '.';

        for (u32 i = 2; i < 11; ++i) {
            dotdot[i] = ' ';
        }

        dotdot[dirent_attr_offset] = attr_directory;

        store16(dotdot + dirent_crt_time_offset, fat_time);
        store16(dotdot + dirent_crt_date_offset, fat_date);
        store16(dotdot + dirent_write_time_offset, fat_time);
        store16(dotdot + dirent_write_date_offset, fat_date);
        store16(dotdot + dirent_cluster_hi_offset, static_cast<u16>(parent >> 16));
        store16(dotdot + dirent_cluster_lo_offset, static_cast<u16>(parent));

        if (!co_await checked(source.write_bytes_async(source.cluster_offset(cluster),
                                                       entries, sizeof entries, token)))
            co_return -EIO;

        co_return 0;
    }
} // namespace astia::fat::directory
