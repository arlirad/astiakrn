/*
 * sigaltstack must reject an alternate stack that signal delivery cannot use.
 *
 * Delivery writes the saved context and the restorer address with copy_out,
 * which requires write permission.  An installation that accepts a read-only
 * or unmapped range therefore turns the first SA_ONSTACK signal into a fatal
 * delivery.  Pinned here:
 *   - a read-only mapping fails -EACCES;
 *   - an unmapped range fails -ENOMEM;
 *   - a range shorter than ASTIA_MINSIGSTKSZ fails -ENOMEM;
 *   - an unaligned ss_sp fails -EINVAL;
 *   - a valid stack installs, SS_GET returns the same fields, and SS_DISABLE
 *     restores the disabled state;
 *   - changing the stack while the thread runs on it fails -EPERM.
 *
 * Real: the syscall handler, user_ptr validation and copy_in/copy_out,
 * process mmap/protect, the page map, and thread signal-stack state.
 * Stubbed: arch context creation (the thread never runs), and current
 * process/thread selection, which points at the fixture.
 */

#include <astia/api/errno.h>

#include <astia/api/signal.h>
#include <astia/arch/page_map.hpp>
#include <astia/mm/address_space.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/memory_map.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/proc/user_layout.hpp>

#include "../src/proc/process.hpp"
#include "../src/proc/syscalls/signal/sigaltstack.cpp"
#include "../src/proc/thread.hpp"
#include "support/arena.hpp"
#include "support/test.hpp"
#include <sys/mman.h>

using astia::operator""_mib;

namespace {
    using astia::i32;
    using astia::i64;
    using astia::u32;
    using astia::u64;
    using astia::u8;
    using astia::usz;
    using astia::arch::page_map;
    using astia::mm::address_space;
    using astia::mm::phys_region;
    using astia::proc::map_flags;
    using astia::proc::map_protection;
    using astia::proc::process;
    using astia::proc::thread;

    constexpr u64 page_bytes      = phys_region::frame_size;
    constexpr usz scratch_bytes   = 4 * page_bytes;
    constexpr usz alt_offset      = page_bytes;
    constexpr usz old_offset      = 0x100;
    constexpr usz unmapped_offset = 3 * page_bytes;

    constexpr map_protection read_write = map_protection::read | map_protection::write;

    astia::proc::thread* active_thread = nullptr;
    u64                  scratch_base  = 0;

    bool fake_map(u64, u64) {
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

    bool scratch_range_usable(u64 candidate) {
        return candidate != 0 && candidate < astia::proc::user_mmap_top &&
               scratch_bytes <= astia::proc::user_mmap_top - candidate &&
               astia::proc::is_user_address_canonical(candidate) &&
               astia::proc::is_user_address_canonical(candidate + scratch_bytes - 1);
    }

    bool map_scratch_at(u64 candidate) {
        void* wanted = reinterpret_cast<void*>(candidate);
        void* got    = ::mmap(
            wanted, scratch_bytes, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);

        return got == wanted;
    }

    void map_scratch() {
        if (scratch_base != 0)
            return;

        // TSan reserves multi-terabyte shadow ranges and ASLR-off kernels place
        // anonymous maps above user_mmap_top.  Derive the scratch address at
        // runtime instead of hard-coding one: first let the kernel pick, then
        // probe the application window above the sanitizer shadow reservations
        // and below user_mmap_top.
        for (u32 attempt = 0; attempt < 8; ++attempt) {
            void* got = ::mmap(nullptr, scratch_bytes, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);

            ASTIA_CHECK(got != MAP_FAILED);

            if (got == MAP_FAILED)
                return;

            const u64 candidate = reinterpret_cast<u64>(got);

            if (scratch_range_usable(candidate)) {
                scratch_base = candidate;

                return;
            }

            ::munmap(got, scratch_bytes);
        }

        constexpr u64 probe_base  = 0x0000100000000000ull; // 16 TiB
        constexpr u64 probe_step  = 0x0000010000000000ull; // 1 TiB
        constexpr u64 probe_count = 112;

        for (u64 index = 0; index < probe_count; ++index) {
            const u64 candidate = probe_base + index * probe_step;

            if (scratch_range_usable(candidate) && map_scratch_at(candidate)) {
                scratch_base = candidate;

                return;
            }
        }

        ASTIA_CHECK(false);
    }

    astia_stack_t* input() {
        return reinterpret_cast<astia_stack_t*>(scratch_base);
    }

    void configure(u64 sp, u64 size, i32 flags) {
        auto* value = input();

        value->sp       = sp;
        value->size     = size;
        value->flags    = flags;
        value->reserved = 0;
    }

    astia::sys::user_ptr<astia_stack_t> stack_ptr(u64 address) {
        return astia::sys::user_ptr<astia_stack_t>(address);
    }

    i64 set_stack() {
        return astia::proc::syscalls::sigaltstack::invoke(stack_ptr(scratch_base),
                                                          stack_ptr(0));
    }

    i64 get_stack() {
        return astia::proc::syscalls::sigaltstack::invoke(
            stack_ptr(0), stack_ptr(scratch_base + old_offset));
    }

    struct fixture {
        alignas(process) unsigned char process_storage[sizeof(process)];
        alignas(page_map) unsigned char map_storage[sizeof(page_map)];
        alignas(thread) unsigned char thread_storage[sizeof(thread)];

        process* process_value = nullptr;
        thread*  thread_value  = nullptr;

        fixture() {
            init_world();
            map_scratch();

            __builtin_memset(reinterpret_cast<void*>(scratch_base), 0, scratch_bytes);

            auto* native =
                ::new (static_cast<void*>(&map_storage)) page_map(page_map::create());
            auto space = address_space::view(native);

            process_value = ::new (static_cast<void*>(&process_storage)) process(
                astia::pid_from_raw(1), astia::pid_from_raw(0), "sigaltstack-test");
            process_value->memory_space() = static_cast<address_space&&>(space);

            thread_value =
                ::new (static_cast<void*>(&thread_storage)) thread(process_value, 1);
            active_thread = thread_value;

            ASTIA_CHECK(process_value->map_anonymous(
                            scratch_base, 2 * page_bytes, read_write,
                            map_flags::priv | map_flags::anonymous) == scratch_base);
        }
    };

    astia_stack_t read_output(const fixture& f) {
        const u64 page = (scratch_base + old_offset) & ~(page_bytes - 1);

        const auto* data = static_cast<const u8*>(astia::mm::kernel_frames().to_virt(
            f.process_value->memory_space().translate(page)));

        astia_stack_t value{};

        __builtin_memcpy(&value, data + (old_offset % page_bytes), sizeof(value));

        return value;
    }
} // namespace

namespace astia::arch {
    context* context_create() {
        return nullptr;
    }

    void context_destroy(context*) {}
} // namespace astia::arch

namespace astia::proc {
    process* current_process() {
        return active_thread == nullptr ? nullptr : active_thread->owner();
    }

    thread* current_thread() {
        return active_thread;
    }
} // namespace astia::proc

ASTIA_TEST(sigaltstack_rejects_a_read_only_stack) {
    static fixture f;

    ASTIA_CHECK(f.process_value->protect(scratch_base + alt_offset, page_bytes,
                                         map_protection::read) == 0);

    configure(scratch_base + alt_offset, page_bytes, 0);
    ASTIA_CHECK(set_stack() == -EACCES);
    ASTIA_CHECK(f.thread_value->signal_stack_sp() == 0);
    ASTIA_CHECK(f.thread_value->signal_stack_size() == 0);
    ASTIA_CHECK(f.thread_value->signal_stack_flags() == ASTIA_SS_DISABLE);
    ASTIA_CHECK(!f.thread_value->signal_stack_on_alt());
}

ASTIA_TEST(sigaltstack_rejects_an_unmapped_stack) {
    static fixture f;

    configure(scratch_base + unmapped_offset, page_bytes, 0);
    ASTIA_CHECK(set_stack() == -ENOMEM);
    ASTIA_CHECK(f.thread_value->signal_stack_flags() == ASTIA_SS_DISABLE);
}

ASTIA_TEST(sigaltstack_rejects_a_too_small_stack) {
    static fixture f;

    configure(scratch_base + alt_offset, ASTIA_MINSIGSTKSZ - 1, 0);
    ASTIA_CHECK(set_stack() == -ENOMEM);
    ASTIA_CHECK(f.thread_value->signal_stack_flags() == ASTIA_SS_DISABLE);
}

ASTIA_TEST(sigaltstack_rejects_a_misaligned_stack) {
    static fixture f;

    configure(scratch_base + alt_offset + 8, page_bytes, 0);
    ASTIA_CHECK(set_stack() == -EINVAL);
    ASTIA_CHECK(f.thread_value->signal_stack_flags() == ASTIA_SS_DISABLE);
}

ASTIA_TEST(sigaltstack_round_trips_a_valid_stack_and_disables_it) {
    static fixture f;

    const u64 sp = scratch_base + alt_offset;

    configure(sp, page_bytes, 0);
    ASTIA_CHECK(set_stack() == 0);
    ASTIA_CHECK(f.thread_value->signal_stack_sp() == sp);
    ASTIA_CHECK(f.thread_value->signal_stack_size() == page_bytes);
    ASTIA_CHECK(f.thread_value->signal_stack_flags() == 0);
    ASTIA_CHECK(!f.thread_value->signal_stack_on_alt());

    ASTIA_CHECK(get_stack() == 0);

    const astia_stack_t enabled = read_output(f);

    ASTIA_CHECK(enabled.sp == sp);
    ASTIA_CHECK(enabled.size == page_bytes);
    ASTIA_CHECK(enabled.flags == 0);
    ASTIA_CHECK(enabled.reserved == 0);

    configure(0, 0, ASTIA_SS_DISABLE);
    ASTIA_CHECK(set_stack() == 0);
    ASTIA_CHECK(f.thread_value->signal_stack_sp() == 0);
    ASTIA_CHECK(f.thread_value->signal_stack_size() == 0);
    ASTIA_CHECK(f.thread_value->signal_stack_flags() == ASTIA_SS_DISABLE);

    ASTIA_CHECK(get_stack() == 0);

    const astia_stack_t disabled = read_output(f);

    ASTIA_CHECK(disabled.sp == 0);
    ASTIA_CHECK(disabled.size == 0);
    ASTIA_CHECK(disabled.flags == ASTIA_SS_DISABLE);
}

ASTIA_TEST(sigaltstack_refuses_changes_while_on_the_alternate_stack) {
    static fixture f;

    f.thread_value->signal_stack_on_alt(true);

    configure(scratch_base + alt_offset, page_bytes, 0);
    ASTIA_CHECK(set_stack() == -EPERM);
    ASTIA_CHECK(f.thread_value->signal_stack_sp() == 0);

    configure(0, 0, ASTIA_SS_DISABLE);
    ASTIA_CHECK(set_stack() == -EPERM);
    ASTIA_CHECK(f.thread_value->signal_stack_flags() == ASTIA_SS_DISABLE);

    f.thread_value->signal_stack_on_alt(false);

    ASTIA_CHECK(set_stack() == 0);
    ASTIA_CHECK(f.thread_value->signal_stack_flags() == ASTIA_SS_DISABLE);
}
