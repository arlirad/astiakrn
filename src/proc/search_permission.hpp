#pragma once

#include <astia/fs.hpp>

#include "process.hpp"

namespace astia::proc {
    /// The access decision for entering an already-open directory: execute
    /// permission on the directory itself, decided against the caller's
    /// effective credentials.  Root bypasses the mode bits, matching the
    /// path-based search policy in process_search_permission.
    inline bool directory_searchable(const process&       caller,
                                     const fs::open_file& directory) {
        return caller.can_search(directory.mode(), directory.uid(), directory.gid());
    }

    class process_search_permission final : public fs::search_permission {
        public:
        explicit process_search_permission(const process& owner) : _owner(owner) {}

        bool allows(const char* directory) const override {
            if (directory == nullptr)
                return false;

            return _owner.can_search(fs::node_mode(directory), fs::node_uid(directory),
                                     fs::node_gid(directory));
        }

        private:
        const process& _owner;
    };

    /// Coroutine policy used by the async path walkers.  Each component's
    /// metadata is loaded through fs::node_info so a storage backend parks.
    class process_search_permission_async final : public fs::search_permission_async {
        public:
        explicit process_search_permission_async(const process& owner) : _owner(owner) {}

        core::task<bool> allows(const char* directory) const override {
            if (directory == nullptr)
                co_return false;

            fs::node_metadata info{};

            auto result = co_await fs::node_info(directory, info);
            if (!result || result.value != 0)
                co_return false;

            co_return _owner.can_search(info.mode, info.uid, info.gid);
        }

        private:
        const process& _owner;
    };
} // namespace astia::proc
