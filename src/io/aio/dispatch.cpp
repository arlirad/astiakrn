#include "dispatch.hpp"

#include <astia/api/errno.h>
#include <astia/api/termios.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/platform.hpp>
#include <astia/fs/socket.hpp>
#include <astia/io.hpp>
#include <astia/log.hpp>
#include <astia/memory.hpp>
#include <astia/mm/iovec.hpp>
#include <astia/mm/share.hpp>

#include "../../fs/mapping.hpp"
#include "../../ipc/unix_socket.hpp"
#include "../../proc/mapping.hpp"
#include "../../proc/proc.hpp"
#include "../../proc/search_permission.hpp"
#include "memory.hpp"
#include "registry.hpp"
#include "runner.hpp"

void* operator new(astia::usz size, void* where) noexcept;

namespace astia::io::aio::dispatch {
    using namespace ring;

    namespace detail {
        u64 next_request_generation = 1;

        u64 issue_request_generation() {
            const u64 result = next_request_generation;

            next_request_generation =
                next_request_generation == ~u64{0} ? 1 : next_request_generation + 1;

            return result;
        }

        void wake_request(void* context) {
            if (context != nullptr)
                io_device_ready_context(static_cast<io_device*>(context));
        }

        /// A read fills the caller's range and a write drains it, so the two
        /// directions need different page permissions: an `input` buffer is a
        /// destination and must be writable, an `output` buffer only has to be
        /// readable.  A read-only mapping that merely translate()s is not a
        /// legal place to put bytes.
        bool user_buffer_ok_for(proc::process* owner, span<u8> range,
                                ::astia::io::direction direction) {
            if (direction == ::astia::io::direction::input)
                return memory::user_span_writable_ok_for(owner, range);

            return memory::user_span_ok_for(owner, range);
        }

        long search_check(proc::process* current, const char* path, bool include_final) {
            if (current == nullptr)
                return -ESRCH;

            char root[fs::path_max]{};

            const i64 root_rc = current->copy_root(root, sizeof root);

            if (root_rc < 0)
                return static_cast<long>(root_rc);

            const proc::process_search_permission search(*current);

            return fs::check_search(root, path, &search, include_final);
        }

        long resolve_at_sync(proc::process* current, i32 raw_dirfd, const char* path,
                             char* out, usz capacity, bool follow_final) {
            if (current == nullptr)
                return -ESRCH;

            long rc;

            // The legacy path-only libc wrappers encode no directory fd as
            // -1; treat it like AT_FDCWD just as the explicit *at wrappers
            // do for AT_FDCWD.
            if (raw_dirfd == AT_FDCWD || raw_dirfd == -1) {
                rc = current->resolve_path_at_sync(
                    fd_t{AT_FDCWD}, path, span<char>(out, capacity), follow_final);
            }
            else {
                auto dirfd = mapper<fd_t>::from(raw_dirfd);

                if (!dirfd.has_value)
                    return -EBADF;

                rc = current->resolve_path_at_sync(
                    dirfd.value, path, span<char>(out, capacity), follow_final);
            }

            if (rc < 0)
                return rc;

            return search_check(current, out, false);
        }

        long resolve_path_for(proc::process* current, const char* path, char* out,
                              usz capacity, bool follow_final) {
            if (current == nullptr)
                return -ESRCH;

            const i64 resolve_rc =
                current->resolve_path_sync(path, span<char>(out, capacity), follow_final);
            if (resolve_rc < 0)
                return static_cast<long>(resolve_rc);

            return search_check(current, out, false);
        }

        bool credential_allows(proc::process* current, const fs::file_mode& mode,
                               uid_t uid, gid_t gid, fs::permission_bits want) {
            // Root bypasses directory search and access checks, matching the
            // process_search_permission policy: no execute bit is required.
            if (current->euid() == 0)
                return true;

            return current->can_access(mode, uid, gid, want);
        }

        bool credential_allows(proc::process* current, const fs::file_mode& mode,
                               const char* path, fs::permission_bits want) {
            return credential_allows(current, mode, fs::node_uid(path),
                                     fs::node_gid(path), want);
        }

        bool parent_directory(const char* path, char* parent) {
            u32 n = 0;

            while (path[n]) {
                ++n;
            }

            if (n >= fs::path_max)
                return false;

            while (n > 1 && path[n - 1] != '/') {
                --n;
            }

            const u32 end = n > 1 ? n - 1 : 1;

            for (u32 i = 0; i < end; ++i) {
                parent[i] = path[i];
            }

            parent[end] = '\0';

            return true;
        }

        bool parent_allows_sync(proc::process* current, const char* path,
                                fs::permission_bits want) {
            if (current == nullptr || path == nullptr)
                return false;

            char parent[fs::path_max]{};

            if (!parent_directory(path, parent))
                return false;

            const fs::file_mode mode = fs::node_mode(parent);

            if (!mode.is_directory())
                return false;

            return credential_allows(current, mode, parent, want);
        }

        bool parent_writable_sync(proc::process* current, const char* path) {
            return parent_allows_sync(current, path, fs::permission_bits::write) &&
                   parent_allows_sync(current, path, fs::permission_bits::execute);
        }

        bool parent_searchable_sync(proc::process* current, const char* path) {
            return parent_allows_sync(current, path, fs::permission_bits::execute);
        }

        /// Apply the sticky-directory ("save text") removal rule to one
        /// directory entry.  A root, directory-owner or entry-owner caller may
        /// remove or replace the entry; anyone else is refused.  A non-sticky
        /// parent, or a parent whose mode is unavailable, defers to the
        /// filesystem.
        bool sticky_directory_allows_sync(proc::process* current, const char* path) {
            if (current == nullptr || path == nullptr)
                return false;

            char parent[fs::path_max]{};

            if (!parent_directory(path, parent))
                return false;

            const fs::file_mode directory = fs::node_mode(parent);

            if (!directory.is_directory() || !directory.is_sticky())
                return true;

            if (current->euid() == 0)
                return true;

            if (current->euid() == static_cast<u32>(fs::node_uid(parent)))
                return true;

            const fs::file_mode entry = fs::node_mode(path);

            // A missing destination has no owner to protect; the filesystem
            // reports ENOENT where the entry was meant to be removed.
            if (!entry.exists())
                return true;

            return current->euid() == static_cast<u32>(fs::node_uid(path));
        }

        bool node_allows_sync(proc::process* current, const char* path,
                              fs::permission_bits want) {
            if (current == nullptr || path == nullptr)
                return false;

            const fs::file_mode mode = fs::node_mode(path);

            // A missing node has no credentials to check; leave ENOENT to the
            // layer that owns the operation.
            if (!mode.exists())
                return true;

            return credential_allows(current, mode, path, want);
        }

        bool directory_listable_sync(proc::process* current, const char* path) {
            if (current == nullptr || path == nullptr)
                return false;

            const fs::file_mode mode = fs::node_mode(path);

            // Missing and non-directory targets are reported by the VFS so the
            // handler does not turn ENOENT or ENOTDIR into EACCES.
            if (!mode.exists() || !mode.is_directory())
                return true;

            return node_allows_sync(current, path, fs::permission_bits::read) &&
                   node_allows_sync(current, path, fs::permission_bits::execute);
        }

        bool owner_or_writable_sync(proc::process* current, const char* path) {
            if (current == nullptr || path == nullptr)
                return false;

            const fs::file_mode mode = fs::node_mode(path);

            if (!mode.exists())
                return true;

            if (current->euid() == static_cast<u32>(fs::node_uid(path)))
                return true;

            return current->can_access(mode, fs::node_uid(path), fs::node_gid(path),
                                       fs::permission_bits::write);
        }

        core::task<bool> node_allows(proc::process* current, const char* path,
                                     fs::permission_bits want) {
            if (current == nullptr || path == nullptr)
                co_return false;

            fs::node_metadata info{};

            auto result = co_await fs::node_info(path, info);

            // A missing node has no credentials to check; leave ENOENT to the
            // layer that owns the operation.
            if (!result || result.value < 0)
                co_return true;

            co_return credential_allows(current, info.mode, info.uid, info.gid, want);
        }

        core::task<bool> parent_allows(proc::process* current, const char* path,
                                       fs::permission_bits want) {
            if (current == nullptr || path == nullptr)
                co_return false;

            char parent[fs::path_max]{};

            if (!parent_directory(path, parent))
                co_return false;

            fs::node_metadata info{};

            auto result = co_await fs::node_info(parent, info);

            if (!result || result.value < 0 || !info.mode.is_directory())
                co_return false;

            co_return credential_allows(current, info.mode, info.uid, info.gid, want);
        }

        core::task<bool> parent_writable(proc::process* current, const char* path) {
            auto write =
                co_await parent_allows(current, path, fs::permission_bits::write);

            if (!write || !write.value)
                co_return false;

            auto execute =
                co_await parent_allows(current, path, fs::permission_bits::execute);

            co_return execute&& execute.value;
        }

        core::task<bool> parent_searchable(proc::process* current, const char* path) {
            auto execute =
                co_await parent_allows(current, path, fs::permission_bits::execute);

            co_return execute&& execute.value;
        }

        core::task<bool> sticky_directory_allows(proc::process* current,
                                                 const char*    path) {
            if (current == nullptr || path == nullptr)
                co_return false;

            char parent[fs::path_max]{};

            if (!parent_directory(path, parent))
                co_return false;

            fs::node_metadata directory{};

            auto directory_result = co_await fs::node_info(parent, directory);

            if (!directory_result || directory_result.value < 0 ||
                !directory.mode.is_sticky())
                co_return true;

            if (current->euid() == 0)
                co_return true;

            if (current->euid() == static_cast<u32>(directory.uid))
                co_return true;

            fs::node_metadata entry{};

            auto entry_result = co_await fs::node_info(path, entry);

            // A missing destination has no owner to protect; the filesystem
            // reports ENOENT where the entry was meant to be removed.
            if (!entry_result || entry_result.value < 0)
                co_return true;

            co_return current->euid() == static_cast<u32>(entry.uid);
        }

        core::task<bool> directory_listable(proc::process* current, const char* path) {
            if (current == nullptr || path == nullptr)
                co_return false;

            fs::node_metadata info{};

            auto result = co_await fs::node_info(path, info);

            // Missing and non-directory targets are reported by the VFS so the
            // handler does not turn ENOENT or ENOTDIR into EACCES.
            if (!result || result.value < 0 || !info.mode.is_directory())
                co_return true;

            auto readable =
                co_await node_allows(current, path, fs::permission_bits::read);

            if (!readable || !readable.value)
                co_return false;

            auto searchable =
                co_await node_allows(current, path, fs::permission_bits::execute);

            co_return searchable&& searchable.value;
        }

        core::task<bool> owner_or_writable(proc::process* current, const char* path) {
            if (current == nullptr || path == nullptr)
                co_return false;

            fs::node_metadata info{};

            auto result = co_await fs::node_info(path, info);

            if (!result || result.value < 0)
                co_return true;

            if (current->euid() == static_cast<u32>(info.uid))
                co_return true;

            co_return credential_allows(current, info.mode, info.uid, info.gid,
                                        fs::permission_bits::write);
        }

        constexpr usz max_operation_bytes = ASTIA_AIO_MAX_OPERATION_BYTES;

        u64 poll_now_ns() {
            const u64 hz = arch::timer_hz();
            if (hz == 0)
                return 0;

            const u64 ticks    = arch::timer_ticks();
            const u64 seconds  = ticks / hz;
            const u64 fraction = (ticks % hz) * nanoseconds_per_second / hz;

            if (seconds > UINT64_MAX / nanoseconds_per_second)
                return UINT64_MAX;

            const u64 whole = seconds * nanoseconds_per_second;

            return whole > UINT64_MAX - fraction ? UINT64_MAX : whole + fraction;
        }

        void arm_request_timeout(ring_slot* slot, parked_op& op) {
            op.operation->request().timeout_expired(false);
            op.operation->request().poll_wakeup(false);

            if (!op.operation->request().timeout_set() ||
                op.operation->request().timeout_ns() == 0) {
                op.timed = false;
            }
            else {
                const u64 now = poll_now_ns();

                op.timed = true;
                op.timeout_deadline =
                    UINT64_MAX - now < op.operation->request().timeout_ns()
                        ? UINT64_MAX
                        : now + op.operation->request().timeout_ns();
            }

            if (!op.operation->request().poll_interval_set() ||
                op.operation->request().poll_interval_ns() == 0) {
                op.poll_timed = false;
            }
            else {
                const u64 now = poll_now_ns();

                op.poll_timed = true;
                op.poll_deadline =
                    UINT64_MAX - now < op.operation->request().poll_interval_ns()
                        ? UINT64_MAX
                        : now + op.operation->request().poll_interval_ns();
            }

            if (slot != nullptr) {
                const u32 park_index = static_cast<u32>(&op - slot->park);

                if (op.sleeping || op.timed || op.poll_timed)
                    ring::note_armed(*slot, park_index);
                else
                    ring::clear_armed(*slot, park_index);
            }
        }

        void complete_control(proc::process* owner, astia_rings* ring, parked_op& op,
                              i32 result) {
            if (op.type != parked_op::kind::operation || op.operation == nullptr)
                return;

            if (op.done || op.pending_cqe)
                return;

            if (result == -EINTR && op.sleeping && !op.sleep_absolute &&
                op.sleep_remaining_user != 0) {
                const u64 now = poll_now_ns();
                const u64 remaining =
                    now >= op.sleep_deadline ? 0 : op.sleep_deadline - now;

                if (!memory::copy_out_for(
                        owner, span<u8>::bytes(op.sleep_remaining_user, sizeof remaining),
                        &remaining))
                    result = -EFAULT;
            }

            if (op.operation->request().completion() != nullptr) {
                if (result < 0)
                    op.operation->request().completion()->fail_deferred(
                        error_from_errno(-result));
                else
                    op.operation->request().completion()->complete_deferred(
                        static_cast<i64>(result));

                op.done = true;
            }
            else if (!cq_post(ring, op.operation->request().user_data(),
                              static_cast<i32>(result))) {
                op.pending_cqe       = true;
                op.pending_user_data = op.operation->request().user_data();
                op.pending_result    = static_cast<i32>(result);
            }
            else {
                op.done = true;
            }
        }

        mm::shptr<fs::open_file> file_for(proc::process* current, i32 fd) {
            auto mapped = mapper<fd_t>::from(fd);

            if (!mapped.has_value)
                return {};

            return current == nullptr ? mm::shptr<fs::open_file>{}
                                      : current->descriptor(mapped.value);
        }

        mm::shptr<fs::open_file> file_for(i32 fd) {
            return file_for(proc::current_process(), fd);
        }

        /// What one pump() did with an operation.  The two cannot share a
        /// return value: an operation that completes without moving anything
        /// (a read at end of file) carries exactly the 0 that parking uses.
        enum class io_outcome : u8 {
            parked,    ///< the node will be resumed; the operation stays in flight
            completed, ///< over, one way or another; `result` says how
        };

        /// Drive one operation through the device, one contiguous stretch at a
        /// time.  The device contract is untouched — submit() still means
        /// "> 0 moved, 0 not ready, < 0 error" and still receives one buffer —
        /// but the engine may call it once per entry, so an operation that
        /// spans several entries never forces a device to learn a cursor.
        /// A 0 that is not a park is a node finishing with nothing to move
        /// (see ::astia::io::request::complete); `result` is the operation's answer
        /// once it completes — bytes moved, or -errno — and is untouched
        /// while it is parked.
        ///
        /// `op.operation->request()` must describe the stretch about to be submitted. The
        /// resume path hands it the request the device parked on, which is why
        /// nothing here rebuilds a request before its first submit: rebuilding
        /// would wipe the device_state the parked device left behind.
        io_outcome pump(parked_op& op, long& result) {
            while (true) {
                const usz ask = static_cast<usz>(op.operation->request().length());
                long      n   = 0;

                if (op.operation->request().cancellation_requested()) {
                    // The request may have been parked in the file's own
                    // table; release that entry now so cancellation is the
                    // end of its flight even if no submit() re-drive follows.
                    if (op.handle)
                        op.handle->cancel(op.operation->request());

                    result = -ECANCELED;

                    return io_outcome::completed;
                }

                if (!op.operation->request().begin_device()) {
                    result = -ECANCELED;

                    return io_outcome::completed;
                }

                n = op.handle->submit(op.operation->request());

                if (op.control) {
                    if (n == 0 && !op.operation->request().complete()) {
                        op.operation->request().end_device();

                        return io_outcome::parked;
                    }

                    result = n;

                    op.operation->request().acknowledge();
                    op.operation->request().end_device();

                    return io_outcome::completed;
                }

                if (n == 0 && !op.operation->request().complete()) {
                    op.operation->request().end_device();

                    return io_outcome::parked; // a resume picks this request up
                }

                if (n < 0) {
                    // A stretch that already moved bytes is reported as the
                    // short operation it is; an error would throw them away.
                    result = op.moved != 0 ? static_cast<long>(op.moved) : n;

                    op.operation->request().acknowledge();
                    op.operation->request().end_device();

                    return io_outcome::completed;
                }

                const usz consumed = op.entries.advance(static_cast<usz>(n));

                op.moved += consumed;

                if (n == 0 || consumed < ask || op.entries.done()) {
                    // Short, the way a single read() is short, the entries are
                    // spent, or the node had nothing left to give (end of
                    // file): either way the caller's operation is over.  The
                    // n == 0 arm is what stops a completed nothing from being
                    // read as a stretched entry and asked for again.
                    result = static_cast<long>(op.moved);

                    op.operation->request().acknowledge();
                    op.operation->request().end_device();

                    return io_outcome::completed;
                }

                // On to the next entry.  The file layer resolved the caller's
                // `offset_current` on the first submit and wrote the concrete
                // position back into the request, so continuing from the
                // request's own offset is what keeps a resume on the byte the
                // caller asked for.
                op.operation->request().offset(op.operation->request().offset() +
                                               consumed);

                const bool updates_position = op.operation->request().updates_position();
                const bool append_reserved  = op.operation->request().append_reserved();
                const bool has_append_length =
                    op.operation->request().has_append_length();
                const u32 append_length = op.operation->request().append_length();

                op.operation->request().end_device();
                op.operation->request().stretch(op.entries.window(),
                                                static_cast<u32>(op.entries.chunk()),
                                                op.operation->request().offset());
                op.operation->request().wake_handler_set(wake_request,
                                                         op.handle->parent().get());
                op.operation->request().updates_position(updates_position);

                if (has_append_length)
                    op.operation->request().append_length(append_length);

                op.operation->request().append_reserved(append_reserved);
            }
        }

        void resume_parked(proc::process* owner, astia_rings* ring, parked_op& op,
                           ring_slot* slot);

        bool publish_pending(astia_rings* ring, parked_op& op) {
            if (!op.pending_cqe)
                return true;

            // `done` and `pending_cqe` are mutually exclusive: a finished
            // operation has already published its completion, so a queued
            // record left on the slot is stale and must never be posted.
            if (op.done) {
                op.pending_cqe = false;

                return true;
            }

            if (op.token.canceled())
                op.pending_result = -ECANCELED;

            if (!cq_post(ring, op.pending_user_data, op.pending_result))
                return false;

            op.pending_cqe = false;
            op.done        = true;

            return true;
        }

        /// A reserved park slot always has an outcome: a live operation that
        /// will complete it, or a completion-only entry (`oom_completion`)
        /// whose error is retried against the CQ on the next ring pass.  With
        /// no operation to run, the entry must be marked completion-only
        /// before it is parked so readiness, cancellation, and timer matching
        /// never consult a null operation.
        bool settle_without_operation(astia_rings* ring, parked_op& op, u64 user_data,
                                      i32 result) {
            op.type = parked_op::kind::oom_completion;

            if (cq_post(ring, user_data, result)) {
                op.done = true;

                return true;
            }

            op.pending_cqe       = true;
            op.pending_user_data = user_data;
            op.pending_result    = result;

            return false;
        }

        void retry_pending(ring_slot& slot, astia_rings* ring) {
            for (u32 i = 0; i < kernel_ring_max_entries; ++i) {
                auto& pending = slot.pending_detached[i];

                // A used entry without `ready` still belongs to an operation
                // that has not produced its result yet.
                if (!pending.used || !pending.ready)
                    continue;

                if (!cq_post(ring, pending.user_data, pending.result))
                    break;

                pending = {};
            }

            for (u32 i = 0; i < parked_operation_slots; ++i) {
                parked_op& op = slot.park[i];

                if (op.used && op.pending_cqe && !op.done && !publish_pending(ring, op))
                    break;
            }
        }

        /// Start one operation through the device's submit() seam.  The park
        /// slot is taken up front so the request sits at its final address
        /// before the device ever sees it: handing a device a stack-local
        /// request would leave it holding a dangling pointer the instant it
        /// parked.  `entries` is the operation's whole buffer list — one range
        /// for READ/WRITE, up to max_segments of them for READV/WRITEV — and
        /// every entry is pinned for the flight.  Returns whether the SQE was
        /// consumed.
        bool submit_request(ring_slot& slot, astia_rings* ring, const astia_sqe& s,
                            const mm::shptr<fs::open_file>& handle,
                            const span<u8>* entries, u32 count,
                            ::astia::io::direction direction, bool control = false,
                            bool socket_accept = false, core::cltoken token = {}) {
            if (token.canceled())
                return cq_post(ring, s.user_data, -ECANCELED);

            parked_op* p = nullptr;

            u32 park_index = 0;

            for (u32 i = 0; i < parked_operation_slots; ++i) {
                if (!slot.park[i].used) {
                    p          = &slot.park[i];
                    park_index = i;

                    break;
                }
            }

            if (p == nullptr) {
                // Every slot is in flight.  Fail this op rather than stall
                // the ring — same answer the pre-seam overflow gave.
                return cq_post(ring, s.user_data, -EBUSY);
            }

            p->used                  = true;
            p->type                  = parked_op::kind::operation;
            p->done                  = false;
            p->resuming              = false;
            p->fd                    = s.fd;
            p->handle                = handle;
            p->moved                 = 0;
            p->control               = control;
            p->signal_interruptible  = false;
            p->socket_accept         = socket_accept;
            p->accept_address        = s.op == OP_ACCEPT;
            p->accept_address_user   = p->accept_address ? s.address : 0;
            p->readiness             = false;
            p->poll_events           = 0;
            p->pending_cqe           = false;
            p->pending_user_data     = 0;
            p->pending_result        = 0;
            p->recvfrom_address      = s.op == OP_RECVFROM;
            p->recvfrom_address_user = p->recvfrom_address ? s.offset : 0;
            p->socket_sendmsg        = s.op == OP_SENDMSG;
            p->recvmsg               = s.op == OP_RECVMSG;
            p->recvmsg_user          = p->recvmsg ? s.offset : 0;
            // The runner state behind this token is released as soon as the
            // operation parks; the parked op outlives it.
            p->token_source = runner::retain_source(slot, token);
            p->token        = token;

            // Snapshot every entry for as long as this operation lasts.  From
            // here the device is handed kernel windows and never the user
            // pointers again, so a concurrent munmap — or a CoW split of a
            // buffer the operation is filling — cannot move or free what the
            // device is working on.
            for (u32 i = 0; i < count; ++i) {
                const long pinned =
                    memory::pin_user_span_for(slot.owner.get(), entries[i], direction,
                                              p->entries, slot.kernel_buffers);
                if (pinned < 0) {
                    // A failed submission keeps nothing: release whatever the
                    // earlier entries had already taken, so a refused readv()
                    // does not leave a partial pin behind.
                    // Leave the resources in the slot until task context
                    // reaps it below; pin/file release must not run under the
                    // ring lock, even for a rejected submission.  Pinning runs
                    // before the operation exists, so the reserved slot is
                    // settled as completion-only.
                    (void) settle_without_operation(ring, *p, s.user_data,
                                                    static_cast<i32>(pinned));

                    return true;
                }
            }

            // Hand the device the first stretch.  The entry's window already
            // folds in the caller's byte offset inside the first page, so the
            // device works on the range the SQE named rather than on the page
            // it happens to sit on.
            core::clsource* cancel_parent = slot.owner ? &slot.owner->cancellation_root()
                                                       : &core::unrestricted_source;

            p->cancel = mm::uptr<core::clsource>(new core::clsource(*cancel_parent));

            const core::cltoken cancel_token =
                p->cancel ? p->cancel->token() : core::cltoken{};

            p->operation = new ::astia::io::operation(
                p->entries.window(), static_cast<u32>(p->entries.chunk()), s.offset,
                s.user_data, direction, {}, cancel_token);

            if (p->operation == nullptr) {
                (void) settle_without_operation(ring, *p, s.user_data, -ENOMEM);

                return true;
            }

            p->operation->heap_owned(true);

            p->operation->request().owner(
                slot.owner ? submitter{slot.owner.get(), slot.owner->pid()}
                           : submitter{});

            if (!p->operation->request().park_device()) {
                (void) settle_without_operation(ring, *p, s.user_data, -EAGAIN);

                return true;
            }

            p->generation = issue_request_generation();

            p->operation->request().generation(p->generation);
            p->operation->request().wake_handler_set(wake_request,
                                                     p->handle->parent().get());
            p->operation->request().append_length(static_cast<u32>(p->entries.bytes()));
            p->operation->request().updates_position(
                (s.op_flags & ASTIA_AIO_POSITIONED) == 0);

            // Capture before submit(): if readiness is reported while the
            // device is testing the request, publication below must notice it.
            const u64 generation = ready_generation();
            long      result     = 0;

            const auto outcome = pump(*p, result);

            if (outcome == io_outcome::parked) {
                arm_request_timeout(&slot, *p);
                publish_waiter_hint(slot, park_index, p->handle->parent().get());

                if (ready_generation() != generation)
                    p->device_ready = true;

                return true; // parked: a device resume completes it
            }

            if (p->handle)
                p->handle->commit_append(p->operation->request(),
                                         static_cast<long>(p->moved));

            if (p->token.canceled())
                result = -ECANCELED;

            // Satisfied inline.  The operation has already happened, so a
            // full CQ loses the completion rather than replaying it — the
            // CQ is sized to twice the SQ, so a wait is a bug, not a signal.
            if (p->operation->request().completion() != nullptr) {
                if (result < 0)
                    p->operation->request().completion()->fail_deferred(
                        error_from_errno(-result));
                else
                    p->operation->request().completion()->complete_deferred(
                        static_cast<i64>(result));
            }
            else if (!cq_post(ring, s.user_data, static_cast<i32>(result))) {
                p->pending_cqe       = true;
                p->pending_user_data = s.user_data;
                p->pending_result    = static_cast<i32>(result);

                return true;
            }

            // Reap after the ring lock is released; this operation uses the
            // same park storage so its pins and open-file reference follow
            // the parked cleanup rule too.
            p->done = true;

            return true;
        }

        /// Re-submit a parked operation: the device picks its continuation
        /// up from request.stage(), and a stretch that finishes hands the
        /// operation on to the next entry.  A device that is still not ready
        /// returns 0 and stays parked.
        void resume_parked(proc::process* owner, astia_rings* ring, parked_op& op,
                           ring_slot* slot) {
            (void) owner;
            // Cancellation posts the target CQE and marks the operation done,
            // but the readiness nudge that was already in flight may still
            // reach this slot before task context reaps it.  Never post a
            // second completion for a canceled operation.

            if (op.resuming || op.done)
                return;

            op.resuming = true;

            if (op.pending_cqe) {
                (void) publish_pending(ring, op);

                op.resuming = false;

                return;
            }

            if (op.operation == nullptr) {
                op.resuming = false;

                return;
            }

            if (op.readiness) {
                const u32 ready = op.handle ? op.handle->poll(op.poll_events)
                                            : static_cast<u32>(POLLNVAL);
                if (ready == 0) {
                    op.resuming = false;

                    return;
                }

                const i32 result =
                    op.token.canceled() ? -ECANCELED : static_cast<i32>(ready);

                if (op.operation->request().completion() != nullptr) {
                    op.operation->request().completion()->complete_deferred(
                        static_cast<i64>(result));

                    op.done = true;
                }
                else if (!cq_post(ring, op.operation->request().user_data(), result)) {
                    op.pending_cqe       = true;
                    op.pending_user_data = op.operation->request().user_data();
                    op.pending_result    = result;
                }
                else {
                    op.done = true;
                }

                op.resuming = false;

                return;
            }

            long result = 0;

            if (op.token.canceled()) {
                // Do not hand the device any more work for a cancelled
                // operation; retire the frozen request and publish the
                // cancellation through the normal settlement path.
                (void) op.operation->request().cancel_device(
                    false, core::cancel_reason::request);
                op.operation->request().acknowledge();

                if (op.handle)
                    op.handle->cancel(op.operation->request());

                result = -ECANCELED;
            }
            else if (pump(op, result) == io_outcome::parked) {
                arm_request_timeout(slot, op);

                op.resuming = false;

                return;
            }

            if (op.handle)
                op.handle->commit_append(op.operation->request(),
                                         static_cast<long>(op.moved));

            // A full CQ leaves the operation and its shared file
            // reference parked for the next IRQ nudge.
            if (op.operation->request().completion() != nullptr) {
                if (result < 0)
                    op.operation->request().completion()->fail_deferred(
                        error_from_errno(-result));
                else
                    op.operation->request().completion()->complete_deferred(
                        static_cast<i64>(result));

                op.done = true;
            }
            else if (!cq_post(ring, op.operation->request().user_data(),
                              static_cast<i32>(result))) {
                op.pending_cqe       = true;
                op.pending_user_data = op.operation->request().user_data();
                op.pending_result    = static_cast<i32>(result);
            }
            else {
                op.done = true;
            }

            op.resuming = false;
        }

        struct dispatch_context {
            ring_slot&       slot;
            astia_rings*     ring;
            const astia_sqe& sqe;
            proc::process*   current;

            bool complete(i32 result) const {
                return cq_post_guarded(ring, sqe.user_data, result);
            }
        };

        bool submit_io(ring_slot& slot, astia_rings* ring, const astia_sqe& s,
                       ::astia::io::direction direction, bool vectored,
                       core::cltoken token) {
            if (token.canceled())
                return ring::cq_post_guarded(ring, s.user_data, -ECANCELED);

            dispatch_context         context{slot, ring, s, proc::current_process()};
            mm::shptr<fs::open_file> handle = file_for(context.current, s.fd);
            if (!handle)
                return context.complete(-EBADF);

            const u32 access = handle->flags() & fs::open_file_access_mask;

            if ((direction == ::astia::io::direction::output && access == 0 &&
                 (handle->flags() & fs::pipe_write_endpoint_flag) == 0 &&
                 handle->mode().is_regular()) ||
                (direction == ::astia::io::direction::input &&
                 !fs::open_file_readable(handle->flags())))
                return context.complete(-EBADF);

            // READ/WRITE name one range, READV/WRITEV up to max_segments of
            // them.  Both become the same list, so the engine has one path
            // and a device still gets one buffer per submit() either way.
            span<u8> ranges[mm::iovec::max_segments];

            u32 count = 0;

            if (!vectored) {
                ranges[0] = span<u8>::bytes(s.address, s.length);
                count     = 1;
            }
            else {
                // For READV/WRITEV, `length` counts entries, not bytes.
                // Bound the count before copying, so a bad one cannot ask
                // the kernel to write past its own array.
                if (s.length > mm::iovec::max_segments)
                    return context.complete(-EINVAL);

                astia_iovec raw[mm::iovec::max_segments];

                if (s.length != 0 &&
                    !memory::copy_in(
                        raw, span<u8>::bytes(s.address, static_cast<usz>(s.length) *
                                                            sizeof(astia_iovec))))
                    return context.complete(-EFAULT);

                // The ABI spells each entry's address as a pointer; decode
                // it into the kernel's own range type here, at the one line
                // that reads the caller's array, so nothing below this sees
                // a raw pointer out of user memory.
                for (u64 i = 0; i < s.length; ++i) {
                    ranges[i] = span<u8>::bytes(reinterpret_cast<u64>(raw[i].base),
                                                static_cast<usz>(raw[i].len));
                }

                count = static_cast<u32>(s.length);
            }

            // Validated at submission, before anything is pinned, so a bad
            // list is refused whole; the ranges are then held for the
            // flight of the operation (see submit_request), so another
            // thread of the process unmapping one cannot pull a buffer out
            // from under the device.
            usz total = 0;

            for (u32 i = 0; i < count; ++i) {
                const bool kernel_buffer =
                    context.slot.kernel_buffers && memory::kernel_span_ok(ranges[i]);

                if (!kernel_buffer &&
                    !user_buffer_ok_for(context.slot.owner.get(), ranges[i], direction))
                    return context.complete(-EFAULT);

                if (ranges[i].length() > max_operation_bytes ||
                    total > max_operation_bytes - ranges[i].length())
                    return context.complete(-EINVAL);

                total += ranges[i].length();
            }

            // Zero bytes is satisfied, not parked: 0 is submit()'s "in
            // flight", so a zero-length op must never reach it — a
            // parked zero-length read would wait for a wake that can
            // never come.
            if (total == 0)
                return context.complete(0);

            return submit_request(context.slot, context.ring, s, handle, ranges, count,
                                  direction, false, false, token);
        }

        optional<pinned_io> prepare_file_io(ring_slot&                    slot,
                                            [[maybe_unused]] astia_rings* ring,
                                            const astia_sqe&              s,
                                            ::astia::io::direction        direction,
                                            bool                          vectored) {
            pinned_io                out;
            mm::shptr<fs::open_file> handle = file_for(s.fd);
            if (!handle)
                return error_t::ebadf;

            const u32 access = handle->flags() & fs::open_file_access_mask;

            if ((direction == ::astia::io::direction::output && access == 0 &&
                 (handle->flags() & fs::pipe_write_endpoint_flag) == 0 &&
                 handle->mode().is_regular()) ||
                (direction == ::astia::io::direction::input &&
                 !fs::open_file_readable(handle->flags())))
                return error_t::ebadf;

            span<u8> ranges[mm::iovec::max_segments];

            u32 count = 0;

            if (!vectored) {
                ranges[0] = span<u8>::bytes(s.address, s.length);
                count     = 1;
            }
            else {
                if (s.length > mm::iovec::max_segments)
                    return error_t::einval;

                astia_iovec raw[mm::iovec::max_segments];

                if (s.length != 0 &&
                    !memory::copy_in(
                        raw, span<u8>::bytes(s.address, static_cast<usz>(s.length) *
                                                            sizeof(astia_iovec))))
                    return error_t::efault;

                for (u64 i = 0; i < s.length; ++i) {
                    ranges[i] = span<u8>::bytes(reinterpret_cast<u64>(raw[i].base),
                                                static_cast<usz>(raw[i].len));
                }

                count = static_cast<u32>(s.length);
            }

            usz total = 0;

            for (u32 i = 0; i < count; ++i) {
                const bool kernel_buffer =
                    slot.kernel_buffers && memory::kernel_span_ok(ranges[i]);

                if (!kernel_buffer &&
                    !user_buffer_ok_for(slot.owner.get(), ranges[i], direction))
                    return error_t::efault;

                if (ranges[i].length() > max_operation_bytes ||
                    total > max_operation_bytes - ranges[i].length())
                    return error_t::einval;

                total += ranges[i].length();

                const long pinned =
                    memory::pin_user_span_for(slot.owner.get(), ranges[i], direction,
                                              out.entries, slot.kernel_buffers);
                if (pinned < 0)
                    return error_from_errno(-pinned);
            }

            out.handle = handle;
            out.bytes  = total;

            if (total == 0)
                return optional<pinned_io>(static_cast<pinned_io&&>(out));

            while (!out.entries.done()) {
                void* window = out.entries.window();

                usz chunk = out.entries.chunk();

                if (window == nullptr || chunk == 0)
                    break;

                out.buffers[out.buffered++] = {window, chunk};

                out.entries.advance(chunk);
            }

            return optional<pinned_io>(static_cast<pinned_io&&>(out));
        }
    } // namespace detail

    optional<pinned_io> prepare_file_io(ring::ring_slot& slot, astia_rings* ring,
                                        const astia_sqe&       sqe,
                                        ::astia::io::direction direction, bool vectored) {
        return detail::prepare_file_io(slot, ring, sqe, direction, vectored);
    }

    mm::shptr<fs::open_file> file_for(proc::process* current, i32 fd) {
        return detail::file_for(current, fd);
    }

    mm::shptr<fs::open_file> file_for(i32 fd) {
        return detail::file_for(fd);
    }

    long resolve_at_sync(proc::process* current, i32 raw_dirfd, const char* path,
                         char* out, usz capacity, bool follow_final) {
        return detail::resolve_at_sync(current, raw_dirfd, path, out, capacity,
                                       follow_final);
    }

    core::task<long> resolve_at(proc::process* current, i32 raw_dirfd, const char* path,
                                char* out, usz capacity, bool follow_final) {
        if (current == nullptr)
            co_return -ESRCH;

        long rc;

        optional<i64> resolved;

        if (raw_dirfd == AT_FDCWD || raw_dirfd == -1) {
            resolved = co_await current->resolve_path_at(
                fd_t{AT_FDCWD}, path, span<char>(out, capacity), follow_final);
        }
        else {
            auto dirfd = mapper<fd_t>::from(raw_dirfd);

            if (!dirfd.has_value)
                co_return -EBADF;

            resolved = co_await current->resolve_path_at(
                dirfd.value, path, span<char>(out, capacity), follow_final);
        }

        if (!resolved)
            co_return static_cast<long>(error_errno(resolved.error));

        rc = resolved.value;
        if (rc < 0)
            co_return rc;

        co_return detail::search_check(current, out, false);
    }

    long resolve_path_for(proc::process* current, const char* path, char* out,
                          usz capacity, bool follow_final) {
        return detail::resolve_path_for(current, path, out, capacity, follow_final);
    }

    bool parent_writable_sync(proc::process* current, const char* path) {
        return detail::parent_writable_sync(current, path);
    }

    bool parent_searchable_sync(proc::process* current, const char* path) {
        return detail::parent_searchable_sync(current, path);
    }

    bool sticky_directory_allows_sync(proc::process* current, const char* path) {
        return detail::sticky_directory_allows_sync(current, path);
    }

    bool directory_listable_sync(proc::process* current, const char* path) {
        return detail::directory_listable_sync(current, path);
    }

    bool owner_or_writable_sync(proc::process* current, const char* path) {
        return detail::owner_or_writable_sync(current, path);
    }

    core::task<bool> parent_writable(proc::process* current, const char* path) {
        auto result = co_await detail::parent_writable(current, path);

        co_return result&& result.value;
    }

    core::task<bool> parent_searchable(proc::process* current, const char* path) {
        auto result = co_await detail::parent_searchable(current, path);

        co_return result&& result.value;
    }

    core::task<bool> sticky_directory_allows(proc::process* current, const char* path) {
        auto result = co_await detail::sticky_directory_allows(current, path);

        co_return result&& result.value;
    }

    core::task<bool> directory_listable(proc::process* current, const char* path) {
        auto result = co_await detail::directory_listable(current, path);

        co_return result&& result.value;
    }

    core::task<bool> owner_or_writable(proc::process* current, const char* path) {
        auto result = co_await detail::owner_or_writable(current, path);

        co_return result&& result.value;
    }

    bool submit_socket_request(ring::ring_slot& slot, astia_rings* ring,
                               const astia_sqe&                sqe,
                               const mm::shptr<fs::open_file>& handle,
                               const span<u8>* entries, u32 count,
                               ::astia::io::direction direction, bool control,
                               bool socket_accept, core::cltoken token) {
        return detail::submit_request(slot, ring, sqe, handle, entries, count, direction,
                                      control, socket_accept, token);
    }

    bool submit_io(ring::ring_slot& slot, astia_rings* ring, const astia_sqe& sqe,
                   ::astia::io::direction direction, bool vectored, core::cltoken token) {
        return detail::submit_io(slot, ring, sqe, direction, vectored, token);
    }

    bool publish_pending(astia_rings* ring, parked_op& op) {
        return detail::publish_pending(ring, op);
    }

    bool dispatch_one(ring_slot& slot, astia_rings* ring, const astia_sqe& sqe) {
        return registry::dispatch(slot, ring, sqe);
    }

    void retry_pending(ring_slot& slot, astia_rings* ring) {
        detail::retry_pending(slot, ring);
    }

    void resume_parked(proc::process* owner, astia_rings* ring, parked_op& op,
                       ring_slot* slot) {
        detail::resume_parked(owner, ring, op, slot);
    }

    void complete_control(proc::process* owner, astia_rings* ring, parked_op& op,
                          i32 result) {
        detail::complete_control(owner, ring, op, result);
    }

    u64 poll_now_ns() {
        return detail::poll_now_ns();
    }
} // namespace astia::io::aio::dispatch
