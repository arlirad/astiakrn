#include <astia/log.hpp>

#include "journal.hpp"
#include "quota.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace astia::fs {
    bool realtime_now(u64& sec, u64& nsec) {
        sec  = 1700000400;
        nsec = 0;

        return true;
    }
} // namespace astia::fs

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, astia::u32) {}

    void emit(level, const char* data, astia::u32 length) {
        std::fwrite(data, 1, length, stderr);
    }
} // namespace astia::log::detail

namespace {
    using astia::u32;
    using astia::u64;
    using astia::u8;
    using astia::usz;
    using astia::ext4::device_io;
    using astia::ext4::inode_record;
    using astia::ext4::journal;
    using astia::ext4::quota_dquot;
    using astia::ext4::quota_file;
    using astia::ext4::quota_inode_number;
    using astia::ext4::quota_type;
    using astia::ext4::space;
    using astia::ext4::volume;

    constexpr u32 sector_size = 512;
    constexpr u32 max_entries = 1024;

    struct host_device {
        std::FILE* file = nullptr;
        u64        size = 0;
    };

    bool host_read(host_device& device, u64 offset, void* buffer, usz length) {
        if (device.file == nullptr || offset > device.size ||
            length > device.size - offset)
            return false;

        if (std::fseek(device.file, static_cast<long>(offset), SEEK_SET) != 0)
            return false;

        if (length == 0)
            return true;

        return std::fread(buffer, 1, length, device.file) == length;
    }

    bool host_write(host_device& device, u64 offset, const void* buffer, usz length) {
        if (device.file == nullptr || offset > device.size ||
            length > device.size - offset)
            return false;

        if (std::fseek(device.file, static_cast<long>(offset), SEEK_SET) != 0)
            return false;

        if (length == 0)
            return true;

        if (std::fwrite(buffer, 1, length, device.file) != length)
            return false;

        return std::fflush(device.file) == 0;
    }

    astia::core::task<astia::i64> device_read(void* context, void* buffer, u32 length,
                                              u64 offset, astia::core::cltoken) {
        auto& device = *static_cast<host_device*>(context);

        co_return host_read(device, offset, buffer, length)
            ? static_cast<astia::i64>(length)
            : static_cast<astia::i64>(-EIO);
    }

    astia::core::task<astia::i64> device_write(void* context, const void* buffer,
                                               u32 length, u64 offset,
                                               astia::core::cltoken) {
        auto& device = *static_cast<host_device*>(context);

        co_return host_write(device, offset, buffer, length)
            ? static_cast<astia::i64>(length)
            : static_cast<astia::i64>(-EIO);
    }

    bool parse_type(const char* text, quota_type& type) {
        if (std::strcmp(text, "user") == 0) {
            type = quota_type::user;

            return true;
        }

        if (std::strcmp(text, "group") == 0) {
            type = quota_type::group;

            return true;
        }

        if (std::strcmp(text, "project") == 0) {
            type = quota_type::project;

            return true;
        }

        return false;
    }

    const char* type_name(quota_type type) {
        switch (type) {
        case quota_type::group:
            return "group";
        case quota_type::project:
            return "project";
        default:
            return "user";
        }
    }

    bool load_inode(volume& v, quota_type type, inode_record& node) {
        const u32 number = quota_inode_number(v, type);
        if (number == 0) {
            std::printf("FAIL: no %s quota inode\n", type_name(type));

            return false;
        }

        if (!v.read_inode(number, node)) {
            std::printf("FAIL: cannot read %s quota inode %u\n", type_name(type),
                        static_cast<unsigned>(number));

            return false;
        }

        return true;
    }

    struct dump_state {
        const char* name  = nullptr;
        u32         count = 0;
    };

    bool dump_entry(void* context, const quota_dquot& value) {
        auto& state = *static_cast<dump_state*>(context);

        std::printf("DUMP %s %u %llu %llu %llu %llu %llu %llu\n", state.name,
                    static_cast<unsigned>(value.id),
                    static_cast<unsigned long long>(value.curspace),
                    static_cast<unsigned long long>(value.curinodes),
                    static_cast<unsigned long long>(value.ihardlimit),
                    static_cast<unsigned long long>(value.isoftlimit),
                    static_cast<unsigned long long>(value.bhardlimit),
                    static_cast<unsigned long long>(value.bsoftlimit));

        ++state.count;

        return true;
    }

    struct collect_state {
        quota_dquot* entries = nullptr;
        u32          count   = 0;
        u32          limit   = 0;
    };

    bool collect_entry(void* context, const quota_dquot& value) {
        auto& state = *static_cast<collect_state*>(context);

        if (state.count >= state.limit) {
            std::printf("FAIL: too many quota entries\n");

            return false;
        }

        state.entries[state.count++] = value;

        return true;
    }

    bool insert_entry(quota_dquot* entries, u32& count, u32 id) {
        if (count >= max_entries)
            return false;

        u32 position = count;

        while (position != 0 && entries[position - 1].id > id) {
            entries[position] = entries[position - 1];

            --position;
        }

        if (position != 0 && entries[position - 1].id == id)
            return false;

        entries[position]    = quota_dquot{};
        entries[position].id = id;

        ++count;

        return true;
    }

    bool begin_journal(volume& v, journal& record) {
        if (!v.has_journal())
            return true;

        if (!record.open(v, v.journal_inum()) || !record.begin(v))
            return false;

        v.attach_journal(&record);

        return true;
    }

    bool finish_journal(volume& v) {
        if (!v.has_journal())
            return v.sync();

        const bool committed = v.commit();

        v.attach_journal(nullptr);

        return committed && v.sync();
    }
} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::printf("usage: %s dump|rebuild IMAGE user|group|project [--add ID]\n",
                    argv[0]);

        return 2;
    }

    const char* mode = argv[1];
    const char* path = argv[2];
    quota_type  type = quota_type::user;

    if (!parse_type(argv[3], type)) {
        std::printf("FAIL: unknown quota type %s\n", argv[3]);

        return 2;
    }

    const bool corrupt  = std::strcmp(mode, "corrupt-ref") == 0;
    bool       writable = std::strcmp(mode, "rebuild") == 0 || corrupt;
    bool       add      = false;
    u32        add_id   = 0;

    if (std::strcmp(mode, "dump") != 0 && std::strcmp(mode, "rebuild") != 0 && !corrupt) {
        std::printf("FAIL: unknown mode %s\n", mode);

        return 2;
    }

    if (argc > 4) {
        if (argc != 6 || std::strcmp(argv[4], "--add") != 0) {
            std::printf("FAIL: expected --add ID\n");

            return 2;
        }

        add    = true;
        add_id = static_cast<u32>(std::strtoul(argv[5], nullptr, 10));
    }

    host_device device;

    device.file = std::fopen(path, writable ? "r+b" : "rb");

    if (device.file == nullptr) {
        std::printf("FAIL: cannot open image %s\n", path);

        return 1;
    }

    if (std::fseek(device.file, 0, SEEK_END) != 0) {
        std::printf("FAIL: cannot size image\n");

        std::fclose(device.file);

        return 1;
    }

    const long image_end = std::ftell(device.file);
    if (image_end < 0) {
        std::printf("FAIL: cannot size image\n");

        std::fclose(device.file);

        return 1;
    }

    device.size = static_cast<u64>(image_end);

    device_io io{device_read, device_write, nullptr, &device, device.size, sector_size};

    volume v;

    if (!v.open(io, writable)) {
        std::printf("FAIL: cannot open volume\n");

        std::fclose(device.file);

        return 1;
    }

    inode_record node;

    if (!load_inode(v, type, node)) {
        std::fclose(device.file);

        return 1;
    }

    space allocator(v);

    quota_file file(v, allocator, node);

    if (!file.open()) {
        std::printf("FAIL: cannot open quota file\n");

        std::fclose(device.file);

        return 1;
    }

    bool ok = false;

    if (corrupt) {
        constexpr u32 qblock = 1024;
        u8            root[qblock]{};

        ok = file.read_inode_bytes(qblock, root, sizeof root);

        u32 first = 0;

        if (ok) {
            for (u32 i = 0; i < 256; ++i) {
                if (astia::ext4::load32(root + i * 4) != 0) {
                    first = i;

                    break;
                }
            }

            ok = astia::ext4::load32(root + first * 4) != 0;
        }

        if (ok) {
            const u32 duplicate = first == 0 ? 1 : 0;

            astia::ext4::store32(root + duplicate * 4,
                                 astia::ext4::load32(root + first * 4));

            ok = file.write_inode_bytes(qblock, root, sizeof root) && v.sync();
        }

        if (ok)
            std::printf("QUOTA_CORRUPT_OK\n");
    }
    else if (!writable) {
        dump_state state{type_name(type), 0};

        ok = file.scan(dump_entry, &state);

        if (ok)
            std::printf("QUOTA_DUMP_OK %u\n", static_cast<unsigned>(state.count));
    }
    else {
        quota_dquot   entries[max_entries]{};
        collect_state state{entries, 0, max_entries};

        ok = file.scan(collect_entry, &state);

        if (ok && add && !insert_entry(entries, state.count, add_id)) {
            std::printf("FAIL: quota id %u already present\n",
                        static_cast<unsigned>(add_id));

            ok = false;
        }

        journal record;

        if (ok)
            ok = begin_journal(v, record);

        if (ok)
            ok = file.rebuild(entries, state.count);

        if (ok)
            ok = finish_journal(v);

        if (ok)
            std::printf("QUOTA_REBUILD_OK %u\n", static_cast<unsigned>(state.count));
    }

    if (std::fclose(device.file) != 0)
        ok = false;

    if (!ok)
        return 1;

    return 0;
}
