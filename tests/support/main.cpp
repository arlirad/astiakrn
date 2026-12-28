#include <astia/core/resume_queue.hpp>

#include "di_context.hpp"
#include "test.hpp"

namespace astia::core {
    init_error initialize_resume_queues() __attribute__((weak));
}

int main() {
    astia_test::install_di_context();

    if (astia::core::initialize_resume_queues != nullptr)
        (void) astia::core::initialize_resume_queues();

    return astia_test::run_all();
}
