#include <astia/core/task.hpp>
#include <astia/fs/namespace.hpp>
#include <astia/mm/heap.hpp>
#include <astia/strings.hpp>

#include "path_service.hpp"

#include <new>

namespace astia::fs::path_service {
    namespace {
        u32 length_of(const char* value) {
            u32 length = 0;

            while (value != nullptr && value[length] != '\0') {
                ++length;
            }

            return length;
        }

        struct resolve_scratch {
            char pending[path_max * 2];
            char result[path_max];
            char component[path_max];
            char target[path_max];
            char combined[path_max * 2];
        };

        class resolve_scratch_owner {
            public:
            explicit resolve_scratch_owner(resolve_scratch* value) : _value(value) {}

            ~resolve_scratch_owner() {
                if (_value != nullptr)
                    mm::heap::free(_value);
            }

            resolve_scratch_owner(const resolve_scratch_owner&)            = delete;
            resolve_scratch_owner& operator=(const resolve_scratch_owner&) = delete;

            resolve_scratch* get() const {
                return _value;
            }

            private:
            resolve_scratch* _value;
        };
    } // namespace

    core::task<long> resolve_from_async(const char* root, const char* path, char* buffer,
                                        u32 capacity, bool follow_final,
                                        core::cltoken token) {
        if (root == nullptr || root[0] != '/' || path == nullptr || buffer == nullptr ||
            capacity == 0 || path[0] != '/')
            co_return -EINVAL;

        const u32 root_length = length_of(root);

        if (root_length == 0 || root_length >= path_max ||
            (root_length > 1 && root[root_length - 1] == '/'))
            co_return -EINVAL;

        auto memory = mm::heap::alloc(sizeof(resolve_scratch));
        if (!memory)
            co_return -ENOMEM;

        auto* storage = ::new (static_cast<void*>(memory.value)) resolve_scratch{};
        resolve_scratch_owner owner(storage);

        char(&pending)[path_max * 2]  = storage->pending;
        char(&result)[path_max]       = storage->result;
        char(&component)[path_max]    = storage->component;
        char(&target)[path_max]       = storage->target;
        char(&combined)[path_max * 2] = storage->combined;

        u32 plen = 0, rlen = root_length, links = 0;
        u32 path_length = 0;

        while (path[path_length] != '\0') {
            ++path_length;
        }

        const bool trailing_slash = path_length != 0 && path[path_length - 1] == '/';

        for (u32 i = 0; i < root_length; ++i) {
            result[i] = root[i];
        }

        result[root_length] = '\0';

        for (u32 i = 0; path[i] != '\0'; ++i) {
            if (plen + 1 >= sizeof pending)
                co_return -ENAMETOOLONG;

            pending[plen++] = path[i];
        }

        pending[plen] = '\0';

        while (true) {
            if (token.canceled())
                co_return -ECANCELED;

            u32 start = 0;

            while (start < plen && pending[start] == '/') {
                ++start;
            }

            if (start == plen)
                break;

            u32 end = start;

            while (end < plen && pending[end] != '/') {
                ++end;
            }

            u32 clen = end - start;
            if (clen >= path_max)
                co_return -ENAMETOOLONG;

            for (u32 i = 0; i < clen; ++i) {
                component[i] = pending[start + i];
            }

            component[clen] = '\0';

            for (u32 i = end; i <= plen; ++i) {
                pending[i - end] = pending[i];
            }

            plen -= end;

            while (plen != 0 && pending[0] == '/') {
                for (u32 i = 0; i < plen; ++i) {
                    pending[i] = pending[i + 1];
                }

                --plen;
            }

            if (string_equal(component, "."))
                continue;

            if (string_equal(component, "..")) {
                if (rlen > root_length) {
                    --rlen;

                    while (rlen > root_length && result[rlen - 1] != '/') {
                        --rlen;
                    }

                    // Drop the separator too: the parent of "/tmp/foo" is
                    // "/tmp", not "/tmp/". Leaving the slash makes the next
                    // component resolve as "//x" and the parent check fail
                    // against filesystems that match paths exactly.
                    if (rlen > root_length && result[rlen - 1] == '/')
                        --rlen;

                    result[rlen] = '\0';
                }

                continue;
            }

            if (rlen > 1) {
                auto            parent_type = co_await fs::node_type(result, token);
                const file_type parent =
                    parent_type ? parent_type.value : directory_unknown;

                if (parent != directory_dir)
                    co_return parent == directory_unknown ? -ENOENT : -ENOTDIR;
            }

            const u32 parent_len = rlen;

            if (rlen > 1)
                result[rlen++] = '/';

            if (rlen + clen >= sizeof result)
                co_return -ENAMETOOLONG;

            for (u32 i = 0; i < clen; ++i) {
                result[rlen++] = component[i];
            }

            result[rlen] = '\0';

            const bool last = plen == 0;

            bool is_link = false;

            if (!last || follow_final) {
                auto link_type = co_await fs::node_type(result, token);

                is_link = link_type && link_type.value == directory_lnk;
            }

            if (is_link) {
                if (++links > 16)
                    co_return -ELOOP;

                auto link =
                    co_await fs::read_symlink(result, target, sizeof target, token);
                if (!link)
                    co_return static_cast<long>(error_errno(link.error));

                const long n = link.value;
                if (n < 0)
                    co_return n;

                const u32 target_len = length_of(target);
                if (target_len == 0)
                    co_return -ENOENT;

                u32 tail = 0;

                while (pending[tail] != '\0') {
                    ++tail;
                }

                const u32 combined_len = target_len + (tail ? tail + 1 : 0);

                if (combined_len >= sizeof combined)
                    co_return -ENAMETOOLONG;

                for (u32 i = 0; i < target_len; ++i) {
                    combined[i] = target[i];
                }

                if (tail != 0) {
                    combined[target_len] = '/';

                    for (u32 i = 0; i <= tail; ++i) {
                        combined[target_len + 1 + i] = pending[i];
                    }
                }
                else {
                    combined[combined_len] = '\0';
                }

                plen = combined_len;

                for (u32 i = 0; i <= plen; ++i) {
                    pending[i] = combined[i];
                }

                if (target[0] == '/') {
                    rlen = root_length;

                    for (u32 i = 0; i < root_length; ++i) {
                        result[i] = root[i];
                    }
                }
                else {
                    rlen = parent_len;
                }

                result[rlen] = '\0';
            }
        }

        if (trailing_slash) {
            auto            final      = co_await fs::node_type(result, token);
            const file_type final_type = final ? final.value : directory_unknown;

            if (final_type == directory_unknown)
                co_return -ENOENT;

            if (final_type != directory_dir)
                co_return -ENOTDIR;
        }

        if (rlen + 1 > capacity)
            co_return -ENAMETOOLONG;

        for (u32 i = 0; i <= rlen; ++i) {
            buffer[i] = result[i];
        }

        co_return 0;
    }
} // namespace astia::fs::path_service
