#include <astia/api/errno.h>
#include <astia/core/completion.hpp>

#include "support/test.hpp"

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif

#include "user_mem.hpp"

#include <syscall.hpp>

namespace {
    astia::core::completion<astia::i64>* pending_source = nullptr;

    struct probe_marker {};

    struct sync_probe
        : astia::sys::syscall_handler<sync_probe,
                                      static_cast<astia::sys::syscall_id>(126),
                                      astia::sys::syscall_mode::sync> {
        using syscall_descriptor_marker = probe_marker;

        static astia::i64 invoke(astia::i64 value) {
            return value + 1;
        }
    };

    struct zero_probe
        : astia::sys::syscall_handler<zero_probe,
                                      static_cast<astia::sys::syscall_id>(120),
                                      astia::sys::syscall_mode::sync> {
        using syscall_descriptor_marker = probe_marker;

        static astia::i64 invoke() {
            return 7;
        }
    };

    struct scalar_probe
        : astia::sys::syscall_handler<scalar_probe,
                                      static_cast<astia::sys::syscall_id>(121),
                                      astia::sys::syscall_mode::sync> {
        using syscall_descriptor_marker = probe_marker;

        static astia::i64 invoke(astia::i32 value, astia::u32 count) {
            return static_cast<astia::i64>(value) + static_cast<astia::i64>(count);
        }
    };

    struct pointer_probe
        : astia::sys::syscall_handler<pointer_probe,
                                      static_cast<astia::sys::syscall_id>(122),
                                      astia::sys::syscall_mode::sync> {
        using syscall_descriptor_marker = probe_marker;

        static astia::i64 invoke(astia::sys::user_ptr<astia::u8> address) {
            return address.null() ? -EFAULT : static_cast<astia::i64>(address.address());
        }
    };

    struct string_probe
        : astia::sys::syscall_handler<string_probe,
                                      static_cast<astia::sys::syscall_id>(117),
                                      astia::sys::syscall_mode::sync> {
        using syscall_descriptor_marker = probe_marker;

        static astia::i64 invoke(astia::sys::user_ptr<char> value) {
            return value.null() ? -EFAULT : static_cast<astia::i64>(value.address());
        }
    };

    struct array_probe
        : astia::sys::syscall_handler<array_probe,
                                      static_cast<astia::sys::syscall_id>(118),
                                      astia::sys::syscall_mode::sync> {
        using syscall_descriptor_marker = probe_marker;

        static astia::i64 invoke(astia::sys::user_ptr<const astia::u32> values) {
            return values.null() ? -EFAULT : static_cast<astia::i64>(values.address());
        }
    };

    struct wide_probe
        : astia::sys::syscall_handler<wide_probe,
                                      static_cast<astia::sys::syscall_id>(123),
                                      astia::sys::syscall_mode::sync> {
        using syscall_descriptor_marker = probe_marker;

        static astia::i64 invoke(astia::u64 value) {
            return static_cast<astia::i64>(value);
        }
    };

    struct trap_probe
        : astia::sys::syscall_handler<trap_probe,
                                      static_cast<astia::sys::syscall_id>(124),
                                      astia::sys::syscall_mode::sync> {
        using syscall_descriptor_marker = probe_marker;

        static astia::i64 invoke(astia::sys::syscall_trap trap) {
            trap.image.set_mode(astia::arch::return_mode::signal);

            return trap.arguments[1];
        }
    };

    struct async_probe
        : astia::sys::syscall_handler<async_probe,
                                      static_cast<astia::sys::syscall_id>(127),
                                      astia::sys::syscall_mode::async> {
        using syscall_descriptor_marker = probe_marker;

        static astia::core::task<astia::i64> invoke(astia::i64 value) {
            co_return value + 40;
        }
    };

    struct trap_async_probe
        : astia::sys::syscall_handler<trap_async_probe,
                                      static_cast<astia::sys::syscall_id>(116),
                                      astia::sys::syscall_mode::async> {
        using syscall_descriptor_marker = probe_marker;

        static astia::core::task<astia::i64> invoke(astia::sys::syscall_trap trap) {
            co_return trap.arguments[0];
        }
    };

    struct pending_async_probe
        : astia::sys::syscall_handler<pending_async_probe,
                                      static_cast<astia::sys::syscall_id>(125),
                                      astia::sys::syscall_mode::async> {
        using syscall_descriptor_marker = probe_marker;

        static astia::core::task<astia::i64> invoke(astia::i64 value) {
            const auto result = co_await *pending_source;
            if (result)
                co_return result.value + value;

            co_return -EINTR;
        }
    };

    struct owning_async_probe
        : astia::sys::syscall_handler<owning_async_probe,
                                      static_cast<astia::sys::syscall_id>(115),
                                      astia::sys::syscall_mode::async, true> {
        using syscall_descriptor_marker = probe_marker;

        static astia::core::task<astia::i64> invoke(astia::i64 value) {
            co_return value + 3;
        }
    };

    using trap_by_value_signature     = astia::i64 (*)(astia::sys::syscall_trap);
    using trap_by_reference_signature = astia::i64 (*)(astia::sys::syscall_trap&);
    using misplaced_trap_signature = astia::i64 (*)(astia::i32, astia::sys::syscall_trap);
    using over_arity_signature     = astia::i64 (*)(astia::i64, astia::i64, astia::i64,
                                                astia::i64, astia::i64, astia::i64,
                                                astia::i64);
    using task_signature           = astia::core::task<astia::i64> (*)(astia::i64);

    static_assert(
        astia::sys::detail::typed_sync_handler<decltype(&zero_probe::invoke)>::value);
    static_assert(
        astia::sys::detail::typed_sync_handler<decltype(&scalar_probe::invoke)>::value);
    static_assert(
        astia::sys::detail::typed_sync_handler<decltype(&wide_probe::invoke)>::value);
    static_assert(
        astia::sys::detail::typed_sync_handler<decltype(&pointer_probe::invoke)>::value);
    static_assert(
        astia::sys::detail::typed_sync_handler<decltype(&string_probe::invoke)>::value);
    static_assert(
        astia::sys::detail::typed_sync_handler<decltype(&array_probe::invoke)>::value);
    static_assert(
        astia::sys::detail::typed_sync_handler<decltype(&trap_probe::invoke)>::value);
    static_assert(astia::sys::detail::typed_task_handler<task_signature>::value);
    static_assert(
        astia::sys::detail::typed_task_handler<decltype(&async_probe::invoke)>::value);
    static_assert(astia::sys::detail::typed_task_handler<
                  decltype(&trap_async_probe::invoke)>::value);
    static_assert(
        !astia::sys::detail::typed_sync_handler<trap_by_reference_signature>::value);
    static_assert(
        !astia::sys::detail::typed_sync_handler<misplaced_trap_signature>::value);
    static_assert(!astia::sys::detail::typed_sync_handler<over_arity_signature>::value);
    static_assert(astia::sys::detail::abi_argument_count<astia::sys::syscall_trap,
                                                         astia::i64, astia::i64> == 2);
}

namespace {
    astia::i64 resume_task(astia::core::task<astia::i64> operation) {
        operation.resume();

        if (!operation.done())
            return -EAGAIN;

        return operation.failed() ? -1 : *operation.value();
    }

    astia::i64 complete_pending_task(astia::core::task<astia::i64> operation) {
        if (pending_source != nullptr)
            pending_source->complete(2);

        operation.resume();

        if (!operation.done())
            return -EAGAIN;

        return operation.failed() ? -1 : *operation.value();
    }

    bool observed_cancellation_ownership = false;
} // namespace

namespace astia::proc {
    i64 run_task(core::task<i64> operation, bool owns_cancellation) {
        observed_cancellation_ownership = owns_cancellation;

        operation.resume();

        if (!operation.done() || operation.failed())
            return -EAGAIN;

        return *operation.value();
    }
} // namespace astia::proc

ASTIA_TEST(syscall_mode_specializations_dispatch_sync_and_async_handlers) {
    astia::arch::syscall_return image{};
    astia::i64                  result = 0;

    ASTIA_CHECK(astia::sys::dispatch_async<sync_probe>(
        static_cast<astia::sys::syscall_id>(126), 6, 0, 0, 0, 0, 0, image, result,
        resume_task));
    ASTIA_CHECK(result == 7);

    ASTIA_CHECK(astia::sys::dispatch_async<async_probe>(
        static_cast<astia::sys::syscall_id>(127), 2, 0, 0, 0, 0, 0, image, result,
        resume_task));
    ASTIA_CHECK(result == 42);

    ASTIA_CHECK(astia::sys::dispatch_async<trap_async_probe>(
        static_cast<astia::sys::syscall_id>(116), 2, 0, 0, 0, 0, 0, image, result,
        resume_task));
    ASTIA_CHECK(result == 2);
    ASTIA_CHECK(image.mode() == astia::arch::return_mode::ordinary);
}

ASTIA_TEST(typed_sync_handlers_accept_direct_arguments_and_dispatch_decodes_abi) {
    ASTIA_CHECK(zero_probe::invoke() == 7);
    ASTIA_CHECK(scalar_probe::invoke(-7, 1) == -6);
    ASTIA_CHECK(pointer_probe::invoke(astia::sys::user_ptr<astia::u8>(
                    0x00007fff12345678ull)) == 0x00007fff12345678ll);
    ASTIA_CHECK(static_cast<astia::u64>(wide_probe::invoke(0x8000000000001234ull)) ==
                0x8000000000001234ull);

    astia::arch::syscall_return image{};
    astia::i64                  result = 0;

    ASTIA_CHECK(astia::sys::dispatch_async<zero_probe>(
        static_cast<astia::sys::syscall_id>(120), 1, 2, 3, 4, 5, 6, image, result,
        resume_task));
    ASTIA_CHECK(result == 7);

    ASTIA_CHECK(astia::sys::dispatch_async<scalar_probe>(
        static_cast<astia::sys::syscall_id>(121), -7, 0x1'0000'0001, 0, 0, 0, 0, image,
        result, resume_task));
    ASTIA_CHECK(result == -6);

    ASTIA_CHECK(astia::sys::dispatch_async<pointer_probe>(
        static_cast<astia::sys::syscall_id>(122), 0x00007fff12345678ull, 0, 0, 0, 0, 0,
        image, result, resume_task));
    ASTIA_CHECK(result == 0x00007fff12345678ll);

    ASTIA_CHECK(astia::sys::dispatch_async<pointer_probe>(
        static_cast<astia::sys::syscall_id>(122), 0, 0, 0, 0, 0, 0, image, result,
        resume_task));
    ASTIA_CHECK(result == -EFAULT);

    ASTIA_CHECK(astia::sys::dispatch_async<wide_probe>(
        static_cast<astia::sys::syscall_id>(123), 0x8000000000001234ull, 0, 0, 0, 0, 0,
        image, result, resume_task));
    ASTIA_CHECK(static_cast<astia::u64>(result) == 0x8000000000001234ull);

    astia::arch::syscall_return trait_image{};

    ASTIA_CHECK(astia::sys::dispatch_async<trap_probe>(
        static_cast<astia::sys::syscall_id>(124), 0, 99, 0, 0, 0, 0, trait_image, result,
        resume_task));
    ASTIA_CHECK(result == 99);
    ASTIA_CHECK(trait_image.mode() == astia::arch::return_mode::signal);
}

ASTIA_TEST(async_task_runner_receives_the_pending_handler) {
    astia::arch::syscall_return         image{};
    astia::core::completion<astia::i64> source;

    pending_source = &source;

    astia::i64 result = 0;

    ASTIA_CHECK(astia::sys::dispatch_async<pending_async_probe>(
        static_cast<astia::sys::syscall_id>(125), 0, 0, 0, 0, 0, 0, image, result,
        complete_pending_task));
    ASTIA_CHECK(result == 2);

    pending_source = nullptr;
}

ASTIA_TEST(syscall_descriptor_carries_cancellation_ownership) {
    ASTIA_CHECK(!async_probe::descriptor.entry.owns_cancellation);
    ASTIA_CHECK(owning_async_probe::descriptor.entry.owns_cancellation);
}

ASTIA_TEST(dispatch_forwards_cancellation_ownership_to_the_task_runner) {
    astia::arch::syscall_return image{};

    ASTIA_CHECK(astia::sys::register_descriptor(&async_probe::descriptor));
    ASTIA_CHECK(astia::sys::register_descriptor(&owning_async_probe::descriptor));

    ASTIA_CHECK(astia::sys::dispatch(static_cast<astia::sys::syscall_id>(127), 2, 0, 0, 0,
                                     0, 0, image) == 42);
    ASTIA_CHECK(!observed_cancellation_ownership);

    ASTIA_CHECK(astia::sys::dispatch(static_cast<astia::sys::syscall_id>(115), 2, 0, 0, 0,
                                     0, 0, image) == 5);
    ASTIA_CHECK(observed_cancellation_ownership);
}

ASTIA_TEST(generic_syscall_dispatch_returns_enosys_for_unhandled_id) {
    astia::arch::syscall_return image{};
    astia::i64                  result = 0;

    ASTIA_CHECK(!astia::sys::dispatch_async<sync_probe>(
        static_cast<astia::sys::syscall_id>(128), 0, 0, 0, 0, 0, 0, image, result,
        resume_task));
    ASTIA_CHECK(result == -ENOSYS);
}
