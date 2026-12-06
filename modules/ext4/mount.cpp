#include <astia/api/errno.h>
#include <astia/log.hpp>
#include <astia/mm/heap.hpp>
#include <astia/strings.hpp>

#include "ext4.hpp"
#include "quota.hpp"
#include "task_result.hpp"

namespace astia::ext4 {
    using logs = astia::log::context<"ext4">;

#if defined(ASTIA_EXT4_TEST_HOOKS)
    namespace {
        bool quota_reconcile_failure = false;
    }
#endif

    namespace {
        /// Releases the mount mutation lock when the coroutine leaves scope.
        struct mutation_guard {
            core::mutex& mutex;
            core::permit permit;

            ~mutation_guard() {
                mutex.unlock(permit);
            }
        };

        /// Keep the journal from auto-committing mid-operation, so a rename
        /// that cannot fit in one transaction fails without staging part of
        /// the change.  Every early return clears the guard through the
        /// destructor; an explicit commit (from finish(0)) still runs.
        struct deferred_commit_guard {
            explicit deferred_commit_guard(volume& v) : _volume(v) {
                _volume.set_deferred_auto_commit(true);
            }

            ~deferred_commit_guard() {
                _volume.set_deferred_auto_commit(false);
            }

            deferred_commit_guard(const deferred_commit_guard&)            = delete;
            deferred_commit_guard& operator=(const deferred_commit_guard&) = delete;

            private:
            volume& _volume;
        };

        constexpr u32 inline_symlink_max = 60;
        constexpr u32 max_name_length    = 255;

        u32 text_length(const char* text) {
            u32 length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            return length;
        }

        u16 with_permissions(const inode_record& node, fs::file_permissions permissions) {
            return static_cast<u16>((node.mode() & 0xF000) |
                                    permissions.chmod_mask().raw());
        }

        u8 dirent_for(node_type_sync type) {
            switch (type) {
            case node_type_sync::regular:
                return dirent_regular;
            case node_type_sync::directory:
                return dirent_directory;
            case node_type_sync::symlink:
                return dirent_symlink;
            case node_type_sync::character:
                return dirent_character;
            case node_type_sync::block:
                return dirent_block;
            case node_type_sync::fifo:
                return dirent_fifo;
            case node_type_sync::socket:
                return dirent_socket;
            default:
                return dirent_unknown;
            }
        }

        fs::file_type convert_dirent(u8 type) {
            switch (type) {
            case dirent_regular:
                return fs::directory_reg;
            case dirent_directory:
                return fs::directory_dir;
            case dirent_symlink:
                return fs::directory_lnk;
            case dirent_character:
                return fs::directory_chr;
            case dirent_block:
                return fs::file_type::block;
            case dirent_fifo:
                return fs::directory_fifo;
            case dirent_socket:
                return fs::directory_sock;
            default:
                return fs::directory_unknown;
            }
        }

        fs::file_type convert_type(node_type_sync type) {
            return convert_dirent(dirent_for(type));
        }

        void stamp_now(inode_record& node, bool atime, bool mtime, bool ctime) {
            const fs::file_timestamps now = fs::current_timestamps();

            if (atime)
                (void) node.set_atime_time(now.atime_sec, now.atime_nsec);

            if (mtime)
                (void) node.set_mtime_time(now.mtime_sec, now.mtime_nsec);

            if (ctime)
                (void) node.set_ctime_time(now.ctime_sec, now.ctime_nsec);
        }

        void apply_timestamps(inode_record& node, const fs::file_timestamps& times) {
            (void) node.set_atime_time(times.atime_sec, times.atime_nsec);
            (void) node.set_mtime_time(times.mtime_sec, times.mtime_nsec);
            (void) node.set_ctime_time(times.ctime_sec, times.ctime_nsec);
        }

        u32 current_seconds() {
            return static_cast<u32>(fs::current_timestamps().mtime_sec);
        }

        constexpr u32 inline_file_bytes = 60;

        /// Bounded copy of an inline directory's dirents: the two inline
        /// regions hold at most a few hundred bytes, so 32 entries and 1 KiB
        /// of names cover any valid layout.
        struct inline_directory_entries {
            static constexpr u32 max_entries    = 32;
            static constexpr u32 max_name_bytes = 1024;

            struct entry {
                u32 inode;
                u8  type;
                u8  name_len;
                u16 name_offset;
            };

            entry entries[max_entries]{};
            u8    names[max_name_bytes]{};
            u32   count    = 0;
            u32   used     = 0;
            bool  overflow = false;
        };

        bool collect_inline_dirent(void* context, const dirent_view& view) {
            auto& collected = *static_cast<inline_directory_entries*>(context);

            if (view.inode == 0)
                return true;

            if ((view.name_len == 1 && view.name[0] == '.') ||
                (view.name_len == 2 && view.name[0] == '.' && view.name[1] == '.'))
                return true;

            if (collected.count >= inline_directory_entries::max_entries ||
                collected.used + view.name_len >
                    inline_directory_entries::max_name_bytes) {
                collected.overflow = true;

                return false;
            }

            inline_directory_entries::entry& slot = collected.entries[collected.count++];

            slot.inode       = view.inode;
            slot.type        = view.type;
            slot.name_len    = view.name_len;
            slot.name_offset = static_cast<u16>(collected.used);

            for (u8 i = 0; i < view.name_len; ++i) {
                collected.names[collected.used + i] = view.name[i];
            }

            collected.used += view.name_len;

            return true;
        }

        /// Replace an inline directory's two dirent regions with a classic
        /// block: ".", ".." and every collected entry, using the linear
        /// insertion and checksum helpers.
        long materialize_inline_directory(volume& v, space& alloc, inode_record& node) {
            if (!node.is_directory())
                return -EINVAL;

            const u32 parent = node.inline_parent();
            if (parent == 0)
                return -EIO;

            inline_directory_entries collected{};

            if (!directory::iterate(v, node, collect_inline_dirent, &collected) ||
                collected.overflow)
                return -EIO;

            node.set_flags((node.flags() & ~inode_inline_data) | inode_extents);
            node.init_extent_root();

            const long rc = directory::initialize(v, alloc, node, node.number, parent);
            if (rc < 0)
                return rc;

            for (u32 i = 0; i < collected.count; ++i) {
                const inline_directory_entries::entry& slot = collected.entries[i];

                char name[max_name_length + 1]{};

                for (u32 j = 0; j < slot.name_len; ++j) {
                    name[j] = static_cast<char>(collected.names[slot.name_offset + j]);
                }

                const long add_rc =
                    directory::add(v, alloc, node, name, slot.inode, slot.type);
                if (add_rc < 0)
                    return add_rc;
            }

            return 0;
        }

        /// Count a read-write mount: bump `s_mnt_count`, wrapping to 1 at
        /// `s_max_mnt_count` (or the field width), and stamp `s_mtime` and
        /// `s_wtime`.
        bool record_mount(volume& v) {
            superblock& sb = v.sb();

            const u16 limit = sb.max_mnt_count();
            u16       count = static_cast<u16>(sb.mnt_count() + 1u);

            if (limit != 0 && count > limit)
                count = 1;

            sb.set_mnt_count(count);
            sb.set_mtime(current_seconds());
            sb.set_wtime(current_seconds());
            v.mark_superblock_dirty();

            return v.write_superblock_home();
        }

        /// Leave a clean superblock behind after the final journal commit.
        bool record_unmount(volume& v) {
            v.sb().set_state(1);
            v.sb().set_wtime(current_seconds());
            v.mark_superblock_dirty();

            return v.write_superblock_home();
        }

        constexpr u32 quota_reconcile_capacity = 1024;
        constexpr u32 quota_reconcile_types    = 3;
        constexpr u32 quota_project_extra_size = 0x20;

        struct quota_transaction_guard {
            volume& v;
            bool    committed = false;

            ~quota_transaction_guard() {
                if (!committed)
                    (void) v.abort_transaction();
            }
        };

        struct quota_reconcile_set {
            quota_dquot* preserved       = nullptr;
            u32          preserved_count = 0;
            quota_dquot* usage           = nullptr;
            u32          usage_count     = 0;
            quota_dquot* entries         = nullptr;
            u32          entry_count     = 0;
            u32          inode_number    = 0;
            bool         active          = false;

            ~quota_reconcile_set() {
                if (preserved != nullptr)
                    mm::heap::free(preserved);

                if (usage != nullptr)
                    mm::heap::free(usage);

                if (entries != nullptr)
                    mm::heap::free(entries);
            }
        };

        struct quota_limit_collector {
            quota_dquot* entries  = nullptr;
            u32          count    = 0;
            u32          capacity = 0;
        };

        bool collect_quota_limit(void* context, const quota_dquot& value) {
            auto& collector = *static_cast<quota_limit_collector*>(context);

            if (collector.count >= collector.capacity)
                return false;

            collector.entries[collector.count++] = value;

            return true;
        }

        quota_dquot* allocate_quota_dquots(u32 count) {
            if (count == 0)
                return nullptr;

            auto memory =
                mm::heap::alloc_zeroed(static_cast<usz>(count) * sizeof(quota_dquot));
            if (!memory)
                return nullptr;

            return reinterpret_cast<quota_dquot*>(memory.value);
        }

        quota_dquot* find_quota_entry(quota_dquot* entries, u32 count, u32 id) {
            u32 low  = 0;
            u32 high = count;

            while (low < high) {
                const u32 middle = low + (high - low) / 2;

                if (entries[middle].id < id)
                    low = middle + 1;
                else
                    high = middle;
            }

            if (low < count && entries[low].id == id)
                return &entries[low];

            return nullptr;
        }

        bool insert_quota_id(quota_dquot* entries, u32& count, u32 capacity, u32 id) {
            u32 low  = 0;
            u32 high = count;

            while (low < high) {
                const u32 middle = low + (high - low) / 2;

                if (entries[middle].id < id)
                    low = middle + 1;
                else
                    high = middle;
            }

            if (low < count && entries[low].id == id)
                return true;

            if (count >= capacity)
                return false;

            for (u32 i = count; i > low; --i) {
                entries[i] = entries[i - 1];
            }

            entries[low]    = quota_dquot{};
            entries[low].id = id;

            ++count;

            return true;
        }

        bool quota_inode_charged(const volume& v, const inode_record& node) {
            if (node.links_count() == 0)
                return false;

            if (node.number == 2)
                return true;

            if (node.number < v.sb().first_ino())
                return false;

            if (node.number == v.sb().project_quota_inum())
                return false;

            if (node.number == v.sb().orphan_file_inum())
                return false;

            return true;
        }

        bool inode_covers_projid(const inode_record& node) {
            return node.inode_size >= 0xA0 &&
                   node.extra_isize() >= quota_project_extra_size;
        }

        u32 inode_project_id(const inode_record& node) {
            return inode_covers_projid(node) ? node.projid() : 0;
        }

        u32 deletion_time() {
            // dtime == 0 means "still linked"; hosts without a realtime clock
            // report 0, so keep the deletion marker nonzero.
            const u32 now = static_cast<u32>(fs::current_timestamps().ctime_sec);

            return now != 0 ? now : 1u;
        }

        void refresh_orphan_checksum(volume& v, u32 inode_number, u32 generation,
                                     u64 physical, u8* block) {
            if (!v.metadata_csum())
                return;

            const u32 block_size = v.block_size();

            store32(block + block_size - 4, 0);
            store32(block + block_size - 4,
                    orphan_block_checksum(v.checksum_seed(), inode_number, generation,
                                          physical, block, block_size));
        }

        struct directory_context {
            u64            wanted;
            u64            ordinal = 0;
            char*          name;
            u32            capacity;
            fs::file_type* type;
            u64*           inode;
            long           result = 0;
        };

        bool copy_name(char* destination, const u8* source, u8 length, u32 capacity) {
            if (static_cast<u32>(length) + 1 > capacity)
                return false;

            for (u32 i = 0; i < length; ++i) {
                destination[i] = static_cast<char>(source[i]);
            }

            destination[length] = '\0';

            return true;
        }

        bool enumerate_entry(void* opaque, const dirent_view& entry) {
            auto& context = *static_cast<directory_context*>(opaque);

            if (entry.inode == 0)
                return true;

            if (context.ordinal++ != context.wanted)
                return true;

            if (!copy_name(context.name, entry.name, entry.name_len, context.capacity)) {
                context.result = -ENAMETOOLONG;

                return false;
            }

            *context.type  = convert_dirent(entry.type);
            context.result = 1;

            if (context.inode != nullptr)
                *context.inode = entry.inode;

            return false;
        }
    } // namespace

    core::task<i64> mount::source_read(void* context, void* buffer, u32 length,
                                       u64 offset, core::cltoken token) {
        auto* self = static_cast<mount*>(context);

        if (self == nullptr || !self->_source || (buffer == nullptr && length != 0))
            co_return static_cast<i64>(-EIO);

        const long size   = self->_source->size();
        const u32  sector = self->_source->block_size();

        if (sector == 0 || sector > sector_size_max || size < 0 ||
            offset > static_cast<u64>(size) ||
            static_cast<u64>(length) > static_cast<u64>(size) - offset)
            co_return static_cast<i64>(-EIO);

        auto result = co_await self->_source->read(
            span<u8>(static_cast<u8*>(buffer), length), offset, token);
        if (!result)
            co_return error_errno(result.error);

        co_return result.value;
    }

    core::task<i64> mount::source_write(void* context, const void* buffer, u32 length,
                                        u64 offset, core::cltoken token) {
        auto* self = static_cast<mount*>(context);

        if (self == nullptr || !self->_source || (buffer == nullptr && length != 0))
            co_return static_cast<i64>(-EIO);

        const long size   = self->_source->size();
        const u32  sector = self->_source->block_size();

        if (sector == 0 || sector > sector_size_max || size < 0 ||
            offset > static_cast<u64>(size) ||
            static_cast<u64>(length) > static_cast<u64>(size) - offset)
            co_return static_cast<i64>(-EIO);

        auto result = co_await self->_source->write(
            span<const u8>(static_cast<const u8*>(buffer), length), offset, token);
        if (!result)
            co_return error_errno(result.error);

        co_return result.value;
    }

    void mount::source_service(void* context) {
        auto* self = static_cast<mount*>(context);

        if (self == nullptr || !self->_source)
            return;

        auto parent = self->_source->parent();
        if (parent)
            parent->service_ready();
    }

    mount::mount(const char* source) {
        if (source == nullptr)
            return;

        u32 i = 0;

        for (; i + 1 < fs::path_max && source[i] != '\0'; ++i) {
            _source_path[i] = source[i];
        }

        _source_path[i] = '\0';
    }

    mount::~mount() {
        // unmount_type() drops the mount without a VFS sync hook, so flush the
        // mounted journal here. A simulated power loss must not write anything.
        if (_writable && !_journal.crashed()) {
            if (reconcile_quota() < 0)
                logs::error("quota usage reconciliation failed; leaving the "
                            "filesystem dirty for the next mount");
            else if (_volume.sync())
                (void) record_unmount(_volume);
        }

        if (_volume.mmp_acquired() && !_journal.crashed())
            (void) _volume.release_mmp();

        _volume.attach_journal(nullptr);
    }

#if defined(ASTIA_EXT4_TEST_HOOKS)
    bool mount::test_set_quota_reconcile_failure(bool enabled) {
        quota_reconcile_failure = enabled;

        return true;
    }
#endif

    long mount::reconcile_quota() {
        if (!_writable)
            return 0;

        if ((_volume.feature_ro_compat() & ro_quota) == 0)
            return 0;

        const quota_type types[quota_reconcile_types] = {
            quota_type::user,
            quota_type::group,
            quota_type::project,
        };

        quota_reconcile_set sets[quota_reconcile_types];
        inode_record        nodes[quota_reconcile_types];

        bool any_active = false;

        for (u32 i = 0; i < quota_reconcile_types; ++i) {
            const u32 inode_number = quota_inode_number(_volume, types[i]);
            if (inode_number == 0)
                continue;

            sets[i].active       = true;
            sets[i].inode_number = inode_number;
            any_active           = true;
        }

        if (!any_active)
            return 0;

        if (_journal.crashed() || _volume.failed())
            return 0;

        _volume.sb().set_state(static_cast<u16>(_volume.sb().state() & ~u16{1}));
        _volume.mark_superblock_dirty();

        if (!_volume.commit()) {
            logs::error("cannot mark the filesystem dirty for quota reconcile");

            return -EIO;
        }

        quota_transaction_guard guard{_volume};

#if defined(ASTIA_EXT4_TEST_HOOKS)
        if (quota_reconcile_failure) {
            quota_reconcile_failure = false;

            logs::error("injected quota reconciliation failure");

            return -EIO;
        }
#endif

        // First inode-table pass: collect the owner ids.  The second pass runs
        // after the quota files grow so their own i_blocks are charged too.
        for (u32 i = 0; i < quota_reconcile_types; ++i) {
            if (!sets[i].active)
                continue;

            if (!_volume.read_inode(sets[i].inode_number, nodes[i])) {
                logs::error("cannot read quota inode %u",
                            static_cast<unsigned>(sets[i].inode_number));

                return -EIO;
            }

            quota_file file(_volume, _space, nodes[i]);

            if (!file.open()) {
                logs::error("cannot open quota inode %u",
                            static_cast<unsigned>(sets[i].inode_number));

                return -EIO;
            }

            sets[i].preserved = allocate_quota_dquots(quota_reconcile_capacity);

            if (sets[i].preserved == nullptr) {
                logs::error("cannot allocate preserved quota entries for type %u",
                            static_cast<unsigned>(i));

                return -ENOMEM;
            }

            quota_limit_collector collector{sets[i].preserved, 0,
                                            quota_reconcile_capacity};

            if (!file.scan(collect_quota_limit, &collector)) {
                logs::error("cannot scan quota inode %u",
                            static_cast<unsigned>(sets[i].inode_number));

                return -EIO;
            }

            sets[i].preserved_count = collector.count;

            for (u32 entry = 1; entry < sets[i].preserved_count; ++entry) {
                if (sets[i].preserved[entry].id <= sets[i].preserved[entry - 1].id) {
                    logs::error("quota inode %u has unordered entries",
                                static_cast<unsigned>(sets[i].inode_number));

                    return -EIO;
                }
            }

            sets[i].usage = allocate_quota_dquots(quota_reconcile_capacity);

            if (sets[i].usage == nullptr) {
                logs::error("cannot allocate quota ids for type %u",
                            static_cast<unsigned>(i));

                return -ENOMEM;
            }
        }

        for (u32 number = 1; number <= _volume.inodes_count(); ++number) {
            inode_record node;

            if (!_volume.read_inode(number, node, false)) {
                logs::error("cannot read inode %u during quota reconcile",
                            static_cast<unsigned>(number));

                return -EIO;
            }

            if (node.links_count() == 0)
                continue;

            if (!quota_inode_charged(_volume, node))
                continue;

            const u32 uid    = node.uid();
            const u32 gid    = node.gid();
            const u32 projid = inode_project_id(node);

            for (u32 i = 0; i < quota_reconcile_types; ++i) {
                if (!sets[i].active)
                    continue;

                if (types[i] == quota_type::project && _volume.inode_size() <= 128)
                    continue;

                u32 id = uid;

                if (types[i] == quota_type::group)
                    id = gid;
                else if (types[i] == quota_type::project)
                    id = projid;

                if (!insert_quota_id(sets[i].usage, sets[i].usage_count,
                                     quota_reconcile_capacity, id)) {
                    logs::error("too many quota ids for type %u",
                                static_cast<unsigned>(i));

                    return -ENOMEM;
                }
            }
        }

        for (u32 i = 0; i < quota_reconcile_types; ++i) {
            if (!sets[i].active)
                continue;

            const u32 total = sets[i].preserved_count + sets[i].usage_count;

            sets[i].entries = allocate_quota_dquots(total);

            if (total != 0 && sets[i].entries == nullptr) {
                logs::error("cannot allocate reconciled quota entries for type %u",
                            static_cast<unsigned>(i));

                return -ENOMEM;
            }

            u32 preserved = 0;
            u32 usage     = 0;
            u32 merged    = 0;

            while (preserved < sets[i].preserved_count || usage < sets[i].usage_count) {
                if (usage < sets[i].usage_count &&
                    (preserved >= sets[i].preserved_count ||
                     sets[i].usage[usage].id < sets[i].preserved[preserved].id)) {
                    sets[i].entries[merged]    = quota_dquot{};
                    sets[i].entries[merged].id = sets[i].usage[usage].id;

                    ++usage;
                }
                else {
                    sets[i].entries[merged]           = sets[i].preserved[preserved];
                    sets[i].entries[merged].curspace  = 0;
                    sets[i].entries[merged].curinodes = 0;

                    if (usage < sets[i].usage_count &&
                        sets[i].usage[usage].id == sets[i].preserved[preserved].id)
                        ++usage;

                    ++preserved;
                }

                ++merged;
            }

            sets[i].entry_count = merged;

            mm::heap::free(sets[i].preserved);

            sets[i].preserved = nullptr;

            mm::heap::free(sets[i].usage);

            sets[i].usage = nullptr;

            quota_file file(_volume, _space, nodes[i]);

            if (!file.open()) {
                logs::error("cannot reopen quota inode %u",
                            static_cast<unsigned>(sets[i].inode_number));

                return -EIO;
            }

            const u32 blocks = file.required_blocks(sets[i].entries, sets[i].entry_count);

            if (blocks == 0 || !file.grow(blocks)) {
                logs::error("cannot grow quota inode %u to %u blocks",
                            static_cast<unsigned>(sets[i].inode_number),
                            static_cast<unsigned>(blocks));

                return -EIO;
            }
        }

        for (u32 number = 1; number <= _volume.inodes_count(); ++number) {
            inode_record node;

            if (!_volume.read_inode(number, node, false)) {
                logs::error("cannot read inode %u during quota usage scan",
                            static_cast<unsigned>(number));

                return -EIO;
            }

            if (node.links_count() == 0)
                continue;

            if (!quota_inode_charged(_volume, node))
                continue;

            const u32 uid    = node.uid();
            const u32 gid    = node.gid();
            const u32 projid = inode_project_id(node);

            for (u32 i = 0; i < quota_reconcile_types; ++i) {
                if (!sets[i].active)
                    continue;

                if (types[i] == quota_type::project && _volume.inode_size() <= 128)
                    continue;

                u32 id = uid;

                if (types[i] == quota_type::group)
                    id = gid;
                else if (types[i] == quota_type::project)
                    id = projid;

                quota_dquot* entry =
                    find_quota_entry(sets[i].entries, sets[i].entry_count, id);
                if (entry == nullptr) {
                    logs::error("quota id %u missing from type %u",
                                static_cast<unsigned>(id), static_cast<unsigned>(i));

                    return -EIO;
                }

                entry->curspace += node.blocks() * 512;
                entry->curinodes += 1;
            }
        }

        for (u32 i = 0; i < quota_reconcile_types; ++i) {
            if (!sets[i].active)
                continue;

            quota_file file(_volume, _space, nodes[i]);

            if (!file.open() || !file.rebuild(sets[i].entries, sets[i].entry_count)) {
                logs::error("cannot rebuild quota inode %u",
                            static_cast<unsigned>(sets[i].inode_number));

                return -EIO;
            }
        }

        if (!_volume.commit()) {
            logs::error("quota reconciliation commit failed");

            return -EIO;
        }

        guard.committed = true;

        _volume.sb().set_state(1);
        _volume.mark_superblock_dirty();

        if (!_volume.commit()) {
            logs::error("cannot mark the filesystem clean after quota reconcile");

            return -EIO;
        }

        logs::info("quota usage reconciled");

        return 0;
    }

    bool mount::initialize() {
        if (_source_path[0] != '/')
            return false;

        _source = fs::open(_source_path, ASTIA_AIO_O_RDWR);

        bool requested_writable = true;

        if (!_source) {
            _source            = fs::open(_source_path, ASTIA_AIO_O_RDONLY);
            requested_writable = false;
        }

        if (!_source || !_source->mode().is_block_device())
            return false;

        const long source_size = _source->size();
        if (source_size <= 0)
            return false;

        device_io io{source_read,
                     source_write,
                     source_service,
                     this,
                     static_cast<u64>(source_size),
                     _source->block_size()};

        if (!_volume.open(io, requested_writable))
            return false;

        const bool quota_dirty = (_volume.sb().state() & 1u) == 0;

        if (_volume.has_mmp()) {
            if (_volume.writable()) {
                // Acquire before any journal replay or superblock write: a
                // foreign active writer must cost this mount nothing.
                if (!_volume.acquire_mmp(&fs::realtime_now)) {
                    logs::error("mmp block is held by an active writer or corrupt; "
                                "refusing mount");

                    return false;
                }
            }
            else {
                logs::warning("mmp feature present on a read-only source; "
                              "mounting read-only without acquiring");
            }
        }

        const bool has_journal    = _volume.has_journal();
        const bool has_filetype   = _volume.has_filetype_feature();
        const bool has_inline     = _volume.has_inline_data();
        bool       journal_ready  = false;
        bool       quota_recovery = (_volume.feature_incompat() & incompat_recover) != 0;

        if (has_journal) {
            if (_journal.open(_volume, _volume.journal_inum())) {
                journal_ready = true;
            }
            else if (_journal.requires_recovery()) {
                logs::error("journal needs replay but cannot be opened");

                return false;
            }
            else {
                logs::error("journal unsupported; mounting read-only");
            }
        }

        if (journal_ready && _journal.requires_recovery()) {
            if (!_volume.writable()) {
                logs::error("journal needs replay on a read-only device");

                return false;
            }

            if (!_journal.recover(_volume)) {
                logs::error("journal replay failed; refusing mount");

                return false;
            }

            quota_recovery = true;
        }

        if (_volume.writable() && has_filetype && journal_ready &&
            !_journal.requires_recovery() &&
            (_volume.feature_incompat() & incompat_recover) != 0) {
            _volume.sb().set_feature_incompat(_volume.feature_incompat() &
                                              ~incompat_recover);
            _volume.sb().set_state(1);

            if (!_volume.write_superblock_home()) {
                logs::error("stale recovery marker could not be cleared");

                return false;
            }
        }

        bool writable = false;

        if (!has_filetype) {
            logs::warning("dirent filetype feature missing; mounting read-only");
        }
        else if (has_inline && !_volume.has_extents_feature()) {
            logs::warning("inline_data without extents; mounting read-only");
        }
        else if (_volume.writable()) {
            if (!has_journal) {
                writable = true;
            }
            else if (journal_ready) {
                if (!_journal.enable_checksums(_volume)) {
                    logs::error("journal cannot be upgraded; mounting read-only");
                }
                else {
                    _volume.attach_journal(&_journal);

                    writable = true;
                }
            }
        }

        if (_volume.sb().last_orphan() != 0 || _volume.orphan_present()) {
            if (writable) {
                if (!process_orphans()) {
                    logs::error("orphan cleanup failed; refusing mount");
                    _volume.attach_journal(nullptr);

                    return false;
                }
            }
            else {
                logs::warning("orphans not processed on a read-only mount");
            }
        }

        _writable = writable;

        if (!writable && _volume.mmp_acquired()) {
            logs::warning("mmp acquired but the mount fell back to read-only; "
                          "releasing");

            (void) _volume.release_mmp();
        }

        if (_volume.blocks_count() == 0 ||
            _volume.blocks_count() * static_cast<u64>(_volume.block_size()) >
                static_cast<u64>(source_size))
            return false;

        inode_record root;

        if (!_volume.read_inode(2, root) || !root.is_directory())
            return false;

        if (writable && !record_mount(_volume)) {
            logs::error("mount counters could not be written");

            return false;
        }

        if (_writable && (quota_recovery || quota_dirty) && reconcile_quota() < 0)
            logs::error("quota reconciliation failed; leaving the filesystem dirty");

        if (writable) {
            const u32 unenforced = _volume.feature_ro_compat() & (ro_quota | ro_verity);
            if (unenforced != 0)
                logs::warning("ro_compat features 0x%x not enforced (quota/verity)",
                              unenforced);
        }

        return true;
    }

    bool mount::cleanup_orphan_inode(inode_record& node) {
        if (node.links_count() == 0) {
            if (!extent::free_all(_volume, _space, node))
                return false;

            return _space.free_inode(node);
        }

        node.set_dtime(0);

        return _volume.write_inode(node);
    }

    bool mount::cleanup_orphan_file() {
        const u32 number = _volume.sb().orphan_file_inum();
        if (number == 0)
            return true;

        inode_record node;

        if (!_volume.read_inode(number, node))
            return false;

        const u32 block_size = _volume.block_size();

        if (block_size < 12 || block_size > sector_size_max)
            return false;

        const u64 blocks = node.size() / block_size;

        if (blocks > _volume.blocks_count() || blocks > ~u32{0})
            return false;

        for (u64 logical = 0; logical < blocks; ++logical) {
            u64 physical = 0;

            if (!extent::map(_volume, node, static_cast<u32>(logical), physical))
                return false;

            u8 block[sector_size_max];

            if (!_volume.read_block(physical, block))
                return false;

            if (load32(block + block_size - 8) != orphan_file_magic) {
                logs::error("orphan file block magic is invalid");

                return false;
            }

            if (_volume.metadata_csum()) {
                const u32 stored = load32(block + block_size - 4);
                const u32 actual =
                    orphan_block_checksum(_volume.checksum_seed(), number,
                                          node.generation(), physical, block, block_size);

                if (actual != stored) {
                    logs::error("orphan file block checksum is invalid");

                    return false;
                }
            }

            for (u32 offset = 0; offset + 4 <= block_size - 8; offset += 4) {
                const u32 orphan_number = load32(block + offset);
                if (orphan_number == 0)
                    continue;

                inode_record orphan;

                if (!_volume.read_inode(orphan_number, orphan) ||
                    !cleanup_orphan_inode(orphan))
                    return false;

                store32(block + offset, 0);
            }

            refresh_orphan_checksum(_volume, number, node.generation(), physical, block);

            if (!_volume.write_block(physical, block))
                return false;
        }

        return true;
    }

    bool mount::orphan_add(inode_record& node) {
        const u32 number = _volume.sb().orphan_file_inum();

        if ((_volume.feature_compat() & compat_orphan_file) != 0 && number != 0) {
            inode_record file;

            if (!_volume.read_inode(number, file))
                return false;

            const u32 block_size = _volume.block_size();

            if (block_size < 12 || block_size > sector_size_max)
                return false;

            const u64 blocks = file.size() / block_size;

            if (blocks > _volume.blocks_count() || blocks > ~u32{0})
                return false;

            for (u64 logical = 0; logical < blocks; ++logical) {
                u64 physical = 0;

                if (!extent::map(_volume, file, static_cast<u32>(logical), physical))
                    return false;

                u8 block[sector_size_max];

                if (!_volume.read_block(physical, block))
                    return false;

                if (load32(block + block_size - 8) != orphan_file_magic)
                    return false;

                if (_volume.metadata_csum() &&
                    orphan_block_checksum(_volume.checksum_seed(), number,
                                          file.generation(), physical, block,
                                          block_size) != load32(block + block_size - 4))
                    return false;

                for (u32 offset = 0; offset + 4 <= block_size - 8; offset += 4) {
                    if (load32(block + offset) != 0)
                        continue;

                    store32(block + offset, node.number);
                    refresh_orphan_checksum(_volume, number, file.generation(), physical,
                                            block);

                    if (!_volume.write_block(physical, block))
                        return false;

                    _volume.sb().set_feature_ro_compat(_volume.feature_ro_compat() |
                                                       ro_orphan_present);

                    if (!_volume.write_superblock_home())
                        return false;

                    _volume.mark_superblock_dirty();
                    node.set_dtime(deletion_time());

                    return true;
                }
            }

            return false;
        }

        node.set_dtime(_volume.sb().last_orphan());
        _volume.sb().set_last_orphan(node.number);
        _volume.mark_superblock_dirty();

        return true;
    }

    bool mount::orphan_remove(inode_record& node) {
        const u32 number = _volume.sb().orphan_file_inum();

        if ((_volume.feature_compat() & compat_orphan_file) != 0 && number != 0) {
            inode_record file;

            if (!_volume.read_inode(number, file))
                return false;

            const u32 block_size = _volume.block_size();

            if (block_size < 12 || block_size > sector_size_max)
                return false;

            const u64 blocks = file.size() / block_size;

            if (blocks > _volume.blocks_count() || blocks > ~u32{0})
                return false;

            for (u64 logical = 0; logical < blocks; ++logical) {
                u64 physical = 0;

                if (!extent::map(_volume, file, static_cast<u32>(logical), physical))
                    return false;

                u8 block[sector_size_max];

                if (!_volume.read_block(physical, block))
                    return false;

                if (load32(block + block_size - 8) != orphan_file_magic)
                    return false;

                if (_volume.metadata_csum() &&
                    orphan_block_checksum(_volume.checksum_seed(), number,
                                          file.generation(), physical, block,
                                          block_size) != load32(block + block_size - 4))
                    return false;

                for (u32 offset = 0; offset + 4 <= block_size - 8; offset += 4) {
                    if (load32(block + offset) != node.number)
                        continue;

                    store32(block + offset, 0);
                    refresh_orphan_checksum(_volume, number, file.generation(), physical,
                                            block);

                    return _volume.write_block(physical, block);
                }
            }

            return false;
        }

        const u32 head = _volume.sb().last_orphan();
        if (head == 0)
            return false;

        if (head == node.number) {
            _volume.sb().set_last_orphan(node.dtime());
            _volume.mark_superblock_dirty();

            return true;
        }

        const u64 limit    = static_cast<u64>(_volume.inodes_count()) + 1;
        u32       previous = head;
        u64       walked   = 0;

        while (previous != 0) {
            if (++walked > limit)
                return false;

            inode_record current;

            if (!_volume.read_inode(previous, current))
                return false;

            const u32 following = current.dtime();

            if (following == node.number) {
                current.set_dtime(node.dtime());

                return _volume.write_inode(current);
            }

            if (following == 0 || following == previous)
                return false;

            previous = following;
        }

        return false;
    }

    bool mount::process_orphans() {
        if (!_volume.writable())
            return false;

        u32       next       = _volume.sb().last_orphan();
        u64       walked     = 0;
        const u64 walk_limit = static_cast<u64>(_volume.inodes_count()) + 1;

        while (next != 0) {
            if (++walked > walk_limit) {
                logs::error("orphan list exceeds the walk limit");

                return false;
            }

            inode_record node;

            if (!_volume.read_inode(next, node))
                return false;

            const u32 following = node.dtime();

            if (!cleanup_orphan_inode(node))
                return false;

            next = following;
        }

        _volume.sb().set_last_orphan(0);

        if (_volume.orphan_present() && !cleanup_orphan_file())
            return false;

        _volume.sb().set_feature_ro_compat(_volume.feature_ro_compat() &
                                           ~ro_orphan_present);
        _volume.sb().set_state(1);
        _volume.mark_superblock_dirty();

        return _volume.commit();
    }

    long mount::finish(long result) {
        if (result < 0) {
            (void) _volume.abort_transaction();

            return result;
        }

        if (_volume.failed()) {
            logs::error("journal checkpoint previously failed; refusing writes");
            (void) _volume.abort_transaction();

            return -EIO;
        }

        if (!_volume.commit()) {
            if (_volume.failed())
                logs::error("journal checkpoint failed; filesystem is now read-only");

            (void) _volume.abort_transaction();

            return -EIO;
        }

        return result;
    }

    bool mount::split_parent(const char* path, char* parent, u32 parent_capacity,
                             char* name, u32 name_capacity) {
        if (path == nullptr || parent == nullptr || name == nullptr || path[0] != '/' ||
            parent_capacity == 0 || name_capacity == 0)
            return false;

        const u32 length = text_length(path);

        if (length == 0 || length >= fs::path_max)
            return false;

        if (path[length - 1] == '/')
            return false;

        u32 start = length;

        while (start != 0 && path[start - 1] != '/') {
            --start;
        }

        const u32 name_length = length - start;

        if (name_length == 0 || name_length > max_name_length ||
            name_length + 1 > name_capacity)
            return false;

        for (u32 i = 0; i < name_length; ++i) {
            if (path[start + i] == '/')
                return false;

            name[i] = path[start + i];
        }

        name[name_length] = '\0';

        u32 parent_length = start == 0 ? 0 : start - 1;

        while (parent_length > 1 && path[parent_length - 1] == '/') {
            --parent_length;
        }

        if (parent_length == 0) {
            if (parent_capacity < 2)
                return false;

            parent[0] = '/';
            parent[1] = '\0';

            return true;
        }

        if (parent_length + 1 > parent_capacity)
            return false;

        for (u32 i = 0; i < parent_length; ++i) {
            parent[i] = path[i];
        }

        parent[parent_length] = '\0';

        return true;
    }

    bool mount::lookup(const char* path, inode_record& node) const {
        if (path == nullptr || path[0] != '/')
            return false;

        inode_record current;

        if (!_volume.read_inode(2, current) || !current.is_directory())
            return false;

        u32 at = 0;

        while (path[at] != '\0') {
            while (path[at] == '/') {
                ++at;
            }

            if (path[at] == '\0')
                break;

            char component[max_name_length + 1]{};
            u32  length = 0;

            while (path[at] != '\0' && path[at] != '/') {
                if (length + 1 >= sizeof component)
                    return false;

                component[length++] = path[at++];
            }

            component[length] = '\0';

            if (string_equal(component, "."))
                continue;

            if (!current.is_directory())
                return false;

            if (string_equal(component, "..")) {
                u32 parent_number = 0;
                u8  type          = 0;

                inode_record parent;

                if ((current.flags() & inode_index) != 0 || current.is_inline()) {
                    if (!directory::parent_inode(_volume, current, parent_number))
                        return false;
                }
                else if (!directory::find(_volume, current, "..", parent_number, type)) {
                    return false;
                }

                if (!_volume.read_inode(parent_number, parent))
                    return false;

                current = parent;

                continue;
            }

            u32 child_number = 0;
            u8  type         = 0;

            inode_record child;

            if (!directory::find(_volume, current, component, child_number, type) ||
                !_volume.read_inode(child_number, child))
                return false;

            current = child;
        }

        node = current;

        return true;
    }

    core::task<bool> mount::lookup_async(const char* path, inode_record& node,
                                         core::cltoken token) const {
        if (path == nullptr || path[0] != '/')
            co_return false;

        // Read-only walk: it holds no mount lock across a device wait and
        // mutates neither the inode table nor the mount's open references.
        inode_record current;

        if (!task_ok(co_await _volume.read_inode_async(2, current, true, token)) ||
            !current.is_directory())
            co_return false;

        u32 at = 0;

        while (path[at] != '\0') {
            while (path[at] == '/') {
                ++at;
            }

            if (path[at] == '\0')
                break;

            char component[max_name_length + 1]{};
            u32  length = 0;

            while (path[at] != '\0' && path[at] != '/') {
                if (length + 1 >= sizeof component)
                    co_return false;

                component[length++] = path[at++];
            }

            component[length] = '\0';

            if (string_equal(component, "."))
                continue;

            if (!current.is_directory())
                co_return false;

            if (string_equal(component, "..")) {
                u32 parent_number = 0;

                if ((current.flags() & inode_index) != 0 || current.is_inline()) {
                    if (!task_ok(co_await directory::parent_inode_async(
                            _volume, current, parent_number, token)))
                        co_return false;
                }
                else {
                    u8 type = 0;

                    if (!task_ok(co_await directory::find_async(
                            _volume, current, "..", parent_number, type, token)))
                        co_return false;
                }

                inode_record parent;

                if (!task_ok(co_await _volume.read_inode_async(parent_number, parent,
                                                               true, token)))
                    co_return false;

                current = parent;

                continue;
            }

            u32 child_number = 0;
            u8  type         = 0;

            inode_record child;

            if (!task_ok(co_await directory::find_async(_volume, current, component,
                                                        child_number, type, token)) ||
                !task_ok(
                    co_await _volume.read_inode_async(child_number, child, true, token)))
                co_return false;

            current = child;
        }

        node = current;

        co_return true;
    }

    long mount::resolve_parent(const char* path, inode_record& parent,
                               char name[256]) const {
        char parent_path[fs::path_max]{};

        if (!split_parent(path, parent_path, sizeof parent_path, name, 256))
            return -EINVAL;

        if (!lookup(parent_path, parent))
            return -ENOENT;

        if (!parent.is_directory())
            return -ENOTDIR;

        return 0;
    }

    bool mount::parent_lookup(const char* path, inode_record& parent, char* name) const {
        return name != nullptr && resolve_parent(path, parent, name) == 0;
    }

    fs::file_type mount::vfs_type(ext4::node_type_sync type) {
        return convert_type(type);
    }

    fs::file_mode mount::vfs_mode(const inode_record& node) {
        return fs::file_mode(vfs_type(node.type()),
                             fs::file_permissions(static_cast<u16>(node.mode() & 07777)));
    }

    long mount::read_inline(const inode_record& node, void* buffer, u32 count,
                            u64 offset) const {
        constexpr u32 inline_block_bytes = 60;

        const u64 size = node.size();
        const u32 in_block =
            size < inline_block_bytes ? static_cast<u32>(size) : inline_block_bytes;

        u32 ea_offset = 0;
        u32 ea_size   = 0;

        const u8* ea_data = nullptr;

        if (size > in_block) {
            if (!node.inline_system_data(ea_offset, ea_size))
                return -EIO;

            if (size - in_block > ea_size)
                return -EIO;

            ea_data = node.raw + ea_offset;
        }

        auto* output = static_cast<u8*>(buffer);

        u32 copied   = 0;
        u64 position = offset;

        while (copied < count) {
            if (position < in_block) {
                const u32 available = in_block - static_cast<u32>(position);
                const u32 amount =
                    count - copied < available ? count - copied : available;

                for (u32 i = 0; i < amount; ++i) {
                    output[copied + i] = node.block_area()[position + i];
                }

                copied += amount;
                position += amount;

                continue;
            }

            const u32 ea_position = static_cast<u32>(position - in_block);
            const u32 available   = ea_size - ea_position;
            const u32 amount = count - copied < available ? count - copied : available;

            for (u32 i = 0; i < amount; ++i) {
                output[copied + i] = ea_data[ea_position + i];
            }

            copied += amount;
            position += amount;
        }

        return static_cast<long>(count);
    }

    long mount::do_read_file(const inode_record& node, void* buffer, u32 length,
                             u64 offset) const {
        if (node.is_directory())
            return -EISDIR;

        if (buffer == nullptr && length != 0)
            return -EINVAL;

        if (length == 0 || offset >= node.size())
            return 0;

        const u64 available = node.size() - offset;
        const u32 count     = available < length ? static_cast<u32>(available) : length;

        if (node.is_inline())
            return read_inline(node, buffer, count, offset);

        const u32 block_size = _volume.block_size();

        if (block_size == 0 || block_size > 4096)
            return -EIO;

        auto* output = static_cast<u8*>(buffer);

        u64 position  = offset;
        u32 remaining = count;

        while (remaining != 0) {
            const u32 logical  = static_cast<u32>(position / block_size);
            const u32 within   = static_cast<u32>(position % block_size);
            const u32 need     = block_size - within;
            const u32 amount   = remaining < need ? remaining : need;
            u64       physical = 0;

            if (!extent::map(_volume, node, logical, physical))
                return -EIO;

            if (physical == 0) {
                for (u32 i = 0; i < amount; ++i) {
                    output[i] = 0;
                }
            }
            else {
                u8 block[4096]{};

                if (!_volume.read_block(physical, block))
                    return -EIO;

                for (u32 i = 0; i < amount; ++i) {
                    output[i] = block[within + i];
                }
            }

            output += amount;
            position += amount;
            remaining -= amount;
        }

        return static_cast<long>(count);
    }

    long mount::deinline(inode_record& node) {
        if (!node.is_inline())
            return 0;

        if (!_writable)
            return -EROFS;

        if (!_volume.has_extents_feature()) {
            (void) _volume.abort_transaction();

            return -EOPNOTSUPP;
        }

        long rc = 0;

        if (node.is_directory()) {
            rc = materialize_inline_directory(_volume, _space, node);
        }
        else if (node.is_regular()) {
            const u32 block_size = _volume.block_size();

            if (block_size == 0 || block_size > sector_size_max) {
                rc = -EIO;
            }
            else {
                const u64 size = node.size();
                const u32 in_block =
                    size < inline_file_bytes ? static_cast<u32>(size) : inline_file_bytes;
                u32 ea_offset = 0;
                u32 ea_size   = 0;

                const u8* ea_data = nullptr;

                if (size > inline_file_bytes) {
                    if (!node.inline_system_data(ea_offset, ea_size) ||
                        size - inline_file_bytes > ea_size)
                        rc = -EIO;
                    else
                        ea_data = node.raw + ea_offset;
                }

                if (rc == 0) {
                    u8 data[sector_size_max]{};

                    for (u32 i = 0; i < in_block; ++i) {
                        data[i] = node.block_area()[i];
                    }

                    const u32 tail = ea_data == nullptr
                                         ? 0
                                         : static_cast<u32>(size - inline_file_bytes);

                    for (u32 i = 0; i < tail; ++i) {
                        data[in_block + i] = ea_data[i];
                    }

                    node.set_flags((node.flags() & ~inode_inline_data) | inode_extents);
                    node.init_extent_root();

                    u64 physical = 0;

                    if (!extent::map_or_alloc(_volume, _space, node, 0, physical))
                        rc = -ENOSPC;
                    else if (!_volume.write_data_block(physical, data))
                        rc = -EIO;
                }
            }
        }
        else {
            rc = -EOPNOTSUPP;
        }

        if (rc < 0)
            (void) _volume.abort_transaction();

        return rc;
    }

    bool mount::refuses_verity_write(const inode_record& node) const {
        return (node.flags() & inode_verity) != 0;
    }

    long mount::do_write_file(inode_record& node, const void* buffer, u32 length,
                              u64 offset) {
        if (!_writable)
            return -EROFS;

        if (node.is_directory())
            return -EISDIR;

        if (refuses_verity_write(node))
            return -EPERM;

        if (buffer == nullptr && length != 0)
            return -EINVAL;

        if (length == 0)
            return 0;

        const u32 block_size = _volume.block_size();
        const u64 max_blocks = extent::max_blocks(_volume, node);

        if (block_size == 0 || block_size > 4096 || max_blocks == 0)
            return -EFBIG;

        const u64 limit = max_blocks * static_cast<u64>(block_size);

        if (offset > limit || length > limit - offset)
            return -EFBIG;

        if (node.is_inline()) {
            const long rc = deinline(node);
            if (rc < 0) {
                (void) reload_inode(node);

                return rc;
            }
        }

        auto* input = static_cast<const u8*>(buffer);

        u64  position  = offset;
        u32  remaining = length;
        u32  written   = 0;
        long error     = 0;
        u8   scratch[4096]{};

        while (remaining != 0) {
            const u32  logical  = static_cast<u32>(position / block_size);
            const u32  within   = static_cast<u32>(position % block_size);
            const u32  need     = block_size - within;
            const u32  amount   = remaining < need ? remaining : need;
            u64        existing = 0;
            const bool present =
                extent::map(_volume, node, logical, existing) && existing != 0;
            u64 physical = 0;

            if (!extent::map_or_alloc(_volume, _space, node, logical, physical)) {
                error = -ENOSPC;

                (void) reload_inode(node);

                break;
            }

            if (within == 0 && amount == block_size) {
                if (!_volume.write_data_block(physical, input)) {
                    error = -EIO;

                    (void) reload_inode(node);

                    break;
                }
            }
            else {
                if (present) {
                    if (!_volume.read_block(physical, scratch)) {
                        error = -EIO;

                        (void) reload_inode(node);

                        break;
                    }
                }
                else {
                    for (u32 i = 0; i < block_size; ++i) {
                        scratch[i] = 0;
                    }
                }

                for (u32 i = 0; i < amount; ++i) {
                    scratch[within + i] = input[i];
                }

                if (!_volume.write_data_block(physical, scratch)) {
                    error = -EIO;

                    (void) reload_inode(node);

                    break;
                }
            }

            input += amount;
            position += amount;
            remaining -= amount;
            written += amount;
        }

        if (written == 0)
            return error != 0 ? error : -EIO;

        const u64 end = offset + written;

        if (end > node.size())
            node.set_size(end);

        stamp_now(node, false, true, true);

        if (!_volume.write_inode(node)) {
            (void) reload_inode(node);

            return -EIO;
        }

        return static_cast<long>(written);
    }

    // Metadata volume calls below run while `_lock` is held so extent and
    // inode state stay serialised.  The pump those calls drive services this
    // mount's source device_file queue; the requests they submit belong to
    // the volume coroutine task that `run_io` drives (no mount-level
    // continuation), so the pump advances only volume work.  File-data
    // requests are awaited after releasing `_lock`.
    core::task<i64> mount::read_file_async(const inode_record& node, void* buffer,
                                           u32 length, u64 offset, core::cltoken token) {
        if (node.is_directory())
            co_return static_cast<i64>(-EISDIR);

        if (buffer == nullptr && length != 0)
            co_return static_cast<i64>(-EINVAL);

        if (length == 0 || offset >= node.size())
            co_return i64{0};

        const u64 available = node.size() - offset;
        const u32 count     = available < length ? static_cast<u32>(available) : length;

        if (node.is_inline())
            co_return static_cast<i64>(read_inline(node, buffer, count, offset));

        const u32 block_size = _volume.block_size();

        if (block_size == 0 || block_size > 4096)
            co_return static_cast<i64>(-EIO);

        auto* output = static_cast<u8*>(buffer);

        u64 position  = offset;
        u32 remaining = count;

        while (remaining != 0) {
            if (token.canceled())
                co_return static_cast<i64>(position - offset);

            const u32 logical  = static_cast<u32>(position / block_size);
            const u32 within   = static_cast<u32>(position % block_size);
            const u32 need     = block_size - within;
            const u32 amount   = remaining < need ? remaining : need;
            u64       physical = 0;
            bool      mapped   = false;

            {
                core::spinlock_guard guard(_lock);

                mapped = extent::map(_volume, node, logical, physical);
            }

            if (!mapped)
                co_return static_cast<i64>(-EIO);

            if (physical == 0) {
                for (u32 i = 0; i < amount; ++i) {
                    output[i] = 0;
                }
            }
            else {
                const u64 byte_offset = physical * static_cast<u64>(block_size);

                if (within == 0 && amount == block_size) {
                    if (!co_await _volume.read_bytes_async(byte_offset, output, amount,
                                                           token))
                        co_return static_cast<i64>(-EIO);
                }
                else {
                    u8 block[4096]{};

                    if (!co_await _volume.read_bytes_async(byte_offset, block, block_size,
                                                           token))
                        co_return static_cast<i64>(-EIO);

                    for (u32 i = 0; i < amount; ++i) {
                        output[i] = block[within + i];
                    }
                }
            }

            output += amount;
            position += amount;
            remaining -= amount;
        }

        co_return static_cast<i64>(count);
    }

    core::task<i64> mount::write_file_async(inode_record& node, const void* buffer,
                                            u32 length, u64 offset, core::cltoken token) {
        if (!_writable)
            co_return static_cast<i64>(-EROFS);

        if (node.is_directory())
            co_return static_cast<i64>(-EISDIR);

        {
            core::spinlock_guard guard(_lock);

            if (refuses_verity_write(node))
                co_return static_cast<i64>(-EPERM);
        }

        if (buffer == nullptr && length != 0)
            co_return static_cast<i64>(-EINVAL);

        if (length == 0)
            co_return i64{0};

        const u32 block_size = _volume.block_size();
        const u64 max_blocks = extent::max_blocks(_volume, node);

        if (block_size == 0 || block_size > 4096 || max_blocks == 0)
            co_return static_cast<i64>(-EFBIG);

        const u64 limit = max_blocks * static_cast<u64>(block_size);

        if (offset > limit || length > limit - offset)
            co_return static_cast<i64>(-EFBIG);

        if (node.is_inline()) {
            long rc = 0;

            {
                core::spinlock_guard guard(_lock);

                rc = deinline(node);
            }

            if (rc < 0) {
                (void) refresh_inode(node);

                co_return static_cast<i64>(rc);
            }
        }

        auto* input = static_cast<const u8*>(buffer);

        u64  position  = offset;
        u32  remaining = length;
        u32  written   = 0;
        long error     = 0;
        bool canceled  = false;

        while (remaining != 0) {
            if (token.canceled()) {
                canceled = true;

                break;
            }

            const u32 logical  = static_cast<u32>(position / block_size);
            const u32 within   = static_cast<u32>(position % block_size);
            const u32 need     = block_size - within;
            const u32 amount   = remaining < need ? remaining : need;
            u64       physical = 0;
            bool      present  = false;

            {
                core::spinlock_guard guard(_lock);

                u64 existing = 0;

                present = extent::map(_volume, node, logical, existing) && existing != 0;

                if (!extent::map_or_alloc(_volume, _space, node, logical, physical))
                    error = -ENOSPC;
            }

            if (error != 0)
                break;

            const u64 byte_offset = physical * static_cast<u64>(block_size);

            if (within == 0 && amount == block_size) {
                if (!co_await _volume.write_bytes_async(byte_offset, input, amount,
                                                        token)) {
                    error = -EIO;

                    break;
                }
            }
            else {
                u8 scratch[4096]{};

                if (present) {
                    if (!co_await _volume.read_bytes_async(byte_offset, scratch,
                                                           block_size, token)) {
                        error = -EIO;

                        break;
                    }
                }

                for (u32 i = 0; i < amount; ++i) {
                    scratch[within + i] = input[i];
                }

                if (!co_await _volume.write_bytes_async(byte_offset, scratch, block_size,
                                                        token)) {
                    error = -EIO;

                    break;
                }
            }

            _volume.count_written_block();

            input += amount;
            position += amount;
            remaining -= amount;
            written += amount;
        }

        // A failed data write must not persist the inode: abort the staged
        // allocation so newly allocated extents do not survive as metadata.
        // Short writes are not returned for this path; callers see an error.
        if (error != 0) {
            (void) _volume.abort_transaction();
            (void) refresh_inode(node);

            co_return static_cast<i64>(error);
        }

        if (canceled && written == 0) {
            (void) _volume.abort_transaction();
            (void) refresh_inode(node);

            co_return static_cast<i64>(-ECANCELED);
        }

        if (written == 0) {
            (void) refresh_inode(node);

            co_return static_cast<i64>(-EIO);
        }

        bool persisted = true;

        {
            core::spinlock_guard guard(_lock);

            const u64 end = offset + written;

            if (end > node.size())
                node.set_size(end);

            stamp_now(node, false, true, true);

            if (!_volume.write_inode(node)) {
                (void) _volume.abort_transaction();

                persisted = false;
            }
            else if (!_volume.commit()) {
                (void) _volume.abort_transaction();

                persisted = false;
            }
        }

        if (!persisted) {
            (void) refresh_inode(node);

            co_return static_cast<i64>(-EIO);
        }

        co_return static_cast<i64>(written);
    }

    long mount::do_truncate_file(inode_record& node, u64 size) {
        if (!_writable)
            return -EROFS;

        if (node.is_directory())
            return -EISDIR;

        if (refuses_verity_write(node))
            return -EPERM;

        const u32 block_size = _volume.block_size();
        const u64 max_blocks = extent::max_blocks(_volume, node);

        if (block_size == 0 || block_size > 4096 || max_blocks == 0)
            return -EFBIG;

        if (size > max_blocks * static_cast<u64>(block_size))
            return -EFBIG;

        if (node.is_inline()) {
            if (size == 0) {
                // An empty inline inode is not a layout e2fsprogs accepts:
                // drop the inline payload and keep an empty extent tree
                // instead of allocating block 0.
                if (!_volume.has_extents_feature())
                    return -EOPNOTSUPP;

                node.set_flags((node.flags() & ~inode_inline_data) | inode_extents);
                node.init_extent_root();
                node.set_size(0);
                node.set_blocks(0);
                stamp_now(node, false, true, true);

                if (!_volume.write_inode(node)) {
                    (void) reload_inode(node);

                    return -EIO;
                }

                return 0;
            }

            const long rc = deinline(node);
            if (rc < 0) {
                (void) reload_inode(node);

                return rc;
            }
        }

        if (!extent::truncate(_volume, _space, node, size)) {
            (void) reload_inode(node);

            return -EIO;
        }

        node.set_size(size);
        stamp_now(node, false, true, true);

        if (!_volume.write_inode(node)) {
            (void) reload_inode(node);

            return -EIO;
        }

        return 0;
    }

    core::task<long> mount::do_truncate_file_async(inode_record& node, u64 size,
                                                   core::cltoken token) {
        if (!_writable)
            co_return -EROFS;

        if (node.is_directory())
            co_return -EISDIR;

        if (refuses_verity_write(node))
            co_return -EPERM;

        const u32 block_size = _volume.block_size();
        const u64 max_blocks = extent::max_blocks(_volume, node);

        if (block_size == 0 || block_size > 4096 || max_blocks == 0)
            co_return -EFBIG;

        if (size > max_blocks * static_cast<u64>(block_size))
            co_return -EFBIG;

        if (node.is_inline()) {
            if (size == 0) {
                if (!_volume.has_extents_feature())
                    co_return -EOPNOTSUPP;

                node.set_flags((node.flags() & ~inode_inline_data) | inode_extents);
                node.init_extent_root();
                node.set_size(0);
                node.set_blocks(0);
                stamp_now(node, false, true, true);

                if (!task_ok(co_await _volume.write_inode_async(node, token))) {
                    (void) co_await reload_inode_async(node, token);

                    co_return -EIO;
                }

                co_return 0;
            }

            const long rc = task_code(co_await deinline_async(node));
            if (rc < 0) {
                (void) co_await reload_inode_async(node, token);

                co_return rc;
            }
        }

        if (!task_ok(
                co_await extent::truncate_async(_volume, _space, node, size, token))) {
            (void) co_await reload_inode_async(node, token);

            co_return -EIO;
        }

        node.set_size(size);
        stamp_now(node, false, true, true);

        if (!task_ok(co_await _volume.write_inode_async(node, token))) {
            (void) co_await reload_inode_async(node, token);

            co_return -EIO;
        }

        co_return 0;
    }

    core::task<bool> mount::reload_inode_async(inode_record& node,
                                               core::cltoken token) const {
        if (node.number == 0)
            co_return false;

        auto result = co_await _volume.read_inode_async(node.number, node, true, token);

        co_return task_ok(result);
    }

    core::task<bool> mount::refresh_inode_async(inode_record& node,
                                                core::cltoken token) const {
        auto result = co_await reload_inode_async(node, token);

        co_return task_ok(result);
    }

    core::task<long> mount::truncate_file_async(inode_record& node, u64 size,
                                                core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        const long result = task_code(co_await finish_async(
            task_code(co_await do_truncate_file_async(node, size, token))));

        if (result < 0)
            (void) co_await reload_inode_async(node, token);

        co_return result;
    }

    bool mount::refresh_inode(inode_record& node) {
        if (node.number == 0)
            return false;

        core::spinlock_guard guard(_lock);

        return reload_inode(node);
    }

    bool mount::reload_inode(inode_record& node) {
        if (node.number == 0)
            return false;

        return _volume.read_inode(node.number, node);
    }

    u64 mount::inode_size(u32 number) const {
        if (number == 0)
            return 0;

        core::spinlock_guard guard(_lock);

        inode_record node;

        return _volume.read_inode(number, node) ? node.size() : 0;
    }

    bool mount::acquire_inode(u32 inode) {
        if (inode == 0)
            return false;

        u32 slot = open_reference_capacity;

        for (u32 i = 0; i < open_reference_capacity; ++i) {
            if (_open_refs[i].inode == inode) {
                if (_open_refs[i].count == 0xFFFF)
                    return false;

                ++_open_refs[i].count;

                return true;
            }

            if (_open_refs[i].inode == 0 && slot == open_reference_capacity)
                slot = i;
        }

        if (slot == open_reference_capacity)
            return false;

        _open_refs[slot].inode = inode;
        _open_refs[slot].count = 1;

        return true;
    }

    bool mount::release_inode(u32 inode) {
        if (inode == 0)
            return false;

        for (u32 i = 0; i < open_reference_capacity; ++i) {
            if (_open_refs[i].inode != inode)
                continue;

            if (_open_refs[i].count > 1) {
                --_open_refs[i].count;

                return false;
            }

            _open_refs[i] = {};

            inode_record node;

            if (!_volume.read_inode(inode, node))
                return false;

            if (node.links_count() != 0)
                return false;

            if (!orphan_remove(node)) {
                logs::error("orphan removal failed; deferring inode free");

                return false;
            }

            if (!extent::free_all(_volume, _space, node))
                return false;

            return _space.free_inode(node);
        }

        return false;
    }

    void mount::release_inode_reference(u32 inode) {
        core::spinlock_guard guard(_lock);

        if (_journal.crashed())
            return;

        if (!release_inode(inode)) {
            (void) _volume.abort_transaction();

            return;
        }

        if (!_volume.commit()) {
            (void) _volume.abort_transaction();
            logs::error("deferred inode free commit failed");
        }
    }

    u16 mount::open_count_for(u32 inode) const {
        if (inode == 0)
            return 0;

        for (u32 i = 0; i < open_reference_capacity; ++i) {
            if (_open_refs[i].inode == inode)
                return _open_refs[i].count;
        }

        return 0;
    }

    long mount::read_file(const inode_record& node, void* buffer, u32 length,
                          u64 offset) {
        core::spinlock_guard guard(_lock);

        return do_read_file(node, buffer, length, offset);
    }

    long mount::write_file(inode_record& node, const void* buffer, u32 length,
                           u64 offset) {
        core::spinlock_guard guard(_lock);

        const long result = finish(do_write_file(node, buffer, length, offset));

        if (result < 0)
            (void) reload_inode(node);

        return result;
    }

    long mount::truncate_file(inode_record& node, u64 size) {
        core::spinlock_guard guard(_lock);

        const long result = finish(do_truncate_file(node, size));

        if (result < 0)
            (void) reload_inode(node);

        return result;
    }

    long mount::do_chmod_node(inode_record& node, fs::file_permissions permissions) {
        if (!_writable)
            return -EROFS;

        node.set_mode(with_permissions(node, permissions));
        stamp_now(node, false, false, true);

        return _volume.write_inode(node) ? 0 : -EIO;
    }

    long mount::do_chown_node(inode_record& node, uid_t uid, gid_t gid) {
        if (!_writable)
            return -EROFS;

        node.set_uid(static_cast<u32>(uid));
        node.set_gid(static_cast<u32>(gid));
        stamp_now(node, false, false, true);

        return _volume.write_inode(node) ? 0 : -EIO;
    }

    long mount::do_touch_node(inode_record& node, const fs::file_timestamps& times) {
        if (!_writable)
            return -EROFS;

        apply_timestamps(node, times);

        return _volume.write_inode(node) ? 0 : -EIO;
    }

    long mount::chmod_node(inode_record& node, fs::file_permissions permissions) {
        core::spinlock_guard guard(_lock);

        return finish(do_chmod_node(node, permissions));
    }

    long mount::chown_node(inode_record& node, uid_t uid, gid_t gid) {
        core::spinlock_guard guard(_lock);

        return finish(do_chown_node(node, uid, gid));
    }

    long mount::touch_node(inode_record& node, const fs::file_timestamps& times) {
        core::spinlock_guard guard(_lock);

        return finish(do_touch_node(node, times));
    }

    core::task<mm::shptr<fs::open_file>>
    mount::open_impl(const char* path, u32 flags, u64 expected, bool verified,
                     const fs::creation_attributes* attributes, long* error) {
        if (path == nullptr || path[0] != '/')
            co_return mm::shptr<fs::open_file>{};

        const bool mutating =
            (flags & (ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_RDWR | ASTIA_AIO_O_CREAT |
                      ASTIA_AIO_O_TRUNC | ASTIA_AIO_O_APPEND)) != 0;

        if (_volume.failed() && mutating) {
            logs::error("journal checkpoint previously failed; open refused");

            if (error != nullptr)
                *error = -EIO;

            co_return mm::shptr<fs::open_file>{};
        }

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return mm::shptr<fs::open_file>{};

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        inode_record node;

        if (task_ok(co_await lookup_async(path, node, {}))) {
            if ((flags & ASTIA_AIO_O_CREAT) != 0 && (flags & ASTIA_AIO_O_EXCL) != 0)
                co_return mm::shptr<fs::open_file>{};

            if (verified && expected != 0 && node.number != expected) {
                if (error != nullptr)
                    *error = -EAGAIN;

                co_return mm::shptr<fs::open_file>{};
            }

            if ((flags & ASTIA_AIO_O_DIRECTORY) != 0 && !node.is_directory())
                co_return mm::shptr<fs::open_file>{};

            if (node.is_directory() &&
                (flags & (ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_RDWR | ASTIA_AIO_O_TRUNC |
                          ASTIA_AIO_O_CREAT | ASTIA_AIO_O_APPEND)) != 0)
                co_return mm::shptr<fs::open_file>{};

            if ((flags & ASTIA_AIO_O_TRUNC) != 0 &&
                (flags & (ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_RDWR)) != 0 &&
                node.is_regular()) {
                if (!_writable)
                    co_return mm::shptr<fs::open_file>{};

                const long truncate_result =
                    task_code(co_await do_truncate_file_async(node, 0, {}));

                if (truncate_result < 0 ||
                    task_code(co_await finish_async(truncate_result)) < 0) {
                    if (error != nullptr && truncate_result < 0)
                        *error = truncate_result;

                    co_return mm::shptr<fs::open_file>{};
                }
            }

            if (!node.is_regular() && !node.is_directory())
                co_return mm::shptr<fs::open_file>{};

            auto handle = ext4::file::create(this, node);
            if (!handle)
                co_return mm::shptr<fs::open_file>{};

            co_return mm::share<fs::open_file>(handle, flags);
        }

        if ((flags & ASTIA_AIO_O_CREAT) == 0 || !_writable) {
            if (!_writable && error != nullptr)
                *error = -EROFS;

            co_return mm::shptr<fs::open_file>{};
        }

        if ((flags & ASTIA_AIO_O_DIRECTORY) != 0)
            co_return mm::shptr<fs::open_file>{};

        inode_record parent;

        char name[256]{};

        if (task_code(co_await resolve_parent_async(path, parent, name)) < 0) {
            if (error != nullptr)
                *error = -ENOENT;

            co_return mm::shptr<fs::open_file>{};
        }

        u32 existing = 0;
        u8  type     = 0;

        if (task_ok(co_await directory::find_async(_volume, parent, name, existing, type,
                                                   {})))
            co_return mm::shptr<fs::open_file>{};

        if (parent.is_inline()) {
            const long rc = task_code(co_await deinline_async(parent));
            if (rc < 0) {
                (void) co_await _volume.abort_transaction_async({});

                if (error != nullptr)
                    *error = rc;

                co_return mm::shptr<fs::open_file>{};
            }
        }

        inode_record created;

        if (!task_ok(co_await _space.alloc_inode_async(ext4::node_type_sync::regular,
                                                       created, {}))) {
            (void) co_await _volume.abort_transaction_async({});

            if (error != nullptr)
                *error = -ENOSPC;

            co_return mm::shptr<fs::open_file>{};
        }

        const fs::file_permissions permissions = attributes != nullptr
                                                     ? attributes->permissions
                                                     : fs::default_file_permissions;

        created.set_mode(with_permissions(created, permissions));

        if (attributes != nullptr) {
            created.set_uid(static_cast<u32>(attributes->uid));
            created.set_gid(static_cast<u32>(attributes->gid));
        }

        if (task_code(co_await directory::add_async(
                _volume, _space, parent, name, created.number, dirent_regular, {})) < 0) {
            (void) co_await _space.free_inode_async(created, {});
            (void) co_await _volume.abort_transaction_async({});

            if (error != nullptr)
                *error = -ENOSPC;

            co_return mm::shptr<fs::open_file>{};
        }

        stamp_now(parent, false, true, true);

        if (!task_ok(co_await _volume.write_inode_async(parent, {})) ||
            !task_ok(co_await _volume.write_inode_async(created, {})) ||
            task_code(co_await finish_async(0)) < 0) {
            (void) co_await _volume.abort_transaction_async({});

            if (error != nullptr)
                *error = -EIO;

            co_return mm::shptr<fs::open_file>{};
        }

        auto handle = ext4::file::create(this, created);
        if (!handle)
            co_return mm::shptr<fs::open_file>{};

        co_return mm::share<fs::open_file>(handle, flags);
    }

    core::task<mm::shptr<fs::open_file>> mount::open(const char* path, u32 flags,
                                                     long* error) {
        co_return task_value(co_await open_impl(path, flags, 0, false, nullptr, error));
    }

    core::task<mm::shptr<fs::open_file>> mount::open_verified(const char* path, u32 flags,
                                                              u64 inode, long* error) {
        co_return task_value(
            co_await open_impl(path, flags, inode, true, nullptr, error));
    }

    core::task<mm::shptr<fs::open_file>>
    mount::open_creating(const char* path, u32 flags,
                         const fs::creation_attributes& attributes, long* error) {
        co_return task_value(
            co_await open_impl(path, flags, 0, false, &attributes, error));
    }

    core::task<mm::shptr<fs::open_file>>
    mount::open_creating_verified(const char* path, u32 flags, u64 inode,
                                  const fs::creation_attributes& attributes,
                                  long*                          error) {
        co_return task_value(
            co_await open_impl(path, flags, inode, true, &attributes, error));
    }

    mm::shptr<fs::open_file> mount::open_sync(const char* path, u32 flags, long* error) {
        (void) error;

        if (path == nullptr || path[0] != '/')
            return {};

        const bool mutating =
            (flags & (ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_RDWR | ASTIA_AIO_O_CREAT |
                      ASTIA_AIO_O_TRUNC | ASTIA_AIO_O_APPEND)) != 0;

        if (_volume.failed() && mutating) {
            logs::error("journal checkpoint previously failed; open refused");

            return {};
        }

        core::spinlock_guard guard(_lock);

        inode_record node;

        if (lookup(path, node)) {
            if ((flags & ASTIA_AIO_O_CREAT) != 0 && (flags & ASTIA_AIO_O_EXCL) != 0)
                return {};

            if ((flags & ASTIA_AIO_O_DIRECTORY) != 0 && !node.is_directory())
                return {};

            if (node.is_directory() &&
                (flags & (ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_RDWR | ASTIA_AIO_O_TRUNC |
                          ASTIA_AIO_O_CREAT | ASTIA_AIO_O_APPEND)) != 0)
                return {};

            if ((flags & ASTIA_AIO_O_TRUNC) != 0 &&
                (flags & (ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_RDWR)) != 0 &&
                node.is_regular()) {
                if (!_writable)
                    return {};

                const long truncate_result = do_truncate_file(node, 0);

                if (truncate_result < 0 || !_volume.commit()) {
                    (void) _volume.abort_transaction();

                    if (error != nullptr && truncate_result < 0)
                        *error = truncate_result;

                    return {};
                }
            }

            if (!node.is_regular() && !node.is_directory())
                return {};

            auto handle = ext4::file::create(this, node);
            if (!handle)
                return {};

            auto opened = mm::share<fs::open_file>(handle, flags);
            if (!opened) {
                guard.unlock();

                handle = {};

                return {};
            }

            return opened;
        }

        if ((flags & ASTIA_AIO_O_CREAT) == 0 || !_writable)
            return {};

        if ((flags & ASTIA_AIO_O_DIRECTORY) != 0)
            return {};

        inode_record parent;

        char name[256]{};

        if (!parent_lookup(path, parent, name))
            return {};

        u32 existing = 0;
        u8  type     = 0;

        if (directory::find(_volume, parent, name, existing, type))
            return {};

        if (parent.is_inline() && deinline(parent) < 0) {
            (void) _volume.abort_transaction();

            return {};
        }

        inode_record created;

        if (!_space.alloc_inode(ext4::node_type_sync::regular, created)) {
            (void) _volume.abort_transaction();

            return {};
        }

        created.set_mode(with_permissions(created, fs::default_file_permissions));

        if (directory::add(_volume, _space, parent, name, created.number,
                           dirent_regular) < 0) {
            (void) _space.free_inode(created);
            (void) _volume.abort_transaction();

            return {};
        }

        stamp_now(parent, false, true, true);

        if (!_volume.write_inode(parent) || !_volume.write_inode(created) ||
            !_volume.commit()) {
            (void) _volume.abort_transaction();

            return {};
        }

        auto handle = ext4::file::create(this, created);
        if (!handle)
            return {};

        auto opened = mm::share<fs::open_file>(handle, flags);
        if (!opened) {
            guard.unlock();

            handle = {};

            return {};
        }

        return opened;
    }

    long mount::read_directory_sync(const char* path, u64 index, char* name, u32 capacity,
                                    fs::file_type* type, u64* inode) {
        if (path == nullptr || name == nullptr || type == nullptr || capacity == 0)
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        inode_record node;

        if (!lookup(path, node))
            return -ENOENT;

        return read_directory_at(node, index, name, capacity, type, inode);
    }

    long mount::read_directory_node_sync(u64 inode, u64 index, char* name, u32 capacity,
                                         fs::file_type* type, u64* out_inode) {
        if (name == nullptr || type == nullptr || capacity == 0)
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        inode_record node;

        if (inode == 0 || !_volume.read_inode(inode, node))
            return -ENOENT;

        return read_directory_at(node, index, name, capacity, type, out_inode);
    }

    long mount::read_directory_at(const inode_record& node, u64 index, char* name,
                                  u32 capacity, fs::file_type* type, u64* inode) {
        if (!node.is_directory())
            return -ENOTDIR;

        u64 wanted = index;

        if ((node.flags() & inode_index) != 0) {
            // An HTree root keeps "." and ".." in its indexed logical block
            // zero, which iterate() skips; synthesise them before the leaves.
            if (index < 2) {
                const char* dot = index == 0 ? "." : "..";

                const u32 dot_size = index == 0 ? 1u : 2u;

                if (dot_size + 1 > capacity)
                    return -ENAMETOOLONG;

                u32 dot_inode = node.number;

                if (index == 1 && !directory::parent_inode(_volume, node, dot_inode))
                    return -EIO;

                for (u32 i = 0; i < dot_size; ++i) {
                    name[i] = dot[i];
                }

                name[dot_size] = '\0';
                *type          = fs::directory_dir;

                if (inode != nullptr)
                    *inode = dot_inode;

                return 1;
            }

            wanted = index - 2;
        }

        directory_context context{wanted, 0, name, capacity, type, inode};

        if (!directory::iterate(_volume, node, enumerate_entry, &context))
            return -EIO;

        return context.result;
    }

    core::task<long> mount::read_directory_at_async(const inode_record& node, u64 index,
                                                    char* name, u32 capacity,
                                                    fs::file_type* type, u64* inode) {
        if (!node.is_directory())
            co_return -ENOTDIR;

        u64 wanted = index;

        if ((node.flags() & inode_index) != 0) {
            if (index < 2) {
                const char* dot = index == 0 ? "." : "..";

                const u32 dot_size = index == 0 ? 1u : 2u;

                if (dot_size + 1 > capacity)
                    co_return -ENAMETOOLONG;

                u32 dot_inode = node.number;

                if (index == 1 && !task_ok(co_await directory::parent_inode_async(
                                      _volume, node, dot_inode, {})))
                    co_return -EIO;

                for (u32 i = 0; i < dot_size; ++i) {
                    name[i] = dot[i];
                }

                name[dot_size] = '\0';
                *type          = fs::directory_dir;

                if (inode != nullptr)
                    *inode = dot_inode;

                co_return 1;
            }

            wanted = index - 2;
        }

        u32 entry_inode = 0;
        u8  entry_type  = 0;

        const long result = task_code(co_await directory::read_at_async(
            _volume, node, wanted, name, capacity, entry_inode, entry_type, {}));

        if (result == 1) {
            *type = convert_dirent(entry_type);

            if (inode != nullptr)
                *inode = entry_inode;
        }

        co_return result;
    }

    core::task<long> mount::read_directory(const char* path, u64 index, char* name,
                                           u32 capacity, fs::file_type* type,
                                           u64* inode) {
        inode_record node;

        if (!task_ok(co_await lookup_async(path, node, {})))
            co_return -ENOENT;

        auto result =
            co_await read_directory_at_async(node, index, name, capacity, type, inode);

        co_return task_code(result);
    }

    core::task<long> mount::read_directory_node(u64 inode_number, u64 index, char* name,
                                                u32 capacity, fs::file_type* type,
                                                u64* out_inode) {
        inode_record node;

        if (!task_ok(co_await _volume.read_inode_async(inode_number, node, true, {})))
            co_return -ENOENT;

        auto result = co_await read_directory_at_async(node, index, name, capacity, type,
                                                       out_inode);

        co_return task_code(result);
    }

    core::task<fs::file_type> mount::node_type(const char* path) const {
        inode_record node;

        if (!task_ok(co_await lookup_async(path, node, {})))
            co_return fs::directory_unknown;

        co_return vfs_type(node.type());
    }

    core::task<long> mount::node_info(const char* path, fs::node_metadata& info) const {
        inode_record node;

        if (!task_ok(co_await lookup_async(path, node, {})))
            co_return -ENOENT;

        info.type       = vfs_type(node.type());
        info.mode       = vfs_mode(node);
        info.inode      = node.number;
        info.device     = device();
        info.nlink      = node.links_count();
        info.uid        = uid_t(node.uid());
        info.gid        = gid_t(node.gid());
        info.timestamps = timestamps_of(node);

        co_return 0;
    }

    core::task<long> mount::read_symlink(const char* path, char* buffer,
                                         u32 capacity) const {
        if (path == nullptr || buffer == nullptr || capacity == 0)
            co_return -EINVAL;

        inode_record node;

        if (!task_ok(co_await lookup_async(path, node, {})))
            co_return -ENOENT;

        if (node.type() != ext4::node_type_sync::symlink)
            co_return -EINVAL;

        const u64 size = node.size();
        if (size >= capacity)
            co_return -ENAMETOOLONG;

        if (size <= inline_symlink_max && (node.flags() & inode_extents) == 0) {
            const u8* area = node.block_area();

            for (u64 i = 0; i < size; ++i) {
                buffer[i] = static_cast<char>(area[i]);
            }
        }
        else {
            const u32 block_size = _volume.block_size();

            if (block_size == 0 || block_size > 4096)
                co_return -EIO;

            u64 position  = 0;
            u32 remaining = static_cast<u32>(size);

            while (remaining != 0) {
                const u32 logical  = static_cast<u32>(position / block_size);
                const u32 within   = static_cast<u32>(position % block_size);
                const u32 need     = block_size - within;
                const u32 amount   = remaining < need ? remaining : need;
                u64       physical = 0;

                if (!task_ok(
                        co_await extent::map_async(_volume, node, logical, physical, {})))
                    co_return -EIO;

                if (physical == 0) {
                    for (u32 i = 0; i < amount; ++i) {
                        buffer[position + i] = '\0';
                    }
                }
                else {
                    u8 block[4096];

                    if (!task_ok(co_await _volume.read_block_async(physical, block, {})))
                        co_return -EIO;

                    for (u32 i = 0; i < amount; ++i) {
                        buffer[position + i] = static_cast<char>(block[within + i]);
                    }
                }

                position += amount;
                remaining -= amount;
            }
        }

        buffer[size] = '\0';

        co_return static_cast<long>(size);
    }

    long mount::readlink_sync(const char* path, char* buffer, u32 capacity) const {
        if (path == nullptr || buffer == nullptr || capacity == 0)
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        inode_record node;

        if (!lookup(path, node))
            return -ENOENT;

        if (node.type() != ext4::node_type_sync::symlink)
            return -EINVAL;

        const u64 size = node.size();
        if (size >= capacity)
            return -ENAMETOOLONG;

        if (size <= inline_symlink_max && (node.flags() & inode_extents) == 0) {
            const u8* area = node.block_area();

            for (u64 i = 0; i < size; ++i) {
                buffer[i] = static_cast<char>(area[i]);
            }
        }
        else {
            const long read = do_read_file(node, buffer, static_cast<u32>(size), 0);
            if (read < 0)
                return read;

            if (static_cast<u64>(read) != size)
                return -EIO;
        }

        buffer[size] = '\0';

        return static_cast<long>(size);
    }

    fs::file_type mount::node_type_sync(const char* path) const {
        core::spinlock_guard guard(_lock);

        inode_record node;

        return lookup(path, node) ? vfs_type(node.type()) : fs::directory_unknown;
    }

    fs::file_mode mount::node_mode(const char* path) const {
        core::spinlock_guard guard(_lock);

        inode_record node;

        return lookup(path, node) ? vfs_mode(node) : fs::file_mode{};
    }

    u64 mount::node_inode(const char* path) const {
        core::spinlock_guard guard(_lock);

        inode_record node;

        return lookup(path, node) ? node.number : 0;
    }

    namespace {
        constexpr u32 node_path_max_depth    = 64;
        constexpr u32 node_path_entry_budget = 1u << 20;

        /// One level of the walk: the directory, the length of its path in
        /// the shared buffer, and the number of live entries already visited
        /// in it.  The walk restarts a directory scan from `skip` after
        /// returning from a child, so no child list is retained per level.
        struct node_path_frame {
            u32 inode  = 0;
            u32 length = 0;
            u32 skip   = 0;
        };

        struct node_path_scan {
            volume* v         = nullptr;
            u32     target    = 0;
            u32     skip      = 0;
            u32     seen      = 0;
            u32     budget    = 0;
            u32     index     = 0;
            u32     child     = 0;
            u8      child_len = 0;
            char    child_name[max_name_length + 1]{};
            bool    found_node = false;
            bool    found_dir  = false;
            bool    exhausted  = false;
        };

        bool node_path_visit(void* context, const dirent_view& entry) {
            auto& scan = *static_cast<node_path_scan*>(context);

            if (entry.name_len == 0 || entry.name_len > max_name_length)
                return true;

            if (entry.name_len == 1 && entry.name[0] == '.')
                return true;

            if (entry.name_len == 2 && entry.name[0] == '.' && entry.name[1] == '.')
                return true;

            if (scan.budget == 0) {
                scan.exhausted = true;

                return false;
            }

            --scan.budget;

            const u32 index = scan.seen++;

            if (index < scan.skip)
                return true;

            scan.index     = index;
            scan.child     = entry.inode;
            scan.child_len = entry.name_len;

            for (u32 i = 0; i < entry.name_len; ++i) {
                scan.child_name[i] = static_cast<char>(entry.name[i]);
            }

            scan.child_name[entry.name_len] = '\0';

            if (entry.inode == scan.target) {
                inode_record candidate;

                if (!scan.v->read_inode(entry.inode, candidate) ||
                    candidate.type() == node_type_sync::unknown ||
                    candidate.links_count() == 0)
                    return true;

                scan.found_node = true;

                return false;
            }

            inode_record child;

            if (!scan.v->read_inode(entry.inode, child) || !child.is_directory())
                return true;

            scan.found_dir = true;

            return false;
        }
    } // namespace

    long mount::node_path(u64 inode, char* buffer, u32 capacity) const {
        if (buffer == nullptr || capacity == 0)
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        if (inode == 2) {
            if (capacity < 2)
                return -ENAMETOOLONG;

            buffer[0] = '/';
            buffer[1] = '\0';

            return 0;
        }

        if (inode == 0 || inode > _volume.inodes_count())
            return -ENOENT;

        node_path_frame stack[node_path_max_depth]{};

        char path[fs::path_max]{};

        stack[0] = {2, 1, 0};
        path[0]  = '/';

        u32  length   = 1;
        u32  depth    = 1;
        u32  budget   = node_path_entry_budget;
        bool too_long = false;

        while (depth != 0) {
            node_path_frame& frame = stack[depth - 1];

            inode_record directory_node;

            if (!_volume.read_inode(frame.inode, directory_node) ||
                !directory_node.is_directory())
                return -ENOENT;

            // Charge the directory's blocks as well as its entries: a sparse
            // or corrupt directory must not make the walk unbounded.
            const u32 block_size = _volume.block_size();
            if (block_size == 0)
                return -ENOENT;

            const u64 directory_blocks =
                directory_node.size() / block_size +
                (directory_node.size() % block_size != 0 ? 1 : 0);
            if (directory_blocks > budget)
                return too_long ? -ENAMETOOLONG : -ENOENT;

            budget -= static_cast<u32>(directory_blocks);

            node_path_scan scan{};

            scan.v      = &_volume;
            scan.target = static_cast<u32>(inode);
            scan.skip   = frame.skip;
            scan.budget = budget;

            (void) directory::iterate(_volume, directory_node, node_path_visit, &scan);

            budget = scan.budget;

            const u32 suffix = scan.child_len + (length == 1 ? 0u : 1u);

            if (scan.found_node) {
                if (length + suffix + 1 > capacity)
                    return -ENAMETOOLONG;

                if (length != 1)
                    path[length++] = '/';

                for (u32 i = 0; i < scan.child_len; ++i) {
                    path[length + i] = scan.child_name[i];
                }

                length += scan.child_len;
                path[length] = '\0';

                for (u32 i = 0; i <= length; ++i) {
                    buffer[i] = path[i];
                }

                return 0;
            }

            if (scan.found_dir) {
                frame.skip = scan.index + 1;

                if (depth < node_path_max_depth && length + suffix + 1 <= sizeof path) {
                    if (length != 1)
                        path[length++] = '/';

                    for (u32 i = 0; i < scan.child_len; ++i) {
                        path[length + i] = scan.child_name[i];
                    }

                    length += scan.child_len;
                    path[length] = '\0';

                    stack[depth] = {scan.child, length, 0};

                    ++depth;
                }
                else if (length + suffix + 1 > sizeof path) {
                    too_long = true;
                }

                continue;
            }

            if (scan.exhausted)
                return too_long ? -ENAMETOOLONG : -ENOENT;

            --depth;

            if (depth != 0) {
                length       = stack[depth - 1].length;
                path[length] = '\0';
            }
        }

        return too_long ? -ENAMETOOLONG : -ENOENT;
    }

    uid_t mount::node_uid(const char* path) const {
        core::spinlock_guard guard(_lock);

        inode_record node;

        return lookup(path, node) ? uid_t(node.uid()) : uid_t{};
    }

    gid_t mount::node_gid(const char* path) const {
        core::spinlock_guard guard(_lock);

        inode_record node;

        return lookup(path, node) ? gid_t(node.gid()) : gid_t{};
    }

    fs::file_timestamps mount::timestamps_of(const inode_record& node) {
        fs::file_timestamps result;

        const inode_time atime = node.atime_time();
        const inode_time mtime = node.mtime_time();
        const inode_time ctime = node.ctime_time();

        result.atime_sec  = atime.seconds;
        result.atime_nsec = atime.nanoseconds;
        result.mtime_sec  = mtime.seconds;
        result.mtime_nsec = mtime.nanoseconds;
        result.ctime_sec  = ctime.seconds;
        result.ctime_nsec = ctime.nanoseconds;

        return result;
    }

    fs::file_timestamps mount::node_timestamps(const char* path) const {
        fs::file_timestamps result;

        core::spinlock_guard guard(_lock);

        inode_record node;

        if (!lookup(path, node))
            return result;

        return timestamps_of(node);
    }

    long mount::mkdir_sync(const char* path, const fs::creation_attributes& attributes) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        if (!_writable)
            return -EROFS;

        inode_record parent;

        char name[256]{};
        long rc = resolve_parent(path, parent, name);

        if (rc < 0)
            return finish(rc);

        u32 existing = 0;
        u8  type     = 0;

        if (directory::find(_volume, parent, name, existing, type))
            return finish(-EEXIST);

        if (parent.links_count() == 0xFFFF)
            return finish(-EMLINK);

        if (parent.is_inline()) {
            rc = deinline(parent);
            if (rc < 0)
                return finish(rc);
        }

        inode_record directory_node;

        if (!_space.alloc_inode(ext4::node_type_sync::directory, directory_node))
            return finish(-ENOSPC);

        directory_node.set_mode(
            with_permissions(directory_node, attributes.permissions.chmod_mask()));

        // The owner travels with the inode image, so the directory is never
        // visible with a default owner that a later pathname chown would fix.
        directory_node.set_uid(static_cast<u32>(attributes.uid));
        directory_node.set_gid(static_cast<u32>(attributes.gid));

        rc = directory::initialize(_volume, _space, directory_node, directory_node.number,
                                   parent.number);
        if (rc < 0) {
            (void) _space.free_inode(directory_node);

            return finish(rc);
        }

        rc = directory::add(_volume, _space, parent, name, directory_node.number,
                            dirent_directory);
        if (rc < 0) {
            (void) extent::free_all(_volume, _space, directory_node);
            (void) _space.free_inode(directory_node);

            return finish(rc);
        }

        parent.set_links_count(static_cast<u16>(parent.links_count() + 1));
        stamp_now(parent, false, true, true);

        if (!_volume.write_inode(parent) || !_volume.write_inode(directory_node))
            return finish(-EIO);

        return finish(0);
    }

    core::task<long> mount::finish_async(long result) {
        if (result < 0) {
            (void) co_await _volume.abort_transaction_async({});

            co_return result;
        }

        if (_volume.failed()) {
            logs::error("journal checkpoint previously failed; refusing writes");
            (void) co_await _volume.abort_transaction_async({});

            co_return -EIO;
        }

        if (!task_ok(co_await _volume.commit_async({}))) {
            if (_volume.failed())
                logs::error("journal checkpoint failed; filesystem is now read-only");

            (void) co_await _volume.abort_transaction_async({});

            co_return -EIO;
        }

        co_return result;
    }

    core::task<long> mount::resolve_parent_async(const char* path, inode_record& parent,
                                                 char name[256]) const {
        char parent_path[fs::path_max]{};

        if (!split_parent(path, parent_path, sizeof parent_path, name, 256))
            co_return -EINVAL;

        if (!task_ok(co_await lookup_async(parent_path, parent, {})))
            co_return -ENOENT;

        if (!parent.is_directory())
            co_return -ENOTDIR;

        co_return 0;
    }

    core::task<long> mount::deinline_async(inode_record& node) {
        if (!node.is_inline())
            co_return 0;

        if (!_writable)
            co_return -EROFS;

        if (!_volume.has_extents_feature()) {
            (void) co_await _volume.abort_transaction_async({});

            co_return -EOPNOTSUPP;
        }

        if (!node.is_directory())
            co_return deinline(node);

        const u32 parent = node.inline_parent();
        if (parent == 0)
            co_return -EIO;

        inline_directory_entries collected{};

        if (!directory::iterate(_volume, node, collect_inline_dirent, &collected) ||
            collected.overflow)
            co_return -EIO;

        node.set_flags((node.flags() & ~inode_inline_data) | inode_extents);
        node.init_extent_root();

        long rc = task_code(co_await directory::initialize_async(
            _volume, _space, node, node.number, parent, {}));
        if (rc < 0)
            co_return rc;

        for (u32 i = 0; i < collected.count; ++i) {
            const inline_directory_entries::entry& slot = collected.entries[i];

            char entry_name[max_name_length + 1]{};

            for (u32 j = 0; j < slot.name_len; ++j) {
                entry_name[j] = static_cast<char>(collected.names[slot.name_offset + j]);
            }

            rc = task_code(co_await directory::add_async(
                _volume, _space, node, entry_name, slot.inode, slot.type, {}));
            if (rc < 0)
                co_return rc;
        }

        co_return 0;
    }

    core::task<long> mount::do_chmod_node_async(inode_record&        node,
                                                fs::file_permissions permissions) {
        if (!_writable)
            co_return -EROFS;

        node.set_mode(with_permissions(node, permissions));
        stamp_now(node, false, false, true);

        co_return task_ok(co_await _volume.write_inode_async(node, {})) ? 0 : -EIO;
    }

    core::task<long> mount::do_chown_node_async(inode_record& node, uid_t uid,
                                                gid_t gid) {
        if (!_writable)
            co_return -EROFS;

        node.set_uid(static_cast<u32>(uid));
        node.set_gid(static_cast<u32>(gid));
        stamp_now(node, false, false, true);

        co_return task_ok(co_await _volume.write_inode_async(node, {})) ? 0 : -EIO;
    }

    core::task<long> mount::mkdir(const char*                    path,
                                  const fs::creation_attributes& attributes) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        if (!_writable)
            co_return -EROFS;

        inode_record parent;

        char name[256]{};
        long rc = task_code(co_await resolve_parent_async(path, parent, name));

        if (rc < 0)
            co_return task_code(co_await finish_async(rc));

        u32 existing = 0;
        u8  type     = 0;

        if (task_ok(co_await directory::find_async(_volume, parent, name, existing, type,
                                                   {})))
            co_return task_code(co_await finish_async(-EEXIST));

        if (parent.links_count() == 0xFFFF)
            co_return task_code(co_await finish_async(-EMLINK));

        if (parent.is_inline()) {
            rc = task_code(co_await deinline_async(parent));
            if (rc < 0)
                co_return task_code(co_await finish_async(rc));
        }

        inode_record directory_node;

        if (!task_ok(co_await _space.alloc_inode_async(ext4::node_type_sync::directory,
                                                       directory_node, {})))
            co_return task_code(co_await finish_async(-ENOSPC));

        directory_node.set_mode(
            with_permissions(directory_node, attributes.permissions.chmod_mask()));
        directory_node.set_uid(static_cast<u32>(attributes.uid));
        directory_node.set_gid(static_cast<u32>(attributes.gid));

        rc = task_code(co_await directory::initialize_async(
            _volume, _space, directory_node, directory_node.number, parent.number, {}));
        if (rc < 0) {
            (void) co_await _space.free_inode_async(directory_node, {});

            co_return task_code(co_await finish_async(rc));
        }

        rc = task_code(co_await directory::add_async(
            _volume, _space, parent, name, directory_node.number, dirent_directory, {}));
        if (rc < 0) {
            (void) extent::free_all(_volume, _space, directory_node);
            (void) co_await _space.free_inode_async(directory_node, {});

            co_return task_code(co_await finish_async(rc));
        }

        parent.set_links_count(static_cast<u16>(parent.links_count() + 1));
        stamp_now(parent, false, true, true);

        if (!task_ok(co_await _volume.write_inode_async(parent, {})) ||
            !task_ok(co_await _volume.write_inode_async(directory_node, {})))
            co_return task_code(co_await finish_async(-EIO));

        co_return task_code(co_await finish_async(0));
    }

    core::task<long> mount::link(const char* old_path, const char* new_path) {
        if (old_path == nullptr || new_path == nullptr)
            co_return -EINVAL;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        if (!_writable)
            co_return -EROFS;

        inode_record node;

        if (!task_ok(co_await lookup_async(old_path, node, {})))
            co_return task_code(co_await finish_async(-ENOENT));

        if (node.is_directory())
            co_return task_code(co_await finish_async(-EPERM));

        inode_record parent;

        char name[256]{};
        long rc = task_code(co_await resolve_parent_async(new_path, parent, name));

        if (rc < 0)
            co_return task_code(co_await finish_async(rc));

        u32 existing = 0;
        u8  type     = 0;

        if (task_ok(co_await directory::find_async(_volume, parent, name, existing, type,
                                                   {})))
            co_return task_code(co_await finish_async(-EEXIST));

        if (node.links_count() == 0xFFFF)
            co_return task_code(co_await finish_async(-EMLINK));

        if (parent.is_inline()) {
            rc = task_code(co_await deinline_async(parent));
            if (rc < 0)
                co_return task_code(co_await finish_async(rc));
        }

        rc = task_code(co_await directory::add_async(
            _volume, _space, parent, name, node.number, dirent_for(node.type()), {}));
        if (rc < 0)
            co_return task_code(co_await finish_async(rc));

        node.set_links_count(static_cast<u16>(node.links_count() + 1));
        stamp_now(parent, false, true, true);

        if (!task_ok(co_await _volume.write_inode_async(parent, {})) ||
            !task_ok(co_await _volume.write_inode_async(node, {})))
            co_return task_code(co_await finish_async(-EIO));

        co_return task_code(co_await finish_async(0));
    }

    core::task<long> mount::chmod_verified(const char* path, u64 inode,
                                           fs::file_permissions permissions) {
        if (path == nullptr)
            co_return -EINVAL;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        if (!_writable)
            co_return -EROFS;

        inode_record node;

        if (!task_ok(co_await lookup_async(path, node, {})))
            co_return task_code(co_await finish_async(-ENOENT));

        if (inode != 0 && node.number != inode)
            co_return task_code(co_await finish_async(-EAGAIN));

        co_return task_code(co_await finish_async(
            task_code(co_await do_chmod_node_async(node, permissions))));
    }

    core::task<long> mount::chown_verified(const char* path, u64 inode, uid_t uid,
                                           gid_t gid) {
        if (path == nullptr)
            co_return -EINVAL;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        if (!_writable)
            co_return -EROFS;

        inode_record node;

        if (!task_ok(co_await lookup_async(path, node, {})))
            co_return task_code(co_await finish_async(-ENOENT));

        if (inode != 0 && node.number != inode)
            co_return task_code(co_await finish_async(-EAGAIN));

        co_return task_code(co_await finish_async(
            task_code(co_await do_chown_node_async(node, uid, gid))));
    }

    core::task<long> mount::symlink(const char* target, const char* path,
                                    const fs::creation_attributes& attributes) {
        if (target == nullptr || path == nullptr || path[0] != '/')
            co_return -EINVAL;

        const u32 target_length = text_length(target);

        if (target_length == 0 || target_length >= fs::path_max)
            co_return -ENAMETOOLONG;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        if (!_writable)
            co_return -EROFS;

        inode_record parent;

        char name[256]{};
        long rc = task_code(co_await resolve_parent_async(path, parent, name));

        if (rc < 0)
            co_return task_code(co_await finish_async(rc));

        u32 existing = 0;
        u8  type     = 0;

        if (task_ok(co_await directory::find_async(_volume, parent, name, existing, type,
                                                   {})))
            co_return task_code(co_await finish_async(-EEXIST));

        if (parent.is_inline()) {
            rc = task_code(co_await deinline_async(parent));
            if (rc < 0)
                co_return task_code(co_await finish_async(rc));
        }

        inode_record node;

        if (!task_ok(co_await _space.alloc_inode_async(ext4::node_type_sync::symlink,
                                                       node, {})))
            co_return task_code(co_await finish_async(-ENOSPC));

        node.set_mode(with_permissions(node, attributes.permissions.chmod_mask()));
        node.set_uid(static_cast<u32>(attributes.uid));
        node.set_gid(static_cast<u32>(attributes.gid));

        if (target_length < inline_symlink_max) {
            u8* area = node.block_area();

            for (u32 i = 0; i < inline_symlink_max; ++i) {
                area[i] = 0;
            }

            for (u32 i = 0; i < target_length; ++i) {
                area[i] = static_cast<u8>(target[i]);
            }

            node.set_size(target_length);
            node.set_blocks(0);
            node.set_flags(node.flags() & ~inode_extents);
        }
        else {
            if (_volume.has_extents_feature()) {
                node.set_flags(node.flags() | inode_extents);
                node.init_extent_root();
            }
            else {
                u8* area = node.block_area();

                for (u32 i = 0; i < inline_symlink_max; ++i) {
                    area[i] = 0;
                }

                node.set_flags(node.flags() & ~inode_extents);
            }

            auto written = co_await write_file_async(
                node, target, static_cast<u32>(target_length), 0, {});

            if (!written || written.value != static_cast<i64>(target_length)) {
                (void) extent::free_all(_volume, _space, node);
                (void) co_await _space.free_inode_async(node, {});

                co_return task_code(co_await finish_async(-EIO));
            }
        }

        rc = task_code(co_await directory::add_async(_volume, _space, parent, name,
                                                     node.number, dirent_symlink, {}));
        if (rc < 0) {
            (void) extent::free_all(_volume, _space, node);
            (void) co_await _space.free_inode_async(node, {});

            co_return task_code(co_await finish_async(rc));
        }

        stamp_now(parent, false, true, true);

        if (!task_ok(co_await _volume.write_inode_async(parent, {})) ||
            !task_ok(co_await _volume.write_inode_async(node, {})))
            co_return task_code(co_await finish_async(-EIO));

        co_return task_code(co_await finish_async(0));
    }

    core::task<long> mount::unlink_impl(const char* path, bool directory, u64 expected,
                                        bool verified, core::cltoken token) {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        if (!_writable)
            co_return -EROFS;

        inode_record parent;

        char name[256]{};
        long rc = task_code(co_await resolve_parent_async(path, parent, name));

        if (rc < 0)
            co_return task_code(co_await finish_async(rc));

        u32 inode = 0;
        u8  type  = 0;

        if (!task_ok(co_await directory::find_async(_volume, parent, name, inode, type,
                                                    token)))
            co_return task_code(co_await finish_async(-ENOENT));

        if (verified && expected != 0 && inode != expected)
            co_return task_code(co_await finish_async(-EAGAIN));

        inode_record node;

        if (!task_ok(co_await _volume.read_inode_async(inode, node, true, token)))
            co_return task_code(co_await finish_async(-EIO));

        if (directory) {
            if (!node.is_directory())
                co_return task_code(co_await finish_async(-ENOTDIR));

            if (!task_ok(co_await directory::is_empty_async(_volume, node, token)))
                co_return task_code(co_await finish_async(-ENOTEMPTY));
        }
        else if (node.is_directory()) {
            co_return task_code(co_await finish_async(-EISDIR));
        }

        if (parent.is_inline()) {
            rc = task_code(co_await deinline_async(parent));
            if (rc < 0)
                co_return task_code(co_await finish_async(rc));
        }

        rc = task_code(co_await remove_entry_async(parent, name, node, token));
        if (rc < 0)
            co_return task_code(co_await finish_async(rc));

        stamp_now(parent, false, true, true);

        co_return task_code(co_await finish_async(
            task_ok(co_await _volume.write_inode_async(parent, token)) ? 0 : -EIO));
    }

    core::task<long> mount::unlink(const char* path, bool directory) {
        co_return task_code(co_await unlink_impl(path, directory, 0, false, {}));
    }

    core::task<long> mount::unlink_verified(const char* path, bool directory, u64 inode) {
        co_return task_code(co_await unlink_impl(path, directory, inode, true, {}));
    }

    core::task<long> mount::rename_impl(const char* old_path, const char* new_path,
                                        u64 expected, bool verified,
                                        core::cltoken token) {
        if (old_path == nullptr || new_path == nullptr)
            co_return -EINVAL;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        deferred_commit_guard transaction(_volume);

        if (!_writable)
            co_return -EROFS;

        if (string_equal(old_path, new_path))
            co_return task_code(co_await finish_async(0));

        inode_record old_parent;
        inode_record new_parent;

        char old_name[256]{};
        char new_name[256]{};
        long rc =
            task_code(co_await resolve_parent_async(old_path, old_parent, old_name));

        if (rc < 0)
            co_return task_code(co_await finish_async(rc));

        rc = task_code(co_await resolve_parent_async(new_path, new_parent, new_name));
        if (rc < 0)
            co_return task_code(co_await finish_async(rc));

        u32 old_inode = 0;
        u8  old_type  = 0;

        if (!task_ok(co_await directory::find_async(_volume, old_parent, old_name,
                                                    old_inode, old_type, token)))
            co_return task_code(co_await finish_async(-ENOENT));

        if (verified && expected != 0 && old_inode != expected)
            co_return task_code(co_await finish_async(-EAGAIN));

        inode_record node;

        if (!task_ok(co_await _volume.read_inode_async(old_inode, node, true, token)))
            co_return task_code(co_await finish_async(-EIO));

        if (node.is_directory() &&
            !task_ok(co_await descends_from_async(node, new_parent, token)))
            co_return task_code(co_await finish_async(-EINVAL));

        const bool same_parent = old_parent.number == new_parent.number;

        inode_record& source_parent = same_parent ? new_parent : old_parent;

        u32  target_inode   = 0;
        u8   target_type    = 0;
        bool target_present = task_ok(co_await directory::find_async(
            _volume, new_parent, new_name, target_inode, target_type, token));

        inode_record target;

        if (target_present) {
            if (target_inode == node.number)
                co_return task_code(co_await finish_async(0));

            if (!task_ok(
                    co_await _volume.read_inode_async(target_inode, target, true, token)))
                co_return task_code(co_await finish_async(-EIO));

            if (node.is_directory() && !target.is_directory())
                co_return task_code(co_await finish_async(-ENOTDIR));

            if (!node.is_directory() && target.is_directory())
                co_return task_code(co_await finish_async(-EISDIR));

            if (target.is_directory() &&
                !task_ok(co_await directory::is_empty_async(_volume, target, token)))
                co_return task_code(co_await finish_async(-ENOTEMPTY));
        }

        if (node.is_directory() && !same_parent) {
            const u32 target_links = target_present && target.is_directory() ? 1u : 0u;
            const u32 projected =
                static_cast<u32>(new_parent.links_count()) + 1 - target_links;

            if (projected > 0xFFFFu)
                co_return task_code(co_await finish_async(-EMLINK));
        }

        if (old_parent.is_inline() && !same_parent) {
            rc = task_code(co_await deinline_async(old_parent));
            if (rc < 0)
                co_return task_code(co_await finish_async(rc));
        }

        if (new_parent.is_inline()) {
            rc = task_code(co_await deinline_async(new_parent));
            if (rc < 0)
                co_return task_code(co_await finish_async(rc));
        }

        if (target_present) {
            u32 removed = 0;

            rc = task_code(co_await directory::remove_async(_volume, _space, new_parent,
                                                            new_name, removed, token));

            if (rc < 0)
                co_return task_code(co_await finish_async(rc));

            if (removed != target_inode)
                co_return task_code(co_await finish_async(-EIO));
        }

        rc = task_code(co_await directory::add_async(_volume, _space, new_parent,
                                                     new_name, node.number,
                                                     dirent_for(node.type()), token));
        if (rc < 0) {
            const long restore = target_present
                                     ? task_code(co_await directory::add_async(
                                           _volume, _space, new_parent, new_name,
                                           target_inode, target_type, token))
                                     : 0;

            if (target_present && restore < 0)
                co_return task_code(co_await finish_async(-EIO));

            co_return task_code(co_await finish_async(rc));
        }

        u32 removed = 0;

        rc = task_code(co_await directory::remove_async(_volume, _space, source_parent,
                                                        old_name, removed, token));

        if (rc < 0) {
            u32 discard = 0;

            if (task_code(co_await directory::remove_async(_volume, _space, new_parent,
                                                           new_name, discard, token)) < 0)
                co_return task_code(co_await finish_async(-EIO));

            if (target_present && task_code(co_await directory::add_async(
                                      _volume, _space, new_parent, new_name, target_inode,
                                      target_type, token)) < 0)
                co_return task_code(co_await finish_async(-EIO));

            co_return task_code(co_await finish_async(rc));
        }

        if (removed != node.number)
            co_return task_code(co_await finish_async(-EIO));

        if (target_present) {
            rc = task_code(co_await release_node_async(new_parent, target, token));
            if (rc < 0)
                co_return task_code(co_await finish_async(rc));
        }

        if (node.is_directory() && !same_parent) {
            rc = task_code(
                co_await rewrite_parent_entry_async(node, new_parent.number, token));
            if (rc < 0)
                co_return task_code(co_await finish_async(rc));

            if (old_parent.links_count() != 0)
                old_parent.set_links_count(
                    static_cast<u16>(old_parent.links_count() - 1));

            new_parent.set_links_count(static_cast<u16>(new_parent.links_count() + 1));
        }

        stamp_now(source_parent, false, true, true);
        stamp_now(node, false, true, true);

        if (!same_parent)
            stamp_now(new_parent, false, true, true);

        if (!task_ok(co_await _volume.write_inode_async(source_parent, token)))
            co_return task_code(co_await finish_async(-EIO));

        if (!same_parent &&
            !task_ok(co_await _volume.write_inode_async(new_parent, token)))
            co_return task_code(co_await finish_async(-EIO));

        if (!task_ok(co_await _volume.write_inode_async(node, token)))
            co_return task_code(co_await finish_async(-EIO));

        co_return task_code(co_await finish_async(0));
    }

    core::task<long> mount::rename(const char* old_path, const char* new_path) {
        co_return task_code(co_await rename_impl(old_path, new_path, 0, false, {}));
    }

    core::task<long> mount::rename_verified(const char* old_path, const char* new_path,
                                            u64 inode) {
        co_return task_code(co_await rename_impl(old_path, new_path, inode, true, {}));
    }

    core::task<long> mount::chmod(const char* path, fs::file_permissions permissions) {
        if (path == nullptr)
            co_return -EINVAL;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        if (!_writable)
            co_return -EROFS;

        inode_record node;

        if (!task_ok(co_await lookup_async(path, node, {})))
            co_return -ENOENT;

        co_return task_code(co_await finish_async(
            task_code(co_await do_chmod_node_async(node, permissions))));
    }

    core::task<long> mount::chown(const char* path, uid_t uid, gid_t gid) {
        if (path == nullptr)
            co_return -EINVAL;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard mutation{_mutation_lock, lock_permit.value};

        if (!_writable)
            co_return -EROFS;

        inode_record node;

        if (!task_ok(co_await lookup_async(path, node, {})))
            co_return -ENOENT;

        co_return task_code(co_await finish_async(
            task_code(co_await do_chown_node_async(node, uid, gid))));
    }

    core::task<bool> mount::orphan_add_async(inode_record& node, core::cltoken token) {
        const u32 number = _volume.sb().orphan_file_inum();

        if ((_volume.feature_compat() & compat_orphan_file) != 0 && number != 0) {
            inode_record file;

            if (!task_ok(co_await _volume.read_inode_async(number, file, true, token)))
                co_return false;

            const u32 block_size = _volume.block_size();

            if (block_size < 12 || block_size > sector_size_max)
                co_return false;

            const u64 blocks = file.size() / block_size;

            if (blocks > _volume.blocks_count() || blocks > ~u32{0})
                co_return false;

            for (u64 logical = 0; logical < blocks; ++logical) {
                u64 physical = 0;

                if (!task_ok(co_await extent::map_async(
                        _volume, file, static_cast<u32>(logical), physical, token)))
                    co_return false;

                u8 block[sector_size_max];

                if (!task_ok(co_await _volume.read_block_async(physical, block, token)))
                    co_return false;

                if (load32(block + block_size - 8) != orphan_file_magic)
                    co_return false;

                if (_volume.metadata_csum() &&
                    orphan_block_checksum(_volume.checksum_seed(), number,
                                          file.generation(), physical, block,
                                          block_size) != load32(block + block_size - 4))
                    co_return false;

                for (u32 offset = 0; offset + 4 <= block_size - 8; offset += 4) {
                    if (load32(block + offset) != 0)
                        continue;

                    store32(block + offset, node.number);
                    refresh_orphan_checksum(_volume, number, file.generation(), physical,
                                            block);

                    if (!task_ok(
                            co_await _volume.write_block_async(physical, block, token)))
                        co_return false;

                    _volume.sb().set_feature_ro_compat(_volume.feature_ro_compat() |
                                                       ro_orphan_present);

                    if (!task_ok(co_await _volume.write_superblock_home_async(token)))
                        co_return false;

                    _volume.mark_superblock_dirty();
                    node.set_dtime(deletion_time());

                    co_return true;
                }
            }

            co_return false;
        }

        node.set_dtime(_volume.sb().last_orphan());
        _volume.sb().set_last_orphan(node.number);
        _volume.mark_superblock_dirty();

        co_return true;
    }

    core::task<bool> mount::orphan_remove_async(inode_record& node, core::cltoken token) {
        const u32 number = _volume.sb().orphan_file_inum();

        if ((_volume.feature_compat() & compat_orphan_file) != 0 && number != 0) {
            inode_record file;

            if (!task_ok(co_await _volume.read_inode_async(number, file, true, token)))
                co_return false;

            const u32 block_size = _volume.block_size();

            if (block_size < 12 || block_size > sector_size_max)
                co_return false;

            const u64 blocks = file.size() / block_size;

            if (blocks > _volume.blocks_count() || blocks > ~u32{0})
                co_return false;

            for (u64 logical = 0; logical < blocks; ++logical) {
                u64 physical = 0;

                if (!task_ok(co_await extent::map_async(
                        _volume, file, static_cast<u32>(logical), physical, token)))
                    co_return false;

                u8 block[sector_size_max];

                if (!task_ok(co_await _volume.read_block_async(physical, block, token)))
                    co_return false;

                if (load32(block + block_size - 8) != orphan_file_magic)
                    co_return false;

                if (_volume.metadata_csum() &&
                    orphan_block_checksum(_volume.checksum_seed(), number,
                                          file.generation(), physical, block,
                                          block_size) != load32(block + block_size - 4))
                    co_return false;

                for (u32 offset = 0; offset + 4 <= block_size - 8; offset += 4) {
                    if (load32(block + offset) != node.number)
                        continue;

                    store32(block + offset, 0);
                    refresh_orphan_checksum(_volume, number, file.generation(), physical,
                                            block);

                    co_return task_ok(
                        co_await _volume.write_block_async(physical, block, token));
                }
            }

            co_return false;
        }

        const u32 head = _volume.sb().last_orphan();
        if (head == 0)
            co_return false;

        if (head == node.number) {
            _volume.sb().set_last_orphan(node.dtime());
            _volume.mark_superblock_dirty();

            co_return true;
        }

        const u64 limit    = static_cast<u64>(_volume.inodes_count()) + 1;
        u32       previous = head;
        u64       walked   = 0;

        while (previous != 0) {
            if (++walked > limit)
                co_return false;

            inode_record current;

            if (!task_ok(
                    co_await _volume.read_inode_async(previous, current, true, token)))
                co_return false;

            const u32 following = current.dtime();

            if (following == node.number) {
                current.set_dtime(node.dtime());

                co_return task_ok(co_await _volume.write_inode_async(current, token));
            }

            if (following == 0 || following == previous)
                co_return false;

            previous = following;
        }

        co_return false;
    }

    core::task<long> mount::release_node_async(inode_record& parent, inode_record& node,
                                               core::cltoken token) {
        bool referenced = false;

        {
            core::spinlock_guard guard(_lock);

            referenced = open_count_for(node.number) != 0;
        }

        if (node.is_directory()) {
            if (parent.links_count() != 0)
                parent.set_links_count(static_cast<u16>(parent.links_count() - 1));

            if (referenced) {
                node.set_links_count(0);

                if (!task_ok(co_await orphan_add_async(node, token)))
                    co_return -EIO;

                co_return task_ok(co_await _volume.write_inode_async(node, token)) ? 0
                                                                                   : -EIO;
            }

            if (!task_ok(co_await extent::free_all_async(_volume, _space, node, token)))
                co_return -EIO;

            co_return task_ok(co_await _space.free_inode_async(node, token)) ? 0 : -EIO;
        }

        if (node.links_count() != 0)
            node.set_links_count(static_cast<u16>(node.links_count() - 1));

        if (node.links_count() == 0) {
            if (referenced) {
                if (!task_ok(co_await orphan_add_async(node, token)))
                    co_return -EIO;

                co_return task_ok(co_await _volume.write_inode_async(node, token)) ? 0
                                                                                   : -EIO;
            }

            if (!task_ok(co_await extent::free_all_async(_volume, _space, node, token)))
                co_return -EIO;

            co_return task_ok(co_await _space.free_inode_async(node, token)) ? 0 : -EIO;
        }

        co_return task_ok(co_await _volume.write_inode_async(node, token)) ? 0 : -EIO;
    }

    core::task<long> mount::remove_entry_async(inode_record& parent, const char* name,
                                               inode_record& node, core::cltoken token) {
        u32 removed = 0;

        const long rc = task_code(co_await directory::remove_async(
            _volume, _space, parent, name, removed, token));

        if (rc < 0)
            co_return rc;

        if (removed != node.number)
            co_return -EIO;

        co_return task_code(co_await release_node_async(parent, node, token));
    }

    core::task<long> mount::rewrite_parent_entry_async(inode_record& directory_node,
                                                       u32 parent, core::cltoken token) {
        if (!directory_node.is_directory())
            co_return -EINVAL;

        if (directory_node.is_inline())
            co_return directory_node.set_block_pointer(0, parent) ? 0 : -EIO;

        co_return task_ok(
            co_await directory::set_parent_async(_volume, directory_node, parent, token))
            ? 0
            : -EIO;
    }

    long mount::release_node(inode_record& parent, inode_record& node) {
        const bool referenced = open_count_for(node.number) != 0;

        if (node.is_directory()) {
            if (parent.links_count() != 0)
                parent.set_links_count(static_cast<u16>(parent.links_count() - 1));

            if (referenced) {
                node.set_links_count(0);

                if (!orphan_add(node))
                    return -EIO;

                return _volume.write_inode(node) ? 0 : -EIO;
            }

            if (!extent::free_all(_volume, _space, node))
                return -EIO;

            return _space.free_inode(node) ? 0 : -EIO;
        }

        if (node.links_count() != 0)
            node.set_links_count(static_cast<u16>(node.links_count() - 1));

        if (node.links_count() == 0) {
            if (referenced) {
                if (!orphan_add(node))
                    return -EIO;

                return _volume.write_inode(node) ? 0 : -EIO;
            }

            if (!extent::free_all(_volume, _space, node))
                return -EIO;

            return _space.free_inode(node) ? 0 : -EIO;
        }

        return _volume.write_inode(node) ? 0 : -EIO;
    }

    long mount::remove_entry(inode_record& parent, const char* name, inode_record& node) {
        u32        removed = 0;
        const long rc      = directory::remove(_volume, _space, parent, name, removed);

        if (rc < 0)
            return rc;

        if (removed != node.number)
            return -EIO;

        return release_node(parent, node);
    }

    long mount::unlink_sync(const char* path, bool directory) {
        if (path == nullptr || path[0] != '/')
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        if (!_writable)
            return -EROFS;

        inode_record parent;

        char name[256]{};
        long rc = resolve_parent(path, parent, name);

        if (rc < 0)
            return finish(rc);

        u32 inode = 0;
        u8  type  = 0;

        if (!directory::find(_volume, parent, name, inode, type))
            return finish(-ENOENT);

        inode_record node;

        if (!_volume.read_inode(inode, node))
            return finish(-EIO);

        if (directory) {
            if (!node.is_directory())
                return finish(-ENOTDIR);

            if (!directory::is_empty(_volume, node))
                return finish(-ENOTEMPTY);
        }
        else if (node.is_directory()) {
            return finish(-EISDIR);
        }

        if (parent.is_inline()) {
            rc = deinline(parent);
            if (rc < 0)
                return finish(rc);
        }

        rc = remove_entry(parent, name, node);
        if (rc < 0)
            return finish(rc);

        stamp_now(parent, false, true, true);

        return finish(_volume.write_inode(parent) ? 0 : -EIO);
    }

    bool mount::descends_from(const inode_record& ancestor,
                              const inode_record& node) const {
        inode_record current = node;

        for (u32 depth = 0; depth < 64; ++depth) {
            if (current.number == ancestor.number)
                return true;

            if (!current.is_directory())
                return false;

            u32 parent_number = 0;

            inode_record parent;

            if (!directory::parent_inode(_volume, current, parent_number) ||
                !_volume.read_inode(parent_number, parent))
                return false;

            if (parent_number == current.number)
                return false;

            current = parent;
        }

        return false;
    }

    core::task<bool> mount::descends_from_async(const inode_record& ancestor,
                                                const inode_record& node,
                                                core::cltoken       token) const {
        inode_record current = node;

        for (u32 depth = 0; depth < 64; ++depth) {
            if (current.number == ancestor.number)
                co_return true;

            if (!current.is_directory())
                co_return false;

            u32 parent_number = 0;

            inode_record parent;

            if (!task_ok(co_await directory::parent_inode_async(_volume, current,
                                                                parent_number, token)) ||
                !task_ok(co_await _volume.read_inode_async(parent_number, parent, true,
                                                           token)))
                co_return false;

            if (parent_number == current.number)
                co_return false;

            current = parent;
        }

        co_return false;
    }

    long mount::rewrite_parent_entry(inode_record& directory_node, u32 parent) {
        if (!directory_node.is_directory())
            return -EINVAL;

        if (directory_node.is_inline())
            return directory_node.set_block_pointer(0, parent) ? 0 : -EIO;

        return directory::set_parent(_volume, directory_node, parent) ? 0 : -EIO;
    }

    long mount::rename_sync(const char* old_path, const char* new_path) {
        if (old_path == nullptr || new_path == nullptr)
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        deferred_commit_guard transaction(_volume);

        if (!_writable)
            return -EROFS;

        if (string_equal(old_path, new_path))
            return finish(0);

        inode_record old_parent;
        inode_record new_parent;

        char old_name[256]{};
        char new_name[256]{};
        long rc = resolve_parent(old_path, old_parent, old_name);

        if (rc < 0)
            return finish(rc);

        rc = resolve_parent(new_path, new_parent, new_name);
        if (rc < 0)
            return finish(rc);

        u32 old_inode = 0;
        u8  old_type  = 0;

        if (!directory::find(_volume, old_parent, old_name, old_inode, old_type))
            return finish(-ENOENT);

        inode_record node;

        if (!_volume.read_inode(old_inode, node))
            return finish(-EIO);

        if (node.is_directory() && descends_from(node, new_parent))
            return finish(-EINVAL);

        const bool same_parent = old_parent.number == new_parent.number;

        inode_record& source_parent = same_parent ? new_parent : old_parent;

        u32  target_inode = 0;
        u8   target_type  = 0;
        bool target_present =
            directory::find(_volume, new_parent, new_name, target_inode, target_type);

        inode_record target;

        if (target_present) {
            if (target_inode == node.number)
                return finish(0);

            if (!_volume.read_inode(target_inode, target))
                return finish(-EIO);

            if (node.is_directory() && !target.is_directory())
                return finish(-ENOTDIR);

            if (!node.is_directory() && target.is_directory())
                return finish(-EISDIR);

            if (target.is_directory() && !directory::is_empty(_volume, target))
                return finish(-ENOTEMPTY);
        }

        if (node.is_directory() && !same_parent) {
            const u32 target_links = target_present && target.is_directory() ? 1u : 0u;
            const u32 projected =
                static_cast<u32>(new_parent.links_count()) + 1 - target_links;

            if (projected > 0xFFFFu)
                return finish(-EMLINK);
        }

        // De-inline whichever parents will be mutated; the reads above used
        // the inline view, and directory::add/remove need classic blocks.
        if (old_parent.is_inline() && !same_parent) {
            rc = deinline(old_parent);
            if (rc < 0)
                return finish(rc);
        }

        if (new_parent.is_inline()) {
            rc = deinline(new_parent);
            if (rc < 0)
                return finish(rc);
        }

        // Remove only the destination name first; its inode and blocks are
        // released after the new name exists.
        if (target_present) {
            u32 removed = 0;

            rc = directory::remove(_volume, _space, new_parent, new_name, removed);

            if (rc < 0)
                return finish(rc);

            if (removed != target_inode)
                return finish(-EIO);
        }

        rc = directory::add(_volume, _space, new_parent, new_name, node.number,
                            dirent_for(node.type()));
        if (rc < 0) {
            if (target_present && directory::add(_volume, _space, new_parent, new_name,
                                                 target_inode, target_type) < 0)
                return finish(-EIO);

            return finish(rc);
        }

        u32 removed = 0;

        rc = directory::remove(_volume, _space, source_parent, old_name, removed);

        if (rc < 0) {
            u32 discard = 0;

            if (directory::remove(_volume, _space, new_parent, new_name, discard) < 0)
                return finish(-EIO);

            if (target_present && directory::add(_volume, _space, new_parent, new_name,
                                                 target_inode, target_type) < 0)
                return finish(-EIO);

            return finish(rc);
        }

        if (removed != node.number)
            return finish(-EIO);

        if (target_present) {
            rc = release_node(new_parent, target);
            if (rc < 0)
                return finish(rc);
        }

        if (node.is_directory() && !same_parent) {
            rc = rewrite_parent_entry(node, new_parent.number);
            if (rc < 0)
                return finish(rc);

            if (old_parent.links_count() != 0)
                old_parent.set_links_count(
                    static_cast<u16>(old_parent.links_count() - 1));

            // The pre-mutation projected check guarantees this cannot wrap.
            new_parent.set_links_count(static_cast<u16>(new_parent.links_count() + 1));
        }

        stamp_now(source_parent, false, true, true);
        stamp_now(node, false, true, true);

        if (!same_parent)
            stamp_now(new_parent, false, true, true);

        if (!_volume.write_inode(source_parent))
            return finish(-EIO);

        if (!same_parent && !_volume.write_inode(new_parent))
            return finish(-EIO);

        if (!_volume.write_inode(node))
            return finish(-EIO);

        return finish(0);
    }

    long mount::link_sync(const char* old_path, const char* new_path) {
        if (old_path == nullptr || new_path == nullptr)
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        if (!_writable)
            return -EROFS;

        inode_record node;

        if (!lookup(old_path, node))
            return finish(-ENOENT);

        if (node.is_directory())
            return finish(-EPERM);

        inode_record parent;

        char name[256]{};
        long rc = resolve_parent(new_path, parent, name);

        if (rc < 0)
            return finish(rc);

        u32 existing = 0;
        u8  type     = 0;

        if (directory::find(_volume, parent, name, existing, type))
            return finish(-EEXIST);

        if (node.links_count() == 0xFFFF)
            return finish(-EMLINK);

        if (parent.is_inline()) {
            rc = deinline(parent);
            if (rc < 0)
                return finish(rc);
        }

        rc = directory::add(_volume, _space, parent, name, node.number,
                            dirent_for(node.type()));
        if (rc < 0)
            return finish(rc);

        node.set_links_count(static_cast<u16>(node.links_count() + 1));
        stamp_now(parent, false, true, true);

        if (!_volume.write_inode(parent) || !_volume.write_inode(node))
            return finish(-EIO);

        return finish(0);
    }

    long mount::symlink_sync(const char* target, const char* path,
                             const fs::creation_attributes& attributes) {
        if (target == nullptr || path == nullptr || path[0] != '/')
            return -EINVAL;

        const u32 target_length = text_length(target);

        if (target_length == 0 || target_length >= fs::path_max)
            return -ENAMETOOLONG;

        core::spinlock_guard guard(_lock);

        if (!_writable)
            return -EROFS;

        inode_record parent;

        char name[256]{};
        long rc = resolve_parent(path, parent, name);

        if (rc < 0)
            return finish(rc);

        u32 existing = 0;
        u8  type     = 0;

        if (directory::find(_volume, parent, name, existing, type))
            return finish(-EEXIST);

        if (parent.is_inline()) {
            rc = deinline(parent);
            if (rc < 0)
                return finish(rc);
        }

        inode_record node;

        if (!_space.alloc_inode(ext4::node_type_sync::symlink, node))
            return finish(-ENOSPC);

        // alloc_inode() already wrote S_IFLNK into i_mode; only the permission
        // bits change, and the target length lives in i_size (set below), not
        // in i_mode.  The owner travels with the inode image, so the link is
        // never published with a default owner that a later lchown would fix.
        node.set_mode(with_permissions(node, attributes.permissions.chmod_mask()));
        node.set_uid(static_cast<u32>(attributes.uid));
        node.set_gid(static_cast<u32>(attributes.gid));

        if (target_length < inline_symlink_max) {
            u8* area = node.block_area();

            for (u32 i = 0; i < inline_symlink_max; ++i) {
                area[i] = 0;
            }

            for (u32 i = 0; i < target_length; ++i) {
                area[i] = static_cast<u8>(target[i]);
            }

            node.set_size(target_length);
            node.set_blocks(0);
            node.set_flags(node.flags() & ~inode_extents);
        }
        else {
            if (_volume.has_extents_feature()) {
                node.set_flags(node.flags() | inode_extents);
                node.init_extent_root();
            }
            else {
                u8* area = node.block_area();

                for (u32 i = 0; i < inline_symlink_max; ++i) {
                    area[i] = 0;
                }

                node.set_flags(node.flags() & ~inode_extents);
            }

            if (do_write_file(node, target, target_length, 0) !=
                static_cast<long>(target_length)) {
                (void) extent::free_all(_volume, _space, node);
                (void) _space.free_inode(node);

                return finish(-EIO);
            }
        }

        rc = directory::add(_volume, _space, parent, name, node.number, dirent_symlink);
        if (rc < 0) {
            (void) extent::free_all(_volume, _space, node);
            (void) _space.free_inode(node);

            return finish(rc);
        }

        stamp_now(parent, false, true, true);

        if (!_volume.write_inode(parent) || !_volume.write_inode(node))
            return finish(-EIO);

        return finish(0);
    }

    long mount::chmod_sync(const char* path, fs::file_permissions permissions) {
        if (path == nullptr)
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        if (!_writable)
            return -EROFS;

        inode_record node;

        if (!lookup(path, node))
            return -ENOENT;

        return finish(do_chmod_node(node, permissions));
    }

    long mount::chown_sync(const char* path, uid_t uid, gid_t gid) {
        if (path == nullptr)
            return -EINVAL;

        core::spinlock_guard guard(_lock);

        if (!_writable)
            return -EROFS;

        inode_record node;

        if (!lookup(path, node))
            return -ENOENT;

        return finish(do_chown_node(node, uid, gid));
    }

    bool mount::sync() {
        core::spinlock_guard guard(_lock);

        if (_volume.failed()) {
            logs::error("journal checkpoint previously failed; sync refused");

            return false;
        }

        return _volume.sync();
    }

    fs::mount* filesystem::mount(const char* source) const {
        if (source == nullptr || source[0] != '/')
            return nullptr;

        auto* instance = new ext4::mount(source);

        if (instance == nullptr || !instance->initialize()) {
            delete instance;

            return nullptr;
        }

        return instance;
    }

    filesystem& type() {
        static filesystem instance;

        return instance;
    }
} // namespace astia::ext4
