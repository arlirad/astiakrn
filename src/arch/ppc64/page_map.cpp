// ppc64 hash-MMU page map for the generic kernel graph.
//
// Under PAPR the hypervisor owns the hash page table.  A page map here is a
// software identity plus the per-address-space SLB segments: mappings are
// inserted with H_ENTER, looked up with H_READ, and made reachable by loading
// the segment SLB entries.  The early identity map (arch/ppc64/mmu.cpp) seeds
// the ESID-0 segment so both paths share the same VSID.
#include <astia/arch/cpu.hpp>
#include <astia/arch/page_flags.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/ppc64/hypercall.hpp>
#include <astia/arch/ppc64/mmu.hpp>
#include <astia/arch/ppc64/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/log.hpp>
#include <astia/mm/heap.hpp>

namespace astia::arch {
    namespace {
        constexpr u32 max_roots      = 8;
        constexpr u32 max_segments   = 64;
        constexpr u32 slb_index_base = 3; // 0..2 belong to the early stage.
        // User segments are installed downward from the last entry on
        // POWER8/POWER9-class CPUs (32 SLB entries); the floor keeps them
        // clear of the kernel's low indices.
        constexpr u32 user_slb_top   = 31;
        constexpr u32 user_slb_floor = 16;
        // Kernel segments occupy slb_index_base + i and must stay below the
        // user range (a POWER8/POWER9-class SLB has 32 entries).
        constexpr u32 max_kernel_segments = user_slb_floor - slb_index_base;

        static_assert(user_slb_top < 32, "user SLB range exceeds a 32-entry SLB");
        static_assert(max_kernel_segments != 0, "kernel and user SLB ranges collide");

        constexpr u64 segment_size = 0x10000000;
        constexpr u64 segment_mask = ~(segment_size - 1);

        // PAPR hypercall opcodes (byte offsets into the hcall vector).
        constexpr u64 h_remove    = 0x04;
        constexpr u64 h_protect   = 0x18;
        constexpr u64 h_success   = 0;
        constexpr u64 h_pteg_full = static_cast<u64>(-6);

        constexpr u64 hpte_v_valid     = 0x0000000000000001;
        constexpr u64 hpte_v_secondary = 0x0000000000000002;
        constexpr u64 hpte_v_compare   = 0xffffffffffffff80;
        constexpr u64 hpte_r_rpn_mask  = 0x0ffffffffffff000;
        constexpr u64 hpte_r_n         = 0x0000000000000004;
        constexpr u64 hpte_r_pp        = 0x0000000000000003;
        constexpr u64 hpte_r_g         = 0x0000000000000008;
        constexpr u64 hpte_r_i         = 0x0000000000000020;
        constexpr u64 hpte_r_w         = 0x0000000000000040;
        constexpr u64 hpte_r_wimg      = 0x0000000000000078;

        constexpr u64 hpte_r_m = 0x0000000000000010;
        constexpr u64 hpte_r_c = 0x0000000000000080;
        constexpr u64 hpte_r_r = 0x0000000000000100;

        constexpr u64 hpte_r_key_hi = 0x3000000000000000;
        constexpr u64 hpte_r_pp0    = 0x4000000000000000;

        constexpr u64 seed_vsid = 0x0000000000001234;

        struct segment {
            u64  esid          = 0;
            u64  vsid          = 0;
            u32  slb_index     = 0;
            bool used          = false;
            bool slb_installed = false;
        };

        struct root_table {
            bool    used   = false;
            bool    kernel = false;
            segment segments[max_segments]{};
            u32     count         = 0;
            u32     next_user_slb = user_slb_top;
            /// One bit per HPTE index this root entered in the hypervisor's
            /// shared hash table.  The HPTE slots are a hypervisor resource
            /// that must be H_REMOVE'd when the address space dies; without
            /// this record nothing can find them again (H_READ cannot filter
            /// by VSID cheaply).  Allocated on first entry, freed with the
            /// last slot.
            u64* hpt_bitmap = nullptr;
        };

        root_table roots[max_roots]{};
        // The root whose segments are loaded on each CPU.  The SLB is a
        // per-processor resource, so a mapping into any other address space
        // must not touch it: that would evict the running space's entries.
        root_table* active_roots[platform::max_cpu_count]{};

        root_table*& active_root() {
            return active_roots[cpu::current_index()];
        }

        page_map       kernel_map_storage;
        u32            htab_bits          = 0;
        u64            hash_mask          = 0;
        u64            vsid_counter       = 0;
        u64            last_hash_status   = 0;
        u64            last_invalidate_ea = 0;
        core::spinlock global_lock{};

        // High-half direct map for the frame allocator.  Physical memory is
        // aliased at direct_map_base + physical; hash entries are inserted
        // when the allocator hands a run out instead of covering all of RAM
        // at boot, which the hypervisor HPT could not hold at 4 KiB apiece.
        constexpr usz direct_max_segments      = max_kernel_segments;
        constexpr usz direct_pages_per_segment = segment_size / astia::mm::page_size;
        constexpr usz direct_max_pages = direct_max_segments * direct_pages_per_segment;
        constexpr usz direct_bitmap_words = (direct_max_pages + 63) / 64;

        struct direct_segment {
            u64 esid      = 0;
            u64 vsid      = 0;
            u32 slb_index = 0;
        };

        struct usable_span {
            u64 base = 0;
            u64 end  = 0;
        };

        direct_segment direct_segments[direct_max_segments]{};
        usz            direct_segment_count = 0;
        u64            direct_covered       = 0;
        usable_span    direct_usable[mm::memory_map::max_regions]{};
        usz            direct_usable_count = 0;
        core::spinlock direct_lock{};
        u64            direct_bits[direct_bitmap_words]{};

        root_table* root_of(const page_map& map) {
            return reinterpret_cast<root_table*>(static_cast<usz>(map.root()));
        }

        root_table* root_of(page_map& map) {
            return reinterpret_cast<root_table*>(static_cast<usz>(map.root()));
        }

        /// Bits of HPTE-index space the hypervisor's hash table covers.
        usz hpt_bitmap_words() {
            return htab_bits < 10 ? 0 : (1ull << (htab_bits - 10));
        }

        void record_hpte(root_table& root, u64 index) {
            // The kernel root lives for the whole boot: its slots never need
            // reclaiming, and the earliest mappings precede the heap.
            if (root.kernel)
                return;

            if (root.hpt_bitmap == nullptr) {
                const usz words = hpt_bitmap_words();
                if (words == 0)
                    return;

                auto storage = mm::heap::alloc_zeroed(words * sizeof(u64));
                if (!storage)
                    return;

                root.hpt_bitmap = reinterpret_cast<u64*>(storage.value);
            }

            root.hpt_bitmap[index / 64] |= u64{1} << (index % 64);
        }

        void forget_hpte(root_table& root, u64 index) {
            if (root.hpt_bitmap != nullptr)
                root.hpt_bitmap[index / 64] &= ~(u64{1} << (index % 64));
        }

        segment* find_segment(root_table& root, u64 esid) {
            for (u32 index = 0; index < root.count; ++index) {
                if (root.segments[index].used && root.segments[index].esid == esid)
                    return &root.segments[index];
            }

            return nullptr;
        }

        const segment* find_segment(const root_table& root, u64 esid) {
            for (u32 index = 0; index < root.count; ++index) {
                if (root.segments[index].used && root.segments[index].esid == esid)
                    return &root.segments[index];
            }

            return nullptr;
        }

        /// Allocate a VSID spread over the hash space.  The HPTE hash is
        /// `vsid ^ page_index_low16`, and every new address space maps the
        /// same virtual layout (image, stack, heap) with the next VSIDs, so
        /// sequential allocation drives many entries into the same PTEG pair
        /// until H_ENTER reports H_PTEG_FULL.  An odd multiplier permutes the
        /// 23-bit space: VSIDs stay unique and adjacent allocations land far
        /// apart.  The base keeps clear of the early identity segment's VSID.
        u64 allocate_vsid() {
            return 0x2000 + ((vsid_counter++ * 0x9E3779B97F4A7C15ull) & 0x7fffff);
        }

        segment* add_segment(root_table& root, u64 esid) {
            segment* existing = find_segment(root, esid);
            if (existing != nullptr)
                return existing;

            if (root.count >= max_segments)
                return nullptr;

            if (root.kernel && root.count >= max_kernel_segments)
                return nullptr;

            segment& value = root.segments[root.count];

            value      = segment{};
            value.esid = esid;
            value.vsid = allocate_vsid();
            value.used = true;

            ++root.count;

            return &value;
        }

        u32 segment_index(const root_table& root, const segment& value) {
            for (u32 index = 0; index < root.count; ++index) {
                if (&root.segments[index] == &value)
                    return index;
            }

            return 0;
        }

        /// True when the hardware SLB entry at `index` is valid and already
        /// carries `esid`/`vsid`.  Address spaces share SLB slots over time,
        /// so the software `slb_installed` flag alone is not trustworthy.
        bool slb_entry_matches(u32 index, u64 esid, u64 vsid) {
            u64 esid_value = 0;
            u64 vsid_value = 0;

            asm volatile("slbmfee %0, %1" : "=r"(esid_value) : "r"(index));
            asm volatile("slbmfev %0, %1" : "=r"(vsid_value) : "r"(index));

            return (esid_value & 0x08000000) != 0 &&
                   (esid_value & segment_mask) == (esid & segment_mask) &&
                   (vsid_value >> 12) == vsid;
        }

        /// Install `value`'s SLB entry; false when no valid index is left, so
        /// callers that need the mapping now can fail instead of pretending.
        bool install_slb_entry(root_table& root, segment& value) {
            bool fresh = false;
            u32  index = 0;

            if (root.kernel) {
                index = slb_index_base + segment_index(root, value);
            }
            else if (value.slb_index != 0) {
                index = value.slb_index;
            }
            else {
                if (root.next_user_slb < user_slb_floor)
                    return false;

                index = root.next_user_slb;
                fresh = true;
            }

            // Check the candidate before committing it: a rejected index must
            // not consume a user slot.
            if (index >= 64)
                return false;

            // Only the running address space owns the SLB.  Installing a
            // mapping for any other root would overwrite the active space's
            // entries at the same high indices, leaving the running thread
            // with the wrong segments.  Keep the software record and let
            // activate() install it.
            if (!root.kernel && active_root() != nullptr && &root != active_root()) {
                if (fresh) {
                    value.slb_index = index;

                    --root.next_user_slb;
                }

                value.slb_installed = false;

                return true;
            }

            if (!(value.slb_installed &&
                  slb_entry_matches(index, value.esid, value.vsid))) {
                // Kernel segments are supervisor-only (Kp is the key the
                // kernel runs with); user segments must also be reachable
                // while the kernel copies to/from user memory, so they carry
                // Ks and Kp.
                const u64 vsid_data = (value.vsid << 12) | (root.kernel ? 0x400 : 0xC00);
                const u64 esid_data = (value.esid & segment_mask) | 0x08000000 | index;

                asm volatile("slbmte %0, %1"
                             :
                             : "r"(vsid_data), "r"(esid_data)
                             : "memory");
                asm volatile("isync" : : : "memory");
            }

            if (fresh) {
                value.slb_index = index;

                --root.next_user_slb;
            }

            value.slb_installed = true;

            return true;
        }

        /// Drop every user-range SLB entry.  Address spaces reuse the high
        /// slots, so entries left by the previously active root must not
        /// survive a switch (the ISA does not define which duplicate wins).
        void clear_user_slb_entries() {
            for (u32 index = user_slb_floor; index <= user_slb_top; ++index) {
                u64 esid_value = 0;

                asm volatile("slbmfee %0, %1" : "=r"(esid_value) : "r"(index));

                if ((esid_value & 0x08000000) == 0)
                    continue;

                asm volatile("slbie %0" : : "r"(esid_value & segment_mask) : "memory");
                asm volatile("slbmte %0, %1" : : "r"(u64{0}), "r"(index) : "memory");
            }

            asm volatile("isync" : : : "memory");
        }

        /// Install a kernel-owned segment at an explicit SLB index with the
        /// supervisor key.  Used when a user root activates the kernel half:
        /// the kernel root owns those segments, so they always live at the
        /// kernel's low indices even when the root was created earlier.
        void install_kernel_slb_at(segment& value, u32 index) {
            if (index >= 64)
                return;

            if (value.slb_installed && slb_entry_matches(index, value.esid, value.vsid))
                return;

            const u64 vsid_data = (value.vsid << 12) | 0x400;
            const u64 esid_data = (value.esid & segment_mask) | 0x08000000 | index;

            asm volatile("slbmte %0, %1" : : "r"(vsid_data), "r"(esid_data) : "memory");
            asm volatile("isync" : : : "memory");

            value.slb_installed = true;
        }

        u64 hpte_v_for(u64 vpn) {
            return ((vpn >> 11) << 7) | hpte_v_valid;
        }

        /// HPTE R protection encoding, checked against PowerISA's key/PP
        /// matrix: supervisor (Ks) entries are PP=0 writable / PP=3
        /// read+exec, problem (Kp) entries PP=2 writable / PP=1 read+exec.
        u64 hpte_r_for(u64 phys, page_flags flags) {
            u64 value = (phys & hpte_r_rpn_mask) | hpte_r_r;

            if (has_flag(flags, page_flags::writable))
                value |= hpte_r_c;

            // WIMG.  Normal memory is cacheable and memory-coherent (M).
            // Device MMIO must be cache inhibited (I); guarded (G) keeps
            // speculative accesses from touching a device register.  The
            // generic MMIO flag pair (cache_disable + write_through) is the
            // other spelling of the same device intent.
            if (has_flag(flags, page_flags::device)) {
                value |= hpte_r_i | hpte_r_g;
            }
            else {
                value |= hpte_r_m;

                if (has_flag(flags, page_flags::cache_disable))
                    value |= hpte_r_i;

                if (has_flag(flags, page_flags::write_through))
                    value |= hpte_r_w;
            }

            u64 pp = 0;

            if (has_flag(flags, page_flags::user))
                pp = has_flag(flags, page_flags::writable) ? 2 : 1;
            else if (!has_flag(flags, page_flags::writable))
                pp = 3;

            value |= pp;

            if (has_flag(flags, page_flags::no_execute))
                value |= hpte_r_n;

            return value;
        }

        bool find_hpte(const root_table& root, u64 virt, u64& hpte_v, u64& hpte_r,
                       u64* hpte_index);

        /// H_PROTECT carries the protection bits of the HPTE R word in R4.
        u64 protect_flags_for(u64 hpte_r) {
            return (hpte_r & 0xf) | ((hpte_r & hpte_r_key_hi) >> 48) |
                   ((hpte_r & hpte_r_pp0) >> 55);
        }

        bool enter_hpte(root_table& root, const segment& value, u64 virt, u64 phys,
                        page_flags flags) {
            const u64 vpn    = (value.vsid << 16) | ((virt >> 12) & 0xffff);
            u64       hpte_v = hpte_v_for(vpn);
            const u64 hpte_r = hpte_r_for(phys, flags);
            const u64 hash   = ((vpn >> 16) ^ (vpn & 0xffff)) & hash_mask;
            u64       group  = hash * 8;
            u64       status = 0;

            // An entry for this AVPN may already exist (protection change,
            // CoW upgrade): entering a second one wastes a slot and a full
            // PTEG rejects it.  Update it in place instead.
            u64 existing_v     = 0;
            u64 existing_r     = 0;
            u64 existing_index = 0;

            if (find_hpte(root, virt, existing_v, existing_r, &existing_index)) {
                if ((existing_r & hpte_r_rpn_mask) == (hpte_r & hpte_r_rpn_mask)) {
                    if (existing_r == hpte_r)
                        return true;

                    status = ppc64::hypercall(h_protect, protect_flags_for(hpte_r),
                                              existing_index, 0, 0);
                    if (status != h_success)
                        last_hash_status = status;

                    return status == h_success;
                }

                // Different frame: drop the stale entry so the slot is free.
                if (ppc64::hypercall(h_remove, 0, existing_index, 0, 0) == h_success)
                    forget_hpte(root, existing_index);
            }

            u64 slot = 0;

            status = ppc64::hypercall_enter(group, hpte_v, hpte_r, slot);
            if (status == h_pteg_full) {
                hpte_v |= hpte_v_secondary;
                group  = (~hash & hash_mask) * 8;
                status = ppc64::hypercall_enter(group, hpte_v, hpte_r, slot);
            }

            if (status != h_success)
                last_hash_status = status;
            else
                record_hpte(root, slot);

            return status == h_success;
        }

        bool find_hpte(const root_table& root, u64 virt, u64& hpte_v, u64& hpte_r,
                       u64* hpte_index = nullptr) {
            const segment* value = find_segment(root, virt & segment_mask);

            if (value == nullptr || htab_bits == 0)
                return false;

            const u64 vpn    = (value->vsid << 16) | ((virt >> 12) & 0xffff);
            const u64 want_v = hpte_v_for(vpn) & hpte_v_compare;
            const u64 hash   = ((vpn >> 16) ^ (vpn & 0xffff)) & hash_mask;

            for (u32 attempt = 0; attempt < 2; ++attempt) {
                const u64 base_group = (attempt == 0 ? hash : (~hash & hash_mask)) * 8;

                for (u32 chunk = 0; chunk < 2; ++chunk) {
                    u64 entries[8]{};

                    if (ppc64::hypercall_read4(base_group + chunk * 4, entries) !=
                        h_success)
                        continue;

                    for (u32 slot = 0; slot < 4; ++slot) {
                        const u64 candidate_v = entries[slot * 2];
                        const u64 candidate_r = entries[slot * 2 + 1];

                        if ((candidate_v & hpte_v_valid) == 0)
                            continue;

                        if (((candidate_v ^ want_v) & hpte_v_compare) != 0)
                            continue;

                        hpte_v = candidate_v;
                        hpte_r = candidate_r;

                        if (hpte_index != nullptr)
                            *hpte_index = base_group + chunk * 4 + slot;

                        return true;
                    }
                }
            }

            return false;
        }
    } // namespace

    void ppc64::configure_hash_mmu(u32 htab_shift) {
        htab_bits = htab_shift;
        hash_mask = htab_shift == 0 ? 0 : ((1ULL << htab_shift) >> 7) - 1;
    }

    u32 ppc64::hash_htab_shift() {
        return htab_bits;
    }

    u64 ppc64::last_hash_error() {
        return last_hash_status;
    }

    u64 ppc64::last_tlb_invalidate_ea() {
        return last_invalidate_ea;
    }

    bool ppc64::initialize_kernel_page_map() {
        if (kernel_page_map() != nullptr && kernel_page_map()->valid())
            return true;

        if (htab_bits < 18 || htab_bits > 46)
            return false;

        page_map map = page_map::create();

        if (!map.valid())
            return false;

        // The early identity map installed ESID 0 at SLB index 0 with this
        // VSID; record the same segment so H_READ and future mappings agree.
        root_table& root  = *root_of(map);
        segment&    first = root.segments[root.count];

        first               = segment{};
        first.esid          = 0;
        first.vsid          = seed_vsid;
        first.used          = true;
        first.slb_installed = true;

        ++root.count;

        root.kernel = true;

        kernel_map_storage = static_cast<page_map&&>(map);

        kernel_map_storage.activate();

        return true;
    }

    page_map page_map::create(const page_map* parent) {
        interrupt_spinlock_guard guard(global_lock);

        for (u32 index = 0; index < max_roots; ++index) {
            root_table& root = roots[index];

            if (root.used)
                continue;

            root      = root_table{};
            root.used = true;

            if (parent != nullptr && parent->root() != 0) {
                const root_table& source = *root_of(*parent);

                root.kernel = false;

                for (u32 entry = 0; entry < source.count; ++entry) {
                    root.segments[entry] = source.segments[entry];
                }

                root.count = source.count;
            }

            return page_map(reinterpret_cast<paddr_t>(&root), parent);
        }

        return page_map{};
    }

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent), _first_child(other._first_child),
          _next_sibling(other._next_sibling), _lock() {
        other._root         = 0;
        other._parent       = nullptr;
        other._first_child  = nullptr;
        other._next_sibling = nullptr;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this == &other)
            return *this;

        unlink_from_parent();

        _root         = other._root;
        _parent       = other._parent;
        _first_child  = other._first_child;
        _next_sibling = other._next_sibling;

        other._root         = 0;
        other._parent       = nullptr;
        other._first_child  = nullptr;
        other._next_sibling = nullptr;

        return *this;
    }

    page_map::~page_map() {
        unlink_from_parent();

        if (_root == 0)
            return;

        root_table* root = root_of(*this);

        if (root == nullptr || root->kernel)
            return;

        // The HPTE slots this root entered live in the hypervisor's shared
        // hash table, not in memory this object owns: dropping the root
        // without H_REMOVEing them leaks table entries until H_ENTER starts
        // failing with H_PTEG_FULL for every later fork.
        if (root->hpt_bitmap != nullptr) {
            const usz words = hpt_bitmap_words();

            for (usz word = 0; word < words; ++word) {
                u64 bits = root->hpt_bitmap[word];

                while (bits != 0) {
                    const u32 bit   = static_cast<u32>(__builtin_ctzll(bits));
                    const u64 index = word * 64 + bit;

                    (void) ppc64::hypercall(h_remove, 0, index, 0, 0);

                    bits &= bits - 1;
                }
            }

            mm::heap::free(root->hpt_bitmap);

            root->hpt_bitmap = nullptr;
        }

        root->used = false;
    }

    void page_map::unlink_from_parent() {
        if (_parent == nullptr || _root == 0)
            return;

        page_map* child    = const_cast<page_map*>(_parent)->_first_child;
        page_map* previous = nullptr;

        while (child != nullptr) {
            if (child == this) {
                if (previous == nullptr)
                    const_cast<page_map*>(_parent)->_first_child = _next_sibling;
                else
                    previous->_next_sibling = _next_sibling;

                break;
            }

            previous = child;
            child    = child->_next_sibling;
        }

        _parent = nullptr;
    }

    // ppc64 has no hierarchical top level: the kernel half is the kernel
    // root's segment table, installed by activate() on every switch.  The
    // generic publication/registry hooks are therefore intentional no-ops.
    void page_map::migrate_registry(page_map& source) {
        (void) source;
    }

    void page_map::publish_kernel_entry(usz slot, u64 entry) {
        (void) slot;
        (void) entry;
    }

    void page_map::publish_kernel_entry_locked(usz slot, u64 entry) {
        (void) slot;
        (void) entry;
    }

    bool page_map::slot_is_shared(usz slot) const {
        (void) slot;

        return false;
    }

    core::spinlock& page_map::table_lock(usz slot) {
        (void) slot;

        return _lock;
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz count, page_flags flags) {
        return detail::map_pages(*this, virt, phys, count, flags);
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (_root == 0 || htab_bits == 0) {
            last_hash_status = 0xffff0001;

            return false;
        }

        if (((virt | phys) & (astia::mm::page_size - 1)) != 0) {
            last_hash_status = 0xffff0002;

            return false;
        }

        interrupt_spinlock_guard guard(global_lock);

        root_table& root = *root_of(*this);

        segment* value = add_segment(root, virt & segment_mask);

        if (value == nullptr) {
            last_hash_status = 0xffff0003;

            return false;
        }

        if (!install_slb_entry(root, *value)) {
            last_hash_status = 0xffff0004;

            return false;
        }

        return enter_hpte(root, *value, virt, phys, flags);
    }

    bool page_map::map_large_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        if ((virt & 0x1fffff) != 0 || (phys & 0x1fffff) != 0)
            return false;

        // The stage inserts 4 KiB HPTEs; a 2 MiB request is 512 of them.
        for (u64 offset = 0; offset < 0x200000; offset += astia::mm::page_size) {
            if (!map_base_page(virt + offset, phys + offset, flags))
                return false;
        }

        return true;
    }

    bool page_map::unmap(vaddr_t virt) {
        if (_root == 0 || htab_bits == 0 || (virt & (astia::mm::page_size - 1)) != 0)
            return false;

        interrupt_spinlock_guard guard(global_lock);

        u64 hpte_v     = 0;
        u64 hpte_r     = 0;
        u64 hpte_index = 0;

        if (!find_hpte(*root_of(*this), virt, hpte_v, hpte_r, &hpte_index))
            return false;

        // PAPR H_REMOVE: R4 = flags (0), R5 = HPTE index.
        const u64 status = ppc64::hypercall(h_remove, 0, hpte_index, 0, 0);
        if (status != h_success)
            last_hash_status = status;
        else
            forget_hpte(*root_of(*this), hpte_index);

        return status == h_success;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        if (_root == 0 || htab_bits == 0 || (virt & (astia::mm::page_size - 1)) != 0)
            return false;

        interrupt_spinlock_guard guard(global_lock);

        u64 hpte_v     = 0;
        u64 hpte_r     = 0;
        u64 hpte_index = 0;

        if (!find_hpte(*root_of(*this), virt, hpte_v, hpte_r, &hpte_index))
            return false;

        // Keep the RPN, M and the referenced/changed bits; replace only the
        // protection fields (WIMG, N and PP).
        const u64 new_r = (hpte_r & ~(hpte_r_wimg | hpte_r_n | hpte_r_pp)) |
                          (hpte_r_for(0, flags) & (hpte_r_wimg | hpte_r_n | hpte_r_pp));

        // PAPR H_PROTECT: R4 carries the new protection bits (its layout
        // mirrors the HPTE R word at documented positions), R5 = HPTE index.
        const u64 status =
            ppc64::hypercall(h_protect, protect_flags_for(new_r), hpte_index, 0, 0);

        if (status != h_success)
            last_hash_status = status;

        return status == h_success;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        if (_root == 0)
            return invalid;

        bool found = false;

        u64 hpte_v = 0;
        u64 hpte_r = 0;

        {
            interrupt_spinlock_guard guard(global_lock);

            found = find_hpte(*root_of(*this), virt, hpte_v, hpte_r);
        }

        if (found)
            return (hpte_r & hpte_r_rpn_mask) | (virt & (astia::mm::page_size - 1));

        // The parent lock must be taken without holding ours: global_lock is
        // shared and not recursive.
        if (_parent != nullptr)
            return _parent->translate(virt);

        return invalid;
    }

    bool page_map::writable(vaddr_t virt) const {
        const paddr_t physical = translate(virt);
        if (physical == invalid)
            return false;

        interrupt_spinlock_guard guard(global_lock);

        u64 hpte_v = 0;
        u64 hpte_r = 0;

        if (!find_hpte(*root_of(*this), virt, hpte_v, hpte_r))
            return false;

        const u64 pp = hpte_r & hpte_r_pp;

        return pp == 0 || pp == 2;
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        const paddr_t physical = translate(virt);
        if (physical == invalid)
            return false;

        interrupt_spinlock_guard guard(global_lock);

        u64 hpte_v = 0;
        u64 hpte_r = 0;

        if (!find_hpte(*root_of(*this), virt, hpte_v, hpte_r))
            return false;

        const u64 pp = hpte_r & hpte_r_pp;

        return pp == 1 || pp == 2 || pp == 3;
    }

    bool page_map::executable(vaddr_t virt) const {
        const paddr_t physical = translate(virt);
        if (physical == invalid)
            return false;

        interrupt_spinlock_guard guard(global_lock);

        u64 hpte_v = 0;
        u64 hpte_r = 0;

        if (!find_hpte(*root_of(*this), virt, hpte_v, hpte_r))
            return false;

        return (hpte_r & hpte_r_n) == 0;
    }

    namespace {
        /// Activate one root table.  The caller holds global_lock.
        void activate_root_locked(root_table& root) {
            active_root() = &root;

            if (!root.kernel)
                clear_user_slb_entries();

            root_table* kernel_root = nullptr;

            if (!root.kernel && kernel_map_storage.valid())
                kernel_root = root_of(kernel_map_storage);

            if (kernel_root != nullptr && kernel_root != &root) {
                // The kernel root owns the kernel half.  Install its segments at
                // the kernel's low SLB indices: a segment added after this root
                // was created must still be reachable, and no ESID may have two
                // SLB entries.
                for (u32 index = 0; index < kernel_root->count; ++index) {
                    segment& kernel_value = kernel_root->segments[index];

                    if (!kernel_value.used)
                        continue;

                    // The kernel slot belongs to the kernel root: install its
                    // segment even when this root carries a local copy of the
                    // ESID, so the kernel half is never shadowed by a child.
                    install_kernel_slb_at(kernel_value, slb_index_base + index);
                }
            }

            for (u32 index = 0; index < root.count; ++index) {
                segment& value = root.segments[index];

                if (!value.used)
                    continue;

                if (kernel_root != nullptr && kernel_root != &root &&
                    find_segment(*kernel_root, value.esid) != nullptr)
                    continue;

                if (!install_slb_entry(root, value)) {
                    // The segment stays unreachable in this address space; record
                    // it while the failure is still attributable.
                    last_hash_status = 0xffff0005;
                }
            }

            asm volatile("isync" : : : "memory");
        }
    } // namespace

    void page_map::activate() const {
        if (_root == 0)
            return;

        interrupt_spinlock_guard guard(global_lock);

        activate_root_locked(*root_of(*this));
    }

    void page_map::invalidate(vaddr_t virt) {
        // tlbiel matches the entry for this exact effective address (the
        // page, with RIC selecting the size), so the page offset must be
        // kept: masking to the segment base would only evict the page at the
        // segment base and leave the unmapped page cached.
        const u64 address = virt & ~static_cast<u64>(astia::mm::page_mask);

        last_invalidate_ea = address;

        // The pseries hypervisor runs the guest hash MMU with LPCR[GTSE]=0
        // (PAPR: "Hash options ... GTSE == no"), which makes a global tlbie
        // hypervisor-privileged: it raises a program interrupt at the tlbie.
        // tlbiel is the local form the guest is allowed to use, and this
        // port runs the OS on one CPU; a future SMP shootdown has to IPI the
        // other CPUs for their local invalidations.
        asm volatile("tlbiel %0" : : "r"(address) : "memory");
        asm volatile("eieio" : : : "memory");
        // No tlbsync: it is the hypervisor-level completion for a global
        // tlbie, and this guest is not allowed to execute it either.
        asm volatile("sync" : : : "memory");
    }

    page_map* kernel_page_map() {
        return &kernel_map_storage;
    }

    namespace ppc64 {
        u32 active_root_index() {
            root_table* root = active_root();
            if (root == nullptr)
                return invalid_root_index;

            return static_cast<u32>(root - roots);
        }

        bool ensure_user_segment(u64 ea) {
            // Only the lower-half user window may grow on demand: anything
            // else is a kernel address the user is not allowed to reach.
            if (ea < user_layout_policy::image_base ||
                ea >= user_layout_policy::address_limit)
                return false;

            interrupt_spinlock_guard guard(global_lock);

            root_table* root = active_root();

            if (root == nullptr || root->kernel)
                return false;

            segment* value = add_segment(*root, ea & segment_mask);
            if (value == nullptr)
                return false;

            return install_slb_entry(*root, *value);
        }

        void reactivate_root(u32 index) {
            if (index == invalid_root_index || index >= max_roots)
                return;

            interrupt_spinlock_guard guard(global_lock);

            root_table& root = roots[index];

            if (!root.used)
                return;

            activate_root_locked(root);
        }

        namespace {
            bool direct_usable_contains(u64 physical) {
                for (usz index = 0; index < direct_usable_count; ++index) {
                    if (physical >= direct_usable[index].base &&
                        physical < direct_usable[index].end)
                        return true;
                }

                return false;
            }

            /// Load the direct-map segment into this CPU's SLB when it is not
            /// already there.  Kernel segments use the Kp key, like every
            /// other segment the kernel root owns.
            void ensure_direct_slb(const direct_segment& value) {
                u64 esid_value = 0;
                u64 vsid_value = 0;

                asm volatile("slbmfee %0, %1" : "=r"(esid_value) : "r"(value.slb_index));
                asm volatile("slbmfev %0, %1" : "=r"(vsid_value) : "r"(value.slb_index));

                if ((esid_value & 0x08000000) != 0 &&
                    (esid_value & segment_mask) == (value.esid & segment_mask) &&
                    (vsid_value >> 12) == value.vsid)
                    return;

                const u64 vsid_data = (value.vsid << 12) | 0x400;
                const u64 esid_data =
                    (value.esid & segment_mask) | 0x08000000 | value.slb_index;

                asm volatile("slbmte %0, %1"
                             :
                             : "r"(vsid_data), "r"(esid_data)
                             : "memory");
                asm volatile("isync" : : : "memory");
            }

            bool direct_page_mapped(u64 physical) {
                const usz index =
                    static_cast<usz>((physical / astia::mm::page_size) / 64);
                const u64 mask = u64{1} << ((physical / astia::mm::page_size) % 64);

                return (atomic_ref<u64>(direct_bits[index]).load(memory_order::acquire) &
                        mask) != 0;
            }

            void publish_direct_page(u64 physical) {
                const usz index =
                    static_cast<usz>((physical / astia::mm::page_size) / 64);
                const u64 mask = u64{1} << ((physical / astia::mm::page_size) % 64);

                atomic_ref<u64>(direct_bits[index]).fetch_or(mask, memory_order::release);
            }

            /// Enter the hash mapping for one page.  Caller holds direct_lock.
            /// `require_usable` rejects pages outside the published usable
            /// spans; loader-owned RAM (initrd, modules) is mapped with it
            /// clear because the firmware may describe it as reserved.
            bool map_direct_page(u64 physical, bool require_usable) {
                if (physical >= direct_covered)
                    return false;

                if (require_usable && !direct_usable_contains(physical))
                    return false;

                const usz index = static_cast<usz>(physical / segment_size);
                if (index >= direct_segment_count)
                    return false;

                root_table& root = *root_of(kernel_map_storage);

                segment* registered = find_segment(root, direct_segments[index].esid);

                if (registered == nullptr)
                    return false;

                ensure_direct_slb(direct_segments[index]);

                if (!enter_hpte(root, *registered, direct_map_base + physical, physical,
                                page_flags::present | page_flags::writable |
                                    page_flags::no_execute))
                    return false;

                publish_direct_page(physical);

                return true;
            }
        } // namespace

        u64 prepare_direct_map(const mm::memory_map& memory, u64 top) {
            if (!kernel_map_storage.valid())
                return 0;

            interrupt_spinlock_guard guard(global_lock);

            root_table& root = *root_of(kernel_map_storage);

            direct_usable_count  = 0;
            direct_segment_count = 0;
            direct_covered       = 0;

            for (const auto& region : memory) {
                if (region.type != mm::memory_type::usable)
                    continue;

                u64 end = 0;

                if (!mm::region_end(region, end))
                    continue;

                if (region.base >= top)
                    continue;

                if (end > top)
                    end = top;

                if (direct_usable_count >= mm::memory_map::max_regions)
                    break;

                direct_usable[direct_usable_count++] = {region.base, end};
            }

            u64 covered = 0;

            // One kernel SLB segment per 256 MiB of physical memory.  The
            // segment budget is shared with the heap window, the paging probe
            // and the PCI MMIO window, so keep headroom for those and cover
            // only what fits; the caller clips the published map to the
            // result.
            constexpr usz reserved_segments = 3;

            for (u64 base = 0; base < top; base += segment_size) {
                if (root.count + reserved_segments >= max_kernel_segments)
                    break;

                const u64 esid = (direct_map_base + base) & segment_mask;

                segment* value = add_segment(root, esid);

                if (value == nullptr)
                    break;

                if (!install_slb_entry(root, *value))
                    break;

                direct_segments[direct_segment_count++] = {
                    esid, value->vsid, slb_index_base + segment_index(root, *value)};

                covered = base + segment_size;
            }

            if (covered > top)
                covered = top;

            direct_covered = covered;

            return covered;
        }

        void* direct_map_access(u64 physical) {
            // The early identity window stays valid for the whole boot: user
            // space starts at 4 GiB and the heap window at 512 MiB, so no
            // later mapping can shadow it.
            if (physical < early_identity_bytes)
                return reinterpret_cast<void*>(static_cast<usz>(physical));

            const u64 page = physical & ~(astia::mm::page_size - 1);

            if (!direct_page_mapped(page)) {
                interrupt_spinlock_guard guard(direct_lock);

                if (!direct_page_mapped(page) && !map_direct_page(page, true)) {
                    // The caller dereferences the result: an unmapped kernel
                    // address would fault unpredictably.  HPTE or segment
                    // exhaustion cannot be recovered from here.
                    astia::log::print(astia::log::level::panic,
                                      "ppc64: direct-map page unavailable phys=%llx",
                                      static_cast<unsigned long long>(physical));
                    platform::debug_exit(0x4d4d);
                }
            }

            return reinterpret_cast<void*>(static_cast<usz>(direct_map_base + physical));
        }

        bool direct_map_map_range(u64 physical, usz count) {
            if (count == 0)
                return true;

            const u64 first = physical & ~(astia::mm::page_size - 1);
            const u64 end   = physical + count * astia::mm::page_size;

            bool pending = false;

            for (u64 page = first; page < end; page += astia::mm::page_size) {
                if (page >= early_identity_bytes && !direct_page_mapped(page)) {
                    pending = true;

                    break;
                }
            }

            if (!pending)
                return true;

            interrupt_spinlock_guard guard(direct_lock);

            for (u64 page = first; page < end; page += astia::mm::page_size) {
                if (page < early_identity_bytes || direct_page_mapped(page))
                    continue;

                if (!map_direct_page(page, true))
                    return false;
            }

            return true;
        }

        bool direct_map_map_boot_range(u64 physical, u64 size) {
            if (size == 0)
                return true;

            const u64 first = physical & ~(astia::mm::page_size - 1);
            const u64 end   = (physical + size + astia::mm::page_size - 1) &
                              ~(astia::mm::page_size - 1);

            interrupt_spinlock_guard guard(direct_lock);

            for (u64 page = first; page < end; page += astia::mm::page_size) {
                if (page < early_identity_bytes || direct_page_mapped(page))
                    continue;

                if (!map_direct_page(page, false))
                    return false;
            }

            return true;
        }

        u64 direct_map_physical(const void* address) {
            const u64 value = reinterpret_cast<u64>(address);
            if (value >= direct_map_base)
                return value - direct_map_base;

            // Only the early identity window aliases physical memory below
            // the direct map.  Anything else (heap, kernel stacks, MMIO) is
            // not a frame address and must not be mistaken for one.
            return value < early_identity_bytes ? value : ~u64{0};
        }

        bool direct_map_contains_range(u64 physical, u64 size) {
            u64 end = 0;

            if (size == 0)
                return true;

            if (!mm::range_end(physical, size, end) || physical >= direct_covered ||
                end > direct_covered)
                return false;

            for (u64 page = physical & ~static_cast<u64>(astia::mm::page_mask);
                 page < end; page += astia::mm::page_size) {
                if (!direct_page_mapped(page))
                    return false;
            }

            return true;
        }
    } // namespace ppc64

    bool direct_map_contains(u64 physical, u64 size) {
        return ppc64::direct_map_contains_range(physical, size);
    }
} // namespace astia::arch
