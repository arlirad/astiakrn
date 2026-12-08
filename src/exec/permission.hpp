#pragma once

#include <astia/api/errno.h>
#include <astia/fs.hpp>

#include "proc/process.hpp"
#include "proc/search_permission.hpp"

namespace astia::exec {
    inline bool exec_permission_denied(const proc::process& owner, const char* path) {
        const fs::file_mode mode = fs::node_mode(path);

        return mode.exists() &&
               !owner.can_access(mode, fs::node_uid(path), fs::node_gid(path),
                                 fs::permission_bits::execute);
    }

    inline i64 exec_search_permission(const proc::process& owner, const char* path) {
        char root[fs::path_max]{};

        const i64 root_rc = owner.copy_root(root, sizeof root);
        if (root_rc < 0)
            return root_rc;

        const proc::process_search_permission search(owner);

        return fs::check_search(root, path, &search, false);
    }

    inline i64 exec_path_check(const proc::process& owner, const char* path) {
        const i64 search_rc = exec_search_permission(owner, path);
        if (search_rc < 0)
            return search_rc;

        return exec_permission_denied(owner, path) ? -EACCES : 0;
    }

    inline core::task<bool> exec_permission_denied_async(const proc::process& owner,
                                                         const char*          path) {
        fs::node_metadata info{};

        auto result = co_await fs::node_info(path, info);

        if (!result || result.value != 0)
            co_return false;

        co_return !owner.can_access(info.mode, info.uid, info.gid,
                                    fs::permission_bits::execute);
    }

    inline core::task<i64> exec_search_permission_async(const proc::process& owner,
                                                        const char*          path) {
        char root[fs::path_max]{};

        const i64 root_rc = owner.copy_root(root, sizeof root);
        if (root_rc < 0)
            co_return root_rc;

        const proc::process_search_permission_async search(owner);

        auto result = co_await fs::check_search_async(root, path, &search, false);

        co_return result ? result.value : static_cast<i64>(error_errno(result.error));
    }

    inline core::task<i64> exec_path_check_async(const proc::process& owner,
                                                 const char*          path) {
        auto search = co_await exec_search_permission_async(owner, path);

        const i64 search_rc =
            search ? search.value : static_cast<i64>(error_errno(search.error));
        if (search_rc < 0)
            co_return search_rc;

        auto denied = co_await exec_permission_denied_async(owner, path);

        co_return denied&& denied.value ? -EACCES : 0;
    }
} // namespace astia::proc
