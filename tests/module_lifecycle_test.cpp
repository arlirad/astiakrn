#include <astia/arch/cpu.hpp>
#include <astia/core/resume_queue.hpp>
#include <astia/dev/capabilities.hpp>
#include <astia/di/context.hpp>
#include <astia/module.hpp>
#include <astia/resource_limits.hpp>

#include "../src/mod/module.hpp"
#include "../src/mod/module_symbols.hpp"
#include "support/interrupts_host.hpp"
#include "support/task_host.hpp"
#include "support/test.hpp"
#include <sys/mman.h>

#include <atomic>
#include <coroutine>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

extern "C" void* astia_task_context_get();
extern "C" void* astia_task_context_set(void* value);

#if defined(__clang__)
#define ASTIA_NO_SANITIZE_FUNCTION __attribute__((no_sanitize("function")))
#else
#define ASTIA_NO_SANITIZE_FUNCTION
#endif

extern unsigned char module_lifecycle_blob[];
extern unsigned int  module_lifecycle_blob_len;
extern unsigned char module_lifecycle_atexit_blob[];
extern unsigned int  module_lifecycle_atexit_blob_len;
extern unsigned char module_lifecycle_limit_blob[];
extern unsigned int  module_lifecycle_limit_blob_len;
extern unsigned char module_lifecycle_dso_blob[];
extern unsigned int  module_lifecycle_dso_blob_len;

extern "C" int       astia_test_cxa_atexit(void (*)(void*), void*, void*);
extern "C" void      astia_test_cxa_finalize(void*);
extern "C" int       astia_test_atexit(void (*)(void));
extern unsigned char module_lifecycle_no_fini_blob[];
extern unsigned int  module_lifecycle_no_fini_blob_len;
extern unsigned char module_lifecycle_priority_blob[];
extern unsigned int  module_lifecycle_priority_blob_len;
extern unsigned char module_lifecycle_wait_blob[];
extern unsigned int  module_lifecycle_wait_blob_len;
extern unsigned char module_lifecycle_reentrant_blob[];
extern unsigned int  module_lifecycle_reentrant_blob_len;
extern unsigned char module_lifecycle_module_api_blob[];
extern unsigned int  module_lifecycle_module_api_blob_len;
extern unsigned char module_intermodule_provider_blob[];
extern unsigned int  module_intermodule_provider_blob_len;
extern unsigned char module_intermodule_consumer_blob[];
extern unsigned int  module_intermodule_consumer_blob_len;
extern unsigned char module_lifecycle_reloc32_blob[];
extern unsigned int  module_lifecycle_reloc32_blob_len;

extern unsigned char module_lifecycle_async_blob[];
extern unsigned int  module_lifecycle_async_blob_len;

namespace {
    struct owner_lifetime_installer {
        owner_lifetime_installer() {
            astia::hw::set_owner_lifetime_hooks(
                {&astia::mod::hold_owner, &astia::mod::release_owner});
        }
    };

    owner_lifetime_installer owner_lifetime_installer_instance;

    struct loader_state {
        unsigned mapped                  = 0;
        unsigned unmapped                = 0;
        bool     resolve_enabled         = true;
        bool     check_registry_at_unmap = false;
        bool     registry_empty_at_unmap = true;
        void*    dso                     = nullptr;
    };

    bool registry_is_empty() {
        for (astia::u32 i = 0; i < astia::hw::driver_registry::max_drivers; ++i) {
            if (astia::di::current().resolve<astia::hw::driver_registry>()->valid(
                    astia::hw::driver_handle{i + 1}))
                return false;
        }

        return astia::di::current()
                   .resolve<astia::hw::driver_registry>()
                   ->driver_count() == 0;
    }

    struct observation {
        astia::mod::loaded_module const* current = nullptr;
        unsigned                         events[128]{};
        unsigned                         event_count      = 0;
        bool                             callbacks_pinned = true;
    };

    observation* active_observation = nullptr;

    class owner_test_info final : public astia::hw::device_info {
        public:
        explicit owner_test_info(astia::u32 value) : value_(value) {}

        astia::hw::bus_kind bus() const override {
            return astia::hw::bus_kind::unknown;
        }

        bool equals(const astia::hw::device_info& other) const override {
            return value_ == static_cast<const owner_test_info&>(other).value_;
        }

        private:
        astia::u32 value_;
    };

    class owner_test_driver final : public astia::hw::driver {
        public:
        const char* name() const override {
            return "module-owner-test";
        }

        bool match(const astia::hw::device_info&) const override {
            return true;
        }

        astia::core::task<astia::i64> probe(const astia::hw::device_info&) override {
            co_return 0;
        }

        astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
            co_return 0;
        }

        astia::core::task<void> stop(const astia::hw::device_info&) override {
            ++stop_calls;
            co_return astia::error_t::enone;
        }

        astia::core::task<void> remove(const astia::hw::device_info&) override {
            ++remove_calls;
            co_return remove_error;
        }

        int            stop_calls   = 0;
        int            remove_calls = 0;
        astia::error_t remove_error = astia::error_t::enone;
    };

    struct probe_gate {
        std::atomic<std::coroutine_handle<>> parked{};

        bool await_ready() const noexcept {
            return false;
        }

        void await_suspend(std::coroutine_handle<> handle) noexcept {
            parked.store(handle, std::memory_order_release);
        }

        void await_resume() const noexcept {}
    };

    class suspended_probe_driver final : public astia::hw::driver {
        public:
        explicit suspended_probe_driver(probe_gate& gate) : gate_(gate) {}

        const char* name() const override {
            return "suspended-probe";
        }

        bool match(const astia::hw::device_info&) const override {
            return true;
        }

        astia::core::task<astia::i64> probe(const astia::hw::device_info&) override {
            co_await gate_;

            co_return 0;
        }

        astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
            co_return 0;
        }

        astia::core::task<void> stop(const astia::hw::device_info&) override {
            ++stop_calls;

            co_return astia::error_t::enone;
        }

        astia::core::task<void> remove(const astia::hw::device_info&) override {
            ++remove_calls;

            co_return astia::error_t::enone;
        }

        int stop_calls   = 0;
        int remove_calls = 0;

        private:
        probe_gate& gate_;
    };

    astia::dev::irq_route lifecycle_route{1};

    int  lifecycle_api_mode              = 0;
    bool lifecycle_claim_result          = false;
    bool lifecycle_release_result        = false;
    bool lifecycle_resident_result       = false;
    bool lifecycle_resident_in_interrupt = true;
    bool lifecycle_claim_in_interrupt    = true;
    bool lifecycle_handler_ran           = false;

    void lifecycle_irq_entry() {
        lifecycle_handler_ran = true;
    }

    int lifecycle_module_api_probe() {
        if (lifecycle_api_mode == 0) {
            lifecycle_resident_result = astia::module::make_resident();
        }
        else if (lifecycle_api_mode == 1) {
            lifecycle_claim_result = lifecycle_route.claim(lifecycle_irq_entry);
        }
        else if (lifecycle_api_mode == 2) {
            lifecycle_claim_result   = lifecycle_route.claim(lifecycle_irq_entry);
            lifecycle_release_result = lifecycle_route.release();
        }

        astia::arch::cpu::interrupt_enter();

        lifecycle_resident_in_interrupt = astia::module::make_resident();
        lifecycle_claim_in_interrupt    = lifecycle_route.claim(lifecycle_irq_entry);

        astia::arch::cpu::interrupt_exit();

        return 61;
    }

    std::atomic<bool>     lifecycle_wait_started{false};
    std::atomic<bool>     lifecycle_wait_release{false};
    std::atomic<bool>     lifecycle_outer_entered{false};
    std::atomic<bool>     lifecycle_outer_release{false};
    std::atomic<unsigned> lifecycle_outer_count{0};
    std::atomic<unsigned> lifecycle_inner_count{0};
    std::atomic<unsigned> lifecycle_external_count{0};
    std::atomic<void*>    lifecycle_async_handle{nullptr};

    void lifecycle_async_gate(void* handle) {
        lifecycle_async_handle.store(handle, std::memory_order_release);
    }

    void lifecycle_reentrant_inner_handler() {
        lifecycle_inner_count.fetch_add(1, std::memory_order_acq_rel);
    }

    void lifecycle_external_handler() {
        lifecycle_external_count.fetch_add(1, std::memory_order_acq_rel);
    }

    void lifecycle_reentrant_outer_handler() {
        lifecycle_outer_count.fetch_add(1, std::memory_order_acq_rel);
        astia_test_atexit(lifecycle_reentrant_inner_handler);
        astia_test_cxa_finalize(nullptr);
        lifecycle_outer_entered.store(true, std::memory_order_release);

        while (!lifecycle_outer_release.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    }

    void lifecycle_wait_for_release() {
        lifecycle_wait_started.store(true, std::memory_order_release);

        while (!lifecycle_wait_release.load(std::memory_order_acquire)) {
            std::this_thread::yield();
        }
    }

    void lifecycle_record(int event);

    void* map_image(void* context, astia::u64, astia::usz size, astia::usz, bool fixed) {
        if (fixed)
            return nullptr;

        auto* state = static_cast<loader_state*>(context);
        void* image = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (image == MAP_FAILED)
            return nullptr;

        ++state->mapped;

        state->dso = image;

        return image;
    }

    void unmap_image(void* context, void* image, astia::usz size) {
        auto* state = static_cast<loader_state*>(context);

        if (state->check_registry_at_unmap)
            state->registry_empty_at_unmap =
                state->registry_empty_at_unmap && registry_is_empty();

        munmap(image, size);
        ++state->unmapped;
    }

    astia::u64 resolve_image(void* context, const char* name) {
        auto* state = static_cast<loader_state*>(context);

        if (!state->resolve_enabled)
            return 0;

        if (std::strcmp(name, "__dso_handle") == 0)
            return reinterpret_cast<std::uintptr_t>(state->dso);

        if (std::strcmp(name, "lifecycle_record") == 0)
            return reinterpret_cast<std::uintptr_t>(&lifecycle_record);

        if (std::strcmp(name, "lifecycle_wait_for_release") == 0)
            return reinterpret_cast<std::uintptr_t>(&lifecycle_wait_for_release);

        if (std::strcmp(name, "lifecycle_module_api_probe") == 0)
            return reinterpret_cast<std::uintptr_t>(&lifecycle_module_api_probe);

        if (std::strcmp(name, "lifecycle_async_gate") == 0)
            return reinterpret_cast<std::uintptr_t>(&lifecycle_async_gate);

        if (std::strcmp(name, "lifecycle_reentrant_outer_handler") == 0)
            return reinterpret_cast<std::uintptr_t>(&lifecycle_reentrant_outer_handler);

        // Symbols exported by already loaded modules resolve like the
        // production loader's image_resolve does.
        if (const astia::u64 exported = astia::mod::resolve_module_symbol(name);
            exported != 0)
            return exported;

        if (std::strcmp(name, "atexit") == 0)
            return reinterpret_cast<std::uintptr_t>(&astia_test_atexit);

        if (std::strcmp(name, "__cxa_atexit") == 0)
            return reinterpret_cast<std::uintptr_t>(&astia_test_cxa_atexit);

        if (std::strcmp(name, "__cxa_finalize") == 0)
            return reinterpret_cast<std::uintptr_t>(&astia_test_cxa_finalize);

        if (std::strcmp(name, "_Znwm") == 0)
            return reinterpret_cast<std::uintptr_t>(
                static_cast<void* (*) (astia::usz)>(&::operator new));

        if (std::strcmp(name, "_ZdlPv") == 0)
            return reinterpret_cast<std::uintptr_t>(
                static_cast<void (*)(void*)>(&::operator delete));

        if (std::strcmp(name, "_ZN5astia4core13cancel_resumeENSt7__n486116"
                              "coroutine_handleIvEEy") == 0)
            return reinterpret_cast<std::uintptr_t>(&astia::core::cancel_resume);

        if (std::strcmp(name, "astia_task_context_get") == 0)
            return reinterpret_cast<std::uintptr_t>(&astia_task_context_get);

        if (std::strcmp(name, "astia_task_context_set") == 0)
            return reinterpret_cast<std::uintptr_t>(&astia_task_context_set);

        return 0;
    }

    void lifecycle_record(int event) {
        if (active_observation == nullptr)
            return;

        active_observation->events[active_observation->event_count++] =
            static_cast<unsigned>(event);

        if (active_observation->current != nullptr)
            active_observation->callbacks_pinned =
                active_observation->callbacks_pinned && astia::mod::count() == 1 &&
                astia::mod::inspect_for_test(active_observation->current->id) ==
                    active_observation->current &&
                active_observation->current->running;
    }

    ASTIA_NO_SANITIZE_FUNCTION void
    invoke_initializer(astia::elf::loader::init_fn initializer) {
        initializer();
    }

    ASTIA_NO_SANITIZE_FUNCTION void
    invoke_finalizer(astia::elf::loader::init_fn finalizer) {
        finalizer();
    }

    ASTIA_NO_SANITIZE_FUNCTION astia::core::task<void>
                               invoke_entry(astia::core::task<void> (*entry)()) {
        return entry();
    }

    astia::elf::loader::env environment(loader_state& state) {
        astia::elf::loader::env env{};

        env.ctx     = &state;
        env.map     = map_image;
        env.unmap   = unmap_image;
        env.resolve = resolve_image;

        return env;
    }

    astia::span<const astia::u8> blob(unsigned char* data, unsigned length) {
        return {data, length};
    }

    template <typename T>
    T run_task_sync(astia::core::task<T> task) {
        task.resume();

        while (!task.done()) {
            std::this_thread::yield();
            task.resume();
        }

        return *task.value();
    }

    const astia::mod::loaded_module*
    load_module_sync(astia::span<const astia::u8>   image,
                     const astia::elf::loader::env& env) {
        astia::mod::module_id id{};

        if (astia::mod::load_image(image, env, {}, id) != astia::mod::module_error::ok)
            return nullptr;

        return astia::mod::inspect_for_test(id);
    }

    astia::mod::module_error run_loaded_sync(const astia::mod::loaded_module* module) {
        return run_task_sync(astia::mod::run(module->id));
    }

    bool exit_loaded_sync(const astia::mod::loaded_module* module) {
        return run_task_sync(astia::mod::exit(module->id)) ==
               astia::mod::module_error::ok;
    }

    bool unload_module_sync(const astia::mod::loaded_module* module) {
        return astia::mod::unload(module->id) == astia::mod::module_error::ok;
    }

    astia::mod::module_error run_id_sync(astia::mod::module_id id) {
        return run_task_sync(astia::mod::run(id));
    }

    astia::mod::module_error exit_id_sync(astia::mod::module_id id) {
        return run_task_sync(astia::mod::exit(id));
    }
}

namespace astia::mod::host_test {
    astia::core::task<void> invoke_entry(astia::core::task<void> (*entry)()) {
        return ::invoke_entry(entry);
    }

    void invoke_initializer(elf::loader::init_fn initializer) {
        ::invoke_initializer(initializer);
    }

    void invoke_finalizer(elf::loader::init_fn finalizer) {
        ::invoke_finalizer(finalizer);
    }
}

ASTIA_TEST(module_lifecycle_runs_loaded_image_and_unloads_after_exit) {
    loader_state state{};
    observation  observation{};

    active_observation = &observation;

    const astia::elf::loader::env    env    = environment(state);
    const astia::usz                 before = astia::mod::count();
    const astia::mod::loaded_module* module =
        load_module_sync(blob(module_lifecycle_blob, module_lifecycle_blob_len), env);

    ASTIA_CHECK(module != nullptr);

    if (module == nullptr) {
        active_observation = nullptr;

        return;
    }

    observation.current = module;

    ASTIA_CHECK(module->init_count == 2);
    ASTIA_CHECK(module->fini_count == 2);
    ASTIA_CHECK(!module->running);
    ASTIA_CHECK(!module->initialized);
    ASTIA_CHECK(observation.event_count == 0);
    ASTIA_CHECK(run_loaded_sync(module) == astia::mod::module_error::ok);
    ASTIA_CHECK(observation.event_count == 3);
    ASTIA_CHECK(observation.events[0] == 101);
    ASTIA_CHECK(observation.events[1] == 102);
    ASTIA_CHECK(observation.events[2] == 103);
    ASTIA_CHECK(module->running);
    ASTIA_CHECK(module->initialized);
    ASTIA_CHECK(run_loaded_sync(module) != astia::mod::module_error::ok);
    ASTIA_CHECK(!unload_module_sync(module));
    ASTIA_CHECK(state.unmapped == 1);
    ASTIA_CHECK(exit_loaded_sync(module));
    ASTIA_CHECK(observation.event_count == 5);
    ASTIA_CHECK(observation.events[3] == 202);
    ASTIA_CHECK(observation.events[4] == 201);
    ASTIA_CHECK(observation.callbacks_pinned);
    ASTIA_CHECK(!module->running);
    ASTIA_CHECK(!module->initialized);
    ASTIA_CHECK(!exit_loaded_sync(module));
    ASTIA_CHECK(unload_module_sync(module));
    ASTIA_CHECK(astia::mod::count() == before);
    ASTIA_CHECK(state.mapped == 2);
    ASTIA_CHECK(state.unmapped == 2);

    active_observation = nullptr;
}

ASTIA_TEST(module_lifecycle_close_runs_finalizers) {
    loader_state state{};
    observation  observation{};

    active_observation = &observation;

    const astia::elf::loader::env    env    = environment(state);
    const astia::usz                 before = astia::mod::count();
    const astia::mod::loaded_module* module =
        load_module_sync(blob(module_lifecycle_blob, module_lifecycle_blob_len), env);

    ASTIA_CHECK(module != nullptr);

    if (module == nullptr) {
        active_observation = nullptr;

        return;
    }

    observation.current = module;

    const astia::mod::module_id id = module->id;

    ASTIA_CHECK(run_loaded_sync(module) == astia::mod::module_error::ok);
    ASTIA_CHECK(observation.event_count == 3);

    // close() on a started module runs exit() first, so the finalizers are
    // part of the close, not a separate caller step.
    ASTIA_CHECK(run_task_sync(astia::mod::close(id)) == astia::mod::module_error::ok);
    ASTIA_CHECK(observation.event_count == 5);
    ASTIA_CHECK(observation.events[3] == 202);
    ASTIA_CHECK(observation.events[4] == 201);
    ASTIA_CHECK(observation.callbacks_pinned);
    ASTIA_CHECK(state.mapped == 2);
    ASTIA_CHECK(state.unmapped == 2);
    ASTIA_CHECK(astia::mod::count() == before);

    active_observation = nullptr;
}

ASTIA_TEST(module_lifecycle_runs_atexit_handlers_before_fini) {
    loader_state state{};
    observation  observation{};

    active_observation = &observation;

    const astia::elf::loader::env    env    = environment(state);
    const astia::mod::loaded_module* module = load_module_sync(
        blob(module_lifecycle_atexit_blob, module_lifecycle_atexit_blob_len), env);

    ASTIA_CHECK(module != nullptr);

    if (module == nullptr) {
        active_observation = nullptr;

        return;
    }

    observation.current = module;

    ASTIA_CHECK(run_loaded_sync(module) == astia::mod::module_error::ok);
    ASTIA_CHECK(observation.event_count == 1);
    ASTIA_CHECK(observation.events[0] == 300);
    ASTIA_CHECK(exit_loaded_sync(module));
    ASTIA_CHECK(observation.event_count == 5);
    ASTIA_CHECK(observation.events[1] == 304);
    ASTIA_CHECK(observation.events[2] == 302);
    ASTIA_CHECK(observation.events[3] == 303);
    ASTIA_CHECK(observation.events[4] == 301);
    ASTIA_CHECK(unload_module_sync(module));

    active_observation = nullptr;
}

ASTIA_TEST(module_lifecycle_enforces_atexit_capacity) {
    loader_state state{};
    observation  observation{};

    active_observation = &observation;

    const astia::elf::loader::env    env    = environment(state);
    const astia::mod::loaded_module* module = load_module_sync(
        blob(module_lifecycle_limit_blob, module_lifecycle_limit_blob_len), env);

    ASTIA_CHECK(module != nullptr);

    if (module == nullptr) {
        active_observation = nullptr;

        return;
    }

    observation.current = module;

    ASTIA_CHECK(run_loaded_sync(module) == astia::mod::module_error::ok);
    ASTIA_CHECK(observation.event_count == 1);
    ASTIA_CHECK(observation.events[0] == 400);
    ASTIA_CHECK(exit_loaded_sync(module));
    ASTIA_CHECK(unload_module_sync(module));

    active_observation = nullptr;
}

ASTIA_TEST(module_lifecycle_filters_external_dso_finalize) {
    loader_state state{};
    observation  observation{};

    active_observation = &observation;

    const astia::elf::loader::env    env    = environment(state);
    const astia::mod::loaded_module* module = load_module_sync(
        blob(module_lifecycle_dso_blob, module_lifecycle_dso_blob_len), env);

    ASTIA_CHECK(module != nullptr);

    if (module == nullptr) {
        active_observation = nullptr;

        return;
    }

    const astia::mod::loaded_module* second = load_module_sync(
        blob(module_lifecycle_no_fini_blob, module_lifecycle_no_fini_blob_len), env);

    ASTIA_CHECK(second != nullptr);

    if (second != nullptr) {
        ASTIA_CHECK(module->dso_identity != nullptr);
        ASTIA_CHECK(module->dso_identity != second->dso_identity);
        ASTIA_CHECK(unload_module_sync(second));
    }

    observation.current = module;

    ASTIA_CHECK(run_loaded_sync(module) == astia::mod::module_error::ok);
    ASTIA_CHECK(observation.event_count == 2);
    ASTIA_CHECK(observation.events[0] == 411);
    ASTIA_CHECK(observation.events[1] == 410);
    ASTIA_CHECK(exit_loaded_sync(module));
    ASTIA_CHECK(observation.event_count == 4);
    ASTIA_CHECK(observation.events[2] == 413);
    ASTIA_CHECK(observation.events[3] == 412);
    ASTIA_CHECK(unload_module_sync(module));

    active_observation = nullptr;
}

ASTIA_TEST(module_lifecycle_allows_optional_exit_array) {
    loader_state                     state{};
    const astia::elf::loader::env    env    = environment(state);
    const astia::mod::loaded_module* module = load_module_sync(
        blob(module_lifecycle_no_fini_blob, module_lifecycle_no_fini_blob_len), env);

    ASTIA_CHECK(module != nullptr);

    if (module == nullptr)
        return;

    ASTIA_CHECK(module->init_count == 0);
    ASTIA_CHECK(module->fini_count == 0);
    ASTIA_CHECK(run_loaded_sync(module) == astia::mod::module_error::ok);
    ASTIA_CHECK(exit_loaded_sync(module));
    ASTIA_CHECK(unload_module_sync(module));
    ASTIA_CHECK(state.unmapped == 2);
}

ASTIA_TEST(module_lifecycle_sorts_compiler_priority_sections) {
    loader_state state{};
    observation  observation{};

    active_observation = &observation;

    const astia::elf::loader::env    env    = environment(state);
    const astia::mod::loaded_module* module = load_module_sync(
        blob(module_lifecycle_priority_blob, module_lifecycle_priority_blob_len), env);

    ASTIA_CHECK(module != nullptr);

    if (module == nullptr) {
        active_observation = nullptr;

        return;
    }

    observation.current = module;

    ASTIA_CHECK(module->init_count == 3);
    ASTIA_CHECK(module->fini_count == 3);
    ASTIA_CHECK(run_loaded_sync(module) == astia::mod::module_error::ok);
    ASTIA_CHECK(observation.event_count == 4);
    ASTIA_CHECK(observation.events[0] == 101);
    ASTIA_CHECK(observation.events[1] == 102);
    ASTIA_CHECK(observation.events[2] == 199);
    ASTIA_CHECK(observation.events[3] == 103);
    ASTIA_CHECK(exit_loaded_sync(module));
    ASTIA_CHECK(observation.event_count == 7);
    ASTIA_CHECK(observation.events[4] == 299);
    ASTIA_CHECK(observation.events[5] == 202);
    ASTIA_CHECK(observation.events[6] == 201);
    ASTIA_CHECK(observation.callbacks_pinned);
    ASTIA_CHECK(unload_module_sync(module));
    ASTIA_CHECK(state.mapped == 2);
    ASTIA_CHECK(state.unmapped == 2);

    active_observation = nullptr;
}

ASTIA_TEST(module_lifecycle_rolls_back_failed_load) {
    loader_state state{};

    state.resolve_enabled = false;

    const astia::elf::loader::env env    = environment(state);
    const astia::usz              before = astia::mod::count();

    ASTIA_CHECK(load_module_sync(blob(module_lifecycle_blob, module_lifecycle_blob_len),
                                 env) == nullptr);
    ASTIA_CHECK(astia::mod::count() == before);
    ASTIA_CHECK(state.mapped == 2);
    ASTIA_CHECK(state.unmapped == 2);
}

ASTIA_TEST(module_lifecycle_async_open_publishes_after_complete_load) {
    loader_state                  state{};
    const astia::elf::loader::env env     = environment(state);
    auto                          opening = astia::mod::open(
        blob(module_lifecycle_no_fini_blob, module_lifecycle_no_fini_blob_len), env);

    ASTIA_CHECK(!opening.done());
    opening.resume();
    ASTIA_CHECK(opening.done());

    const astia::mod::module_open_result* result = opening.value();

    ASTIA_CHECK(result != nullptr);

    if (result == nullptr || !result->ok())
        return;

    astia::mod::module_info info{};

    ASTIA_CHECK(astia::mod::lookup(result->id, info) == astia::mod::module_error::ok);
    ASTIA_CHECK(info.state == astia::mod::module_state::loaded);
    ASTIA_CHECK(!info.running);
    ASTIA_CHECK(info.image_size != 0);
    ASTIA_CHECK(info.unloadable);
    ASTIA_CHECK(astia::mod::unload(result->id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::lookup(result->id, info) ==
                astia::mod::module_error::stale_id);
    ASTIA_CHECK(state.unmapped == 2);
}

ASTIA_TEST(module_lifecycle_async_entry_suspends_and_resumes) {
    loader_state state{};
    observation  observation{};

    active_observation = &observation;

    lifecycle_async_handle.store(nullptr, std::memory_order_release);

    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};
    const auto                    loaded = astia::mod::load_image(
        blob(module_lifecycle_async_blob, module_lifecycle_async_blob_len), env, {}, id);

    ASTIA_CHECK(loaded == astia::mod::module_error::ok);

    if (loaded != astia::mod::module_error::ok) {
        active_observation = nullptr;

        return;
    }

    observation.current = astia::mod::inspect_for_test(id);

    ASTIA_CHECK(observation.current != nullptr);

    if (observation.current == nullptr) {
        ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);

        active_observation = nullptr;

        return;
    }

    auto running = astia::mod::run(id);

    running.resume();
    ASTIA_CHECK(!running.done());
    ASTIA_CHECK(observation.event_count == 2);
    ASTIA_CHECK(observation.events[0] == 500);
    ASTIA_CHECK(observation.events[1] == 501);

    void* address = lifecycle_async_handle.exchange(nullptr, std::memory_order_acq_rel);

    ASTIA_CHECK(address != nullptr);

    if (address != nullptr)
        std::coroutine_handle<>::from_address(address).resume();

    if (!running.done()) {
        ASTIA_CHECK(false);
        running.reset();
        ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);

        active_observation = nullptr;

        return;
    }

    ASTIA_CHECK(running.done());
    ASTIA_CHECK(running.value() != nullptr);
    ASTIA_CHECK(*running.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(observation.event_count == 4);
    ASTIA_CHECK(observation.events[2] == 502);
    ASTIA_CHECK(observation.events[3] == 504);
    ASTIA_CHECK(run_task_sync(astia::mod::exit(id)) == astia::mod::module_error::ok);

    astia::mod::module_info info{};

    ASTIA_CHECK(astia::mod::lookup(id, info) == astia::mod::module_error::ok);
    ASTIA_CHECK(!info.running);
    ASTIA_CHECK(!info.initialized);
    ASTIA_CHECK(observation.event_count == 5);
    ASTIA_CHECK(observation.events[4] == 503);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);

    active_observation = nullptr;
}

ASTIA_TEST(module_lifecycle_rolls_back_unpublished_dependency_failure) {
    loader_state                    state{};
    const astia::elf::loader::env   env = environment(state);
    astia::mod::module_id           stale{};
    astia::mod::module_load_options options{};
    const astia::usz                before = astia::mod::count();

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, stale) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(stale) == astia::mod::module_error::ok);
    ASTIA_CHECK(state.mapped == 2);
    ASTIA_CHECK(state.unmapped == 2);

    options.dependencies = astia::span<const astia::mod::module_id>(&stale, 1);

    astia::mod::module_id unpublished{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, options, unpublished) ==
                astia::mod::module_error::stale_id);
    ASTIA_CHECK(!unpublished.valid());
    ASTIA_CHECK(astia::mod::count() == before);
    ASTIA_CHECK(state.mapped == 4);
    ASTIA_CHECK(state.unmapped == 4);
}

ASTIA_TEST(module_lifecycle_rejects_stale_ids_after_slot_reuse) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         first{};
    astia::mod::module_id         second{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, first) == astia::mod::module_error::ok);
    ASTIA_CHECK(first.valid());
    ASTIA_CHECK(astia::mod::unload(first) == astia::mod::module_error::ok);

    astia::mod::module_info info{};

    ASTIA_CHECK(astia::mod::lookup(first, info) == astia::mod::module_error::stale_id);

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, second) == astia::mod::module_error::ok);
    ASTIA_CHECK(second.valid());
    ASTIA_CHECK(second.slot == first.slot);
    ASTIA_CHECK(second.generation != first.generation);
    ASTIA_CHECK(astia::mod::lookup(first, info) == astia::mod::module_error::stale_id);
    ASTIA_CHECK(astia::mod::acquire(first) == astia::mod::module_error::stale_id);
    ASTIA_CHECK(astia::mod::release(first) == astia::mod::module_error::stale_id);
    ASTIA_CHECK(astia::mod::unload(first) == astia::mod::module_error::stale_id);
    ASTIA_CHECK(astia::mod::add_dependency(first, second) ==
                astia::mod::module_error::stale_id);
    ASTIA_CHECK(astia::mod::unload(second) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_resident_modules_are_not_unloadable) {
    loader_state                    state{};
    const astia::elf::loader::env   env = environment(state);
    astia::mod::module_load_options options{};

    options.resident = true;

    astia::mod::module_id id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, options, id) == astia::mod::module_error::ok);
    ASTIA_CHECK(run_task_sync(astia::mod::run(id)) == astia::mod::module_error::ok);

    astia::mod::module_info info{};

    ASTIA_CHECK(astia::mod::lookup(id, info) == astia::mod::module_error::ok);
    ASTIA_CHECK(info.resident);
    ASTIA_CHECK(!info.unloadable);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::resident);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::resident);

    ASTIA_CHECK(run_task_sync(astia::mod::exit(id)) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::resident);
    ASTIA_CHECK(astia::mod::make_resident(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::resident);
    ASTIA_CHECK(astia::mod::clear_resident_for_test(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_dependencies_block_unload_and_reject_cycles) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         dependent{};
    astia::mod::module_id         provider{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {},
                                       dependent) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {},
                                       provider) == astia::mod::module_error::ok);

    ASTIA_CHECK(astia::mod::add_dependency(dependent, provider) ==
                astia::mod::module_error::ok);

    astia::mod::module_info info{};

    ASTIA_CHECK(astia::mod::lookup(provider, info) == astia::mod::module_error::ok);
    ASTIA_CHECK(info.dependent_count == 1);
    ASTIA_CHECK(!info.unloadable);
    ASTIA_CHECK(astia::mod::lookup(dependent, info) == astia::mod::module_error::ok);
    ASTIA_CHECK(info.dependency_count == 1);

    astia::mod::module_id listed{};

    ASTIA_CHECK(astia::mod::dependency_at(dependent, 0, listed) ==
                astia::mod::module_error::ok);
    ASTIA_CHECK(listed == provider);
    ASTIA_CHECK(astia::mod::dependency_at(dependent, 1, listed) ==
                astia::mod::module_error::not_found);

    ASTIA_CHECK(astia::mod::add_dependency(provider, dependent) ==
                astia::mod::module_error::cycle);
    ASTIA_CHECK(astia::mod::add_dependency(dependent, dependent) ==
                astia::mod::module_error::invalid_argument);
    ASTIA_CHECK(astia::mod::unload(provider) == astia::mod::module_error::busy);

    ASTIA_CHECK(astia::mod::unload(dependent) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(provider) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_close_awaits_active_reference_drain) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::busy);

    astia::mod::module_info info{};

    ASTIA_CHECK(astia::mod::lookup(id, info) == astia::mod::module_error::ok);
    ASTIA_CHECK(info.active_refs == 2);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(astia::mod::lookup(id, info) == astia::mod::module_error::ok);
    ASTIA_CHECK(info.quiescing);

    auto concurrent = astia::mod::close(id);

    concurrent.resume();
    ASTIA_CHECK(concurrent.done());
    ASTIA_CHECK(concurrent.value() != nullptr &&
                *concurrent.value() == astia::mod::module_error::busy);
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::would_block);
    ASTIA_CHECK(astia::mod::release(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(astia::core::drain_resumes() == 0);
    ASTIA_CHECK(astia::mod::release(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::lookup(id, info) == astia::mod::module_error::stale_id);
    ASTIA_CHECK(state.unmapped == 2);
}

ASTIA_TEST(module_lifecycle_close_awaits_dependent_detach) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         dependent{};
    astia::mod::module_id         provider{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {},
                                       dependent) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {},
                                       provider) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::add_dependency(dependent, provider) ==
                astia::mod::module_error::ok);

    auto closing = astia::mod::close(provider);

    closing.resume();
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(astia::mod::remove_dependency(dependent, provider) ==
                astia::mod::module_error::ok);
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(dependent) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_cancel_close_reopens_module) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::ok);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(astia::mod::cancel_close(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::canceled);
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::release(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::release(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_destroying_parked_close_reopens_module) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::ok);

    {
        auto closing = astia::mod::close(id);

        closing.resume();
        ASTIA_CHECK(!closing.done());
    }

    astia::mod::module_info info{};

    ASTIA_CHECK(astia::mod::lookup(id, info) == astia::mod::module_error::ok);
    ASTIA_CHECK(!info.quiescing);
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::release(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::release(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_snapshot_is_bounded_and_consistent) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         first{};
    astia::mod::module_id         second{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, first) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, second) == astia::mod::module_error::ok);

    const astia::usz total = astia::mod::count();

    ASTIA_CHECK(total >= 2);

    astia::mod::module_info bounded[1]{};

    ASTIA_CHECK(astia::mod::snapshot(astia::span<astia::mod::module_info>(bounded, 1)) ==
                1);
    ASTIA_CHECK(bounded[0].id.valid());

    astia::mod::module_info all[astia::mod::max_modules]{};
    const astia::usz        written = astia::mod::snapshot(
        astia::span<astia::mod::module_info>(all, astia::mod::max_modules));

    ASTIA_CHECK(written == total);

    bool saw_first  = false;
    bool saw_second = false;

    for (astia::usz i = 0; i < written; ++i) {
        if (all[i].id == first)
            saw_first = true;

        if (all[i].id == second)
            saw_second = true;
    }

    ASTIA_CHECK(saw_first);
    ASTIA_CHECK(saw_second);

    ASTIA_CHECK(astia::mod::unload(first) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(second) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_open_captures_temporary_env_and_options) {
    loader_state          state{};
    astia::mod::module_id provider{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       environment(state), {},
                                       provider) == astia::mod::module_error::ok);

    astia::core::task<astia::mod::module_open_result> pending;

    {
        const astia::elf::loader::env   env             = environment(state);
        astia::mod::module_id           dependencies[1] = {provider};
        astia::mod::module_load_options options{};

        options.dependencies = astia::span<const astia::mod::module_id>(dependencies, 1);
        pending              = astia::mod::open(
            blob(module_lifecycle_no_fini_blob, module_lifecycle_no_fini_blob_len), env,
            options);
    }

    ASTIA_CHECK(!pending.done());
    pending.resume();
    ASTIA_CHECK(pending.done());

    const astia::mod::module_open_result* result = pending.value();

    ASTIA_CHECK(result != nullptr && result->ok());

    if (result == nullptr || !result->ok())
        return;

    astia::mod::module_id listed{};

    ASTIA_CHECK(astia::mod::dependency_at(result->id, 0, listed) ==
                astia::mod::module_error::ok);
    ASTIA_CHECK(listed == provider);
    ASTIA_CHECK(astia::mod::unload(result->id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(provider) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_unload_cannot_bypass_pending_close) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::ok);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(!closing.done());

    ASTIA_CHECK(astia::mod::release(id) == astia::mod::module_error::ok);

    astia::mod::module_info pending{};

    ASTIA_CHECK(astia::mod::lookup(id, pending) == astia::mod::module_error::ok);
    ASTIA_CHECK(pending.quiescing);
    ASTIA_CHECK(pending.active_refs == 0);
    ASTIA_CHECK(!pending.unloadable);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::busy);
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);

    astia::mod::module_info info{};

    ASTIA_CHECK(astia::mod::lookup(id, info) == astia::mod::module_error::stale_id);
}

ASTIA_TEST(module_lifecycle_destroying_close_after_wake_is_safe) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::ok);

    {
        auto closing = astia::mod::close(id);

        closing.resume();
        ASTIA_CHECK(!closing.done());
        ASTIA_CHECK(astia::mod::release(id) == astia::mod::module_error::ok);
        ASTIA_CHECK(!closing.done());
    }

    ASTIA_CHECK(astia::core::drain_resumes() == 0);

    astia::mod::module_info info{};

    ASTIA_CHECK(astia::mod::lookup(id, info) == astia::mod::module_error::ok);
    ASTIA_CHECK(!info.quiescing);
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::release(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_serializes_execution_and_finalization_context) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    observation                   observation{};

    active_observation = &observation;

    astia::mod::module_id first{};
    astia::mod::module_id second{};

    ASTIA_CHECK(astia::mod::load_image(
                    blob(module_lifecycle_atexit_blob, module_lifecycle_atexit_blob_len),
                    env, {}, first) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::load_image(
                    blob(module_lifecycle_atexit_blob, module_lifecycle_atexit_blob_len),
                    env, {}, second) == astia::mod::module_error::ok);

    std::atomic<bool> failed{false};
    auto              run_one = [&](astia::mod::module_id id) {
        while (true) {
            const auto error = run_task_sync(astia::mod::run(id));

            if (error == astia::mod::module_error::busy) {
                std::this_thread::yield();
                continue;
            }

            if (error != astia::mod::module_error::ok)
                failed.store(true, std::memory_order_release);

            return;
        }
    };
    std::thread first_runner(run_one, first);
    std::thread second_runner(run_one, second);

    first_runner.join();
    second_runner.join();
    ASTIA_CHECK(!failed.load(std::memory_order_acquire));
    ASTIA_CHECK(observation.event_count == 2);

    auto exit_one = [&](astia::mod::module_id id) {
        while (true) {
            const auto error = run_task_sync(astia::mod::exit(id));

            if (error == astia::mod::module_error::busy) {
                std::this_thread::yield();
                continue;
            }

            if (error != astia::mod::module_error::ok)
                failed.store(true, std::memory_order_release);

            return;
        }
    };
    std::thread first_exiter(exit_one, first);
    std::thread second_exiter(exit_one, second);

    first_exiter.join();
    second_exiter.join();
    ASTIA_CHECK(!failed.load(std::memory_order_acquire));
    ASTIA_CHECK(observation.event_count == 10);

    unsigned counts[500] = {};

    for (unsigned i = 0; i < observation.event_count; ++i) {
        const unsigned event = observation.events[i];
        if (event < 500)
            ++counts[event];
    }

    ASTIA_CHECK(counts[300] == 2);
    ASTIA_CHECK(counts[304] == 2);
    ASTIA_CHECK(counts[302] == 2);
    ASTIA_CHECK(counts[303] == 2);
    ASTIA_CHECK(counts[301] == 2);
    ASTIA_CHECK(astia::mod::unload(first) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(second) == astia::mod::module_error::ok);

    active_observation = nullptr;
}

ASTIA_TEST(module_lifecycle_c_abi_ownership_rejects_external_contexts) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         waiting{};
    astia::mod::module_id         reentrant{};

    lifecycle_wait_started.store(false, std::memory_order_release);
    lifecycle_wait_release.store(false, std::memory_order_release);
    lifecycle_outer_entered.store(false, std::memory_order_release);
    lifecycle_outer_release.store(false, std::memory_order_release);
    lifecycle_outer_count.store(0, std::memory_order_release);
    lifecycle_inner_count.store(0, std::memory_order_release);
    lifecycle_external_count.store(0, std::memory_order_release);

    ASTIA_CHECK(astia::mod::load_image(
                    blob(module_lifecycle_wait_blob, module_lifecycle_wait_blob_len), env,
                    {}, waiting) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_reentrant_blob,
                                            module_lifecycle_reentrant_blob_len),
                                       env, {},
                                       reentrant) == astia::mod::module_error::ok);

    std::atomic<astia::mod::module_error> wait_error{astia::mod::module_error::ok};

    std::thread waiter([&]() {
        wait_error.store(run_task_sync(astia::mod::run(waiting)),
                         std::memory_order_release);
    });

    while (!lifecycle_wait_started.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    ASTIA_CHECK(astia_test_atexit(lifecycle_external_handler) == -1);
    astia_test_cxa_finalize(nullptr);
    ASTIA_CHECK(lifecycle_external_count.load(std::memory_order_acquire) == 0);
    ASTIA_CHECK(run_task_sync(astia::mod::run(reentrant)) ==
                astia::mod::module_error::busy);

    lifecycle_wait_release.store(true, std::memory_order_release);
    waiter.join();
    ASTIA_CHECK(wait_error.load(std::memory_order_acquire) ==
                astia::mod::module_error::ok);
    ASTIA_CHECK(run_task_sync(astia::mod::exit(waiting)) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(waiting) == astia::mod::module_error::ok);

    ASTIA_CHECK(run_task_sync(astia::mod::run(reentrant)) ==
                astia::mod::module_error::ok);

    std::atomic<astia::mod::module_error> exit_error{astia::mod::module_error::ok};

    std::thread exiter([&]() {
        exit_error.store(run_task_sync(astia::mod::exit(reentrant)),
                         std::memory_order_release);
    });

    while (!lifecycle_outer_entered.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    auto external_finalizer = []() {
        for (unsigned i = 0; i < 10; ++i) {
            astia_test_cxa_finalize(nullptr);
        }
    };
    std::atomic<bool> external_registration_succeeded{false};
    auto              external_registrar = [&]() {
        for (unsigned i = 0; i < 10; ++i) {
            if (astia_test_atexit(lifecycle_external_handler) != -1)
                external_registration_succeeded.store(true, std::memory_order_release);
        }
    };
    std::thread first_finalizer(external_finalizer);
    std::thread second_finalizer(external_finalizer);
    std::thread first_registrar(external_registrar);
    std::thread second_registrar(external_registrar);

    first_finalizer.join();
    second_finalizer.join();
    first_registrar.join();
    second_registrar.join();
    ASTIA_CHECK(!external_registration_succeeded.load(std::memory_order_acquire));
    ASTIA_CHECK(lifecycle_external_count.load(std::memory_order_acquire) == 0);

    lifecycle_outer_release.store(true, std::memory_order_release);
    exiter.join();
    ASTIA_CHECK(exit_error.load(std::memory_order_acquire) ==
                astia::mod::module_error::ok);
    ASTIA_CHECK(lifecycle_outer_count.load(std::memory_order_acquire) == 1);
    ASTIA_CHECK(lifecycle_inner_count.load(std::memory_order_acquire) == 1);
    ASTIA_CHECK(astia::mod::unload(reentrant) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_concurrent_slot_reuse_is_generation_safe) {
    constexpr unsigned thread_count = 4;
    constexpr unsigned iterations   = 25;

    std::atomic<bool>                  failed{false};
    std::mutex                         id_mutex;
    std::vector<astia::mod::module_id> ids;
    std::vector<std::thread>           workers;

    for (unsigned thread_index = 0; thread_index < thread_count; ++thread_index) {
        workers.emplace_back([&]() {
            loader_state                  state{};
            const astia::elf::loader::env env = environment(state);

            for (unsigned i = 0; i < iterations; ++i) {
                astia::mod::module_id id{};
                const auto            loaded =
                    astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                                module_lifecycle_no_fini_blob_len),
                                           env, {}, id);

                if (loaded != astia::mod::module_error::ok ||
                    astia::mod::acquire(id) != astia::mod::module_error::ok) {
                    failed.store(true, std::memory_order_release);

                    return;
                }

                if (astia::mod::release(id) != astia::mod::module_error::ok ||
                    astia::mod::unload(id) != astia::mod::module_error::ok) {
                    failed.store(true, std::memory_order_release);

                    return;
                }

                {
                    std::lock_guard<std::mutex> lock(id_mutex);

                    ids.push_back(id);
                }
            }
        });
    }

    for (std::thread& worker : workers) {
        worker.join();
    }

    ASTIA_CHECK(!failed.load(std::memory_order_acquire));
    ASTIA_CHECK(ids.size() == thread_count * iterations);

    for (const astia::mod::module_id& id : ids) {
        astia::mod::module_info info{};

        ASTIA_CHECK(astia::mod::lookup(id, info) == astia::mod::module_error::stale_id);
    }

    ASTIA_CHECK(astia::mod::count() == 0);
}

ASTIA_TEST(module_lifecycle_rejects_32bit_absolute_relocation_before_mapping) {
    loader_state                  state{};
    const astia::elf::loader::env env    = environment(state);
    const astia::usz              before = astia::mod::count();

    const astia::span<const astia::u8> image =
        blob(module_lifecycle_reloc32_blob, module_lifecycle_reloc32_blob_len);

    ASTIA_CHECK(astia::elf::loader::audit_relocatable(image) ==
                astia::elf::loader::relocatable_problem::incompatible_code_model);

    astia::mod::module_id id{};

    ASTIA_CHECK(astia::mod::load_image(image, env, {}, id) ==
                astia::mod::module_error::load_failed);
    ASTIA_CHECK(state.mapped == 0);
    ASTIA_CHECK(state.unmapped == 0);
    ASTIA_CHECK(astia::mod::count() == before);
}

ASTIA_TEST(module_lifecycle_module_api_rejects_outside_context) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(!astia::module::make_resident());
    ASTIA_CHECK(!lifecycle_route.claim(lifecycle_irq_entry));

    lifecycle_wait_started.store(false, std::memory_order_release);
    lifecycle_wait_release.store(false, std::memory_order_release);

    ASTIA_CHECK(astia::mod::load_image(
                    blob(module_lifecycle_wait_blob, module_lifecycle_wait_blob_len), env,
                    {}, id) == astia::mod::module_error::ok);

    std::atomic<astia::mod::module_error> run_error{astia::mod::module_error::ok};

    std::thread runner([&]() {
        run_error.store(run_task_sync(astia::mod::run(id)), std::memory_order_release);
    });

    while (!lifecycle_wait_started.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }

    ASTIA_CHECK(!astia::module::make_resident());
    ASTIA_CHECK(!lifecycle_route.claim(lifecycle_irq_entry));

    astia::arch::cpu::interrupt_enter();
    ASTIA_CHECK(!astia::module::make_resident());
    ASTIA_CHECK(!lifecycle_route.claim(lifecycle_irq_entry));
    astia::arch::cpu::interrupt_exit();

    lifecycle_wait_release.store(true, std::memory_order_release);
    runner.join();

    ASTIA_CHECK(run_error.load(std::memory_order_acquire) ==
                astia::mod::module_error::ok);
    ASTIA_CHECK(run_task_sync(astia::mod::exit(id)) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_make_resident_marks_calling_module) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    lifecycle_api_mode = 0;

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_module_api_blob,
                                            module_lifecycle_module_api_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    ASTIA_CHECK(run_task_sync(astia::mod::run(id)) == astia::mod::module_error::ok);
    ASTIA_CHECK(lifecycle_resident_result);
    ASTIA_CHECK(!lifecycle_resident_in_interrupt);
    ASTIA_CHECK(run_task_sync(astia::mod::exit(id)) == astia::mod::module_error::ok);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::resident);
    ASTIA_CHECK(state.unmapped == 1);
    ASTIA_CHECK(astia::mod::clear_resident_for_test(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(state.unmapped == 2);
}

ASTIA_TEST(module_lifecycle_claim_route_guards_and_releases) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    lifecycle_api_mode    = 1;
    lifecycle_handler_ran = false;

    astia::arch::host_test::set_eoi_observer(nullptr);

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_module_api_blob,
                                            module_lifecycle_module_api_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    ASTIA_CHECK(run_task_sync(astia::mod::run(id)) == astia::mod::module_error::ok);
    ASTIA_CHECK(lifecycle_claim_result);
    ASTIA_CHECK(!lifecycle_claim_in_interrupt);
    ASTIA_CHECK(!lifecycle_handler_ran);

    astia::arch::host_test::dispatch_irq(1);
    ASTIA_CHECK(lifecycle_handler_ran);

    ASTIA_CHECK(run_task_sync(astia::mod::exit(id)) == astia::mod::module_error::ok);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(!closing.done());

    lifecycle_handler_ran = false;

    astia::arch::host_test::dispatch_irq(1);
    ASTIA_CHECK(!lifecycle_handler_ran);

    ASTIA_CHECK(lifecycle_route.release());
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(state.unmapped == 2);
}

ASTIA_TEST(module_lifecycle_claim_rollback_leaves_line_unowned) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    lifecycle_api_mode = 2;

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_module_api_blob,
                                            module_lifecycle_module_api_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    ASTIA_CHECK(run_task_sync(astia::mod::run(id)) == astia::mod::module_error::ok);
    ASTIA_CHECK(lifecycle_claim_result);
    ASTIA_CHECK(lifecycle_release_result);
    ASTIA_CHECK(!lifecycle_claim_in_interrupt);
    ASTIA_CHECK(!astia::arch::host_test::irq_registered(1));
    ASTIA_CHECK(astia::arch::host_test::irq_masked(1));

    ASTIA_CHECK(run_task_sync(astia::mod::exit(id)) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);
}

ASTIA_TEST(module_lifecycle_close_waiter_defers_from_guarded_route) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    lifecycle_api_mode = 1;

    astia::core::initialize_resume_queues();

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_module_api_blob,
                                            module_lifecycle_module_api_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    ASTIA_CHECK(run_task_sync(astia::mod::run(id)) == astia::mod::module_error::ok);
    ASTIA_CHECK(lifecycle_claim_result);
    ASTIA_CHECK(run_task_sync(astia::mod::exit(id)) == astia::mod::module_error::ok);

    const auto filler   = std::noop_coroutine();
    astia::u32 accepted = 0;

    while (astia::core::schedule_resume(filler, accepted + 1)) {
        ++accepted;
    }

    ASTIA_CHECK(accepted != 0);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(!closing.done());

    astia::arch::cpu::interrupt_enter();

    const bool released = lifecycle_route.release();

    astia::arch::cpu::interrupt_exit();

    ASTIA_CHECK(released);
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(state.unmapped == 1);

    astia::u32 drained = 0;

    while (const astia::u32 count = astia::core::drain_resumes(
               astia::resource_limits::queue::resume * 2 + 1)) {
        drained += count;
    }

    ASTIA_CHECK(drained == accepted);
    ASTIA_CHECK(!closing.done());

    astia::mod::service_module_waits();
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(state.unmapped == 2);
}

ASTIA_TEST(module_lifecycle_close_unbinds_module_owned_drivers) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    const astia::hw::owner_id owner = astia::mod::driver_owner(id);

    ASTIA_CHECK(owner == astia::hw::owner_id{id.slot + 1});
    ASTIA_CHECK(owner != astia::hw::kernel_owner);

    owner_test_driver        driver;
    astia::hw::driver_handle registered{};

    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
            driver, registered, owner, astia::hw::driver_resource_async) == 0);

    astia::mm::shptr<owner_test_info> info(new owner_test_info(7));

    astia::mm::shptr<astia::hw::device_info> device(
        static_cast<astia::mm::shptr<owner_test_info>&&>(info));

    astia::hw::device_handle bound{};
    astia::i64               bind_result = -1;

    ASTIA_CHECK(astia_test::run_task(
        astia::di::current().resolve<astia::hw::driver_registry>()->bind_device(
            static_cast<astia::mm::shptr<astia::hw::device_info>&&>(device), bound),
        bind_result));
    ASTIA_CHECK(bind_result == 0);
    ASTIA_CHECK(bound.valid());
    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->devices_owned_by(
            owner) == 1);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::busy);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(driver.stop_calls == 1);
    ASTIA_CHECK(driver.remove_calls == 1);
    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->devices_owned_by(
            owner) == 0);
    ASTIA_CHECK(
        !astia::di::current().resolve<astia::hw::driver_registry>()->valid(bound));
    ASTIA_CHECK(astia::di::current()
                    .resolve<astia::hw::driver_registry>()
                    ->registrations_owned_by(owner) == 0);
    ASTIA_CHECK(
        !astia::di::current().resolve<astia::hw::driver_registry>()->valid(registered));
    ASTIA_CHECK(registry_is_empty());
}

ASTIA_TEST(module_lifecycle_close_unregisters_unbound_module_drivers) {
    loader_state state{};

    state.check_registry_at_unmap = true;

    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    const astia::hw::owner_id owner = astia::mod::driver_owner(id);

    owner_test_driver        driver;
    astia::hw::driver_handle registered{};

    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
            driver, registered, owner, astia::hw::driver_resource_async) == 0);
    ASTIA_CHECK(astia::di::current()
                    .resolve<astia::hw::driver_registry>()
                    ->registrations_owned_by(owner) == 1);
    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->valid(registered));

    // No device is bound, so only the registration points into the image.
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::busy);
    ASTIA_CHECK(state.unmapped == 1);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(state.unmapped == 2);
    ASTIA_CHECK(state.registry_empty_at_unmap);
    ASTIA_CHECK(astia::di::current()
                    .resolve<astia::hw::driver_registry>()
                    ->registrations_owned_by(owner) == 0);
    ASTIA_CHECK(
        !astia::di::current().resolve<astia::hw::driver_registry>()->valid(registered));
    ASTIA_CHECK(registry_is_empty());

    auto repeated = astia::mod::close(id);

    repeated.resume();
    ASTIA_CHECK(repeated.done());
    ASTIA_CHECK(repeated.value() != nullptr &&
                *repeated.value() == astia::mod::module_error::stale_id);
    ASTIA_CHECK(state.unmapped == 2);
    ASTIA_CHECK(registry_is_empty());
}

ASTIA_TEST(module_lifecycle_repeated_close_is_idempotent) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(state.unmapped == 2);

    auto repeated = astia::mod::close(id);

    repeated.resume();
    ASTIA_CHECK(repeated.done());
    ASTIA_CHECK(repeated.value() != nullptr &&
                *repeated.value() == astia::mod::module_error::stale_id);
    ASTIA_CHECK(state.unmapped == 2);
    ASTIA_CHECK(registry_is_empty());
}

ASTIA_TEST(module_lifecycle_in_flight_reference_defers_unmap_with_registration) {
    loader_state state{};

    state.check_registry_at_unmap = true;

    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    const astia::hw::owner_id owner = astia::mod::driver_owner(id);

    owner_test_driver        driver;
    astia::hw::driver_handle registered{};

    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
            driver, registered, owner, astia::hw::driver_resource_async) == 0);

    // An in-flight operation (callback or task holding a reference) keeps the
    // image mapped even once its registrations are gone.
    ASTIA_CHECK(astia::mod::acquire(id) == astia::mod::module_error::ok);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(state.unmapped == 1);
    ASTIA_CHECK(astia::di::current()
                    .resolve<astia::hw::driver_registry>()
                    ->registrations_owned_by(owner) == 0);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::busy);

    ASTIA_CHECK(astia::mod::release(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(state.unmapped == 2);
    ASTIA_CHECK(state.registry_empty_at_unmap);
    ASTIA_CHECK(registry_is_empty());
}

ASTIA_TEST(module_lifecycle_close_keeps_module_mapped_when_remove_is_refused) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    const astia::hw::owner_id owner = astia::mod::driver_owner(id);

    owner_test_driver driver;

    driver.remove_error = astia::error_t::ebusy;

    astia::hw::driver_handle registered{};

    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
            driver, registered, owner, astia::hw::driver_resource_async) == 0);

    astia::mm::shptr<owner_test_info> info(new owner_test_info(9));

    astia::mm::shptr<astia::hw::device_info> device(
        static_cast<astia::mm::shptr<owner_test_info>&&>(info));

    astia::hw::device_handle bound{};
    astia::i64               bind_result = -1;

    ASTIA_CHECK(astia_test::run_task(
        astia::di::current().resolve<astia::hw::driver_registry>()->bind_device(
            static_cast<astia::mm::shptr<astia::hw::device_info>&&>(device), bound),
        bind_result));
    ASTIA_CHECK(bind_result == 0);

    auto refused = astia::mod::close(id);

    refused.resume();
    ASTIA_CHECK(refused.done());
    ASTIA_CHECK(refused.value() != nullptr &&
                *refused.value() == astia::mod::module_error::busy);
    ASTIA_CHECK(state.unmapped == 1);
    ASTIA_CHECK(driver.remove_calls == 1);
    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->devices_owned_by(
            owner) == 1);
    ASTIA_CHECK(astia::di::current()
                    .resolve<astia::hw::driver_registry>()
                    ->registrations_owned_by(owner) == 1);
    ASTIA_CHECK(astia::di::current().resolve<astia::hw::driver_registry>()->valid(bound));

    driver.remove_error = astia::error_t::enone;

    auto retried = astia::mod::close(id);

    retried.resume();
    ASTIA_CHECK(retried.done());
    ASTIA_CHECK(retried.value() != nullptr &&
                *retried.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(state.unmapped == 2);
    ASTIA_CHECK(driver.remove_calls == 2);
    ASTIA_CHECK(
        !astia::di::current().resolve<astia::hw::driver_registry>()->valid(bound));
    ASTIA_CHECK(astia::di::current()
                    .resolve<astia::hw::driver_registry>()
                    ->registrations_owned_by(owner) == 0);
    ASTIA_CHECK(
        !astia::di::current().resolve<astia::hw::driver_registry>()->valid(registered));
    ASTIA_CHECK(registry_is_empty());
}

ASTIA_TEST(module_lifecycle_probe_lease_keeps_image_mapped_until_completion) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    const astia::hw::owner_id owner = astia::mod::driver_owner(id);

    probe_gate               gate;
    suspended_probe_driver   driver(gate);
    astia::hw::driver_handle registered{};

    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
            driver, registered, owner, astia::hw::driver_resource_async) == 0);

    astia::mm::shptr<owner_test_info> info(new owner_test_info(31));

    astia::mm::shptr<astia::hw::device_info> device(
        static_cast<astia::mm::shptr<owner_test_info>&&>(info));

    astia::hw::device_handle bound{};
    auto                     binding =
        astia::di::current().resolve<astia::hw::driver_registry>()->bind_device(
            static_cast<astia::mm::shptr<astia::hw::device_info>&&>(device), bound);

    binding.resume();
    ASTIA_CHECK(!binding.done());
    ASTIA_CHECK(gate.parked.load(std::memory_order_acquire) != nullptr);

    astia::mod::module_info observation{};

    ASTIA_CHECK(astia::mod::lookup(id, observation) == astia::mod::module_error::ok);
    ASTIA_CHECK(observation.active_refs == 1);
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::busy);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::busy);
    ASTIA_CHECK(state.unmapped == 1);

    auto parked = gate.parked.load(std::memory_order_acquire);
    if (parked)
        parked.resume();

    ASTIA_CHECK(binding.done());
    ASTIA_CHECK(binding.value() != nullptr && *binding.value() == 0);
    ASTIA_CHECK(bound.valid());

    auto finished = astia::mod::close(id);

    finished.resume();
    ASTIA_CHECK(finished.done());
    ASTIA_CHECK(finished.value() != nullptr &&
                *finished.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(state.unmapped == 2);
    ASTIA_CHECK(driver.stop_calls == 1);
    ASTIA_CHECK(driver.remove_calls == 1);
    ASTIA_CHECK(registry_is_empty());
}

ASTIA_TEST(module_lifecycle_destroyed_probe_releases_image_lease) {
    loader_state                  state{};
    const astia::elf::loader::env env = environment(state);
    astia::mod::module_id         id{};

    ASTIA_CHECK(astia::mod::load_image(blob(module_lifecycle_no_fini_blob,
                                            module_lifecycle_no_fini_blob_len),
                                       env, {}, id) == astia::mod::module_error::ok);

    const astia::hw::owner_id owner = astia::mod::driver_owner(id);

    probe_gate               gate;
    suspended_probe_driver   driver(gate);
    astia::hw::driver_handle registered{};

    ASTIA_CHECK(
        astia::di::current().resolve<astia::hw::driver_registry>()->register_driver(
            driver, registered, owner, astia::hw::driver_resource_async) == 0);

    astia::mm::shptr<owner_test_info> info(new owner_test_info(32));

    astia::mm::shptr<astia::hw::device_info> device(
        static_cast<astia::mm::shptr<owner_test_info>&&>(info));

    astia::hw::device_handle bound{};

    {
        auto binding =
            astia::di::current().resolve<astia::hw::driver_registry>()->bind_device(
                static_cast<astia::mm::shptr<astia::hw::device_info>&&>(device), bound);

        binding.resume();
        ASTIA_CHECK(!binding.done());
        ASTIA_CHECK(gate.parked.load(std::memory_order_acquire) != nullptr);

        astia::mod::module_info observation{};

        ASTIA_CHECK(astia::mod::lookup(id, observation) == astia::mod::module_error::ok);
        ASTIA_CHECK(observation.active_refs == 1);
    }

    astia::mod::module_info observation{};

    ASTIA_CHECK(astia::mod::lookup(id, observation) == astia::mod::module_error::ok);
    ASTIA_CHECK(observation.active_refs == 0);
    ASTIA_CHECK(!bound.valid());
    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::busy);

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(state.unmapped == 2);
    ASTIA_CHECK(astia::di::current()
                    .resolve<astia::hw::driver_registry>()
                    ->registrations_owned_by(owner) == 0);
    ASTIA_CHECK(registry_is_empty());
}

ASTIA_TEST(module_lifecycle_resolves_symbols_between_modules) {
    loader_state state{};

    const astia::elf::loader::env env = environment(state);

    // Before the provider is loaded, the consumer's import cannot resolve.
    const astia::mod::loaded_module* early = load_module_sync(
        blob(module_intermodule_consumer_blob, module_intermodule_consumer_blob_len),
        env);

    ASTIA_CHECK(early == nullptr);

    const astia::mod::loaded_module* provider = load_module_sync(
        blob(module_intermodule_provider_blob, module_intermodule_provider_blob_len),
        env);

    ASTIA_CHECK(provider != nullptr);

    if (provider == nullptr)
        return;

    const astia::u64 provider_value =
        astia::mod::resolve_module_symbol("intermodule_value");

    ASTIA_CHECK(provider_value != 0);
    ASTIA_CHECK(run_loaded_sync(provider) == astia::mod::module_error::ok);

    const astia::mod::loaded_module* consumer = load_module_sync(
        blob(module_intermodule_consumer_blob, module_intermodule_consumer_blob_len),
        env);

    ASTIA_CHECK(consumer != nullptr);

    if (consumer == nullptr)
        return;

    const int* imported = reinterpret_cast<const int*>(provider_value);

    ASTIA_CHECK(imported != nullptr && *imported == 0x5a);

    ASTIA_CHECK(run_loaded_sync(consumer) == astia::mod::module_error::ok);

    const int* result = reinterpret_cast<const int*>(
        astia::mod::resolve_module_symbol("intermodule_result"));

    ASTIA_CHECK(result != nullptr && *result == 0x5a);

    // The provider is pinned while the consumer imports from it.
    ASTIA_CHECK(!unload_module_sync(provider));

    // Once the importer is gone the provider unloads and its exports go.
    ASTIA_CHECK(exit_loaded_sync(consumer));
    ASTIA_CHECK(unload_module_sync(consumer));

    ASTIA_CHECK(astia::mod::resolve_module_symbol("intermodule_value") != 0);

    ASTIA_CHECK(exit_loaded_sync(provider));
    ASTIA_CHECK(unload_module_sync(provider));

    ASTIA_CHECK(astia::mod::resolve_module_symbol("intermodule_value") == 0);
}
