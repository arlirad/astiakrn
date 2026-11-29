#include "support/test.hpp"

#ifdef RENAME_NOREPLACE
#undef RENAME_NOREPLACE
#endif
#ifdef RENAME_EXCHANGE
#undef RENAME_EXCHANGE
#endif
#ifdef RENAME_WHITEOUT
#undef RENAME_WHITEOUT
#endif

#include <astia/fs.hpp>
#include <astia/mm/shptr.hpp>

#include "io/aio/ready_list.hpp"

namespace {
    using namespace astia;

    struct service_counter {
        u32 calls = 0;
    };

    class tracked_file final : public fs::file {
        public:
        explicit tracked_file(service_counter& counter) : _counter(&counter) {}

        void service_ready() override {
            ++_counter->calls;
        }

        private:
        service_counter* _counter;
    };

    mm::shptr<tracked_file> make_tracked(service_counter& counter) {
        auto file = mm::shptr<tracked_file>(new tracked_file(counter));
        if (file)
            file->bind_self(file);

        return file;
    }
} // namespace

ASTIA_TEST(aio_deferred_ready_does_not_dereference_released_target) {
    io::aio::ready_list ready;
    service_counter     counter;

    {
        auto file = make_tracked(counter);

        ASTIA_CHECK(file);
        ASTIA_CHECK(ready.empty());

        ready.note(file);

        ASTIA_CHECK(ready.size() == 1);
    }

    // The owner is gone before the deferred pass runs.  The record must
    // resolve its weak handle to nothing instead of calling through a
    // released device pointer.
    ready.service();

    ASTIA_CHECK(counter.calls == 0);
    ASTIA_CHECK(ready.empty());
}

ASTIA_TEST(aio_deferred_ready_services_and_drains_live_target) {
    io::aio::ready_list ready;
    service_counter     counter;

    auto file = make_tracked(counter);

    ASTIA_CHECK(file);

    ready.note(file);
    ready.note(file);

    ASTIA_CHECK(ready.size() == 1);

    ready.service();

    ASTIA_CHECK(counter.calls == 1);
    ASTIA_CHECK(ready.empty());
}

ASTIA_TEST(aio_deferred_ready_drops_closed_target_before_wakeup) {
    io::aio::ready_list ready;
    service_counter     counter;

    auto file = make_tracked(counter);

    ASTIA_CHECK(file);

    ready.note(file);

    file->close(0);

    file = {};

    ready.service();

    ASTIA_CHECK(counter.calls == 0);
    ASTIA_CHECK(ready.empty());
}

ASTIA_TEST(aio_deferred_ready_cancel_removes_record) {
    io::aio::ready_list ready;
    service_counter     counter;

    auto file = make_tracked(counter);

    ASTIA_CHECK(file);

    ready.note(file);
    ready.remove(file.get());

    ASTIA_CHECK(ready.empty());

    ready.service();

    ASTIA_CHECK(counter.calls == 0);
    ASTIA_CHECK(ready.empty());
}

ASTIA_TEST(aio_deferred_ready_prune_drops_released_target) {
    io::aio::ready_list ready;
    service_counter     counter;

    {
        auto file = make_tracked(counter);

        ASTIA_CHECK(file);

        ready.note(file);
    }

    ASTIA_CHECK(ready.size() == 1);

    ready.prune();

    ASTIA_CHECK(ready.empty());
}

ASTIA_TEST(aio_deferred_ready_cancel_keeps_other_records) {
    io::aio::ready_list ready;
    service_counter     first_counter;
    service_counter     second_counter;

    auto first  = make_tracked(first_counter);
    auto second = make_tracked(second_counter);

    ASTIA_CHECK(first);
    ASTIA_CHECK(second);

    ready.note(first);
    ready.note(second);
    ready.remove(first.get());

    ASTIA_CHECK(ready.size() == 1);

    ready.service();

    ASTIA_CHECK(first_counter.calls == 0);
    ASTIA_CHECK(second_counter.calls == 1);
    ASTIA_CHECK(ready.empty());
}
