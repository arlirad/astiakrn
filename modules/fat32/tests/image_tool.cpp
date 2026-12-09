// Host tool used by the mkfs.fat fixture test: open a real dosfstools image,
// resolve a path, verify one file byte for byte, then create a directory and
// a file through the on-disk layer and dump the image back for fsck.fat.

#include "directory.hpp"
#include "fat32.hpp"

#include <coroutine>
#include <cstdio>
#include <cstring>
#include <vector>

namespace astia::fs {
    // The host tool links no wall clock; FAT timestamps stay at their zero
    // default, which fsck.fat accepts.
    bool realtime_now(u64& sec, u64& nsec) {
        sec  = 0;
        nsec = 0;

        return false;
    }
} // namespace astia::fs

namespace {
    using astia::u32;
    using astia::u64;
    using astia::u8;
    using astia::usz;
    using astia::fat::checked;
    using astia::fat::device_io;
    using astia::fat::dir_entry_bytes;
    using astia::fat::invalid_index;
    using astia::fat::node_record;
    using astia::fat::volume;

    struct memory_device {
        std::vector<u8> image;
    };

    astia::core::task<astia::i64> device_read(void* context, void* buffer, u32 length,
                                              u64 offset, astia::core::cltoken) {
        auto& device = *static_cast<memory_device*>(context);

        if (offset > device.image.size() || length > device.image.size() - offset)
            co_return static_cast<astia::i64>(-EIO);

        std::memcpy(buffer, device.image.data() + offset, length);

        co_return static_cast<astia::i64>(length);
    }

    astia::core::task<astia::i64> device_write(void* context, const void* buffer,
                                               u32 length, u64 offset,
                                               astia::core::cltoken) {
        auto& device = *static_cast<memory_device*>(context);

        if (offset > device.image.size() || length > device.image.size() - offset)
            co_return static_cast<astia::i64>(-EIO);

        std::memcpy(device.image.data() + offset, buffer, length);

        co_return static_cast<astia::i64>(length);
    }

    void device_service(void*) {}

    device_io make_io(memory_device& device) {
        device_io io{};

        io.read        = device_read;
        io.write       = device_write;
        io.service     = device_service;
        io.context     = &device;
        io.size        = device.image.size();
        io.sector_size = 512;

        return io;
    }

    template <typename T>
    astia::optional<T> drive(astia::core::task<T> task, memory_device& device) {
        task.resume();

        while (!task.done()) {
            device_service(&device);
        }

        if (task.failed())
            return task.error();

        return *task.value();
    }

    bool load_file(const char* path, std::vector<u8>& out) {
        std::FILE* file = std::fopen(path, "rb");
        if (file == nullptr)
            return false;

        u8 buffer[4096];

        while (true) {
            const usz read = std::fread(buffer, 1, sizeof buffer, file);

            for (usz i = 0; i < read; ++i) {
                out.push_back(buffer[i]);
            }

            if (read != sizeof buffer)
                break;
        }

        const bool ok = std::ferror(file) == 0;

        std::fclose(file);

        return ok;
    }

    bool save_file(const char* path, const std::vector<u8>& data) {
        std::FILE* file = std::fopen(path, "wb");
        if (file == nullptr)
            return false;

        const bool ok =
            data.empty() || std::fwrite(data.data(), 1, data.size(), file) == data.size();

        std::fclose(file);

        return ok;
    }

    astia::core::task<long> resolve(volume& disc, const char* path, node_record& out,
                                    astia::core::cltoken token) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        u32 current = disc.root_cluster();

        const char* cursor = path;

        while (*cursor != '\0') {
            while (*cursor == '/') {
                ++cursor;
            }

            if (*cursor == '\0')
                break;

            char component[256]{};
            u32  length = 0;

            while (*cursor != '\0' && *cursor != '/') {
                if (length + 1 >= sizeof component)
                    co_return -ENAMETOOLONG;

                component[length++] = *cursor++;
            }

            component[length] = '\0';

            node_record found;

            if (co_await checked(astia::fat::directory::find(disc, current, component,
                                                             found, token)) != 0)
                co_return -ENOENT;

            current = found.start_cluster;

            if (*cursor == '\0' || (cursor[1] == '\0' && *cursor == '/'))
                out = found;
        }

        co_return 0;
    }

    astia::core::task<long> read_file(volume& disc, const node_record& node,
                                      std::vector<u8>& out, astia::core::cltoken token) {
        if (node.is_directory())
            co_return -EISDIR;

        const u32 cluster_bytes = disc.cluster_bytes();

        u32 cluster = node.start_cluster;

        if (node.size != 0 && !disc.valid_cluster(cluster))
            co_return -EIO;

        u64 position = 0;

        while (position < node.size) {
            const u32 span = static_cast<u32>(node.size - position < cluster_bytes
                                                  ? node.size - position
                                                  : cluster_bytes);
            const usz base = out.size();

            out.resize(base + span);

            if (!co_await checked(disc.read_bytes_async(disc.cluster_offset(cluster),
                                                        out.data() + base, span, token)))
                co_return -EIO;

            position += span;

            if (position < node.size) {
                u32 next = 0;

                if (!co_await checked(disc.next_cluster_async(cluster, next, token)))
                    co_return -EIO;

                cluster = next;
            }
        }

        co_return 0;
    }
} // namespace

int main(int argc, char** argv) {
    if (argc < 4 || (argc - 2) % 2 != 0) {
        std::printf("usage: %s <image> <path> <expected-file> [<path> <file> ...]\n",
                    argv[0]);

        return 2;
    }

    memory_device device;

    if (!load_file(argv[1], device.image) || device.image.empty()) {
        std::printf("cannot read image %s\n", argv[1]);

        return 1;
    }

    volume disc;

    if (!disc.open(make_io(device), true)) {
        std::printf("mount failed (bits=%u)\n", disc.fat_bits());

        return 1;
    }

    for (int argument = 2; argument + 1 < argc; argument += 2) {
        std::vector<u8> expected;

        if (!load_file(argv[argument + 1], expected)) {
            std::printf("cannot read expected payload %s\n", argv[argument + 1]);

            return 1;
        }

        node_record node;

        auto resolved = drive(resolve(disc, argv[argument], node, {}), device);

        if (!resolved || resolved.value != 0) {
            std::printf("resolve failed: %s\n", argv[argument]);

            return 1;
        }

        std::vector<u8> content;

        auto read = drive(read_file(disc, node, content, {}), device);

        if (!read || read.value != 0 || content != expected) {
            std::printf("content mismatch for %s (%zu vs %zu bytes)\n", argv[argument],
                        content.size(), expected.size());

            return 1;
        }
    }

    // Create /NEWDIR and /NEWDIR/NEW.TXT through the same on-disk layer.
    u32 new_dir = 0;

    auto allocated = drive(disc.allocate_cluster_async(0, new_dir, {}), device);

    if (!allocated || !allocated.value) {
        std::printf("new directory allocation failed\n");

        return 1;
    }

    auto initialized =
        drive(astia::fat::directory::initialize(disc, new_dir, disc.root_cluster(), {}),
              device);

    node_record created;

    auto added = drive(astia::fat::directory::add(disc, disc.root_cluster(), "NEWDIR",
                                                  0x10, new_dir, 0, created, {}),
                       device);

    if (!initialized || initialized.value != 0 || !added || added.value != 0) {
        std::printf("new directory creation failed\n");

        return 1;
    }

    const char* payload = "written by fat_image_tool";

    node_record new_file;

    u32 data_cluster = 0;

    auto data_allocated = drive(disc.allocate_cluster_async(0, data_cluster, {}), device);

    if (!data_allocated || !data_allocated.value) {
        std::printf("new file data allocation failed\n");

        return 1;
    }

    auto file_added = drive(astia::fat::directory::add(disc, new_dir, "NEW.TXT", 0x20,
                                                       data_cluster, 0, new_file, {}),
                            device);

    if (!file_added || file_added.value != 0) {
        std::printf("new file creation failed\n");

        return 1;
    }

    const u32 payload_length = 25;

    auto written =
        drive(disc.write_bytes_async(disc.cluster_offset(new_file.start_cluster), payload,
                                     payload_length, {}),
              device);

    if (!written || !written.value) {
        std::printf("new file write failed\n");

        return 1;
    }

    node_record reloaded;

    auto reload = drive(astia::fat::directory::read_node(
                            disc, new_dir, new_file.entry_index, reloaded, {}),
                        device);

    if (!reload || reload.value != 0) {
        std::printf("new file reload failed\n");

        return 1;
    }

    reloaded.size = payload_length;

    if (!drive(astia::fat::directory::update(disc, reloaded, {}), device)) {
        std::printf("new file size update failed\n");

        return 1;
    }

    std::vector<u8> roundtrip;

    auto reread = drive(read_file(disc, reloaded, roundtrip, {}), device);

    if (!reread || reread.value != 0 || roundtrip.size() != payload_length ||
        std::memcmp(roundtrip.data(), payload, payload_length) != 0) {
        std::printf("new file round-trip failed\n");

        return 1;
    }

    if (!disc.sync()) {
        std::printf("sync failed\n");

        return 1;
    }

    if (!save_file(argv[1], device.image)) {
        std::printf("cannot write image back\n");

        return 1;
    }

    std::printf("fat_image_tool: ok (bits=%u)\n", disc.fat_bits());

    return 0;
}
