#pragma once

#include <astia/arch/cpu.hpp>
#include <astia/arch/page_flags.hpp>
#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>

namespace astia::arch {
    namespace detail {
        template <typename Map>
        bool map_pages(Map& map, vaddr_t virt, paddr_t phys, usz count,
                       page_flags flags);
    } // namespace detail

    /// One address space: one root table, one arch "load this" value.
    ///
    /// The *declaration* is the arch abstraction: layout, flags and semantics
    /// are neutral here, and every method is implemented by the selected
    /// architecture in src/arch/<arch>/page_map.cpp (only one arch is linked
    /// into a given build).
    ///
    /// A map may carry a `parent`, normally the kernel's own map:
    ///   - create(parent) copies the parent's kernel-half top-level entries
    ///     into the new root, so the hardware walk of a child (process)
    ///     address space sees the kernel mappings — including page tables
    ///     the kernel allocates later, because the entries are shared, not
    ///     duplicated;
    ///   - translate() falls back to the parent for the kernel half when this
    ///     map has no entry at all for an address (e.g. the kernel filled in
    ///     a slot after the child was created). User mappings are never
    ///     inherited from the parent.
    /// map/unmap only ever touch *this* map's tables — kernel
    /// mappings are made on the kernel map, not on a process map.
    ///
    /// The one top-level entry that is never shared is the arch's recursive
    /// slot (x86_64: 510, arch::recursive_base): create() points it at the
    /// new map's *own* root, giving every map a recursive window onto its
    /// own page tables — so the active map's tables can be reached by
    /// arithmetic on virtual addresses, without any 1:1 identity mapping.
    ///
    /// Intermediate tables come from the kernel frame allocator on demand and
    /// are written through the identity window, so the active map must keep
    /// low physical memory identity-mapped (the kernel map does; see the arch
    /// paging init step). Unmapping the last leaf below a table returns the
    /// now-empty table frames to the allocator, except where the architecture
    /// still shares that table with a parent or child map.
    class page_map {
        public:
        static constexpr paddr_t invalid = ~paddr_t{0};

        /// Empty (invalid) map; a placeholder for create()/assignment.
        page_map() = default;
        ~page_map();

        /// Allocate a fresh, zeroed root table. Check valid() before use.
        /// With `parent`, the child also starts out seeing the parent's
        /// kernel half.
        static page_map create(const page_map* parent = nullptr);

        page_map(const page_map&)            = delete;
        page_map& operator=(const page_map&) = delete;
        page_map(page_map&& other) noexcept;
        page_map& operator=(page_map&& other) noexcept;

        bool valid() const {
            return _root != 0;
        }

        /// Physical address of the root table (what the arch loads).
        paddr_t root() const {
            return _root;
        }

        /// Arch address-space identifier (ppc32 PID).  Zero is the kernel's
        /// own map; user address spaces get a nonzero id.
        u32 address_space_id() const {
            return _pid;
        }

        /// The parent this map was created with, or nullptr.
        const page_map* parent() const {
            return _parent;
        }

        /// Map count base pages (`mm::page_size` bytes each). `large` asks the
        /// backend to use larger leaf mappings where its hardware and the
        /// range alignment permit it.
        bool map(vaddr_t virt, paddr_t phys, usz count, page_flags flags);

        /// Remove the mapping covering `virt` from *this* map: a 4 KiB page,
        /// or a whole 2 MiB/1 GiB block when `virt` is block-aligned.  A page
        /// inside a block splits the block first.  The parent's mappings are
        /// never touched.
        bool unmap(vaddr_t virt);

        /// Rewrite permissions on count base pages.
        bool protect(vaddr_t virt, usz count, page_flags flags) {
            if (count == 0 ||
                count - 1 > (~u64{0} - virt) / mm::page_size)
                return false;

            for (usz offset = 0; offset < count; ++offset) {
                if (!protect_page(virt + static_cast<u64>(offset) * mm::page_size, flags))
                    return false;
            }

            return true;
        }

        /// Outcome of install_leaf().
        enum class leaf_install : u8 {
            installed,
            already_present,
            no_table,
            bad_address,
        };

        /// Build every intermediate table for [base, base + pages * frame) so
        /// a later install_leaf() only touches a leaf entry.  The tables are
        /// pinned: unmap() refuses addresses inside the window and the map's
        /// destructor still releases them with everything else.  One window
        /// per map; it may grow from its base, and the new end is published
        /// only after the tables behind it exist.  Thread context only (it
        /// allocates tables and may publish kernel-half slots).
        bool prepare_window(vaddr_t base, usz pages);

        /// Install a leaf mapping inside a prepared window with a single
        /// atomic compare-exchange on the PTE.  Never allocates a table and
        /// never needs a TLB shootdown (the entry was not present), so it is
        /// safe from interrupt context.  `no_table` means the hierarchy or
        /// the window is missing; `already_present` means someone else owns
        /// the entry and the caller should free the frame it brought.
        leaf_install install_leaf(vaddr_t virt, paddr_t phys, page_flags flags);

        /// Virtual to physical, or invalid. Consults the parent when this
        /// map has no entry of its own.
        paddr_t translate(vaddr_t virt) const;
        bool    writable(vaddr_t virt) const;
        bool    user_accessible(vaddr_t virt) const;
        bool    executable(vaddr_t virt) const;

        /// Install this page map (arch equivalent: load the root register).
        void activate() const;

#if defined(__x86_64__)
        /// Lock and activate this map for a batch of direct recursive-window
        /// edits. The guard covers this map's private/user-half tables, whose
        /// mutations use _lock. The caller must keep the page_map object alive
        /// while the guard is alive; the previous root is restored on exit.
        class edit_guard {
            public:
            explicit edit_guard(page_map& map);
            ~edit_guard();

            edit_guard(const edit_guard&)            = delete;
            edit_guard& operator=(const edit_guard&) = delete;

            bool valid() const {
                return _map != nullptr;
            }

            private:
            page_map*       _map           = nullptr;
            paddr_t         _previous_root = 0;
            core::spinlock* _lock          = nullptr;
            interrupt_guard _gate;
        };

        edit_guard edit();
#endif

        /// Invalidate any TLB entry for `virt`.
        static void invalidate(vaddr_t virt);

        private:
        explicit page_map(paddr_t root, const page_map* parent)
            : _root(root), _parent(parent) {}

        void unlink_from_parent();
        void migrate_registry(page_map& source);
        void publish_kernel_entry(usz slot, u64 entry);
        void publish_kernel_entry_locked(usz slot, u64 entry);
        bool slot_is_shared(usz slot) const;
        template <typename Map>
        friend bool detail::map_pages(Map&, vaddr_t, paddr_t, usz, page_flags);
        bool map_base_page(vaddr_t virt, paddr_t phys, page_flags flags);
        bool map_large_page(vaddr_t virt, paddr_t phys, page_flags flags);
        bool protect_page(vaddr_t virt, page_flags flags);

        /// Serialises this map's own (user-half) tables.  The kernel half is
        /// shared between maps through the parent/child registry, so it keeps
        /// using the global kernel-slot lock instead; the two are never held
        /// together.
        core::spinlock& table_lock(usz slot);

        paddr_t         _root   = 0;
        const page_map* _parent = nullptr;
        /// Best-effort publication view: children used to copy kernel entries
        /// into and to keep the parent chain valid.  The arch ownership
        /// registry is the only safe source for lifetime decisions about
        /// shared tables - never free a table based on this list alone.
        page_map*      _first_child  = nullptr;
        page_map*      _next_sibling = nullptr;
        core::spinlock _lock;
        /// Arch address-space id (ppc32 PID) and software page-table root
        /// (ppc32: physical address of the two-level table).  The table root is
        /// ppc-only state in this shared contract, hence maybe_unused.
        u32                      _pid   = 0;
        [[maybe_unused]] paddr_t _table = 0;

        bool in_window(vaddr_t virt) {
            return virt >= _window_base &&
                   virt < atomic_ref<vaddr_t>(_window_end).load(memory_order::acquire);
        }

        vaddr_t _window_base = 0;
        vaddr_t _window_end  = 0;
    };

    /// The kernel's own address space, installed by the arch paging init
    /// step; nullptr until then. Provided per arch.
    page_map* kernel_page_map();

    /// Reach one physical frame through the architecture's low level scratch
    /// mapping. The returned pointer is valid for the current CPU until the
    /// next physical frame access on that CPU.
    void* physical_frame_access(paddr_t physical);
    void  enable_physical_frame_access();

    /// The kernel's high-half direct map of physical memory (aarch64 TTBR1
    /// window). The boot paging step fills it in and calls
    /// set_kernel_direct_map() with its root; a zero root keeps it disabled.
    /// Provided by arches that need it (aarch64).
    page_map* kernel_direct_map();
    void      set_kernel_direct_map(paddr_t root, u64 base);

#ifdef ASTIA_HOST_TEST
    /// Host-test model of the per-CPU root register. Tests run in user mode
    /// where CR3 cannot be read or written, so they select the CPU they act
    /// as and install roots through page_map::activate() instead.
    void    host_page_map_run_on_cpu(u32 cpu);
    paddr_t host_page_map_installed_root();
    void    host_page_map_reset();
#endif

    namespace detail {
        /// Portable fallback for the generic map() entry point. Architectures
        /// with a cheaper range walker may provide their own implementation;
        /// this path preserves the common large-page hint semantics.
        template <typename Map>
        bool map_pages(Map& map, vaddr_t virt, paddr_t phys, usz count,
                       page_flags flags) {
            if (count == 0 || count > (~u64{0} - virt) / mm::page_size ||
                count > (~u64{0} - phys) / mm::page_size)
                return false;

            constexpr usz large_pages = (2ull << 20) / mm::page_size;
            usz           offset      = 0;

            while (offset < count) {
                const vaddr_t current_virt =
                    virt + static_cast<u64>(offset) * mm::page_size;
                const paddr_t current_phys =
                    phys + static_cast<u64>(offset) * mm::page_size;

                if (has_flag(flags, page_flags::large) && count - offset >= large_pages &&
                    (current_virt & ((2ull << 20) - 1)) == 0 &&
                    (current_phys & ((2ull << 20) - 1)) == 0 &&
                    map.map_large_page(current_virt, current_phys, flags)) {
                    offset += large_pages;

                    continue;
                }

                if (!map.map_base_page(current_virt, current_phys, flags))
                    return false;

                ++offset;
            }

            return true;
        }
    } // namespace detail
} // namespace astia::arch
