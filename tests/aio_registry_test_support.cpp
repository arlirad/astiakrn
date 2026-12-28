#include "aio_registry_test_support.hpp"

#include <astia/api/errno.h>
#include <astia/arch/interrupts.hpp>
#include <astia/atomic.hpp>
#include <astia/core/resume_queue.hpp>
#include <astia/error.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/iovec.hpp>
#include <astia/optional.hpp>
#include <astia/span.hpp>

#include "../src/io/aio/aio.hpp"
#include "../src/io/aio/dispatch.hpp"
#include "../src/io/aio/memory.hpp"
#include "../src/io/aio/ring.hpp"
#include "../src/ipc/pipe.hpp"
#include "../src/ipc/unix_socket.hpp"
#include "../src/proc/proc.hpp"
#include "../src/proc/process.hpp"

#include <cstdlib>
#include <mutex>

namespace astia::io::aio::test_support {
    namespace detail {
        using fs::file_mode;
        using fs::file_type;
        using fs::open_file;

        struct descriptor_entry {
            mm::shptr<open_file> file;
            u32                  flags = 0;
        };

        alignas(proc::process) unsigned char process_storage[sizeof(proc::process)]{};
        proc::process*       current = nullptr;
        descriptor_entry     descriptors[proc::max_process_fds];
        mm::shptr<open_file> open_file_value;
        u32                  open_path_call_count = 0;
        long                 open_error_value     = 0;
        bool                 read_only_value      = false;
        long                 resolve_error_value  = 0;
        mm::shptr<open_file> pipe_read_value;
        mm::shptr<open_file> pipe_write_value;
        mm::shptr<open_file> socket_value;
        mm::shptr<open_file> socketpair_first;
        mm::shptr<open_file> socketpair_second;
        file_mode            node_mode{file_type::regular, fs::default_file_permissions};
        bool                 memory_allowed         = true;
        bool                 memory_writable        = true;
        proc::process*       expected_memory_owner  = nullptr;
        const void*          copy_out_fault_address = nullptr;
        usz                  copy_out_fault_length  = 0;
        chown_record         last_chown_path_record;
        chmod_record         last_chmod_path_record;
        creation_record      last_creation_record;
        mkdir_record         last_mkdir_record;
        mkfifo_record        last_mkfifo_record;
        symlink_record       last_symlink_record;
        remove_record        last_remove_path_record;
        link_record          last_link_record;
        rename_record        last_rename_path_record;
        char                 readlink_target[fs::path_max]{};
        usz                  readlink_target_length = 0;
        constexpr usz        node_override_capacity = 8;
        constexpr usz        node_override_path_max = 512;

        struct node_override_entry {
            char      path[node_override_path_max]{};
            file_mode mode{};
            uid_t     uid{};
            gid_t     gid{};
            u32       device{};
            u64       inode{};
            bool      mode_set     = false;
            bool      owner_set    = false;
            bool      identity_set = false;
        };

        node_override_entry node_overrides[node_override_capacity];

        touch_record touch_value;
        bool         touch_value_valid          = false;
        bool         resolve_follow_final_value = true;

        bool same_path(const char* left, const char* right) {
            while (*left != '\0' && *left == *right) {
                ++left;
                ++right;
            }

            return *left == *right;
        }

        void copy_text(char* destination, usz capacity, const char* source) {
            usz length = 0;

            while (length + 1 < capacity && source[length] != '\0') {
                destination[length] = source[length];

                ++length;
            }

            destination[length] = '\0';
        }

        template <usz Capacity>
        void copy_path(char (&destination)[Capacity], const char* source) {
            copy_text(destination, Capacity, source);
        }

        char process_root_value[fs::path_max] = "/";
        char process_cwd_value[fs::path_max]  = "/";

        bool within_root(const char* root, const char* path) {
            if (root == nullptr || path == nullptr || root[0] != '/' || path[0] != '/')
                return false;

            if (root[1] == '\0')
                return true;

            u32 index = 0;

            for (; root[index] != '\0'; ++index) {
                if (path[index] != root[index])
                    return false;
            }

            return path[index] == '\0' || path[index] == '/';
        }

        long append_text(char* destination, usz capacity, usz& at, const char* source) {
            for (usz index = 0; source[index] != '\0'; ++index) {
                if (at + 1 >= capacity)
                    return -ENAMETOOLONG;

                destination[at++] = source[index];
            }

            destination[at] = '\0';

            return 0;
        }

        /// Mirror the production root clamp closely enough to prove that the
        /// AIO layer consumes the caller-relative canonical name: absolute
        /// paths are rebased on the process root, relative paths start at the
        /// working directory, and ".." never climbs above the root.
        long resolve_in_root(const char* root, const char* cwd, const char* path,
                             char* output, usz capacity) {
            if (root == nullptr || path == nullptr || output == nullptr ||
                capacity == 0 || root[0] != '/' || path[0] == '\0')
                return -EINVAL;

            char candidate[fs::path_max]{};

            usz at = 0;

            if (path[0] == '/') {
                if (root[1] != '\0' &&
                    append_text(candidate, sizeof candidate, at, root) < 0)
                    return -ENAMETOOLONG;

                if (append_text(candidate, sizeof candidate, at, path) < 0)
                    return -ENAMETOOLONG;
            }
            else {
                if (!within_root(root, cwd))
                    return -ENOENT;

                if (append_text(candidate, sizeof candidate, at, cwd) < 0 ||
                    append_text(candidate, sizeof candidate, at, "/") < 0 ||
                    append_text(candidate, sizeof candidate, at, path) < 0)
                    return -ENAMETOOLONG;
            }

            usz root_length = 0;

            while (root[root_length] != '\0') {
                ++root_length;
            }

            char result[fs::path_max]{};

            for (usz index = 0; index <= root_length; ++index) {
                result[index] = root[index];
            }

            usz length = root_length;

            for (usz index = root_length; candidate[index] != '\0';) {
                while (candidate[index] == '/') {
                    ++index;
                }

                const usz start = index;

                while (candidate[index] != '\0' && candidate[index] != '/') {
                    ++index;
                }

                const usz size = index - start;
                if (size == 0)
                    continue;

                if (size == 1 && candidate[start] == '.')
                    continue;

                if (size == 2 && candidate[start] == '.' && candidate[start + 1] == '.') {
                    while (length > root_length && result[length - 1] != '/') {
                        --length;
                    }

                    if (length > root_length && result[length - 1] == '/')
                        --length;

                    result[length] = '\0';

                    continue;
                }

                if (length > 1) {
                    if (length + 1 >= sizeof result)
                        return -ENAMETOOLONG;

                    result[length++] = '/';
                }

                if (length + size >= sizeof result)
                    return -ENAMETOOLONG;

                for (usz offset = 0; offset < size; ++offset) {
                    result[length++] = candidate[start + offset];
                }

                result[length] = '\0';
            }

            if (length + 1 > capacity)
                return -ENAMETOOLONG;

            for (usz index = 0; index <= length; ++index) {
                output[index] = result[index];
            }

            return 0;
        }

        node_override_entry* find_override(const char* path, bool create) {
            if (path == nullptr)
                return nullptr;

            node_override_entry* empty = nullptr;

            for (auto& entry : node_overrides) {
                if (entry.path[0] != '\0' && same_path(entry.path, path))
                    return &entry;

                if (empty == nullptr && entry.path[0] == '\0')
                    empty = &entry;
            }

            return create ? empty : nullptr;
        }

        node_override_entry* ensure_override(const char* path) {
            node_override_entry* entry = find_override(path, true);

            if (entry != nullptr && entry->path[0] == '\0')
                copy_path(entry->path, path);

            return entry;
        }

        struct deferred_resume {
            std::coroutine_handle<> handle{};
            u64                     generation = 0;
            bool                    used       = false;
        };

        constexpr u32 deferred_resume_capacity = 32;

        deferred_resume         deferred_resumes[deferred_resume_capacity];
        bool                    defer_resumes_value      = false;
        core::completion<long>* node_info_gate           = nullptr;
        bool                    node_info_token_canceled = false;

        u64 timer_hz_value        = 1000;
        u64 timer_ticks_value     = 0;
        u32 generation_value      = 0;
        u64 directory_entry_inode = 0;

        bool inside_range(span<u8> range) {
            return memory_allowed && (!range.null() || range.empty());
        }

        bool owner_matches(proc::process* owner) {
            return expected_memory_owner == nullptr || owner == expected_memory_owner;
        }

        bool copy_out_faults(span<u8> destination) {
            if (copy_out_fault_address == nullptr || copy_out_fault_length == 0)
                return false;

            const auto start = reinterpret_cast<u64>(destination.data());
            const auto fault = reinterpret_cast<u64>(copy_out_fault_address);

            return start < fault + copy_out_fault_length &&
                   fault < start + destination.length();
        }

        bool is_valid_fd(i32 fd) {
            return fd >= 0 && static_cast<u32>(fd) < proc::max_process_fds;
        }

        bool user_span_ok(proc::process* owner, span<u8> range) {
            return owner_matches(owner) && inside_range(range);
        }

        bool user_span_writable_ok(proc::process* owner, span<u8> range) {
            return owner_matches(owner) && memory_writable && inside_range(range);
        }

        bool kernel_span_ok(span<u8>) {
            return true;
        }

        long pin_user_span(proc::process* owner, span<u8> range, ::astia::io::direction,
                           mm::iovec& out, bool) {
            if (!owner_matches(owner) || !inside_range(range))
                return -EFAULT;

            if (range.empty())
                return 0;

            return out.append_kernel(range.data(), range.length()) ? 0 : -ENOMEM;
        }

        bool copy_in(proc::process* owner, void* destination, span<u8> source) {
            if (!owner_matches(owner) || !inside_range(source) ||
                destination == nullptr || source.empty())
                return false;

            __builtin_memcpy(destination, source.data(), source.length());

            return true;
        }

        bool copy_in_string(proc::process* owner, span<char> destination,
                            span<u8> source) {
            if (!owner_matches(owner) || !inside_range(source) || destination.null() ||
                destination.empty() || source.null())
                return false;

            const usz limit  = source.empty() ? destination.length() : source.length();
            usz       length = 0;

            while (length < limit && length < destination.length()) {
                const char value = static_cast<char>(source[length]);

                destination[length] = value;

                ++length;

                if (value == '\0')
                    return true;
            }

            return false;
        }

        bool copy_out(proc::process* owner, span<u8> destination, const void* source) {
            if (!owner_matches(owner) || !inside_range(destination) ||
                source == nullptr || copy_out_faults(destination))
                return false;

            if (destination.empty())
                return true;

            __builtin_memcpy(destination.data(), source, destination.length());

            return true;
        }

        bool realtime_now(u64& sec, u64& nsec) {
            sec  = 100;
            nsec = 0;

            return true;
        }
    } // namespace detail

    using namespace detail;

    cq_capture::cq_capture() {
        ring.cq_off =
            static_cast<u32>(reinterpret_cast<u8*>(&cq) - reinterpret_cast<u8*>(&ring));
        ring.cqes_off =
            static_cast<u32>(reinterpret_cast<u8*>(cqes) - reinterpret_cast<u8*>(&ring));
        cq.entries = 64;
        cq.mask    = 63;
    }

    u32 cq_capture::count() const {
        const u32 head =
            astia::atomic_ref<u32>(cq.head).load(astia::memory_order::acquire);
        const u32 tail =
            astia::atomic_ref<u32>(cq.tail).load(astia::memory_order::acquire);

        return tail - head;
    }

    const astia_cqe* cq_capture::at(u32 index) const {
        const u32 head =
            astia::atomic_ref<u32>(cq.head).load(astia::memory_order::acquire);

        return &cqes[(head + index) & cq.mask];
    }

    i32 cq_capture::result(u32 index) const {
        return at(index)->result;
    }

    u64 cq_capture::user_data(u32 index) const {
        return at(index)->user_data;
    }

    void cq_capture::consume(u32 count) {
        const u32 head =
            astia::atomic_ref<u32>(cq.head).load(astia::memory_order::acquire);

        astia::atomic_ref<u32>(cq.head).store(head + count, astia::memory_order::release);
    }

    void reset_environment() {
        if (current != nullptr) {
            (void) current->seteuid(0);
            (void) current->setegid(0);
        }

        for (auto& entry : descriptors) {
            entry = {};
        }

        for (auto& entry : node_overrides) {
            entry = {};
        }

        touch_value                = {};
        touch_value_valid          = false;
        resolve_follow_final_value = true;
        last_symlink_record        = {};
        last_remove_path_record    = {};
        last_link_record           = {};
        last_rename_path_record    = {};
        readlink_target[0]         = '\0';
        readlink_target_length     = 0;
        open_file_value            = {};
        open_path_call_count       = 0;
        open_error_value           = 0;
        read_only_value            = false;
        resolve_error_value        = 0;
        pipe_read_value            = {};
        pipe_write_value           = {};
        socket_value               = {};
        socketpair_first           = {};
        socketpair_second          = {};
        node_mode = file_mode(file_type::regular, fs::default_file_permissions);

        set_node_mode("/tmp",
                      file_mode(file_type::directory, fs::file_permissions(0755)));
        set_node_owner("/tmp", uid_t{0}, gid_t{0});

        memory_allowed         = true;
        memory_writable        = true;
        copy_out_fault_address = nullptr;
        copy_out_fault_length  = 0;
        last_chown_path_record = {};
        last_chmod_path_record = {};
        last_creation_record   = {};
        last_mkdir_record      = {};
        last_mkfifo_record     = {};
        timer_hz_value         = 1000;
        timer_ticks_value      = 0;
        generation_value       = 0;
        directory_entry_inode  = 0;
        defer_resumes_value    = false;
        expected_memory_owner  = nullptr;
        current                = nullptr;

        for (auto& entry : deferred_resumes) {
            entry = {};
        }

        copy_text(process_root_value, fs::path_max, "/");
        copy_text(process_cwd_value, fs::path_max, "/");
    }

    void set_process_root(const char* root) {
        copy_text(detail::process_root_value, fs::path_max, root == nullptr ? "/" : root);
    }

    void set_process_cwd(const char* cwd) {
        copy_text(detail::process_cwd_value, fs::path_max, cwd == nullptr ? "/" : cwd);
    }

    u32 open_path_calls() {
        return detail::open_path_call_count;
    }

    const chown_record& last_chown_path() {
        return detail::last_chown_path_record;
    }

    const chmod_record& last_chmod_path() {
        return detail::last_chmod_path_record;
    }

    const creation_record& last_creation() {
        return detail::last_creation_record;
    }

    const mkdir_record& last_mkdir() {
        return detail::last_mkdir_record;
    }

    const mkfifo_record& last_mkfifo() {
        return detail::last_mkfifo_record;
    }

    const symlink_record& last_symlink() {
        return detail::last_symlink_record;
    }

    const remove_record& last_remove_path() {
        return detail::last_remove_path_record;
    }

    const link_record& last_link() {
        return detail::last_link_record;
    }

    const rename_record& last_rename_path() {
        return detail::last_rename_path_record;
    }

    bool last_resolve_follow_final() {
        return detail::resolve_follow_final_value;
    }

    void set_readlink_target(const char* target) {
        detail::readlink_target[0]     = '\0';
        detail::readlink_target_length = 0;

        if (target == nullptr)
            return;

        detail::copy_text(detail::readlink_target, fs::path_max, target);

        while (detail::readlink_target[detail::readlink_target_length] != '\0') {
            ++detail::readlink_target_length;
        }
    }

    void install_current_process() {
        if (current == nullptr)
            current = reinterpret_cast<proc::process*>(process_storage);

        if (!descriptors[0].file) {
            auto standard = mm::share<open_file>(mm::shptr<fs::file>{}, 0u);

            for (i32 fd = 0; fd < 3; ++fd) {
                descriptors[fd].file = standard;
            }
        }
    }

    void clear_current_process() {
        current = nullptr;
    }

    void bind_slot_owner(ring::ring_slot& slot) {
        if (current != nullptr)
            slot.owner = mm::shptr<proc::process>::borrowed(current);
    }

    void expect_memory_owner_from_current() {
        detail::expected_memory_owner = detail::current;
    }

    void clear_expected_memory_owner() {
        detail::expected_memory_owner = nullptr;
    }

    i32 install_descriptor(const mm::shptr<open_file>& file, u32 flags) {
        for (i32 fd = 3; fd < static_cast<i32>(proc::max_process_fds); ++fd) {
            if (!descriptors[fd].file) {
                descriptors[fd].file  = file;
                descriptors[fd].flags = flags;

                return fd;
            }
        }

        return -EMFILE;
    }

    bool descriptor_present(i32 fd) {
        return is_valid_fd(fd) && static_cast<bool>(descriptors[fd].file);
    }

    u32 descriptor_flags(i32 fd) {
        return is_valid_fd(fd) ? descriptors[fd].flags : 0;
    }

    u32 descriptor_count() {
        u32 count = 0;

        for (i32 fd = 0; fd < static_cast<i32>(proc::max_process_fds); ++fd) {
            if (descriptors[fd].file)
                ++count;
        }

        return count;
    }

    void clear_descriptor(i32 fd) {
        if (is_valid_fd(fd))
            descriptors[fd] = {};
    }

    void set_copy_out_fault(const void* address, usz length) {
        copy_out_fault_address = address;
        copy_out_fault_length  = length;
    }

    void clear_copy_out_fault() {
        copy_out_fault_address = nullptr;
        copy_out_fault_length  = 0;
    }

    void set_open_file(const mm::shptr<open_file>& file) {
        open_file_value = file;
    }

    void set_open_error(long error) {
        detail::open_error_value = error;
    }

    void set_read_only(bool read_only) {
        detail::read_only_value = read_only;
    }

    void set_resolve_error(long error) {
        detail::resolve_error_value = error;
    }

    void set_pipe_files(const mm::shptr<open_file>& read_end,
                        const mm::shptr<open_file>& write_end) {
        pipe_read_value  = read_end;
        pipe_write_value = write_end;
    }

    void set_socket_file(const mm::shptr<open_file>& file) {
        socket_value = file;
    }

    void set_socketpair_files(const mm::shptr<open_file>& first,
                              const mm::shptr<open_file>& second) {
        socketpair_first  = first;
        socketpair_second = second;
    }

    void set_node_mode(file_mode mode) {
        node_mode = mode;
    }

    void set_node_mode(const char* path, file_mode mode) {
        node_override_entry* entry = ensure_override(path);
        if (entry == nullptr)
            return;

        entry->mode     = mode;
        entry->mode_set = true;
    }

    void set_node_owner(const char* path, uid_t uid, gid_t gid) {
        node_override_entry* entry = ensure_override(path);
        if (entry == nullptr)
            return;

        entry->uid       = uid;
        entry->gid       = gid;
        entry->owner_set = true;
    }

    void set_node_identity(const char* path, u32 device, u64 inode) {
        node_override_entry* entry = ensure_override(path);
        if (entry == nullptr)
            return;

        entry->device       = device;
        entry->inode        = inode;
        entry->identity_set = true;
    }

    void set_directory_entry_inode(u64 inode) {
        detail::directory_entry_inode = inode;
    }

    void set_process_credentials(uid_t uid, gid_t gid) {
        if (current == nullptr)
            return;

        (void) current->seteuid(raw_id(uid));
        (void) current->setegid(raw_id(gid));
    }

    void set_process_umask(u32 mask) {
        if (current != nullptr)
            (void) current->set_umask(mask);
    }

    void set_memory_allowed(bool allowed) {
        memory_allowed = allowed;
    }

    void set_memory_writable(bool allowed) {
        memory_writable = allowed;
    }

    bool touch_called() {
        return touch_value_valid;
    }

    const touch_record& last_touch() {
        return touch_value;
    }

    void clear_touch_record() {
        touch_value       = {};
        touch_value_valid = false;
    }

    void set_timer(u64 hz, u64 ticks) {
        timer_hz_value    = hz;
        timer_ticks_value = ticks;
    }

    void add_timer_ticks(u64 ticks) {
        timer_ticks_value += ticks;
    }

    void set_defer_resumes(bool defer) {
        defer_resumes_value = defer;
    }

    void set_node_info_gate(core::completion<long>* gate) {
        detail::node_info_gate = gate;
    }

    void clear_node_info_gate() {
        detail::node_info_gate = nullptr;
    }

    bool node_info_token_was_canceled() {
        return detail::node_info_token_canceled;
    }

    u32 drain_deferred_resumes() {
        u32 drained = 0;

        for (auto& entry : deferred_resumes) {
            if (!entry.used)
                continue;

            const auto handle = entry.handle;

            entry = {};

            handle.resume();

            ++drained;
        }

        return drained;
    }

    void release_parked(ring::ring_slot& slot) {
        for (u32 i = 0; i < ring::parked_operation_slots; ++i) {
            ring::parked_op& op = slot.park[i];

            if (!op.used)
                continue;

            if (!op.done && op.operation != nullptr) {
                op.operation->request().cancel_device(false,
                                                      core::cancel_reason::shutdown);
                op.operation->request().acknowledge();
                op.operation->release_owner();
            }

            ring::clear_armed(slot, i);
            ring::clear_signalable(slot, i);
            op.clear();
        }
    }
} // namespace astia::io::aio::test_support

namespace astia::io::aio {
    const user_memory_adapter& user_memory() {
        static const user_memory_adapter value = {
            ::astia::io::aio::test_support::detail::user_span_ok,
            ::astia::io::aio::test_support::detail::user_span_writable_ok,
            ::astia::io::aio::test_support::detail::kernel_span_ok,
            ::astia::io::aio::test_support::detail::pin_user_span,
            ::astia::io::aio::test_support::detail::copy_in,
            ::astia::io::aio::test_support::detail::copy_in_string,
            ::astia::io::aio::test_support::detail::copy_out,
            ::astia::io::aio::test_support::detail::realtime_now,
        };

        return value;
    }
} // namespace astia::io::aio

namespace astia::io::aio::ring {
    namespace {
        std::recursive_mutex host_ring_mutex;
    }

    void ring_lock::acquire() {
        const u32 cpu = arch::cpu::current_index();

        host_ring_mutex.lock();

        if (cpu < cpu_slots)
            ++depth[cpu];
    }

    void ring_lock::release() {
        const u32 cpu = arch::cpu::current_index();

        if (cpu < cpu_slots && depth[cpu] != 0)
            --depth[cpu];

        host_ring_mutex.unlock();
    }

    ring_guard::ring_guard(ring_lock& value) : _lock(value) {
        _lock.acquire();
    }

    ring_guard::~ring_guard() {
        if (_held)
            _lock.release();
    }

    void ring_guard::unlock() {
        if (_held) {
            _lock.release();

            _held = false;
        }
    }

    void ring_guard::release_lock() {
        if (_held) {
            _lock.release();

            _held = false;
        }
    }

    bool cq_post(ring_slot& slot, u64 user_data, i32 result) {
        ring_guard     guard(slot.cq_lock);
        astia_rings*   ring = reinterpret_cast<astia_rings*>(slot.map);
        astia_cq_ring* cq   = astia_rings_cq(ring);

        const u32 head =
            astia::atomic_ref<u32>(cq->head).load(astia::memory_order::acquire);
        const u32 tail =
            astia::atomic_ref<u32>(cq->tail).load(astia::memory_order::relaxed);

        if (tail - head >= cq->entries - slot.cq_reserved)
            return false;

        astia_rings_cqes(ring)[tail & cq->mask] = {user_data, result, 0};

        astia::atomic_ref<u32>(cq->tail).store(tail + 1, astia::memory_order::release);

        return true;
    }

    bool cq_post(astia_rings* ring, u64 user_data, i32 result) {
        astia_cq_ring* cq   = astia_rings_cq(ring);
        astia_cqe*     cqes = astia_rings_cqes(ring);

        const u32 head =
            astia::atomic_ref<u32>(cq->head).load(astia::memory_order::acquire);
        const u32 tail =
            astia::atomic_ref<u32>(cq->tail).load(astia::memory_order::relaxed);

        if (tail - head >= cq->entries)
            return false;

        cqes[tail & cq->mask] = {user_data, result, 0};

        astia::atomic_ref<u32>(cq->tail).store(tail + 1, astia::memory_order::release);

        return true;
    }

    bool cq_post_guarded(astia_rings* ring, u64 user_data, i32 result) {
        return cq_post(ring, user_data, result);
    }

    bool cq_reserve(ring_slot& slot, const astia_rings* ring, u32 count,
                    cq_reservation& reservation) {
        ring_guard guard(slot.cq_lock);

        if (ring == nullptr)
            return false;

        astia_cq_ring* cq = astia_rings_cq(const_cast<astia_rings*>(ring));

        const u32 head =
            astia::atomic_ref<u32>(cq->head).load(astia::memory_order::acquire);
        const u32 tail =
            astia::atomic_ref<u32>(cq->tail).load(astia::memory_order::relaxed);

        if (tail - head + slot.cq_reserved + count > cq->entries)
            return false;

        slot.cq_reserved += count;
        reservation.slot      = &slot;
        reservation.ring      = const_cast<astia_rings*>(ring);
        reservation.remaining = count;

        return true;
    }

    bool cq_post_reserved(cq_reservation& reservation, u64 user_data, i32 result) {
        if (reservation.slot == nullptr || reservation.remaining == 0)
            return false;

        ring_slot& slot = *reservation.slot;

        ring_guard     guard(slot.cq_lock);
        astia_rings*   ring = reservation.ring;
        astia_cq_ring* cq   = astia_rings_cq(ring);

        const u32 head =
            astia::atomic_ref<u32>(cq->head).load(astia::memory_order::acquire);
        const u32 tail =
            astia::atomic_ref<u32>(cq->tail).load(astia::memory_order::relaxed);

        if (tail - head >= cq->entries)
            return false;

        astia_rings_cqes(ring)[tail & cq->mask] = {user_data, result, 0};

        astia::atomic_ref<u32>(cq->tail).store(tail + 1, astia::memory_order::release);
        --slot.cq_reserved;
        --reservation.remaining;

        return true;
    }

    void cq_release(cq_reservation& reservation) {
        if (reservation.slot == nullptr || reservation.remaining == 0)
            return;

        ring_guard guard(reservation.slot->cq_lock);

        reservation.slot->cq_reserved -= reservation.remaining;
        reservation.remaining = 0;
        reservation.slot      = nullptr;
        reservation.ring      = nullptr;
    }

    bool cq_has_capacity(const ring_slot&, const astia_rings* ring, u32 count) {
        if (ring == nullptr)
            return false;

        astia_cq_ring* cq = astia_rings_cq(const_cast<astia_rings*>(ring));

        if (count > cq->entries)
            return false;

        const u32 head = astia::atomic_ref(cq->head).load(astia::memory_order::acquire);
        const u32 tail = astia::atomic_ref(cq->tail).load(astia::memory_order::relaxed);

        return tail - head <= cq->entries - count;
    }

    u32 ready_generation() {
        return ++::astia::io::aio::test_support::detail::generation_value;
    }

    void publish_waiter_hint(const ring_slot&, u32, const fs::file*) {}
} // namespace astia::io::aio::ring

namespace astia::io::aio::test_support {
    namespace detail {
        constexpr u32 tracked_devices = 8;

        struct device_ready_record {
            const ::astia::io::aio::io_device* device = nullptr;
            u32                                count  = 0;
        };

        device_ready_record device_ready_records[tracked_devices];
        u32                 device_ready_calls = 0;

        void note_device_ready(const ::astia::io::aio::io_device* device) {
            if (device == nullptr)
                return;

            ++device_ready_calls;

            for (device_ready_record& record : device_ready_records) {
                if (record.device == device) {
                    ++record.count;

                    return;
                }
            }

            for (device_ready_record& record : device_ready_records) {
                if (record.device == nullptr) {
                    record = {device, 1};

                    return;
                }
            }
        }
    } // namespace detail

    u32 device_ready_count() {
        return detail::device_ready_calls;
    }

    u32 device_ready_count(const fs::file* device) {
        for (const auto& record : detail::device_ready_records) {
            if (record.device == device)
                return record.count;
        }

        return 0;
    }
} // namespace astia::io::aio::test_support

namespace astia::io::aio {
    void io_device_ready_context(const io_device* dev) {
        test_support::detail::note_device_ready(dev);
    }
} // namespace astia::io::aio

namespace astia::sys {
    void io_device_ready_context(const ::astia::io::aio::io_device* dev) {
        ::astia::io::aio::test_support::detail::note_device_ready(dev);
    }
} // namespace astia::sys

namespace astia::arch {
    u64 timer_ticks() {
        return ::astia::io::aio::test_support::detail::timer_ticks_value;
    }

    u32 timer_hz() {
        return static_cast<u32>(::astia::io::aio::test_support::detail::timer_hz_value);
    }

    u64 timer_ticks();

    u64 timer_ns() {
        const u32 hz = timer_hz();

        return hz == 0 ? 0 : (timer_ticks() * 1'000'000'000ull) / hz;
    }

    u32 timer_resolution_ns() {
        const u32 hz = timer_hz();

        return hz == 0 ? 0 : (1'000'000'000u + hz - 1) / hz;
    }
} // namespace astia::arch

namespace astia::core {
    bool schedule_resume(std::coroutine_handle<> continuation, u64 generation) {
        using namespace ::astia::io::aio::test_support::detail;

        if (!defer_resumes_value)
            return false;

        for (auto& entry : deferred_resumes) {
            if (entry.used)
                continue;

            entry = {continuation, generation, true};

            return true;
        }

        return false;
    }

    void cancel_resume(std::coroutine_handle<> continuation, u64 generation) {
        using namespace ::astia::io::aio::test_support::detail;

        for (auto& entry : deferred_resumes) {
            if (entry.used && entry.handle == continuation &&
                entry.generation == generation) {
                entry = {};

                return;
            }
        }
    }
} // namespace astia::core

namespace astia::mm::heap {
    optional<u8*> alloc(usz bytes) {
        if (bytes == 0)
            return error_t::einval;

        void* value = std::malloc(bytes);
        if (value == nullptr)
            return error_t::enomem;

        return static_cast<u8*>(value);
    }

    void free(void* value) {
        std::free(value);
    }
} // namespace astia::mm::heap

namespace astia::mm {
    iovec::iovec(iovec&& other) noexcept {
        for (usz i = 0; i < other._count; ++i) {
            _segments[i].base   = other._segments[i].base;
            _segments[i].offset = other._segments[i].offset;
            _segments[i].length = other._segments[i].length;
        }

        _count           = other._count;
        _total           = other._total;
        _index           = other._index;
        _offset          = other._offset;
        _remaining       = other._remaining;
        other._count     = 0;
        other._total     = 0;
        other._index     = 0;
        other._offset    = 0;
        other._remaining = 0;
    }

    iovec& iovec::operator=(iovec&& other) noexcept {
        if (this != &other) {
            release();

            for (usz i = 0; i < other._count; ++i) {
                _segments[i].base   = other._segments[i].base;
                _segments[i].offset = other._segments[i].offset;
                _segments[i].length = other._segments[i].length;
            }

            _count           = other._count;
            _total           = other._total;
            _index           = other._index;
            _offset          = other._offset;
            _remaining       = other._remaining;
            other._count     = 0;
            other._total     = 0;
            other._index     = 0;
            other._offset    = 0;
            other._remaining = 0;
        }

        return *this;
    }

    void iovec::release() {
        _count     = 0;
        _total     = 0;
        _index     = 0;
        _offset    = 0;
        _remaining = 0;
    }

    usz iovec::bytes() const {
        return _total;
    }

    bool iovec::done() const {
        return _remaining == 0;
    }

    void* iovec::window() const {
        if (_remaining == 0 || _index >= _count)
            return nullptr;

        const pinned_segment& segment = _segments[_index];

        if (segment.frames.valid())
            return nullptr;

        return segment.base + segment.offset + _offset;
    }

    u64 iovec::physical() {
        return allocator::invalid_frame;
    }

    usz iovec::chunk() const {
        if (_remaining == 0 || _index >= _count)
            return 0;

        const pinned_segment& segment = _segments[_index];

        const usz left = segment.length - _offset;

        return left < _remaining ? left : _remaining;
    }

    usz iovec::advance(usz bytes) {
        usz moved = 0;

        while (moved < bytes && _remaining != 0 && _index < _count) {
            const usz take = chunk();
            if (take == 0)
                break;

            const usz step = take < bytes - moved ? take : bytes - moved;

            _offset += step;
            _remaining -= step;
            moved += step;

            if (_offset == _segments[_index].length) {
                ++_index;

                _offset = 0;
            }
        }

        return moved;
    }

    bool iovec::append_kernel(void* address, usz length) {
        if (_count >= max_segments || length == 0)
            return _count < max_segments;

        pinned_segment& segment = _segments[_count];

        segment.base   = static_cast<u8*>(address);
        segment.offset = 0;
        segment.length = length;

        ++_count;

        _total += length;
        _remaining += length;

        return true;
    }
} // namespace astia::mm

namespace astia::proc {
    process* current_process() {
        return ::astia::io::aio::test_support::detail::current;
    }

    // dispatch.hpp's file_size_limit_for() calls get_rlimit() from the AIO
    // write and ftruncate handlers.  Host AIO tests link dispatch.cpp and
    // fs_io.cpp but not process.cpp, so report an unlimited default here.
    i64 process::get_rlimit(i32, astia_rlimit* out) const {
        if (out == nullptr)
            return -EFAULT;

        *out = astia_rlimit{~u64{0}, ~u64{0}};

        return 0;
    }

    i64 process::seteuid(u32 value) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        if (_euid != 0 && value != _uid && value != _euid)
            return -EPERM;

        _euid = value;

        return 0;
    }

    i64 process::setegid(u32 value) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        if (_egid != 0 && value != _gid && value != _egid)
            return -EPERM;

        _egid = value;

        return 0;
    }

    i64 acquire_controlling_terminal(const mm::shptr<fs::open_file>&) {
        return 0;
    }

    bool has_controlling_terminal() {
        return false;
    }

    mm::shptr<fs::open_file> process::descriptor(fd_t fd) const {
        if (!::astia::io::aio::test_support::is_valid_fd(fd.value))
            return {};

        return ::astia::io::aio::test_support::detail::descriptors[fd.value].file;
    }

    bool process::set_descriptor(fd_t fd, const mm::shptr<fs::open_file>& value) {
        return set_descriptor(fd, value, 0);
    }

    bool process::set_descriptor(fd_t fd, const mm::shptr<fs::open_file>& value,
                                 u32 flags) {
        if (!::astia::io::aio::test_support::is_valid_fd(fd.value))
            return false;

        ::astia::io::aio::test_support::detail::descriptors[fd.value].file  = value;
        ::astia::io::aio::test_support::detail::descriptors[fd.value].flags = flags;

        return true;
    }

    bool process::clear_descriptor(fd_t fd) {
        if (!::astia::io::aio::test_support::is_valid_fd(fd.value))
            return false;

        ::astia::io::aio::test_support::detail::descriptors[fd.value] = {};

        return true;
    }

    optional<fd_t> process::allocate_descriptor(const mm::shptr<fs::open_file>& value,
                                                u32                             flags) {
        if (!value)
            return error_t::emfile;

        for (i32 fd = 0; fd < static_cast<i32>(max_process_fds); ++fd) {
            if (!::astia::io::aio::test_support::detail::descriptors[fd].file) {
                ::astia::io::aio::test_support::detail::descriptors[fd].file  = value;
                ::astia::io::aio::test_support::detail::descriptors[fd].flags = flags;

                return fd_t{fd};
            }
        }

        return error_t::emfile;
    }

    optional<fd_t> process::duplicate_descriptor(fd_t old_fd) {
        return duplicate_descriptor(old_fd, fd_t{0}, 0);
    }

    optional<fd_t> process::duplicate_descriptor(fd_t old_fd, fd_t minimum, u32 flags) {
        if (!::astia::io::aio::test_support::is_valid_fd(old_fd.value) ||
            !::astia::io::aio::test_support::detail::descriptors[old_fd.value].file)
            return error_t::ebadf;

        for (i32 fd = minimum.value; fd < static_cast<i32>(max_process_fds); ++fd) {
            if (!::astia::io::aio::test_support::detail::descriptors[fd].file) {
                ::astia::io::aio::test_support::detail::descriptors[fd].file =
                    ::astia::io::aio::test_support::detail::descriptors[old_fd.value]
                        .file;
                ::astia::io::aio::test_support::detail::descriptors[fd].flags = flags;

                return fd_t{fd};
            }
        }

        return error_t::emfile;
    }

    u32 process::descriptor_flags(fd_t fd) const {
        if (!::astia::io::aio::test_support::is_valid_fd(fd.value))
            return 0;

        return ::astia::io::aio::test_support::detail::descriptors[fd.value].flags;
    }

    bool process::set_descriptor_flags(fd_t fd, u32 flags) {
        if (!::astia::io::aio::test_support::is_valid_fd(fd.value) ||
            !::astia::io::aio::test_support::detail::descriptors[fd.value].file)
            return false;

        ::astia::io::aio::test_support::detail::descriptors[fd.value].flags = flags;

        return true;
    }

    optional<fd_t> process::duplicate_descriptor_to(fd_t old_fd, fd_t new_fd) {
        if (!::astia::io::aio::test_support::is_valid_fd(old_fd.value) ||
            !::astia::io::aio::test_support::is_valid_fd(new_fd.value) ||
            !::astia::io::aio::test_support::detail::descriptors[old_fd.value].file)
            return error_t::ebadf;

        ::astia::io::aio::test_support::detail::descriptors[new_fd.value].file =
            ::astia::io::aio::test_support::detail::descriptors[old_fd.value].file;
        ::astia::io::aio::test_support::detail::descriptors[new_fd.value].flags =
            ::astia::io::aio::test_support::detail::descriptors[old_fd.value].flags;

        return new_fd;
    }

    i64 process::compose_path(const char* path, span<char> buffer) const {
        if (path == nullptr || buffer.null() || buffer.empty())
            return -EINVAL;

        usz length = 0;

        while (path[length] != '\0') {
            ++length;
        }

        if (length + 1 > buffer.length())
            return -ENAMETOOLONG;

        for (usz i = 0; i <= length; ++i) {
            buffer[i] = path[i];
        }

        return static_cast<i64>(length);
    }

    i64 process::compose_path_at(fd_t dirfd, const char* path, span<char> buffer) const {
        if (path == nullptr || buffer.null() || buffer.empty())
            return -EINVAL;

        if (path[0] == '/' || dirfd.value == AT_FDCWD)
            return compose_path(path, buffer);

        auto directory = descriptor(dirfd);
        if (!directory)
            return -EBADF;

        const char* base = directory->path();

        if (base == nullptr || !directory->mode().is_directory())
            return -ENOTDIR;

        usz length = 0;

        while (base[length] != '\0') {
            ++length;
        }

        usz suffix = 0;

        while (path[suffix] != '\0') {
            ++suffix;
        }

        if (length + suffix + 2 > buffer.length())
            return -ENAMETOOLONG;

        for (usz i = 0; i < length; ++i) {
            buffer[i] = base[i];
        }

        if (length == 0 || buffer[length - 1] != '/')
            buffer[length++] = '/';

        for (usz i = 0; i <= suffix; ++i) {
            buffer[length + i] = path[i];
        }

        return static_cast<i64>(length + suffix);
    }

    i64 process::resolve_path_sync(const char* path, span<char> buffer,
                                   bool follow_final) const {
        ::astia::io::aio::test_support::detail::resolve_follow_final_value = follow_final;

        if (buffer.null() || buffer.empty())
            return -EINVAL;

        if (::astia::io::aio::test_support::detail::resolve_error_value != 0)
            return ::astia::io::aio::test_support::detail::resolve_error_value;

        return ::astia::io::aio::test_support::detail::resolve_in_root(
            ::astia::io::aio::test_support::detail::process_root_value,
            ::astia::io::aio::test_support::detail::process_cwd_value, path,
            buffer.data(), buffer.size());
    }

    i64 process::resolve_path_at_sync(fd_t dirfd, const char* path, span<char> buffer,
                                      bool follow_final) const {
        if (path == nullptr || buffer.null() || buffer.empty())
            return -EINVAL;

        if (path[0] == '\0')
            return -ENOENT;

        ::astia::io::aio::test_support::detail::resolve_follow_final_value = follow_final;

        if (::astia::io::aio::test_support::detail::resolve_error_value != 0)
            return ::astia::io::aio::test_support::detail::resolve_error_value;

        if (path[0] == '/' || dirfd.value == AT_FDCWD)
            return compose_path(path, buffer);

        return compose_path_at(dirfd, path, buffer);
    }

    core::task<i64> process::resolve_path_at(fd_t dirfd, const char* path,
                                             span<char> buffer, bool follow_final,
                                             core::cltoken) const {
        co_return resolve_path_at_sync(dirfd, path, buffer, follow_final);
    }

    i64 process::copy_root(span<char> buffer) const {
        if (buffer.null() || buffer.empty())
            return -EINVAL;

        const char* root = ::astia::io::aio::test_support::detail::process_root_value;

        usz length = 0;

        while (root[length] != '\0') {
            if (length + 1 >= buffer.size())
                return -ERANGE;

            buffer[length] = root[length];

            ++length;
        }

        buffer[length] = '\0';

        return static_cast<i64>(length + 1);
    }

    bool process::in_group(gid_t group) const {
        if (group.value == _egid)
            return true;

        for (u32 i = 0; i < _group_count; ++i) {
            if (_groups[i] == group)
                return true;
        }

        return false;
    }
} // namespace astia::proc

namespace astia::fs {
#ifdef ASTIA_AIO_TEST_REAL_UNIX_SOCKETS
    open_file::~open_file() {
        if (_parent)
            _parent->close(_flags);
    }
#else
    open_file::~open_file() {}
#endif

    void open_file::set_path(const char* path) {
        if (path == nullptr)
            return;

        auto* storage = new (std::nothrow) detail::path_buffer;
        if (storage == nullptr) {
            _path = {};

            return;
        }

        u32 i = 0;

        for (; i + 1 < path_max && path[i] != '\0'; ++i) {
            storage->text[i] = path[i];
        }

        storage->text[i] = '\0';

        _path = mm::shptr<detail::path_buffer>(storage);
    }

    long open_file::reserve_append(u32, u64* offset) {
        if (offset == nullptr)
            return -EINVAL;

        *offset = 0;

        return 0;
    }

    void open_file::commit_append(u64, long) {}

    file_mode open_file::mode() const {
        return _parent ? _parent->mode() : _mode;
    }

    u32 open_file::poll(u32 events) const {
        if (!_parent)
            return 0;

        auto contract = _parent->as_pollable();
        if (contract)
            return contract->poll(events, _flags);

        u32 ready = 0;

        if (_parent->as_readable())
            ready |= POLLIN;

        if (_parent->as_writable())
            ready |= POLLOUT;

        return ready & events;
    }

    long open_file::submit(io::request& request) {
        return _parent ? _parent->submit(request) : -EBADF;
    }

    long open_file::size() const {
        return _parent ? _parent->size() : -EBADF;
    }

    long open_file::truncate_sync(u64 length) {
        if (!_parent)
            return -EBADF;

        auto contract = _parent->as_truncatable();
        if (!contract)
            return -EINVAL;

        auto result = detail::await_now(contract->truncate(length, {}));

        return result ? static_cast<long>(result.value) : error_errno(result.error);
    }

    core::task<long> open_file::truncate(u64 length) {
        if (!_parent)
            co_return -EBADF;

        auto contract = _parent->as_truncatable();
        if (!contract)
            co_return -EINVAL;

        auto result = co_await contract->truncate(length, {});

        co_return result ? static_cast<long>(result.value) : error_errno(result.error);
    }

    core::task<long> open_file::fallocate(u64 offset, u64 length, u32 mode) {
        if (!_parent)
            co_return -EBADF;

        auto contract = _parent->as_truncatable();
        if (!contract)
            co_return -EINVAL;

        auto result = co_await contract->fallocate(offset, length, mode, {});

        co_return result ? static_cast<long>(result.value) : error_errno(result.error);
    }

    long open_file::ioctl(u64 request, void* argument, usz size) {
        if (!_parent)
            return -EBADF;

        auto contract = _parent->as_ioctlable();
        if (!contract)
            return -ENOTTY;

        auto result = detail::await_now(contract->ioctl(request, argument, size, {}));

        return result ? static_cast<long>(result.value) : error_errno(result.error);
    }

    bool open_file::ioctl_layout(u64 request, fs::ioctl_layout& layout) const {
        if (!_parent)
            return false;

        auto contract = _parent->as_ioctlable();

        return contract ? contract->ioctl_layout(request, layout) : false;
    }

    long open_file::ioctl_with_user(u64 request, void* argument, usz size,
                                    fs::ioctl_user_access& access, core::cltoken token) {
        if (!_parent)
            return -EBADF;

        auto contract = _parent->as_ioctlable();
        if (!contract)
            return -ENOTTY;

        auto result = detail::await_now(
            contract->ioctl_with_user(request, argument, size, access, token));

        return result ? static_cast<long>(result.value) : error_errno(result.error);
    }

    long open_file::acquire_controlling_terminal(i32 group) {
        return _parent ? _parent->acquire_controlling_terminal(group) : -EBADF;
    }

    file_timestamps open_file::timestamps() const {
        return _parent ? _parent->timestamps() : file_timestamps{};
    }

    u64 open_file::mtime_sec() const {
        return _parent ? _parent->mtime_sec() : 0;
    }

    u64 open_file::mtime_nsec() const {
        return _parent ? _parent->mtime_nsec() : 0;
    }

    long open_file::chmod(file_permissions permissions) {
        return _parent ? _parent->chmod(permissions) : -EBADF;
    }

    mm::shptr<open_file> open(const char*, u32, long* error) {
        if (::astia::io::aio::test_support::detail::open_error_value != 0) {
            if (error != nullptr)
                *error = ::astia::io::aio::test_support::detail::open_error_value;

            return {};
        }

        return ::astia::io::aio::test_support::open_file_value;
    }

    mm::shptr<open_file> open_directory(const char*) {
        if (::astia::io::aio::test_support::detail::open_error_value != 0)
            return {};

        return ::astia::io::aio::test_support::open_file_value;
    }

    mm::shptr<open_file> open_path_sync(const char* path, u32 flags, long* error) {
        ++::astia::io::aio::test_support::detail::open_path_call_count;

        return open(path, flags, error);
    }

    mm::shptr<open_file> open_verified_sync(const char* path, u32 flags,
                                            const node_identity& expected, long* error) {
        const u32 device = node_device(path);

        if (expected.device != 0 && device != 0 && device != expected.device) {
            if (error != nullptr)
                *error = -EAGAIN;

            return {};
        }

        auto result = open(path, flags, error);
        if (!result)
            return {};

        const u64 inode = node_inode(*result);

        if (expected.inode != 0 && inode != 0 && inode != expected.inode) {
            if (error != nullptr)
                *error = -EAGAIN;

            return {};
        }

        return result;
    }

    mm::shptr<open_file> open_directory_verified_sync(const char*          path,
                                                      const node_identity& expected,
                                                      long*                error) {
        if (node_type_sync(path) != file_type::directory) {
            if (error != nullptr)
                *error = -ENOTDIR;

            return {};
        }

        auto result = open_directory(path);
        if (!result) {
            if (error != nullptr && *error == 0)
                *error = ::astia::io::aio::test_support::detail::open_error_value != 0
                             ? ::astia::io::aio::test_support::detail::open_error_value
                             : -EIO;

            return {};
        }

        const node_identity current = node_identity_of_sync(path);

        if (expected.device != 0 && current.device != expected.device) {
            if (error != nullptr)
                *error = -EAGAIN;

            return {};
        }

        if (expected.inode != 0 && current.inode != expected.inode) {
            if (error != nullptr)
                *error = -EAGAIN;

            return {};
        }

        return result;
    }

    mm::shptr<open_file> open_creating_sync(const char* path, u32 flags,
                                            const creation_attributes& attributes,
                                            long*                      error) {
        auto& record = ::astia::io::aio::test_support::detail::last_creation_record;

        record            = {};
        record.called     = true;
        record.attributes = attributes;

        ::astia::io::aio::test_support::detail::copy_text(record.path, sizeof record.path,
                                                          path != nullptr ? path : "");

        return open_path_sync(path, flags, error);
    }

    mm::shptr<open_file>
    open_creating_verified_sync(const char* path, u32 flags,
                                const node_identity&       expected,
                                const creation_attributes& attributes, long* error) {
        auto& record = ::astia::io::aio::test_support::detail::last_creation_record;

        record            = {};
        record.called     = true;
        record.attributes = attributes;

        ::astia::io::aio::test_support::detail::copy_text(record.path, sizeof record.path,
                                                          path != nullptr ? path : "");

        return open_verified_sync(path, flags, expected, error);
    }

    bool read_only_path(const char*) {
        return ::astia::io::aio::test_support::detail::read_only_value;
    }

    long resolve_path_sync(const char* path, char* buffer, u32 capacity, bool) {
        if (path == nullptr || buffer == nullptr)
            return -EINVAL;

        usz length = 0;

        while (path[length] != '\0') {
            ++length;
        }

        if (length + 1 > capacity)
            return -ENAMETOOLONG;

        for (usz i = 0; i <= length; ++i) {
            buffer[i] = path[i];
        }

        return 0;
    }

    file_type node_type_sync(const char* path) {
        return path == nullptr ? file_type::unknown
                               : ::astia::io::aio::test_support::detail::node_mode.type();
    }

    file_mode node_mode(const char* path) {
        if (path == nullptr)
            return {};

        auto* entry = ::astia::io::aio::test_support::detail::find_override(path, false);

        return entry != nullptr && entry->mode_set
                   ? entry->mode
                   : ::astia::io::aio::test_support::detail::node_mode;
    }

    uid_t node_uid(const char* path) {
        auto* entry = ::astia::io::aio::test_support::detail::find_override(path, false);

        return entry != nullptr && entry->owner_set ? entry->uid : uid_t{};
    }

    gid_t node_gid(const char* path) {
        auto* entry = ::astia::io::aio::test_support::detail::find_override(path, false);

        return entry != nullptr && entry->owner_set ? entry->gid : gid_t{};
    }

    file_timestamps node_timestamps(const char*) {
        return {};
    }

    core::task<file_type> node_type(const char* path, core::cltoken) {
        co_return node_type_sync(path);
    }

    core::task<long> read_symlink(const char* path, char* buffer, u32 capacity,
                                  core::cltoken) {
        co_return read_symlink_sync(path, buffer, capacity);
    }

    core::task<long> node_info(const char* path, node_metadata& info,
                               core::cltoken token) {
        if (::astia::io::aio::test_support::detail::node_info_gate != nullptr) {
            auto* gate = ::astia::io::aio::test_support::detail::node_info_gate;

            ::astia::io::aio::test_support::detail::node_info_gate = nullptr;

            const auto waited = co_await *gate;

            if (!waited)
                co_return waited.error;
        }

        ::astia::io::aio::test_support::detail::node_info_token_canceled =
            token.canceled();

        info.mode       = node_mode(path);
        info.type       = info.mode.type();
        info.inode      = node_inode(path);
        info.device     = node_device(path);
        info.nlink      = 1;
        info.uid        = node_uid(path);
        info.gid        = node_gid(path);
        info.timestamps = node_timestamps(path);

        co_return info.mode.exists() ? 0 : -ENOENT;
    }

    core::task<mm::shptr<open_file>> open_path(const char* path, u32 flags, long* error,
                                               core::cltoken) {
        co_return open_path_sync(path, flags, error);
    }

    u32 node_device(const char* path) {
        auto* entry = ::astia::io::aio::test_support::detail::find_override(path, false);

        return entry != nullptr && entry->identity_set ? entry->device : 0u;
    }

    u32 node_device(const open_file& handle) {
        return node_device(handle.path());
    }

    u64 node_inode(const char* path) {
        auto* entry = ::astia::io::aio::test_support::detail::find_override(path, false);

        return entry != nullptr && entry->identity_set ? entry->inode : 0ull;
    }

    u64 node_inode(const open_file& handle) {
        const u64 inode = handle.parent() ? handle.parent()->inode() : 0;

        return inode != 0 ? inode : node_inode(handle.path());
    }

    node_identity node_identity_of_sync(const char* path) {
        return {node_device(path), node_inode(path)};
    }

    long chmod_path_sync(const char* path, file_permissions permissions) {
        auto& record = ::astia::io::aio::test_support::detail::last_chmod_path_record;

        record = {};

        ::astia::io::aio::test_support::detail::copy_text(record.path, sizeof record.path,
                                                          path != nullptr ? path : "");

        record.called      = true;
        record.permissions = permissions;

        return 0;
    }

    long chmod_verified_sync(const char* path, const node_identity& expected,
                             file_permissions permissions) {
        const node_identity current = node_identity_of_sync(path);

        if (expected.device != 0 && current.device != expected.device)
            return -EAGAIN;

        if (expected.inode != 0 && current.inode != expected.inode)
            return -EAGAIN;

        return chmod_path_sync(path, permissions);
    }

    long chown_path_sync(const char* path, uid_t uid, gid_t gid, bool follow_final) {
        ::astia::io::aio::test_support::detail::last_chown_path_record = {true, uid, gid,
                                                                          follow_final};

        // Apply the change to the recorded node so tests can tell whether a
        // mutation reached the replacement instead of the checked node.
        auto* entry = ::astia::io::aio::test_support::detail::find_override(path, false);

        if (entry != nullptr) {
            entry->uid       = uid;
            entry->gid       = gid;
            entry->owner_set = true;
        }

        return 0;
    }

    long chown_verified_sync(const char* path, const node_identity& expected, uid_t uid,
                             gid_t gid) {
        const node_identity current = node_identity_of_sync(path);

        if (expected.device != 0 && current.device != expected.device)
            return -EAGAIN;

        if (expected.inode != 0 && current.inode != expected.inode)
            return -EAGAIN;

        return chown_path_sync(path, uid, gid, true);
    }

    long touch_path_sync(const char* path, const file_timestamps& times,
                         bool follow_final) {
        auto& record = ::astia::io::aio::test_support::detail::touch_value;

        record = {};

        ::astia::io::aio::test_support::detail::copy_path(record.path,
                                                          path != nullptr ? path : "");

        record.times                                              = times;
        record.follow_final                                       = follow_final;
        ::astia::io::aio::test_support::detail::touch_value_valid = true;

        return 0;
    }

    long make_directory_sync(const char* path, const creation_attributes& attributes) {
        auto& record = ::astia::io::aio::test_support::detail::last_mkdir_record;

        record            = {};
        record.called     = true;
        record.attributes = attributes;

        ::astia::io::aio::test_support::detail::copy_text(record.path, fs::path_max,
                                                          path != nullptr ? path : "");

        // Mirror tmpfs: a name that already exists is refused, so a
        // replacement planted after the handler's checks is never adopted.
        auto* existing =
            ::astia::io::aio::test_support::detail::find_override(path, false);

        return existing != nullptr && existing->mode_set ? -EEXIST : 0;
    }

    long make_fifo_sync(const char* path, const creation_attributes& attributes) {
        auto& record = ::astia::io::aio::test_support::detail::last_mkfifo_record;

        record            = {};
        record.called     = true;
        record.attributes = attributes;

        ::astia::io::aio::test_support::detail::copy_text(record.path, fs::path_max,
                                                          path != nullptr ? path : "");

        auto* existing =
            ::astia::io::aio::test_support::detail::find_override(path, false);

        return existing != nullptr && existing->mode_set ? -EEXIST : 0;
    }

    long remove_path_sync(const char* path, bool directory) {
        auto& record = ::astia::io::aio::test_support::detail::last_remove_path_record;

        record = {};

        if (path != nullptr)
            ::astia::io::aio::test_support::detail::copy_text(record.path, fs::path_max,
                                                              path);

        record.directory = directory;
        record.called    = true;

        return 0;
    }

    long remove_path_verified_sync(const char* path, bool directory,
                                   const node_identity& expected) {
        const node_identity current = node_identity_of_sync(path);

        if (expected.device != 0 && current.device != expected.device)
            return -EAGAIN;

        if (expected.inode != 0 && current.inode != 0 && current.inode != expected.inode)
            return -EAGAIN;

        return remove_path_sync(path, directory);
    }

    long rename_path_sync(const char* old_path, const char* new_path) {
        auto& record = ::astia::io::aio::test_support::detail::last_rename_path_record;

        record = {};

        if (old_path != nullptr)
            ::astia::io::aio::test_support::detail::copy_text(record.old_path,
                                                              fs::path_max, old_path);

        if (new_path != nullptr)
            ::astia::io::aio::test_support::detail::copy_text(record.new_path,
                                                              fs::path_max, new_path);

        record.called = true;

        return 0;
    }

    long rename_path_verified_sync(const char* old_path, const char* new_path,
                                   const node_identity& expected) {
        const node_identity current = node_identity_of_sync(old_path);

        if (expected.device != 0 && current.device != expected.device)
            return -EAGAIN;

        if (expected.inode != 0 && current.inode != 0 && current.inode != expected.inode)
            return -EAGAIN;

        return rename_path_sync(old_path, new_path);
    }

    long link_path_sync(const char* old_path, const char* new_path, bool follow_old) {
        auto& record = ::astia::io::aio::test_support::detail::last_link_record;

        record = {};

        if (old_path != nullptr)
            ::astia::io::aio::test_support::detail::copy_text(record.old_path,
                                                              fs::path_max, old_path);

        if (new_path != nullptr)
            ::astia::io::aio::test_support::detail::copy_text(record.new_path,
                                                              fs::path_max, new_path);

        record.follow_old = follow_old;
        record.called     = true;

        return 0;
    }

    long make_symlink_sync(const char* target, const char* path,
                           const creation_attributes& attributes) {
        auto& record = ::astia::io::aio::test_support::detail::last_symlink_record;

        record            = {};
        record.called     = true;
        record.attributes = attributes;

        if (target != nullptr)
            ::astia::io::aio::test_support::detail::copy_text(record.target, fs::path_max,
                                                              target);

        if (path != nullptr)
            ::astia::io::aio::test_support::detail::copy_text(record.path, fs::path_max,
                                                              path);

        // Mirror tmpfs: an existing name is refused, so a replacement planted
        // after the handler's checks is never adopted or chowned.
        auto* existing =
            ::astia::io::aio::test_support::detail::find_override(path, false);

        return existing != nullptr && existing->mode_set ? -EEXIST : 0;
    }

    long read_symlink_sync(const char*, char* buffer, u32 capacity) {
        if (buffer == nullptr || capacity == 0)
            return -EINVAL;

        usz length = ::astia::io::aio::test_support::detail::readlink_target_length;
        if (length > capacity)
            length = capacity;

        __builtin_memcpy(buffer, ::astia::io::aio::test_support::detail::readlink_target,
                         length);

        return static_cast<long>(length);
    }

    long read_directory_sync(const char*, u64, char* name, u32 capacity, file_type* type,
                             u64* inode) {
        if (name == nullptr || capacity == 0)
            return -EINVAL;

        name[0] = 'x';
        name[1] = '\0';

        if (type != nullptr)
            *type = ::astia::io::aio::test_support::detail::node_mode.type();

        if (inode != nullptr)
            *inode = ::astia::io::aio::test_support::detail::directory_entry_inode;

        return 1;
    }

    long read_directory_sync(const mm::shptr<open_file>& directory, u64 index, char* name,
                             u32 capacity, file_type* type, u64* inode) {
        if (!directory)
            return -EBADF;

        return read_directory_sync(nullptr, index, name, capacity, type, inode);
    }

    core::task<long> read_directory(const char* path, u64 index, char* name, u32 capacity,
                                    file_type* type, u64* inode, core::cltoken) {
        co_return read_directory_sync(path, index, name, capacity, type, inode);
    }

    core::task<long> read_directory(const mm::shptr<open_file>& directory, u64 index,
                                    char* name, u32 capacity, file_type* type, u64* inode,
                                    core::cltoken) {
        co_return read_directory_sync(directory, index, name, capacity, type, inode);
    }

    core::task<node_identity> node_identity_of(const char* path, core::cltoken) {
        co_return node_identity_of_sync(path);
    }

    core::task<long> make_directory(const char*                path,
                                    const creation_attributes& attributes,
                                    core::cltoken) {
        co_return make_directory_sync(path, attributes);
    }

    core::task<long> make_fifo(const char* path, const creation_attributes& attributes,
                               core::cltoken) {
        co_return make_fifo_sync(path, attributes);
    }

    core::task<long> make_symlink(const char* target, const char* path,
                                  const creation_attributes& attributes, core::cltoken) {
        co_return make_symlink_sync(target, path, attributes);
    }

    core::task<long> remove_path(const char* path, bool directory, core::cltoken) {
        co_return remove_path_sync(path, directory);
    }

    core::task<long> remove_path_verified(const char* path, bool directory,
                                          const node_identity& expected, core::cltoken) {
        co_return remove_path_verified_sync(path, directory, expected);
    }

    core::task<mm::shptr<open_file>> open_verified(const char* path, u32 flags,
                                                   const node_identity& expected,
                                                   long* error, core::cltoken) {
        co_return open_verified_sync(path, flags, expected, error);
    }

    core::task<mm::shptr<open_file>> open_creating(const char* path, u32 flags,
                                                   const creation_attributes& attributes,
                                                   long* error, core::cltoken) {
        co_return open_creating_sync(path, flags, attributes, error);
    }

    core::task<mm::shptr<open_file>>
    open_creating_verified(const char* path, u32 flags, const node_identity& expected,
                           const creation_attributes& attributes, long* error,
                           core::cltoken) {
        co_return open_creating_verified_sync(path, flags, expected, attributes, error);
    }

    core::task<mm::shptr<open_file>>
    open_directory_verified(const char* path, const node_identity& expected, long* error,
                            core::cltoken) {
        co_return open_directory_verified_sync(path, expected, error);
    }

    core::task<long> rename_path(const char* old_path, const char* new_path,
                                 core::cltoken) {
        co_return rename_path_sync(old_path, new_path);
    }

    core::task<long> rename_path_verified(const char* old_path, const char* new_path,
                                          const node_identity& expected, core::cltoken) {
        co_return rename_path_verified_sync(old_path, new_path, expected);
    }

    core::task<long> link_path(const char* old_path, const char* new_path,
                               bool follow_old, core::cltoken) {
        co_return link_path_sync(old_path, new_path, follow_old);
    }

    core::task<long> chmod_path(const char* path, file_permissions permissions,
                                core::cltoken) {
        co_return chmod_path_sync(path, permissions);
    }

    core::task<long> chmod_verified(const char* path, const node_identity& expected,
                                    file_permissions permissions, core::cltoken) {
        co_return chmod_verified_sync(path, expected, permissions);
    }

    core::task<long> chown_path(const char* path, uid_t uid, gid_t gid, bool follow_final,
                                core::cltoken) {
        co_return chown_path_sync(path, uid, gid, follow_final);
    }

    core::task<long> chown_verified(const char* path, const node_identity& expected,
                                    uid_t uid, gid_t gid, core::cltoken) {
        co_return chown_verified_sync(path, expected, uid, gid);
    }

    core::task<long> touch_path(const char* path, const file_timestamps& times,
                                bool follow_final, core::cltoken) {
        co_return touch_path_sync(path, times, follow_final);
    }

    optional<pipe_endpoints> create_pipe() {
        if (!::astia::io::aio::test_support::detail::pipe_read_value ||
            !::astia::io::aio::test_support::detail::pipe_write_value)
            return error_t::emfile;

        return pipe_endpoints{::astia::io::aio::test_support::detail::pipe_read_value,
                              ::astia::io::aio::test_support::detail::pipe_write_value};
    }

#ifndef ASTIA_AIO_TEST_REAL_UNIX_SOCKETS
    long create_unix_socket(mm::shptr<open_file>& out, u32) {
        if (!::astia::io::aio::test_support::detail::socket_value)
            return -EAFNOSUPPORT;

        out = ::astia::io::aio::test_support::detail::socket_value;

        return 0;
    }

    long unix_socketpair(mm::shptr<open_file>& first, mm::shptr<open_file>& second, u32) {
        if (!::astia::io::aio::test_support::detail::socketpair_first ||
            !::astia::io::aio::test_support::detail::socketpair_second)
            return -EMFILE;

        first  = ::astia::io::aio::test_support::detail::socketpair_first;
        second = ::astia::io::aio::test_support::detail::socketpair_second;

        return 0;
    }

    /// The AIO socket path no longer special-cases AF_UNIX; host tests that
    /// exercise OP_SOCKET register this fake factory instead of linking the
    /// production unix_socket.cpp implementation.
    class fake_unix_socketer final : public socketer {
        public:
        u16 family() const override {
            return AF_UNIX;
        }

        u32 type() const override {
            return SOCK_STREAM;
        }

        core::task<mm::shptr<file>> create(u32, core::cltoken) override {
            auto value = ::astia::io::aio::test_support::detail::socket_value;

            if (!value)
                co_return error_t::einval;

            co_return value->parent();
        }
    };

    fake_unix_socketer fake_unix_socketer_value;

    struct fake_unix_registration {
        fake_unix_registration() {
            (void) register_socketer(fake_unix_socketer_value);
        }
    } fake_unix_registration_value;
#endif
} // namespace astia::fs
