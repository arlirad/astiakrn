#include <astia/api/errno.h>
#include <astia/dev/driver.hpp>
#include <astia/hw/device_event.hpp>

#include "support/task_host.hpp"
#include "support/test.hpp"

#include <atomic>
#include <barrier>
#include <coroutine>
#include <cstring>
#include <thread>

namespace {
    class test_info final : public astia::hw::device_info {
        public:
        test_info(astia::u32 value, int* destroyed = nullptr)
            : value_(value), destroyed_(destroyed) {}

        ~test_info() {
            if (destroyed_ != nullptr)
                ++*destroyed_;
        }

        astia::hw::bus_kind bus() const override {
            return astia::hw::bus_kind::unknown;
        }

        bool equals(const astia::hw::device_info& other) const override {
            const auto* value = static_cast<const test_info*>(&other);
            return value_ == value->value_;
        }

        astia::u32 value() const {
            return value_;
        }

        private:
        astia::u32 value_;
        int*       destroyed_;
    };

    astia::mm::shptr<astia::hw::device_info>
    device_candidate(astia::mm::shptr<test_info>&& value) {
        return astia::mm::shptr<astia::hw::device_info>(
            static_cast<astia::mm::shptr<test_info>&&>(value));
    }

    astia::mm::shptr<astia::hw::device_info> typed_device(astia::u32 value) {
        astia::mm::shptr<test_info> info(new test_info(value));

        return device_candidate(static_cast<astia::mm::shptr<test_info>&&>(info));
    }

    struct recording_sink final : astia::hw::device_attribute_sink {
        struct pair {
            char key[16]{};
            char value[32]{};
        };

        static constexpr astia::usz capacity = 8;

        pair       entries[capacity]{};
        astia::usz count = 0;

        bool attribute(const char* key, const char* value) override {
            if (count == capacity)
                return false;

            store(key, entries[count].key, sizeof entries[count].key);
            store(value, entries[count].value, sizeof entries[count].value);
            ++count;

            return true;
        }

        bool number(const char* key, astia::u64 value, astia::u8 digits) override {
            char       text[24]{};
            astia::usz at = 0;

            text[at++] = '0';
            text[at++] = 'x';

            for (astia::u8 i = digits; i != 0; --i) {
                const astia::u8 nibble =
                    static_cast<astia::u8>((value >> ((i - 1) * 4)) & 0xf);

                text[at++] = nibble < 10 ? static_cast<char>('0' + nibble)
                                         : static_cast<char>('a' + nibble - 10);
            }

            text[at] = '\0';

            return attribute(key, text);
        }

        const char* find(const char* key) const {
            for (astia::usz index = 0; index < count; ++index) {
                if (std::strcmp(entries[index].key, key) == 0)
                    return entries[index].value;
            }

            return nullptr;
        }

        private:
        static void store(const char* source, char* destination, astia::usz size) {
            astia::usz index = 0;

            while (index + 1 < size && source[index] != '\0') {
                destination[index] = source[index];

                ++index;
            }

            destination[index] = '\0';
        }
    };

    astia::u32                   recorded_event_value = 0;
    astia::hw::device_event_kind recorded_event_kind{};

    void record_device_event(const astia::hw::device_event& value) {
        recorded_event_value = static_cast<const test_info*>(value.target)->value();
        recorded_event_kind  = value.kind;
    }

    class test_product final : public astia::hw::product {
        public:
        explicit test_product(int* destroyed) : destroyed_(destroyed) {}

        ~test_product() {
            ++*destroyed_;
        }

        private:
        int* destroyed_;
    };

    struct suspend_gate {
        std::atomic<std::coroutine_handle<>> parked{};

        bool await_ready() const noexcept {
            return false;
        }

        void await_suspend(std::coroutine_handle<> handle) noexcept {
            parked.store(handle, std::memory_order_release);
        }

        void await_resume() const noexcept {}
    };

    struct typed_state;

    struct release_record {
        typed_state*               state = nullptr;
        astia::hw::driver_resource kind{};
        int                        index = 0;
    };

    struct released_resource {
        astia::hw::driver_resource kind{};
        int                        index        = 0;
        int                        remove_calls = 0;
    };

    struct typed_state {
        astia::u32     match_value        = 0;
        astia::i64     probe_result       = 0;
        astia::i64     start_result       = 0;
        bool           publish_product    = false;
        int            match_calls        = 0;
        int            probe_calls        = 0;
        int            start_calls        = 0;
        int            stop_calls         = 0;
        int            remove_calls       = 0;
        int            publish_calls      = 0;
        int            destroyed_products = 0;
        astia::error_t remove_error       = astia::error_t::enone;
        suspend_gate*  remove_gate        = nullptr;
        suspend_gate*  probe_gate         = nullptr;
        suspend_gate*  start_gate         = nullptr;

        astia::hw::driver_resource probe_kinds[20]{};
        int                        probe_kind_count = 0;
        astia::hw::driver_resource start_kinds[20]{};
        int                        start_kind_count   = 0;
        int                        release_in_remove  = 0;
        int                        release_refusals   = 0;
        int                        released_twice     = 0;
        bool                       acquire_in_stop    = false;
        astia::error_t             stop_acquire_error = astia::error_t::enone;
        astia::error_t             acquire_error      = astia::error_t::enone;

        release_record             records[20]{};
        astia::hw::resource_handle handles[20]{};
        int                        acquire_count = 0;
        released_resource          released[20]{};
        int                        release_count = 0;
    };

    void release_tracked(void* context) {
        auto* record = static_cast<release_record*>(context);

        typed_state& state = *record->state;

        state.released[state.release_count].kind         = record->kind;
        state.released[state.release_count].index        = record->index;
        state.released[state.release_count].remove_calls = state.remove_calls;

        ++state.release_count;
    }

    class test_driver final : public astia::hw::driver {
        public:
        test_driver(typed_state& state, const char* name = "typed-test")
            : state_(state), name_(name) {}

        const char* name() const override {
            return name_;
        }

        bool match(const astia::hw::device_info& info) const override {
            ++state_.match_calls;
            const auto& value = static_cast<const test_info&>(info);
            return state_.match_value == 0 || state_.match_value == value.value();
        }

        astia::core::task<astia::i64> probe(const astia::hw::device_info&,
                                            astia::hw::resource_scope& scope) override {
            ++state_.probe_calls;

            acquire(scope, state_.probe_kinds, state_.probe_kind_count);

            if (state_.probe_gate != nullptr)
                co_await *state_.probe_gate;

            co_return state_.probe_result;
        }

        astia::core::task<astia::i64> start(const astia::hw::device_info&,
                                            astia::hw::resource_scope& scope) override {
            ++state_.start_calls;

            acquire(scope, state_.start_kinds, state_.start_kind_count);

            if (state_.start_gate != nullptr)
                co_await *state_.start_gate;

            co_return state_.start_result;
        }

        astia::core::task<void> stop(const astia::hw::device_info&,
                                     astia::hw::resource_scope& scope) override {
            ++state_.stop_calls;

            if (state_.acquire_in_stop) {
                auto handle = scope.acquire(astia::hw::driver_resource_async,
                                            {&release_tracked, nullptr});

                state_.stop_acquire_error = handle ? astia::error_t::enone : handle.error;
            }

            co_return astia::error_t::enone;
        }

        astia::core::task<void> remove(const astia::hw::device_info&,
                                       astia::hw::resource_scope& scope) override {
            ++state_.remove_calls;

            for (int i = 0; i < state_.release_in_remove && i < state_.acquire_count;
                 ++i) {
                if (!scope.release(state_.handles[i])) {
                    ++state_.release_refusals;

                    continue;
                }

                if (scope.release(state_.handles[i]))
                    ++state_.released_twice;
                else
                    ++state_.release_refusals;
            }

            if (state_.remove_gate != nullptr)
                co_await *state_.remove_gate;

            co_return state_.remove_error;
        }

        astia::hw::product_handle publish(const astia::hw::device_info&) override {
            ++state_.publish_calls;
            if (!state_.publish_product)
                return {};
            return astia::hw::product_handle(
                new test_product(&state_.destroyed_products));
        }

        astia::core::task<bool> selftest() override {
            co_return true;
        }

        private:
        void acquire(astia::hw::resource_scope& scope,
                     const astia::hw::driver_resource (&kinds)[20], int count) {
            for (int i = 0; i < count; ++i) {
                release_record& record = state_.records[state_.acquire_count];

                record.state = &state_;
                record.kind  = kinds[i];
                record.index = state_.acquire_count;

                auto handle = scope.acquire(kinds[i], {&release_tracked, &record});

                if (!handle) {
                    state_.acquire_error = handle.error;

                    continue;
                }

                state_.handles[state_.acquire_count] = handle.value;

                ++state_.acquire_count;
            }
        }

        typed_state& state_;
        const char*  name_;
    };

    struct suspend_forever {
        bool await_ready() const noexcept {
            return false;
        }

        void await_suspend(std::coroutine_handle<>) const noexcept {}

        void await_resume() const noexcept {}
    };

    class suspended_driver final : public astia::hw::driver {
        public:
        const char* name() const override {
            return "suspended";
        }

        bool match(const astia::hw::device_info&) const override {
            return true;
        }

        astia::core::task<astia::i64> probe(const astia::hw::device_info&) override {
            co_await suspend_forever{};
            co_return 0;
        }

        astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
            co_return 0;
        }

        astia::core::task<void> stop(const astia::hw::device_info&) override {
            co_return astia::error_t::enone;
        }

        astia::core::task<void> remove(const astia::hw::device_info&) override {
            co_return astia::error_t::enone;
        }

        astia::core::task<bool> selftest() override {
            co_await suspend_forever{};
            co_return true;
        }
    };

    astia::i64 bind_sync(astia::hw::driver_registry&              manager,
                         astia::mm::shptr<astia::hw::device_info> device,
                         astia::hw::device_handle&                handle) {
        astia::i64 result = -1;

        ASTIA_CHECK(astia_test::run_task(
            manager.bind_device(
                static_cast<astia::mm::shptr<astia::hw::device_info>&&>(device), handle),
            result));

        return result;
    }

    astia::i64 unbind_sync(astia::hw::driver_registry& manager,
                           astia::hw::device_handle    handle) {
        astia::i64 result = -1;

        ASTIA_CHECK(astia_test::run_task(manager.unbind(handle), result));

        return result;
    }

    astia::i64 unbind_owner_sync(astia::hw::driver_registry& manager,
                                 astia::hw::owner_id         owner) {
        astia::i64 result = -1;

        ASTIA_CHECK(astia_test::run_task(manager.unbind_owner(owner), result));

        return result;
    }

    astia::i64 unbind_all_sync(astia::hw::driver_registry& manager) {
        astia::i64 result = -1;

        ASTIA_CHECK(astia_test::run_task(manager.unbind_all(), result));

        return result;
    }

    /// Unbind `handle` while its remove() is parked, then run `loser` on a
    /// second thread against the same binding.  The winner's teardown resumes
    /// only after the loser has completed, so the interleaving is fixed.
    template <typename Loser>
    astia::i64 race_unbind(astia::hw::driver_registry& manager,
                           astia::hw::device_handle handle, suspend_gate& gate,
                           astia::i64& loser_result, Loser loser) {
        std::barrier parked{2};
        std::barrier released{2};
        astia::i64   winner_result = -1;

        std::thread winner([&] {
            auto task = manager.unbind(handle);

            task.resume();
            parked.arrive_and_wait();
            released.arrive_and_wait();

            auto parked = gate.parked.load(std::memory_order_acquire);
            if (parked)
                parked.resume();

            winner_result = *task.value();
        });

        std::thread rival([&] {
            parked.arrive_and_wait();

            loser_result = loser();

            released.arrive_and_wait();
        });

        winner.join();
        rival.join();

        return winner_result;
    }

    astia::hw::owner_id resolved_owner() {
        return astia::hw::owner_id{9};
    }

    struct owner_resolver_scope {
        owner_resolver_scope() {
            astia::hw::set_owner_resolver(&resolved_owner);
        }

        ~owner_resolver_scope() {
            astia::hw::set_owner_resolver(nullptr);
        }
    };

    bool selftests_sync(astia::hw::driver_registry& manager) {
        bool result = false;

        ASTIA_CHECK(astia_test::run_task(manager.selftests(), result));

        return result;
    }

    std::atomic<bool> owner_pinnable{true};
    std::atomic<int>  owner_retained{0};
    std::atomic<int>  owner_released{0};
    int               owner_token = 1;

    bool retain_test_owner(astia::hw::owner_id, void** token) {
        if (!owner_pinnable.load(std::memory_order_acquire))
            return false;

        *token = &owner_token;

        owner_retained.fetch_add(1, std::memory_order_acq_rel);

        return true;
    }

    void release_test_owner(void*) {
        owner_released.fetch_add(1, std::memory_order_acq_rel);
    }

    struct owner_lifetime_installer {
        owner_lifetime_installer() {
            astia::hw::set_owner_lifetime_hooks(
                {&retain_test_owner, &release_test_owner});
        }
    };

    owner_lifetime_installer owner_lifetime_installer_instance;

    void reset_owner_lifetime() {
        owner_pinnable.store(true, std::memory_order_release);
        owner_retained.store(0, std::memory_order_release);
        owner_released.store(0, std::memory_order_release);
    }

    struct marker_state {
        std::atomic<bool> dead{false};
        std::atomic<int>  calls_after_death{0};
        std::atomic<int>  probe_calls{0};
    };

    class marker_driver final : public astia::hw::driver {
        public:
        explicit marker_driver(marker_state& state) : state_(state) {}

        const char* name() const override {
            return "marker";
        }

        bool match(const astia::hw::device_info&) const override {
            note();

            return true;
        }

        astia::core::task<astia::i64> probe(const astia::hw::device_info&) override {
            note();
            state_.probe_calls.fetch_add(1, std::memory_order_acq_rel);

            for (int i = 0; i < 64; ++i) {
                note();
                std::this_thread::yield();
            }

            co_return 0;
        }

        astia::core::task<astia::i64> start(const astia::hw::device_info&) override {
            note();

            co_return 0;
        }

        astia::core::task<void> stop(const astia::hw::device_info&) override {
            note();

            co_return astia::error_t::enone;
        }

        astia::core::task<void> remove(const astia::hw::device_info&) override {
            note();

            co_return astia::error_t::enone;
        }

        private:
        void note() const {
            if (state_.dead.load(std::memory_order_acquire))
                state_.calls_after_death.fetch_add(1, std::memory_order_acq_rel);
        }

        marker_state& state_;
    };
} // namespace

ASTIA_TEST(driver_manager_publishes_a_device_no_driver_took) {
    using namespace astia::hw;

    driver_registry manager;
    device_handle   bound{};

    recorded_event_value = 0;

    ASTIA_CHECK(register_device_event_listener(&record_device_event));
    ASTIA_CHECK(!register_device_event_listener(&record_device_event));

    ASTIA_CHECK(bind_sync(manager, typed_device(41), bound) == -ENODEV);
    ASTIA_CHECK(!bound.valid());
    ASTIA_CHECK(recorded_event_kind == device_event_kind::available);
    ASTIA_CHECK(recorded_event_value == 41);

    unregister_device_event_listener(&record_device_event);
    ASTIA_CHECK(!register_device_event_listener(nullptr));
}

ASTIA_TEST(driver_manager_rebinds_a_pending_device_when_a_driver_appears) {
    using namespace astia::hw;

    driver_registry manager;
    device_handle   bound{};
    typed_state     state{};
    test_driver     driver(state);

    state.match_value = 41;

    // The device tree owns a real device; keep this one alive for the
    // duration just like the registry does in the kernel.
    astia::mm::shptr<astia::hw::device_info> device = typed_device(41);

    ASTIA_CHECK(bind_sync(manager, device, bound) == -ENODEV);
    ASTIA_CHECK(manager.pending_count() == 1);

    astia::i64 rebound = -1;

    ASTIA_CHECK(astia_test::run_task(manager.rebind_pending(), rebound));
    ASTIA_CHECK(rebound == 0);
    ASTIA_CHECK(manager.pending_count() == 1);

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    ASTIA_CHECK(astia_test::run_task(manager.rebind_pending(), rebound));
    ASTIA_CHECK(rebound == 1);
    ASTIA_CHECK(manager.pending_count() == 0);
    ASTIA_CHECK(manager.device_count() == 1);

    ASTIA_CHECK(unbind_all_sync(manager) == 1);
}

ASTIA_TEST(device_identity_describes_bus_and_path) {
    test_info      info(7);
    recording_sink sink;

    info.describe(sink);

    ASTIA_CHECK(sink.find("bus") != nullptr);
    ASTIA_CHECK(std::strcmp(sink.find("bus"), "unknown") == 0);
    ASTIA_CHECK(sink.find("path") != nullptr);
    ASTIA_CHECK(std::strcmp(sink.find("path"), "device") == 0);
}

ASTIA_TEST(driver_manager_registers_driver_with_owner) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.match_value = 42;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered, owner_id{7},
                                        driver_resource_irq) == 0);
    ASTIA_CHECK(registered.valid());
    ASTIA_CHECK(manager.valid(registered));
    ASTIA_CHECK(manager.driver_count() == 1);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(42), bound) == 0);
    ASTIA_CHECK(bound.valid());
    ASTIA_CHECK(manager.valid(bound));
    ASTIA_CHECK(manager.device_count() == 1);
    ASTIA_CHECK(state.match_calls == 1);
    ASTIA_CHECK(state.probe_calls == 1);
    ASTIA_CHECK(state.start_calls == 1);
    ASTIA_CHECK(manager.owner_of(bound) == owner_id{7});
    ASTIA_CHECK(manager.devices_owned_by(owner_id{7}) == 1);
    ASTIA_CHECK(selftests_sync(manager));

    driver_handle from_binding{};

    ASTIA_CHECK(manager.driver_of(bound, from_binding));
    ASTIA_CHECK(from_binding == registered);

    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(state.stop_calls == 1);
    ASTIA_CHECK(state.remove_calls == 1);
    ASTIA_CHECK(!manager.valid(bound));
    ASTIA_CHECK(unbind_sync(manager, bound) == -ENOENT);

    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
    ASTIA_CHECK(!manager.valid(registered));
    ASTIA_CHECK(manager.unregister_driver(registered) == -ENOENT);
    ASTIA_CHECK(manager.driver_count() == 0);
}

ASTIA_TEST(driver_manager_rejects_invalid_or_duplicate_registration) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);
    driver_handle   handle{};

    ASTIA_CHECK(manager.register_driver(driver, handle, kernel_owner, 0) == -EINVAL);
    ASTIA_CHECK(!handle.valid());
    ASTIA_CHECK(manager.register_driver(driver, handle, kernel_owner, (1u << 31)) ==
                -EINVAL);
    ASTIA_CHECK(!handle.valid());
    ASTIA_CHECK(manager.register_driver(driver, handle) == 0);

    driver_handle duplicate{};

    ASTIA_CHECK(manager.register_driver(driver, duplicate) == -EEXIST);
    ASTIA_CHECK(manager.driver_count() == 1);
}

ASTIA_TEST(driver_manager_rolls_back_failed_start) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.start_result = -ENOMEM;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(3), bound) == -ENOMEM);
    ASTIA_CHECK(state.probe_calls == 1);
    ASTIA_CHECK(state.start_calls == 1);
    ASTIA_CHECK(state.stop_calls == 1);
    ASTIA_CHECK(state.remove_calls == 1);
    ASTIA_CHECK(!bound.valid());
    ASTIA_CHECK(manager.device_count() == 0);
}

ASTIA_TEST(driver_manager_probe_failure_leaves_rollback_to_driver) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.probe_result = -EIO;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(4), bound) == -EIO);
    ASTIA_CHECK(state.probe_calls == 1);
    ASTIA_CHECK(state.start_calls == 0);
    ASTIA_CHECK(state.remove_calls == 0);
    ASTIA_CHECK(manager.device_count() == 0);
}

ASTIA_TEST(driver_manager_rejects_duplicate_device) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle first{};

    ASTIA_CHECK(bind_sync(manager, typed_device(5), first) == 0);

    device_handle second{};

    ASTIA_CHECK(bind_sync(manager, typed_device(5), second) == -EEXIST);
    ASTIA_CHECK(manager.device_count() == 1);
    ASTIA_CHECK(unbind_sync(manager, first) == 0);
}

ASTIA_TEST(driver_manager_unbind_owner_releases_only_that_owner) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     first_state;
    typed_state     second_state;
    test_driver     first_driver(first_state, "first");
    test_driver     second_driver(second_state, "second");

    first_state.match_value  = 100;
    second_state.match_value = 200;

    driver_handle first_driver_handle{};
    driver_handle second_driver_handle{};

    ASTIA_CHECK(manager.register_driver(first_driver, first_driver_handle, owner_id{1}) ==
                0);
    ASTIA_CHECK(
        manager.register_driver(second_driver, second_driver_handle, owner_id{2}) == 0);

    device_handle first_device{};
    device_handle second_device{};

    ASTIA_CHECK(bind_sync(manager, typed_device(100), first_device) == 0);
    ASTIA_CHECK(bind_sync(manager, typed_device(200), second_device) == 0);
    ASTIA_CHECK(manager.devices_owned_by(owner_id{1}) == 1);
    ASTIA_CHECK(manager.devices_owned_by(owner_id{2}) == 1);

    ASTIA_CHECK(unbind_owner_sync(manager, owner_id{1}) == 1);
    ASTIA_CHECK(first_state.remove_calls == 1);
    ASTIA_CHECK(second_state.remove_calls == 0);
    ASTIA_CHECK(!manager.valid(first_device));
    ASTIA_CHECK(manager.valid(second_device));
    ASTIA_CHECK(manager.device_count() == 1);

    ASTIA_CHECK(unbind_all_sync(manager) == 1);
    ASTIA_CHECK(second_state.remove_calls == 1);
    ASTIA_CHECK(manager.device_count() == 0);
}

ASTIA_TEST(driver_manager_unregister_owner_releases_only_that_owner) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     first_state;
    typed_state     second_state;
    test_driver     first_driver(first_state, "first-owner");
    test_driver     second_driver(second_state, "second-owner");

    driver_handle first_handle{};
    driver_handle second_handle{};

    ASTIA_CHECK(manager.register_driver(first_driver, first_handle, owner_id{1}) == 0);
    ASTIA_CHECK(manager.register_driver(second_driver, second_handle, owner_id{2}) == 0);
    ASTIA_CHECK(manager.registrations_owned_by(owner_id{1}) == 1);
    ASTIA_CHECK(manager.registrations_owned_by(owner_id{2}) == 1);

    ASTIA_CHECK(manager.unregister_owner(owner_id{1}) == 1);
    ASTIA_CHECK(!manager.valid(first_handle));
    ASTIA_CHECK(manager.valid(second_handle));
    ASTIA_CHECK(manager.registrations_owned_by(owner_id{1}) == 0);
    ASTIA_CHECK(manager.registrations_owned_by(owner_id{2}) == 1);
    ASTIA_CHECK(manager.driver_count() == 1);

    ASTIA_CHECK(manager.unregister_driver(second_handle) == 0);
    ASTIA_CHECK(manager.driver_count() == 0);
}

ASTIA_TEST(driver_manager_unregister_owner_refuses_all_while_any_is_bound) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     bound_state;
    typed_state     free_state;
    test_driver     bound_driver(bound_state, "bound-owner");
    test_driver     free_driver(free_state, "free-owner");

    bound_state.match_value = 300;
    free_state.match_value  = 400;

    driver_handle bound_handle{};
    driver_handle free_handle{};

    ASTIA_CHECK(manager.register_driver(bound_driver, bound_handle, owner_id{3}) == 0);
    ASTIA_CHECK(manager.register_driver(free_driver, free_handle, owner_id{3}) == 0);
    ASTIA_CHECK(manager.registrations_owned_by(owner_id{3}) == 2);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(300), bound) == 0);

    ASTIA_CHECK(manager.unregister_owner(owner_id{3}) == -EBUSY);
    ASTIA_CHECK(manager.valid(bound_handle));
    ASTIA_CHECK(manager.valid(free_handle));
    ASTIA_CHECK(manager.registrations_owned_by(owner_id{3}) == 2);

    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(manager.unregister_owner(owner_id{3}) == 2);
    ASTIA_CHECK(!manager.valid(bound_handle));
    ASTIA_CHECK(!manager.valid(free_handle));
    ASTIA_CHECK(manager.registrations_owned_by(owner_id{3}) == 0);
    ASTIA_CHECK(manager.driver_count() == 0);
}

ASTIA_TEST(driver_manager_unregister_owner_rejects_kernel_owner) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    ASTIA_CHECK(manager.unregister_owner(kernel_owner) == -EINVAL);
    ASTIA_CHECK(manager.valid(registered));
    ASTIA_CHECK(manager.driver_count() == 1);

    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_keeps_binding_when_remove_is_refused) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(8), bound) == 0);

    state.remove_error = astia::error_t::ebusy;

    ASTIA_CHECK(unbind_sync(manager, bound) == -EBUSY);
    ASTIA_CHECK(state.remove_calls == 1);
    ASTIA_CHECK(manager.valid(bound));
    ASTIA_CHECK(manager.device_count() == 1);

    state.remove_error = astia::error_t::enone;

    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(state.remove_calls == 2);
    ASTIA_CHECK(!manager.valid(bound));
    ASTIA_CHECK(manager.device_count() == 0);
}

ASTIA_TEST(driver_manager_concurrent_unbind_runs_teardown_once) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    driver_handle registered{};
    device_handle bound{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);
    ASTIA_CHECK(bind_sync(manager, typed_device(12), bound) == 0);

    suspend_gate gate;

    state.remove_gate = &gate;

    astia::i64       loser  = -1;
    const astia::i64 winner = race_unbind(manager, bound, gate, loser,
                                          [&] { return unbind_sync(manager, bound); });

    ASTIA_CHECK(winner == 0);
    ASTIA_CHECK(loser == -EBUSY);
    ASTIA_CHECK(state.stop_calls == 1);
    ASTIA_CHECK(state.remove_calls == 1);
    ASTIA_CHECK(!manager.valid(bound));
    ASTIA_CHECK(manager.device_count() == 0);
}

ASTIA_TEST(driver_manager_concurrent_refused_unbind_keeps_binding_for_retry) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    driver_handle registered{};
    device_handle bound{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);
    ASTIA_CHECK(bind_sync(manager, typed_device(13), bound) == 0);

    suspend_gate gate;

    state.remove_error = astia::error_t::ebusy;
    state.remove_gate  = &gate;

    astia::i64       loser  = 0;
    const astia::i64 winner = race_unbind(manager, bound, gate, loser,
                                          [&] { return unbind_sync(manager, bound); });

    ASTIA_CHECK(winner == -EBUSY);
    ASTIA_CHECK(loser == -EBUSY);
    ASTIA_CHECK(state.stop_calls == 1);
    ASTIA_CHECK(state.remove_calls == 1);
    ASTIA_CHECK(manager.valid(bound));
    ASTIA_CHECK(manager.device_count() == 1);

    state.remove_error = astia::error_t::enone;
    state.remove_gate  = nullptr;

    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(state.remove_calls == 2);
    ASTIA_CHECK(!manager.valid(bound));
    ASTIA_CHECK(manager.device_count() == 0);
}

ASTIA_TEST(driver_manager_unbind_owner_skips_binding_being_detached) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    driver_handle registered{};
    device_handle bound{};

    ASTIA_CHECK(manager.register_driver(driver, registered, owner_id{4}) == 0);
    ASTIA_CHECK(bind_sync(manager, typed_device(14), bound) == 0);

    suspend_gate gate;

    state.remove_gate = &gate;

    astia::i64       loser  = -1;
    const astia::i64 winner = race_unbind(manager, bound, gate, loser, [&] {
        return unbind_owner_sync(manager, owner_id{4});
    });

    ASTIA_CHECK(winner == 0);
    ASTIA_CHECK(loser == 0);
    ASTIA_CHECK(state.stop_calls == 1);
    ASTIA_CHECK(state.remove_calls == 1);
    ASTIA_CHECK(manager.devices_owned_by(owner_id{4}) == 0);
    ASTIA_CHECK(manager.device_count() == 0);
}

ASTIA_TEST(driver_manager_refuses_unregister_while_bound) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(6), bound) == 0);
    ASTIA_CHECK(manager.unregister_driver(registered) == -EBUSY);
    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_owns_published_product_until_unbind) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.publish_product = true;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(7), bound) == 0);
    ASTIA_CHECK(state.destroyed_products == 0);
    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(state.destroyed_products == 1);
}

ASTIA_TEST(driver_manager_shared_device_lifetime) {
    using namespace astia::hw;

    int destroyed = 0;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    astia::mm::shptr<test_info> info(new test_info(9, &destroyed));

    ASTIA_CHECK(info);

    astia::mm::shptr<test_info> external = info;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(
        bind_sync(manager,
                  device_candidate(static_cast<astia::mm::shptr<test_info>&&>(info)),
                  bound) == 0);
    ASTIA_CHECK(!info);
    ASTIA_CHECK(external);
    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(destroyed == 0);

    external = {};

    ASTIA_CHECK(destroyed == 1);
}

ASTIA_TEST(driver_manager_sync_adapter_rejects_a_suspension) {
    using namespace astia::hw;

    driver_registry  manager;
    suspended_driver driver;
    driver_handle    registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};
    auto          task = manager.bind_device(typed_device(8), bound);

    ASTIA_CHECK(task.valid());
    task.resume();
    ASTIA_CHECK(!task.done());
    ASTIA_CHECK(!bound.valid());
    ASTIA_CHECK(manager.device_count() == 1);
}

ASTIA_TEST(driver_manager_selftest_is_task_shaped) {
    using namespace astia::hw;

    driver_registry  manager;
    suspended_driver driver;
    driver_handle    registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    auto task = manager.selftests();

    ASTIA_CHECK(task.valid());
    task.resume();
    ASTIA_CHECK(!task.done());
}

ASTIA_TEST(driver_manager_resolves_current_owner_for_kernel_requests) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    ASTIA_CHECK(current_owner() == kernel_owner);

    driver_handle registered{};

    {
        owner_resolver_scope resolver;

        ASTIA_CHECK(current_owner() == owner_id{9});
        ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

        device_handle bound{};

        ASTIA_CHECK(bind_sync(manager, typed_device(11), bound) == 0);
        ASTIA_CHECK(manager.owner_of(bound) == owner_id{9});
        ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    }

    ASTIA_CHECK(current_owner() == kernel_owner);
    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_probe_lease_blocks_unregistration) {
    using namespace astia::hw;

    reset_owner_lifetime();

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    suspend_gate gate;

    state.probe_gate = &gate;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered, owner_id{5}) == 0);

    device_handle bound{};
    auto          task = manager.bind_device(typed_device(20), bound);

    task.resume();
    ASTIA_CHECK(!task.done());
    ASTIA_CHECK(state.probe_calls == 1);
    ASTIA_CHECK(owner_retained.load(std::memory_order_acquire) == 1);
    ASTIA_CHECK(manager.unregister_driver(registered) == -EBUSY);
    ASTIA_CHECK(manager.unregister_owner(owner_id{5}) == -EBUSY);

    auto parked = gate.parked.load(std::memory_order_acquire);

    ASTIA_CHECK(static_cast<bool>(parked));

    if (parked)
        parked.resume();

    ASTIA_CHECK(task.done());
    ASTIA_CHECK(task.value() != nullptr && *task.value() == 0);
    ASTIA_CHECK(owner_released.load(std::memory_order_acquire) == 1);
    ASTIA_CHECK(bound.valid());

    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(manager.unregister_owner(owner_id{5}) == 1);
}

ASTIA_TEST(driver_manager_failed_probe_releases_lease) {
    using namespace astia::hw;

    reset_owner_lifetime();

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.probe_result = -EIO;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered, owner_id{6}) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(21), bound) == -EIO);
    ASTIA_CHECK(owner_released.load(std::memory_order_acquire) == 1);
    ASTIA_CHECK(!bound.valid());
    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_destroyed_probe_releases_lease) {
    using namespace astia::hw;

    reset_owner_lifetime();

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    suspend_gate gate;

    state.probe_gate = &gate;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered, owner_id{8}) == 0);

    device_handle bound{};

    {
        auto task = manager.bind_device(typed_device(22), bound);

        task.resume();
        ASTIA_CHECK(!task.done());
        ASTIA_CHECK(owner_retained.load(std::memory_order_acquire) == 1);
    }

    ASTIA_CHECK(owner_released.load(std::memory_order_acquire) == 1);
    ASTIA_CHECK(!bound.valid());
    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_unpinnable_owner_refuses_probe) {
    using namespace astia::hw;

    reset_owner_lifetime();

    owner_pinnable.store(false, std::memory_order_release);

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered, owner_id{9}) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(23), bound) == -EBUSY);
    ASTIA_CHECK(state.match_calls == 0);
    ASTIA_CHECK(state.probe_calls == 0);
    ASTIA_CHECK(owner_retained.load(std::memory_order_acquire) == 0);
    ASTIA_CHECK(!bound.valid());

    owner_pinnable.store(true, std::memory_order_release);

    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_concurrent_probe_unregister_never_calls_dead_image) {
    using namespace astia::hw;

    reset_owner_lifetime();

    driver_registry manager;

    for (int iteration = 0; iteration < 100; ++iteration) {
        marker_state  state;
        marker_driver driver(state);

        driver_handle registered{};

        ASTIA_CHECK(manager.register_driver(driver, registered, owner_id{7}) == 0);

        device_handle           bound{};
        std::atomic<astia::i64> bind_result{-1};
        std::atomic<astia::i64> unregister_result{-1};
        std::atomic<bool>       bind_finished{false};
        std::barrier            start{2};

        std::thread binder([&] {
            start.arrive_and_wait();

            const astia::i64 result = bind_sync(manager, typed_device(24), bound);

            bind_result.store(result, std::memory_order_release);
            bind_finished.store(true, std::memory_order_release);
        });

        std::thread remover([&] {
            start.arrive_and_wait();

            const astia::i64 first = manager.unregister_driver(registered);
            if (first == 0) {
                state.dead.store(true, std::memory_order_release);
                unregister_result.store(0, std::memory_order_release);

                return;
            }

            if (first != -EBUSY) {
                unregister_result.store(first, std::memory_order_release);

                return;
            }

            while (!bind_finished.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }

            if (bind_result.load(std::memory_order_acquire) == 0)
                (void) unbind_sync(manager, bound);

            const astia::i64 second = manager.unregister_driver(registered);

            state.dead.store(true, std::memory_order_release);
            unregister_result.store(second, std::memory_order_release);
        });

        binder.join();
        remover.join();

        ASTIA_CHECK(unregister_result.load(std::memory_order_acquire) == 0);
        ASTIA_CHECK(state.calls_after_death.load(std::memory_order_acquire) == 0);

        if (bind_result.load(std::memory_order_acquire) == 0)
            ASTIA_CHECK(!manager.valid(bound));

        ASTIA_CHECK(manager.registrations_owned_by(owner_id{7}) == 0);
    }
}

ASTIA_TEST(driver_manager_claim_rejects_concurrent_bind_across_probe) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    suspend_gate gate;

    state.probe_gate = &gate;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle first{};
    device_handle second{};

    astia::i64 first_result  = -1;
    astia::i64 second_result = -1;

    std::barrier parked{2};
    std::barrier finished{2};

    std::thread winner([&] {
        auto task = manager.bind_device(typed_device(30), first);

        task.resume();

        parked.arrive_and_wait();

        auto handle = gate.parked.load(std::memory_order_acquire);
        if (handle)
            handle.resume();

        finished.arrive_and_wait();

        first_result = task.done() && task.value() != nullptr ? *task.value() : -1;
    });

    std::thread rival([&] {
        parked.arrive_and_wait();

        second_result = bind_sync(manager, typed_device(30), second);

        finished.arrive_and_wait();
    });

    winner.join();
    rival.join();

    ASTIA_CHECK(first_result == 0);
    ASTIA_CHECK(second_result == -EEXIST);
    ASTIA_CHECK(first.valid());
    ASTIA_CHECK(!second.valid());
    ASTIA_CHECK(manager.device_count() == 1);
    ASTIA_CHECK(state.match_calls == 1);
    ASTIA_CHECK(state.probe_calls == 1);
    ASTIA_CHECK(state.start_calls == 1);
    ASTIA_CHECK(unbind_sync(manager, first) == 0);
}

ASTIA_TEST(driver_manager_claim_released_after_probe_failure) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.probe_result = -EIO;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle first{};

    ASTIA_CHECK(bind_sync(manager, typed_device(31), first) == -EIO);
    ASTIA_CHECK(!first.valid());
    ASTIA_CHECK(manager.device_count() == 0);

    state.probe_result = 0;

    device_handle second{};

    ASTIA_CHECK(bind_sync(manager, typed_device(31), second) == 0);
    ASTIA_CHECK(second.valid());
    ASTIA_CHECK(manager.device_count() == 1);
    ASTIA_CHECK(unbind_sync(manager, second) == 0);
    ASTIA_CHECK(manager.device_count() == 0);
}

ASTIA_TEST(driver_manager_claim_released_when_bind_task_destroyed) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    suspend_gate gate;

    state.probe_gate = &gate;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle first{};

    {
        auto task = manager.bind_device(typed_device(32), first);

        task.resume();

        ASTIA_CHECK(!task.done());
        ASTIA_CHECK(static_cast<bool>(gate.parked.load(std::memory_order_acquire)));
        ASTIA_CHECK(manager.device_count() == 1);
        ASTIA_CHECK(manager.unregister_driver(registered) == -EBUSY);
    }

    ASTIA_CHECK(!first.valid());
    ASTIA_CHECK(manager.device_count() == 0);

    state.probe_gate = nullptr;

    device_handle second{};

    ASTIA_CHECK(bind_sync(manager, typed_device(32), second) == 0);
    ASTIA_CHECK(second.valid());
    ASTIA_CHECK(unbind_sync(manager, second) == 0);
    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_claim_released_when_start_task_destroyed) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    suspend_gate gate;

    state.start_gate = &gate;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle first{};

    {
        auto task = manager.bind_device(typed_device(35), first);

        task.resume();

        ASTIA_CHECK(!task.done());
        ASTIA_CHECK(state.probe_calls == 1);
        ASTIA_CHECK(state.start_calls == 1);
        ASTIA_CHECK(static_cast<bool>(gate.parked.load(std::memory_order_acquire)));
        ASTIA_CHECK(manager.device_count() == 1);
    }

    ASTIA_CHECK(!first.valid());
    ASTIA_CHECK(manager.device_count() == 0);

    state.start_gate = nullptr;

    device_handle second{};

    ASTIA_CHECK(bind_sync(manager, typed_device(35), second) == 0);
    ASTIA_CHECK(second.valid());
    ASTIA_CHECK(unbind_sync(manager, second) == 0);
    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_claim_sequential_bind_unbind) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    for (astia::u32 iteration = 0; iteration < 4; ++iteration) {
        device_handle bound{};

        ASTIA_CHECK(bind_sync(manager, typed_device(33), bound) == 0);
        ASTIA_CHECK(bound.valid());
        ASTIA_CHECK(manager.device_count() == 1);

        ASTIA_CHECK(unbind_sync(manager, bound) == 0);
        ASTIA_CHECK(!manager.valid(bound));
        ASTIA_CHECK(manager.device_count() == 0);
    }
}

ASTIA_TEST(driver_manager_concurrent_bind_yields_one_winner) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    constexpr astia::u32 rivals = 4;

    for (astia::u32 iteration = 0; iteration < 100; ++iteration) {
        std::barrier  start{rivals};
        astia::i64    results[rivals];
        device_handle handles[rivals];
        std::thread   threads[rivals];

        for (astia::u32 i = 0; i < rivals; ++i) {
            results[i] = -1;

            threads[i] = std::thread([&, i] {
                start.arrive_and_wait();

                results[i] = bind_sync(manager, typed_device(34), handles[i]);
            });
        }

        for (std::thread& thread : threads) {
            thread.join();
        }

        astia::u32 winners = 0;

        for (astia::u32 i = 0; i < rivals; ++i) {
            if (results[i] != 0) {
                ASTIA_CHECK(results[i] == -EEXIST);
                ASTIA_CHECK(!handles[i].valid());

                continue;
            }

            ++winners;

            ASTIA_CHECK(unbind_sync(manager, handles[i]) == 0);
        }

        ASTIA_CHECK(winners == 1);
        ASTIA_CHECK(manager.device_count() == 0);
    }

    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_releases_tracked_resources_in_teardown_order) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.probe_kinds[0]   = driver_resource_mmio;
    state.probe_kinds[1]   = driver_resource_irq;
    state.probe_kinds[2]   = driver_resource_device_file;
    state.probe_kinds[3]   = driver_resource_async;
    state.probe_kinds[4]   = driver_resource_irq;
    state.probe_kind_count = 5;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(40), bound) == 0);
    ASTIA_CHECK(manager.resources_held(bound) == 5);
    ASTIA_CHECK(state.release_count == 0);

    ASTIA_CHECK(unbind_sync(manager, bound) == 0);

    ASTIA_CHECK(state.release_count == 5);
    ASTIA_CHECK(state.released[0].kind == driver_resource_device_file);
    ASTIA_CHECK(state.released[1].kind == driver_resource_async);
    ASTIA_CHECK(state.released[2].kind == driver_resource_irq);
    ASTIA_CHECK(state.released[2].index == 4);
    ASTIA_CHECK(state.released[3].kind == driver_resource_irq);
    ASTIA_CHECK(state.released[3].index == 1);
    ASTIA_CHECK(state.released[4].kind == driver_resource_mmio);

    for (int i = 0; i < state.release_count; ++i) {
        ASTIA_CHECK(state.released[i].remove_calls == 1);
    }

    ASTIA_CHECK(manager.resources_held(bound) == 0);
    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_rolls_back_tracked_resources_on_probe_failure) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.probe_result     = -EIO;
    state.probe_kinds[0]   = driver_resource_dma;
    state.probe_kinds[1]   = driver_resource_irq;
    state.probe_kind_count = 2;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(41), bound) == -EIO);
    ASTIA_CHECK(!bound.valid());
    ASTIA_CHECK(manager.device_count() == 0);
    ASTIA_CHECK(state.release_count == 2);
    ASTIA_CHECK(state.released[0].kind == driver_resource_irq);
    ASTIA_CHECK(state.released[1].kind == driver_resource_dma);

    // Probe failure runs no remove(), so the hooks ran against a live frame.
    ASTIA_CHECK(state.released[0].remove_calls == 0);

    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_rolls_back_tracked_resources_on_start_failure) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.probe_kinds[0]   = driver_resource_mmio;
    state.probe_kind_count = 1;
    state.start_kinds[0]   = driver_resource_dma;
    state.start_kind_count = 1;
    state.start_result     = -ENOMEM;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(42), bound) == -ENOMEM);
    ASTIA_CHECK(!bound.valid());
    ASTIA_CHECK(state.stop_calls == 1);
    ASTIA_CHECK(state.remove_calls == 1);
    ASTIA_CHECK(state.release_count == 2);
    ASTIA_CHECK(state.released[0].kind == driver_resource_dma);
    ASTIA_CHECK(state.released[1].kind == driver_resource_mmio);
    ASTIA_CHECK(manager.device_count() == 0);

    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_releases_tracked_resources_when_bind_task_destroyed) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    suspend_gate gate;

    state.probe_gate       = &gate;
    state.probe_kinds[0]   = driver_resource_mmio;
    state.probe_kinds[1]   = driver_resource_dma;
    state.probe_kind_count = 2;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    {
        auto task = manager.bind_device(typed_device(43), bound);

        task.resume();

        ASTIA_CHECK(!task.done());
        ASTIA_CHECK(manager.device_count() == 1);
        ASTIA_CHECK(manager.resources_held(device_handle{1}) == 2);
    }

    ASTIA_CHECK(!bound.valid());
    ASTIA_CHECK(manager.device_count() == 0);
    ASTIA_CHECK(state.release_count == 2);
    ASTIA_CHECK(state.released[0].kind == driver_resource_dma);
    ASTIA_CHECK(state.released[1].kind == driver_resource_mmio);

    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_refuses_undeclared_resource_class) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.probe_kinds[0]   = driver_resource_mmio;
    state.probe_kind_count = 1;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered, kernel_owner,
                                        driver_resource_irq) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(44), bound) == 0);
    ASTIA_CHECK(state.acquire_error == astia::error_t::eperm);
    ASTIA_CHECK(manager.resources_held(bound) == 0);
    ASTIA_CHECK(state.release_count == 0);

    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_bounds_tracked_resources_per_binding) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    constexpr int capacity = static_cast<int>(driver_registry::max_resources_per_binding);

    for (int i = 0; i < capacity + 1; ++i) {
        state.probe_kinds[i] = driver_resource_irq;
    }

    state.probe_kind_count = capacity + 1;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(45), bound) == 0);
    ASTIA_CHECK(state.acquire_count == capacity);
    ASTIA_CHECK(state.acquire_error == astia::error_t::enospc);
    ASTIA_CHECK(manager.resources_held(bound) == capacity);

    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(state.release_count == capacity);
    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_keeps_tracked_resources_when_remove_is_refused) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.probe_kinds[0]   = driver_resource_irq;
    state.probe_kinds[1]   = driver_resource_dma;
    state.probe_kind_count = 2;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(46), bound) == 0);

    state.remove_error = astia::error_t::ebusy;

    ASTIA_CHECK(unbind_sync(manager, bound) == -EBUSY);
    ASTIA_CHECK(state.release_count == 0);
    ASTIA_CHECK(manager.resources_held(bound) == 2);
    ASTIA_CHECK(manager.valid(bound));

    state.remove_error = astia::error_t::enone;

    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(state.release_count == 2);
    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_early_resource_release_is_exactly_once) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.probe_kinds[0]    = driver_resource_irq;
    state.probe_kinds[1]    = driver_resource_dma;
    state.probe_kind_count  = 2;
    state.release_in_remove = 1;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(47), bound) == 0);

    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(state.release_count == 2);
    ASTIA_CHECK(state.release_refusals == 1);
    ASTIA_CHECK(state.released_twice == 0);

    // The early release ran from remove(); the teardown release of the other
    // handle ran after it.
    ASTIA_CHECK(state.released[0].index == 0);
    ASTIA_CHECK(state.released[1].index == 1);

    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_rejects_resource_acquisition_during_teardown) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.acquire_in_stop = true;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(48), bound) == 0);
    ASTIA_CHECK(unbind_sync(manager, bound) == 0);
    ASTIA_CHECK(state.stop_acquire_error == astia::error_t::enoent);
    ASTIA_CHECK(state.release_count == 0);

    ASTIA_CHECK(manager.unregister_driver(registered) == 0);
}

ASTIA_TEST(driver_manager_owner_unbind_releases_resources_before_unregister) {
    using namespace astia::hw;

    driver_registry manager;
    typed_state     state;
    test_driver     driver(state);

    state.probe_kinds[0]   = driver_resource_msix;
    state.probe_kind_count = 1;

    driver_handle registered{};

    ASTIA_CHECK(manager.register_driver(driver, registered, owner_id{11}) == 0);

    device_handle bound{};

    ASTIA_CHECK(bind_sync(manager, typed_device(49), bound) == 0);
    ASTIA_CHECK(manager.resources_held(bound) == 1);

    ASTIA_CHECK(unbind_owner_sync(manager, owner_id{11}) == 1);
    ASTIA_CHECK(state.release_count == 1);
    ASTIA_CHECK(manager.unregister_owner(owner_id{11}) == 1);
    ASTIA_CHECK(manager.driver_count() == 0);
}
