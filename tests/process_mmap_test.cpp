#include <astia/api/aio.h>
#include <astia/arch/page_map.hpp>
#include <astia/fs.hpp>
#include <astia/mm/address_space.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/memory_map.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/share.hpp>
#include <astia/proc/user_layout.hpp>
#include <astia/resource_limits.hpp>

#include "../src/proc/process.hpp"
#include "arena.hpp"
#include "support/task_host.hpp"
#include "support/test.hpp"

#include <atomic>
#include <thread>
using astia::operator""_mib;

namespace astia::arch {
    struct context {};

    context* context_create() {
        return nullptr;
    }

    void context_destroy(context*) {}
} // namespace astia::arch

namespace astia::fs {
    open_file::~open_file() {
        if (_parent)
            _parent->close(_flags);
    }
} // namespace astia::fs

namespace {
    using astia::proc::map_flags;
    using astia::proc::map_protection;

    constexpr map_protection read_write = map_protection::read | map_protection::write;

    astia::mm::shptr<astia::fs::open_file> make_description(astia::u32 flags) {
        return astia::mm::share<astia::fs::open_file>(astia::mm::shptr<astia::fs::file>{},
                                                      flags);
    }

    void attach_shared_file(astia::proc::process* p, astia::u64 base,
                            astia::mm::shptr<astia::fs::open_file> file) {
        auto* vma = p->find_region(base);

        ASTIA_CHECK(vma != nullptr);

        vma->shared    = true;
        vma->may_write = astia::proc::mapping_may_write(true, file.get());
        vma->file      = static_cast<astia::mm::shptr<astia::fs::open_file>&&>(file);
    }

    bool fake_map(astia::u64, astia::u64) {
        return true;
    }

    void init_world() {
        astia_test::map_arena();

        static bool ready = false;
        if (ready)
            return;

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);

        static astia::u8 region[1_mib];

        astia::mm::heap::configure(region, sizeof(region), fake_map);
        astia::mm::heap::init();

        ready = true;
    }

    /// An unsized character file whose fake mmap offsets select distinct
    /// backing regions, the shape a DRM GEM object mapping needs.
    class offset_mapping_file final : public astia::fs::file, public astia::fs::mappable {
        public:
        offset_mapping_file(astia::mm::phys_region* first, astia::mm::phys_region* second)
            : _first(first), _second(second) {}

        ~offset_mapping_file() override {
            if (_first != nullptr)
                _first->release();

            if (_second != nullptr)
                _second->release();
        }

        astia::optional<astia::fs::mappable&> as_mappable() override {
            return *this;
        }

        long size() const override {
            return -1;
        }

        astia::fs::file_mode mode() const override {
            return astia::fs::file_mode(astia::fs::file_type::character,
                                        astia::fs::file_permissions{0600});
        }

        astia::mm::phys_region* memory_region() override {
            return retain(_first);
        }

        astia::mm::phys_region* mapping_at(astia::u64  offset,
                                           astia::u64& region_offset) override {
            if (offset == 0x10000) {
                region_offset = 0;

                return retain(_first);
            }

            if (offset == 0x20000) {
                region_offset = 0;

                return retain(_second);
            }

            if (offset == 0x11000) {
                region_offset = 0x100;

                return retain(_first);
            }

            return nullptr;
        }

        astia::core::task<astia::i64> sync_mapping(astia::mm::phys_region*, astia::u64,
                                                   astia::u64, astia::u32,
                                                   astia::core::cltoken) override {
            co_return 0;
        }

        private:
        static astia::mm::phys_region* retain(astia::mm::phys_region* region) {
            if (region == nullptr || !region->retain_ref())
                return nullptr;

            return region;
        }

        astia::mm::phys_region* _first;
        astia::mm::phys_region* _second;
    };

    template <typename Storage, typename MapStorage>
    astia::proc::process* make_process(Storage& storage, MapStorage& map_storage) {
        auto* native = ::new (static_cast<void*>(&map_storage))
            astia::arch::page_map(astia::arch::page_map::create());
        auto space = astia::mm::address_space::view(native);

        auto* p = ::new (static_cast<void*>(&storage)) astia::proc::process(
            astia::pid_from_raw(1), astia::pid_from_raw(0), "mmap-test");

        p->memory_space() = static_cast<astia::mm::address_space&&>(space);

        return p;
    }
} // namespace

namespace astia::proc {
    bool astia_test_internal_tls_clone_installs_reserved_slot() {
        init_world();

        alignas(process) static unsigned char        storage[sizeof(process)];
        alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
        auto* p = make_process(storage, map_storage);

        auto* source = mm::phys_region::create_lazy(1);
        if (source == nullptr)
            return false;

        p->_tls_tcb = user_tls_initial_base;

        if (!p->register_mapping(user_tls_initial_base, 1,
                                 map_protection::read | map_protection::write, source)) {
            source->release();

            return false;
        }

        u64 fs_base       = 0;
        u64 mapping_base  = 0;
        usz mapping_pages = 0;

        const bool cloned =
            p->clone_tls_for_thread(0, fs_base, mapping_base, mapping_pages);
        const bool installed = cloned && mapping_base == process_tls_first &&
                               mapping_pages == 1 &&
                               p->find_region(mapping_base) != nullptr;

        if (mapping_base != 0 && mapping_pages != 0)
            (void) p->unmap(mapping_base, mapping_pages * mm::phys_region::frame_size);

        (void) p->unmap(user_tls_initial_base, mm::phys_region::frame_size);

        return installed;
    }
} // namespace astia::proc

ASTIA_TEST(process_internal_tls_clone_installs_reserved_slot) {
    ASTIA_CHECK(astia::proc::astia_test_internal_tls_clone_installs_reserved_slot());
}

ASTIA_TEST(process_mmap_protect_write_fault) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 base = p->map_anonymous(0, mm::phys_region::frame_size, read_write,
                                      map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);

    ASTIA_CHECK(p->protect(base, mm::phys_region::frame_size, map_protection::read) == 0);
    ASTIA_CHECK(!p->memory_space().writable(base));

    ASTIA_CHECK(!p->cow_fault(base, true));
    ASTIA_CHECK(!p->memory_space().writable(base));
}

ASTIA_TEST(process_mmap_fault_retry_terminates) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 page = mm::phys_region::frame_size;

    // A fault the kernel reports as handled must leave the access satisfied:
    // the iret retry then cannot fault again.  The mips64 loader hang has
    // exactly that signature - a fault "handled" without changing the mapping.
    auto handled_or_clean = [&](u64 address, bool write) {
        const bool handled = p->cow_fault(address, write);
        if (handled) {
            ASTIA_CHECK(p->memory_space().translate(address) !=
                        mm::address_space::invalid);

            if (write) {
                ASTIA_CHECK(p->memory_space().writable(address));
            }
        }
        else {
            // A refusal must not have half-repaired anything: the access
            // still faults - no user mapping at all, or not writable for a
            // write.
            ASTIA_CHECK(p->memory_space().translate(address) ==
                            mm::address_space::invalid ||
                        (write && !p->memory_space().writable(address)));
        }

        return handled;
    };

    // CoW split after a fork-like extra reference: resolved and writable.
    const u64 cow =
        p->map_anonymous(0, 2 * page, read_write, map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(cow != 0);

    auto* vma = p->find_region(cow);

    ASTIA_CHECK(vma != nullptr);
    ASTIA_CHECK(vma->backing->share_range(vma->region_page, vma->pages));

    ASTIA_CHECK(handled_or_clean(cow, true));
    ASTIA_CHECK(p->memory_space().writable(cow));

    // Read-only VMA: a clean refusal, never a handled retry.
    ASTIA_CHECK(p->protect(cow, page, map_protection::read) == 0);
    ASTIA_CHECK(!handled_or_clean(cow, true));

    // No VMA at all: clean refusal.
    ASTIA_CHECK(!handled_or_clean(0xdead0000u, true));

    // Demand-zero stack page: fault a page the initial mapping does not
    // materialise, so grow_stack actually runs.
    const u64 stack =
        p->map_anonymous(0, 4 * page, read_write,
                         map_flags::priv | map_flags::anonymous | map_flags::stack);

    ASTIA_CHECK(stack != 0);
    ASTIA_CHECK(handled_or_clean(stack + page, true));
}

ASTIA_TEST(process_mmap_noreserve_defers_anonymous_frames) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 base =
        p->map_anonymous(0, mm::phys_region::frame_size, read_write,
                         map_flags::priv | map_flags::anonymous | map_flags::noreserve);

    ASTIA_CHECK(base != 0);

    auto* region = p->find_region(base);

    ASTIA_CHECK(region != nullptr);
    ASTIA_CHECK(region->backing != nullptr);
    ASTIA_CHECK(region->backing->lazy());
    ASTIA_CHECK(p->memory_space().translate(base) == mm::address_space::invalid);
    ASTIA_CHECK(p->cow_fault(base, true));
    ASTIA_CHECK(p->memory_space().translate(base) != mm::address_space::invalid);
}

ASTIA_TEST(process_mmap_protect_write_fault_interleaved) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    constexpr usz pages = 512;
    const u64     bytes = pages * mm::phys_region::frame_size;
    const u64     base =
        p->map_anonymous(0, bytes, read_write, map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0 && base <= proc::user_address_limit - bytes);

    if (base == 0 || base > proc::user_address_limit - bytes)
        return;

    std::atomic<bool> stop{false};
    std::atomic<u64>  faults{0};

    std::thread worker([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            if (p->cow_fault(base, true))
                faults.fetch_add(1, std::memory_order_relaxed);
        }
    });

    while (faults.load(std::memory_order_relaxed) == 0) {
        std::this_thread::yield();
    }

    for (usz round = 0; round < 8; ++round) {
        ASTIA_CHECK(p->protect(base, bytes, map_protection::read) == 0);
        ASTIA_CHECK(!p->memory_space().writable(base));
        ASTIA_CHECK(p->protect(base, bytes, read_write) == 0);
    }

    ASTIA_CHECK(p->protect(base, bytes, map_protection::read) == 0);

    stop.store(true, std::memory_order_relaxed);
    worker.join();

    ASTIA_CHECK(!p->memory_space().writable(base));
    ASTIA_CHECK(!p->cow_fault(base, true));
}

ASTIA_TEST(process_thread_stack_subrange_preserves_surrounding_mapping) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64     page            = mm::phys_region::frame_size;
    constexpr usz total_pages     = 16;
    constexpr usz owned_first     = 4;
    constexpr usz owned_pages     = 4;
    const u64     base            = p->map_anonymous(0, total_pages * page, read_write,
                                                     map_flags::priv | map_flags::anonymous);
    const u64     owned_base      = base + owned_first * page;
    const u64     owned_end       = owned_base + owned_pages * page;
    const u64     surrounding_end = base + total_pages * page;

    ASTIA_CHECK(base != 0);

    proc::thread value(p, 1);

    value.user_stack_top(owned_end);
    value.user_stack_metadata(owned_base, owned_pages * page);
    value.owns_user_stack(true);

    p->release_thread_stack(&value);

    ASTIA_CHECK(p->find_region(base) != nullptr);
    ASTIA_CHECK(p->find_region(owned_base - 1) != nullptr);
    ASTIA_CHECK(p->find_region(owned_base) == nullptr);
    ASTIA_CHECK(p->find_region(owned_end - 1) == nullptr);
    ASTIA_CHECK(p->find_region(owned_end) != nullptr);
    ASTIA_CHECK(p->find_region(surrounding_end - 1) != nullptr);

    ASTIA_CHECK(p->memory_space().translate(base) != mm::address_space::invalid);
    ASTIA_CHECK(p->memory_space().translate(owned_end) != mm::address_space::invalid);
    ASTIA_CHECK(p->memory_space().translate(owned_base) == mm::address_space::invalid);
}

ASTIA_TEST(process_thread_stack_release_is_idempotent) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64     page        = mm::phys_region::frame_size;
    constexpr usz total_pages = 8;
    constexpr usz owned_first = 2;
    constexpr usz owned_pages = 2;
    const u64     base        = p->map_anonymous(0, total_pages * page, read_write,
                                                 map_flags::priv | map_flags::anonymous);
    const u64     owned_base  = base + owned_first * page;
    const u64     owned_end   = owned_base + owned_pages * page;

    ASTIA_CHECK(base != 0);

    proc::thread value(p, 2);

    value.user_stack_top(owned_end);
    value.user_stack_metadata(owned_base, owned_pages * page);
    value.owns_user_stack(true);

    p->release_thread_stack(&value);
    p->release_thread_stack(&value);

    ASTIA_CHECK(p->find_region(owned_base) == nullptr);
    ASTIA_CHECK(p->find_region(owned_base - 1) != nullptr);
    ASTIA_CHECK(p->find_region(owned_end) != nullptr);
    ASTIA_CHECK(!value.owns_user_stack());
}

ASTIA_TEST(process_thread_stack_kernel_allocated_is_fully_released) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64     page     = mm::phys_region::frame_size;
    constexpr usz pages    = 4;
    const u64     bytes    = pages * page;
    const usz     baseline = mm::kernel_frames().available_frames();
    const u64     base     = p->map_anonymous(
        0, bytes, read_write, map_flags::priv | map_flags::anonymous | map_flags::stack);

    ASTIA_CHECK(base != 0);

    mm::iovec pinned;

    ASTIA_CHECK(p->pin_user(base, bytes, true, pinned) == 0);
    pinned.release();

    ASTIA_CHECK(mm::kernel_frames().available_frames() < baseline);

    proc::thread value(p, 3);

    ASTIA_CHECK(value.state() == proc::thread_state::fresh);

    value.user_stack_top(base + bytes);
    value.user_stack_metadata(base, bytes);
    value.owns_user_stack(true);

    p->release_thread_stack(&value);

    ASTIA_CHECK(p->find_region(base) == nullptr);
    ASTIA_CHECK(mm::kernel_frames().available_frames() == baseline);
}

ASTIA_TEST(process_thread_stack_caller_owned_mapping_is_kept) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64     page        = mm::phys_region::frame_size;
    constexpr usz total_pages = 8;
    constexpr usz owned_first = 2;
    constexpr usz owned_pages = 2;
    const u64     base        = p->map_anonymous(0, total_pages * page, read_write,
                                                 map_flags::priv | map_flags::anonymous);
    const u64     owned_base  = base + owned_first * page;
    const u64     owned_end   = owned_base + owned_pages * page;

    ASTIA_CHECK(base != 0);

    proc::thread value(p, 4);

    value.user_stack_top(owned_end);
    value.user_stack_metadata(owned_base, owned_pages * page);
    value.owns_user_stack(false);

    p->release_thread_stack(&value);

    ASTIA_CHECK(p->find_region(owned_base) != nullptr);
    ASTIA_CHECK(p->find_region(owned_base)->size() == total_pages * page);
}

ASTIA_TEST(process_mmap_rlimit_as_blocks_mapping_growth) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 page = mm::phys_region::frame_size;

    ASTIA_CHECK(p->set_rlimit(RLIMIT_AS, astia_rlimit{page, page}) == 0);

    constexpr u64 enomem = static_cast<u64>(-static_cast<i64>(ENOMEM));

    ASTIA_CHECK(p->map_anonymous(0, 2 * page, read_write,
                                 map_flags::priv | map_flags::anonymous) == enomem);

    const u64 base =
        p->map_anonymous(0, page, read_write, map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);
    ASTIA_CHECK(p->map_anonymous(0, page, read_write,
                                 map_flags::priv | map_flags::anonymous) == enomem);
}

ASTIA_TEST(process_mmap_fixed_rejects_tls_slot_zero_extent) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 page           = mm::phys_region::frame_size;
    const u64 slot_zero      = proc::process_tls_first;
    const u64 slot_zero_tail = proc::process_tls_first + page;

    ASTIA_CHECK(p->map_anonymous(slot_zero, page, read_write,
                                 map_flags::priv | map_flags::anonymous |
                                     map_flags::fixed) == static_cast<u64>(-EINVAL));
    ASTIA_CHECK(p->find_region(slot_zero) == nullptr);

    ASTIA_CHECK(p->map_anonymous(slot_zero_tail, page, read_write,
                                 map_flags::priv | map_flags::anonymous |
                                     map_flags::fixed) == static_cast<u64>(-EINVAL));
    ASTIA_CHECK(p->find_region(slot_zero_tail) == nullptr);

    const u64 initial_tls = proc::user_tls_initial_base;

    ASTIA_CHECK(p->map_anonymous(initial_tls, page, read_write,
                                 map_flags::priv | map_flags::anonymous |
                                     map_flags::fixed) == static_cast<u64>(-EINVAL));
    ASTIA_CHECK(p->find_region(initial_tls) == nullptr);
}

ASTIA_TEST(process_mmap_mapping_may_write_matrix) {
    using namespace astia;

    init_world();

    ASTIA_CHECK(proc::mapping_may_write(false, nullptr));
    ASTIA_CHECK(proc::mapping_may_write(true, nullptr));

    auto read_only = make_description(ASTIA_AIO_O_RDONLY);

    ASTIA_CHECK(read_only);
    ASTIA_CHECK(!proc::mapping_may_write(true, read_only.get()));

    auto readable_writable = make_description(ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(readable_writable);
    ASTIA_CHECK(proc::mapping_may_write(true, readable_writable.get()));
}

ASTIA_TEST(process_mmap_protect_shared_read_only_file_denied) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 page = mm::phys_region::frame_size;
    const u64 base = p->map_anonymous(0, page, map_protection::read,
                                      map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);

    attach_shared_file(p, base, make_description(ASTIA_AIO_O_RDONLY));
    ASTIA_CHECK(!p->find_region(base)->may_write);

    ASTIA_CHECK(p->protect(base, page, read_write) == -EACCES);
    ASTIA_CHECK(!p->memory_space().writable(base));
    ASTIA_CHECK(!p->cow_fault(base, true));
    ASTIA_CHECK(p->protect(base, page, map_protection::read) == 0);
}

ASTIA_TEST(process_mmap_protect_shared_writable_file_allowed) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 page = mm::phys_region::frame_size;
    const u64 base = p->map_anonymous(0, page, map_protection::read,
                                      map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);

    attach_shared_file(p, base, make_description(ASTIA_AIO_O_RDWR));
    ASTIA_CHECK(p->find_region(base)->may_write);

    ASTIA_CHECK(p->protect(base, page, read_write) == 0);
    ASTIA_CHECK(p->memory_space().writable(base));

    ASTIA_CHECK(p->protect(base, page, map_protection::read) == 0);
    ASTIA_CHECK(!p->memory_space().writable(base));

    ASTIA_CHECK(p->protect(base, page, read_write) == 0);
    ASTIA_CHECK(p->memory_space().writable(base));
}

ASTIA_TEST(process_mmap_protect_private_read_only_file_allowed) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 page = mm::phys_region::frame_size;
    const u64 base = p->map_anonymous(0, page, map_protection::read,
                                      map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);

    auto* vma = p->find_region(base);

    vma->file      = make_description(ASTIA_AIO_O_RDONLY);
    vma->may_write = proc::mapping_may_write(false, vma->file.get());

    ASTIA_CHECK(p->protect(base, page, read_write) == 0);
    ASTIA_CHECK(p->memory_space().writable(base));
    ASTIA_CHECK(p->cow_fault(base, true));
}

ASTIA_TEST(process_mmap_protect_shared_anonymous_allowed) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 page = mm::phys_region::frame_size;
    const u64 base = p->map_anonymous(0, page, map_protection::read,
                                      map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);

    auto* vma = p->find_region(base);

    vma->shared    = true;
    vma->may_write = proc::mapping_may_write(true, nullptr);

    ASTIA_CHECK(p->protect(base, page, read_write) == 0);
    ASTIA_CHECK(p->memory_space().writable(base));
}

ASTIA_TEST(process_mmap_protect_none_to_write_shared_read_only_file_denied) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 page = mm::phys_region::frame_size;
    const u64 base = p->map_anonymous(0, page, map_protection::none,
                                      map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);

    attach_shared_file(p, base, make_description(ASTIA_AIO_O_RDONLY));

    ASTIA_CHECK(p->protect(base, page, read_write) == -EACCES);
    ASTIA_CHECK(!p->memory_space().writable(base));
}

// A CoW split leaves the two flanks of one backing separated by the copied
// page's own node.  Unmapping the flank that carries the address space's
// reference must hand that reference to the surviving flank, not release it:
// otherwise the backing dies while a sibling still maps its pages.
ASTIA_TEST(process_mmap_fault_ref_holder_keeps_split_sibling_backing) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64     page  = mm::phys_region::frame_size;
    constexpr usz pages = 3;
    const u64     base  = p->map_anonymous(0, pages * page, read_write,
                                           map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);

    auto* vma = p->find_region(base);

    ASTIA_CHECK(vma != nullptr);
    ASTIA_CHECK(vma->holds_ref);

    mm::phys_region* back = vma->backing;

    // Simulate the second address space a fork clones.
    ASTIA_CHECK(back->share_range(vma->region_page, vma->pages));
    ASTIA_CHECK(back->references() == 2);

    // Split by faulting the middle page: [0,1) keeps `back` and the
    // reference, [1,2) owns the copy, [2,3) maps `back` without a
    // reference.  The copy now sits between the two flanks.
    ASTIA_CHECK(p->cow_fault(base + page, true));
    ASTIA_CHECK(back->references() == 2);

    auto* right = p->find_region(base + 2 * page);

    ASTIA_CHECK(right != nullptr);
    ASTIA_CHECK(right->backing == back);
    ASTIA_CHECK(!right->holds_ref);

    // Fault the flank that still carries the reference: an adjacent-only
    // heir search sees only the copy and releases the reference, freeing
    // `back` under `right`.
    ASTIA_CHECK(p->cow_fault(base, true));

    ASTIA_CHECK(p->find_region(base + 2 * page) == right);

    bool heir_found = false;

    for (auto* it = p->find_region(base); it != nullptr; it = it->next) {
        if (it->backing == back && it->holds_ref)
            heir_found = true;
    }

    ASTIA_CHECK(heir_found);
    // The surviving sibling owns one reference next to the simulated
    // fork's; with the reference released this is 1 and the next release
    // frees the backing under `right`.
    ASTIA_CHECK(back->references() == 2);
}

ASTIA_TEST(process_mmap_unmap_ref_holder_keeps_split_sibling_backing) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64     page  = mm::phys_region::frame_size;
    constexpr usz pages = 4;
    const u64     base  = p->map_anonymous(0, pages * page, read_write,
                                           map_flags::priv | map_flags::anonymous);

    ASTIA_CHECK(base != 0);

    auto* vma = p->find_region(base);

    ASTIA_CHECK(vma != nullptr);
    ASTIA_CHECK(vma->holds_ref);

    mm::phys_region* back = vma->backing;

    // Simulate the second address space a fork clones: one extra object
    // reference plus one mapping reference per page.
    ASTIA_CHECK(back->share_range(vma->region_page, vma->pages));
    ASTIA_CHECK(back->references() == 2);

    // Fault in the middle page: [0,2) keeps `back` and the reference,
    // [2,3) owns the copy, [3,4) maps `back` without a reference.
    ASTIA_CHECK(p->cow_fault(base + 2 * page, true));

    auto* right = p->find_region(base + 3 * page);

    ASTIA_CHECK(right != nullptr);
    ASTIA_CHECK(right->backing == back);
    ASTIA_CHECK(!right->holds_ref);

    // Unmap the flank that carries this address space's reference.
    ASTIA_CHECK(p->unmap(base, 2 * page) == 0);
    ASTIA_CHECK(p->find_region(base + 3 * page) == right);

    // The surviving sibling must still own one reference next to the
    // simulated fork's.  With the reference released, this is 1 and the
    // next release frees the backing under `right`.
    ASTIA_CHECK(back->references() == 2);
}

ASTIA_TEST(process_mmap_shared_selects_region_by_file_offset) {
    using namespace astia;

    init_world();

    alignas(proc::process) static unsigned char  storage[sizeof(proc::process)];
    alignas(arch::page_map) static unsigned char map_storage[sizeof(arch::page_map)];
    auto*                                        p = make_process(storage, map_storage);

    const u64 page = mm::phys_region::frame_size;

    auto* first  = mm::phys_region::create(1, true);
    auto* second = mm::phys_region::create(1, true);

    ASTIA_CHECK(first != nullptr);
    ASTIA_CHECK(second != nullptr);
    ASTIA_CHECK(first->page_base(0) != second->page_base(0));

    auto* node = new offset_mapping_file(first, second);
    auto  description =
        mm::share<fs::open_file>(mm::shptr<fs::file>(node), ASTIA_AIO_O_RDWR);

    ASTIA_CHECK(description);
    ASTIA_CHECK(description->size() < 0);

    const auto installed = p->allocate_descriptor(description, 0);

    ASTIA_CHECK(installed);

    const fd_t fd = installed.value;

    u64 result = 0;

    ASTIA_CHECK(astia_test::run_task(
        p->map_file(fd, 0, page, read_write, map_flags::shared, 0x20000), result));
    ASTIA_CHECK(result != 0);

    auto* vma = p->find_region(result);

    ASTIA_CHECK(vma != nullptr);

    if (vma != nullptr) {
        ASTIA_CHECK(vma->shared);
        ASTIA_CHECK(vma->backing == second);
        ASTIA_CHECK(vma->region_page == 0);
        ASTIA_CHECK(vma->file_offset == 0x20000);
        ASTIA_CHECK(p->memory_space().translate(result) == second->page_base(0));
    }

    u64 bad = 0;

    ASTIA_CHECK(astia_test::run_task(
        p->map_file(fd, 0, page, read_write, map_flags::shared, 0x30000), bad));
    ASTIA_CHECK(bad == static_cast<u64>(-static_cast<i64>(ENODEV)));

    u64 unaligned = 0;

    ASTIA_CHECK(astia_test::run_task(
        p->map_file(fd, 0, page, read_write, map_flags::shared, 0x11000), unaligned));
    ASTIA_CHECK(unaligned == static_cast<u64>(-static_cast<i64>(EINVAL)));
}
