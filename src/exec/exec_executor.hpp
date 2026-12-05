#pragma once

#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/task.hpp>
#include <astia/fs/open_file.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::proc {
    class process;

    /// One step in the exec pipeline.  A registered executor looks at the
    /// file (its magic and, for scripts, its first line) and either claims it
    /// — returning a terminal plan that names the ELF image to load — or
    /// rewrites the request to another image (a shebang interpreter) and lets
    /// the pipeline run again.
    namespace exec {
        inline constexpr u32 max_executors     = 8;
        inline constexpr u32 max_shebang_depth = 4;

        struct request {
            const process&           caller;
            const char*              path;
            mm::shptr<fs::open_file> file;
            usz                      size;
            char* const*             argv;
            core::cltoken            token;
            u32                      depth;
        };

        struct plan {
            mm::shptr<fs::open_file> file;
            usz                      size       = 0;
            const char*              path       = nullptr; ///< path of `file`
            char* const*             argv       = nullptr;
            char**                   owned_argv = nullptr; ///< released by exec
            char*                    owned_path = nullptr; ///< interpreter path/arg
            u32                      depth      = 0;
            bool                     terminal   = false;

            explicit operator bool() const {
                return static_cast<bool>(file);
            }
        };

        /// A strategy that can claim an image or rewrite the request to its
        /// interpreter.  Executors are statically lived and registered once
        /// during boot; the pipeline owns no executor instances.
        class executor {
            public:
            explicit constexpr executor(const char* name) : _name(name) {}

            virtual ~executor() = default;

            executor(const executor&)            = delete;
            executor& operator=(const executor&) = delete;

            const char* name() const {
                return _name;
            }

            virtual core::task<plan> prepare(const request& value) const = 0;

            private:
            const char* _name;
        };

        /// Add a strategy to the pipeline.  Executors are static-lived and
        /// are consulted in registration order.
        bool register_executor(const executor* value);

        /// Install the built-in ELF and shebang strategies.  Idempotent.
        void register_builtin_executors();

        /// Ask each strategy in turn; the first valid plan wins.
        core::task<plan> prepare(const request& value);
    } // namespace exec
} // namespace astia::proc
