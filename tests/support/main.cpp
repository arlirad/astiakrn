#include <astia/core/resume_queue.hpp>

#include "test.hpp"

namespace astia::core {
    init_error initialize_resume_queues() __attribute__((weak));
}

int main() {
    if (astia::core::initialize_resume_queues != nullptr)
        (void) astia::core::initialize_resume_queues();

    return astia_test::run_all();
}
