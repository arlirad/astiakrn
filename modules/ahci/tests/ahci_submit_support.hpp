#pragma once

#include <astia/arch/cpu.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/io.hpp>
#include <astia/log.hpp>

namespace astia::arch {
    bool cpu::check_interrupts() {
        return false;
    }

    void cpu::nointerrupts() {}

    void cpu::interrupts() {}

    void cpu::relax() noexcept {}
} // namespace astia::arch

namespace ahci_test {
    inline unsigned blk_submits = 0;
}

namespace astia::dev::blk {
    blkdev::~blkdev() {}

    long blkdev::read(void*, u32, u64) {
        return -EINVAL;
    }

    long blkdev::write(const void*, u32, u64) {
        return -EINVAL;
    }

    long blkdev::flush() {
        return 0;
    }

    long blkdev::write_blocks(const void*, u32, u64) {
        return -EROFS;
    }

    long blkdev::submit(io::request&) {
        ++ahci_test::blk_submits;

        return 0;
    }
} // namespace astia::dev::blk

namespace astia::dev {
    u32 device::poll(u32 events, u32) {
        return events;
    }

    long device::ioctl(u64, void*, usz) {
        return -ENOTTY;
    }

    long device::acquire_controlling_terminal(i32) {
        return -ENOTTY;
    }

    long device::submit(io::request&) {
        return -ENOSYS;
    }
} // namespace astia::dev

namespace astia::core {
    void cancel_resume(std::coroutine_handle<> continuation, u64 generation) {
        (void) continuation;
        (void) generation;
    }
} // namespace astia::core

namespace astia::log::detail {
    void prefix(record_builder&, level, const char*, u32) {}

    void emit(level, const char*, u32) {}
} // namespace astia::log::detail
