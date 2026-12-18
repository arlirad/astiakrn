#pragma once

// Minimal in-repo test framework. Host-side only: these tests build with the
// system toolchain and run as ordinary processes, so there is no dependency
// on QEMU or on the freestanding kernel environment.

#include <astia/atomic.hpp>

#include <cstdio>
#include <vector>

namespace astia_test {
    void fail_next_allocation();

    struct test_case {
        const char* name;
        void (*body)();
    };

    inline std::vector<test_case>& cases() {
        static std::vector<test_case> list;

        return list;
    }

    /// Incremented atomically: worker threads in the tests run checks too, and
    /// a lost increment could print FAIL yet exit 0.  The kernel's atomic
    /// wrapper is used instead of <atomic> because on some host standard
    /// libraries the latter transitively includes the system <errno.h>,
    /// whose EPERM macros collide with <astia/api/errno.h>.
    inline astia::atomic<int>& failure_count() {
        static astia::atomic<int> count{0};

        return count;
    }

    struct registrar {
        registrar(const char* name, void (*body)()) {
            cases().push_back({name, body});
        }
    };

    inline int read_failure_count() {
        return failure_count().load(astia::memory_order::relaxed);
    }

    inline void check(bool ok, const char* expr, const char* file, int line) {
        if (!ok) {
            (void) failure_count().fetch_add(1, astia::memory_order::relaxed);
            std::printf("    FAIL %s:%d: %s\n", file, line, expr);
        }
    }

    inline int run_all() {
        for (const auto& test : cases()) {
            const int before = read_failure_count();

            std::printf("[ RUN  ] %s\n", test.name);
            test.body();
            std::printf("[ %s ] %s\n", read_failure_count() == before ? " OK " : "FAIL",
                        test.name);
        }

        if (read_failure_count() == 0) {
            std::printf("all %zu test(s) passed\n", cases().size());

            return 0;
        }

        std::printf("%d check(s) failed\n", read_failure_count());

        return 1;
    }
} // namespace astia_test

#define ASTIA_TEST(name)                                           \
    static void                    name();                         \
    static ::astia_test::registrar name##_registrar{#name, &name}; \
    static void                    name()

#ifdef __clang_analyzer__
#define ASTIA_TEST_ANALYZER_ASSUME(condition) \
    do {                                      \
        if (!(condition))                     \
            __builtin_abort();                \
    } while (false)
#else
#define ASTIA_TEST_ANALYZER_ASSUME(condition) ((void) 0)
#endif

#define ASTIA_CHECK(expr)                                                      \
    do {                                                                       \
        const bool astia_check_condition = static_cast<bool>(expr);            \
        ::astia_test::check(astia_check_condition, #expr, __FILE__, __LINE__); \
        ASTIA_TEST_ANALYZER_ASSUME(astia_check_condition);                     \
    } while (false)
