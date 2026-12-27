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

    using test_context = astia::di::context_base<
        astia::di::singleton<singleton_service>, astia::di::transient<transient_service>,
        astia::di::deferred<astia::di::singleton<external_service>>>;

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

    astia::di::context   runtime{};
    astia::evt::mediator mediator{};

    runtime.provide(mediator);
    astia::di::install(runtime);

    injected_consumer consumer{};

    ASTIA_CHECK(&consumer.mediator_value() == &mediator);

    astia::di::context   scoped{};
    astia::evt::mediator scoped_mediator{};

    scoped.provide(scoped_mediator);

    injected_consumer scoped_consumer{scoped};

    ASTIA_CHECK(&scoped_consumer.mediator_value() == &scoped_mediator);
}

ASTIA_TEST(di_failure_handler_installation) {
    astia::di::install_failure_handler(failure_callback);
    ASTIA_CHECK(astia::di::on_failure == failure_callback);
    astia::di::install_failure_handler(nullptr);
}
