#include <astia/arch/layout.hpp>
#include <astia/arch/page_flags.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/x86_64/tsc.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/kernel_mapping.hpp>
#include <astia/mm/phys_window.hpp>

#include "page_map_bench.hpp"

namespace astia::test {
    namespace {
        using logs = astia::log::context<"bench">::child<"page_map">;

        constexpr usz              sample_pages = 32;
        constexpr usz              iterations   = 8192;
        constexpr usz              table_pages  = 512;
        constexpr arch::page_flags rw =
            arch::page_flags::present | arch::page_flags::writable;
        constexpr mm::mapping_flags mapping_rw =
            mm::mapping_flags::present | mm::mapping_flags::writable;
        constexpr u64 address_mask = 0x000FFFFFFFFFF000ull;

        volatile u64 sink = 0;

        u64 elapsed_cycles(u64 start, u64 end) {
            return end >= start ? end - start : 0;
        }

        bool allocate_samples(u64 (&frames)[sample_pages]) {
            for (usz index = 0; index < sample_pages; ++index) {
                frames[index] = mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

                if (frames[index] == mm::allocator::invalid_frame) {
                    for (usz released = 0; released < index; ++released) {
                        mm::kernel_frames().release(frames[released]);
                    }

                    return false;
                }
            }

            return true;
        }

        void release_samples(const u64 (&frames)[sample_pages]) {
            for (u64 frame : frames) {
                mm::kernel_frames().release(frame);
            }
        }

        u64 direct_reads(const u64 (&frames)[sample_pages]) {
            u64       value = 0;
            const u64 start = astia::arch::x86_64::tsc::read();

            for (usz index = 0; index < iterations; ++index) {
                auto* address = reinterpret_cast<volatile u64*>(
                    astia::arch::direct_map_base + frames[index % sample_pages]);

                value ^= *address;
            }

            const u64 end = astia::arch::x86_64::tsc::read();

            sink ^= value;

            return elapsed_cycles(start, end);
        }

        u64 stable_reads(mm::kernel_mapping& mapping) {
            u64       value   = 0;

            auto*     address = static_cast<volatile u64*>(mapping.address());

            const u64 start   = astia::arch::x86_64::tsc::read();

            if (address == nullptr)
                return 0;

            for (usz index = 0; index < iterations; ++index) {
                value ^= *address;
            }

            const u64 end = astia::arch::x86_64::tsc::read();

            sink ^= value;

            return elapsed_cycles(start, end);
        }

        bool temporary_remap(mm::phys_window& mapping, const u64 (&frames)[sample_pages],
                             u64&             cycles) {
            auto* address = static_cast<volatile u64*>(mapping.address());
            if (address == nullptr)
                return false;

            u64       value = 0;
            const u64 start = astia::arch::x86_64::tsc::read();

            for (usz index = 0; index < iterations; ++index) {
                if (!mapping.remap(0, frames[index % sample_pages], mapping_rw))
                    return false;

                value ^= *address;
            }

            const u64 end = astia::arch::x86_64::tsc::read();

            sink ^= value;
            cycles = elapsed_cycles(start, end);

            return true;
        }

        u64* direct_pt(const arch::page_map& map, vaddr_t virt) {
            auto* pml4 =
                reinterpret_cast<u64*>(astia::arch::direct_map_base + map.root());

            const u64 pml4e = pml4[(virt >> 39) & 0x1ff];

            auto*     pdpt  = reinterpret_cast<u64*>(astia::arch::direct_map_base +
                                                     (pml4e & address_mask));

            const u64 pdpe  = pdpt[(virt >> 30) & 0x1ff];

            auto*     pd    = reinterpret_cast<u64*>(astia::arch::direct_map_base +
                                                     (pdpe & address_mask));

            const u64 pde   = pd[(virt >> 21) & 0x1ff];

            return reinterpret_cast<u64*>(astia::arch::direct_map_base +
                                          (pde & address_mask));
        }

        volatile u64* recursive_pt(vaddr_t virt) {
            return reinterpret_cast<volatile u64*>(
                astia::arch::recursive_base | (((virt >> 39) & 0x1ff) << 30) |
                (((virt >> 30) & 0x1ff) << 21) | (((virt >> 21) & 0x1ff) << 12));
        }

        u64 direct_table_reads(const arch::page_map& map, vaddr_t virt, usz count) {
            auto* table = reinterpret_cast<volatile u64*>(direct_pt(map, virt));

            sink ^= table[0];

            u64       value = 0;
            const u64 start = astia::arch::x86_64::tsc::read();

            for (usz index = 0; index < count; ++index) {
                value ^= table[index];
            }

            const u64 end = astia::arch::x86_64::tsc::read();

            sink ^= value;

            return elapsed_cycles(start, end);
        }

        u64 editor_table_reads(arch::page_map& editor, vaddr_t virt, usz count) {
            auto* kernel = astia::arch::kernel_page_map();

            u64   value  = 0;

            if (kernel == nullptr)
                return 0;

            const u64 start = astia::arch::x86_64::tsc::read();

            editor.activate();

            auto* table = recursive_pt(virt);

            for (usz index = 0; index < count; ++index) {
                value ^= table[index];
            }

            kernel->activate();

            const u64 end = astia::arch::x86_64::tsc::read();

            sink ^= value;

            return elapsed_cycles(start, end);
        }

        u64 locked_target_reads(arch::page_map& target, vaddr_t virt, usz count) {
            u64       value = 0;
            const u64 start = astia::arch::x86_64::tsc::read();

            {
                auto guard = target.edit();

                if (!guard.valid())
                    return 0;

                auto* table = recursive_pt(virt);

                for (usz index = 0; index < count; ++index) {
                    value ^= table[index];
                }
            }

            const u64 end = astia::arch::x86_64::tsc::read();

            sink ^= value;

            return elapsed_cycles(start, end);
        }
    } // namespace

    bool run_page_map_bench() {
        u64 frames[sample_pages]{};

        if (!allocate_samples(frames)) {
            logs::error("allocating sample frames failed");

            return false;
        }

        mm::kernel_mapping stable{};
        mm::phys_window    temporary{};

        const u64  stable_setup_start = astia::arch::x86_64::tsc::read();
        const bool stable_ok          = stable.map(frames[0], mm::page_size);
        const u64  stable_setup_cycles =
            elapsed_cycles(stable_setup_start, astia::arch::x86_64::tsc::read());

        const u64  temporary_setup_start = astia::arch::x86_64::tsc::read();
        const bool temporary_ok =
            temporary.reserve(1) && temporary.map(0, frames[0], mapping_rw);
        const u64  temporary_setup_cycles =
            elapsed_cycles(temporary_setup_start, astia::arch::x86_64::tsc::read());

        if (!stable_ok || !temporary_ok) {
            logs::error("mapping setup failed stable=%d temporary=%d", stable_ok,
                        temporary_ok);
            temporary.release();
            stable.release();
            release_samples(frames);

            return false;
        }

        const u64  direct_cycles    = direct_reads(frames);
        const u64  stable_cycles    = stable_reads(stable);
        u64        temporary_cycles = 0;
        const bool temporary_reads_ok =
            temporary_remap(temporary, frames, temporary_cycles);

        logs::info("iterations=%llu direct_cycles=%llu stable_cycles=%llu "
                   "temporary_cycles=%llu stable_setup_cycles=%llu "
                   "temporary_setup_cycles=%llu sink=%llx",
                   static_cast<unsigned long long>(iterations),
                   static_cast<unsigned long long>(direct_cycles),
                   static_cast<unsigned long long>(stable_cycles),
                   static_cast<unsigned long long>(temporary_cycles),
                   static_cast<unsigned long long>(stable_setup_cycles),
                   static_cast<unsigned long long>(temporary_setup_cycles),
                   static_cast<unsigned long long>(sink));

        auto*         kernel         = astia::arch::kernel_page_map();
        const vaddr_t shared_address = astia::arch::kernel_base + (1ull << 30);

        if (kernel == nullptr || !kernel->map(shared_address, frames[0], 1, rw)) {
            logs::error("editor map setup failed");
            temporary.release();
            stable.release();
            release_samples(frames);

            return false;
        }

        {
            arch::page_map editor = arch::page_map::create(kernel);

            if (!editor.valid()) {
                logs::error("editor map setup failed");
                (void) kernel->unmap(shared_address);
                temporary.release();
                stable.release();
                release_samples(frames);

                return false;
            }

            const u64 direct_one   = direct_table_reads(*kernel, shared_address, 1);
            const u64 direct_eight = direct_table_reads(*kernel, shared_address, 8);
            const u64 direct_64    = direct_table_reads(*kernel, shared_address, 64);
            const u64 direct_512 =
                direct_table_reads(*kernel, shared_address, table_pages);
            const u64 edit_one   = editor_table_reads(editor, shared_address, 1);
            const u64 edit_eight = editor_table_reads(editor, shared_address, 8);
            const u64 edit_64    = editor_table_reads(editor, shared_address, 64);
            const u64 edit_512 = editor_table_reads(editor, shared_address, table_pages);

            logs::info("editor_reads direct={%llu,%llu,%llu,%llu} "
                       "cr3_recursive={%llu,%llu,%llu,%llu}",
                       static_cast<unsigned long long>(direct_one),
                       static_cast<unsigned long long>(direct_eight),
                       static_cast<unsigned long long>(direct_64),
                       static_cast<unsigned long long>(direct_512),
                       static_cast<unsigned long long>(edit_one),
                       static_cast<unsigned long long>(edit_eight),
                       static_cast<unsigned long long>(edit_64),
                       static_cast<unsigned long long>(edit_512));
        }

        {
            constexpr vaddr_t target_address = 0x40000000ull;
            arch::page_map    target         = arch::page_map::create(kernel);

            if (!target.valid() || !target.map(target_address, frames[1], 1, rw)) {
                logs::error("target edit map setup failed");
                (void) kernel->unmap(shared_address);
                temporary.release();
                stable.release();
                release_samples(frames);

                return false;
            }

            const u64 target_direct_one   = direct_table_reads(target, target_address, 1);
            const u64 target_direct_eight = direct_table_reads(target, target_address, 8);
            const u64 target_direct_64 = direct_table_reads(target, target_address, 64);
            const u64 target_direct_512 =
                direct_table_reads(target, target_address, table_pages);
            const u64 target_edit_one   = locked_target_reads(target, target_address, 1);
            const u64 target_edit_eight = locked_target_reads(target, target_address, 8);
            const u64 target_edit_64    = locked_target_reads(target, target_address, 64);
            const u64 target_edit_512 =
                locked_target_reads(target, target_address, table_pages);

            logs::info("target_root direct={%llu,%llu,%llu,%llu} "
                       "locked_recursive={%llu,%llu,%llu,%llu}",
                       static_cast<unsigned long long>(target_direct_one),
                       static_cast<unsigned long long>(target_direct_eight),
                       static_cast<unsigned long long>(target_direct_64),
                       static_cast<unsigned long long>(target_direct_512),
                       static_cast<unsigned long long>(target_edit_one),
                       static_cast<unsigned long long>(target_edit_eight),
                       static_cast<unsigned long long>(target_edit_64),
                       static_cast<unsigned long long>(target_edit_512));
        }

        const u64 range_frame =
            mm::kernel_frames().alloc(table_pages, mm::frame_flags::zeroed);

        if (range_frame == mm::allocator::invalid_frame) {
            logs::error("range mapping frame allocation failed");
            (void) kernel->unmap(shared_address);
            temporary.release();
            stable.release();
            release_samples(frames);

            return false;
        }

        {
            constexpr vaddr_t range_address = 0x60000000ull;
            arch::page_map    range         = arch::page_map::create(kernel);

            const u64         range_start   = astia::arch::x86_64::tsc::read();
            const bool        range_ok =
                range.valid() && range.map(range_address, range_frame, table_pages, rw);
            const u64 range_cycles =
                elapsed_cycles(range_start, astia::arch::x86_64::tsc::read());

            if (!range_ok) {
                logs::error("range mapping failed");
                mm::kernel_frames().release(range_frame);
                (void) kernel->unmap(shared_address);
                temporary.release();
                stable.release();
                release_samples(frames);

                return false;
            }

            logs::info("range_map pages=%llu cycles=%llu",
                       static_cast<unsigned long long>(table_pages),
                       static_cast<unsigned long long>(range_cycles));
        }

        mm::kernel_frames().release(range_frame);
        (void) kernel->unmap(shared_address);
        temporary.release();
        stable.release();
        release_samples(frames);

        return temporary_reads_ok;
    }
} // namespace astia::test
