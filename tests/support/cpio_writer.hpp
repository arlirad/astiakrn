#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

#include <cstring>
#include <utility>
#include <vector>

namespace astia_test {
    /// Minimal `newc` archive writer for reader round-trip tests.  It emits
    /// exactly the fields the kernel parser consumes, so tests can build
    /// archives whose entries (zero-length regular files, empty child
    /// directories, zero-length links) cannot be produced by the host cpio.
    class cpio_writer {
        public:
        static constexpr astia::u32 type_regular   = 0100000;
        static constexpr astia::u32 type_directory = 0040000;
        static constexpr astia::u32 type_symlink   = 0120000;

        void add_regular(const char* name, astia::span<const astia::u8> data,
                         astia::u32 mode = type_regular | 0644) {
            add(name, mode, data.data(), data.size());
        }

        void add_empty_regular(const char* name, astia::u32 mode = type_regular | 0644) {
            add(name, mode, nullptr, 0);
        }

        void add_directory(const char* name, astia::u32 mode = type_directory | 0755) {
            add(name, mode, nullptr, 0);
        }

        void add_symlink(const char* name, const char* target,
                         astia::u32 mode = type_symlink | 0777) {
            add(name, mode, reinterpret_cast<const astia::u8*>(target),
                std::strlen(target));
        }

        void add_empty_symlink(const char* name, astia::u32 mode = type_symlink | 0777) {
            add(name, mode, nullptr, 0);
        }

        std::vector<astia::u8> finish() {
            add("TRAILER!!!", 0, nullptr, 0);

            return std::move(_bytes);
        }

        private:
        void add(const char* name, astia::u32 mode, const astia::u8* data,
                 astia::usz size) {
            const astia::usz name_size = std::strlen(name) + 1;

            append_header(mode, size, name_size);

            for (astia::usz i = 0; i < name_size; ++i) {
                _bytes.push_back(static_cast<astia::u8>(name[i]));
            }

            pad();

            for (astia::usz i = 0; i < size; ++i) {
                _bytes.push_back(data[i]);
            }

            pad();
        }

        void append_header(astia::u32 mode, astia::usz size, astia::usz name_size) {
            static constexpr char magic[] = "070701";

            for (char c : magic) {
                if (c == '\0')
                    break;

                _bytes.push_back(static_cast<astia::u8>(c));
            }

            append_field(_inode++);
            append_field(mode);
            append_field(0); // uid
            append_field(0); // gid
            append_field(1); // nlink
            append_field(0); // mtime
            append_field(static_cast<astia::u32>(size));
            append_field(0); // devmajor
            append_field(0); // devminor
            append_field(0); // rdevmajor
            append_field(0); // rdevminor
            append_field(static_cast<astia::u32>(name_size));
            append_field(0); // check
        }

        void append_field(astia::u32 value) {
            static constexpr char digits[] = "0123456789ABCDEF";

            for (int shift = 28; shift >= 0; shift -= 4) {
                _bytes.push_back(static_cast<astia::u8>(digits[(value >> shift) & 0xf]));
            }
        }

        void pad() {
            while (_bytes.size() % 4 != 0) {
                _bytes.push_back(0);
            }
        }

        std::vector<astia::u8> _bytes;
        astia::u32             _inode = 1;
    };
} // namespace astia_test
