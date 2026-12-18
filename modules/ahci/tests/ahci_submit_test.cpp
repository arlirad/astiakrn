#include <astia/core/completion.hpp>

#include "../ahci.cpp"
#include "ahci_submit_support.hpp"

#include <cassert>

class fake_block final : public ahci_block {
    public:
    fake_block() : ahci_block({}, 1024, 512) {}

    using ahci_block::submit;

    long     read_result  = 512;
    long     write_result = 512;
    unsigned reads        = 0;
    unsigned writes       = 0;

    protected:
    long read_blocks(void*, astia::u32, astia::u64) override {
        ++reads;

        return read_result;
    }

    long write_blocks(const void*, astia::u32, astia::u64) override {
        ++writes;

        return write_result;
    }
};

namespace {
    using completion_type = astia::core::completion<astia::i64>;

    completion_type* attach(astia::io::request& request) {
        auto* completion = new completion_type;

        request.completion(astia::mm::uptr<completion_type>(completion));

        return completion;
    }
} // namespace

int main() {
    // a + f: a successful uncached read completes the request flag but never
    // signals the completion object; the queue rule signals it exactly once.
    {
        fake_block               block;
        astia::u8                buffer[512]{};
        astia::io::request       request(buffer, sizeof buffer, 0, 0,
                                         astia::io::direction::input);
        completion_type*         completion = attach(request);
        completion_type::awaiter awaiter(completion);

        request.uncached(true);

        assert(!awaiter.await_ready());

        const long result = block.submit(request);

        assert(result == 512);
        assert(request.complete());
        assert(block.reads == 1);
        assert(block.writes == 0);
        assert(!awaiter.await_ready());

        if (result == 0 && !request.complete())
            assert(request.park_device());
        else
            assert(completion->complete(result));

        assert(awaiter.await_ready());
    }

    // b: a zero result still completes the request flag through the override.
    {
        fake_block               block;
        astia::u8                buffer[512]{};
        astia::io::request       request(buffer, sizeof buffer, 0, 0,
                                         astia::io::direction::input);
        completion_type*         completion = attach(request);
        completion_type::awaiter awaiter(completion);

        block.read_result = 0;

        request.uncached(true);

        const long result = block.submit(request);

        assert(result == 0);
        assert(request.complete());
        assert(block.reads == 1);
        assert(!awaiter.await_ready());
    }

    // c: a failed transfer leaves the request incomplete for the queue.
    {
        fake_block               block;
        astia::u8                buffer[512]{};
        astia::io::request       request(buffer, sizeof buffer, 0, 0,
                                         astia::io::direction::input);
        completion_type*         completion = attach(request);
        completion_type::awaiter awaiter(completion);

        block.read_result = -EIO;

        request.uncached(true);

        const long result = block.submit(request);

        assert(result == -EIO);
        assert(!request.complete());
        assert(!awaiter.await_ready());

        // The queue is the only completer: it delivers the error exactly once.
        assert(completion->fail(astia::error_t::eio));
        assert(awaiter.await_ready());
    }

    // d: the uncached write path uses write_blocks, not read_blocks.
    {
        fake_block               block;
        astia::u8                buffer[512]{};
        astia::io::request       request(buffer, sizeof buffer, 0, 0,
                                         astia::io::direction::output);
        completion_type*         completion = attach(request);
        completion_type::awaiter awaiter(completion);

        block.write_result = 512;

        request.uncached(true);

        const long result = block.submit(request);

        assert(result == 512);
        assert(request.complete());
        assert(block.writes == 1);
        assert(block.reads == 0);
        assert(!awaiter.await_ready());
    }

    // e: a cached request delegates to blkdev::submit and never reaches the
    // raw block transfer.
    {
        fake_block         block;
        astia::io::request request(nullptr, 0, 0, 0, astia::io::direction::input);

        const unsigned     before = ahci_test::blk_submits;

        const long result = block.submit(request);

        assert(result == 0);
        assert(ahci_test::blk_submits == before + 1);
        assert(block.reads == 0);
        assert(block.writes == 0);
    }

    return 0;
}
