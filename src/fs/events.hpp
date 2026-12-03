#pragma once

#include <astia/core/hook.hpp>

namespace astia::fs::events {
    /// Emitted after openat has resolved and checked its pathname, just
    /// before the backend binds a node.  Fault-injection tests swap the
    /// target here to prove the check and the open observe one identity.
    struct open_checked : core::hook::event<open_checked, const char*> {};

    /// Emitted after unlinkat has resolved and checked its pathname, just
    /// before the VFS removes the node.  Fault-injection tests swap the
    /// target here to prove the check and the removal observe one identity.
    struct unlink_checked : core::hook::event<unlink_checked, const char*> {};

    /// Emitted after chown has resolved and checked its pathname, just before
    /// the backend applies the ownership change.  Fault-injection tests swap
    /// the target here to prove the check and the change observe one identity.
    struct chown_checked : core::hook::event<chown_checked, const char*> {};

    /// Emitted after chmod has resolved and checked its pathname, just before
    /// the backend applies the mode change.  Fault-injection tests swap the
    /// target here to prove the check and the change observe one identity.
    struct chmod_checked : core::hook::event<chmod_checked, const char*> {};

    /// Emitted after mkdirat has resolved and checked its pathname, just before
    /// the backend publishes the directory with its final owner.  There is no
    /// second pathname operation afterwards, so a fault-injection test that
    /// plants a replacement here proves the replacement is refused instead of
    /// being chowned.
    struct mkdir_checked : core::hook::event<mkdir_checked, const char*> {};

    /// Emitted after mkfifo has resolved and checked its pathname, just before
    /// the backend publishes the FIFO.  Same fault-injection contract as
    /// mkdir_checked.
    struct mkfifo_checked : core::hook::event<mkfifo_checked, const char*> {};

    /// Emitted after symlinkat has resolved and checked its pathname, just
    /// before the backend publishes the link with its final owner.  There is
    /// no second pathname operation afterwards, so a fault-injection test that
    /// plants a replacement here proves the replacement is refused instead of
    /// being chowned.
    struct symlink_checked : core::hook::event<symlink_checked, const char*> {};

    /// Emitted after renameat has resolved and checked both pathnames, just
    /// before the VFS renames the source node.  Fault-injection tests swap the
    /// source here to prove the check and the rename observe one identity.
    struct rename_checked : core::hook::event<rename_checked, const char*> {};
} // namespace astia::fs::events
