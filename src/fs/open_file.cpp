#include <astia/fs/open_file.hpp>
#include <astia/mm/share.hpp>

namespace astia::fs {
    void open_file::set_path(const char* path) {
        if (path == nullptr)
            return;

        auto storage = mm::share<detail::path_buffer>();
        if (!storage) {
            _path = {};

            return;
        }

        u32 i = 0;

        for (; i + 1 < path_max && path[i] != '\0'; ++i) {
            storage->text[i] = path[i];
        }

        storage->text[i] = '\0';

        _path = static_cast<mm::shptr<detail::path_buffer>&&>(storage);
    }
} // namespace astia::fs
