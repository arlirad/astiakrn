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
#include <astia/mm/frame/allocator.hpp>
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
        u64 issue_request_generation() {
            u64& next = ::astia::io::aio::detail::state().next_request_generation;

            const u64 result = next;

            next = next == ~u64{0} ? 1 : next + 1;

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
            // The nanosecond clock, not the 100 Hz tick: deadlines below one
            // tick are only observable when the comparator and the deadline
            // check read the same source.
            return arch::timer_ns();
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

        bool publish_pending(astia_rings* ring, parked_op& op);

        void complete_control(proc::process* owner, astia_rings* ring, parked_op& op,
                              i32 result, u64 expected_generation,
                              parked_op::claim expected_claim) {
            if (op.type != parked_op::kind::operation || op.operation == nullptr)
                return;

            ring_slot* const slot = op.slot;

            const u64 generation =
                expected_generation == 0 ? op.generation : expected_generation;

            ::astia::io::operation* operation = nullptr;

            bool sleeping             = false;
            bool sleep_absolute       = false;
            u64  sleep_remaining_user = 0;
            u64  sleep_deadline       = 0;

            if (slot == nullptr) {
                operation            = op.operation;
                sleeping             = op.sleeping;
                sleep_absolute       = op.sleep_absolute;
                sleep_remaining_user = op.sleep_remaining_user;
                sleep_deadline       = op.sleep_deadline;
            }

            if (slot != nullptr) {
                ring::ring_guard guard(slot->lock);

                if (!op.used || op.done || op.generation != generation ||
                    (expected_claim != parked_op::claim::none &&
                     op.claim_generation != generation) ||
                    (expected_claim == parked_op::claim::none
                         ? op.owner != parked_op::claim::none
                         : op.owner != expected_claim))
                    return;

                if (op.pending_cqe) {
                    if (expected_claim == parked_op::claim::cancellation)
                        op.pending_result = result;

                    guard.unlock();
                    (void) publish_pending(ring, op);

                    return;
                }

                if (expected_claim == parked_op::claim::none)
                    op.owner = parked_op::claim::completion;

                op.claim_generation = generation;

                operation            = op.operation;
                sleeping             = op.sleeping;
                sleep_absolute       = op.sleep_absolute;
                sleep_remaining_user = op.sleep_remaining_user;
                sleep_deadline       = op.sleep_deadline;

                guard.unlock();
            }

            struct claim_release {
                parked_op& value;
                u64        generation;

                ~claim_release() {
                    if (value.slot == nullptr) {
                        value.resuming = false;

                        return;
                    }

                    ring::ring_guard guard(value.slot->lock);

                    if (value.used && value.generation == generation &&
                        value.claim_generation == generation &&
                        value.owner != parked_op::claim::none) {
                        value.owner    = parked_op::claim::none;
                        value.resuming = false;
                    }
                }
            } release{op, generation};

            if (result == -EINTR && sleeping && !sleep_absolute &&
                sleep_remaining_user != 0) {
                const u64 now       = poll_now_ns();
                const u64 remaining = now >= sleep_deadline ? 0 : sleep_deadline - now;

                if (!memory::copy_out_for(
                        owner, span<u8>::bytes(sleep_remaining_user, sizeof remaining),
                        &remaining))
                    result = -EFAULT;
            }

            if (operation->request().completion() != nullptr) {
                if (result < 0)
                    operation->request().completion()->fail_deferred(
                        error_from_errno(-result));
                else
                    operation->request().completion()->complete_deferred(
                        static_cast<i64>(result));

                if (slot != nullptr) {
                    ring::ring_guard guard(slot->lock);

                    if ((op.owner == parked_op::claim::completion ||
                         op.owner == parked_op::claim::cancellation ||
                         op.owner == parked_op::claim::resume) &&
                        op.claim_generation == generation) {
                        op.done     = true;
                        op.owner    = parked_op::claim::none;
                        op.resuming = false;
                    }
                }
                else {
                    op.done = true;
                }
            }
            else {
                const bool posted = slot != nullptr && slot->layout.valid()
                                        ? cq_post(*slot, operation->request().user_data(),
                                                  static_cast<i32>(result))
                                        : cq_post(ring, operation->request().user_data(),
                                                  static_cast<i32>(result));

                if (slot != nullptr) {
                    ring::ring_guard guard(slot->lock);

                    if ((op.owner != parked_op::claim::completion &&
                         op.owner != parked_op::claim::cancellation &&
                         op.owner != parked_op::claim::resume) ||
                        op.claim_generation != generation)
                        return;

                    if (posted) {
                        op.done = true;
                    }
                    else {
                        op.pending_user_data = operation->request().user_data();
                        op.pending_result    = static_cast<i32>(result);
                        op.pending_cqe       = true;
                    }

                    op.owner    = parked_op::claim::none;
                    op.resuming = false;
                }
                else if (!posted) {
                    op.pending_user_data = operation->request().user_data();
                    op.pending_result    = static_cast<i32>(result);
                    op.pending_cqe       = true;
                }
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

        proc::process* owner_of(const ring_slot& slot) {
            return slot.owner ? slot.owner.get() : proc::current_process();
        }

        bool publish_pending(astia_rings* ring, parked_op& op) {
            ring_slot* const slot = op.slot;

            const u64 generation = op.generation;

            parked_op::claim previous_claim = parked_op::claim::none;

            bool done              = false;
            u64  pending_user_data = 0;
            i32  pending_result    = 0;

            core::cltoken token{};

            if (slot == nullptr) {
                done              = op.done;
                pending_user_data = op.pending_user_data;
                pending_result    = op.pending_result;
                token             = op.token;
            }

            if (slot != nullptr) {
                ring::ring_guard guard(slot->lock);

                if (!op.used || op.generation != generation || !op.pending_cqe)
                    return !op.used || op.generation != generation;

                if (op.done || (op.owner != parked_op::claim::none &&
                                op.owner != parked_op::claim::resume &&
                                op.owner != parked_op::claim::completion &&
                                op.owner != parked_op::claim::cancellation))
                    return false;

                previous_claim      = op.owner;
                op.owner            = parked_op::claim::completion;
                op.claim_generation = generation;

                done              = op.done;
                pending_user_data = op.pending_user_data;
                pending_result    = op.pending_result;
                token             = op.token;

                guard.unlock();
            }
            else if (!op.pending_cqe) {
                return true;
            }

            // `done` and `pending_cqe` are mutually exclusive: a finished
            // operation has already published its completion, so a queued
            // record left on the slot is stale and must never be posted.
            if (done) {
                op.pending_cqe = false;

                if (slot != nullptr)
                    op.owner = parked_op::claim::none;

                return true;
            }

            if (token.canceled())
                pending_result = -ECANCELED;

            const bool posted = slot != nullptr
                                    ? cq_post(*slot, pending_user_data, pending_result)
                                    : cq_post(ring, pending_user_data, pending_result);
            if (!posted) {
                if (slot != nullptr) {
                    ring::ring_guard guard(slot->lock);

                    if (op.used && op.generation == generation &&
                        op.owner == parked_op::claim::completion &&
                        op.claim_generation == generation)
                        op.owner = previous_claim;
                }

                return false;
            }

            if (slot != nullptr) {
                ring::ring_guard guard(slot->lock);

                if (!op.used || op.generation != generation ||
                    op.owner != parked_op::claim::completion ||
                    op.claim_generation != generation)
                    return false;

                op.pending_cqe = false;
                op.done        = true;
                op.owner       = parked_op::claim::none;
                op.resuming    = false;
            }
            else {
                op.pending_cqe = false;
                op.done        = true;
            }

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

            op.pending_user_data = user_data;
            op.pending_result    = result;
            op.pending_cqe       = true;

            return false;
        }

        void retry_pending(ring_slot& slot, astia_rings* ring) {
            for (u32 i = 0; i < kernel_ring_max_entries; ++i) {
                u64 user_data  = 0;
                u64 generation = 0;
                i32 result     = 0;

                {
                    ring::ring_guard guard(slot.lock);

                    auto& pending = slot.pending_detached[i];

                    if (!pending.used || !pending.ready || pending.publishing)
                        continue;

                    user_data          = pending.user_data;
                    result             = pending.result;
                    generation         = pending.generation;
                    pending.publishing = true;
                }

                if (!cq_post(ring, user_data, result)) {
                    ring::ring_guard guard(slot.lock);

                    auto& pending = slot.pending_detached[i];

                    if (pending.used && pending.ready &&
                        pending.generation == generation &&
                        pending.user_data == user_data && pending.result == result)
                        pending.publishing = false;

                    break;
                }

                {
                    ring::ring_guard guard(slot.lock);

                    auto& pending = slot.pending_detached[i];

                    if (pending.used && pending.ready && pending.user_data == user_data &&
                        pending.result == result && pending.generation == generation &&
                        pending.publishing)
                        pending = {};
                }
            }

            if (::astia::io::aio::detail::state().parked_total.load(
                    memory_order::acquire) == 0)
                return;

            for (u32 i = 0; i < parked_operation_slots; ++i) {
                bool should_publish = false;

                {
                    ring::ring_guard guard(slot.lock);

                    parked_op& op = slot.park[i];

                    should_publish = op.used && op.pending_cqe && !op.done;
                }

                if (should_publish && !publish_pending(ring, slot.park[i]))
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
        /// Re-submit a parked operation: the device picks its continuation
        /// up from request.stage(), and a stretch that finishes hands the
        /// operation on to the next entry.  A device that is still not ready
        /// returns 0 and stays parked.
        void resume_parked(proc::process* owner, astia_rings* ring, parked_op& op,
                           ring_slot* slot, u64 generation,
                           parked_op::claim expected_claim) {
            (void) owner;

            if (slot == nullptr)
                slot = op.slot;

            if (slot == nullptr)
                return;

            if (generation == 0)
                generation = op.generation;

            bool has_pending_cqe = false;

            ::astia::io::operation* operation = nullptr;

            mm::shptr<fs::open_file> handle;
            core::cltoken            token{};

            bool readiness   = false;
            u32  poll_events = 0;

            {
                ring::ring_guard guard(slot->lock);

                if (!op.used || op.generation != generation || op.done ||
                    (expected_claim == parked_op::claim::none
                         ? op.owner != parked_op::claim::none
                         : op.owner != expected_claim) ||
                    (expected_claim != parked_op::claim::none &&
                     op.claim_generation != generation))
                    return;

                if (expected_claim == parked_op::claim::none)
                    op.owner = parked_op::claim::resume;

                op.claim_generation = generation;

                has_pending_cqe = op.pending_cqe;
                operation       = op.operation;
                handle          = op.handle;
                token           = op.token;
                readiness       = op.readiness;
                poll_events     = op.poll_events;
            }

            struct resume_claim {
                ring_slot& slot;
                parked_op& op;
                u64        generation;

                ~resume_claim() {
                    ring::ring_guard guard(slot.lock);

                    if (op.used && op.generation == generation &&
                        op.claim_generation == generation &&
                        op.owner == parked_op::claim::resume) {
                        op.owner    = parked_op::claim::none;
                        op.resuming = false;
                    }
                }
            } claim{*slot, op, generation};

            // Cancellation posts the target CQE and marks the operation done,
            // but the readiness nudge that was already in flight may still
            // reach this slot before task context reaps it.  Never post a
            // second completion for a canceled operation.

            if (has_pending_cqe) {
                (void) publish_pending(ring, op);

                return;
            }

            if (operation == nullptr) {
                op.resuming = false;

                return;
            }

            if (readiness) {
                const u32 ready =
                    handle ? handle->poll(poll_events) : static_cast<u32>(POLLNVAL);
                if (ready == 0) {
                    op.resuming = false;

                    return;
                }

                const i32 result =
                    token.canceled() ? -ECANCELED : static_cast<i32>(ready);

                if (operation->request().completion() != nullptr) {
                    operation->request().completion()->complete_deferred(
                        static_cast<i64>(result));

                    ring::ring_guard guard(slot->lock);

                    if (!op.used || op.generation != generation ||
                        op.owner != parked_op::claim::resume ||
                        op.claim_generation != generation)
                        return;

                    op.done     = true;
                    op.owner    = parked_op::claim::none;
                    op.resuming = false;
                }
                else {
                    const bool posted =
                        slot->layout.valid()
                            ? cq_post(*slot, operation->request().user_data(), result)
                            : cq_post(ring, operation->request().user_data(), result);

                    ring::ring_guard guard(slot->lock);

                    if (!op.used || op.generation != generation ||
                        op.owner != parked_op::claim::resume ||
                        op.claim_generation != generation)
                        return;

                    if (posted) {
                        op.done     = true;
                        op.owner    = parked_op::claim::none;
                        op.resuming = false;
                    }
                    else {
                        op.pending_user_data = operation->request().user_data();
                        op.pending_result    = result;
                        op.pending_cqe       = true;

                        guard.unlock();
                        (void) publish_pending(ring, op);
                    }
                }

                return;
            }

            // A parked operation that is not a readiness probe is only
            // settled here by cancellation; anything still in flight waits
            // for its device completion.
            if (!token.canceled()) {
                op.resuming = false;

                return;
            }

            // Do not hand the device any more work for a cancelled
            // operation; retire the frozen request and publish the
            // cancellation through the normal settlement path.
            (void) operation->request().cancel_device(false,
                                                      core::cancel_reason::request);
            operation->request().acknowledge();

            if (handle)
                handle->cancel(operation->request());

            const long result = -ECANCELED;

            // A full CQ leaves the operation and its shared file
            // reference parked for the next IRQ nudge.
            if (operation->request().completion() != nullptr) {
                if (result < 0)
                    operation->request().completion()->fail_deferred(
                        error_from_errno(-result));
                else
                    operation->request().completion()->complete_deferred(
                        static_cast<i64>(result));

                ring::ring_guard guard(slot->lock);

                if (!op.used || op.generation != generation ||
                    op.owner != parked_op::claim::resume ||
                    op.claim_generation != generation)
                    return;

                op.done     = true;
                op.owner    = parked_op::claim::none;
                op.resuming = false;
            }
            else {
                const bool posted = slot->layout.valid()
                                        ? cq_post(*slot, operation->request().user_data(),
                                                  static_cast<i32>(result))
                                        : cq_post(ring, operation->request().user_data(),
                                                  static_cast<i32>(result));

                ring::ring_guard guard(slot->lock);

                if (!op.used || op.generation != generation ||
                    op.owner != parked_op::claim::resume ||
                    op.claim_generation != generation)
                    return;

                if (posted) {
                    op.done     = true;
                    op.owner    = parked_op::claim::none;
                    op.resuming = false;
                }
                else {
                    op.pending_user_data = operation->request().user_data();
                    op.pending_result    = static_cast<i32>(result);
                    op.pending_cqe       = true;

                    guard.unlock();
                    (void) publish_pending(ring, op);
                }
            }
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

        optional<pinned_io> prepare_file_io(ring_slot&                    slot,
                                            [[maybe_unused]] astia_rings* ring,
                                            const astia_sqe&              s,
                                            ::astia::io::direction        direction,
                                            bool                          vectored) {
            pinned_io out;

            proc::process* const owner = owner_of(slot);

            mm::shptr<fs::open_file> handle = file_for(owner, s.fd);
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

                if (!kernel_buffer && !user_buffer_ok_for(owner, ranges[i], direction))
                    return error_t::efault;

                if (ranges[i].length() > max_operation_bytes ||
                    total > max_operation_bytes - ranges[i].length())
                    return error_t::einval;

                total += ranges[i].length();

                const long pinned = memory::pin_user_span_for(
                    owner, ranges[i], direction, out.entries, slot.kernel_buffers);
                if (pinned < 0)
                    return error_from_errno(-pinned);
            }

            out.handle = handle;
            out.bytes  = total;

            if (total == 0)
                return optional<pinned_io>(static_cast<pinned_io&&>(out));

            while (!out.entries.done()) {
                void* window = out.entries.window();

                usz chunk    = out.entries.chunk();
                u64 physical = out.entries.physical();

                const bool has_physical = physical != mm::allocator::invalid_frame;

                if ((window == nullptr && !has_physical) || chunk == 0)
                    break;

                if (out.buffered >= mm::iovec::max_segments)
                    return error_t::einval;

                if (has_physical && !out.mappings[out.buffered].map(physical, chunk))
                    return error_t::enomem;

                if (has_physical)
                    window = out.mappings[out.buffered].mapped_address();

                if (window == nullptr)
                    return error_t::enomem;

                out.buffers[out.buffered++] = {window, chunk, has_physical ? physical : 0,
                                               has_physical};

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

    proc::process* owner_of(const ring::ring_slot& slot) {
        return detail::owner_of(slot);
    }

    long resolve_at_sync(proc::process* current, i32 raw_dirfd, const char* path,
                         char* out, usz capacity, bool follow_final) {
        return detail::resolve_at_sync(current, raw_dirfd, path, out, capacity,
                                       follow_final);
    }

    core::task<long> resolve_at(proc::process* current, i32 raw_dirfd, const char* path,
                                char* out, usz capacity, bool follow_final,
                                core::cltoken token) {
        if (current == nullptr)
            co_return -ESRCH;

        long rc;

        optional<i64> resolved;

        if (raw_dirfd == AT_FDCWD || raw_dirfd == -1) {
            resolved = co_await current->resolve_path_at(
                fd_t{AT_FDCWD}, path, span<char>(out, capacity), follow_final, token);
        }
        else {
            auto dirfd = mapper<fd_t>::from(raw_dirfd);

            if (!dirfd.has_value)
                co_return -EBADF;

            resolved = co_await current->resolve_path_at(
                dirfd.value, path, span<char>(out, capacity), follow_final, token);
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
                       ring_slot* slot, u64 generation, parked_op::claim claimed) {
        detail::resume_parked(owner, ring, op, slot, generation, claimed);
    }

    void complete_control(proc::process* owner, astia_rings* ring, parked_op& op,
                          i32 result, u64 generation, parked_op::claim claimed) {
        detail::complete_control(owner, ring, op, result, generation, claimed);
    }

    u64 poll_now_ns() {
        return detail::poll_now_ns();
    }
} // namespace astia::io::aio::dispatch
