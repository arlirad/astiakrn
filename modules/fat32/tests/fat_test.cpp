#include "directory.hpp"
#include "fat32.hpp"
#include "test.hpp"

#include <coroutine>
#include <cstring>
#include <vector>

namespace astia::fs {
    // The host unit links no wall clock; timestamps stay at their documented
    // zero value.
    bool realtime_now(u64& sec, u64& nsec) {
        sec  = 0;
        nsec = 0;

        return false;
    }
} // namespace astia::fs

namespace {
    using astia::u16;
    using astia::u32;
    using astia::u64;
    using astia::u8;
    using astia::usz;
    using astia::fat::device_io;

    constexpr u32 image_bytes_per_sector = 512;
    constexpr u32 image_sectors          = 8192;
    constexpr u32 image_reserved         = 32;
    constexpr u32 image_fat_count        = 2;
    constexpr u32 image_fat_sectors      = 64;
    constexpr u32 image_root_cluster     = 2;
    constexpr u32 image_fsinfo_sector    = 1;
    constexpr u32 image_data_start = image_reserved + image_fat_count * image_fat_sectors;
    constexpr u32 image_cluster_count = image_sectors - image_data_start;

    u64 cluster_at(u32 cluster) {
        return (static_cast<u64>(image_data_start) + (cluster - 2)) *
               image_bytes_per_sector;
    }

    u64 fat_at(u32 cluster, u32 copy = 0) {
        return (static_cast<u64>(image_reserved) +
                static_cast<u64>(copy) * image_fat_sectors) *
                   image_bytes_per_sector +
               static_cast<u64>(cluster) * 4;
    }

    void put16(std::vector<u8>& image, u64 offset, u16 value) {
        image[offset]     = static_cast<u8>(value);
        image[offset + 1] = static_cast<u8>(value >> 8);
    }

    void put32(std::vector<u8>& image, u64 offset, u32 value) {
        image[offset]     = static_cast<u8>(value);
        image[offset + 1] = static_cast<u8>(value >> 8);
        image[offset + 2] = static_cast<u8>(value >> 16);
        image[offset + 3] = static_cast<u8>(value >> 24);
    }

    void set_fat(std::vector<u8>& image, u32 cluster, u32 value) {
        for (u32 copy = 0; copy < image_fat_count; ++copy) {
            put32(image, fat_at(cluster, copy), value);
        }
    }

    void place_file_data(std::vector<u8>& image, u32 cluster, const char* text) {
        const u32 length = static_cast<u32>(std::strlen(text));

        std::memcpy(image.data() + cluster_at(cluster), text, length);
    }

    void make_short_entry(std::vector<u8>& image, u64 offset, const char* name,
                          u8 attributes, u32 cluster, u32 size) {
        for (u32 i = 0; i < 11; ++i) {
            image[offset + i] = name[i] == '\0' ? ' ' : static_cast<u8>(name[i]);
        }

        image[offset + 0x0B] = attributes;

        put16(image, offset + 0x0E, 0x6000);
        put16(image, offset + 0x10, 0x5021);
        put16(image, offset + 0x12, 0x5021);
        put16(image, offset + 0x14, static_cast<u16>(cluster >> 16));
        put16(image, offset + 0x16, 0x6000);
        put16(image, offset + 0x18, 0x5021);
        put16(image, offset + 0x1A, static_cast<u16>(cluster));
        put32(image, offset + 0x1C, size);
    }

    u8 lfn_checksum(const char* short_name) {
        u8 sum = 0;

        for (u32 i = 0; i < 11; ++i) {
            sum = static_cast<u8>(((sum & 1) << 7) + (sum >> 1) + short_name[i]);
        }

        return sum;
    }

    /// Write the LFN records for `text` ending just before `short_offset`.
    void make_lfn_entries(std::vector<u8>& image, u64 short_offset, const char* text,
                          const char* short_name) {
        const u32 units    = static_cast<u32>(std::strlen(text));
        const u32 count    = (units + 12) / 13;
        const u8  checksum = lfn_checksum(short_name);

        static constexpr u32 char_offsets[13] = {1,  3,  5,  7,  9,  14, 16,
                                                 18, 20, 22, 24, 28, 30};

        for (u32 slot = 0; slot < count; ++slot) {
            const u32 sequence = count - slot;
            const u64 offset =
                short_offset - static_cast<u64>(sequence) * astia::fat::dir_entry_bytes;
            const u32 base = (sequence - 1) * 13;

            image[offset]      = static_cast<u8>(sequence | (slot == 0 ? 0x40 : 0));
            image[offset + 11] = 0x0F;
            image[offset + 13] = checksum;

            for (u32 i = 0; i < 13; ++i) {
                const u32 index = base + i;
                u16       unit  = 0xFFFF;

                if (index < units)
                    unit = static_cast<u16>(static_cast<u8>(text[index]));
                else if (index == units)
                    unit = 0x0000;

                put16(image, offset + char_offsets[i], unit);
            }
        }
    }

    std::vector<u8> make_image() {
        std::vector<u8> image(static_cast<usz>(image_sectors) * image_bytes_per_sector,
                              0);

        // Boot sector.
        image[0] = 0xEB;
        image[1] = 0x58;
        image[2] = 0x90;

        std::memcpy(image.data() + 3, "MSWIN4.1", 8);
        put16(image, 0x0B, image_bytes_per_sector);

        image[0x0D] = 1;

        put16(image, 0x0E, image_reserved);

        image[0x10] = image_fat_count;

        put16(image, 0x11, 0);
        put16(image, 0x13, 0);

        image[0x15] = 0xF8;

        put16(image, 0x16, 0);
        put16(image, 0x18, 32);
        put16(image, 0x1A, 64);
        put32(image, 0x1C, 0);
        put32(image, 0x20, image_sectors);
        put32(image, 0x24, image_fat_sectors);
        put16(image, 0x28, 0);
        put16(image, 0x2A, 0);
        put32(image, 0x2C, image_root_cluster);
        put16(image, 0x30, image_fsinfo_sector);
        put16(image, 0x32, 6);

        image[0x40] = 0x80;
        image[0x42] = 0x29;

        put32(image, 0x43, 0x12345678);
        std::memcpy(image.data() + 0x47, "ASTIA ESP  ", 11);
        std::memcpy(image.data() + 0x52, "FAT32   ", 8);
        put16(image, 0x1FE, 0xAA55);

        // Backup boot sector.
        std::memcpy(image.data() + 6 * image_bytes_per_sector, image.data(),
                    image_bytes_per_sector);

        // FSInfo.
        put32(image, image_fsinfo_sector * image_bytes_per_sector + 0x000, 0x41615252);
        put32(image, image_fsinfo_sector * image_bytes_per_sector + 0x1E4, 0x61417272);
        put32(image, image_fsinfo_sector * image_bytes_per_sector + 0x1E8,
              image_cluster_count);
        put32(image, image_fsinfo_sector * image_bytes_per_sector + 0x1EC, 3);
        put32(image, image_fsinfo_sector * image_bytes_per_sector + 0x1FC, 0xAA550000);

        // FAT: media/EOC header, then root and two files, then a subdirectory.
        set_fat(image, 0, 0x0FFFFFF8);
        set_fat(image, 1, 0x0FFFFFFF);
        set_fat(image, image_root_cluster, 0x0FFFFFFF);
        set_fat(image, 3, 0x0FFFFFFF);
        set_fat(image, 4, 0x0FFFFFFF);
        set_fat(image, 5, 0x0FFFFFFF);
        set_fat(image, 6, 0x0FFFFFFF);

        // Root entries: a plain 8.3 file, an LFN file, a subdirectory.
        make_short_entry(image, cluster_at(image_root_cluster) + 0 * 32, "HELLO   TXT",
                         0x20, 3, 5);
        make_short_entry(image, cluster_at(image_root_cluster) + 3 * 32, "LONGFI~1TXT",
                         0x20, 4, 9);
        make_lfn_entries(image, cluster_at(image_root_cluster) + 3 * 32,
                         "Long file name.txt", "LONGFI~1TXT");
        make_short_entry(image, cluster_at(image_root_cluster) + 4 * 32, "SUB        ",
                         0x10, 5, 0);

        place_file_data(image, 3, "hello");
        place_file_data(image, 4, "long text");

        // Subdirectory: "." and ".." plus a nested file on cluster 6.
        const u64 sub = cluster_at(5);

        make_short_entry(image, sub + 0 * 32, ".          ", 0x10, 5, 0);
        make_short_entry(image, sub + 1 * 32, "..         ", 0x10, 0, 0);
        make_short_entry(image, sub + 2 * 32, "INNER   TXT", 0x20, 6, 4);
        place_file_data(image, 6, "deep");

        return image;
    }

    struct memory_device {
        std::vector<u8>         image;
        bool                    park = false;
        std::coroutine_handle<> pending{};
        u32                     services = 0;

        void complete() {
            if (!pending)
                return;

            auto handle = pending;

            pending = {};

            ++services;
            handle.resume();
        }
    };

    struct park_awaiter {
        memory_device& device;

        bool await_ready() const {
            return !device.park;
        }

        void await_suspend(std::coroutine_handle<> handle) {
            device.pending = handle;
        }

        void await_resume() const {}
    };

    astia::core::task<astia::i64> device_read(void* context, void* buffer, u32 length,
                                              u64 offset, astia::core::cltoken) {
        auto& device = *static_cast<memory_device*>(context);

        co_await park_awaiter{device};

        if (offset > device.image.size() || length > device.image.size() - offset)
            co_return static_cast<astia::i64>(-EIO);

        std::memcpy(buffer, device.image.data() + offset, length);

        co_return static_cast<astia::i64>(length);
    }

    astia::core::task<astia::i64> device_write(void* context, const void* buffer,
                                               u32 length, u64 offset,
                                               astia::core::cltoken) {
        auto& device = *static_cast<memory_device*>(context);

        co_await park_awaiter{device};

        if (offset > device.image.size() || length > device.image.size() - offset)
            co_return static_cast<astia::i64>(-EIO);

        std::memcpy(device.image.data() + offset, buffer, length);

        co_return static_cast<astia::i64>(length);
    }

    void device_service(void* context) {
        static_cast<memory_device*>(context)->complete();
    }

    device_io make_io(memory_device& device, bool park) {
        device.park = park;

        device_io io{};

        io.read        = device_read;
        io.write       = device_write;
        io.service     = device_service;
        io.context     = &device;
        io.size        = device.image.size();
        io.sector_size = image_bytes_per_sector;

        return io;
    }

    template <typename T>
    astia::optional<T> drive(astia::core::task<T> task, memory_device& device) {
        task.resume();

        while (!task.done()) {
            device.complete();
        }

        if (task.failed())
            return task.error();

        return *task.value();
    }

    astia::fat::volume open_volume(memory_device& device, bool writable) {
        astia::fat::volume volume;

        (void) volume.open(make_io(device, false), writable);

        return volume;
    }
} // namespace

ASTIA_TEST(fat_geometry_validation) {
    std::vector<u8>      image = make_image();
    astia::fat::geometry geometry;

    ASTIA_CHECK(astia::fat::parse_geometry(image.data(), 512, image.size(), geometry));
    ASTIA_CHECK(geometry.bytes_per_sector == image_bytes_per_sector);
    ASTIA_CHECK(geometry.sectors_per_cluster == 1);
    ASTIA_CHECK(geometry.fat_count == image_fat_count);
    ASTIA_CHECK(geometry.root_cluster == image_root_cluster);
    ASTIA_CHECK(geometry.cluster_count == image_cluster_count);
    ASTIA_CHECK(geometry.cluster_bytes == image_bytes_per_sector);
    ASTIA_CHECK(geometry.entries_per_cluster == 16);

    // A broken boot signature is rejected.
    std::vector<u8> broken = image;

    broken[0x1FE] = 0;

    ASTIA_CHECK(!astia::fat::parse_geometry(broken.data(), 512, broken.size(), geometry));

    // A FAT16-shaped BPB is not FAT32.
    std::vector<u8> fat16 = image;

    put16(fat16, 0x11, 512);
    put16(fat16, 0x16, 64);
    ASTIA_CHECK(!astia::fat::parse_geometry(fat16.data(), 512, fat16.size(), geometry));

    // A volume claiming more sectors than the device is rejected.
    ASTIA_CHECK(!astia::fat::parse_geometry(image.data(), 512, 1024, geometry));
}

ASTIA_TEST(fat_volume_reads_boot_sector_and_chain) {
    memory_device device{make_image()};
    auto          volume = open_volume(device, true);

    ASTIA_CHECK(volume.writable());
    ASTIA_CHECK(!volume.failed());
    ASTIA_CHECK(volume.root_cluster() == image_root_cluster);

    u32 fat_value = 0;

    auto fat_read = drive(volume.read_fat_async(3, fat_value, {}), device);

    ASTIA_CHECK(fat_read && fat_read.value);
    ASTIA_CHECK(fat_value == 0x0FFFFFFF);

    u32 cluster = 0;

    auto chain = drive(volume.chain_cluster_async(2, 0, cluster, {}), device);

    ASTIA_CHECK(chain && chain.value);
    ASTIA_CHECK(cluster == 2);
}

ASTIA_TEST(fat_directory_finds_short_and_long_names) {
    memory_device device{make_image()};
    auto          volume = open_volume(device, true);

    astia::fat::node_record node;

    auto short_result =
        drive(astia::fat::directory::find(volume, 2, "hello.txt", node, {}), device);

    ASTIA_CHECK(short_result && short_result.value == 0);
    ASTIA_CHECK(node.start_cluster == 3);
    ASTIA_CHECK(node.size == 5);

    auto long_result = drive(
        astia::fat::directory::find(volume, 2, "LONG FILE NAME.TXT", node, {}), device);

    ASTIA_CHECK(long_result && long_result.value == 0);
    ASTIA_CHECK(node.start_cluster == 4);
    ASTIA_CHECK(node.size == 9);

    auto missing =
        drive(astia::fat::directory::find(volume, 2, "nope.txt", node, {}), device);

    ASTIA_CHECK(missing && missing.value == -ENOENT);
}

ASTIA_TEST(fat_directory_enumerates_visible_entries) {
    memory_device device{make_image()};
    auto          volume = open_volume(device, true);

    char name[64];

    astia::fs::file_type type = astia::fs::directory_unknown;

    u64 inode = 0;

    auto first = drive(
        astia::fat::directory::read_at(volume, 2, 0, name, sizeof name, type, inode, {}),
        device);

    ASTIA_CHECK(first && first.value == 1);
    ASTIA_CHECK(std::strcmp(name, "HELLO.TXT") == 0);
    ASTIA_CHECK(type == astia::fs::directory_reg);

    auto second = drive(
        astia::fat::directory::read_at(volume, 2, 1, name, sizeof name, type, inode, {}),
        device);

    ASTIA_CHECK(second && second.value == 1);
    ASTIA_CHECK(std::strcmp(name, "Long file name.txt") == 0);

    auto third = drive(
        astia::fat::directory::read_at(volume, 2, 2, name, sizeof name, type, inode, {}),
        device);

    ASTIA_CHECK(third && third.value == 1);
    ASTIA_CHECK(std::strcmp(name, "SUB") == 0);
    ASTIA_CHECK(type == astia::fs::directory_dir);

    auto end = drive(
        astia::fat::directory::read_at(volume, 2, 3, name, sizeof name, type, inode, {}),
        device);

    ASTIA_CHECK(end && end.value == 0);
}

ASTIA_TEST(fat_volume_allocates_and_frees_clusters) {
    memory_device device{make_image()};
    auto          volume = open_volume(device, true);

    u32 first = 0;

    auto allocated = drive(volume.allocate_cluster_async(0, first, {}), device);

    ASTIA_CHECK(allocated && allocated.value);
    ASTIA_CHECK(first >= 7);

    u32 fat_value = 0;

    auto fat_read = drive(volume.read_fat_async(first, fat_value, {}), device);

    ASTIA_CHECK(fat_read && fat_read.value);
    ASTIA_CHECK(fat_value == astia::fat::cluster_eoc);

    u32 appended = 0;

    auto linked = drive(volume.append_cluster_async(first, appended, {}), device);

    ASTIA_CHECK(linked && linked.value);
    ASTIA_CHECK(appended != first);

    u32 chained = 0;

    auto chain = drive(volume.chain_cluster_async(first, 1, chained, {}), device);

    ASTIA_CHECK(chain && chain.value);
    ASTIA_CHECK(chained == appended);

    auto freed = drive(volume.free_chain_async(first, {}), device);

    ASTIA_CHECK(freed && freed.value);

    auto after = drive(volume.read_fat_async(first, fat_value, {}), device);

    ASTIA_CHECK(after && after.value);
    ASTIA_CHECK(fat_value == 0);

    ASTIA_CHECK(volume.sync());
}

ASTIA_TEST(fat_directory_adds_and_removes_entries) {
    memory_device device{make_image()};
    auto          volume = open_volume(device, true);

    astia::fat::node_record added;

    auto result =
        drive(astia::fat::directory::add(volume, 2, "A very long created name.bin", 0x20,
                                         0, 0, added, {}),
              device);

    ASTIA_CHECK(result && result.value == 0);
    ASTIA_CHECK(added.valid);

    astia::fat::node_record found;

    auto lookup = drive(
        astia::fat::directory::find(volume, 2, "a very long created name.bin", found, {}),
        device);

    ASTIA_CHECK(lookup && lookup.value == 0);
    ASTIA_CHECK(found.entry_index == added.entry_index);

    auto removed =
        drive(astia::fat::directory::remove(volume, 2, added.entry_index, {}), device);

    ASTIA_CHECK(removed && removed.value == 0);

    auto missing = drive(
        astia::fat::directory::find(volume, 2, "A very long created name.bin", found, {}),
        device);

    ASTIA_CHECK(missing && missing.value == -ENOENT);
}

ASTIA_TEST(fat_directory_grows_when_full) {
    memory_device device{make_image()};
    auto          volume = open_volume(device, true);

    // The root cluster holds 16 entries.  Fill it with short-only names so the
    // allocator must append a cluster to the directory chain.
    char name[16];

    for (u32 i = 0; i < 20; ++i) {
        std::snprintf(name, sizeof name, "F%07u.DAT", i);

        astia::fat::node_record added;

        auto result = drive(
            astia::fat::directory::add(volume, 2, name, 0x20, 0, 0, added, {}), device);

        ASTIA_CHECK(result && result.value == 0);
    }

    u32 next = 0;

    auto chain = drive(volume.next_cluster_async(2, next, {}), device);

    ASTIA_CHECK(chain && chain.value);
    ASTIA_CHECK(next != 0);

    astia::fat::node_record found;

    auto lookup =
        drive(astia::fat::directory::find(volume, 2, "F0000019.DAT", found, {}), device);

    ASTIA_CHECK(lookup && lookup.value == 0);
}

ASTIA_TEST(fat_directory_initializes_dot_entries) {
    memory_device device{make_image()};
    auto          volume = open_volume(device, true);

    u32 cluster = 0;

    auto allocated = drive(volume.allocate_cluster_async(0, cluster, {}), device);

    ASTIA_CHECK(allocated && allocated.value);

    auto initialized =
        drive(astia::fat::directory::initialize(volume, cluster, 2, {}), device);

    ASTIA_CHECK(initialized && initialized.value == 0);

    astia::fat::node_record dot;

    auto read_dot =
        drive(astia::fat::directory::read_node(volume, cluster, 0, dot, {}), device);

    ASTIA_CHECK(read_dot && read_dot.value == 0);
    ASTIA_CHECK(dot.start_cluster == cluster);
    ASTIA_CHECK(dot.is_directory());

    astia::fat::node_record dotdot;

    auto read_dotdot =
        drive(astia::fat::directory::read_node(volume, cluster, 1, dotdot, {}), device);

    ASTIA_CHECK(read_dotdot && read_dotdot.value == 0);
    ASTIA_CHECK(dotdot.start_cluster == 2);

    auto empty = drive(astia::fat::directory::empty(volume, cluster, {}), device);

    ASTIA_CHECK(empty && empty.value);
}

ASTIA_TEST(fat_async_parks_on_device_and_resumes_from_service) {
    memory_device      device{make_image()};
    astia::fat::volume volume;

    // The coroutine keeps a reference to the descriptor, so it must outlive
    // the resumed task (a temporary would die before the first resume).
    device_io io = make_io(device, true);

    auto task = volume.open_async(io, true, {});

    task.resume();

    ASTIA_CHECK(!task.done());
    ASTIA_CHECK(device.pending);

    while (!task.done()) {
        device.complete();
    }

    ASTIA_CHECK(!task.failed());
    ASTIA_CHECK(task.value() != nullptr && *task.value());
    ASTIA_CHECK(device.services > 0);
}

ASTIA_TEST(fat_timestamps_round_trip) {
    u16 date   = 0;
    u16 time   = 0;
    u8  tenths = 0;

    // 2024-05-06 07:08:10 UTC
    const u64 seconds = 1714979290ull;

    astia::fat::unix_timestamp(seconds, date, time, tenths);
    ASTIA_CHECK(date != 0);

    const u64 back = astia::fat::fat_timestamp(date, time, tenths);

    ASTIA_CHECK(back == seconds);
}
