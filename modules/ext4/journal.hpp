#pragma once

#include "disk.hpp"
#include "extent.hpp"

namespace astia::ext4 {
    inline constexpr u32 journal_magic = 0xC03B3998;

    inline constexpr u32 journal_descriptor    = 1;
    inline constexpr u32 journal_commit        = 2;
    inline constexpr u32 journal_superblock_v1 = 3;
    inline constexpr u32 journal_superblock_v2 = 4;
    inline constexpr u32 journal_revoke        = 5;

    inline constexpr u16 journal_flag_escape    = 0x0001;
    inline constexpr u16 journal_flag_same_uuid = 0x0002;
    inline constexpr u16 journal_flag_deleted   = 0x0004;
    inline constexpr u16 journal_flag_last_tag  = 0x0008;

    inline constexpr u32 journal_incompat_revoke      = 0x00000001;
    inline constexpr u32 journal_incompat_64bit       = 0x00000002;
    inline constexpr u32 journal_incompat_async       = 0x00000004;
    inline constexpr u32 journal_incompat_csum_v2     = 0x00000008;
    inline constexpr u32 journal_incompat_csum_v3     = 0x00000010;
    inline constexpr u32 journal_incompat_fast_commit = 0x00000020;

    inline constexpr u32 journal_compat_checksum_v1 = 0x00000001;

    inline constexpr u8 journal_checksum_crc32c = 4;

    class journal {
        public:
        bool             open(volume& v, u32 inode_number);
        core::task<bool> open_async(volume& v, u32 inode_number,
                                    core::cltoken token = {});
        bool             present() const;
        bool             supported() const;
        bool             requires_recovery() const;
        bool             recover(volume& v);
        bool             enable_checksums(volume& v);
        u32              sequence() const;
        u32              head() const;

        bool             begin(volume& v);
        bool             stage(volume& v, u64 fs_block, const void* data);
        bool             commit(volume& v);
        bool             abort(volume& v);
        core::task<bool> begin_async(volume& v, core::cltoken token);
        core::task<bool> stage_async(volume& v, u64 fs_block, const void* data,
                                     core::cltoken token);
        core::task<bool> commit_async(volume& v, core::cltoken token);
        core::task<bool> abort_async(volume& v, core::cltoken token);
        bool             active() const;

        /// Keep one transaction open across completed filesystem operations.
        /// The first staged block starts an operation savepoint; a failed
        /// operation rolls back only its own staged changes.  A successful
        /// operation leaves the transaction open until a later commit.
        bool             needs_commit() const;
        bool             operation_pending() const;
        void             finish_operation();
        bool             abort_operation(volume& v);
        core::task<bool> abort_operation_async(volume& v, core::cltoken token);

        /// While deferred, staging a block that does not fit in the current
        /// transaction fails instead of auto-committing.  Namespace operations
        /// hold this so their mutations land in one transaction or none.
        void set_deferred(bool deferred) {
            _deferred = deferred;
        }

        bool deferred() const {
            return _deferred;
        }

        bool read_staged(volume& v, u64 fs_block, void* out) const;
        bool has_staged(u64 fs_block) const;
        bool crashed() const;
        bool crash_pending() const;

        static bool test_set_crash_after_commit(bool enabled);
        static bool test_set_crash_after_checkpoint(bool enabled);
#if defined(ASTIA_EXT4_TEST_HOOKS)
        bool        test_add_revoke(u64 block, u32 sequence);
        void        test_reset_replay();
        bool        test_revoked(u64 block, u32 sequence) const;
        static bool test_set_commit_failure(bool enabled);
#endif

        private:
        struct tag {
            u64 block;
            u32 position;
            u32 checksum;
            u16 flags;
        };

        struct revoke {
            u64 block;
            u32 sequence;
        };

        static constexpr u32 max_tags          = 240;
        static constexpr u32 max_recovery_tags = 256;
        static constexpr u32 max_revokes       = 256;

        static u32 sequence_after(u32 value);
        void       reset();
        u32        next(u32 position) const;
        u32        tag_size() const;
        u32        tag_capacity() const;
        u32        revoke_size() const;
        bool       read_journal_block(volume& v, u32 position, void* out) const;
        bool       write_journal_block(volume& v, u32 position, const void* input);
        bool       write_superblock(volume& v);
        bool       verify_superblock();
        bool       verify_tail(u8* block) const;
        bool       verify_commit(u8* block) const;
        u32        tag_checksum(u32 sequence, const void* data) const;
        bool       parse_tags(const u8* block, tag* tags, u32 capacity, u32& count,
                              u32& next_position) const;
        bool       parse_revokes(const u8* block, u32 sequence);
        bool       revoked(u64 block, u32 sequence) const;
        void       reset_tags();
        void       serialize_tag(u8* destination, const tag& value, u16 extra) const;
        bool       write_descriptor(volume& v);
        bool       write_commit(volume& v);
        bool       checkpoint(volume& v);
        bool       clear_recover(volume& v, bool reload);
        core::task<bool> read_journal_block_async(volume& v, u32 position, void* out,
                                                  core::cltoken token) const;
        core::task<bool> write_journal_block_async(volume& v, u32 position,
                                                   const void*   input,
                                                   core::cltoken token);
        core::task<bool> write_superblock_async(volume& v, core::cltoken token);
        core::task<bool> write_descriptor_async(volume& v, core::cltoken token);
        core::task<bool> write_commit_async(volume& v, core::cltoken token);
        core::task<bool> checkpoint_async(volume& v, core::cltoken token);
        core::task<bool> clear_recover_async(volume& v, bool reload, core::cltoken token);
        void             reset_transaction();
        void             begin_operation_state(const volume& v);
        void             clear_operation_state();

        inode_record _inode{};
        u32          _block_size   = 0;
        u32          _maxlen       = 0;
        u32          _first        = 0;
        u32          _sequence     = 0;
        u32          _start        = 0;
        u32          _head         = 0;
        u32          _seed         = 0;
        u32          _expected     = 0;
        u32          _descriptor   = 0;
        u32          _tag_count    = 0;
        u32          _revoke_count = 0;
        bool         _present      = false;
        bool         _supported    = false;
        bool         _csum         = false;
        bool         _csum_v2      = false;
        bool         _csum_v3      = false;
        bool         _wide         = false;
        bool         _active       = false;
        bool         _deferred     = false;
        bool         _set_recover  = false;
        superblock   _snapshot{};
        bool         _snapshot_valid  = false;
        u32          _op_tag_count    = 0;
        u32          _op_head         = 0;
        u32          _op_revoke_count = 0;
        bool         _op_active       = false;
        bool         _op_poisoned     = false;
        superblock   _op_snapshot{};
        u8           _sb[4096]{};
        u8           _block[4096]{};
        tag          _tags[max_tags]{};
        tag          _recovery[max_recovery_tags]{};
        revoke       _revokes[max_revokes]{};
    };
} // namespace astia::ext4
