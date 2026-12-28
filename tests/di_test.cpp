#include <astia/di/context.hpp>
#include <astia/di/inject.hpp>
#include <astia/di/ref.hpp>

#include "support/test.hpp"

namespace {
    struct singleton_service {
        int value = 7;
    };

    struct transient_service {
        int value = 11;
    };

    struct external_service {
        int value = 13;
    };

    struct owned_service {
        int value = 17;
    };

    using test_context = astia::di::context_base<
        astia::di::singleton<singleton_service>, astia::di::transient<transient_service>,
        astia::di::deferred<astia::di::singleton<external_service>>,
        astia::di::owned<astia::di::singleton<owned_service>>>;

    void failure_callback(const char*) {}

    class injected_consumer : public astia::di::inject {
        public:
        injected_consumer() : inject(), mediator(*this) {}

        explicit injected_consumer(astia::di::context& context)
            : inject(context), mediator(*this) {}

        astia::evt::mediator& mediator_value() {
            return mediator.get();
        }

        private:
        astia::di::ref<astia::evt::mediator> mediator;
    };
} // namespace

ASTIA_TEST(di_singleton_and_transient_resolution) {
    test_context context{};

    auto*      first_singleton  = context.resolve<singleton_service>();
    auto*      second_singleton = context.resolve<singleton_service>();
    const auto first_transient  = context.resolve<transient_service>();
    const auto second_transient = context.resolve<transient_service>();

    ASTIA_CHECK(first_singleton == second_singleton);
    ASTIA_CHECK(first_singleton->value == 7);
    ASTIA_CHECK(first_transient.value == 11);
    ASTIA_CHECK(second_transient.value == 11);
}

ASTIA_TEST(di_deferred_provision_and_reference_access) {
    test_context     context{};
    external_service external{};

    ASTIA_CHECK(context.get<external_service>() == nullptr);
    context.provide(external);
    ASTIA_CHECK(context.get<external_service>() == &external);
    ASTIA_CHECK(context.resolve<external_service>() == &external);

    astia::di::context runtime{};

    astia::di::install(runtime);

    injected_consumer consumer{};

    ASTIA_CHECK(&consumer.mediator_value() == runtime.resolve<astia::evt::mediator>());

    astia::di::context scoped{};

    injected_consumer scoped_consumer{scoped};

    ASTIA_CHECK(&scoped_consumer.mediator_value() ==
                scoped.resolve<astia::evt::mediator>());
}

ASTIA_TEST(di_owned_service_adopts_shared_pointer) {
    test_context ctx{};

    ASTIA_CHECK(ctx.get<owned_service>() == nullptr);

    astia::mm::shptr<owned_service> service(new owned_service{});

    ASTIA_CHECK(static_cast<bool>(service));

    ctx.adopt(static_cast<astia::mm::shptr<owned_service>&&>(service));

    ASTIA_CHECK(!service);
    ASTIA_CHECK(ctx.resolve<owned_service>()->value == 17);
}

ASTIA_TEST(di_hardware_services_are_context_owned) {
    astia::di::context first{};
    astia::di::context second{};

    ASTIA_CHECK(first.resolve<astia::hw::bus_topology>() !=
                second.resolve<astia::hw::bus_topology>());
    ASTIA_CHECK(first.resolve<astia::hw::driver_registry>() !=
                second.resolve<astia::hw::driver_registry>());
    ASTIA_CHECK(first.resolve<astia::hw::pci_registry>() !=
                second.resolve<astia::hw::pci_registry>());
    ASTIA_CHECK(first.resolve<astia::hw::platform_registry>() !=
                second.resolve<astia::hw::platform_registry>());
    ASTIA_CHECK(first.resolve<astia::hw::mmio_window_allocator>() !=
                second.resolve<astia::hw::mmio_window_allocator>());
}

ASTIA_TEST(di_failure_handler_installation) {
    astia::di::install_failure_handler(failure_callback);
    ASTIA_CHECK(astia::di::on_failure == failure_callback);
    astia::di::install_failure_handler(nullptr);
}
