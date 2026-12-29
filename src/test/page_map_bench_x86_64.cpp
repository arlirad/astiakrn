#include <astia/arch/layout.hpp>
#include <astia/arch/page_flags.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/x86_64/tsc.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/kernel_mapping.hpp>

#include "page_map_bench.hpp"

namespace astia::test {
    namespace {
        using logs = astia::log::context<"bench">::child<"page_map">;

        constexpr usz              sample_pages = 32;
        constexpr usz              iterations   = 8192;
        constexpr arch::page_flags rw =
            arch::page_flags::present | arch::page_flags::writable;

        volatile u64 sink = 0;

        u64 elapsed_cycles(u64 start, u64 end) {
            return end >= start ? end - start : 0;
        }

        bool allocate_samples(u64 (&frames)[sample_pages]) {
            for (usz index = 0; index < sample_pages; ++index) {
                frames[index] = mm::kernel_frames().alloc(1, mm::frame_flags::zeroed);

                if (frames[index] == mm::allocator::invalid_frame) {
                    for (usz released = 0; released < index; ++released)
                        mm::kernel_frames().release(frames[released]);

                    return false;
                }
            }

            return true;
        }

        void release_samples(const u64 (&frames)[sample_pages]) {
            for (u64 frame : frames)
                mm::kernel_frames().release(frame);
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

            for (usz index = 0; index < iterations; ++index)
                value ^= *address;

            const u64 end = astia::arch::x86_64::tsc::read();
            sink ^= value;

            return elapsed_cycles(start, end);
        }

        bool temporary_remap(mm::kernel_mapping& mapping,
                             const u64 (&frames)[sample_pages], u64& cycles) {
            auto* map     = astia::arch::kernel_page_map();
            auto* address = static_cast<volatile u64*>(mapping.address());

            if (map == nullptr || address == nullptr)
                return false;

            u64       value           = 0;
            const u64 virtual_address = reinterpret_cast<u64>(address);
            const u64 start           = astia::arch::x86_64::tsc::read();

            for (usz index = 0; index < iterations; ++index) {
                if (!map->map_4k(virtual_address, frames[index % sample_pages], rw))
                    return false;

                value ^= *address;
            }

            const u64 end = astia::arch::x86_64::tsc::read();
            sink ^= value;
            cycles = elapsed_cycles(start, end);

            return true;
        }
    } // namespace

    bool run_page_map_bench() {
        u64 frames[sample_pages]{};

        if (!allocate_samples(frames)) {
            logs::error("allocating sample frames failed");

            return false;
        }

        mm::kernel_mapping stable{};
        mm::kernel_mapping temporary{};

        const u64  stable_setup_start = astia::arch::x86_64::tsc::read();
        const bool stable_ok          = stable.map(frames[0], mm::page_size);
        const u64  stable_setup_cycles =
            elapsed_cycles(stable_setup_start, astia::arch::x86_64::tsc::read());

        const u64  temporary_setup_start = astia::arch::x86_64::tsc::read();
        const bool temporary_ok = temporary.reserve(1) && temporary.install(0, frames[0]);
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

        temporary.release();
        stable.release();
        release_samples(frames);

        return temporary_reads_ok;
    }
} // namespace astia::test
