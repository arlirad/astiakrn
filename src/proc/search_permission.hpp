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
} // namespace astia::proc
