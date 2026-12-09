#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/resource_limits.hpp>

namespace astia::init {
    namespace {
#ifndef ASTIA_HOST_TEST
        /// This module's log source.
        using logs = astia::log::context<"init">;

        /// One line for one step.  The context already says `init`; the
        /// severity names itself, so a skipped or failed step is no longer
        /// reported at the level of a step that ran.
        void log_line(log::level severity, const char* format, const char* name) {
            logs::print(severity, format, name);
        }
#else
        // Host tests exercise the ordering rules only; diagnostics are silent.
        void log_line(log::level, const char*, const char*) {}
#endif

        // The step table is bounded by a fixed size so the ordering pass needs
        // no dynamic allocation (it runs before, and independent of, the frame
        // allocator).
        constexpr usz max_steps = astia::resource_limits::policy::init_steps;

        enum class state : u8 { pending, ok, failed, skipped };

        bool names_equal(const char* a, const char* b) {
            while (*a != '\0' && *a == *b) {
                ++a;
                ++b;
            }

            return *a == *b;
        }

        isz find(const step* steps, usz count, const char* name) {
            for (usz i = 0; i < count; ++i) {
                if (names_equal(steps[i].name, name))
                    return static_cast<isz>(i);
            }

            return -1;
        }

        struct plan {
            const step* steps = nullptr;
            usz         count = 0;
            usz         order[max_steps]{};
            state       status[max_steps]{};
            u8          color[max_steps]{}; // 0 unvisited, 1 on stack, 2 emitted
            usz         emitted = 0;
        };

        // Depth-first post-order: emit every dependency before its dependent.
        // Grey nodes catch cycles.
        bool visit(plan& p, usz index) {
            if (p.color[index] == 2)
                return true;

            if (p.color[index] == 1) {
                log_line(log::level::error, "dependency cycle at %s",
                         p.steps[index].name);

                return false;
            }

            p.color[index] = 1;

            const step& s = p.steps[index];

            for (const char* const* deps = s.needs; deps != nullptr && *deps != nullptr;
                 ++deps) {
                const isz dep = find(p.steps, p.count, *deps);
                if (dep < 0) {
                    log_line(log::level::error, "unknown dependency %s", *deps);

                    return false;
                }

                if (!visit(p, static_cast<usz>(dep)))
                    return false;
            }

            for (const char* const* deps = s.after; deps != nullptr && *deps != nullptr;
                 ++deps) {
                const isz dep = find(p.steps, p.count, *deps);
                if (dep < 0) {
                    log_line(log::level::error, "unknown ordering %s", *deps);

                    return false;
                }

                if (!visit(p, static_cast<usz>(dep)))
                    return false;
            }

            p.color[index]       = 2;
            p.order[p.emitted++] = index;

            return true;
        }

        // Seed the DFS by phase so unordered steps keep a stable, coarse
        // order; explicit edges override it.
        bool topological(plan& p) {
            constexpr phase phases[] = {
                phase::early,      phase::memory, phase::devices,
                phase::subsystems, phase::late,
            };

            for (phase level : phases) {
                for (usz i = 0; i < p.count; ++i) {
                    if (p.steps[i].level == level && p.color[i] == 0) {
                        if (!visit(p, i))
                            return false;
                    }
                }
            }

            return true;
        }

        core::task<void> execute(plan& p, context& ctx) {
            bool failed = false;

            for (usz k = 0; k < p.emitted; ++k) {
                const usz index = p.order[k];

                const step& s = p.steps[index];

                bool missing = false;

                for (const char* const* deps = s.needs;
                     deps != nullptr && *deps != nullptr; ++deps) {
                    const isz dep = find(p.steps, p.count, *deps);

                    if (dep < 0 || p.status[static_cast<usz>(dep)] != state::ok) {
                        missing = true;

                        break;
                    }
                }

                if (missing) {
                    p.status[index] = state::skipped;

                    log_line(log::level::warning, "skip %s", s.name);

                    if (!s.optional)
                        failed = true;

                    continue;
                }

                log_line(log::level::info, "%s", s.name);
                astia::log::flush();

                bool ok = false;

                if (s.fn != nullptr) {
                    const auto result = co_await s.fn(ctx);

                    ok = result == error_t::enone;
                }

                p.status[index] = ok ? state::ok : state::failed;

                if (!ok) {
                    log_line(log::level::error, "FAILED %s", s.name);

                    if (!s.optional)
                        failed = true;
                }
            }

            co_return failed ? error_t::eio : error_t::enone;
        }
    } // namespace

    core::task<void> run_steps(const step* first, const step* last, context& ctx) {
        const usz count = static_cast<usz>(last - first);
        if (count == 0)
            co_return error_t::enone;

        if (count > max_steps) {
            logs::error("init too many steps");

            co_return error_t::eio;
        }

        plan p;

        p.steps = first;
        p.count = count;

        if (!topological(p))
            co_return error_t::eio;

        co_return co_await execute(p, ctx);
    }

#ifndef ASTIA_HOST_TEST
    // Populated by the linker script around the .initcall input sections.
    extern "C" const step __init_steps_start[];
    extern "C" const step __init_steps_end[];

    namespace {
        /// Run either everything but the late phase (the normal boot) or only
        /// the late phase (after the scheduler and interrupts are up).  The
        /// two calls are sequential, so one static copy of the filtered range
        /// keeps run_steps' contiguous span without using the kernel stack.
        core::task<void> run_phase(context& ctx, bool late) {
            const usz count = static_cast<usz>(__init_steps_end - __init_steps_start);
            if (count > max_steps)
                co_return error_t::eio;

            static step selected[max_steps];

            usz selected_count = 0;

            for (usz index = 0; index < count; ++index) {
                if ((__init_steps_start[index].level == phase::late) == late)
                    selected[selected_count++] = __init_steps_start[index];
            }

            co_return co_await run_steps(selected, selected + selected_count, ctx);
        }
    } // namespace

    core::task<void> run(context& ctx) {
        if (__init_steps_end - __init_steps_start == 0) {
            logs::error("init no steps registered");

            co_return error_t::enone;
        }

        co_return co_await run_phase(ctx, false);
    }

    core::task<void> run_late(context& ctx) {
        co_return co_await run_phase(ctx, true);
    }
#endif
} // namespace astia::init
