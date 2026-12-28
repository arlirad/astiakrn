#include <astia/core/resume_queue.hpp>
#include <astia/di/context.hpp>

#include "test.hpp"

namespace astia::core {
    init_error initialize_resume_queues() __attribute__((weak));
}

int main() {
    astia::di::context context{};

    astia::di::install(context);

    if (astia::core::initialize_resume_queues != nullptr)
        (void) astia::core::initialize_resume_queues();

    return astia_test::run_all();
}
