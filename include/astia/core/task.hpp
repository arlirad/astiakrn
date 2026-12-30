#pragma once

#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/core/resume_queue.hpp>
#include <astia/error.hpp>
#include <astia/optional.hpp>
#include <astia/resource_limits.hpp>

#include <type_traits>

#include <coroutine>
#include <new>

#if defined(ASTIA_HOST_TEST) || defined(ASTIA_MODULE_HOST_TEST)
extern "C" void astia_task_context_lock() __attribute__((weak));
extern "C" void astia_task_context_unlock() __attribute__((weak));
#else
extern "C" void astia_task_context_lock();
extern "C" void astia_task_context_unlock();
#endif

namespace astia::core::detail {
#if defined(ASTIA_TASK_DEBUG)
    // Canary ring around every coroutine frame: the frame is allocated with
    // padding on both sides and a size-keyed tail canary, so a wild write into
    // it is caught at the next suspend/resume instead of corrupting the resume
    // pointer silently.  A weak hook lets the kernel port print the evidence.
    inline constexpr u64 frame_guard_magic   = 0x4652414d45477564ull; // FRAMEud
    inline constexpr usz frame_guard_padding = 32;

    extern "C" void astia_frame_guard_failed(const void* frame) __attribute__((weak));

    inline void check_frame_guard(void* frame) {
        if (frame == nullptr)
            return;

        auto* const raw = static_cast<u8*>(frame) - frame_guard_padding;

        const u64  size  = *reinterpret_cast<const u64*>(raw + 8);
        const bool front = *reinterpret_cast<const u64*>(raw) == frame_guard_magic;
        const bool back = *reinterpret_cast<const u64*>(static_cast<u8*>(frame) + size) ==
                          (frame_guard_magic ^ size);

        if (!front || !back) {
            if (astia_frame_guard_failed != nullptr)
                astia_frame_guard_failed(frame);

            __builtin_trap();
        }
    }

    inline void* guard_allocate(usz size) {
        void* raw = ::operator new(size + 2 * frame_guard_padding);
        if (raw == nullptr)
            return nullptr;

        auto* words = static_cast<u64*>(raw);

        words[0] = frame_guard_magic;
        words[1] = size;

        auto* frame = static_cast<u8*>(raw) + frame_guard_padding;

        *reinterpret_cast<u64*>(frame + size) = frame_guard_magic ^ size;

        return frame;
    }

    inline void guard_release(void* frame) {
        if (frame == nullptr)
            return;

        check_frame_guard(frame);

        ::operator delete(static_cast<u8*>(frame) - frame_guard_padding);
    }
#endif
} // namespace astia::core::detail

namespace astia::core {
    namespace detail {
        struct resume_context;
    }

    struct task_link;

    namespace detail {
        struct resume_context {
            bool                    active = false;
            std::coroutine_handle<> pending{};
            task_link*              links = nullptr;
        };

        /// Observe coroutine completion through a compiler barrier.  Polling
        /// loops (fs::block_on, filesystem run_io) complete the task indirectly
        /// through the service pump they call between done() checks; without
        /// the barrier the compiler can hoist the frame's resume-slot load out
        /// of the loop and never observe the final suspend.
        inline bool coroutine_done(std::coroutine_handle<> handle) noexcept {
            __asm__ __volatile__("" ::: "memory");

            return handle.done();
        }

#if defined(ASTIA_TASK_POOL_TEST_HOOK)
        // Test-only observation point for the frame-pool ABA regression test:
        // called after allocate_frame loads the pool head and before it
        // compares and exchanges, so the test can recycle the loaded slot.
        void frame_pool_test_hook(u32 index, u32 next);
#endif
    }

    struct task_link {
        std::coroutine_handle<> continuation{};
        std::coroutine_handle<> waiting{};
        task_link*              parent          = nullptr;
        detail::resume_context* resume          = nullptr;
        task_link*              resume_previous = nullptr;
        task_link*              resume_next     = nullptr;
    };

    namespace detail {
#if defined(ASTIA_TASK_TRACKING_IMPL)
        /// Kernel implementation of explicit task-resume tracking.
        void       task_resume_begin(task_link* link);
        void       task_resume_end(task_link* link, bool done);
        task_link* task_submit_root();
        task_link* task_pump_root();
        task_link* task_begin_resume(task_link* root);
        void       task_end_resume(task_link* root, task_link* saved_pump);
#else
        /// Weak hooks let host unit tests and modules built before this hook
        /// link against an image that does not export the tracking helpers.
        void       task_resume_begin(task_link* link) __attribute__((weak));
        void       task_resume_end(task_link* link, bool done) __attribute__((weak));
        task_link* task_submit_root() __attribute__((weak));
        task_link* task_pump_root() __attribute__((weak));
        task_link* task_begin_resume(task_link* root) __attribute__((weak));
        void       task_end_resume(task_link* root, task_link* saved_pump)
            __attribute__((weak));
#endif

        inline bool task_resume_tracking_available() {
#if defined(ASTIA_TASK_TRACKING_IMPL)
            return true;
#else
            return &task_resume_begin != nullptr && &task_resume_end != nullptr;
#endif
        }

        /// Marks the exact task link resumed by an explicit task::resume()
        /// call, and records which paused link a synchronous I/O pump is
        /// currently driving.  A module rebuild picks this up automatically;
        /// weak references keep older images loadable.
        struct task_resume_scope {
            task_link*              link;
            std::coroutine_handle<> coroutine;
            bool                    tracked;

            task_resume_scope(task_link* value, std::coroutine_handle<> handle)
                : link(value), coroutine(handle),
                  tracked(value != nullptr && task_resume_tracking_available()) {
                if (tracked)
                    task_resume_begin(link); // NOLINT(clang-analyzer-core.CallAndMessage)
            }

            ~task_resume_scope() {
                if (tracked)
                    // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage)
                    task_resume_end(link, coroutine_done(coroutine));
            }
        };

        struct resume_context_guard {
#if defined(ASTIA_HOST_TEST) || defined(ASTIA_MODULE_HOST_TEST)
            resume_context_guard() = default;
            ~resume_context_guard() = default;
#else
            resume_context_guard() {
                ::astia_task_context_lock();
            }

            ~resume_context_guard() {
                ::astia_task_context_unlock();
            }
#endif

            resume_context_guard(const resume_context_guard&)            = delete;
            resume_context_guard& operator=(const resume_context_guard&) = delete;
        };

        inline void detach_resume_context_unlocked(task_link& link) noexcept {
            auto* context = link.resume;
            if (context == nullptr)
                return;

            if (link.resume_previous != nullptr)
                link.resume_previous->resume_next = link.resume_next;
            else
                context->links = link.resume_next;

            if (link.resume_next != nullptr)
                link.resume_next->resume_previous = link.resume_previous;

            link.resume          = nullptr;
            link.resume_previous = nullptr;
            link.resume_next     = nullptr;
        }

        inline void detach_resume_context(task_link& link) noexcept {
            resume_context_guard guard;

            detach_resume_context_unlocked(link);
        }

        inline void attach_resume_context_unlocked(task_link&      link,
                                                   resume_context& context) noexcept {
            if (link.resume == &context)
                return;

            detach_resume_context_unlocked(link);

            link.resume          = &context;
            link.resume_previous = nullptr;
            link.resume_next     = context.links;

            if (context.links != nullptr)
                context.links->resume_previous = &link;

            context.links = &link;
        }

        inline resume_context* inherited_resume_context_unlocked(task_link& link) noexcept {
            if (link.resume != nullptr)
                return link.resume;

            for (auto* parent = link.parent; parent != nullptr; parent = parent->parent) {
                if (parent->resume != nullptr)
                    return parent->resume;
            }

            return nullptr;
        }

        inline void clear_resume_context_unlocked(resume_context& context) noexcept {
            while (context.links != nullptr) {
                detach_resume_context_unlocked(*context.links);
            }
        }

        inline void resume_task(task_link&              link,
                                std::coroutine_handle<> continuation) noexcept {
            resume_context  local{};
            resume_context* context = nullptr;

            {
                resume_context_guard guard;

                context = inherited_resume_context_unlocked(link);

                if (context != nullptr && context->active) {
                    attach_resume_context_unlocked(link, *context);

                    if (link.parent != nullptr)
                        attach_resume_context_unlocked(*link.parent, *context);

                    context->pending = continuation;

                    return;
                }

                context          = &local;
                context->active  = true;
                context->pending = continuation;

                attach_resume_context_unlocked(link, *context);

                if (link.parent != nullptr)
                    attach_resume_context_unlocked(*link.parent, *context);
            }

            while (true) {
                std::coroutine_handle<> next{};

                {
                    resume_context_guard guard;

                    if (context->pending) {
                        next             = context->pending;
                        context->pending = {};
                    }
                    else {
                        context->active = false;

                        clear_resume_context_unlocked(*context);

                        break;
                    }
                }

                next.resume();
            }
        }
    } // namespace detail

    template <typename T = void>
    class task;

    template <typename T>
    class task {
        public:
        struct promise_type;
        using handle = std::coroutine_handle<promise_type>;

        struct promise_type {
            task_link link{};
            T         value{};
            error_t   result = error_t::enone;

            static void* operator new(usz size) noexcept {
#if defined(ASTIA_TASK_DEBUG)
                return detail::guard_allocate(size);
#else
                return ::operator new(size);
#endif
            }

            static void operator delete(void* value) noexcept {
#if defined(ASTIA_TASK_DEBUG)
                detail::guard_release(value);
#else
                ::operator delete(value);
#endif
            }

            static task get_return_object_on_allocation_failure() noexcept {
                return task(error_t::enomem);
            }

            task get_return_object() {
                return task(handle::from_promise(*this));
            }

            std::suspend_always initial_suspend() const noexcept {
                return {};
            }

            struct final_awaiter {
                bool await_ready() const noexcept {
                    return false;
                }

                void await_suspend(handle current) const noexcept {
                    auto continuation = current.promise().link.continuation;
                    if (continuation)
                        detail::resume_task(current.promise().link, continuation);
                }

                void await_resume() const noexcept {}
            };

            final_awaiter final_suspend() const noexcept {
                return {};
            }

            void return_value(T value_) noexcept {
                value = static_cast<T&&>(value_);
            }

            void return_value(error_t error) noexcept
                requires(!std::is_same_v<T, error_t>)
            {
                result = error;
            }

            void unhandled_exception() const noexcept {
                __builtin_trap();
            }

            template <typename U>
            auto await_transform(task<U>&& child) noexcept {
                auto result = static_cast<task<U>&&>(child).operator co_await();

                result.parent_link = &link;

                return result;
            }

            template <typename Awaitable>
            decltype(auto) await_transform(Awaitable&& awaitable) noexcept {
                return static_cast<Awaitable&&>(awaitable);
            }
        };

        task() = default;

        explicit task(handle value) : _coroutine(value) {}

        explicit task(error_t error) : _error(error) {}

        task(const task&)            = delete;
        task& operator=(const task&) = delete;

        task(task&& other) noexcept : _coroutine(other._coroutine), _error(other._error) {
            other._coroutine = {};
            other._error     = error_t::enone;
        }

        task& operator=(task&& other) noexcept {
            if (this != &other) {
                reset();

                _coroutine       = other._coroutine;
                _error           = other._error;
                other._coroutine = {};
                other._error     = error_t::enone;
            }

            return *this;
        }

        ~task() {
            reset();
        }

        bool done() const {
            return !_coroutine || detail::coroutine_done(_coroutine);
        }

        bool valid() const {
            return !done();
        }

        error_t error() const {
            if (_error != error_t::enone)
                return _error;

            return _coroutine ? _coroutine.promise().result : error_t::enone;
        }

        bool failed() const {
            return error() != error_t::enone;
        }

        T* value() {
            return _coroutine ? &_coroutine.promise().value : nullptr;
        }

        bool resume() {
            if (done())
                return false;

            detail::task_resume_scope resume_scope(&_coroutine.promise().link,
                                                   _coroutine);

            auto waiting = _coroutine.promise().link.waiting;

            if (waiting && !detail::coroutine_done(waiting))
                waiting.resume();
            else
                _coroutine.resume();

            return true;
        }

        struct awaiter {
            handle                  coroutine;
            std::coroutine_handle<> parent;
            task_link*              parent_link;

            awaiter(handle value, std::coroutine_handle<> caller,
                    task_link* link) noexcept
                : coroutine(value), parent(caller), parent_link(link) {}

            awaiter(awaiter&& other) noexcept
                : coroutine(other.coroutine), parent(other.parent),
                  parent_link(other.parent_link) {
                other.coroutine   = {};
                other.parent      = {};
                other.parent_link = nullptr;
            }

            awaiter(const awaiter&)            = delete;
            awaiter& operator=(const awaiter&) = delete;

            ~awaiter() {
                destroy_child();
            }

            bool await_ready() const noexcept {
                return !coroutine || detail::coroutine_done(coroutine);
            }

            void await_suspend(std::coroutine_handle<> caller) noexcept {
                parent = caller;

                if (parent_link)
                    parent_link->waiting = coroutine;

                coroutine.promise().link.parent       = parent_link;
                coroutine.promise().link.continuation = caller;

#if defined(ASTIA_TASK_DEBUG)
                detail::check_frame_guard(coroutine.address());
#endif

                detail::resume_task(coroutine.promise().link, coroutine);
            }

            optional<T> await_resume() noexcept {
                if (!coroutine)
                    return error_t::enomem;

#if defined(ASTIA_TASK_DEBUG)
                detail::check_frame_guard(coroutine.address());
#endif

                const error_t error  = coroutine.promise().result;
                optional<T>   result = error == error_t::enone
                                           ? optional<T>(coroutine.promise().value)
                                           : optional<T>(error);

                destroy_child();

                if (parent_link)
                    parent_link->waiting = {};

                return result;
            }

            void destroy_child() noexcept {
                if (!coroutine)
                    return;

                coroutine.promise().link.continuation = {};
                coroutine.promise().link.parent       = nullptr;

                detail::detach_resume_context(coroutine.promise().link);
                coroutine.destroy();

                coroutine = {};
            }
        };

        awaiter operator co_await() && noexcept {
            awaiter value{_coroutine, {}, nullptr};

            _coroutine = {};

            return value;
        }

        void reset() {
            if (_coroutine) {
                cancel_resume(_coroutine);
                detail::detach_resume_context(_coroutine.promise().link);
                _coroutine.destroy();
            }

            _coroutine = {};
        }

        private:
        handle  _coroutine{};
        error_t _error = error_t::enone;
    };

    /// Minimal owning coroutine task. It is deliberately a building block:
    /// scheduling, cancellation and I/O awaiters belong above this type.
    template <>
    class task<void> {
        public:
        static constexpr usz frame_slot_bytes =
            resource_limits::coroutine::frame_slot_bytes;
        static constexpr usz frame_slot_count = resource_limits::coroutine::frame_slots;
        struct promise_type;
        using handle = std::coroutine_handle<promise_type>;

        task() = default;

        explicit task(handle coroutine) : _coroutine(coroutine) {}

        explicit task(error_t error) : _error(error) {}

        task(const task&)            = delete;
        task& operator=(const task&) = delete;

        task(task&& other) noexcept : _coroutine(other._coroutine), _error(other._error) {
            other._coroutine = {};
            other._error     = error_t::enone;
        }

        task& operator=(task&& other) noexcept {
            if (this != &other) {
                reset();

                _coroutine       = other._coroutine;
                _error           = other._error;
                other._coroutine = {};
                other._error     = error_t::enone;
            }

            return *this;
        }

        ~task() {
            reset();
        }

        bool valid() const {
            return !done();
        }

        bool done() const {
            return !_coroutine || detail::coroutine_done(_coroutine);
        }

        bool failed() const {
            return error() != error_t::enone;
        }

        error_t error() const {
            if (_error != error_t::enone)
                return _error;

            return _coroutine ? _coroutine.promise().result : error_t::enone;
        }

        /// Resume one step. The caller owns scheduling and must not resume a
        /// task concurrently from multiple CPUs.
        bool resume() {
            if (done())
                return false;

            detail::task_resume_scope resume_scope(&_coroutine.promise().link,
                                                   _coroutine);

            auto waiting = _coroutine.promise().link.waiting;

            if (waiting && !detail::coroutine_done(waiting))
                waiting.resume();
            else
                _coroutine.resume();

            return true;
        }

        struct awaiter {
            handle                  coroutine;
            std::coroutine_handle<> parent;
            task_link*              parent_link;

            awaiter(handle value, std::coroutine_handle<> caller,
                    task_link* link) noexcept
                : coroutine(value), parent(caller), parent_link(link) {}

            awaiter(awaiter&& other) noexcept
                : coroutine(other.coroutine), parent(other.parent),
                  parent_link(other.parent_link) {
                other.coroutine   = {};
                other.parent      = {};
                other.parent_link = nullptr;
            }

            awaiter(const awaiter&)            = delete;
            awaiter& operator=(const awaiter&) = delete;

            ~awaiter() {
                destroy_child();
            }

            bool await_ready() const noexcept {
                return !coroutine || detail::coroutine_done(coroutine);
            }

            void await_suspend(std::coroutine_handle<> caller) noexcept {
                parent = caller;

                if (parent_link)
                    parent_link->waiting = coroutine;

                coroutine.promise().link.parent       = parent_link;
                coroutine.promise().link.continuation = caller;

                detail::resume_task(coroutine.promise().link, coroutine);
            }

            error_t await_resume() noexcept {
                if (!coroutine)
                    return error_t::enomem;

                const error_t result = coroutine.promise().result;

                destroy_child();

                if (parent_link)
                    parent_link->waiting = {};

                return result;
            }

            void destroy_child() noexcept {
                if (!coroutine)
                    return;

                coroutine.promise().link.continuation = {};
                coroutine.promise().link.parent       = nullptr;

                detail::detach_resume_context(coroutine.promise().link);
                coroutine.destroy();

                coroutine = {};
            }
        };

        awaiter operator co_await() && noexcept {
            awaiter result{_coroutine, {}, nullptr};

            _coroutine = {};

            return result;
        }

        void reset() {
            if (_coroutine) {
                cancel_resume(_coroutine);
                detail::detach_resume_context(_coroutine.promise().link);
                _coroutine.destroy();
            }

            _coroutine = {};
        }

        struct promise_type {
            task_link link{};

#if defined(ASTIA_MODULE_ET_REL)
            // A loadable module must not instantiate its own copy of the
            // kernel frame pool: the pool is per-image state and would add
            // frame_slot_bytes * frame_slot_count bytes of .bss to every
            // module. Module frames come from the kernel allocator instead.
            static void* operator new(usz size) noexcept {
                return ::operator new(size);
            }

            static void* operator new(usz size, const std::nothrow_t&) noexcept {
                return ::operator new(size, std::nothrow);
            }

            static void operator delete(void* value) noexcept {
                ::operator delete(value);
            }
#else
            static void* operator new(usz size) noexcept {
                return allocate_frame(size);
            }

            static void* operator new(usz size, const std::nothrow_t&) noexcept {
                return allocate_frame(size);
            }

            static void operator delete(void* value) noexcept {
                release_frame(value);
            }
#endif
            static task get_return_object_on_allocation_failure() noexcept {
                return task(error_t::enomem);
            }

            task get_return_object() {
                return task(handle::from_promise(*this));
            }

            std::suspend_always initial_suspend() const noexcept {
                return {};
            }

            struct final_awaiter {
                bool await_ready() const noexcept {
                    return false;
                }

                void await_suspend(handle current) const noexcept {
                    auto continuation = current.promise().link.continuation;
                    if (continuation)
                        detail::resume_task(current.promise().link, continuation);
                }

                void await_resume() const noexcept {}
            };

            final_awaiter final_suspend() const noexcept {
                return {};
            }

            void return_value(error_t error) noexcept {
                result = error;
            }

            void unhandled_exception() const noexcept {
                __builtin_trap();
            }

            error_t result = error_t::enone;

            template <typename U>
            auto await_transform(task<U>&& child) noexcept {
                auto result = static_cast<task<U>&&>(child).operator co_await();

                result.parent_link = &link;

                return result;
            }

            template <typename Awaitable>
            decltype(auto) await_transform(Awaitable&& awaitable) noexcept {
                return static_cast<Awaitable&&>(awaitable);
            }
        };

        private:
        struct alignas(16) frame_slot {
            u8  storage[frame_slot_bytes - sizeof(u32)];
            u32 next;
        };

        inline static frame_slot _frame_pool[frame_slot_count]{};
        // Tagged Treiber-stack head: low bits are the slot index, the rest a
        // generation bumped on every push so a pop that raced with a push
        // cannot succeed on a recycled index (ABA).
        //
        // On ILP32 the head is packed into 32 bits: 6 index bits cover the 32
        // slots and 26 tag bits still make ABA unreachable in practice, while a
        // 32-bit CAS stays lock-free on every target (RV32 has no 64-bit AMO,
        // so atomic<u64> would take a libatomic lock that an interrupt could
        // deadlock against).  On LP64 a 64-bit head is used.
        // Use the compiler's pointer-size builtin, not UINTPTR_MAX: the
        // latter is a <cstdint> macro that is not defined in every
        // translation unit, so different TUs could disagree on the head type
        // (an ODR violation that made 32- and 64-bit CASes share one head).
#if __SIZEOF_POINTER__ == 4
        using frame_head_type = u32;

        static constexpr u32 frame_head_index_bits = 6;
#else
        using frame_head_type = u64;

        static constexpr u32 frame_head_index_bits = 32;
#endif
        static_assert(sizeof(frame_head_type) == sizeof(void*),
                      "the frame-pool head must match the pointer width");
        static constexpr frame_head_type frame_head_index_mask =
            (frame_head_type{1} << frame_head_index_bits) - 1;

        static_assert(frame_slot_count <= frame_head_index_mask,
                      "the packed head must cover every frame slot");

        // Accessed through atomic_ref: 8-byte alignment is required for the
        // 64-bit CAS to be atomic where alignof(u64) is 4 (i686).
        alignas(8) inline static frame_head_type _frame_head = 0;
        inline static u32 _frame_initialized                 = 0;
        inline static u32 _pool_allocations                  = 0;

        static void initialize_pool() {
            u32 state = astia::atomic_ref<u32>(_frame_initialized)
                            .load(astia::memory_order::acquire);
            if (state == 2)
                return;

            u32 expected = 0;

            if (astia::atomic_ref<u32>(_frame_initialized)
                    .compare_exchange_strong(expected, 1, astia::memory_order::acq_rel,
                                             astia::memory_order::acquire)) {
                for (u32 i = 0; i + 1 < frame_slot_count; ++i) {
                    _frame_pool[i].next = i + 1;
                }

                _frame_pool[frame_slot_count - 1].next = frame_slot_count;

                astia::atomic_ref<frame_head_type>(_frame_head)
                    .store(0, astia::memory_order::release);
                astia::atomic_ref<u32>(_frame_initialized)
                    .store(2, astia::memory_order::release);
            }
            else {
                while (astia::atomic_ref<u32>(_frame_initialized)
                           .load(astia::memory_order::acquire) != 2) {
                }
            }
        }

        static void* allocate_frame(usz size) noexcept {
            if (size > frame_slot_bytes)
                return nullptr;

            initialize_pool();

            auto head = astia::atomic_ref<frame_head_type>(_frame_head)
                            .load(astia::memory_order::acquire);

            while ((head & frame_head_index_mask) != frame_slot_count) {
                const u32 index = static_cast<u32>(head & frame_head_index_mask);
                const u32 next  = _frame_pool[index].next;

#if defined(ASTIA_TASK_POOL_TEST_HOOK)
                detail::frame_pool_test_hook(index, next);
#endif

                const frame_head_type desired =
                    static_cast<frame_head_type>((head & ~frame_head_index_mask) | next);

                if (astia::atomic_ref<frame_head_type>(_frame_head)
                        .compare_exchange_weak(head, desired,
                                               astia::memory_order::acq_rel,
                                               astia::memory_order::acquire)) {
                    astia::atomic_ref<u32>(_pool_allocations)
                        .add_fetch(1, astia::memory_order::relaxed);

                    return _frame_pool[index].storage;
                }
            }

            return nullptr;
        }

        static bool owns_frame(void* value, u32& index) {
            const usz address = reinterpret_cast<usz>(value);
            const usz first   = reinterpret_cast<usz>(_frame_pool[0].storage);
            const usz last =
                reinterpret_cast<usz>(_frame_pool[frame_slot_count - 1].storage) +
                sizeof(_frame_pool[frame_slot_count - 1].storage);

            if (address < first || address >= last)
                return false;

            const usz stride = sizeof(frame_slot);
            const usz offset = address - first;

            if (offset % stride != 0)
                return false;

            index = static_cast<u32>(offset / stride);

            return index < frame_slot_count;
        }

        static void release_frame(void* value) noexcept {
            u32 index = 0;

            if (!owns_frame(value, index))
                return;

            auto head = astia::atomic_ref<frame_head_type>(_frame_head)
                            .load(astia::memory_order::relaxed);

            while (true) {
                _frame_pool[index].next = static_cast<u32>(head & frame_head_index_mask);

                const frame_head_type desired = static_cast<frame_head_type>(
                    (((head >> frame_head_index_bits) + 1) << frame_head_index_bits) |
                    index);

                if (astia::atomic_ref<frame_head_type>(_frame_head)
                        .compare_exchange_weak(head, desired,
                                               astia::memory_order::release,
                                               astia::memory_order::relaxed))
                    return;
            }
        }

        public:
        static u32 pooled_frame_allocations() {
            return astia::atomic_ref<u32>(_pool_allocations)
                .load(astia::memory_order::relaxed);
        }

#if defined(ASTIA_TASK_POOL_TEST_HOOK)
        // Test-only pool access for the ABA regression test: it holds a frame
        // across an interrupted pop and releases it afterwards.
        static void* test_allocate_frame() {
            return allocate_frame(frame_slot_bytes);
        }

        static void test_release_frame(void* frame) {
            release_frame(frame);
        }
#endif

        private:
        handle  _coroutine{};
        error_t _error = error_t::enone;
    };

    struct yield_awaitable {
        bool await_ready() const noexcept {
            return false;
        }

        void await_suspend(task<>::handle) const noexcept {}

        void await_resume() const noexcept {}
    };

    inline yield_awaitable yield() noexcept {
        return {};
    }

#if __SIZEOF_POINTER__ == 8
    // ODR/layout pins: every TU that includes this header must agree on these,
    // or a coroutine handle and a neighbouring field can overlap.
    static_assert(sizeof(task<void>::promise_type) == 56);
    static_assert(__builtin_offsetof(task<void>::promise_type, link) == 0);
    static_assert(__builtin_offsetof(task<void>::promise_type, result) == 48);
    static_assert(sizeof(task<void>::awaiter) == 24);
    static_assert(__builtin_offsetof(task<void>::awaiter, coroutine) == 0);
#endif
} // namespace astia::core
