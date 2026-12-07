#include <astia/dev/blk/partitions.hpp>

#include "test.hpp"

#include <cstring>

namespace {
    constexpr astia::u32 sector = 512;

    class fake_disk final : public astia::dev::blk::blkdev {
        public:
        fake_disk(astia::u8* image, astia::u64 bytes)
            : blkdev("fake", bytes, sector), _image(image), _size(bytes) {}

        astia::u64 last_submit_offset = ~astia::u64{0};

        long submit(astia::io::request& request) override {
            last_submit_offset = request.offset();

            return static_cast<long>(request.length());
        }

        protected:
        long read_blocks(void* buffer, astia::u32 length, astia::u64 offset) override {
            if (offset > _size || length > _size - offset)
                return -1;

            std::memcpy(buffer, _image + offset, length);

            return static_cast<long>(length);
        }

        long write_blocks(const void* buffer, astia::u32 length,
                          astia::u64 offset) override {
            if (offset > _size || length > _size - offset)
                return -1;

            std::memcpy(_image + offset, buffer, length);

            return static_cast<long>(length);
        }

        private:
        astia::u8* _image;
        astia::u64 _size;
    };

    void put32(astia::u8* p, astia::u32 value) {
        p[0] = static_cast<astia::u8>(value);
        p[1] = static_cast<astia::u8>(value >> 8);
        p[2] = static_cast<astia::u8>(value >> 16);
        p[3] = static_cast<astia::u8>(value >> 24);
    }

    void put64(astia::u8* p, astia::u64 value) {
        put32(p, static_cast<astia::u32>(value));
        put32(p + 4, static_cast<astia::u32>(value >> 32));
    }

    void mbr_entry(astia::u8* image, astia::u32 index, astia::u8 type,
                   astia::u32 first_lba, astia::u32 sectors) {
        astia::u8* entry = image + 446 + index * 16;

        entry[4] = type;

        put32(entry + 8, first_lba);
        put32(entry + 12, sectors);
    }

    void finish_mbr(astia::u8* image) {
        image[510] = 0x55;
        image[511] = 0xaa;
    }
} // namespace

ASTIA_TEST(partition_scan_mbr_primary_entries) {
    astia::u8                        image[64 * 1024]{};
    astia::dev::blk::partition_entry entries[4]{};

    mbr_entry(image, 0, 0x83, 8, 16);
    mbr_entry(image, 1, 0x82, 32, 16);
    finish_mbr(image);

    fake_disk disk(image, sizeof image);

    ASTIA_CHECK(astia::dev::blk::scan_partitions(disk, entries, 4) == 2);
    ASTIA_CHECK(entries[0].offset == 8ull * sector);
    ASTIA_CHECK(entries[0].size == 16ull * sector);
    ASTIA_CHECK(entries[1].offset == 32ull * sector);
    ASTIA_CHECK(entries[1].size == 16ull * sector);
}

ASTIA_TEST(partition_scan_gpt_after_protective_mbr) {
    astia::u8                        image[64 * 1024]{};
    astia::dev::blk::partition_entry entries[4]{};

    mbr_entry(image, 0, 0xEE, 1, 63);
    finish_mbr(image);

    astia::u8* header = image + sector;

    header[0] = 'E';
    header[1] = 'F';
    header[2] = 'I';
    header[3] = ' ';

    put64(header + 72, 2); // entry LBA
    put32(header + 80, 4); // entry count
    put32(header + 84, 128);

    astia::u8* gpt = image + 2 * sector;

    gpt[0] = 0x01;

    put64(gpt + 32, 64);
    put64(gpt + 40, 127);

    fake_disk disk(image, sizeof image);

    ASTIA_CHECK(astia::dev::blk::scan_partitions(disk, entries, 4) == 1);
    ASTIA_CHECK(entries[0].offset == 64ull * sector);
    ASTIA_CHECK(entries[0].size == 64ull * sector);
}

ASTIA_TEST(partition_scan_rejects_missing_signature) {
    astia::u8                        image[64 * 1024]{};
    astia::dev::blk::partition_entry entries[4]{};

    fake_disk disk(image, sizeof image);

    ASTIA_CHECK(astia::dev::blk::scan_partitions(disk, entries, 4) == 0);
}

ASTIA_TEST(partition_window_offsets_reads_and_writes) {
    astia::u8 image[16 * 1024]{};

    for (astia::u32 i = 0; i < sizeof image; ++i) {
        image[i] = static_cast<astia::u8>(i);
    }

    fake_disk                         disk(image, sizeof image);
    astia::dev::blk::partition_blkdev part(disk, 4 * sector, 4 * sector);

    astia::u8 read[512]{};

    ASTIA_CHECK(part.read(read, sizeof read, 0) == static_cast<long>(sizeof read));
    ASTIA_CHECK(read[0] == image[4 * sector]);
    ASTIA_CHECK(read[511] == image[4 * sector + 511]);

    astia::u8 write[512]{};

    std::memset(write, 0x5a, sizeof write);

    ASTIA_CHECK(part.write(write, sizeof write, 512) == static_cast<long>(512));
    ASTIA_CHECK(image[5 * sector] == 0x5a);
    ASTIA_CHECK(image[4 * sector] == static_cast<astia::u8>(4 * sector));
}

ASTIA_TEST(partition_window_translates_async_offset_once) {
    astia::u8                         image[16 * 1024]{};
    fake_disk                         disk(image, sizeof image);
    astia::dev::blk::partition_blkdev part(disk, 4 * sector, 4 * sector);

    astia::u8          buffer[512]{};
    astia::io::request request(buffer, sizeof buffer, 512, 0,
                               astia::io::direction::input);

    ASTIA_CHECK(part.submit(request) == static_cast<long>(sizeof buffer));
    ASTIA_CHECK(disk.last_submit_offset == 4 * sector + 512);

    // A parked re-drive must not add the base again.
    ASTIA_CHECK(part.submit(request) == static_cast<long>(sizeof buffer));
    ASTIA_CHECK(disk.last_submit_offset == 4 * sector + 512);
}
