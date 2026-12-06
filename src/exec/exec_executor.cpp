#include "exec/exec_executor.hpp"

#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/fs.hpp>
#include <astia/resource_limits.hpp>
#include <astia/span.hpp>

#include "proc/process.hpp"

#include <new>

namespace astia::proc::exec {
    namespace {
        const executor*               builtins[max_executors]{};
        u32                           builtin_count = 0;
        core::spinlock                registry_lock;
        constinit astia::atomic<bool> registered{false};

        bool separator(char value) {
            return value == ' ' || value == '\t';
        }

        bool line_end(char value) {
            return value == '\n' || value == '\r';
        }

        class elf_executor final : public executor {
            public:
            elf_executor() : executor("elf") {}

            core::task<plan> prepare(const request& value) const override;
        };

        class script_executor final : public executor {
            public:
            script_executor() : executor("script") {}

            core::task<plan> prepare(const request& value) const override;
        };

        core::task<plan> elf_executor::prepare(const request& value) const {
            if (!value.file || value.size < 4)
                co_return plan{};

            u8 magic[4]{};

            auto read = co_await value.file->read_exact(span<u8>(magic, sizeof magic), 0,
                                                        value.token);

            if (!read || read.value != 4)
                co_return plan{};

            if (magic[0] != 0x7f || magic[1] != 'E' || magic[2] != 'L' || magic[3] != 'F')
                co_return plan{};

            plan result{};

            result.file     = value.file;
            result.size     = value.size;
            result.path     = value.path;
            result.argv     = value.argv;
            result.depth    = value.depth;
            result.terminal = true;

            co_return result;
        }

        core::task<plan> script_executor::prepare(const request& value) const {
            if (!value.file || value.size < 2 || value.depth >= max_shebang_depth)
                co_return plan{};

            char header[256]{};
            usz  length = value.size < sizeof header ? value.size : sizeof header - 1;

            auto read = co_await value.file->read_exact(
                span<u8>(reinterpret_cast<u8*>(header), length), 0, value.token);

            if (!read || read.value != static_cast<i64>(length))
                co_return plan{};

            if (header[0] != '#' || header[1] != '!')
                co_return plan{};

            usz at = 2;

            while (at < length && (header[at] == ' ' || header[at] == '\t')) {
                ++at;
            }

            usz interpreter_end = at;

            while (interpreter_end < length && !separator(header[interpreter_end]) &&
                   !line_end(header[interpreter_end])) {
                ++interpreter_end;
            }

            if (interpreter_end == at)
                co_return plan{};

            char      interpreter[fs::path_max]{};
            const usz interpreter_length = interpreter_end - at;

            if (interpreter_length >= sizeof interpreter)
                co_return plan{};

            for (usz i = 0; i < interpreter_length; ++i) {
                interpreter[i] = header[at + i];
            }

            // A line longer than the header window continues past what we
            // read; Linux rejects such an image instead of guessing where the
            // interpreter ends.
            if (value.size > length) {
                bool terminated = false;

                for (usz i = 0; i < length; ++i) {
                    if (line_end(header[i])) {
                        terminated = true;

                        break;
                    }
                }

                if (!terminated)
                    co_return plan{};
            }

            usz argument_at = interpreter_end;

            while (argument_at < length && separator(header[argument_at])) {
                ++argument_at;
            }

            usz argument_end = argument_at;

            while (argument_end < length && !line_end(header[argument_end])) {
                ++argument_end;
            }

            const char* optional_argument =
                argument_end > argument_at ? &header[argument_at] : nullptr;

            const usz optional_length = argument_end - argument_at;

            char resolved[fs::path_max]{};

            auto resolved_result = co_await value.caller.resolve_path(
                interpreter, span<char>(resolved, sizeof resolved), true);

            if (!resolved_result || resolved_result.value < 0)
                co_return plan{};

            auto opened = co_await fs::open_path(resolved);

            if (!opened || !opened.value)
                co_return plan{};

            auto interpreter_file = opened.value;

            u32 original_arguments = 0;

            while (value.argv != nullptr && value.argv[original_arguments] != nullptr) {
                if (original_arguments == resource_limits::policy::argv_entries)
                    co_return plan{};

                ++original_arguments;
            }

            char** owned_argv = new (std::nothrow) char*[original_arguments + 4];
            char*  owned_path = new (std::nothrow) char[fs::path_max * 2];

            if (owned_argv == nullptr || owned_path == nullptr) {
                delete[] owned_argv;
                delete[] owned_path;

                co_return plan{};
            }

            usz path_length = 0;

            while (resolved[path_length] != '\0') {
                ++path_length;
            }

            for (usz i = 0; i <= path_length; ++i) {
                owned_path[i] = resolved[i];
            }

            u32 next = 0;

            owned_argv[next++] = owned_path;
            owned_argv[next++] =
                const_cast<char*>(value.path != nullptr ? value.path : "");

            if (optional_argument != nullptr) {
                char* argument = owned_path + path_length + 1;

                for (usz i = 0; i < optional_length; ++i) {
                    argument[i] = optional_argument[i];
                }

                argument[optional_length] = '\0';

                owned_argv[next++] = argument;
            }

            for (u32 i = 1; i < original_arguments; ++i) {
                owned_argv[next++] = value.argv[i];
            }

            owned_argv[next] = nullptr;

            plan result{};

            result.file       = static_cast<mm::shptr<fs::open_file>&&>(interpreter_file);
            result.size       = static_cast<usz>(result.file->size());
            result.path       = owned_path;
            result.argv       = owned_argv;
            result.owned_argv = owned_argv;
            result.owned_path = owned_path;
            result.depth      = value.depth + 1;
            result.terminal   = false;

            co_return result;
        }

        alignas(elf_executor) unsigned char elf_storage[sizeof(elf_executor)];
        alignas(script_executor) unsigned char script_storage[sizeof(script_executor)];
        elf_executor*    elf_strategy    = nullptr;
        script_executor* script_strategy = nullptr;
    } // namespace

    bool register_executor(const executor* value) {
        if (value == nullptr)
            return false;

        core::spinlock_guard guard(registry_lock);

        if (builtin_count >= max_executors)
            return false;

        for (u32 i = 0; i < builtin_count; ++i) {
            if (builtins[i] == value)
                return false;
        }

        builtins[builtin_count++] = value;

        return true;
    }

    void register_builtin_executors() {
        bool expected = false;

        if (!registered.compare_exchange_strong(expected, true,
                                                astia::memory_order::acq_rel,
                                                astia::memory_order::acquire))
            return;

        // Virtual strategies are constructed in static storage: the kernel
        // does not run global constructors, and the registry is boot-once.
        elf_strategy    = new (elf_storage) elf_executor();
        script_strategy = new (script_storage) script_executor();

        // Scripts first: their interpreter then goes through this same table,
        // so a script whose interpreter is another script still resolves.
        (void) register_executor(script_strategy);
        (void) register_executor(elf_strategy);
    }

    core::task<plan> prepare(const request& value) {
        const executor* strategies[max_executors]{};

        u32 count = 0;

        {
            core::spinlock_guard guard(registry_lock);

            count = builtin_count;

            for (u32 i = 0; i < count; ++i) {
                strategies[i] = builtins[i];
            }
        }

        for (u32 i = 0; i < count; ++i) {
            auto result = co_await strategies[i]->prepare(value);

            if (result && result.value.file)
                co_return static_cast<plan&&>(result.value);
        }

        co_return plan{};
    }
} // namespace astia::proc::exec
