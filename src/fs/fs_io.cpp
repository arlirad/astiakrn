#include <astia/arch/cpu.hpp>
#include <astia/fs.hpp>
#include <astia/mapping.hpp>

#include "../proc/proc.hpp"
#include "../sys/aio.hpp"

namespace astia::proc {
    // Host tests link fs_io.cpp without the scheduler.  The kernel provides
    // the strong definition; a weak reference lets those tests run with no
    // process context instead of failing to link.
    process* current_process() __attribute__((weak));
} // namespace astia::proc

namespace astia::fs {
    namespace {
        struct pending_operation {
            io::operation* operation = nullptr;
            file*          node      = nullptr;

            pending_operation() = default;

            pending_operation(io::operation* value, file* owner)
                : operation(value), node(owner) {}

            pending_operation(const pending_operation&)            = delete;
            pending_operation& operator=(const pending_operation&) = delete;

            void reset(io::operation* value, file* owner) {
                operation = value;
                node      = owner;
            }

            ~pending_operation() {
                if (operation == nullptr)
                    return;

                if (node != nullptr)
                    node->cancel(operation->request());

                operation->release_owner();
            }
        };

        void wake_file(void* context) {
            if (context != nullptr)
                sys::io_device_ready_context(static_cast<file*>(context));
        }

        bool buffer_bytes(span<const buffer> buffers, u64& total) {
            total = 0;

            for (usz i = 0; i < buffers.size(); ++i) {
                const buffer& entry = buffers[i];

                if (entry.length > static_cast<usz>(~u32{0}))
                    return false;

                if (total > ~u64{0} - entry.length)
                    return false;

                total += entry.length;
            }

            return true;
        }

        core::task<i64> submit_batch(file* node, span<const buffer_at> entries,
                                     io::direction direction, bool nonblock,
                                     core::cltoken token, const void* call_context,
                                     bool uncached);

        /// Pipelined form of submit_vector for nodes whose entries are
        /// independent (regular files and block devices): each window is
        /// handed to the batch engine, which hands the whole window to the
        /// device before awaiting, and the next window follows only when this
        /// one was served completely.
        core::task<i64> submit_pipelined(file* node, span<const buffer> buffers,
                                         u64 offset, io::direction direction,
                                         bool nonblock, core::cltoken token,
                                         const void* call_context, bool uncached) {
            constexpr usz window = 16;

            i64 total = 0;

            for (usz base = 0; base < buffers.size(); base += window) {
                const usz count =
                    buffers.size() - base < window ? buffers.size() - base : window;

                buffer_at entries[window];

                i64 requested = 0;
                u64 position  = offset + static_cast<u64>(total);

                // Every entry of the window is submitted before any is
                // served, so the offsets come from the requested lengths, not
                // from the served total.
                for (usz i = 0; i < count; ++i) {
                    entries[i] = {buffers[base + i].data, buffers[base + i].length,
                                  position, buffers[base + i].physical,
                                  buffers[base + i].has_physical_dma};
                    position += buffers[base + i].length;
                    requested += static_cast<i64>(buffers[base + i].length);
                }

                auto result = co_await submit_batch(
                    node, span<const buffer_at>(entries, count), direction, nonblock,
                    token, call_context, uncached);
                if (!result) {
                    if (total != 0)
                        co_return total;

                    co_return result.error;
                }

                total += result.value;

                if (result.value < requested)
                    break;
            }

            co_return total;
        }

        /// Build one device-facing request per buffer and submit it to the
        /// node.  A parked request is owned by the device-side pending queue;
        /// its completion resumes this coroutine when the device has data.
        core::task<i64> submit_vector(file* node, span<const buffer> buffers, u64 offset,
                                      io::direction direction, bool nonblock,
                                      core::cltoken token, const void* call_context,
                                      bool include_empty, bool uncached) {
            const file_mode mode = node->mode();

            // A regular file or block device has no stream ordering to
            // preserve, so a whole window can be in flight at once.  Streams
            // (pipes, sockets, ttys) keep the strictly sequential path below:
            // bytes consumed or written past a short entry would be lost or
            // duplicated when the caller retries.
            auto target = node->as_io_target();

            if (!include_empty && target &&
                (mode.is_regular() || mode.is_block_device())) {
                auto pipelined =
                    co_await submit_pipelined(node, buffers, offset, direction, nonblock,
                                              token, call_context, uncached);
                if (!pipelined)
                    co_return pipelined.error;

                co_return pipelined.value;
            }

            i64 total = 0;

            for (usz i = 0; i < buffers.size(); ++i) {
                const buffer& entry = buffers[i];

                if (entry.length == 0 && !include_empty)
                    continue;

                if (token.canceled()) {
                    if (total != 0)
                        co_return total;

                    co_return error_t::ecanceled;
                }

                if (node->pending().full()) {
                    if (total != 0)
                        co_return total;

                    co_return error_t::ebusy;
                }

                auto completion =
                    mm::uptr<core::completion<i64>>(new core::completion<i64>());
                if (!completion) {
                    if (total != 0)
                        co_return total;

                    co_return error_t::enomem;
                }

                auto* operation = new io::operation(
                    entry.data, static_cast<u32>(entry.length), offset + total, 0,
                    direction, static_cast<mm::uptr<core::completion<i64>>&&>(completion),
                    token);
                if (operation == nullptr) {
                    if (total != 0)
                        co_return total;

                    co_return error_t::enomem;
                }

                operation->heap_owned(true);

                pending_operation pending(operation, node);

                auto& request = operation->request();

                // request.owner is only consulted by terminals (foreground and
                // TOSTOP checks).  User-facing AIO read/write handlers call
                // this path once from their submitting context, before any
                // suspension, and the captured caller rides the parked request.
                // Later filesystem submissions from a resumed handler are
                // metadata I/O to non-terminal files, whose owner is unused.
                proc::process* caller =
                    &proc::current_process != nullptr ? proc::current_process() : nullptr;

                request.nonblock(nonblock);
                request.uncached(uncached);

                if (entry.has_physical_dma)
                    request.physical(entry.physical);

                request.call_context(call_context);
                request.wake_handler_set(wake_file, node);
                request.owner(caller == nullptr ? io::submitter{}
                                                : io::submitter{caller, caller->pid()});

                if (!request.park_device()) {
                    if (total != 0)
                        co_return total;

                    co_return error_t::eagain;
                }

                long submitted    = 0;
                bool parked_async = false;

                // Keep interrupts masked from the device acceptance until the
                // request is parked in its queue (or rejected/completed).  A
                // request accepted by the driver but not yet visible to the
                // queue is an orphan if this task is preempted here: another
                // context pumping the queue would only see the occupied device
                // slot and could spin without ever letting this task resume.
                {
                    arch::interrupt_guard gate;

                    if (!request.begin_device()) {
                        gate.unlock();

                        if (total != 0)
                            co_return total;

                        co_return error_t::eagain;
                    }

                    // Do not let a fresh request jump ahead of older work
                    // already parked on this target: on a single-slot device
                    // the new request can take the slot and then park behind
                    // the older one, stalling both.  Treat it as backpressure;
                    // it parks in ticket order and the readiness path drives
                    // it later.
                    const bool queued_behind_older = node->pending().has_older(request);

                    submitted = queued_behind_older ? -EBUSY : node->submit(request);

                    if ((submitted == 0 || queued_behind_older) && !request.complete()) {
                        request.end_device();

                        if (!node->pending().park(request)) {
                            request.acknowledge();
                            gate.unlock();

                            if (total != 0)
                                co_return total;

                            co_return error_t::ebusy;
                        }

                        parked_async = true;

                        gate.unlock();
                    }
                    else {
                        request.acknowledge();
                        request.end_device();
                        gate.unlock();
                    }
                }

                if (parked_async) {
                    // One service pass after parking: the ready list does not
                    // re-note pending work, so this cannot turn into polling,
                    // but a device whose completion races the park still gets
                    // its request re-driven.
                    sys::io_device_ready_context(node);

                    auto result = co_await *request.completion();

                    request.acknowledge();

                    if (!result) {
                        if (total != 0)
                            co_return total;

                        co_return result.error;
                    }

                    submitted = static_cast<long>(result.value);
                }

                if (submitted < 0) {
                    if (total != 0)
                        co_return total;

                    co_return error_from_errno(-submitted);
                }

                if (token.canceled()) {
                    if (total != 0)
                        co_return total;

                    co_return error_t::ecanceled;
                }

                total += submitted;

                if (submitted < static_cast<long>(entry.length))
                    break;
            }

            co_return total;
        }

        /// Scatter form of submit_vector.  A window of requests is submitted
        /// to the device before the first completion is awaited, so a device
        /// with queue depth services the window concurrently; the entries are
        /// then reaped in submission order, each completion holding its
        /// result until it is awaited.  Windows bound the number of parked
        /// requests and the bookkeeping on the coroutine frame.
        core::task<i64> submit_batch(file* node, span<const buffer_at> entries,
                                     io::direction direction, bool nonblock,
                                     core::cltoken token, const void* call_context,
                                     bool uncached) {
            constexpr usz window = 16;

            i64 total = 0;

            auto target = node->as_io_target();

            if (!target)
                co_return error_t::enosys;

            // See submit_vector: owner-scoped terminal checks only consume this
            // value for user-facing requests submitted before the first await.
            proc::process* caller =
                &proc::current_process != nullptr ? proc::current_process() : nullptr;

            for (usz base = 0; base < entries.size(); base += window) {
                const usz count =
                    entries.size() - base < window ? entries.size() - base : window;

                struct entry_state {
                    pending_operation pending{};
                    bool              parked    = false;
                    long              immediate = 0;
                };

                entry_state state[window]{};

                long submit_error = 0;
                usz  submitted    = 0;

                for (usz i = 0; i < count; ++i) {
                    const buffer_at& entry = entries[base + i];

                    if (entry.length == 0) {
                        ++submitted;

                        continue;
                    }

                    // A canceled token stops the run before another request
                    // reaches the device, exactly like the sequential engine.
                    if (token.canceled()) {
                        submit_error = -ECANCELED;

                        break;
                    }

                    if (target->pending().full()) {
                        submit_error = -EBUSY;

                        break;
                    }

                    auto completion =
                        mm::uptr<core::completion<i64>>(new core::completion<i64>());
                    if (!completion) {
                        submit_error = -ENOMEM;

                        break;
                    }

                    auto* operation = new io::operation(
                        entry.data, static_cast<u32>(entry.length), entry.offset, 0,
                        direction,
                        static_cast<mm::uptr<core::completion<i64>>&&>(completion),
                        token);
                    if (operation == nullptr) {
                        submit_error = -ENOMEM;

                        break;
                    }

                    operation->heap_owned(true);

                    state[i].pending.reset(operation, node);

                    auto& request = operation->request();

                    request.nonblock(nonblock);
                    request.uncached(uncached);

                    if (entry.has_physical_dma)
                        request.physical(entry.physical);

                    request.call_context(call_context);
                    request.wake_handler_set(wake_file, node);
                    request.owner(caller == nullptr
                                      ? io::submitter{}
                                      : io::submitter{caller, caller->pid()});

                    // Mask interrupts from device acceptance until the
                    // request is visible in the target queue, matching the
                    // single-request path: preemption in that window would
                    // orphan the driver's active slot outside the queue.
                    {
                        arch::interrupt_guard gate;

                        if (!request.park_device() || !request.begin_device()) {
                            gate.unlock();

                            submit_error = -EAGAIN;

                            break;
                        }

                        const long result = target->pending().has_older(request)
                                                ? -EBUSY
                                                : target->submit(request);

                        // 0 means accepted but not finished; -EBUSY means the
                        // device has no slot yet.  Both hand the request to
                        // the target's readiness path, which re-drives it in
                        // order.
                        if ((result == 0 || result == -EBUSY) && !request.complete()) {
                            request.end_device();

                            if (!target->pending().park(request)) {
                                request.acknowledge();
                                gate.unlock();

                                submit_error = -EBUSY;

                                break;
                            }

                            state[i].parked = true;

                            gate.unlock();

                            // Same single service pass as the request path.
                            sys::io_device_ready_context(node);
                        }
                        else {
                            request.acknowledge();
                            request.end_device();
                            gate.unlock();

                            if (result < 0) {
                                submit_error = result;

                                break;
                            }

                            state[i].immediate = result;
                        }
                    }

                    ++submitted;
                }

                // Reap everything this window parked before touching the
                // error: a parked request owns device state and its frame
                // must reach its completion.
                for (usz i = 0; i < submitted; ++i) {
                    if (!state[i].parked)
                        continue;

                    auto result =
                        co_await *state[i].pending.operation->request().completion();

                    state[i].pending.operation->request().acknowledge();

                    if (!result) {
                        if (submit_error == 0)
                            submit_error = static_cast<long>(error_errno(result.error));

                        state[i].immediate = static_cast<long>(error_errno(result.error));

                        continue;
                    }

                    state[i].immediate = static_cast<long>(result.value);
                }

                bool stopped = false;

                for (usz i = 0; i < submitted; ++i) {
                    const long value = state[i].immediate;
                    if (value < 0) {
                        if (submit_error == 0)
                            submit_error = value;

                        break;
                    }

                    // A cancellation observed after a request finished
                    // discards its result, as the sequential engine does.
                    if (token.canceled()) {
                        submit_error = -ECANCELED;

                        break;
                    }

                    total += value;

                    // A short entry ends the run: the caller retries from the
                    // returned count, and later entries may already have
                    // consumed or produced bytes that must not be counted.
                    if (value < static_cast<long>(entries[base + i].length)) {
                        stopped = true;

                        break;
                    }
                }

                if (submit_error != 0 || stopped) {
                    if (submit_error != 0 && total == 0)
                        co_return error_from_errno(-submit_error);

                    co_return total;
                }
            }

            co_return total;
        }
    } // namespace

    core::task<i64> submit_read_batch(file& node, span<const buffer_at> entries,
                                      core::cltoken token, bool nonblock,
                                      const void* call_context, bool uncached) {
        return submit_batch(&node, entries, io::direction::input, nonblock, token,
                            call_context, uncached);
    }

    core::task<i64> submit_write_batch(file& node, span<const buffer_at> entries,
                                       core::cltoken token, bool nonblock,
                                       const void* call_context, bool uncached) {
        return submit_batch(&node, entries, io::direction::output, nonblock, token,
                            call_context, uncached);
    }

    core::task<i64> file::submit_readv(span<const buffer> buffers, u64 offset,
                                       core::cltoken token, bool nonblock,
                                       bool include_empty, bool uncached) {
        return submit_vector(this, buffers, offset, io::direction::input, nonblock, token,
                             nullptr, include_empty, uncached);
    }

    core::task<i64> file::submit_writev(span<const buffer> buffers, u64 offset,
                                        core::cltoken token, bool nonblock,
                                        const void* call_context, bool include_empty,
                                        bool uncached) {
        return submit_vector(this, buffers, offset, io::direction::output, nonblock,
                             token, call_context, include_empty, uncached);
    }

    core::task<i64> open_file::readv(span<const buffer> buffers, u64 offset,
                                     core::cltoken token) {
        if (!_parent)
            co_return error_t::ebadf;

        if (!access_allows(io::direction::input))
            co_return error_t::ebadf;

        u64 sized = 0;

        if (!buffer_bytes(buffers, sized))
            co_return error_t::erange;

        if (sized == 0)
            co_return i64{0};

        auto contract = _parent->as_readable();
        if (!contract)
            co_return error_t::ebadf;

        const bool current = offset == offset_current;

        position_reservation reservation{};

        u64 actual = offset;

        if (current) {
            if (!reserve_position(sized, reservation))
                co_return error_t::erange;

            actual = reservation.base;
        }

        const bool nonblock =
            (_flags & static_cast<u32>(open_file_status_flags::nonblock)) != 0;

        auto result = co_await contract->readv(buffers, actual, token, nonblock);

        if (current)
            commit_position(reservation, result ? result.value : 0);

        if (!result)
            co_return result.error;

        co_return result.value;
    }

    core::task<i64> open_file::writev(span<const buffer> buffers, u64 offset,
                                      core::cltoken token, u64 file_size_limit) {
        if (!_parent)
            co_return error_t::ebadf;

        if (!access_allows(io::direction::output))
            co_return error_t::ebadf;

        u64 sized = 0;

        if (!buffer_bytes(buffers, sized))
            co_return error_t::erange;

        if (sized == 0)
            co_return i64{0};

        const bool current = offset == offset_current;
        const bool append =
            (_flags & static_cast<u32>(open_file_status_flags::append)) != 0;

        position_reservation reservation{};

        u64 actual = offset;

        auto contract = _parent->as_writable();
        if (!contract)
            co_return error_t::ebadf;

        if (append) {
            const long reserved = reserve_append(static_cast<u32>(sized), &actual);
            if (reserved < 0)
                co_return error_from_errno(-reserved);
        }
        else if (current) {
            if (!reserve_position(sized, reservation))
                co_return error_t::erange;

            actual = reservation.base;
        }

        if (sized > file_size_limit || actual > file_size_limit - sized) {
            if (append)
                commit_append(actual, 0);
            else if (current)
                commit_position(reservation, 0);

            co_return error_t::efbig;
        }

        const bool nonblock =
            (_flags & static_cast<u32>(open_file_status_flags::nonblock)) != 0;

        auto result = co_await contract->writev(buffers, actual, token, nonblock);

        if (append) {
            commit_append(actual, result ? result.value : 0);

            if (result && result.value > 0)
                publish_position(actual + static_cast<u64>(result.value));
        }
        else if (current) {
            commit_position(reservation, result ? result.value : 0);
        }

        if (!result)
            co_return result.error;

        co_return result.value;
    }

    core::task<i64> open_file::read(span<u8> bytes, u64 offset, core::cltoken token) {
        if (bytes.size() > static_cast<usz>(~u32{0}))
            co_return error_t::erange;

        fs::buffer entry{bytes.data(), bytes.size()};
        auto result = co_await readv(span<const fs::buffer>(&entry, 1), offset, token);
        if (!result)
            co_return result.error;

        co_return result.value;
    }

    core::task<i64> open_file::write(span<const u8> bytes, u64 offset,
                                     core::cltoken token) {
        if (bytes.size() > static_cast<usz>(~u32{0}))
            co_return error_t::erange;

        fs::buffer entry{const_cast<u8*>(bytes.data()), bytes.size()};
        auto result = co_await writev(span<const fs::buffer>(&entry, 1), offset, token);
        if (!result)
            co_return result.error;

        co_return result.value;
    }

    core::task<i64> open_file::read_exact(span<u8> bytes, u64 offset,
                                          core::cltoken token) {
        auto result = co_await read(bytes, offset, token);
        if (!result)
            co_return result.error;

        if (result.value != static_cast<i64>(bytes.size()))
            co_return error_t::eio;

        co_return result.value;
    }
} // namespace astia::fs
