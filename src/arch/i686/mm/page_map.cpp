#include <astia/arch/cpu.hpp>
#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/arch/x86/cpuid.hpp>
#include <astia/arch/x86/msr.hpp>
#include <astia/arch/x86/paging.hpp>
#include <astia/atomic.hpp>
#include <astia/mm/frame/allocator.hpp>

#ifdef ASTIA_HOST_TEST
#include <cstdio>
#endif

// i686 32-bit PAE paging (Intel SDM Vol. 3A, "PAE Paging"):
//   virtual address = PDPT[31:30] PD[29:21] PT[20:12] offset[11:0]
// The root register (CR3) holds the physical address of a 4-entry PDPT
// (32-byte aligned, bits 31:5 of CR3).  Each PDPT entry points at a 512-entry
// page directory, each directory entry at a 512-entry page table; every entry
// is 64 bits, exactly like x86_64, so <astia/arch/x86/paging.hpp> supplies the
// bit vocabulary and address masks unchanged.
//
// Differences from the x86_64 implementation:
//   - three levels, not four, and no 1 GiB leaf: PDPT entries never carry PS;
//   - NO recursive mapping (recursive_base is 0): every table is reached
//     through the direct map (kernel_base + phys), which is the identity
//     under the M1 layout, so table access is just phys_table();
//   - the kernel/user split is one PDPT entry boundary, kernel_base >> 30
//     (0 for the M1 flat identity layout, 3 once the 3G/1G high half lands).
//
// NX: PAE entries have bit 63 only when EFER.NXE is enabled.  activate() sets
// CR4.PAE and EFER.NXE (bit 11 only - EFER.LME must never be touched in
// 32-bit mode) before loading CR3, and the generic paging step enables
// CR0.PG afterwards.  Generic mmap marks its pages no_execute, so without NXE
// that bit would be a reserved-bit #PF.
//
// This is the i686 implementation of the shared astia::arch::page_map
// declaration (<astia/arch/page_map.hpp>): the layout and semantics are
// arch-neutral, the entry encoding is not.

namespace astia::arch {
#ifdef ASTIA_HOST_TEST
    /// Host-test observable: how many children the last page_map destructor
    /// reparented.
    int astia_host_reparented_children = 0;
    int astia_host_registrations       = 0;
    /// Host-test override for CPUID NX detection: -1 uses the real CPUID
    /// answer, 0/1 force a CPU without/with NX.
    int astia_host_nx_override = -1;
#endif

    namespace {
        using x86::paging::entry_cache_disable;
        using x86::paging::entry_global;
        using x86::paging::entry_huge;
        using x86::paging::entry_no_execute;
        using x86::paging::entry_pat;
        using x86::paging::entry_pat_2m;
        using x86::paging::entry_present;
        using x86::paging::entry_user;
        using x86::paging::entry_writable;
        using x86::paging::entry_write_through;

        constexpr u64 address_mask    = x86::paging::address_mask_4k;
        constexpr u64 address_mask_2m = x86::paging::address_mask_2m;
        constexpr u64 block_2m_mask   = (2ull << 20) - 1;

        // The entry field spans bits 51:12, and MAXPHYADDR is at most 52
        // bits, so no physical address may set a bit at or above 52. A wider
        // value masked into an entry would silently alias a different frame.
        constexpr u64 max_physical_address = (1ull << 52) - 1;

        constexpr bool physical_encodable(paddr_t phys) {
            return (phys & ~max_physical_address) == 0;
        }

        constexpr u32 pdpt_entries  = 4;
        constexpr u32 table_entries = 512;

        /// First top-level (PDPT) slot of the kernel half: 0 for the M1 flat
        /// identity layout, 3 for the 3G/1G high half.  create() shares
        /// entries [kernel_slot(), 4) with parent and children.
        ///
        /// Under M1 kernel_base is 0, so the boundary is 0 and *every* slot
        /// is shared: the kernel itself runs at low physical addresses and a
        /// process address space must see that identity map.  The
        /// user/kernel split is then enforced by the U/S bit on the entries,
        /// not by the slot, and table_lock() takes the global kernel lock for
        /// every slot (coarse, but correct).  Once M2 moves the kernel to
        /// 0xC0000000 the boundary becomes slot 3 and only the high half is
        /// shared.
        ///
        /// A function, not a namespace-scope const: kernel_base is an extern
        /// const, so a const here would need dynamic initialization and this
        /// kernel runs no global constructors - it would stay 0 forever.
        usz kernel_slot() {
            return static_cast<usz>(kernel_base >> 30);
        }

        /// Kernel-half translations come from tables shared by every address
        /// space, so they are marked global: a CR3 write must not evict them.
        ///
        /// Only once the kernel actually lives in the high half: under the M1
        /// flat identity layout every slot is "kernel" by address, and a
        /// global user mapping would survive the CR3 switch into another
        /// process - a stale translation, not a speedup.  Supervisor leaves
        /// are the ones every address space shares.
        u64 with_kernel_global(usz slot, u64 leaf) {
            if (kernel_slot() != 0 && slot >= kernel_slot() && (leaf & entry_user) == 0)
                return leaf | entry_global;

            return leaf;
        }

        /// Whether the CPU implements the NX bit (CPUID.80000001H:EDX[20]).
        /// Without it, bit 63 is reserved in every paging entry and EFER.NXE
        /// cannot be set, so no_execute has to be dropped rather than
        /// encoded.  Cached in a constant-initialized static: the kernel runs
        /// no global constructors, and a lost race just recomputes the same
        /// answer.
        bool nx_supported() {
#ifdef ASTIA_HOST_TEST
            if (astia_host_nx_override >= 0)
                return astia_host_nx_override != 0;
#endif

            static int cached = -1;
            if (cached < 0) {
                constexpr u32 extended_max_leaf = 0x80000000u;
                constexpr u32 nx_leaf           = 0x80000001u;
                constexpr u32 nx_feature        = 1u << 20;

                const bool has_extended = x86::cpuid(extended_max_leaf).eax >= nx_leaf;

                cached =
                    has_extended && (x86::cpuid(nx_leaf).edx & nx_feature) != 0 ? 1 : 0;
            }

            return cached == 1;
        }

        /// Entry bits for a 4 KiB leaf: PAT stays at bit 7.
        u64 leaf_bits(page_flags flags) {
            u64 bits = x86::paging::leaf_bits(flags);

            // NX is bit 63 and reserved unless the CPU implements it.  A
            // caller may still ask for no_execute (generic mmap does); drop
            // it instead of faulting on the entry.
            if (!nx_supported())
                bits &= ~static_cast<u64>(entry_no_execute);

            return bits;
        }

        /// Entry bits for a 2 MiB leaf: PS occupies bit 7, so the PAT bit
        /// moves to bit 12.  NX is reserved without CPU support here too.
        u64 leaf_bits_2m(page_flags flags) {
            u64 bits = x86::paging::leaf_bits(flags);

            if (has_flag(flags, page_flags::write_combining))
                bits = (bits & ~static_cast<u64>(entry_pat)) | entry_pat_2m;

            if (!nx_supported())
                bits &= ~static_cast<u64>(entry_no_execute);

            return bits;
        }

        /// True when `page_table` has no present entry in its first `count`
        /// slots.
        bool table_empty(const u64* page_table, u32 count) {
            for (u32 index = 0; index < count; ++index) {
                if ((page_table[index] & entry_present) != 0)
                    return false;
            }

            return true;
        }

        constexpr usz pdpt_index(vaddr_t virt) {
            return (virt >> 30) & 0x3;
        }

        constexpr usz pd_index(vaddr_t virt) {
            return (virt >> 21) & 0x1ff;
        }

        constexpr usz pt_index(vaddr_t virt) {
            return (virt >> 12) & 0x1ff;
        }

        bool is_canonical(vaddr_t virt) {
            return user_layout_policy::is_canonical(virt);
        }

        // ---- physical table access ------------------------------------
        //
        // True once any address space has been loaded: from then on the
        // direct map is what non-root tables are reached through.  Before
        // that (early construction, host tests) they sit at their physical
        // address in the identity window.
        astia::atomic<bool> paging_ready{false};

        u64* phys_table(paddr_t phys) {
#ifdef ASTIA_HOST_TEST
            return reinterpret_cast<u64*>(static_cast<usz>(kernel_base + phys));
#else
            if (paging_ready.load(astia::memory_order::relaxed))
                return reinterpret_cast<u64*>(static_cast<usz>(kernel_base + phys));

            return reinterpret_cast<u64*>(static_cast<usz>(phys));
#endif
        }

#ifdef ASTIA_HOST_TEST
        /// Host-test model of CR3: user mode cannot touch the real register,
        /// so activate() records the root here and the destructor compares
        /// against it exactly as the kernel does.
        u32 host_active_root = 0;
#endif

#ifndef ASTIA_HOST_TEST
        u32 read_cr4() {
            u32 value = 0;

            asm volatile("movl %%cr4, %0" : "=r"(value));

            return value;
        }

        void write_cr4(u32 value) {
            asm volatile("movl %0, %%cr4" : : "r"(value) : "memory");
        }

        u32 read_cr0() {
            u32 value = 0;

            asm volatile("movl %%cr0, %0" : "=r"(value));

            return value;
        }

        void write_cr0(u32 value) {
            asm volatile("movl %0, %%cr0" : : "r"(value) : "memory");
        }

        void load_cr3(u32 value) {
            asm volatile("movl %0, %%cr3" : : "r"(value) : "memory");
        }

        /// Set EFER.NXE when the CPU has NX.  Bit 11 only: EFER.LME must
        /// never be set in 32-bit mode, and the bit is reserved without NX.
        void enable_nx() {
            // Once set, nothing clears it; skip the MSR round trip on every
            // later address-space switch.  Constant-initialized static: no
            // global constructor, and a lost race recomputes the same value.
            static bool enabled = false;

            if (enabled || !nx_supported())
                return;

            constexpr u32 efer_msr = 0xC0000080u;
            constexpr u64 efer_nxe = 1ull << 11;
            const u64     efer     = x86::rdmsr(efer_msr);

            if ((efer & efer_nxe) == 0)
                x86::wrmsr(efer_msr, efer | efer_nxe);

            enabled = true;
        }
#endif

        /// This CPU's CR3, as a physical root.
        paddr_t installed_root() {
#ifdef ASTIA_HOST_TEST
            return host_active_root;
#else
            u32 value = 0;

            asm volatile("movl %%cr3, %0" : "=r"(value) : : "memory");

            return static_cast<paddr_t>(value & 0xFFFFFFE0u);
#endif
        }

        u64* root_table(const page_map& owner) {
            return phys_table(owner.root());
        }

        u64 alloc_table_frame() {
            // Tables are reached through the 4 GiB PAE direct map: a frame
            // above it is unreachable (and would truncate in a 32-bit CR3),
            // so never take one even if the memory map offers it.
            return mm::kernel_frames().alloc(1, mm::frame_flags::zeroed,
                                             direct_map_limit);
        }

        // ---- table ownership ------------------------------------------
        //
        // Which page tables a map owns is tracked explicitly instead of
        // being inferred from entry equality: the MMU sets Accessed/Dirty
        // bits on whichever root it walked, so equal tables can look
        // different (a shared table was once freed as private), and a parent
        // can change its entry after a child was created.  A slot a map does
        // not own points at its parent's table and is never modified or
        // released by it.
        //
        // Two levels are tracked: the PDPT slot (the page directory) and
        // each PD entry inside it (the page table).  A 1 GiB slot is far too
        // coarse for the latter: a child that clones the PD for one user page
        // still shares every other PT with its parent.
        //
        // The shared page_map declaration has no room for per-map state, so
        // the records live here, keyed by the root frame (stable across
        // page_map moves).

        constexpr usz pd_ownership_bits      = pdpt_entries * table_entries; // 2048
        constexpr usz pd_ownership_words     = pd_ownership_bits / 32;       // 64
        constexpr usz ownership_header_bytes = sizeof(u32); // next chunk frame

        struct ownership_record {
            u32 root        = 0; // 0 = free record
            u32 parent_root = 0; // root this map was created from (0 = root map)
            u32 top         = 0; // one bit per PDPT slot
            u32 pd[pd_ownership_words]{};
        };

        /// Records live in frame-backed chunks instead of a fixed array: a
        /// cap here would cap the number of live address spaces (RLIMIT_NPROC
        /// is far above any small fixed table).  A chunk is one zeroed frame,
        /// its records never move, and chunks are kept once allocated -
        /// records are reused, so the footprint is the high-water mark of
        /// live maps (about one frame per 15 maps).  Chunk links are stored
        /// as physical frames and resolved through the current table window,
        /// so a chunk allocated before paging stays reachable after it.
        struct ownership_chunk {
            u32              next_frame = 0;
            ownership_record records[(mm::page_size - ownership_header_bytes) /
                                     sizeof(ownership_record)];
        };

        static_assert(sizeof(ownership_chunk) <= mm::page_size);

        u32            ownership_head_frame = 0;
        core::spinlock ownership_lock;

        /// An ownership record that must exist is missing.  Continuing
        /// without one would make the map invisible to the reference scans
        /// and reparenting, so a table still walked by another map could be
        /// handed back to the frame allocator: this is a kernel invariant
        /// violation.  Trap like the other i686 bring-up failures
        /// (support.cpp); the host test additionally prints the reason.
        [[noreturn]] void ownership_failure(const char* message) {
#ifdef ASTIA_HOST_TEST
            std::fprintf(stderr, "i686 page_map: %s\n", message);
#else
            (void) message;
#endif
            __builtin_trap();
        }

        ownership_chunk* chunk_at(u32 frame) {
            return reinterpret_cast<ownership_chunk*>(phys_table(frame));
        }

        ownership_record* find_record_locked(u32 root) {
            for (u32 frame = ownership_head_frame; frame != 0;) {
                auto* chunk = chunk_at(frame);

                for (auto& record : chunk->records) {
                    if (record.root == root && root != 0)
                        return &record;
                }

                frame = chunk->next_frame;
            }

            return nullptr;
        }

        ownership_record* free_record_locked() {
            for (u32 frame = ownership_head_frame; frame != 0;) {
                auto* chunk = chunk_at(frame);

                for (auto& record : chunk->records) {
                    if (record.root == 0)
                        return &record;
                }

                frame = chunk->next_frame;
            }

            return nullptr;
        }

        /// Add one frame-backed chunk of free records.
        bool grow_records_locked() {
            const u64 frame = alloc_table_frame();

            if (frame == mm::allocator::invalid_frame)
                return false;

            auto* chunk = chunk_at(static_cast<u32>(frame));

            chunk->next_frame    = ownership_head_frame;
            ownership_head_frame = static_cast<u32>(frame);

            return true;
        }

        /// Claim (or reset) the record for `root`.  Called once per map.
        /// False when no record can be allocated: create() then fails with an
        /// invalid map instead of trapping.
        bool claim_record(u32 root, u32 parent_root) {
            interrupt_spinlock_guard guard(ownership_lock);
            ownership_record*        record = find_record_locked(root);

            if (record == nullptr) {
                record = free_record_locked();
                if (record == nullptr) {
                    if (!grow_records_locked())
                        return false;

                    record = free_record_locked();
                }
            }

            if (record == nullptr)
                return false;

            record->root        = root;
            record->parent_root = parent_root;
            record->top         = 0;

            for (auto& word : record->pd) {
                word = 0;
            }

            return true;
        }

        void drop_record(u32 root) {
            interrupt_spinlock_guard guard(ownership_lock);
            ownership_record*        record = find_record_locked(root);

            if (record == nullptr)
                return;

            record->root        = 0;
            record->parent_root = 0;
            record->top         = 0;

            for (auto& word : record->pd) {
                word = 0;
            }
        }

        bool top_owned(u32 root, usz slot) {
            interrupt_spinlock_guard guard(ownership_lock);
            const ownership_record*  record = find_record_locked(root);

            return record != nullptr && (record->top & (1u << slot)) != 0;
        }

        bool pd_owned(u32 root, usz slot, usz index) {
            interrupt_spinlock_guard guard(ownership_lock);
            const ownership_record*  record = find_record_locked(root);

            if (record == nullptr)
                return false;

            const usz bit = slot * table_entries + index;

            return (record->pd[bit / 32] & (1u << (bit % 32))) != 0;
        }

        void mark_top_owned(u32 root, usz slot) {
            interrupt_spinlock_guard guard(ownership_lock);
            ownership_record*        record = find_record_locked(root);

            if (record == nullptr)
                ownership_failure("missing ownership record");

            record->top |= 1u << slot;
        }

        void mark_pd_owned(u32 root, usz slot, usz index) {
            interrupt_spinlock_guard guard(ownership_lock);
            ownership_record*        record = find_record_locked(root);

            if (record == nullptr)
                ownership_failure("missing ownership record");

            const usz bit = slot * table_entries + index;

            record->pd[bit / 32] |= 1u << (bit % 32);
        }

        void clear_top_owned(u32 root, usz slot) {
            interrupt_spinlock_guard guard(ownership_lock);
            ownership_record*        record = find_record_locked(root);

            if (record != nullptr)
                record->top &= ~(1u << slot);
        }

        void clear_pd_owned(u32 root, usz slot, usz index) {
            interrupt_spinlock_guard guard(ownership_lock);
            ownership_record*        record = find_record_locked(root);

            if (record == nullptr)
                return;

            const usz bit = slot * table_entries + index;

            record->pd[bit / 32] &= ~(1u << (bit % 32));
        }

        /// True when some other live map's PDPT slot still points at `frame`.
        /// Scanned over every record, not just the direct children: a
        /// reparented map can reference a table of a former sibling.
        bool top_referenced_elsewhere(u32 self_root, usz slot, paddr_t frame) {
            interrupt_spinlock_guard guard(ownership_lock);

            for (u32 chunk_frame = ownership_head_frame; chunk_frame != 0;) {
                auto* chunk = chunk_at(chunk_frame);

                for (const auto& record : chunk->records) {
                    if (record.root == 0 || record.root == self_root)
                        continue;

                    const u64 entry = phys_table(record.root)[slot];

                    if ((entry & entry_present) != 0 && (entry & address_mask) == frame)
                        return true;
                }

                chunk_frame = chunk->next_frame;
            }

            return false;
        }

        /// True when some other live map's PD entry still points at `frame`.
        bool pt_referenced_elsewhere(u32 self_root, usz slot, usz index, paddr_t frame) {
            interrupt_spinlock_guard guard(ownership_lock);

            for (u32 chunk_frame = ownership_head_frame; chunk_frame != 0;) {
                auto* chunk = chunk_at(chunk_frame);

                for (const auto& record : chunk->records) {
                    if (record.root == 0 || record.root == self_root)
                        continue;

                    const u64 pdpte = phys_table(record.root)[slot];

                    if ((pdpte & entry_present) == 0)
                        continue;

                    const u64 pde = phys_table(pdpte & address_mask)[index];

                    if ((pde & (entry_present | entry_huge)) == entry_present &&
                        (pde & address_mask) == frame)
                        return true;
                }

                chunk_frame = chunk->next_frame;
            }

            return false;
        }

        /// Reparent every map created from `root` to `new_parent` (0 makes
        /// them root maps) and report how many there were.
        int reparent_children(u32 root, u32 new_parent) {
            interrupt_spinlock_guard guard(ownership_lock);

            int count = 0;

            for (u32 chunk_frame = ownership_head_frame; chunk_frame != 0;) {
                auto* chunk = chunk_at(chunk_frame);

                for (auto& record : chunk->records) {
                    if (record.root == 0 || record.parent_root != root)
                        continue;

                    record.parent_root = new_parent;

                    ++count;
                }

                chunk_frame = chunk->next_frame;
            }

            return count;
        }

        // ---- shared-table cloning -------------------------------------

        /// Page directory for `slot`, cloned first when the entry is
        /// inherited from the parent.  A child must never modify a table the
        /// parent (or a sibling) still walks; the caller holds the slot lock.
        u64* private_pd(u32 root_frame, u64* pdpt, usz slot) {
            const u64 entry = pdpt[slot];

            if ((entry & entry_present) == 0)
                return nullptr;

            if (top_owned(root_frame, slot))
                return phys_table(entry & address_mask);

            const u64 frame = alloc_table_frame();

            if (frame == mm::allocator::invalid_frame)
                return nullptr;

            auto* fresh = phys_table(frame);

            __builtin_memcpy(fresh, phys_table(entry & address_mask), mm::page_size);

            // The clone starts with the parent's flags; it is no longer
            // inherited once the PDPT points at the private copy.
            pdpt[slot] = (frame & address_mask) | (entry & ~address_mask);

            mark_top_owned(root_frame, slot);

            return fresh;
        }

        /// Page table for (`slot`, `index`), cloned first when the PD entry is
        /// inherited.  Caller holds the slot lock and has verified the entry
        /// is a present non-huge table pointer.
        u64* private_pt(u32 root_frame, u64* pd, usz slot, usz index) {
            const u64 entry = pd[index];

            if ((entry & entry_present) == 0 || (entry & entry_huge) != 0)
                return nullptr;

            if (pd_owned(root_frame, slot, index))
                return phys_table(entry & address_mask);

            const u64 frame = alloc_table_frame();

            if (frame == mm::allocator::invalid_frame)
                return nullptr;

            auto* fresh = phys_table(frame);

            __builtin_memcpy(fresh, phys_table(entry & address_mask), mm::page_size);

            pd[index] = (frame & address_mask) | (entry & ~address_mask);

            mark_pd_owned(root_frame, slot, index);

            return fresh;
        }

        /// Turn a 2 MiB leaf entry into a page table full of 4 KiB entries.
        /// Caller holds the slot lock and has made the PD private.
        bool split_2m(page_map& map, vaddr_t virt, u64& pde) {
            const u64 base = pde & address_mask_2m;
            u64 inherited  = pde & (entry_writable | entry_user | entry_write_through |
                                   entry_cache_disable | entry_global | entry_no_execute);

            // A 2 MiB PDE keeps PAT at bit 12 (bit 7 is PS there); the 4 KiB
            // PTEs that replace it keep PAT at bit 7.  The new PDE must not
            // carry the translated bit: bit 7 there would mean PS.
            u64 leaf_flags = inherited;

            if ((pde & entry_pat_2m) != 0)
                leaf_flags |= entry_pat;

            if (!nx_supported()) {
                inherited &= ~static_cast<u64>(entry_no_execute);
                leaf_flags &= ~static_cast<u64>(entry_no_execute);
            }

            const u64 frame = alloc_table_frame();

            if (frame == mm::allocator::invalid_frame)
                return false;

            pde = (frame & address_mask) | inherited | entry_present;

            u64* page_table = phys_table(pde & address_mask);

            for (usz index = 0; index < table_entries; ++index) {
                page_table[index] = (base + static_cast<u64>(index) * mm::page_size) |
                                    leaf_flags | entry_present;
            }

            mark_pd_owned(static_cast<u32>(map.root()), pdpt_index(virt), pd_index(virt));

            return true;
        }

        /// The kernel's installed address space, returned by
        /// kernel_page_map().
        page_map* installed_kernel_map = nullptr;

        /// Serialises the shared kernel-half slots across address spaces.
        core::spinlock kernel_slot_lock;
    } // namespace

    page_map* kernel_page_map() {
        page_map* map = installed_kernel_map;

        // activate() records whichever map last loaded CR3, which may be a
        // process child.  The kernel map is the root of the map tree the
        // children are created from, so walk the parent links back to it.
        while (map != nullptr && map->parent() != nullptr) {
            map = const_cast<page_map*>(map->parent());
        }

        return map;
    }

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent), _first_child(other._first_child),
          _next_sibling(other._next_sibling) {
        migrate_registry(other);

        other._root         = 0;
        other._parent       = nullptr;
        other._first_child  = nullptr;
        other._next_sibling = nullptr;
    }

    page_map::~page_map() {
        const u32 root_frame = static_cast<u32>(_root);
        if (root_frame == 0)
            return;

        // The own record is the source for lifetime decisions; the child list
        // is only the publication view.  Children keep inheriting this map's
        // tables, so reparent them first and never release a table below
        // while one exists - leaking is safer than handing live page tables
        // to the frame allocator.
        auto* new_parent = const_cast<page_map*>(_parent);

        const int children = reparent_children(
            root_frame, new_parent != nullptr ? static_cast<u32>(new_parent->root()) : 0);
        const bool has_children = children != 0;

#ifdef ASTIA_HOST_TEST
        astia_host_reparented_children = children;
#endif

        while (_first_child != nullptr) {
            page_map* child = _first_child;

            _first_child = child->_next_sibling;

            child->_parent = new_parent;
            child->_next_sibling =
                new_parent != nullptr ? new_parent->_first_child : nullptr;

            if (new_parent != nullptr)
                new_parent->_first_child = child;
        }

        // Always leave the parent's child list, even when the map is still
        // loaded: a dangling registry entry would outlive the object.
        unlink_from_parent();

        if (root_frame == static_cast<u32>(installed_root())) {
            // Destroying the installed map is a caller bug: its tables are in
            // use by the CPU right now and cannot be returned.  The host test
            // traps so the bug is not hidden there.  In the kernel the tree
            // and its ownership record are deliberately leaked: dropping the
            // record would let other maps' reference scans free tables this
            // root still walks.  The publication pointer is cleared rather
            // than left aimed at this dead object.
#ifdef ASTIA_HOST_TEST
            ownership_failure("destroying the installed root");
#else
            if (installed_kernel_map == this)
                installed_kernel_map = nullptr;

            _root = 0;

            return;
#endif
        }

        if (!has_children) {
            u64* pdpt = phys_table(root_frame);

            for (usz slot = 0; slot < pdpt_entries; ++slot) {
                u64& pdpte = pdpt[slot];

                if ((pdpte & entry_present) == 0 || !top_owned(root_frame, slot))
                    continue;

                const paddr_t pd_frame = pdpte & address_mask;
                u64*          pd       = phys_table(pd_frame);

                for (usz index = 0; index < table_entries; ++index) {
                    u64& pde = pd[index];

                    if ((pde & (entry_present | entry_huge)) != entry_present)
                        continue;

                    // Inherited page tables belong to an ancestor.
                    if (!pd_owned(root_frame, slot, index))
                        continue;

                    const paddr_t pt_frame = pde & address_mask;

                    if (pt_referenced_elsewhere(root_frame, slot, index, pt_frame))
                        continue;

                    pde = 0;

                    clear_pd_owned(root_frame, slot, index);
                    mm::kernel_frames().release(pt_frame);
                }

                if (!top_referenced_elsewhere(root_frame, slot, pd_frame)) {
                    pdpte = 0;

                    clear_top_owned(root_frame, slot);
                    mm::kernel_frames().release(pd_frame);
                }
            }
        }

        drop_record(root_frame);

        mm::kernel_frames().release(root_frame);

        if (installed_kernel_map == this)
            installed_kernel_map = nullptr;

        _root = 0;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this != &other) {
            // Move this map's registry state (and children) into a temporary
            // whose destructor reparents them against this map's real parent
            // afterwards; unlinking first would null the parent too early.
            page_map old(static_cast<page_map&&>(*this));

            _root         = other._root;
            _parent       = other._parent;
            _first_child  = other._first_child;
            _next_sibling = other._next_sibling;

            migrate_registry(other);

            other._root         = 0;
            other._parent       = nullptr;
            other._first_child  = nullptr;
            other._next_sibling = nullptr;
        }

        return *this;
    }

    void page_map::migrate_registry(page_map& source) {
        interrupt_spinlock_guard guard(kernel_slot_lock);

        if (source._parent != nullptr) {
            auto*     parent = const_cast<page_map*>(source._parent);
            page_map* link   = parent->_first_child;

            if (link == &source) {
                parent->_first_child = this;
            }
            else {
                while (link != nullptr && link->_next_sibling != &source) {
                    link = link->_next_sibling;
                }

                if (link != nullptr)
                    link->_next_sibling = this;
            }
        }

        for (page_map* child = _first_child; child != nullptr;
             child           = child->_next_sibling) {
            child->_parent = this;
        }

        source._first_child  = nullptr;
        source._next_sibling = nullptr;
    }

    void page_map::unlink_from_parent() {
        if (_parent == nullptr)
            return;

        interrupt_spinlock_guard guard(kernel_slot_lock);

        auto*     parent = const_cast<page_map*>(_parent);
        page_map* link   = parent->_first_child;

        if (link == this) {
            parent->_first_child = _next_sibling;
        }
        else {
            while (link != nullptr && link->_next_sibling != this) {
                link = link->_next_sibling;
            }

            if (link != nullptr)
                link->_next_sibling = _next_sibling;
        }

        _parent       = nullptr;
        _next_sibling = nullptr;
        _first_child  = nullptr;
    }

    core::spinlock& page_map::table_lock(usz slot) {
        // Kernel-half tables are shared between maps through the registry, so
        // their mutations need the global lock.  User-half tables belong to
        // this map alone.
        return slot >= kernel_slot() ? kernel_slot_lock : _lock;
    }

    bool page_map::slot_is_shared(usz slot) const {
        if (_root == 0)
            return false;

        const u64 entry = phys_table(_root)[slot];

        if ((entry & entry_present) == 0)
            return false;

        if (_parent != nullptr && _parent->_root != 0 &&
            phys_table(_parent->_root)[slot] == entry)
            return true;

        for (const page_map* child = _first_child; child != nullptr;
             child                 = child->_next_sibling) {
            if (child->_root != 0 && phys_table(child->_root)[slot] == entry)
                return true;
        }

        return false;
    }

    void page_map::publish_kernel_entry(usz slot, u64 entry) {
        interrupt_spinlock_guard guard(kernel_slot_lock);

        publish_kernel_entry_locked(slot, entry);
    }

    void page_map::publish_kernel_entry_locked(usz slot, u64 entry) {
        u64 previous = 0;

        if (_root != 0) {
            previous = phys_table(_root)[slot];

            phys_table(_root)[slot] = entry;
        }

        // Every child that still inherits this slot sees the new entry, and
        // its own inheriting descendants do too.  A child with a private
        // table there (a mapping cloned it) keeps its own mapping and stops
        // the walk - its subtree inherits from it, not from us.
        for (page_map* child = _first_child; child != nullptr;
             child           = child->_next_sibling) {
            if (child->_root == 0)
                continue;

            u64* child_root = phys_table(child->_root);

            if (child_root[slot] == 0 || child_root[slot] == previous)
                child->publish_kernel_entry_locked(slot, entry);
        }
    }

    page_map page_map::create(const page_map* parent) {
        // An invalid parent is no parent: registering a child under a dead
        // placeholder would leave it linked into a registry whose root never
        // frees its tables.
        const page_map* real_parent =
            parent != nullptr && parent->valid() ? parent : nullptr;

        const u64 frame = alloc_table_frame();

        if (frame == mm::allocator::invalid_frame)
            return page_map{};

        // Nothing is owned yet: every slot is inherited from the parent
        // until a write clones it.  A failed claim fails the create instead
        // of capping the system at a fixed map count.
        if (!claim_record(static_cast<u32>(frame),
                          real_parent != nullptr ? static_cast<u32>(real_parent->root())
                                                 : 0)) {
            mm::kernel_frames().release(frame);

            return page_map{};
        }

        page_map result{frame, real_parent};

        // Register in the parent's child list under the same lock create()
        // uses to copy its kernel half, so a concurrently published slot is
        // either copied here or published to this map after it is linked,
        // never missed.  With copy elision the returned object IS `result`,
        // and without it the move constructor re-points the entry.
        if (real_parent != nullptr) {
            auto* parent_map = const_cast<page_map*>(real_parent);

            {
                interrupt_spinlock_guard guard(kernel_slot_lock);

                u64*       child_root  = phys_table(frame);
                const u64* parent_root = root_table(*parent_map);

                for (usz slot = kernel_slot(); slot < pdpt_entries; ++slot) {
                    child_root[slot] = parent_root[slot];
                }

                result._next_sibling     = parent_map->_first_child;
                parent_map->_first_child = &result;
            }

#ifdef ASTIA_HOST_TEST
            ++astia_host_registrations;
#endif
        }

        return result;
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz count, page_flags flags) {
        return detail::map_pages(*this, virt, phys, count, flags);
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (!valid() || !is_canonical(virt))
            return false;

        if ((virt & mm::page_mask) != 0 || (phys & mm::page_mask) != 0)
            return false;

        if (!physical_encodable(phys))
            return false;

        const usz slot = pdpt_index(virt);

        {
            interrupt_spinlock_guard guard(table_lock(slot));

            u64* pdpt = root_table(*this);

            u64& pdpte = pdpt[slot];

            const bool new_kernel_slot =
                slot >= kernel_slot() && (pdpte & entry_present) == 0;

            u64* pd = nullptr;

            if ((pdpte & entry_present) == 0) {
                const u64 frame = alloc_table_frame();

                if (frame == mm::allocator::invalid_frame)
                    return false;

                pd = phys_table(frame);

                // The PDPT entry's U/S bit gates the whole 1 GiB region: a
                // fresh directory for a user mapping must be user-reachable
                // from the start, not only after a later mapping in the same
                // slot upgrades it.
                pdpte = (frame & address_mask) | entry_present | entry_writable |
                        (has_flag(flags, page_flags::user) ? entry_user : 0);

                mark_top_owned(static_cast<u32>(_root), slot);
            }
            else {
                pd = private_pd(static_cast<u32>(_root), pdpt, slot);
                if (pd == nullptr)
                    return false;

                // Upgrade the directory's permission so a user page below it
                // can be reached (the PTE still decides).
                if (has_flag(flags, page_flags::user) && (pdpte & entry_user) == 0)
                    pdpte |= entry_user;
            }

            // A kernel slot that did not exist when a child was created must
            // reach that child's own root too (the hardware walk does not
            // consult the parent): publish under the kernel-slot lock the
            // guard above already holds.
            if (new_kernel_slot)
                publish_kernel_entry_locked(slot, pdpte);

            const usz index = pd_index(virt);

            u64& pde = pd[index];

            if ((pde & (entry_present | entry_huge)) == (entry_present | entry_huge)) {
                if (!split_2m(*this, virt, pde))
                    return false;
            }

            u64* pt = nullptr;

            if ((pde & entry_present) == 0) {
                const u64 frame = alloc_table_frame();

                if (frame == mm::allocator::invalid_frame)
                    return false;

                pt = phys_table(frame);

                pde = (frame & address_mask) | entry_present | entry_writable |
                      (has_flag(flags, page_flags::user) ? entry_user : 0);

                mark_pd_owned(static_cast<u32>(_root), slot, index);
            }
            else {
                pt = private_pt(static_cast<u32>(_root), pd, slot, index);
                if (pt == nullptr)
                    return false;

                if (has_flag(flags, page_flags::user) && (pde & entry_user) == 0)
                    pde |= entry_user;
            }

            pt[pt_index(virt)] =
                with_kernel_global(slot, (phys & address_mask) | leaf_bits(flags));
        }

        invalidate(virt);

        return true;
    }

    bool page_map::map_large_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (!valid() || !is_canonical(virt))
            return false;

        if ((virt & 0x1fffff) != 0 || (phys & 0x1fffff) != 0)
            return false;

        if (!physical_encodable(phys))
            return false;

        const usz slot = pdpt_index(virt);

        {
            interrupt_spinlock_guard guard(table_lock(slot));

            u64* pdpt = root_table(*this);

            u64& pdpte = pdpt[slot];

            const bool new_kernel_slot =
                slot >= kernel_slot() && (pdpte & entry_present) == 0;

            u64* pd = nullptr;

            if ((pdpte & entry_present) == 0) {
                const u64 frame = alloc_table_frame();

                if (frame == mm::allocator::invalid_frame)
                    return false;

                pd = phys_table(frame);

                pdpte = (frame & address_mask) | entry_present | entry_writable |
                        (has_flag(flags, page_flags::user) ? entry_user : 0);

                mark_top_owned(static_cast<u32>(_root), slot);
            }
            else {
                pd = private_pd(static_cast<u32>(_root), pdpt, slot);
                if (pd == nullptr)
                    return false;

                if (has_flag(flags, page_flags::user) && (pdpte & entry_user) == 0)
                    pdpte |= entry_user;
            }

            if (new_kernel_slot)
                publish_kernel_entry_locked(slot, pdpte);

            u64& pde = pd[pd_index(virt)];

            if ((pde & entry_present) != 0 && (pde & entry_huge) == 0)
                return false; // a 4 KiB table already covers this 2 MiB slot.

            pde = with_kernel_global(slot, (phys & address_mask_2m) |
                                               leaf_bits_2m(flags) | entry_huge);
        }

        invalidate(virt);

        return true;
    }

    bool page_map::unmap(vaddr_t virt) {
        if (!valid() || !is_canonical(virt))
            return false;

        const usz slot = pdpt_index(virt);

        {
            interrupt_spinlock_guard guard(table_lock(slot));

            u64* pdpt = root_table(*this);

            u64& pdpte = pdpt[slot];

            if ((pdpte & entry_present) == 0)
                return false;

            u64* pd = private_pd(static_cast<u32>(_root), pdpt, slot);
            if (pd == nullptr)
                return false;

            const usz index = pd_index(virt);

            u64& pde = pd[index];

            if ((pde & entry_present) == 0)
                return false;

            if ((pde & entry_huge) != 0) {
                // A 2 MiB leaf: an aligned request removes the whole block
                // (there is no page table to release), anything else splits
                // it so only the requested 4 KiB page goes away.
                if ((virt & block_2m_mask) == 0) {
                    pde = 0;

                    invalidate(virt);

                    return true;
                }

                if (!split_2m(*this, virt, pde))
                    return false;
            }

            u64* pt = private_pt(static_cast<u32>(_root), pd, slot, index);
            if (pt == nullptr)
                return false;

            u64& pte = pt[pt_index(virt)];

            if ((pte & entry_present) == 0)
                return false;

            pte = 0;

            if (table_empty(pt, table_entries)) {
                const paddr_t pt_frame = pde & address_mask;

                // A map that still walks this table through its own PD entry
                // keeps the frame (and the entry) alive until it unmaps it
                // last.  Leaking with the parent is safer than handing live
                // page tables back to the frame allocator.
                if (!pt_referenced_elsewhere(static_cast<u32>(_root), slot, index,
                                             pt_frame)) {
                    pde = 0;

                    clear_pd_owned(static_cast<u32>(_root), slot, index);
                    mm::kernel_frames().release(pt_frame);

                    if (table_empty(pd, table_entries)) {
                        const paddr_t pd_frame = pdpte & address_mask;

                        if (!top_referenced_elsewhere(static_cast<u32>(_root), slot,
                                                      pd_frame)) {
                            pdpte = 0;

                            clear_top_owned(static_cast<u32>(_root), slot);
                            mm::kernel_frames().release(pd_frame);
                        }
                    }
                }
            }
        }

        invalidate(virt);

        return true;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        if (!valid() || !is_canonical(virt) || (virt & mm::page_mask) != 0)
            return false;

        const usz slot = pdpt_index(virt);

        {
            interrupt_spinlock_guard guard(table_lock(slot));

            u64* pdpt = root_table(*this);

            u64& pdpte = pdpt[slot];

            if ((pdpte & entry_present) == 0)
                return false;

            u64* pd = private_pd(static_cast<u32>(_root), pdpt, slot);
            if (pd == nullptr)
                return false;

            const usz index = pd_index(virt);

            u64& pde = pd[index];

            if ((pde & entry_present) == 0)
                return false;

            // A 2 MiB leaf has to become a table before one 4 KiB page in it
            // can take new flags.
            if ((pde & entry_huge) != 0 && !split_2m(*this, virt, pde))
                return false;

            u64* pt = private_pt(static_cast<u32>(_root), pd, slot, index);
            if (pt == nullptr)
                return false;

            u64& pte = pt[pt_index(virt)];

            const u64 previous = pte;

            if ((previous & entry_present) == 0)
                return false;

            pte = with_kernel_global(slot, (previous & address_mask) | leaf_bits(flags));

            // A user PTE under a supervisor upper entry still faults (the CPU
            // checks U/S at every level): upgrade them exactly like a base page
            // does when it adds a page below them.
            if (has_flag(flags, page_flags::user)) {
                pdpte |= entry_user;
                pde |= entry_user;
            }
        }

        invalidate(virt);

        return true;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        if (!valid() || !is_canonical(virt))
            return invalid;

        const u64 pdpte = root_table(*this)[pdpt_index(virt)];

        if ((pdpte & entry_present) == 0) {
            // Only the kernel half is shared through the parent registry (a
            // slot populated after this map was created).  A user mapping in
            // the parent is never this map's.
            if (_parent != nullptr && pdpt_index(virt) >= kernel_slot())
                return _parent->translate(virt);

            return invalid;
        }

        const u64 pde = phys_table(pdpte & address_mask)[pd_index(virt)];

        if ((pde & entry_present) == 0)
            return invalid;

        if ((pde & entry_huge) != 0)
            return (pde & address_mask_2m) | (virt & 0x1fffff);

        const u64 pte = phys_table(pde & address_mask)[pt_index(virt)];

        if ((pte & entry_present) == 0)
            return invalid;

        return (pte & address_mask) | (virt & mm::page_mask);
    }

    bool page_map::writable(vaddr_t virt) const {
        if (!valid() || !is_canonical(virt))
            return false;

        const u64 pdpte = root_table(*this)[pdpt_index(virt)];

        if ((pdpte & entry_present) == 0)
            return _parent != nullptr && pdpt_index(virt) >= kernel_slot() &&
                   _parent->writable(virt);

        // Hardware requires write permission at every level.
        if ((pdpte & entry_writable) == 0)
            return false;

        const u64 pde = phys_table(pdpte & address_mask)[pd_index(virt)];

        if ((pde & (entry_present | entry_writable)) != (entry_present | entry_writable))
            return false;

        if ((pde & entry_huge) != 0)
            return true;

        const u64 pte = phys_table(pde & address_mask)[pt_index(virt)];

        return (pte & (entry_present | entry_writable)) ==
               (entry_present | entry_writable);
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        if (!valid() || !is_canonical(virt))
            return false;

        const u64 pdpte = root_table(*this)[pdpt_index(virt)];

        if ((pdpte & (entry_present | entry_user)) != (entry_present | entry_user))
            return false;

        const u64 pde = phys_table(pdpte & address_mask)[pd_index(virt)];

        if ((pde & (entry_present | entry_user)) != (entry_present | entry_user))
            return false;

        if ((pde & entry_huge) != 0)
            return true;

        const u64 pte = phys_table(pde & address_mask)[pt_index(virt)];

        return (pte & (entry_present | entry_user)) == (entry_present | entry_user);
    }

    bool page_map::executable(vaddr_t virt) const {
        if (!user_accessible(virt))
            return false;

        const u64 pdpte = root_table(*this)[pdpt_index(virt)];
        const u64 pde   = phys_table(pdpte & address_mask)[pd_index(virt)];

        if ((pde & entry_huge) != 0)
            return (pde & entry_no_execute) == 0;

        const u64 pte = phys_table(pde & address_mask)[pt_index(virt)];

        return (pte & entry_no_execute) == 0;
    }

    void page_map::activate() const {
        if (_root == 0)
            return;

#ifdef ASTIA_HOST_TEST
        host_active_root = static_cast<u32>(_root);
#else
        interrupt_guard gate;

        constexpr u32 cr4_pae           = 1u << 5;
        constexpr u32 cr0_paging        = 1u << 31;
        constexpr u32 cr0_write_protect = 1u << 16;

        const u32 cr4 = read_cr4();

        if ((cr4 & cr4_pae) == 0) {
            // Paging is already on from the early bring-up map, and a
            // non-PAE CR3 cannot survive CR4.PAE being set: the very next
            // page walk would read the old page directory as a PDPT.  The
            // kernel runs from identity-mapped memory under the M1 layout,
            // so drop paging, switch the mode, load the new root and
            // restore paging.  M2 must do this through a trampoline in the
            // identity window instead.
            const u32 cr0 = read_cr0();

            write_cr0(cr0 & ~cr0_paging);
            write_cr4(cr4 | cr4_pae);
            enable_nx();
            load_cr3(static_cast<u32>(_root) & 0xFFFFFFE0u);
            // WP is forced on with paging: the kernel must not write through
            // read-only mappings (CoW splitting and text protection rely on
            // it), so a bootloader's WP=0 is deliberately not preserved.
            write_cr0(cr0 | cr0_paging | cr0_write_protect);
        }
        else {
            enable_nx();

            // A CR3 write flushes the non-global TLB entries, so a switch
            // between threads of one address space must not do it.
            if (installed_root() != _root)
                load_cr3(static_cast<u32>(_root) & 0xFFFFFFE0u);

            // The map is in CR3; if paging is somehow still off, turn it on
            // (the generic paging step's enable() is then a no-op).
            const u32 cr0 = read_cr0();

            // As in the PAE switch above: WP is forced on together with
            // paging (CoW splitting and text protection rely on the kernel
            // not writing through read-only mappings), not preserved.
            if ((cr0 & cr0_paging) == 0)
                write_cr0(cr0 | cr0_paging | cr0_write_protect);
        }

        // phys_table() may switch to the direct map only once the CPU really
        // walks the PAE tables.
        if ((read_cr0() & cr0_paging) != 0)
            paging_ready.store(true, astia::memory_order::relaxed);
#endif

        installed_kernel_map = const_cast<page_map*>(this);
    }

    void page_map::invalidate(vaddr_t virt) {
#ifndef ASTIA_HOST_TEST
        // Local only.  M1 is single-CPU; once SMP runs, a change to a shared
        // kernel table must also be shot down on every CPU that may have
        // cached the translation (IPI + targeted invlpg or CR3 reload).
        asm volatile("invlpg (%0)" : : "r"(static_cast<usz>(virt)) : "memory");
#else
        (void) virt;
#endif
    }
} // namespace astia::arch

#ifdef ASTIA_HOST_TEST
namespace astia::arch {
    void host_page_map_run_on_cpu(u32) {
        // The i686 host model has a single CPU: nothing to select.
    }

    paddr_t host_page_map_installed_root() {
        return host_active_root;
    }

    void host_page_map_reset() {
        host_active_root = 0;
    }
} // namespace astia::arch
#endif
