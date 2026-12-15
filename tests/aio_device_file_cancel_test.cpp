#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/dev/device_file.hpp>
#include <astia/fs.hpp>
#include <astia/mm/share.hpp>

#include "aio_registry_test_support.hpp"
#include "support/test.hpp"
#include <io/aio/dispatch.hpp>
#include <io/aio/registry.hpp>
#include <io/aio/ring.hpp>

using namespace astia;

namespace {
    namespace aio = astia::io::aio;

    class parking_device final : public dev::device {
        public:
        parking_device() : device("parking-device", dev::dv_mqueue) {}

        long read(void*, u32, u64) override {
            return -EIO;
        }

        long write(const void*, u32, u64) override {
            return -EIO;
        }

        long submit(io::request& request) override {
            request.device().owner = this;
            request.stage(1);

            return 0;
        }
    };

    bool submit_parked_read(aio::ring::ring_slot& slot, astia_rings* ring, i32 fd,
                            void* buffer, u32 length, u64 user_data) {
        astia_sqe sqe{};

        sqe.op        = OP_READ;
        sqe.fd        = fd;
        sqe.address   = reinterpret_cast<u64>(buffer);
        sqe.length    = length;
        sqe.user_data = user_data;

        return aio::registry::dispatch(slot, ring, sqe);
    }

    bool cancel(aio::ring::ring_slot& slot, astia_rings* ring, u64 target,
                u64 user_data) {
        astia_sqe sqe{};

        sqe.op        = OP_CANCEL;
        sqe.offset    = target;
        sqe.user_data = user_data;

        return aio::registry::dispatch(slot, ring, sqe);
    }

    void recycle(aio::ring::ring_slot& slot) {
        aio::test_support::release_parked(slot);
    }
} // namespace

ASTIA_TEST(aio_cancel_releases_device_file_pending_entries) {
    using namespace aio::test_support;

    reset_environment();
    install_current_process();

    parking_device device;

    dev::device_file file(&device);

    auto node   = mm::shptr<fs::file>::borrowed(&file);
    auto handle = mm::share<fs::open_file>(node, ASTIA_AIO_O_RDONLY);

    const i32 fd = install_descriptor(handle);

    aio::test_support::cq_capture capture;
    aio::ring::ring_slot          slot{};

    char buffer[1]{};

    // More cancellations than device_file::max_pending_requests: each one
    // must release its entry without a later submit() re-drive.
    constexpr u32 iterations = 80;

    for (u32 i = 0; i < iterations; ++i) {
        const u64 user_data = 0x4000u + i;

        ASTIA_CHECK(submit_parked_read(slot, &capture.ring, fd, buffer, sizeof buffer,
                                       user_data));
        ASTIA_CHECK(slot.detached_head != nullptr);
        ASTIA_CHECK(file.pending_requests() == 1);

        // The cancel SQE completes itself first; the target's -ECANCELED is
        // published when its parked request is re-driven and observes it.
        ASTIA_CHECK(cancel(slot, &capture.ring, user_data, 0x5000u + i));
        ASTIA_CHECK(capture.count() == 1);
        ASTIA_CHECK(capture.user_data(0) == 0x5000u + i);
        ASTIA_CHECK(capture.result(0) == 0);

        file.pending().service();

        ASTIA_CHECK(capture.count() == 2);
        ASTIA_CHECK(capture.user_data(1) == user_data);
        ASTIA_CHECK(capture.result(1) == -ECANCELED);

        capture.consume(capture.count());

        ASTIA_CHECK(file.pending_requests() == 0);

        recycle(slot);
    }

    // The cancelled entries are gone, so a fresh park is accepted instead of
    // saturating at -EBUSY.
    ASTIA_CHECK(
        submit_parked_read(slot, &capture.ring, fd, buffer, sizeof buffer, 0x6000));
    ASTIA_CHECK(slot.detached_head != nullptr);
    ASTIA_CHECK(file.pending_requests() == 1);

    ASTIA_CHECK(cancel(slot, &capture.ring, 0x6000, 0x7000));
    file.pending().service();
    capture.consume(capture.count());

    ASTIA_CHECK(file.pending_requests() == 0);

    recycle(slot);
    clear_descriptor(fd);

    file.detach();
    ASTIA_CHECK(file.quiescent());
}
