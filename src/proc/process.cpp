#include "process.hpp"

#include <astia/api/signal.h>
#include <astia/api/syscalls.h>
#include <astia/api/termios.h>
#include <astia/arch/auxv.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/phys_window.hpp>
#include <astia/mm/share.hpp>

#include "../fs/locks.hpp"
#include "../fs/path_service.hpp"
#include "../ipc/futex.hpp"
#include "../sys/aio.hpp"
#include "events.hpp"
#include "exec/executor.hpp"
#include "exec/hooks.hpp"
#include "limits.hpp"
#include "proc.hpp"
#include "rlimit_policy.hpp"
#include "scheduler.hpp"
#include "search_permission.hpp"
#include "tls_clone.hpp"
#include "tls_slot.hpp"

void* operator new[](astia::usz size, void* where) noexcept;

using logs = astia::log::context<"proc">;

namespace astia::proc {
    core::task<bool>
    process_search_permission_async::allows(const char* directory) const {
        if (directory == nullptr)
            co_return false;

        fs::node_metadata info{};

        auto result = co_await fs::node_info(directory, info);

        if (!result || result.value != 0)
            co_return false;

        co_return _owner.can_search(info.mode, info.uid, info.gid);
    }

    core::task<i64> process::change_directory(const char* path) {
        const process_search_permission_async search(*this);

        auto result = co_await _cwd.change_directory(path, &search);

        co_return result ? result.value : -error_errno(result.error);
    }

    i64 process::change_directory(const fs::open_file& directory) {
        const fs::file_mode mode = directory.mode();

        if (!mode.is_directory())
            return -ENOTDIR;

        const char* path = directory.path();
        if (path == nullptr)
            return -ENOENT;

        if (!directory_searchable(*this, directory))
            return -EACCES;

        return _cwd.bind_directory(
            path, directory_anchor{directory.mount_reference(), directory.inode()});
    }

    i64 process::copy_cwd(span<char> buffer) const {
        return _cwd.copy_cwd(buffer);
    }

    i64 process::copy_root(span<char> buffer) const {
        return _cwd.copy_root(buffer);
    }

    i64 process::compose_path(const char* path, span<char> buffer) const {
        return _cwd.compose_path(path, buffer);
    }

    i64 process::compose_path_at(fd_t dirfd, const char* path, span<char> buffer) const {
        if (path == nullptr || buffer.null() || buffer.empty())
            return -EINVAL;

        if (path[0] == '/')
            return _cwd.compose_path(path, buffer);

        if (dirfd.value == AT_FDCWD)
            return _cwd.compose_path(path, buffer);

        auto directory = descriptor(dirfd);
        if (!directory)
            return -EBADF;

        char base[fs::path_max]{};

        const long base_rc = fs::directory_path(*directory, base, sizeof base);
        if (base_rc < 0)
            return base_rc;

        return _cwd.compose_path_at(base, path, buffer);
    }

    i64 process::resolve_path_sync(const char* path, span<char> buffer,
                                   bool follow_final) const {
        return _cwd.resolve_path_sync(path, buffer, follow_final);
    }

    core::task<i64> process::resolve_path(const char* path, span<char> buffer,
                                          bool follow_final, core::cltoken token) const {
        auto result = co_await _cwd.resolve_path(path, buffer, follow_final, token);

        co_return result ? result.value : static_cast<i64>(error_errno(result.error));
    }

    i64 process::resolve_path_at_sync(fd_t dirfd, const char* path, span<char> buffer,
                                      bool follow_final) const {
        if (path == nullptr || buffer.null() || buffer.empty())
            return -EINVAL;

        if (path[0] == '\0')
            return -ENOENT;

        if (path[0] == '/' || dirfd.value == AT_FDCWD)
            return _cwd.resolve_path_sync(path, buffer, follow_final);

        auto directory = descriptor(dirfd);
        if (!directory)
            return -EBADF;

        char base[fs::path_max]{};

        const long base_rc = fs::directory_path(*directory, base, sizeof base);
        if (base_rc < 0)
            return base_rc;

        if (!_cwd.within_root(base))
            return -ENOENT;

        return _cwd.resolve_path_at_sync(base, path, buffer, follow_final);
    }

    core::task<i64> process::resolve_path_at(fd_t dirfd, const char* path,
                                             span<char> buffer, bool follow_final,
                                             core::cltoken token) const {
        if (path == nullptr || buffer.null() || buffer.empty())
            co_return -EINVAL;

        if (path[0] == '\0')
            co_return -ENOENT;

        if (path[0] == '/' || dirfd.value == AT_FDCWD) {
            auto result = co_await _cwd.resolve_path(path, buffer, follow_final, token);

            co_return result ? result.value : static_cast<i64>(error_errno(result.error));
        }

        auto directory = descriptor(dirfd);
        if (!directory)
            co_return -EBADF;

        char base[fs::path_max]{};

        const long base_rc = fs::directory_path(*directory, base, sizeof base);
        if (base_rc < 0)
            co_return base_rc;

        if (!_cwd.within_root(base))
            co_return -ENOENT;

        auto result =
            co_await _cwd.resolve_path_at(base, path, buffer, follow_final, token);

        co_return result ? result.value : static_cast<i64>(error_errno(result.error));
    }

    core::task<i64> process::chroot(const char* path) {
        if (euid() != 0)
            co_return -EPERM;

        if (path == nullptr || path[0] == '\0')
            co_return -ENOENT;

        char canonical[fs::path_max]{};

        auto resolved = co_await _cwd.resolve_path(
            path, span<char>(canonical, sizeof canonical), true);

        const i64 resolve_rc =
            resolved ? resolved.value : static_cast<i64>(error_errno(resolved.error));
        if (resolve_rc < 0)
            co_return resolve_rc;

        fs::node_metadata info{};

        auto metadata = co_await fs::node_info(canonical, info);

        if (!metadata || metadata.value < 0)
            co_return -ENOENT;

        if (info.type != fs::directory_dir)
            co_return -ENOTDIR;

        if (info.mode.exists() &&
            !can_access(info.mode, info.uid, info.gid, fs::permission_bits::execute))
            co_return -EACCES;

        auto opened = co_await fs::open_directory_verified(
            canonical, fs::node_identity{info.device, info.inode});

        if (!opened || !opened.value)
            co_return -ENOENT;

        co_return _cwd.change_root(canonical,
                                   static_cast<mm::shptr<fs::open_file>&&>(opened.value));
    }

    namespace {
        class thread_pointer_buffer {
            public:
            bool allocate(u32 capacity) {
                if (capacity == 0) {
                    _valid = true;

                    return true;
                }

                if constexpr (sizeof(usz) < sizeof(u32)) {
                    if (capacity > static_cast<u32>(~usz{} / sizeof(mm::shptr<thread>))) {
                        _valid = false;

                        return false;
                    }
                }

                auto storage = mm::heap::alloc(sizeof(mm::shptr<thread>) * capacity);
                if (storage) {
                    _values = reinterpret_cast<mm::shptr<thread>*>(storage.value);
                }
                else {
                    _valid = false;

                    return false;
                }

                for (u32 i = 0; i < capacity; ++i) {
                    ::new (&_values[i]) mm::shptr<thread>;
                }

                _capacity = capacity;
                _valid    = true;

                return true;
            }

            ~thread_pointer_buffer() {
                for (u32 i = 0; i < _capacity; ++i) {
                    _values[i].~shptr();
                }

                mm::heap::free(_values);
            }

            bool valid() const {
                return _valid;
            }

            mm::shptr<thread>& operator[](u32 index) {
                return _values[index];
            }

            thread* pointer(u32 index) const {
                return _values[index].get();
            }

            private:
            mm::shptr<thread>* _values   = nullptr;
            u32                _capacity = 0;
            bool               _valid    = true;
        };

        // Process-owned thread and lifecycle state stays on each process's
        // lock.  The waitpid/signal waiter lists have their own IRQ-safe lock: their
        // register-before-scan protocol must remain atomic with interrupts
        // masked, but they do not need to serialize with the thread table.
        core::spinlock process_wait_lock;
        core::spinlock dead_thread_lock;

        inline constexpr u32 dead_capacity = 16;
        // Placement-constructed like the process registry: keeps the
        // global trivially destructible in freestanding code.
        alignas(mm::shptr<thread>) u8
            dead_storage[sizeof(mm::shptr<thread>) * dead_capacity];
        mm::shptr<thread>* dead_queue = nullptr;
        u32                dead_count = 0;

        struct dead_process_node {
            mm::shptr<process> value;
            dead_process_node* next = nullptr;
        };

        dead_process_node* dead_process_head = nullptr;
        dead_process_node* dead_process_tail = nullptr;
    }

    /// Wake a thread that may be parked in an async wait.  The scheduler
    /// wake is still needed for threads parked on a completion, while the
    /// deposit resumes a futex/signal/task waiter on its own stack.
    void wake_blocked(thread* value) {
        if (value == nullptr)
            return;

        (void) value->wake_wait();
        (void) scheduler::wake(value);
    }

    void defer_dead_thread(const mm::shptr<thread>& value) {
        if (!value)
            return;

        arch::interrupt_spinlock_guard guard(dead_thread_lock);

        if (dead_queue == nullptr)
            dead_queue = ::new (dead_storage) mm::shptr<thread>[dead_capacity];

        if (dead_count == dead_capacity) {
            return; // queue full: the thread-table ref keeps it alive
        }

        dead_queue[dead_count++] = value;
    }

    // Reap queued dead threads.  Called from the scheduler only
    // after switching away from a context, where no queued thread
    // can still be running on its own stack.
    void reap_dead_threads() {
        if (dead_queue == nullptr)
            return;

        mm::shptr<thread> pending[dead_capacity];

        u32 count = 0;

        {
            arch::interrupt_spinlock_guard guard(dead_thread_lock);

            for (u32 i = 0; i < dead_count; ++i) {
                pending[i]    = dead_queue[i];
                dead_queue[i] = {};
            }

            count      = dead_count;
            dead_count = 0;
        }

        // Dropping the last reference runs ~thread, which frees the
        // dead thread's kernel stack.  Safe here: the scheduler has
        // already switched away from any context these ran on.
        for (u32 i = 0; i < count; ++i) {
            pending[i] = {};
        }
    }

    bool defer_dead_process(const mm::shptr<process>& value) {
        if (!value)
            return false;

        auto storage = mm::heap::alloc(sizeof(dead_process_node));
        if (!storage)
            return false;

        auto* node = ::new (static_cast<void*>(storage.value)) dead_process_node;

        node->value = value;

        arch::interrupt_spinlock_guard guard(dead_thread_lock);

        if (dead_process_tail == nullptr)
            dead_process_head = node;
        else
            dead_process_tail->next = node;

        dead_process_tail = node;

        return true;
    }

    void reap_dead_processes() {
        dead_process_node* pending = nullptr;

        {
            arch::interrupt_spinlock_guard guard(dead_thread_lock);

            pending           = dead_process_head;
            dead_process_head = nullptr;
            dead_process_tail = nullptr;
        }

        while (pending != nullptr) {
            dead_process_node* next = pending->next;

            pending->value = {};

            pending->~dead_process_node();
            mm::heap::free(pending);

            pending = next;
        }
    }

    namespace {
        usz cstr_length(const char* value, usz limit) {
            usz length = 0;

            while (value != nullptr && value[length] != '\0' && length < limit) {
                ++length;
            }

            return length;
        }

        bool write_user(process* owner, u64 base, u64 top, u64 vaddr, const void* src,
                        usz length) {
            const auto*     bytes = static_cast<const u8*>(src);
            mm::phys_window window;

            if (!window.reserve(1))
                return false;

            while (length != 0) {
#if defined(__mips__)
                if (vaddr < base || vaddr >= top || length > top - vaddr)
                    logs::error("user stack range vaddr=%llx base=%llx top=%llx len=%llu",
                                vaddr, base, top, length);
#endif

                if (vaddr < base || vaddr >= top || length > top - vaddr)
                    return false;

                const u64 page = vaddr & ~mm::page_mask;

                if (owner == nullptr || owner->address_space() == nullptr ||
                    (owner->address_space()->translate(page) ==
                         mm::address_space::invalid &&
                     !owner->cow_fault(page, false))) {
#if defined(__mips__)
                    logs::error("user stack map missing page=%llx", page);
#endif

                    return false;
                }

                const u64 phys = owner->address_space()->translate(page);

                if (!window.remap(0, phys))
                    return false;

                auto* target = static_cast<u8*>(window.address());
                if (target == nullptr) {
#if defined(__mips__)
                    logs::error("user stack phys invalid page=%llx phys=%llx", page,
                                phys);
#endif

                    return false;
                }

                const usz within = static_cast<usz>(vaddr - page);
                usz       chunk  = mm::allocator::frame_size - within;
                if (chunk > length)
                    chunk = length;

                for (usz i = 0; i < chunk; ++i) {
                    target[within + i] = bytes[i];
                }

                bytes += chunk;
                vaddr += chunk;
                length -= chunk;
            }

            return true;
        }

        // The initial stack is a native-word ABI: argc, pointers, auxv
        // entries and the AT_NULL terminator are all sizeof(usz) slots.
        bool write_user_word(process* owner, u64 base, u64 top, u64 vaddr, usz value) {
            return write_user(owner, base, top, vaddr, &value, sizeof(value));
        }

        // Copy a NULL-terminated vector into a fixed staging array and report
        // whether the caller's vector fits.  source[capacity] is the first
        // entry past the limit: a non-NULL value there means the vector was
        // truncated, so the caller must fail instead of dropping entries.
        template <usz capacity>
        bool stage_vector(const char* const* source, const char* (&destination)[capacity],
                          u32&               count) {
            count = 0;

            if (source == nullptr)
                return true;

            while (count < capacity && source[count] != nullptr) {
                destination[count] = source[count];

                ++count;
            }

            return count < capacity || source[count] == nullptr;
        }

        // Build the userspace startup frame on the child's user stack.
        // Content is the SysV shape shared by astia's userspace ABI:
        //
        //   rsp -> argc, argv[0..argc-1], NULL,
        //          envp[0..envc-1], NULL, auxv AT_NULL
        //          ... 16-byte aligned ...
        //          NUL-terminated argv/envp strings, packed from the
        //          top of the stack downwards
        //
        // Pure data layout in plain C++; the architecture only consumes
        // the resulting stack pointer via context_prepare_user.
        bool build_initial_stack(process* owner, u64 base, u64 top,
                                 const char* const* argv, u32 argc,
                                 const char* const* envp, u32 envc, u64* rsp_out) {
            u64 cursor = top;
            u64 argv_address[max_argv_entries]{};
            u64 envp_address[max_env_entries]{};

            // Strings first, packed from the top down.
            for (u32 i = envc; i > 0; --i) {
                const char* text = envp[i - 1];

                const usz length = cstr_length(text, max_spawn_string_bytes);

                if (cursor < base + length + 1)
                    return false;

                cursor -= length + 1;

                if (!write_user(owner, base, top, cursor, text, length) ||
                    !write_user(owner, base, top, cursor + length, "", 1))
                    return false;

                envp_address[i - 1] = cursor;
            }

            for (u32 i = argc; i > 0; --i) {
                const char* text = argv[i - 1];

                const usz length = cstr_length(text, max_spawn_string_bytes);

                if (cursor < base + length + 1)
                    return false;

                cursor -= length + 1;

                if (!write_user(owner, base, top, cursor, text, length) ||
                    !write_user(owner, base, top, cursor + length, "", 1))
                    return false;

                argv_address[i - 1] = cursor;
            }

            // The startup block: argc + argv[] + NULL + envp[] + NULL
            // + the interpreter-relevant auxv pairs + AT_NULL.  The auxv
            // size is derived from the array so adding a pair cannot overrun
            // the block into the argument strings.
            const auto info = owner->exec_image();

            // A spawn always starts from a freshly loaded image; never emit
            // auxv from a process that has no image.
            if (info.entry == 0) {
#if defined(__mips__)
                logs::error("user stack missing exec entry");
#endif

                return false;
            }

            const struct {
                usz type;
                usz value;
            } auxv[] = {
                {3, static_cast<usz>(info.phdr)},   // AT_PHDR
                {4, static_cast<usz>(info.phent)},  // AT_PHENT
                {5, static_cast<usz>(info.phnum)},  // AT_PHNUM
                {7, static_cast<usz>(info.interp)}, // AT_BASE
                {9, static_cast<usz>(info.entry)},  // AT_ENTRY
                {arch::at_astia_tls_base, static_cast<usz>(info.tls_base)},
                {arch::at_astia_tls_tp, static_cast<usz>(info.tls_arch_tp)},
                {arch::at_astia_tls_limit, static_cast<usz>(info.tls_limit)},
                {arch::at_astia_exec_relocated,
                 static_cast<usz>(info.relative_applied ? 1 : 0)},
                {arch::at_astia_payload_base, static_cast<usz>(info.base)},
            };

            const u64 block =
                sizeof(usz) * (1 + argc + 1 + envc + 1) + sizeof(auxv) + 2 * sizeof(usz);

            if (cursor < base + block) {
#if defined(__mips__)
                logs::error(
                    "user stack startup block too large base=%llx top=%llx block=%llu",
                    base, top, block);
#endif

                return false;
            }

            cursor = (cursor - block) & ~u64{15};
            if (cursor < base)
                return false;

            u64 at = cursor;

            if (!write_user_word(owner, base, top, at, argc))
                return false;

            at += sizeof(usz);

            for (u32 i = 0; i < argc; ++i, at += sizeof(usz)) {
                if (!write_user_word(owner, base, top, at,
                                     static_cast<usz>(argv_address[i])))
                    return false;
            }

            if (!write_user_word(owner, base, top, at, 0)) { // argv NULL
                return false;
            }

            at += sizeof(usz);

            for (u32 i = 0; i < envc; ++i, at += sizeof(usz)) {
                if (!write_user_word(owner, base, top, at,
                                     static_cast<usz>(envp_address[i])))
                    return false;
            }

            if (!write_user_word(owner, base, top, at, 0)) { // envp NULL
                return false;
            }

            at += sizeof(usz);

            for (const auto& entry : auxv) {
                if (!write_user_word(owner, base, top, at, entry.type) ||
                    !write_user_word(owner, base, top, at + sizeof(usz), entry.value))
                    return false;

                at += sizeof(usz) * 2;
            }

            // AT_NULL terminator (type = 0, value = 0).
            if (!write_user_word(owner, base, top, at, 0) ||
                !write_user_word(owner, base, top, at + sizeof(usz), 0))
                return false;

            *rsp_out = cursor;

            return true;
        }
    } // namespace

    process::process(pid_t id, pid_t parent, const char* name)
        : _pid(id), _parent_pid(parent), _process_group(pgrp_from_raw(raw_id(id))),
          _session(id) {
        u32 i = 0;

        while (name != nullptr && name[i] != '\0' && i + 1 < sizeof(_name)) {
            _name[i] = name[i];

            ++i;
        }

        _name[i] = '\0';
    }

    namespace {
        /// Tear down an image VMA list.  Segments of one exec image share a
        /// single phys_region and only the first entry carries its
        /// reference, so every page-table range is dropped before any
        /// release_ref can free the backing.
        void release_region_list(mmap_region* regions) {
            for (mmap_region* region = regions; region != nullptr;
                 region              = region->next) {
                region->backing->unmap_range(region->region_page, region->pages);
            }

            for (mmap_region* region = regions; region != nullptr;
                 region              = region->next) {
                if (region->holds_ref)
                    region->backing->release_ref();
            }

            while (regions != nullptr) {
                mmap_region* next = regions->next;

                regions->~mmap_region();
                mm::heap::free(regions);

                regions = next;
            }
        }

        const char* process_state_name(process_state state) {
            switch (state) {
            case process_state::fresh:
                return "fresh";
            case process_state::runnable:
                return "runnable";
            case process_state::stopping:
                return "stopping";
            case process_state::stopped:
                return "stopped";
            case process_state::zombie:
                return "zombie";
            case process_state::dead:
                return "dead";
            }

            return "unknown";
        }
    } // namespace

    void process::panic_snapshot(dbg::panic_process& out) const {
        out.available = true;
        out.pid       = static_cast<u32>(raw_id(_pid));
        out.state     = process_state_name(state());

        u32 i = 0;

        while (i + 1 < sizeof out.name && _name[i] != '\0') {
            out.name[i] = _name[i];

            ++i;
        }

        out.name[i] = '\0';

        if (_metadata_lock.try_lock()) {
            out.metadata_available = true;
            out.uid                = _uid;
            out.euid               = _euid;
            out.gid                = _gid;
            out.egid               = _egid;
            out.pgrp               = static_cast<u32>(raw_id(_process_group));
            out.session            = static_cast<u32>(raw_id(_session));

            _metadata_lock.unlock();
        }
    }

    namespace {
        constexpr u32 id_unchanged = static_cast<u32>(-1);

        bool id_is_permitted(u32 value, u32 real, u32 effective, u32 saved) {
            return value == real || value == effective || value == saved;
        }
    } // namespace

    i64 process::setuid(u32 v) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        if (_euid != 0 && v != _uid && v != _suid)
            return -EPERM;

        _uid = _euid = _suid = v;

        return 0;
    }

    i64 process::seteuid(u32 v) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        if (_euid != 0 && !id_is_permitted(v, _uid, _euid, _suid))
            return -EPERM;

        _euid = v;

        return 0;
    }

    i64 process::setgid(u32 v) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        if (_egid != 0 && v != _gid && v != _sgid)
            return -EPERM;

        _gid = _egid = _sgid = v;

        return 0;
    }

    i64 process::setegid(u32 v) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        if (_egid != 0 && !id_is_permitted(v, _gid, _egid, _sgid))
            return -EPERM;

        _egid = v;

        return 0;
    }

    i64 process::setreuid(u32 r, u32 e) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        if (_euid != 0) {
            if (r != id_unchanged && !id_is_permitted(r, _uid, _euid, _suid))
                return -EPERM;

            if (e != id_unchanged && !id_is_permitted(e, _uid, _euid, _suid))
                return -EPERM;
        }

        const u32 previous_uid = _uid;

        if (r != id_unchanged)
            _uid = r;

        if (e != id_unchanged)
            _euid = e;

        if (r != id_unchanged || _euid != previous_uid)
            _suid = _euid;

        return 0;
    }

    i64 process::setregid(u32 r, u32 e) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        if (_egid != 0) {
            if (r != id_unchanged && !id_is_permitted(r, _gid, _egid, _sgid))
                return -EPERM;

            if (e != id_unchanged && !id_is_permitted(e, _gid, _egid, _sgid))
                return -EPERM;
        }

        const u32 previous_gid = _gid;

        if (r != id_unchanged)
            _gid = r;

        if (e != id_unchanged)
            _egid = e;

        if (r != id_unchanged || _egid != previous_gid)
            _sgid = _egid;

        return 0;
    }

    i64 process::setresuid(u32 r, u32 e, u32 s) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        constexpr u32 keep = static_cast<u32>(-1);

        if (_euid != 0 && ((r != keep && r != _uid && r != _euid && r != _suid) ||
                           (e != keep && e != _uid && e != _euid && e != _suid) ||
                           (s != keep && s != _uid && s != _euid && s != _suid)))
            return -EPERM;

        if (r != keep)
            _uid = r;

        if (e != keep)
            _euid = e;

        if (s != keep)
            _suid = s;

        return 0;
    }

    i64 process::setresgid(u32 r, u32 e, u32 s) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        constexpr u32 keep = static_cast<u32>(-1);

        if (_egid != 0 && ((r != keep && r != _gid && r != _egid && r != _sgid) ||
                           (e != keep && e != _gid && e != _egid && e != _sgid) ||
                           (s != keep && s != _gid && s != _egid && s != _sgid)))
            return -EPERM;

        if (r != keep)
            _gid = r;

        if (e != keep)
            _egid = e;

        if (s != keep)
            _sgid = s;

        return 0;
    }

    bool process::in_group(gid_t group) const {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        if (_egid == static_cast<u32>(group))
            return true;

        for (u32 i = 0; i < _group_count; ++i) {
            if (_groups[i] == group)
                return true;
        }

        return false;
    }

    i64 process::getgroups(i32 count, u32* out) const {
        if (count < 0 || (count != 0 && out == nullptr))
            return -EINVAL;

        u32 snapshot[max_supplementary_groups]{};
        u32 snapshot_count = 0;

        {
            arch::interrupt_spinlock_guard guard(_metadata_lock);

            snapshot_count = _group_count;

            if (count != 0 && static_cast<u32>(count) < snapshot_count)
                return -EINVAL;

            for (u32 i = 0; i < snapshot_count; ++i) {
                snapshot[i] = static_cast<u32>(_groups[i]);
            }
        }

        if (count == 0)
            return snapshot_count;

        for (u32 i = 0; i < snapshot_count; ++i) {
            out[i] = snapshot[i];
        }

        return snapshot_count;
    }

    i64 process::setgroups(i32 count, const u32* values) {
        if (count < 0 || static_cast<u32>(count) > max_supplementary_groups ||
            (count != 0 && values == nullptr))
            return -EINVAL;

        gid_t snapshot[max_supplementary_groups]{};

        {
            arch::interrupt_spinlock_guard guard(_metadata_lock);

            if (_euid != 0)
                return -EPERM;
        }

        for (u32 i = 0; i < static_cast<u32>(count); ++i) {
            snapshot[i] = gid_t{values[i]};
        }

        arch::interrupt_spinlock_guard guard(_metadata_lock);

        if (_euid != 0)
            return -EPERM;

        _group_count = static_cast<u32>(count);

        for (u32 i = 0; i < _group_count; ++i) {
            _groups[i] = snapshot[i];
        }

        return 0;
    }

    process::~process() {
        // VMA teardown releases frame references under spinlocks. Do not let
        // the timer switch this CPU while the dying process owns one: the
        // next thread could attempt the same lock and deadlock permanently.
        arch::interrupt_guard gate;

        futex_remove_process(this);
        fs::locks::release_process(raw_id(_pid));
        discard_image();
        events::teardown::emit(*this);
        // Member destructors run after this body, which would otherwise
        // restore IF before their shptr releases. Empty them while the gate
        // is still closed.
        _descriptors.clear_all();

        for (u32 i = 0; i < _thread_capacity; ++i) {
            if (_threads[i] && _threads[i]->global_admitted())
                release_global_thread();

            _threads[i] = {};

            _threads[i].~shptr();
        }

        mm::heap::free(_threads);
    }

    bool process::ensure_thread_capacity(u32 capacity) {
        if (capacity <= _thread_capacity)
            return true;

        u32 next_capacity = _thread_capacity == 0 ? 8 : _thread_capacity;

        while (next_capacity < capacity) {
            if (next_capacity > ~u32{} / 2) {
                next_capacity = capacity;

                break;
            }

            next_capacity *= 2;
        }

        constexpr u64 max_thread_count =
            static_cast<u64>(~usz{}) / sizeof(mm::shptr<thread>);

        if (static_cast<u64>(next_capacity) > max_thread_count)
            return false;

        const usz bytes =
            static_cast<usz>(static_cast<u64>(next_capacity) * sizeof(mm::shptr<thread>));

        auto storage = mm::heap::alloc_zeroed(bytes);
        if (!storage)
            return false;

        auto* next = reinterpret_cast<mm::shptr<thread>*>(storage.value);

        for (u32 i = 0; i < next_capacity; ++i) {
            ::new (&next[i]) mm::shptr<thread>;
        }

        for (u32 i = 0; i < _thread_capacity; ++i) {
            next[i] = static_cast<mm::shptr<thread>&&>(_threads[i]);

            _threads[i].~shptr();
        }

        mm::heap::free(_threads);

        _threads         = next;
        _thread_capacity = next_capacity;

        return true;
    }

    void process::discard_image() {
        release_region_list(_mmap_regions);

        _mmap_regions = nullptr;
        _tls_tcb      = 0;
        _mapped_bytes = 0;
    }

    bool process::add_thread(const mm::shptr<thread>& value) {
        if (!value)
            return false;

        arch::interrupt_spinlock_guard guard(_lifecycle_lock);

        const u32 limit = thread_admission_limit();

        if (_thread_count == ~u32{} || _thread_count >= limit ||
            !ensure_thread_capacity(_thread_count + 1))
            return false;

        u32 free_slot = ~u32{};

        for (u32 i = 0; i < _thread_capacity; ++i) {
            if (i >= limit)
                break;

            if (!_threads[i]) {
                free_slot = i;

                break;
            }
        }

        if (free_slot == ~u32{} || !try_admit_global_thread())
            return false;

        value->owner_slot(free_slot);
        value->global_admitted(true);

        _threads[free_slot] = value;

        ++_thread_count;

        return true;
    }

    mm::shptr<thread> process::thread_at(u32 index) const {
        // The slot clear runs under this lock; copying outside it could read a
        // torn control pointer or retain after the last reference was dropped.
        arch::interrupt_spinlock_guard guard(_lifecycle_lock);

        if (index >= _thread_capacity)
            return {};

        return _threads[index];
    }

    cpu_usage process::cpu_accounting() {
        arch::interrupt_spinlock_guard guard(_lifecycle_lock);

        thread_pointer_buffer threads;

        if (!threads.allocate(_thread_capacity))
            return {};

        if (_thread_capacity == 0)
            return {};

        for (u32 i = 0; i < _thread_capacity; ++i) {
            threads[i] = _threads[i];
        }

        if constexpr (sizeof(usz) < sizeof(u32)) {
            if (_thread_capacity > static_cast<u32>(~usz{} / sizeof(thread*)))
                return {};
        }

        auto storage = mm::heap::alloc(sizeof(thread*) * _thread_capacity);
        if (!storage)
            return {};

        auto** pointers = reinterpret_cast<thread**>(storage.value);

        for (u32 i = 0; i < _thread_capacity; ++i) {
            pointers[i] = threads.pointer(i);
        }

        const cpu_usage result = sum_cpu_usage(pointers, _thread_capacity);

        mm::heap::free(pointers);

        return result;
    }

    void process::request_exit(thread* caller, i32 status) {
        thread_pointer_buffer wake_list;

        u32  snapshot_capacity = 0;
        bool fallback_wake     = false;

        u32 count = 0;

        {
            arch::interrupt_spinlock_guard guard(_lifecycle_lock);

            snapshot_capacity = _thread_capacity;
            fallback_wake     = !wake_list.allocate(snapshot_capacity);

            if (!process_exit_requested()) {
                astia::atomic_ref<i32>(_requested_exit_status)
                    .store(status, astia::memory_order::release);
                astia::atomic_ref<u8>(_exit_requested)
                    .store(1, astia::memory_order::release);
            }

            for (u32 i = 0; i < snapshot_capacity; ++i) {
                thread* value = _threads[i].get();

                if (value == nullptr || value == caller ||
                    value->state() == thread_state::dead)
                    continue;

                value->request_exit();
                value->request_cancellation();
                (void) value->wake_wait();

                if (!fallback_wake && value->state() == thread_state::blocked)
                    wake_list[count++] = _threads[i];
            }
        }

        futex_remove_process(this);
        sys::io_interrupt_process(this, -EINTR);

        if (fallback_wake) {
            for (u32 i = 0; i < snapshot_capacity; ++i) {
                auto value = thread_at(i);

                if (value && value->state() == thread_state::blocked)
                    wake_blocked(value.get());
            }
        }
        else {
            for (u32 i = 0; i < count; ++i) {
                wake_blocked(wake_list[i].get());
            }
        }
    }

    void process::terminate_for_signal(signal_number signal, thread* caller) {
        signal_termination(signal);
        request_exit(caller, wait_signal_exit_status(static_cast<u8>(signal)));
    }

    bool process::thread_exited(thread* value, i32 status) {
        if (value != nullptr) {
            release_thread_tls(value);

            if (value->detached())
                release_thread_stack(value);
        }

        {
            arch::interrupt_spinlock_guard guard(_lifecycle_lock);

            if (state() == process_state::zombie || state() == process_state::dead)
                return false;

            for (u32 i = 0; i < _thread_capacity; ++i) {
                if (_threads[i] && _threads[i].get() != value &&
                    _threads[i]->state() != thread_state::dead)
                    return false;
            }

            _exit_status = process_exit_requested() ? _requested_exit_status : status;
        }

        // Orphans fall to init.  A child of a dying process would otherwise
        // stay a zombie forever, since the parent can no longer wait for it.
        reparent_children();

        bool discard_status = false;

        if (auto parent = retain_process(_parent_pid)) {
            const auto disposition = parent->signals().disposition(signal_number::chld);

            discard_status = reaps_children(disposition);
        }

        mm::shptr<process> deferred;

        if (discard_status) {
            deferred = retain_process(_pid);
            if (!deferred) {
                discard_status = false;
            }
            else {
                if (!defer_dead_process(deferred))
                    discard_status = false;
            }
        }

        {
            arch::interrupt_spinlock_guard guard(_lifecycle_lock);

            state(discard_status ? process_state::dead : process_state::zombie);
        }

        // Closing a session leader's terminal hangs up its foreground job.
        // Do this before dropping descriptors so the terminal's foreground
        // process group is still available to the signal fan-out.
        metadata_snapshot metadata{};

        snapshot_metadata(metadata);

        if (metadata.controlling_terminal && metadata.session == _pid) {
            (void) signal_process_group(pgrp_from_raw(raw_id(metadata.process_group)),
                                        signal_number::hup);
            controlling_terminal({});
        }

        // Retire every token created under this process.  Subsystems see it
        // through their child sources; AIO uses it to abort in-flight ops.
        _cancellation_root.cancel(core::cancel_reason::shutdown);
        // Release a child's private ring at exit rather than waiting for
        // waitpid: the parent and subsequent children may still need slots.
        sys::io_exit_process(this);
        // A dead process no longer owns any descriptors.  Release them after
        // its ring is quiesced: a pipe writer left in a zombie would otherwise
        // keep readers blocked until the parent reaps it.
        _descriptors.clear_all();

        // Waiters block on the *parent* (registered by proc::waitpid);
        // waking must happen on that object, not on the dying process.
        signal_info info{};

        info.code   = _termination_signal != 0 ? ASTIA_CLD_KILLED : ASTIA_CLD_EXITED;
        info.pid    = static_cast<i32>(raw_id(_pid));
        info.uid    = uid();
        info.status = _termination_signal != 0 ? _termination_signal : _exit_status;

        if (discard_status && unregister_process(this)) {
            notify_parent_of_state_change(info);

            return true;
        }

        if (discard_status) {
            arch::interrupt_spinlock_guard guard(_lifecycle_lock);

            state(process_state::zombie);
        }

        notify_parent_of_state_change(info);

        return false;
    }

    void process::set_name_from_path(const char* path) {
        if (path == nullptr)
            return;

        const char* base = path;

        for (const char* cursor = path; *cursor != '\0'; ++cursor) {
            if (*cursor == '/')
                base = cursor + 1;
        }

        u32 index = 0;

        while (base[index] != '\0' && index + 1 < sizeof(_name)) {
            _name[index] = base[index];

            ++index;
        }

        _name[index] = '\0';
    }

    void process::reparent_children() {
        const pid_t init_pid = pid_from_raw(1);

        if (_pid == init_pid)
            return;

        mm::shptr<process> init = retain_process(init_pid);
        if (!init)
            return;

        for_each_child([&](const mm::shptr<process>& child) {
            if (!child || child.get() == this)
                return;

            child->_parent_pid = init_pid;

            (void) init->add_child(child);
            remove_child(child->pid());
        });

        // A waitpid(-1) blocked in init must rescan for the new children.
        init->wake_waiters();
    }

    void process::notify_parent_of_state_change(signal_info info) {
        mm::shptr<process> parent = retain_process(_parent_pid);
        if (!parent)
            return;

        info.signo = static_cast<i32>(signal_number::chld);

        const bool stop_or_continue =
            info.code == ASTIA_CLD_STOPPED || info.code == ASTIA_CLD_CONTINUED;

        const auto disposition = parent->signals().disposition(signal_number::chld);

        if (!stop_or_continue || (disposition.flags & ASTIA_SA_NOCLDSTOP) == 0) {
            (void) parent->signals().send(signal_number::chld, info);

            if (parent->address_space() != nullptr)
                parent->wake_signal_waiters();
        }

        parent->wake_waiters();
    }

    bool process::change_signal_disposition(signal_number       signal,
                                            signal_disposition  value,
                                            signal_disposition* old) {
        if (!_signals.change_disposition(signal, value, old))
            return false;

        if (value.action != signal_action::ignore)
            return true;

        for (u32 i = 0; i < _thread_capacity; ++i) {
            const auto target = thread_at(i);
            if (target)
                target->signals().discard_pending(signal);
        }

        return true;
    }

    void process::signal_state_change(signal_number signal) {
        if (signal == signal_number::cont || signal == signal_number::kill) {
            thread_pointer_buffer wake_list;

            u32  snapshot_capacity = 0;
            bool fallback_wake     = false;

            u32 count = 0;

            {
                arch::interrupt_spinlock_guard guard(_lifecycle_lock);

                snapshot_capacity = _thread_capacity;
                fallback_wake     = !wake_list.allocate(snapshot_capacity);

                if (state() != process_state::stopped)
                    return;

                state(process_state::runnable);

                if (signal == signal_number::cont)
                    astia::atomic_ref<u8>(_continued_event)
                        .store(1, astia::memory_order::release);

                for (u32 i = 0; i < snapshot_capacity; ++i) {
                    thread* value = _threads[i].get();

                    if (!fallback_wake && value != nullptr &&
                        value->state() == thread_state::blocked)
                        wake_list[count++] = _threads[i];
                }
            }

            if (fallback_wake) {
                for (u32 i = 0; i < snapshot_capacity; ++i) {
                    auto value = thread_at(i);

                    if (value && value->state() == thread_state::blocked)
                        wake_blocked(value.get());
                }
            }
            else {
                for (u32 i = 0; i < count; ++i) {
                    wake_blocked(wake_list[i].get());
                }
            }

            signal_info info{};

            info.code   = ASTIA_CLD_CONTINUED;
            info.pid    = static_cast<i32>(raw_id(_pid));
            info.uid    = uid();
            info.status = static_cast<i32>(signal_number::cont);

            notify_parent_of_state_change(info);

            return;
        }

        if (signal != signal_number::stop && signal != signal_number::tstp &&
            signal != signal_number::ttin && signal != signal_number::ttou)
            return;

        {
            arch::interrupt_spinlock_guard guard(_lifecycle_lock);

            if (state() == process_state::zombie || state() == process_state::dead ||
                state() == process_state::stopped)
                return;

            _stop_signal = static_cast<i32>(signal);

            astia::atomic_ref<u8>(_stop_event).store(1, astia::memory_order::release);
            state(process_state::stopped);

            for (u32 i = 0; i < _thread_capacity; ++i) {
                thread* value = _threads[i].get();

                if (value != nullptr && value->state() != thread_state::dead)
                    value->state(thread_state::blocked);
            }
        }

        signal_info info{};

        info.code   = ASTIA_CLD_STOPPED;
        info.pid    = static_cast<i32>(raw_id(_pid));
        info.uid    = uid();
        info.status = static_cast<i32>(signal);

        notify_parent_of_state_change(info);
    }

    void process::request_kill() {
        thread_pointer_buffer wake_list;

        u32  snapshot_capacity = 0;
        bool fallback_wake     = false;

        u32 count = 0;

        {
            arch::interrupt_spinlock_guard guard(_lifecycle_lock);

            snapshot_capacity = _thread_capacity;
            fallback_wake     = !wake_list.allocate(snapshot_capacity);

            if (state() == process_state::zombie || state() == process_state::dead)
                return;

            if (state() == process_state::stopped)
                state(process_state::runnable);

            for (u32 i = 0; i < snapshot_capacity; ++i) {
                thread* value = _threads[i].get();

                if (value == nullptr || value->state() == thread_state::dead)
                    continue;

                value->request_kill();

                if (!fallback_wake && value->state() == thread_state::blocked)
                    wake_list[count++] = _threads[i];
            }
        }

        if (fallback_wake) {
            for (u32 i = 0; i < snapshot_capacity; ++i) {
                auto value = thread_at(i);

                if (value && value->state() == thread_state::blocked)
                    wake_blocked(value.get());
            }
        }
        else {
            for (u32 i = 0; i < count; ++i) {
                wake_blocked(wake_list[i].get());
            }
        }
    }

    void process::interrupt_signal_io(signal_number signal) {
        const auto disposition = _signals.disposition(signal);

        // The synchronous AIO park waits on the notify word with futex and
        // installs its SIGAIO handler with SA_RESTART.  A handler still has to
        // run while a thread is parked there: the handler bumps the notify
        // word and wakes every peer sharing it.  Wake a futex waiter without
        // turning the signal into EINTR for unrelated blocking syscalls.
        if (signal == signal_number::aio &&
            disposition.action == signal_action::handler &&
            (disposition.flags & ASTIA_SA_RESTART) != 0) {
            const signal_mask bit = signal_bit(signal);

            for (u32 i = 0; i < _thread_capacity; ++i) {
                const auto value = thread_at(i);
                if (!value)
                    continue;

                if ((value->signals().blocked() & bit) != 0)
                    continue;

                if (futex_interrupt_process(this, signal))
                    return;
            }

            return;
        }

        const bool interrupt =
            disposition.action == signal_action::handler
                ? (disposition.flags & ASTIA_SA_RESTART) == 0
                : disposition.action == signal_action::default_action &&
                      default_action(signal) != signal_default::ignore;
        if (!interrupt)
            return;

        const signal_mask    bit    = signal_bit(signal);
        const rt_signal_mask rt_bit = rt_signal_bit(signal);

        for (u32 i = 0; i < _thread_capacity; ++i) {
            const auto value = thread_at(i);
            if (!value)
                continue;

            const bool blocked = is_rt_signal(signal)
                                     ? (value->signals().rt_blocked() & rt_bit) != 0
                                     : (value->signals().blocked() & bit) != 0;
            if (!blocked) {
                sys::io_interrupt_process(this, -EINTR);
                (void) futex_interrupt_process(this, signal);
                wake_waiters();

                return;
            }
        }
    }

    i64 process::alarm(u32 seconds, u64 now, u32 hz) {
        const u64 duration = static_cast<u64>(seconds) * hz;

        const real_timer_state previous = set_real_timer(duration, 0, now);

        if (previous.deadline == 0 || previous.deadline <= now)
            return 0;

        const u64 remaining = previous.deadline - now;

        return static_cast<i64>(remaining / hz + (remaining % hz != 0));
    }

    process::real_timer_state process::set_real_timer(u64 value_ticks, u64 interval_ticks,
                                                      u64 now) {
        arch::interrupt_spinlock_guard guard(_alarm_lock);

        const real_timer_state previous{_alarm_deadline, _alarm_interval};

        if (value_ticks == 0) {
            _alarm_deadline = 0;
            _alarm_interval = 0;
        }
        else {
            _alarm_deadline = ~u64{0} - now < value_ticks ? ~u64{0} : now + value_ticks;
            _alarm_interval = interval_ticks;
        }

        return previous;
    }

    process::real_timer_state process::real_timer() const {
        arch::interrupt_spinlock_guard guard(_alarm_lock);

        return {_alarm_deadline, _alarm_interval};
    }

    void process::expire_alarm(u64 now) {
        if (state() == process_state::zombie || state() == process_state::dead)
            return;

        u64 interval = 0;

        {
            arch::interrupt_spinlock_guard guard(_alarm_lock);

            if (_alarm_deadline == 0 || _alarm_deadline > now)
                return;

            interval = _alarm_interval;
            if (interval == 0)
                _alarm_deadline = 0;
            else
                _alarm_deadline = ~u64{0} - now < interval ? ~u64{0} : now + interval;
        }

        (void) _signals.send(signal_number::alrm);
        interrupt_signal_io(signal_number::alrm);
        wake_signal_waiters();
        wake_waiters();
    }

    mm::shptr<thread> process::take_thread(thread* value) {
        arch::interrupt_spinlock_guard guard(_lifecycle_lock);

        for (u32 i = 0; i < _thread_capacity; ++i) {
            if (_threads[i] && _threads[i].get() == value) {
                mm::shptr<thread> taken = _threads[i];

                _threads[i] = {};

                value->owner_slot(~u32{0});

                if (_thread_count != 0)
                    --_thread_count;

                if (value->global_admitted()) {
                    value->global_admitted(false);
                    release_global_thread();
                }

                return taken;
            }
        }

        return {};
    }

    mm::shptr<thread> process::retain_thread(thread* value) {
        if (value == nullptr)
            return {};

        arch::interrupt_spinlock_guard guard(_lifecycle_lock);

        // The thread records its own slot, so the hot path never scans the
        // table; re-check the entry because the slot may have been reused.
        const u32 slot = value->owner_slot();

        if (slot < _thread_capacity && _threads[slot] && _threads[slot].get() == value)
            return _threads[slot];

        return {};
    }

    void process::release_thread(thread* value) {
        mm::shptr<thread> released;

        {
            arch::interrupt_spinlock_guard guard(_lifecycle_lock);

            for (u32 i = 0; i < _thread_capacity; ++i) {
                if (_threads[i] && _threads[i].get() == value) {
                    value->owner_slot(~u32{0});

                    // Do not run ~thread while _lifecycle_lock is held.
                    released = static_cast<mm::shptr<thread>&&>(_threads[i]);

                    if (_thread_count != 0)
                        --_thread_count;

                    if (value->global_admitted()) {
                        value->global_admitted(false);
                        release_global_thread();
                    }

                    break;
                }
            }
        }
    }

    void process::release_thread_tls(thread* value) {
        if (value == nullptr || value->tls_mapping_base() == 0 ||
            value->tls_mapping_pages() == 0)
            return;

        const u64 base  = value->tls_mapping_base();
        const usz bytes = value->tls_mapping_pages() * mm::phys_region::frame_size;

        value->clear_tls_mapping();
        (void) unmap(base, bytes);
    }

    void process::release_thread_stack(thread* value) {
        if (value == nullptr || value->user_stack_top() == 0 ||
            !value->claim_owned_user_stack())
            return;

        u64 base  = value->user_stack_base();
        usz bytes = value->user_stack_size();

        if (!value->user_stack_metadata_supported()) {
            base  = 0;
            bytes = 0;

            arch::interrupt_spinlock_guard guard(_mmap_lock);

            for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
                if (it->stack && it->covers(value->user_stack_top() - 1)) {
                    base  = it->base;
                    bytes = static_cast<usz>(it->size());

                    break;
                }
            }
        }

        value->clear_user_stack_metadata();

        if (base == 0 || bytes == 0)
            return;

        const u64 page_bytes = mm::phys_region::frame_size;
        const u64 first      = (base + page_bytes - 1) & ~(page_bytes - 1);
        const u64 last       = (base + bytes) & ~(page_bytes - 1);

        if (last > first)
            (void) unmap(first, last - first);
    }

    bool process::add_child(const mm::shptr<process>& value) {
        if (!value)
            return false;

        child_list::writer writer(_children);

        return writer.push_back(value);
    }

    void process::remove_child(pid_t id) {
        child_list::writer writer(_children);

        (void) writer.erase([id](const mm::shptr<process>& value) {
            return value && value->pid() == id;
        });
    }

    bool process::add_waiter(thread* value) {
        if (value == nullptr)
            return false;

        mm::shptr<thread> retained = retain_thread(value);
        if (!retained)
            return false;

        arch::interrupt_spinlock_guard guard(process_wait_lock);

        return _waiters.add(retained);
    }

    void process::remove_waiter(thread* value) {
        mm::shptr<thread> removed[max_waiters_per_process];

        {
            arch::interrupt_spinlock_guard guard(process_wait_lock);

            (void) _waiters.remove(value, removed, max_waiters_per_process);
        }
    }

    void process::wake_waiters() {
        mm::shptr<thread> wake_list[max_waiters_per_process];

        u32 count = 0;

        {
            arch::interrupt_spinlock_guard guard(process_wait_lock);

            count = _waiters.drain(wake_list, max_waiters_per_process);
        }

        for (u32 i = 0; i < count; ++i) {
            if (wake_list[i]->wake_wait())
                (void) scheduler::wake(wake_list[i].get());
        }
    }

    bool process::add_signal_waiter(thread* value) {
        if (value == nullptr)
            return false;

        const auto retained = retain_thread(value);
        if (!retained)
            return false;

        arch::interrupt_spinlock_guard guard(process_wait_lock);

        return _signal_waiters.add(retained);
    }

    bool process::add_signal_waiter(thread* value, bool timed, u64 deadline) {
        if (value == nullptr)
            return false;

        const auto retained = retain_thread(value);
        if (!retained)
            return false;

        arch::interrupt_spinlock_guard guard(process_wait_lock);

        return _signal_waiters.add(retained, timed, deadline);
    }

    bool process::arm_signal_waiter(thread* value, std::coroutine_handle<> continuation) {
        arch::interrupt_spinlock_guard guard(process_wait_lock);

        if (_signal_waiters.consume_wake(value))
            return false;

        if (!value->arm_park_unless_cancelled(continuation))
            return false;

        return true;
    }

    void process::remove_signal_waiter(thread* value) {
        mm::shptr<thread> removed[max_signal_waiters_per_process];

        {
            arch::interrupt_spinlock_guard guard(process_wait_lock);

            (void) _signal_waiters.remove(value, removed, max_signal_waiters_per_process);
        }
    }

    bool process::signal_waiter_timed_out(thread* value) {
        arch::interrupt_spinlock_guard guard(process_wait_lock);

        return _signal_waiters.timed_out(value);
    }

    void process::deliver_signal_wake(const signal_wake& entry) {
        bool current;

        {
            arch::interrupt_spinlock_guard guard(process_wait_lock);

            current = _signal_waiters.registration_current(entry.registration,
                                                           entry.value.get());
        }

        if (!current)
            return;

        thread* waiter = entry.value.get();

        if (waiter->state() != thread_state::blocked)
            return;

        if (waiter->wake_wait())
            (void) scheduler::wake(waiter);
    }

    void process::expire_signal_waiters(u64 now) {
        signal_wake wake_list[max_signal_waiters_per_process];

        u32 count;

        {
            arch::interrupt_spinlock_guard guard(process_wait_lock);

            count =
                _signal_waiters.expire(now, wake_list, max_signal_waiters_per_process);
        }

        for (u32 i = 0; i < count; ++i) {
            deliver_signal_wake(wake_list[i]);
        }
    }

    void process::wake_signal_waiters() {
        signal_wake wake_list[max_signal_waiters_per_process];

        u32 count;

        {
            arch::interrupt_spinlock_guard guard(process_wait_lock);

            count = _signal_waiters.wake(wake_list, max_signal_waiters_per_process);
        }

        for (u32 i = 0; i < count; ++i) {
            deliver_signal_wake(wake_list[i]);
        }
    }

    bool process::install_standard_streams() {
        const bool installed = _descriptors.install_standard_streams();
        if (installed) {
            auto tty = descriptor(fd_t{STDIN});
            if (tty) {
                controlling_terminal(tty);

                i32 group = static_cast<i32>(raw_id(process_group()));

                (void) tty->ioctl(TIOCSPGRP, &group, sizeof(i32));
            }
        }

        return installed;
    }

    mm::shptr<fs::open_file> process::descriptor(fd_t fd) const {
        return _descriptors.get(fd);
    }

    bool process::set_descriptor(fd_t fd, const mm::shptr<fs::open_file>& value) {
        astia_rlimit limit{};

        (void) get_rlimit(RLIMIT_NOFILE, &limit);

        if (fd.value < 0 || static_cast<u64>(fd.value) >= limit.current)
            return false;

        return _descriptors.set(fd, value);
    }

    bool process::set_descriptor(fd_t fd, const mm::shptr<fs::open_file>& value,
                                 u32 flags) {
        astia_rlimit limit{};

        (void) get_rlimit(RLIMIT_NOFILE, &limit);

        if (fd.value < 0 || static_cast<u64>(fd.value) >= limit.current)
            return false;

        return _descriptors.set(fd, value, flags);
    }

    optional<fd_t> process::allocate_descriptor(const mm::shptr<fs::open_file>& value,
                                                u32                             flags) {
        astia_rlimit limit{};

        (void) get_rlimit(RLIMIT_NOFILE, &limit);

        u32 maximum = static_cast<u32>(limit.current);
        if (maximum > max_process_fds)
            maximum = max_process_fds;

        return _descriptors.allocate(value, flags, maximum);
    }

    void process::close_on_exec_descriptors() {
        _descriptors.close_on_exec();
    }

    bool process::clear_descriptor(fd_t fd) {
        return _descriptors.clear(fd);
    }

    optional<fd_t> process::duplicate_descriptor(fd_t old_fd) {
        astia_rlimit limit{};

        (void) get_rlimit(RLIMIT_NOFILE, &limit);

        return _descriptors.duplicate(old_fd, fd_t{0}, 0,
                                      static_cast<u32>(limit.current));
    }

    optional<fd_t> process::duplicate_descriptor(fd_t old_fd, fd_t minimum, u32 flags) {
        astia_rlimit rlimit{};

        (void) get_rlimit(RLIMIT_NOFILE, &rlimit);

        const u32 limit = static_cast<u32>(rlimit.current);

        return _descriptors.duplicate(old_fd, minimum, flags, limit);
    }

    u32 process::descriptor_flags(fd_t fd) const {
        return _descriptors.flags(fd);
    }

    bool process::set_descriptor_flags(fd_t fd, u32 flags) {
        return _descriptors.set_flags(fd, flags);
    }

    optional<fd_t> process::duplicate_descriptor_to(fd_t old_fd, fd_t new_fd) {
        astia_rlimit limit{};

        (void) get_rlimit(RLIMIT_NOFILE, &limit);

        if (new_fd.value < 0 || static_cast<u64>(new_fd.value) >= limit.current)
            return error_t::emfile;

        return _descriptors.duplicate_to(old_fd, new_fd);
    }

    i64 process::get_rlimit(i32 resource, astia_rlimit* out) const {
        if (out == nullptr)
            return -EFAULT;

        arch::interrupt_spinlock_guard guard(_metadata_lock);

        const rlimit_policy_state state{_rlimit_nofile, _rlimit_as,    _rlimit_stack,
                                        _rlimit_fsize,  _rlimit_nproc, _mapped_bytes,
                                        max_process_fds};

        return read_rlimit(resource, state, *out) ? 0 : -EINVAL;
    }

    i64 process::set_rlimit(i32 resource, const astia_rlimit& value) {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        const rlimit_policy_state state{_rlimit_nofile, _rlimit_as,    _rlimit_stack,
                                        _rlimit_fsize,  _rlimit_nproc, _mapped_bytes,
                                        max_process_fds};
        const auto result = evaluate_rlimit(resource, value, state, _euid == 0);

        if (!result)
            return result.error;

        switch (resource) {
        case RLIMIT_NOFILE:
            _rlimit_nofile = result.value;

            break;
        case RLIMIT_AS:
            _rlimit_as = result.value;

            break;
        case RLIMIT_STACK:
            _rlimit_stack = result.value;

            break;
        case RLIMIT_FSIZE:
            _rlimit_fsize = result.value;

            break;
        case RLIMIT_NPROC:
            _rlimit_nproc = result.value;

            break;
        default:
            break;
        }

        return 0;
    }

    u64 process::stack_mapping_bytes() const {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        return rlimit_stack_mapping_bytes(_rlimit_stack.current);
    }

    u64 process::child_process_limit() const {
        arch::interrupt_spinlock_guard guard(_metadata_lock);

        return _euid == 0 ? rlimit_infinity : _rlimit_nproc.current;
    }

    bool process::build_user_stack(char* const argv[], char* const envp[], u64* rsp_out) {
        if (!_address_space.attached() || rsp_out == nullptr) {
#if defined(__mips__)
            logs::error("user stack unavailable attached=%d out=%p",
                        _address_space.attached(), rsp_out);
#endif

            return false;
        }

        const u64 stack_bytes = stack_mapping_bytes();
        if (stack_bytes == 0) {
#if defined(__mips__)
            logs::error("user stack bytes zero");
#endif

            return false;
        }

        process*                 caller = current_process();
        const mm::address_space* caller_map =
            caller == nullptr ? nullptr : caller->address_space();

        _address_space.activate();

        const u64 stack_base = user_stack_top - stack_bytes;
        // The stack top is a layout constant, so the mapping must land exactly
        // at stack_base: the VMA list, the thread's stack metadata and the
        // initial frame all assume that address.  A plain hint would be
        // ignored (the stack sits above the mmap placement ceiling) and the
        // caller's stack != stack_base check would fail.
        const u64 stack = map_anonymous(
            stack_base, stack_bytes, map_protection::read | map_protection::write,
            map_flags::priv | map_flags::anonymous | map_flags::stack | map_flags::fixed);
        if (stack != stack_base) {
#if defined(__mips__)
            if (stack >= user_address_limit ||
                stack + stack_bytes >= user_address_limit) {
                logs::error("user stack map outside USEG result=%llx", stack);

                if (stack < user_address_limit)
                    unmap(stack, stack_bytes);

                return false;
            }
#else
            if (stack < user_address_limit)
                unmap(stack, stack_bytes);

            if (caller_map != nullptr)
                caller_map->activate();
            else
                mm::address_space::kernel().activate();

            return false;
#endif
        }

        /*
         * Back the whole stack eagerly.  A register-window overflow handler
         * spills the interrupted window at its %sp with traps disabled: it
         * cannot take a page fault, so a lazily absent stack page under a
         * live user window is a fatal kernel fault (a first touch of a
         * grown stack is exactly such a fault).  The stack VMA is small
         * (RLIMIT_STACK) and short-lived compared to the kernel's window
         * traffic, so paying for it up front keeps the ring protocol able to
         * trust every spill address.
         */
        for (mmap_region* region = _mmap_regions; region != nullptr;
             region              = region->next) {
            if (!region->stack || region->pending || !region->covers(stack_base))
                continue;

            if (!grow_stack(region, stack_base, true)) {
                unmap(stack_base, stack_bytes);

                if (caller_map != nullptr)
                    caller_map->activate();
                else
                    mm::address_space::kernel().activate();

                return false;
            }

            break;
        }

        /*
         * Windowed ports ask for a resident stack.  A register-window
         * overflow handler spills the interrupted window at its %sp with
         * traps disabled: it cannot take a page fault, so a lazily absent
         * stack page under a live user window is a fatal kernel fault (a
         * first touch of a grown stack is exactly such a fault).  The stack
         * VMA is bounded by RLIMIT_STACK, so backing it up front is cheap;
         * every other port keeps demand-paged growth.
         */
        if constexpr (arch::stack_must_be_resident<arch::user_layout_policy>()) {
            for (mmap_region* region = _mmap_regions; region != nullptr;
                 region              = region->next) {
                if (!region->stack || region->pending || !region->covers(stack_base))
                    continue;

                if (!grow_stack(region, stack_base, true)) {
                    unmap(stack_base, stack_bytes);

                    if (caller_map != nullptr)
                        caller_map->activate();
                    else
                        mm::address_space::kernel().activate();

                    return false;
                }

                break;
            }
        }

        const char* argv_list[max_argv_entries]{};
        const char* envp_list[max_env_entries]{};

        u32 argc = 0, envc = 0;

        if (!stage_vector(argv, argv_list, argc) ||
            !stage_vector(envp, envp_list, envc)) {
#if defined(__mips__)
            logs::error("user stack vector staging failed");
#endif

            return false;
        }

        if (argc == 0)
            argv_list[argc++] = _name;

        const u64  actual_stack_base = stack == stack_base ? stack_base : stack;
        const u64  actual_stack_top  = actual_stack_base + stack_bytes;
        const bool built = build_initial_stack(this, actual_stack_base, actual_stack_top,
                                               argv_list, argc, envp_list, envc, rsp_out);

        if (caller_map != nullptr)
            caller_map->activate();
        else
            mm::address_space::kernel().activate();

        if (!built) {
            // The VMA owns the frame run after register_mapping succeeds.
            // Remove it on a malformed or oversized startup vector.
            unmap(actual_stack_base, stack_bytes);
        }

        return built;
    }

    void process::replace_image(process& staging) {
        mm::address_space old_map     = static_cast<mm::address_space&&>(_address_space);
        mmap_region*      old_regions = _mmap_regions;

        _address_space        = static_cast<mm::address_space&&>(staging._address_space);
        _mmap_regions         = staging._mmap_regions;
        _mapped_bytes         = staging._mapped_bytes;
        _tls_tcb              = staging._tls_tcb;
        _exec_image           = staging._exec_image;
        staging._mmap_regions = nullptr;
        staging._mapped_bytes = 0;
        staging._tls_tcb      = 0;
        staging._exec_image   = {};

        if (_address_space.attached())
            _address_space.activate();

        release_region_list(old_regions);
    }

    void process::reset_signal_stacks_for_exec() {
        for (u32 i = 0; i < _thread_capacity; ++i) {
            const auto value = thread_at(i);
            if (value) {
                value->signal_stack(0, 0, ASTIA_SS_DISABLE);
                value->signal_stack_on_alt(false);
                value->signal_frames().reset();
            }
        }
    }

    bool process::exec_user_image(span<const u8> bytes, char* const argv[],
                                  char* const envp[], u64* entry_out, u64* stack_out) {
        // Multithreaded exec is not supported yet: the other threads would
        // keep user contexts pointing at the unmapped old image.
        if (thread_count() > 1)
            return false;

        process staging(_pid, _parent_pid, _name);

        staging.inherit_rlimits_from(*this);

        u64 entry = 0, stack = 0;

        if (!staging.load_user_image(bytes, &entry) ||
            !staging.build_user_stack(argv, envp, &stack))
            return false;

        // Nothing above touched this process: the staging image, stack, and
        // bindings are released with `staging` if any of it fails.  The
        // handoff replaces the old bindings only once it cannot fail, so a
        // rejected exec leaves the running image and its resources intact.
        if (!exec::adopt_bindings(*this, staging))
            return false;

        replace_image(staging);

        // The new image must not see the old one's FP registers: clear the
        // live file and the running thread's saved image.
        if (arch::context_reset_fp != nullptr && proc::current_thread() != nullptr)
            arch::context_reset_fp(proc::current_thread()->context());

        _signals.reset_caught_for_exec();
        reset_signal_stacks_for_exec();
        mark_execed();

        *entry_out = entry;
        *stack_out = stack;

        return true;
    }

    core::task<exec_result> process::exec_user_file_async(mm::shptr<fs::open_file> file,
                                                          usz length, const char* path,
                                                          char* const argv[],
                                                          char* const envp[]) {
        if (!file)
            co_return error_t::ebadf;

        // Multithreaded exec is not supported yet: the other threads would
        // keep user contexts pointing at the unmapped old image.
        if (thread_count() > 1)
            co_return error_t::einval;

        process staging(_pid, _parent_pid, _name);

        staging.inherit_rlimits_from(*this);

        u64 entry = 0, stack = 0;

        struct pipeline_storage {
            char** argv[exec::max_shebang_depth]{};
            char*  path[exec::max_shebang_depth]{};

            ~pipeline_storage() {
                for (u32 i = 0; i < exec::max_shebang_depth; ++i) {
                    delete[] argv[i];
                    delete[] path[i];
                }
            }
        } owned;

        exec::register_builtin_executors();

        mm::shptr<fs::open_file> image = file;

        usz image_size = length;

        const char*  image_path = path;
        char* const* exec_argv  = argv;

        u32 depth = 0;

        while (true) {
            exec::request request{*this,      image_path, image,
                                  image_size, exec_argv,  _cancellation_root.token(),
                                  depth};
            auto          plan = co_await exec::prepare(request);

            if (!plan || !plan.value.file)
                co_return error_t::enoexec;

            if (plan.value.terminal) {
                image      = plan.value.file;
                image_size = plan.value.size;
                exec_argv  = plan.value.argv;

                break;
            }

            if (depth >= exec::max_shebang_depth)
                co_return error_t::enoexec;

            owned.argv[depth] = plan.value.owned_argv;
            owned.path[depth] = plan.value.owned_path;

            image      = plan.value.file;
            image_size = plan.value.size;
            image_path = plan.value.path;
            exec_argv  = plan.value.argv;

            ++depth;
        }

        auto loaded =
            co_await staging.load_user_file_async(*this, image, image_size, &entry);
        if (!loaded)
            co_return loaded.error;

        // A plain false carries no error: returning loaded.error (enone)
        // here would make the caller see a successful exec with a zero
        // entry point and resume the process at address zero.
        if (!loaded.value)
            co_return error_t::enoexec;

        if (!staging.build_user_stack(exec_argv, envp, &stack))
            co_return error_t::e2big;

        // Every fallible prepare step is complete.  The handoff replaces the
        // old bindings only once it cannot fail; until then the running
        // image, descriptors, and I/O epoch stay untouched so a rejected
        // exec leaves the process exactly as it was.
        if (!exec::adopt_bindings(*this, staging))
            co_return error_t::enospc;

        close_on_exec_descriptors();
        // Retire the old image's tokens and start a fresh epoch: old children
        // go stale (and abort), new submissions are unaffected.  This must
        // happen before the old address space is torn down, or in-flight
        // operations could still reach its frames.
        _cancellation_root.cancel(core::cancel_reason::shutdown);
        _cancellation_root.reset();
        sys::io_exec_process(this);

        // ps and the process registry show the executed image, not the
        // program that forked us.
        set_name_from_path(image_path);

        replace_image(staging);

        // The new image must not see the old one's FP registers: clear the
        // live file and the running thread's saved image.
        if (arch::context_reset_fp != nullptr && proc::current_thread() != nullptr)
            arch::context_reset_fp(proc::current_thread()->context());

        _signals.reset_caught_for_exec();
        reset_signal_stacks_for_exec();
        mark_execed();

        co_return exec_result{entry, stack};
    }

    mm::shptr<thread> process::create_user_thread(u64 entry, char* const argv[],
                                                  char* const envp[]) {
        if (!_address_space.attached())
            return {};

        const u64 stack_bytes = stack_mapping_bytes();
        if (stack_bytes == 0)
            return {};

        u64 user_entry_stack = user_stack_top;

        if (!build_user_stack(argv, envp, &user_entry_stack)) {
#if defined(__mips__)
            logs::error("mips user stack build failed top=%llx", user_stack_top);
#endif

            return {};
        }

        auto value = mm::share<thread>(this, proc::allocate_tid());

        if (!value || !value->prepare_user(entry, user_entry_stack, _tls_tcb)) {
#if defined(__mips__)
            logs::error("mips user context failed entry=%llx sp=%llx tls=%llx", entry,
                        user_entry_stack, _tls_tcb);
#endif
            unmap(user_stack_top - stack_bytes, stack_bytes);

            return {};
        }

        value->user_stack_metadata(user_stack_top - stack_bytes, stack_bytes);

        if (!add_thread(value)) {
            unmap(user_stack_top - stack_bytes, stack_bytes);

            return {};
        }

        if (!scheduler::wake(value.get())) {
            release_thread(value.get());
            unmap(user_stack_top - stack_bytes, stack_bytes);

            return {};
        }

        return value;
    }

    mm::shptr<thread> process::create_thread(u64 entry, u64 user_stack_top, u64 argument,
                                             u64 argument1, bool owns_user_stack,
                                             u64 user_stack_base, usz user_stack_size) {
        if (!_address_space.attached() || entry == 0 || user_stack_top == 0)
            return {};

        const tid_t id    = proc::allocate_tid();
        auto        value = mm::share<thread>(this, id);

        if (!value || !add_thread(value))
            return {};

        u64 fs_base   = _tls_tcb;
        u64 tls_base  = 0;
        usz tls_pages = 0;

        if ((_tls_tcb != 0 &&
             !clone_tls_for_thread(value->owner_slot(), fs_base, tls_base, tls_pages)) ||
            !value->prepare_user_start(entry, user_stack_top, fs_base, argument,
                                       argument1)) {
            if (tls_base != 0 && tls_pages != 0)
                (void) unmap(tls_base, tls_pages * mm::phys_region::frame_size);

            (void) take_thread(value.get());

            return {};
        }

        value->tls_mapping(tls_base, tls_pages);
        value->owns_user_stack(owns_user_stack);

        if (user_stack_base != 0 && user_stack_size != 0)
            value->user_stack_metadata(user_stack_base, user_stack_size);
        else
            value->user_stack_metadata_unsupported();

        if (!scheduler::wake(value.get())) {
            release_thread_stack(value.get());
            release_thread_tls(value.get());
            release_thread(value.get());

            return {};
        }

        return value;
    }

    bool process::clone_tls_for_thread(u32 slot, u64& fs_base, u64& mapping_base,
                                       usz& mapping_pages) {
        if (_tls_tcb == 0) {
            mapping_base  = 0;
            mapping_pages = 0;

            return true;
        }

        const u64 page_bytes = mm::phys_region::frame_size;

        mmap_region* source = nullptr;

        for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
            if (it->covers(_tls_tcb) && it->backing != nullptr) {
                source = it;

                break;
            }
        }

        if (source == nullptr)
            return false;

        if (slot >= thread_admission_limit() ||
            static_cast<u64>(slot) >= user_tls_slot_capacity)
            return false;

        if (source->pages == 0 || source->pages > static_cast<usz>(~u64{} / page_bytes))
            return false;

        const u64 mapping_bytes = static_cast<u64>(source->pages) * page_bytes;
        u64       base          = 0;

        if (!tls_slot_range(slot, mapping_bytes, base))
            return false;

        for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
            if (base < it->end() && it->base < base + mapping_bytes)
                return false;
        }

        tls_thread_pointer tp{};

        if (!locate_tls_thread_pointer(*source, _tls_tcb, tp))
            return false;

        auto* copy = mm::phys_region::create_lazy(source->pages);
        if (copy == nullptr)
            return false;

        const u64 new_fs_base =
            base + static_cast<u64>(tp.page.value) * page_bytes + tp.byte_offset;

        if (!clone_tls_image(*source, *copy, tp, new_fs_base)) {
            copy->release();

            return false;
        }

        u64 installed = 0;

        if (!install_mapping(base, source->pages,
                             map_protection::read | map_protection::write, copy, {}, 0,
                             installed, 0, false, false, base, /*cow=*/false,
                             /*beyond_eof=*/false, /*floor=*/0,
                             /*internal_tls=*/true)) {
            copy->release();

            return false;
        }

        mapping_base  = base;
        mapping_pages = source->pages;
        fs_base       = new_fs_base;

        return true;
    }

    mm::shptr<thread> process::thread_by_tid(tid_t id) {
        arch::interrupt_spinlock_guard guard(_lifecycle_lock);

        for (u32 i = 0; i < _thread_capacity; ++i) {
            if (_threads[i] && _threads[i]->tid() == id)
                return _threads[i];
        }

        return {};
    }

    mm::shptr<thread> process::thread_stack_info(tid_t                  id,
                                                 thread_stack_snapshot& snapshot) {
        arch::interrupt_spinlock_guard guard(_lifecycle_lock);

        for (u32 i = 0; i < _thread_capacity; ++i) {
            if (!_threads[i] || _threads[i]->tid() != id ||
                _threads[i]->state() == thread_state::dead)
                continue;

            snapshot.stack_base = _threads[i]->user_stack_base();
            snapshot.stack_size = _threads[i]->user_stack_size();
            snapshot.detached   = _threads[i]->detached();
            snapshot.supported  = _threads[i]->user_stack_metadata_supported();

            return _threads[i];
        }

        return {};
    }

    bool process::copy_descriptors_from(const process& other) {
        for (u32 fd = 0; fd < max_process_fds; ++fd) {
            auto entry = other._descriptors.get(fd_t{static_cast<i32>(fd)});
            auto copy =
                entry ? mm::share<fs::open_file>(*entry) : mm::shptr<fs::open_file>{};

            if (entry && (!copy || !_descriptors.set(fd_t{static_cast<i32>(fd)}, copy,
                                                     other._descriptors.flags(
                                                         fd_t{static_cast<i32>(fd)}))))
                return false;
        }

        return true;
    }

    mm::shptr<thread> process::create_fork_thread(const arch::user_context& uctx,
                                                  signal_mask    blocked_signals,
                                                  rt_signal_mask blocked_rt_signals,
                                                  u64            user_stack_base,
                                                  usz            user_stack_size) {
        auto value = mm::share<thread>(this, proc::allocate_tid());

        if (!value || !value->prepare_fork_user(uctx))
            return {};

        if (user_stack_base != 0 && user_stack_size != 0)
            value->user_stack_metadata(user_stack_base, user_stack_size);
        else
            value->user_stack_metadata_unsupported();

        value->signals().set_blocked(blocked_signals);
        value->signals().set_rt_blocked(blocked_rt_signals);

        // The child inherits the parent's scheduling credit with a bounded
        // lead.  A fresh thread starts at vruntime 0, which out-ranks every
        // thread that has run since boot: a CPU-bound child would then be
        // re-picked on every preemption until it had burned as much CPU as
        // the whole system (minutes), starving the parent that has to serve
        // it.  The lead keeps the historical "child runs first after fork"
        // order while bounding how long it can hold the CPU.
        if (thread* creator = current_thread(); creator != nullptr) {
            constexpr u64 admission_lead = scheduler::fork_admission_lead_ticks *
                                           static_cast<u64>(scheduler::nice_charge_scale);
            const u64     parent_credit  = creator->vruntime();

            value->charge_runtime(
                parent_credit > admission_lead ? parent_credit - admission_lead : 0);
        }

        if (!add_thread(value))
            return {};

        if (!scheduler::wake(value.get())) {
            release_thread(value.get());

            return {};
        }

        return value;
    }
} // namespace astia::proc

namespace astia::fs {
    bool caller_can_access(file_mode mode, uid_t owner, gid_t group,
                           permission_bits want) {
        proc::process* current = proc::current_process();
        if (current == nullptr)
            return privileged_access(mode, want);

        return current->can_access(mode, owner, group, want);
    }
} // namespace astia::fs
