#include "context_registry.hpp"
#include "test.hpp"

namespace {
    using namespace astia;
    namespace sparc = astia::arch::sparc;

    struct fake_context {
        sparc::context_registry_link registry;
        u32                          payload;
    };

    /// An address inside a block is still just an address: only the exact
    /// base of a registered context is owned.
    fake_context* interior(void* block) {
        return reinterpret_cast<fake_context*>(static_cast<u8*>(block) + 1);
    }
} // namespace

ASTIA_TEST(sparc_heap_window_address_is_not_a_context) {
    alignas(fake_context) static u8 heap_window[sizeof(fake_context) * 2]{};

    auto* first  = reinterpret_cast<fake_context*>(heap_window);
    auto* second = first + 1;

    sparc::context_registry registry;

    // Both addresses lie in the (simulated) heap window, but neither has
    // been registered: the old range check would have accepted both.
    ASTIA_CHECK(!sparc::context_is_owned(first, static_cast<fake_context*>(nullptr),
                                         nullptr, 0, registry));
    ASTIA_CHECK(!sparc::context_is_owned(second, static_cast<fake_context*>(nullptr),
                                         nullptr, 0, registry));
    ASTIA_CHECK(!sparc::context_is_owned(interior(heap_window),
                                         static_cast<fake_context*>(nullptr), nullptr, 0,
                                         registry));

    registry.push(first, first->registry);

    ASTIA_CHECK(sparc::context_is_owned(first, static_cast<fake_context*>(nullptr),
                                        nullptr, 0, registry));
    // Registering one context does not bless the rest of the heap window,
    // including an interior address of the registered allocation.
    ASTIA_CHECK(!sparc::context_is_owned(second, static_cast<fake_context*>(nullptr),
                                         nullptr, 0, registry));
    ASTIA_CHECK(!sparc::context_is_owned(interior(heap_window),
                                         static_cast<fake_context*>(nullptr), nullptr, 0,
                                         registry));
    ASTIA_CHECK(!sparc::context_is_owned(reinterpret_cast<fake_context*>(&first->payload),
                                         static_cast<fake_context*>(nullptr), nullptr, 0,
                                         registry));

    registry.push(second, second->registry);

    ASTIA_CHECK(sparc::context_is_owned(second, static_cast<fake_context*>(nullptr),
                                        nullptr, 0, registry));
    ASTIA_CHECK(registry.count() == 2);

    registry.remove(first->registry);

    ASTIA_CHECK(!sparc::context_is_owned(first, static_cast<fake_context*>(nullptr),
                                         nullptr, 0, registry));
    ASTIA_CHECK(sparc::context_is_owned(second, static_cast<fake_context*>(nullptr),
                                        nullptr, 0, registry));

    registry.remove(second->registry);

    ASTIA_CHECK(registry.empty());
    ASTIA_CHECK(!sparc::context_is_owned(second, static_cast<fake_context*>(nullptr),
                                         nullptr, 0, registry));
}

ASTIA_TEST(sparc_context_pool_ownership_is_unchanged) {
    fake_context pool[2]{};

    bool used[2] = {true, false};

    sparc::context_registry registry;

    ASTIA_CHECK(sparc::context_is_owned(&pool[0], pool, used, 2, registry));
    ASTIA_CHECK(!sparc::context_is_owned(&pool[1], pool, used, 2, registry));

    // A heap-registered context is owned independently of the pool.
    sparc::context_registry_link link;

    registry.push(&pool[1], link);

    ASTIA_CHECK(sparc::context_is_owned(&pool[0], pool, used, 2, registry));
    // The pool answer wins for a pool address: slot 1 is unused even though
    // its address was registered by mistake in this test.
    ASTIA_CHECK(!sparc::context_is_owned(&pool[1], pool, used, 2, registry));
}
