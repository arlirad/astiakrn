// Module registry: the policy layer over the pure ELF loader.
//
// Memory comes from the kernel frame allocator; undefined symbols resolve
// against the linked kernel symbol table. Both are wired in here as plain
// callbacks — no dependency injection, the loader just takes function pointers.

#include "module.hpp"

#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/completion.hpp>
#include <astia/core/handler.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/di/context.hpp>
#include <astia/elf.hpp>
#include <astia/log.hpp>
#include <astia/mm/address_space.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/kernel_mapping.hpp>
#include <astia/module.hpp>
#include <astia/span.hpp>

#include <new>

#if defined(ASTIA_MODULE_HOST_TEST)
#include <pthread.h>
#endif

#include "exports.hpp"
#include "module_symbols.hpp"

#if defined(__arm__)
#include "../arch/armv7/module_layout.hpp"
#endif

#if defined(__powerpc__) && !defined(__powerpc64__)
extern "C" char __text_start;
extern "C" char __text_end;
#endif

#if defined(__mips__)
namespace astia::arch {
    /// Make the instruction cache observe code written through the kernel
    /// alias (MIPS32 SYNCI over the range).
    void sync_instruction_cache(void* base, astia::usz size);
} // namespace astia::arch
#endif

namespace astia::proc {
    class thread;
    thread* current_thread();
} // namespace astia::proc

namespace astia::mod {
#ifdef ASTIA_MODULE_HOST_TEST
    namespace host_test {
        core::task<void> invoke_entry(core::task<void> (*entry)());
        void             invoke_initializer(elf::loader::init_fn initializer);
        void             invoke_finalizer(elf::loader::init_fn finalizer);
    }
#endif

    namespace {
        static_assert(max_modules <= 32, "dependency cycle bitmap covers max_modules");

        /// Refcounted close waiter. One reference belongs to the close
        /// coroutine and one to the slot registration, so a parked task may be
        /// destroyed while a wake delivery is in flight without freeing the
        /// completion under the deliverer. A parked waiter is also linked into
        /// the deferred-delivery list until a normal-context pump takes it.
        struct close_waiter {
            core::completion<module_error> completion{};
            u32                            refs          = 1;
            close_waiter*                  next_deferred = nullptr;
        };

        struct registry_slot {
            loaded_module module{};
            u64           generation  = 0;
            module_state  state       = module_state::free;
            close_waiter* close_wait  = nullptr;
            bool          close_owner = false;
        };

        struct image_allocation;

        inline constexpr u64 image_context_magic    = 0x696d675f63747831ull;
        inline constexpr u64 image_allocation_magic = 0x696d675f616c6c31ull;

        struct load_state {
            u64               magic       = image_context_magic;
            void*             dso         = nullptr;
            image_allocation* image       = nullptr;
            image_allocation* allocations = nullptr;
        };

        struct image_allocation {
            u64                magic = image_allocation_magic;
            mm::kernel_mapping mapping{};
            u64                physical = 0;
            usz                frames   = 0;
            image_allocation*  next     = nullptr;
        };

        image_allocation* find_image_allocation(load_state& state, void* address) {
            for (image_allocation* current = state.allocations; current != nullptr;
                 current                   = current->next) {
                if (current->mapping.mapped_address() == address)
                    return current;
            }

            return nullptr;
        }

        void release_image_allocation(image_allocation* allocation) {
            if (allocation == nullptr)
                return;

            allocation->mapping.release();
            mm::kernel_frames().release(allocation->physical, allocation->frames);
            delete allocation;
        }

        void retain_only_image(load_state& state, image_allocation* retained) {
            image_allocation* current = state.allocations;

            state.allocations = nullptr;

            while (current != nullptr) {
                image_allocation* next = current->next;

                if (current == retained)
                    current->next = nullptr;
                else
                    release_image_allocation(current);

                current = next;
            }
        }

        /// Records where the ELF loader placed each allocated section, so the
        /// symbol registry can compute real symbol addresses.
        inline constexpr usz section_placement_max = 64;

        struct section_placements {
            module_section_address entries[section_placement_max];
            usz                    count = 0;
        };

        void record_section(void* context, u16 shndx, u64 address, u64 /*size*/) {
            auto* placements = static_cast<section_placements*>(context);

            if (placements == nullptr || placements->count == section_placement_max)
                return;

            placements->entries[placements->count++] = {shndx, address};
        }

        struct unload_plan {
            usz                   index = 0;
            module_id             id{};
            void*                 base               = nullptr;
            usz                   size               = 0;
            void*                 context            = nullptr;
            elf::loader::unmap_fn unmap              = nullptr;
            close_waiter*         wakes[max_modules] = {};
            usz                   wake_count         = 0;
        };

        registry_slot  slots[max_modules] = {};
        core::spinlock registry_lock;
        core::spinlock callback_lock;
        loaded_module* active          = nullptr;
        void*          callback_owner  = nullptr;
        u32            execution_owner = 0;

        close_waiter* deferred_waiters = nullptr;

        void* callback_context_owner() {
#if defined(ASTIA_MODULE_HOST_TEST)
            return reinterpret_cast<void*>(static_cast<u64>(pthread_self()));
#else
            return static_cast<void*>(astia::proc::current_thread());
#endif
        }

        bool owns_callback_context_locked() {
            return active != nullptr && callback_owner == callback_context_owner();
        }

        /// True when a close continuation must not be resumed from this call
        /// stack: an interrupt handler, or a module entrypoint/exit callback.
        /// The callback flag is global (any module executing anywhere), which
        /// is intentionally conservative: only the scheduler's normal-context
        /// pump may run teardown.
        bool in_callback_boundary() {
            if (arch::cpu::in_interrupt())
                return true;

            arch::interrupt_spinlock_guard guard(callback_lock);

            return active != nullptr;
        }

        void park_waiter_locked(close_waiter* waiter) {
            if (waiter == nullptr)
                return;

            waiter->next_deferred = deferred_waiters;
            deferred_waiters      = waiter;
        }

        void retain_waiter(close_waiter* waiter) {
            astia::atomic_ref<u32>(waiter->refs)
                .add_fetch(1, astia::memory_order::acq_rel);
        }

        void release_waiter(close_waiter* waiter) {
            if (waiter == nullptr)
                return;

            if (astia::atomic_ref<u32>(waiter->refs)
                    .sub_fetch(1, astia::memory_order::acq_rel) == 0)
                delete waiter;
        }

        void deliver_waiter(close_waiter* waiter, module_error result) {
            if (waiter == nullptr)
                return;

            waiter->completion.complete_deferred(result);
            release_waiter(waiter);
        }

        bool begin_execution() {
            u32 expected = 0;

            return astia::atomic_ref<u32>(execution_owner)
                .compare_exchange_strong(expected, 1, astia::memory_order::acq_rel,
                                         astia::memory_order::acquire);
        }

        void end_execution() {
            astia::atomic_ref<u32>(execution_owner)
                .store(0, astia::memory_order::release);
        }

        /// Serialises module entry/exit and finalizer callbacks. `active` is the
        /// callback-ownership anchor used by the C atexit shims, so exactly one
        /// execution may own it at a time; a concurrent or nested attempt fails
        /// with busy instead of cross-wiring handlers.
        class execution_guard {
            public:
            execution_guard() : _owned(begin_execution()) {}

            ~execution_guard() {
                release();
            }

            execution_guard(const execution_guard&)            = delete;
            execution_guard& operator=(const execution_guard&) = delete;

            bool owned() const {
                return _owned;
            }

            void release() {
                if (_owned) {
                    end_execution();

                    _owned = false;
                }
            }

            private:
            bool _owned;
        };

        /// Installs the atexit/CXA callback owner for one module execution.
        /// The execution gate serialises runs, so a process-global owner is
        /// sufficient; a task-shaped entry must stay on the thread that owns
        /// the context while it may register exit handlers.
        class callback_scope {
            public:
            callback_scope() = default;

            explicit callback_scope(loaded_module* target) {
                install(target);
            }

            ~callback_scope() {
                restore();
            }

            callback_scope(const callback_scope&)            = delete;
            callback_scope& operator=(const callback_scope&) = delete;

            void install(loaded_module* target) {
                arch::interrupt_spinlock_guard guard(callback_lock);

                _previous       = active;
                _previous_owner = callback_owner;
                active          = target;
                callback_owner  = callback_context_owner();
                _installed      = true;
            }

            void restore() {
                if (!_installed)
                    return;

                arch::interrupt_spinlock_guard guard(callback_lock);

                active         = _previous;
                callback_owner = _previous_owner;
                _installed     = false;
            }

            private:
            loaded_module* _previous       = nullptr;
            void*          _previous_owner = nullptr;
            bool           _installed      = false;
        };

        bool published(module_state state) {
            return state == module_state::loaded || state == module_state::running ||
                   state == module_state::exiting;
        }

        bool name_equals(const char* left, const char* right) {
            while (*left != '\0' && *left == *right) {
                ++left;
                ++right;
            }

            return *left == *right;
        }

        void copy_module_name(char (&destination)[max_module_name],
                              const char (&source)[max_module_name]) {
            usz i = 0;

            while (i + 1 < max_module_name && source[i] != '\0') {
                destination[i] = source[i];

                ++i;
            }

            destination[i] = '\0';
        }

        void reset_loaded_module(loaded_module& module) {
            __builtin_memset(static_cast<void*>(&module), 0, sizeof module);
        }

        registry_slot* find_slot_locked(module_id id, module_error& error) {
            error = module_error::not_found;

            if (!id.valid() || id.slot >= max_modules)
                return nullptr;

            registry_slot& slot = slots[id.slot];

            if (slot.generation != id.generation) {
                error = module_error::stale_id;

                return nullptr;
            }

            if (slot.state == module_state::free) {
                error = module_error::stale_id;

                return nullptr;
            }

            error = module_error::ok;

            return &slot;
        }

        registry_slot* reserve_slot_locked() {
            for (registry_slot& slot : slots) {
                if (slot.state == module_state::free) {
                    slot.close_wait  = nullptr;
                    slot.close_owner = false;

                    return &slot;
                }
            }

            return nullptr;
        }

        void abandon_slot(usz index, module_id id) {
            arch::interrupt_spinlock_guard guard(registry_lock);

            registry_slot& slot = slots[index];

            if (slot.module.id == id && slot.state == module_state::loading) {
                slot.state       = module_state::free;
                slot.close_wait  = nullptr;
                slot.close_owner = false;

                ++slot.generation;
                reset_loaded_module(slot.module);
            }
        }

        module_error pin_dependencies_locked(module_id             self,
                                             span<const module_id> dependencies) {
            if (dependencies.size() > max_module_dependencies)
                return module_error::limit;

            for (usz i = 0; i < dependencies.size(); ++i) {
                if (dependencies[i] == self || !dependencies[i].valid())
                    return module_error::invalid_argument;

                for (usz j = 0; j < i; ++j) {
                    if (dependencies[i] == dependencies[j])
                        return module_error::invalid_argument;
                }

                module_error   error    = module_error::ok;
                registry_slot* provider = find_slot_locked(dependencies[i], error);
                if (provider == nullptr)
                    return error;

                if (provider->state != module_state::loaded &&
                    provider->state != module_state::running)
                    return module_error::stale_id;

                if (provider->module.quiescing)
                    return module_error::would_block;
            }

            for (usz i = 0; i < dependencies.size(); ++i) {
                module_error   error    = module_error::ok;
                registry_slot* provider = find_slot_locked(dependencies[i], error);

                ++provider->module.dependent_count;
            }

            return module_error::ok;
        }

        /// Transfers the slot's registry reference to the caller, which must
        /// deliver (or otherwise release) the waiter after dropping the lock.
        close_waiter* take_ready_waiter_locked(registry_slot& slot) {
            if (!slot.module.quiescing || slot.module.active_refs != 0 ||
                slot.module.dependent_count != 0 || slot.module.callback_inflight != 0)
                return nullptr;

            close_waiter* waiter = slot.close_wait;

            slot.close_wait = nullptr;

            return waiter;
        }

        /// Owns one run/exit execution for the whole task lifetime. The
        /// constructor installs the callback context; `finish()` performs the
        /// terminal accounting, while destruction rolls a suspended entry back
        /// to `loaded` and releases its active reference exactly once.
        class execution_session {
            public:
            execution_session(loaded_module* target, bool entry_active)
                : _target(target), _callback(target), _entry_active(entry_active) {}

            ~execution_session() {
                finish(false, true);
            }

            execution_session(const execution_session&)            = delete;
            execution_session& operator=(const execution_session&) = delete;

            /// Successful entry completion: the module stays running.
            void complete_run() {
                finish(true, false);
            }

            /// Successful exit or failure rollback: back to `loaded`.
            void complete_exit() {
                finish(false, true);
            }

            void fail() {
                finish(false, true);
            }

            private:
            void finish(bool keep_running, bool mark_loaded) {
                if (_target == nullptr)
                    return;

                close_waiter* waiter = nullptr;

                {
                    arch::interrupt_spinlock_guard guard(registry_lock);

                    if (_entry_active) {
                        _target->entry_active = false;
                        _entry_active         = false;
                    }

                    if (_target->active_refs > 0)
                        --_target->active_refs;

                    if (!keep_running) {
                        _target->running     = false;
                        _target->initialized = false;
                    }

                    if (mark_loaded) {
                        module_error   error = module_error::ok;
                        registry_slot* slot  = find_slot_locked(_target->id, error);

                        if (slot != nullptr && (slot->state == module_state::running ||
                                                slot->state == module_state::exiting))
                            slot->state = module_state::loaded;
                    }

                    module_error   error = module_error::ok;
                    registry_slot* slot  = find_slot_locked(_target->id, error);
                    if (slot != nullptr)
                        waiter = take_ready_waiter_locked(*slot);
                }

                deliver_waiter(waiter, module_error::ok);

                _target = nullptr;
            }

            loaded_module* _target;
            callback_scope _callback;
            bool           _entry_active;
        };

        void collect_wake_locked(registry_slot& slot, unload_plan& plan) {
            close_waiter* waiter = take_ready_waiter_locked(slot);
            if (waiter == nullptr)
                return;

            if (plan.wake_count < max_modules)
                plan.wakes[plan.wake_count++] = waiter;
            else
                slot.close_wait = waiter;
        }

        bool begin_unload_locked(registry_slot& slot, unload_plan& plan) {
            if (slot.close_wait != nullptr)
                return false;

            plan.index            = static_cast<usz>(&slot - slots);
            plan.id               = slot.module.id;
            plan.base             = slot.module.base;
            plan.size             = slot.module.size;
            plan.context          = slot.module.loader_context;
            plan.unmap            = slot.module.loader_unmap;
            slot.module.quiescing = true;
            slot.state            = module_state::unloading;

            for (usz i = 0; i < slot.module.dependency_count; ++i) {
                module_error   error = module_error::ok;
                registry_slot* provider =
                    find_slot_locked(slot.module.dependencies[i], error);
                if (provider == nullptr)
                    continue;

                if (provider->module.dependent_count > 0)
                    --provider->module.dependent_count;

                collect_wake_locked(*provider, plan);
            }

            slot.module.dependency_count = 0;

            return true;
        }

        void perform_unload(unload_plan& plan) {
            // The provider is gone: drop its exports and import records.
            // Unload was refused while anything still imported from it.
            remove_module_symbols(plan.id);

            if (plan.unmap != nullptr && plan.base != nullptr)
                plan.unmap(plan.context, plan.base, plan.size);

            {
                arch::interrupt_spinlock_guard guard(registry_lock);

                registry_slot& slot = slots[plan.index];

                if (slot.module.id == plan.id && slot.state == module_state::unloading) {
                    slot.state       = module_state::free;
                    slot.close_wait  = nullptr;
                    slot.close_owner = false;

                    ++slot.generation;
                    reset_loaded_module(slot.module);
                }
            }

            for (usz i = 0; i < plan.wake_count; ++i) {
                deliver_waiter(plan.wakes[i], module_error::ok);
            }
        }

        module_error closable_error(const registry_slot& slot) {
            if (slot.module.resident)
                return module_error::resident;

            // A module whose entrypoint has completed stays in the running
            // state; it is idle and may be closed.  A suspended entrypoint
            // still runs module code, so unmapping the image under it is not
            // allowed.
            if (slot.state == module_state::running && slot.module.entry_active)
                return module_error::running;

            if (slot.state == module_state::exiting)
                return module_error::running;

            if (slot.state != module_state::loaded && slot.state != module_state::running)
                return module_error::busy;

            return module_error::ok;
        }

        module_error strict_unloadable_error(const registry_slot& slot) {
            if (slot.module.resident)
                return module_error::resident;

            if (slot.state == module_state::running ||
                slot.state == module_state::exiting)
                return module_error::running;

            if (slot.state != module_state::loaded)
                return module_error::busy;

            if (slot.module.active_refs != 0 || slot.module.dependent_count != 0 ||
                slot.module.callback_inflight != 0)
                return module_error::busy;

            // Another loaded module still imports symbols from this one.
            if (module_symbols_in_use(slot.module.id))
                return module_error::busy;

            if (slot.close_owner || slot.close_wait != nullptr)
                return module_error::busy;

            return module_error::ok;
        }

        bool depends_on_locked(usz start, module_id target, u32& visited) {
            if (start >= max_modules || (visited & (1u << start)) != 0)
                return false;

            visited |= 1u << start;

            const registry_slot& slot = slots[start];

            for (usz i = 0; i < slot.module.dependency_count; ++i) {
                const module_id dependency = slot.module.dependencies[i];
                if (dependency == target)
                    return true;

                if (!dependency.valid() || dependency.slot >= max_modules)
                    continue;

                const registry_slot& provider = slots[dependency.slot];

                if (provider.generation == dependency.generation &&
                    provider.state != module_state::free &&
                    depends_on_locked(dependency.slot, target, visited))
                    return true;
            }

            return false;
        }

        /// Frame-allocator-backed memory for the ELF loader.
        ///
        /// Modules are ET_REL, so the loader always maps relocatably (fixed is
        /// never set). Frames are handed out 4 KiB-aligned, which satisfies any
        /// section alignment a compiler actually emits (<= 4096). The image is
        /// addressed through an owned kernel mapping, so module text stays
        /// executable while a process CR3 is active and the physical frames
        /// have no permanent virtual alias.
        void* image_map(void* context, u64 /*hint*/, usz size, usz align, bool fixed) {
            using fa = mm::allocator;

            if (fixed || size == 0 || align > fa::frame_size) {
                return nullptr; // the frame allocator cannot honor a fixed address
            }

#if defined(__arm__)
            // ARM branches reach +/-32 MiB: images come from the boot-reserved
            // window near the kernel text, already identity-mapped executable.
            // The window is never handed back - a handful of resident modules
            // fit in it many times over.
            constexpr u64 window_size = astia::arch::armv7::module_window_size;

            static u64 window_used = 0;

            const usz aligned =
                (size + fa::frame_size - 1) & ~static_cast<usz>(fa::frame_size - 1);

            if (window_used > window_size || aligned > window_size - window_used)
                return nullptr;

            void* address = reinterpret_cast<void*>(
                astia::arch::armv7::module_window_base + window_used);

            window_used += aligned;

            if (context != nullptr)
                static_cast<load_state*>(context)->dso = address;

            return address;
#else
            usz frames = (size + fa::frame_size - 1) / fa::frame_size;

            // R_PPC_REL24 branches (the ppc32 module ABI's direct calls into
            // the kernel) reach only +-32 MiB.  The frame allocator is free
            // to hand out any buddy block, and the ppce500 initrd at 64 MiB
            // pushes late module allocations far outside that window, so
            // keep the WHOLE image in the window that reaches both ends of
            // kernel text.
            u64 physical_limit = fa::no_physical_limit;

#if defined(__powerpc__) && !defined(__powerpc64__)
            constexpr u64 rel24_reach  = 0x02000000;
            constexpr u64 rel24_margin = 0x00100000;
            const u64     text_start   = reinterpret_cast<u64>(&__text_start);
            const u64     text_end     = reinterpret_cast<u64>(&__text_end);
            const u64     image_bytes  = frames * fa::frame_size;
            const u64     lowest       = text_end + rel24_margin > rel24_reach
                                             ? text_end - rel24_reach + rel24_margin
                                             : 0;
            const u64     highest      = text_start + rel24_reach - rel24_margin;

            if (image_bytes > highest - lowest)
                return nullptr;

            physical_limit = highest - image_bytes;
#endif

            u64 phys = mm::kernel_frames().alloc(frames, mm::frame_flags::contiguous,
                                                 physical_limit);

#if defined(__powerpc__) && !defined(__powerpc64__)
            if (phys != fa::invalid_frame && phys < lowest) {
                // A block below the reach of early kernel text: refuse it
                // rather than load a module whose branches cannot resolve.
                mm::kernel_frames().release(phys, frames);

                return nullptr;
            }
#endif

            if (phys == fa::invalid_frame)
                return nullptr;

            auto* allocation = new image_allocation{};

            if (allocation == nullptr ||
                !allocation->mapping.map(phys, frames * fa::frame_size,
                                         mm::mapping_flags::present |
                                             mm::mapping_flags::writable |
                                             mm::mapping_flags::no_execute)) {
                delete allocation;
                mm::kernel_frames().release(phys, frames);

                return nullptr;
            }

            void* image = allocation->mapping.mapped_address();

            if (context != nullptr) {
                auto* state = static_cast<load_state*>(context);

                allocation->next   = state->allocations;
                state->allocations = allocation;
                state->image       = allocation;
            }

            allocation->physical = phys;
            allocation->frames   = frames;

            if (context != nullptr)
                static_cast<load_state*>(context)->dso = image;

            return image;
#endif
        }

        void image_unmap(void* context, void* address, usz) {
#if defined(__arm__)
            (void) context;
#else
            auto* raw = static_cast<u64*>(context);
            if (raw == nullptr)
                return;

            if (*raw == image_context_magic) {
                auto*             state    = static_cast<load_state*>(context);
                image_allocation* previous = nullptr;
                image_allocation* current  = state->allocations;

                while (current != nullptr) {
                    if (current->mapping.mapped_address() == address) {
                        if (previous == nullptr)
                            state->allocations = current->next;
                        else
                            previous->next = current->next;

                        if (state->image == current)
                            state->image = nullptr;

                        release_image_allocation(current);

                        return;
                    }

                    previous = current;
                    current  = current->next;
                }

                return;
            }

            if (*raw != image_allocation_magic)
                return;

            auto* allocation = static_cast<image_allocation*>(context);

            release_image_allocation(allocation);
#endif
        }

        /// Backs the loader's undefined-symbol resolution with the linked
        /// kernel symbol table. Signature must match elf::loader::resolve_fn.
        u64 image_resolve(void* context, const char* name) {
            if (name != nullptr && name_equals(name, "__dso_handle") &&
                context != nullptr)
                return reinterpret_cast<u64>(static_cast<load_state*>(context)->dso);

            const u64 kernel = resolve(name);
            if (kernel != 0)
                return kernel;

            // Second half of the symbol space: exports of loaded modules.
            if (const u64 exported = resolve_module_symbol(name); exported != 0)
                return exported;

            return 0;
        }

        elf::loader::env production_environment(load_state& state) {
            elf::loader::env env{};

            env.ctx     = &state;
            env.map     = image_map;
            env.unmap   = image_unmap;
            env.resolve = image_resolve;

            return env;
        }

        module_error load_image_impl(span<const u8> image, const elf::loader::env& env,
                                     void*                      persistent_context,
                                     const module_load_options& options, module_id& out) {
            out = {};

            if (image.data() == nullptr || image.size() == 0)
                return module_error::invalid_argument;

            const module_error format_error = validate_module_image_format(image);

            if (format_error != module_error::ok)
                return format_error;

            elf::loader::relocatable_diagnostic    audit_diagnostic{};
            const elf::loader::relocatable_problem audit_problem =
                elf::loader::audit_relocatable(image, &audit_diagnostic);

            if (audit_problem != elf::loader::relocatable_problem::none)
                return module_error::load_failed;

            if (options.dependencies.size() > max_module_dependencies)
                return module_error::limit;

            usz index = max_modules;

            module_id id{};

            {
                arch::interrupt_spinlock_guard guard(registry_lock);
                registry_slot*                 slot = reserve_slot_locked();
                if (slot == nullptr)
                    return module_error::no_space;

                index       = static_cast<usz>(slot - slots);
                slot->state = module_state::loading;

                reset_loaded_module(slot->module);

                slot->module.id = module_id{static_cast<u32>(index), slot->generation};
                id              = slot->module.id;
            }

            elf::loader::image loaded{};
            section_placements placements{};
            elf::loader::env   local_env = env;

            local_env.section     = record_section;
            local_env.section_ctx = &placements;

            elf::loader::relocatable_diagnostic load_diagnostic{};

            if (!elf::loader::load(image, local_env, loaded, &load_diagnostic)) {
                abandon_slot(index, id);

                return module_error::load_failed;
            }

#if defined(__mips__)
            // The image was written through the cacheable KSEG0 window and
            // executes from it: make the instruction cache observe the new
            // text before the entrypoint can run.
            astia::arch::sync_instruction_cache(loaded.base, loaded.size);
#endif

#if !defined(ASTIA_MODULE_HOST_TEST) && (defined(__aarch64__) || defined(__x86_64__))
            // The text group was loaded writable so relocations could patch
            // it. Make the owned text mapping read-only and executable before
            // publishing the image.
            if (loaded.exec_size != 0) {
                auto map = mm::address_space::kernel();

                const u64 text = reinterpret_cast<u64>(loaded.base) + loaded.exec_offset;

                bool protected_text = map.valid();

                for (u64 page = 0; protected_text && page < loaded.exec_size;
                     page += mm::page_size) {
                    protected_text =
                        map.protect(text + page, 1, mm::mapping_flags::present);
                }

                if (!protected_text) {
                    env.unmap(env.ctx, loaded.base, loaded.size);
                    abandon_slot(index, id);

                    return module_error::load_failed;
                }
            }
#endif

            module_error dependency_error = module_error::ok;

            bool success = false;

            load_state*       load_context   = nullptr;
            image_allocation* retained_image = nullptr;

            if (env.unmap == image_unmap && env.ctx != nullptr) {
                load_context   = static_cast<load_state*>(env.ctx);
                retained_image = find_image_allocation(*load_context, loaded.base);
            }

            {
                arch::interrupt_spinlock_guard guard(registry_lock);

                registry_slot& slot = slots[index];

                if (slot.state == module_state::loading && slot.module.id == id) {
                    dependency_error = pin_dependencies_locked(id, options.dependencies);

                    if (load_context != nullptr && retained_image == nullptr)
                        dependency_error = module_error::load_failed;

                    if (dependency_error == module_error::ok) {
                        if (options.name[0] != '\0') {
                            copy_module_name(slot.module.name, options.name);
                        }
                        else {
                            const char fallback[max_module_name] = "module";

                            copy_module_name(slot.module.name, fallback);
                        }

                        slot.module.base = loaded.base;
                        slot.module.size = loaded.size;
                        slot.module.entry =
                            reinterpret_cast<core::task<void> (*)()>(loaded.entry);
                        slot.module.running     = false;
                        slot.module.initialized = false;
                        slot.module.init_count  = loaded.init_count;
                        slot.module.fini_count  = loaded.fini_count;

                        for (usz i = 0; i < loaded.init_count; ++i) {
                            slot.module.init_array[i] = loaded.init_array[i];
                        }

                        for (usz i = 0; i < loaded.fini_count; ++i) {
                            slot.module.fini_array[i] = loaded.fini_array[i];
                        }

                        void* loader_context = persistent_context;

                        if (load_context != nullptr) {
                            loader_context = retained_image;

                            retain_only_image(*load_context, retained_image);

                            load_context->image = nullptr;
                        }

                        slot.module.loader_context    = loader_context;
                        slot.module.loader_unmap      = env.unmap;
                        slot.module.dso_identity      = loaded.base;
                        slot.module.resident          = options.resident;
                        slot.module.active_refs       = 0;
                        slot.module.dependent_count   = 0;
                        slot.module.quiescing         = false;
                        slot.module.callback_inflight = 0;
                        slot.module.dependency_count  = options.dependencies.size();

                        for (usz i = 0; i < options.dependencies.size(); ++i) {
                            slot.module.dependencies[i] = options.dependencies[i];
                        }

                        slot.state = module_state::loaded;
                        out        = id;
                        success    = true;
                    }
                }
            }

            if (!success) {
                if (env.unmap != nullptr && loaded.base != nullptr)
                    env.unmap(env.ctx, loaded.base, loaded.size);

                abandon_slot(index, id);

                return dependency_error == module_error::ok
                           ? module_error::invalid_argument
                           : dependency_error;
            }

            // Publish the module's exports and record the imports it took,
            // so later modules can link against it and it cannot unload
            // while imported.
            register_module_symbols(
                id, image,
                span<const module_section_address>(placements.entries, placements.count));

            return module_error::ok;
        }

        /// Owns the close invocation for its whole lifetime. The slot cannot be
        /// unloaded by another caller while `close_owner` is set, so a waiter
        /// delivery and the close coroutine's final decision never race slot
        /// reuse. Destroying a parked task clears the registration and releases
        /// both waiter references under the registry lock.
        class close_owner_guard {
            public:
            explicit close_owner_guard(module_id id) : _id(id) {}

            ~close_owner_guard() {
                release();
            }

            close_owner_guard(const close_owner_guard&)            = delete;
            close_owner_guard& operator=(const close_owner_guard&) = delete;

            bool owner() const {
                return _owner;
            }

            void claim() {
                _owner = true;
            }

            void adopt(close_waiter* waiter) {
                _waiter = waiter;
            }

            /// The completion delivered; drop the coroutine reference.
            void finish_wait() {
                if (_waiter != nullptr) {
                    release_waiter(_waiter);

                    _waiter = nullptr;
                }
            }

            private:
            void release() {
                close_waiter* registered = nullptr;

                {
                    arch::interrupt_spinlock_guard guard(registry_lock);
                    module_error                   error = module_error::ok;
                    registry_slot*                 slot  = find_slot_locked(_id, error);
                    if (slot != nullptr) {
                        if (_waiter != nullptr && slot->close_wait == _waiter) {
                            slot->close_wait = nullptr;
                            registered       = _waiter;
                        }

                        if (_owner) {
                            slot->close_owner = false;

                            if (slot->state == module_state::loaded)
                                slot->module.quiescing = false;
                        }
                    }
                }

                if (registered != nullptr)
                    release_waiter(registered);

                if (_waiter != nullptr) {
                    release_waiter(_waiter);

                    _waiter = nullptr;
                }

                _owner = false;
            }

            module_id     _id;
            close_waiter* _waiter = nullptr;
            bool          _owner  = false;
        };

        void fill_info(const registry_slot& slot, module_info& info) {
            info.id = slot.module.id;

            copy_module_name(info.name, slot.module.name);

            info.state            = slot.state;
            info.image_size       = slot.module.size;
            info.active_refs      = slot.module.active_refs;
            info.dependency_count = slot.module.dependency_count;
            info.dependent_count  = slot.module.dependent_count;
            info.running          = slot.module.running;
            info.initialized      = slot.module.initialized;
            info.resident         = slot.module.resident;
            info.quiescing        = slot.module.quiescing;

            // An idle started module is closable too: close() runs its exit
            // path first and then unloads it.
            const bool idle =
                slot.state == module_state::loaded ||
                (slot.state == module_state::running && !slot.module.entry_active);

            info.unloadable =
                idle && !slot.module.resident && slot.module.active_refs == 0 &&
                slot.module.dependent_count == 0 && slot.module.callback_inflight == 0 &&
                !slot.close_owner && slot.close_wait == nullptr && !slot.module.quiescing;
        }

        /// Snapshot of caller options at call time. `core::task` starts
        /// suspended, so the public open wrapper copies the dependency list
        /// before returning the task; the coroutine frame then owns only value
        /// parameters.
        struct open_parameters {
            bool      resident                              = false;
            bool      too_many                              = false;
            usz       dependency_count                      = 0;
            module_id dependencies[max_module_dependencies] = {};
            char      name[max_module_name]                 = {};
        };

        open_parameters capture_options(const module_load_options& options) {
            open_parameters captured{};

            captured.resident = options.resident;

            copy_module_name(captured.name, options.name);

            if (options.dependencies.size() > max_module_dependencies) {
                captured.too_many = true;

                return captured;
            }

            captured.dependency_count = options.dependencies.size();

            for (usz i = 0; i < options.dependencies.size(); ++i) {
                captured.dependencies[i] = options.dependencies[i];
            }

            return captured;
        }

        module_load_options options_from(const open_parameters& captured) {
            module_load_options options{};

            options.resident = captured.resident;
            options.dependencies =
                span<const module_id>(captured.dependencies, captured.dependency_count);

            copy_module_name(options.name, captured.name);

            return options;
        }

        core::task<module_open_result> open_task(span<const u8>   image,
                                                 elf::loader::env env,
                                                 open_parameters  parameters) {
            module_open_result result{};

            if (parameters.too_many) {
                result.error = module_error::limit;

                co_return result;
            }

            const module_load_options options = options_from(parameters);

            result.error = validate_module_image_format(image);

            if (result.error != module_error::ok)
                co_return result;

            result.error = load_image(image, env, options, result.id);

            co_return result;
        }

        core::task<module_open_result> open_task(span<const u8>  image,
                                                 open_parameters parameters) {
            module_open_result result{};

            if (parameters.too_many) {
                result.error = module_error::limit;

                co_return result;
            }

            load_state                state{};
            const elf::loader::env    env     = production_environment(state);
            const module_load_options options = options_from(parameters);

            result.error = validate_module_image_format(image);

            if (result.error != module_error::ok)
                co_return result;

            result.error = load_image(image, env, options, result.id);

            co_return result;
        }
    } // namespace

    int module_errno(module_error error) noexcept {
        switch (error) {
        case module_error::ok:
            return 0;
        case module_error::invalid_argument:
        case module_error::not_running:
        case module_error::dependency:
            return -EINVAL;
        case module_error::not_found:
        case module_error::stale_id:
            return -ENOENT;
        case module_error::no_space:
            return -ENOSPC;
        case module_error::no_memory:
            return -ENOMEM;
        case module_error::limit:
            return -E2BIG;
        case module_error::load_failed:
            return -ENOEXEC;
        case module_error::busy:
        case module_error::running:
            return -EBUSY;
        case module_error::would_block:
            return -EAGAIN;
        case module_error::resident:
            return -EPERM;
        case module_error::cycle:
            return -EDEADLK;
        case module_error::access:
            return -EACCES;
        case module_error::canceled:
            return -ECANCELED;
        }

        return -EINVAL;
    }

    core::task<module_open_result> open(span<const u8> image, const elf::loader::env& env,
                                        const module_load_options& options) {
        return open_task(image, env, capture_options(options));
    }

    core::task<module_open_result> open(span<const u8>             image,
                                        const module_load_options& options) {
        return open_task(image, capture_options(options));
    }

    module_error load_image(span<const u8> image, const elf::loader::env& env,
                            const module_load_options& options, module_id& out) {
        return load_image_impl(image, env, env.ctx, options, out);
    }

    module_error load_image(span<const u8> image, const module_load_options& options,
                            module_id& out) {
        load_state       state{};
        elf::loader::env env = production_environment(state);

        return load_image_impl(image, env, nullptr, options, out);
    }

    core::task<module_error> run(module_id id) {
        execution_guard execution;

        if (!execution.owned())
            co_return module_error::busy;

        loaded_module* target = nullptr;

        {
            arch::interrupt_spinlock_guard guard(registry_lock);
            module_error                   error = module_error::ok;
            registry_slot*                 slot  = find_slot_locked(id, error);
            if (slot == nullptr)
                co_return error;

            if (slot->state == module_state::running)
                co_return module_error::busy;

            if (slot->state != module_state::loaded)
                co_return slot->state == module_state::loading
                    ? module_error::busy
                    : module_error::invalid_argument;

            if (slot->module.quiescing)
                co_return module_error::would_block;

            slot->state               = module_state::running;
            slot->module.running      = true;
            slot->module.entry_active = true;

            ++slot->module.active_refs;

            target = &slot->module;
        }

        execution_session session(target, true);

        for (usz i = 0; i < target->init_count; ++i) {
            if (target->init_array[i] != nullptr) {
#ifdef ASTIA_MODULE_HOST_TEST
                host_test::invoke_initializer(target->init_array[i]);
#else
                target->init_array[i]();
#endif
            }
        }

        {
            arch::interrupt_spinlock_guard guard(registry_lock);

            target->initialized = true;
        }

        if (target->entry == nullptr) {
            session.fail();
            execution.release();

            co_return module_error::load_failed;
        }
#ifdef ASTIA_MODULE_HOST_TEST
        const error_t entry_result = co_await host_test::invoke_entry(target->entry);
#else
        const error_t entry_result = co_await target->entry();
#endif
        if (entry_result != error_t::enone) {
            session.fail();
            execution.release();

            co_return entry_result == error_t::enomem ? module_error::no_memory
                                                      : module_error::load_failed;
        }

        session.complete_run();
        execution.release();

        co_return module_error::ok;
    }

    module_error run_boot(module_id id) {
        core::task<module_error> running = run(id);

        if (!running.valid())
            return running.error() == error_t::enomem ? module_error::no_memory
                                                      : module_error::load_failed;

        running.resume();

        if (!running.done()) {
            running.reset();

            return module_error::would_block;
        }

        const error_t error = running.error();

        if (error != error_t::enone)
            return error == error_t::enomem ? module_error::no_memory
                                            : module_error::load_failed;

        return *running.value();
    }

    core::task<module_error> exit(module_id id) {
        execution_guard execution;

        if (!execution.owned())
            co_return module_error::busy;

        loaded_module* target = nullptr;

        {
            arch::interrupt_spinlock_guard guard(registry_lock);
            module_error                   error = module_error::ok;
            registry_slot*                 slot  = find_slot_locked(id, error);
            if (slot == nullptr)
                co_return error;

            if (slot->state != module_state::running)
                co_return module_error::not_running;

            if (slot->module.entry_active)
                co_return module_error::busy;

            slot->state = module_state::exiting;

            ++slot->module.active_refs;

            target = &slot->module;
        }

        execution_session session(target, false);

        finalize_exit_handlers(nullptr);

        for (usz i = target->fini_count; i != 0; --i) {
            if (target->fini_array[i - 1] != nullptr) {
#ifdef ASTIA_MODULE_HOST_TEST
                host_test::invoke_finalizer(target->fini_array[i - 1]);
#else
                target->fini_array[i - 1]();
#endif
            }
        }

        finalize_exit_handlers(nullptr);
        session.complete_exit();
        execution.release();

        co_return module_error::ok;
    }

    module_error unload(module_id id) {
        unload_plan plan{};

        {
            arch::interrupt_spinlock_guard guard(registry_lock);
            module_error                   error = module_error::ok;
            registry_slot*                 slot  = find_slot_locked(id, error);
            if (slot == nullptr)
                return error;

            error = strict_unloadable_error(*slot);

            if (error != module_error::ok)
                return error;

            // A synchronous unload cannot stop drivers; close() must do that
            // first so the module image outlives its bound callbacks and the
            // registrations that point at its driver objects.
            const hw::owner_id owner = driver_owner(id);

            if (di::current().resolve<hw::driver_registry>()->devices_owned_by(owner) !=
                    0 ||
                di::current().resolve<hw::driver_registry>()->registrations_owned_by(
                    owner) != 0)
                return module_error::busy;

            if (!begin_unload_locked(*slot, plan))
                return module_error::busy;
        }

        perform_unload(plan);

        return module_error::ok;
    }

    core::task<module_error> close(module_id id) {
        close_owner_guard ownership(id);

        // Validate the generation before using its owner token: a stale id
        // must not tear down the drivers of the slot's next occupant.
        {
            arch::interrupt_spinlock_guard guard(registry_lock);
            module_error                   error = module_error::ok;

            if (find_slot_locked(id, error) == nullptr)
                co_return error;
        }

        // A started module keeps its finalizers and registered exit handlers
        // until exit() runs them.  Do that before tearing the image down, so
        // driver remove code still runs against mapped module code.  Resident
        // modules and modules with a suspended entrypoint are left to
        // closable_error() below: the former can never unload, the latter
        // still has module code on the stack.
        bool needs_exit = false;

        {
            arch::interrupt_spinlock_guard guard(registry_lock);
            module_error                   error = module_error::ok;
            registry_slot*                 slot  = find_slot_locked(id, error);

            if (slot != nullptr && slot->state == module_state::running &&
                !slot->module.resident && !slot->module.entry_active)
                needs_exit = true;
        }

        if (needs_exit) {
            auto exited = co_await exit(id);
            if (!exited)
                co_return exited.error == error_t::enomem ? module_error::no_memory
                                                          : module_error::load_failed;

            if (exited.value != module_error::ok)
                co_return exited.value;
        }

        // A module owns every driver it registered.  Stop and remove those
        // bindings while the module image and its callbacks are still live.
        // A refused remove keeps its binding registered, so the unmap below
        // must not run: the image could still be reached from a callback.
        const hw::owner_id owner = driver_owner(id);

        if (di::current().resolve<hw::driver_registry>()->devices_owned_by(owner) != 0) {
            const auto released =
                co_await di::current().resolve<hw::driver_registry>()->unbind_owner(
                    owner);

            if (!released || released.value < 0)
                co_return module_error::busy;
        }

        // A registration with no bound device is still a raw `driver*` into
        // the image, reachable from every later bind_device() scan.  Drop it
        // before the image can be unmapped.
        if (di::current().resolve<hw::driver_registry>()->registrations_owned_by(owner) !=
            0) {
            const i64 removed =
                di::current().resolve<hw::driver_registry>()->unregister_owner(owner);

            if (removed < 0 ||
                di::current().resolve<hw::driver_registry>()->registrations_owned_by(
                    owner) != 0)
                co_return module_error::busy;
        }

        // A handler is another raw entry point into the image, reachable
        // from every later dispatch.  Unlike a driver registration it is
        // not torn down here: dispatch may be running module code right
        // now, and the handler registry has no active-reference gate to
        // wait on.  The module must drop its handlers from the exit path
        // before it can unload.
        if (core::handlers_owned_by(owner.token) != 0)
            co_return module_error::busy;

        while (true) {
            close_waiter* waiter = new (std::nothrow) close_waiter();
            if (waiter == nullptr)
                co_return module_error::no_memory;

            ownership.adopt(waiter);

            unload_plan  plan{};
            module_error early = module_error::ok;

            bool wait = false;

            {
                arch::interrupt_spinlock_guard guard(registry_lock);
                module_error                   error = module_error::ok;
                registry_slot*                 slot  = find_slot_locked(id, error);
                if (slot == nullptr)
                    early = error;
                else if (slot->close_owner && !ownership.owner())
                    early = module_error::busy;
                else
                    early = closable_error(*slot);

                if (early == module_error::ok) {
                    if (!ownership.owner()) {
                        slot->close_owner = true;

                        ownership.claim();
                    }

                    slot->module.quiescing = true;

                    if (slot->module.active_refs == 0 &&
                        slot->module.dependent_count == 0 &&
                        slot->module.callback_inflight == 0) {
                        // A callback that ran during teardown may have
                        // registered another driver.  Every reference is
                        // drained, so nothing can add one now: this final
                        // scan closes the window between the teardown above
                        // and the unmap below.
                        if (di::current()
                                .resolve<hw::driver_registry>()
                                ->registrations_owned_by(owner) != 0)
                            (void) di::current()
                                .resolve<hw::driver_registry>()
                                ->unregister_owner(owner);

                        if (di::current()
                                .resolve<hw::driver_registry>()
                                ->registrations_owned_by(owner) != 0)
                            early = module_error::busy;
                        else if (!begin_unload_locked(*slot, plan))
                            early = module_error::busy;
                    }
                    else if (slot->close_wait != nullptr) {
                        early = module_error::busy;
                    }
                    else {
                        retain_waiter(waiter);

                        slot->close_wait = waiter;
                        wait             = true;
                    }
                }
            }

            if (early != module_error::ok)
                co_return early;

            if (!wait) {
                perform_unload(plan);

                co_return module_error::ok;
            }

            auto result = co_await waiter->completion;

            ownership.finish_wait();

            if (!result)
                co_return module_error::canceled;

            if (result.value != module_error::ok)
                co_return result.value;
        }
    }

    module_error cancel_close(module_id id) {
        close_waiter* waiter = nullptr;

        {
            arch::interrupt_spinlock_guard guard(registry_lock);
            module_error                   error = module_error::ok;
            registry_slot*                 slot  = find_slot_locked(id, error);
            if (slot == nullptr)
                return error;

            if (!slot->close_owner)
                return module_error::ok;

            if (slot->close_wait == nullptr)
                return module_error::busy;

            waiter                 = slot->close_wait;
            slot->close_wait       = nullptr;
            slot->module.quiescing = false;
        }

        deliver_waiter(waiter, module_error::canceled);

        return module_error::ok;
    }

    module_error lookup(module_id id, module_info& out) {
        arch::interrupt_spinlock_guard guard(registry_lock);
        module_error                   error = module_error::ok;
        registry_slot*                 slot  = find_slot_locked(id, error);
        if (slot == nullptr)
            return error;

        if (!published(slot->state))
            return module_error::busy;

        fill_info(*slot, out);

        return module_error::ok;
    }

    usz snapshot(span<module_info> out, usz* total) {
        arch::interrupt_spinlock_guard guard(registry_lock);

        usz written = 0;
        usz visible = 0;

        for (const registry_slot& slot : slots) {
            if (!published(slot.state))
                continue;

            ++visible;

            if (written < out.size())
                fill_info(slot, out[written++]);
        }

        if (total != nullptr)
            *total = visible;

        return written;
    }

    module_error snapshot_module(module_id id, module_info& out,
                                 span<module_id> dependencies, usz& dependency_total) {
        dependency_total = 0;

        arch::interrupt_spinlock_guard guard(registry_lock);
        module_error                   error = module_error::ok;
        registry_slot*                 slot  = find_slot_locked(id, error);
        if (slot == nullptr)
            return error;

        if (!published(slot->state))
            return module_error::busy;

        fill_info(*slot, out);

        dependency_total = slot->module.dependency_count;

        const usz count = dependencies.size() < slot->module.dependency_count
                              ? dependencies.size()
                              : slot->module.dependency_count;

        for (usz i = 0; i < count; ++i) {
            dependencies[i] = slot->module.dependencies[i];
        }

        return module_error::ok;
    }

    module_error dependency_at(module_id id, usz index, module_id& out) {
        out = {};

        arch::interrupt_spinlock_guard guard(registry_lock);
        module_error                   error = module_error::ok;
        registry_slot*                 slot  = find_slot_locked(id, error);
        if (slot == nullptr)
            return error;

        if (!published(slot->state))
            return module_error::busy;

        if (index >= slot->module.dependency_count)
            return module_error::not_found;

        out = slot->module.dependencies[index];

        return module_error::ok;
    }

    module_error add_dependency(module_id dependent, module_id dependency) {
        arch::interrupt_spinlock_guard guard(registry_lock);
        module_error                   error = module_error::ok;
        registry_slot* dependent_slot        = find_slot_locked(dependent, error);
        if (dependent_slot == nullptr)
            return error;

        registry_slot* provider_slot = find_slot_locked(dependency, error);
        if (provider_slot == nullptr)
            return error;

        if (dependent == dependency)
            return module_error::invalid_argument;

        if ((dependent_slot->state != module_state::loaded &&
             dependent_slot->state != module_state::running) ||
            (provider_slot->state != module_state::loaded &&
             provider_slot->state != module_state::running))
            return module_error::busy;

        if (dependent_slot->module.quiescing || provider_slot->module.quiescing)
            return module_error::would_block;

        for (usz i = 0; i < dependent_slot->module.dependency_count; ++i) {
            if (dependent_slot->module.dependencies[i] == dependency)
                return module_error::ok;
        }

        if (dependent_slot->module.dependency_count == max_module_dependencies)
            return module_error::limit;

        u32 visited = 0;

        if (depends_on_locked(dependency.slot, dependent, visited))
            return module_error::cycle;

        dependent_slot->module.dependencies[dependent_slot->module.dependency_count++] =
            dependency;

        ++provider_slot->module.dependent_count;

        return module_error::ok;
    }

    module_error remove_dependency(module_id dependent, module_id dependency) {
        close_waiter* waiter = nullptr;

        {
            arch::interrupt_spinlock_guard guard(registry_lock);
            module_error                   error = module_error::ok;
            registry_slot* dependent_slot        = find_slot_locked(dependent, error);
            if (dependent_slot == nullptr)
                return error;

            bool found = false;

            for (usz i = 0; i < dependent_slot->module.dependency_count; ++i) {
                if (dependent_slot->module.dependencies[i] != dependency)
                    continue;

                dependent_slot->module.dependencies[i] =
                    dependent_slot->module
                        .dependencies[--dependent_slot->module.dependency_count];
                found = true;

                break;
            }

            if (!found)
                return module_error::not_found;

            registry_slot* provider_slot = find_slot_locked(dependency, error);

            if (provider_slot != nullptr && provider_slot->module.dependent_count > 0) {
                --provider_slot->module.dependent_count;

                waiter = take_ready_waiter_locked(*provider_slot);
            }
        }

        if (waiter != nullptr)
            deliver_waiter(waiter, module_error::ok);

        return module_error::ok;
    }

    module_error acquire(module_id id) {
        arch::interrupt_spinlock_guard guard(registry_lock);
        module_error                   error = module_error::ok;
        registry_slot*                 slot  = find_slot_locked(id, error);
        if (slot == nullptr)
            return error;

        if (slot->module.quiescing)
            return module_error::would_block;

        if (slot->state != module_state::loaded && slot->state != module_state::running)
            return module_error::busy;

        if (slot->module.active_refs == ~u32{0})
            return module_error::limit;

        ++slot->module.active_refs;

        return module_error::ok;
    }

    module_error release(module_id id) {
        const bool must_defer = in_callback_boundary();

        close_waiter* waiter = nullptr;

        {
            arch::interrupt_spinlock_guard guard(registry_lock);
            module_error                   error = module_error::ok;
            registry_slot*                 slot  = find_slot_locked(id, error);
            if (slot == nullptr)
                return error;

            if (slot->module.active_refs == 0)
                return module_error::invalid_argument;

            --slot->module.active_refs;

            waiter = take_ready_waiter_locked(*slot);

            if (waiter != nullptr && must_defer) {
                park_waiter_locked(waiter);

                waiter = nullptr;
            }
        }

        if (waiter != nullptr)
            deliver_waiter(waiter, module_error::ok);

        return module_error::ok;
    }

    void service_module_waits() {
        if (in_callback_boundary())
            return;

        while (true) {
            close_waiter* waiter = nullptr;

            {
                arch::interrupt_spinlock_guard guard(registry_lock);

                waiter = deferred_waiters;

                if (waiter != nullptr) {
                    deferred_waiters      = waiter->next_deferred;
                    waiter->next_deferred = nullptr;
                }
            }

            if (waiter == nullptr)
                break;

            deliver_waiter(waiter, module_error::ok);
        }
    }

    hw::owner_id driver_owner(module_id id) {
        if (!id.valid())
            return hw::kernel_owner;

        return hw::owner_id{id.slot + 1};
    }

    hw::owner_id active_driver_owner() {
        return driver_owner(active_module_id());
    }

    void* hold_owner_image(u32 owner_token) {
        mod::module_id id{};

        {
            astia::arch::interrupt_spinlock_guard guard(registry_lock);

            const u32 slot = owner_token == 0 ? 0 : owner_token - 1;

            if (owner_token == 0 || slot >= max_modules ||
                slots[slot].state == module_state::free)
                return nullptr;

            id = slots[slot].module.id;
        }

        if (acquire(id) != module_error::ok)
            return nullptr;

        auto* token = new (std::nothrow) module_id(id);
        if (token == nullptr) {
            (void) release(id);

            return nullptr;
        }

        return token;
    }

    void release_image(void* token) {
        if (token == nullptr)
            return;

        auto* id = static_cast<module_id*>(token);

        (void) release(*id);

        delete id;
    }

    bool hold_owner(hw::owner_id owner, void** token) {
        if (token == nullptr)
            return false;

        *token = nullptr;

        if (owner == hw::kernel_owner)
            return true;

        *token = hold_owner_image(owner.token);

        return *token != nullptr;
    }

    void release_owner(void* token) {
        release_image(token);
    }

    void install_owner_hooks() {
        hw::set_owner_resolver(&active_driver_owner);
        hw::set_owner_lifetime_hooks({&hold_owner, &release_owner});

        dev::set_device_file_owner_hooks(&hw::current_owner, &hw::retain_owner,
                                         &hw::release_owner);
    }

    module_id active_module_id() {
        arch::interrupt_spinlock_guard guard(callback_lock);

        // A lease belongs to the module whose entrypoint is executing on
        // *this* thread. `active != nullptr` is not ownership: an interrupt or
        // another CPU can run while some module is active, and binding a lease
        // there would let the caller mark or protect the wrong image. Match the
        // exit-handler boundary exactly, and reject interrupt context where no
        // entrypoint can be running on this stack.
        if (arch::cpu::in_interrupt() || !owns_callback_context_locked())
            return {};

        return active->id;
    }

    bool quiesced(module_id id) {
        arch::interrupt_spinlock_guard guard(registry_lock);
        module_error                   error = module_error::ok;
        registry_slot*                 slot  = find_slot_locked(id, error);

        return slot != nullptr && slot->state == module_state::loaded &&
               !slot->module.running && slot->module.active_refs == 0;
    }

    module_error make_resident(module_id id) {
        arch::interrupt_spinlock_guard guard(registry_lock);
        module_error                   error = module_error::ok;
        registry_slot*                 slot  = find_slot_locked(id, error);
        if (slot == nullptr)
            return error;

        if (!published(slot->state))
            return module_error::busy;

        if (slot->module.quiescing)
            return module_error::would_block;

        slot->module.resident = true;

        return module_error::ok;
    }

#ifdef ASTIA_MODULE_HOST_TEST
    module_error clear_resident_for_test(module_id id) {
        arch::interrupt_spinlock_guard guard(registry_lock);
        module_error                   error = module_error::ok;
        registry_slot*                 slot  = find_slot_locked(id, error);
        if (slot == nullptr)
            return error;

        slot->module.resident = false;

        return module_error::ok;
    }

    const loaded_module* inspect_for_test(module_id id) {
        arch::interrupt_spinlock_guard guard(registry_lock);
        module_error                   error = module_error::ok;
        registry_slot*                 slot  = find_slot_locked(id, error);

        return slot == nullptr ? nullptr : &slot->module;
    }
#endif

    int register_exit_handler(void (*handler)(void)) {
        if (handler == nullptr)
            return -1;

        arch::interrupt_spinlock_guard guard(callback_lock);

        if (!owns_callback_context_locked())
            return -1;

        for (usz i = 0; i < active->exit_count; ++i) {
            if (!active->exit_handlers[i].removed)
                continue;

            active->exit_handlers[i] = {handler, nullptr, nullptr, active->dso_identity,
                                        false};

            return 0;
        }

        if (active->exit_count == loaded_module::max_exit_handlers)
            return -1;

        active->exit_handlers[active->exit_count++] = {handler, nullptr, nullptr,
                                                       active->dso_identity, false};

        return 0;
    }

    int register_exit_handler(void (*handler)(void*), void* argument, void* dso) {
        if (handler == nullptr)
            return -1;

        arch::interrupt_spinlock_guard guard(callback_lock);

        if (!owns_callback_context_locked())
            return -1;

        void* identity = dso != nullptr ? dso : active->dso_identity;

        for (usz i = 0; i < active->exit_count; ++i) {
            if (!active->exit_handlers[i].removed)
                continue;

            active->exit_handlers[i] = {nullptr, handler, argument, identity, false};

            return 0;
        }

        if (active->exit_count == loaded_module::max_exit_handlers)
            return -1;

        active->exit_handlers[active->exit_count++] = {nullptr, handler, argument,
                                                       identity, false};

        return 0;
    }

    void finalize_exit_handlers(void* dso) {
        while (true) {
            loaded_module::exit_handler handler{};
            loaded_module*              target = nullptr;

            {
                arch::interrupt_spinlock_guard guard(callback_lock);

                if (!owns_callback_context_locked())
                    return;

                usz selected = active->exit_count;

                for (usz i = active->exit_count; i != 0; --i) {
                    const loaded_module::exit_handler& candidate =
                        active->exit_handlers[i - 1];

                    if (!candidate.removed && (dso == nullptr || candidate.dso == dso)) {
                        selected = i - 1;

                        break;
                    }
                }

                if (selected == active->exit_count)
                    break;

                active->exit_handlers[selected].removed = true;
                handler                                 = active->exit_handlers[selected];
                target                                  = active;

                arch::interrupt_spinlock_guard registry_guard(registry_lock);

                ++target->callback_inflight;
            }

            if (handler.plain != nullptr)
                handler.plain();
            else if (handler.cxa != nullptr)
                handler.cxa(handler.argument);

            close_waiter* waiter = nullptr;

            {
                arch::interrupt_spinlock_guard guard(registry_lock);

                if (target->callback_inflight > 0)
                    --target->callback_inflight;

                if (target->callback_inflight == 0) {
                    module_error   error = module_error::ok;
                    registry_slot* slot  = find_slot_locked(target->id, error);
                    if (slot != nullptr)
                        waiter = take_ready_waiter_locked(*slot);
                }
            }

            deliver_waiter(waiter, module_error::ok);
        }

        arch::interrupt_spinlock_guard guard(callback_lock);

        if (!owns_callback_context_locked())
            return;

        usz remaining = 0;

        for (usz i = 0; i < active->exit_count; ++i) {
            if (!active->exit_handlers[i].removed)
                active->exit_handlers[remaining++] = active->exit_handlers[i];
        }

        active->exit_count = remaining;
    }

    usz count() {
        arch::interrupt_spinlock_guard guard(registry_lock);

        usz count = 0;

        for (const registry_slot& slot : slots) {
            if (published(slot.state))
                ++count;
        }

        return count;
    }
} // namespace astia::mod

namespace astia::module {
    namespace {
        core::task<i64> registered_io(const char* path, void* buffer, u32 length,
                                      u64 offset, u32 flags, bool write) {
            if (path == nullptr || buffer == nullptr || length == 0)
                co_return -EINVAL;

            // A deferred-ready completion can resume this task with interrupts
            // masked (the scheduler services ready files under its yield gate).
            // Device completions need IRQs, so restore the caller's IRQ state
            // for the duration of the I/O and put it back before returning.
            struct irq_scope {
                bool was_enabled = arch::cpu::check_interrupts();

                irq_scope() {
                    if (!was_enabled)
                        arch::cpu::interrupts();
                }

                ~irq_scope() {
                    if (!was_enabled)
                        arch::cpu::nointerrupts();
                }
            } irqs;

            auto file = fs::open(path, flags);
            if (!file)
                co_return -ENOENT;

            if (write) {
                auto result = co_await file->write(
                    span<const u8>(static_cast<const u8*>(buffer), length), offset, {});
                if (!result)
                    co_return error_errno(result.error);

                co_return result.value == static_cast<i64>(length) ? 0 : result.value;
            }

            auto result = co_await file->read(span<u8>(static_cast<u8*>(buffer), length),
                                              offset, {});
            if (!result)
                co_return error_errno(result.error);

            co_return result.value == static_cast<i64>(length) ? 0 : result.value;
        }
    } // namespace

    core::task<i64> read_registered(const char* path, void* buffer, u32 length,
                                    u64 offset) {
        return registered_io(path, buffer, length, offset, ASTIA_AIO_O_RDONLY, false);
    }

    core::task<i64> write_registered(const char* path, const void* buffer, u32 length,
                                     u64 offset) {
        return registered_io(path, const_cast<void*>(buffer), length, offset,
                             ASTIA_AIO_O_WRONLY, true);
    }

    int callback_context() {
        return arch::cpu::in_interrupt() ? 1 : 0;
    }
} // namespace astia::module

namespace astia::mod {
    core::task<bool> run_selftests() {
        const bool interrupts = arch::cpu::check_interrupts();
        if (!interrupts)
            arch::cpu::interrupts();

        auto passed = co_await di::current().resolve<hw::driver_registry>()->selftests();

        if (!interrupts)
            arch::cpu::nointerrupts();

        co_return passed&& passed.value;
    }
} // namespace astia::mod

extern "C" int astia_module_register_atexit(void (*handler)(void)) {
    return astia::mod::register_exit_handler(handler);
}

extern "C" int astia_module_register_cxa_atexit(void (*handler)(void*), void* argument,
                                                void* dso) {
    return astia::mod::register_exit_handler(handler, argument, dso);
}

extern "C" void astia_module_finalize_cxa(void* dso) {
    return astia::mod::finalize_exit_handlers(dso);
}
