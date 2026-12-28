#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/resource_limits.hpp>

void* operator new(astia::usz size, void* where) noexcept;

namespace astia::di {
    context*        active_context = nullptr;
    failure_handler on_failure     = nullptr;
} // namespace astia::di

namespace astia::init {
    context& boot_context() {
        alignas(context) static u8 storage[sizeof(context)]{};

        return *::new (static_cast<void*>(storage)) context{};
    }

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

        /// Which phases one run covers.  The full plan is always built, so a
        /// late step can name any earlier step as a dependency.
        enum class phase_filter : u8 { all, before_late, late };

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
                        if (!visit(p, i)) {
                            // The caller panics without draining the log.
                            astia::log::flush();

                            return false;
                        }
                    }
                }
            }

            return true;
        }

        core::task<void> execute(plan& p, context& ctx, phase_filter filter) {
            bool failed = false;

            for (usz k = 0; k < p.emitted; ++k) {
                const usz index = p.order[k];

                const step& s = p.steps[index];

                if (filter == phase_filter::before_late && s.level == phase::late)
                    continue;

                if (filter == phase_filter::late && s.level != phase::late) {
                    // The first run already executed every earlier phase; this
                    // run assumes it succeeded (the boot flow stops otherwise).
                    p.status[index] = state::ok;

                    continue;
                }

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

                // Step bodies log without an explicit flush; drain them before
                // moving on so a later step cannot leave them pending.
                astia::log::flush();

                p.status[index] = ok ? state::ok : state::failed;

                if (!ok) {
                    log_line(log::level::error, "FAILED %s", s.name);

                    if (!s.optional)
                        failed = true;
                }
            }

            if (failed)
                astia::log::flush();

            co_return failed ? error_t::eio : error_t::enone;
        }
    } // namespace

    namespace {
        core::task<void> run_plan(const step* first, const step* last, context& ctx,
                                  phase_filter filter) {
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

            co_return co_await execute(p, ctx, filter);
        }
    } // namespace

    core::task<void> run_steps(const step* first, const step* last, context& ctx) {
        co_return co_await run_plan(first, last, ctx, phase_filter::all);
    }

#ifndef ASTIA_HOST_TEST
    // Populated by the linker script around the .initcall input sections.
    extern "C" const step __init_steps_start[];
    extern "C" const step __init_steps_end[];

    core::task<void> run(context& ctx) {
        if (__init_steps_end - __init_steps_start == 0) {
            logs::error("init no steps registered");

            co_return error_t::enone;
        }

        co_return co_await run_plan(__init_steps_start, __init_steps_end, ctx,
                                    phase_filter::before_late);
    }

    core::task<void> run_late(context& ctx) {
        co_return co_await run_plan(__init_steps_start, __init_steps_end, ctx,
                                    phase_filter::late);
    }
#endif
} // namespace astia::init

namespace astia::di {
    core::task<void> step_di(init::context& context) {
        install(context);

        co_return error_t::enone;
    }
} // namespace astia::di

ASTIA_INIT_STEP(early, di, astia::di::step_di)
