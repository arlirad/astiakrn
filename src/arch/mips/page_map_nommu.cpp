#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "cpu.hpp"
#include "page_table.hpp"

// page_map for Allegrex, which has no TLB.
//
// Kernel addresses are the fixed KSEG0/KSEG1 windows, as on Malta. User
// addresses can't be translated, so every process is linked into the same
// window of physical RAM, [window_base, window_end), where a user virtual
// address is its own physical address. Each map keeps the usual software page
// table pointing at its own frames; the window holds whichever copy of a page
// was last made resident ("swap window"):
//
//   - activate() copies the incoming map's pages into the window, writing
//     back the previous owner's copy of each page it takes over;
//   - map_4k() on the active map makes the page resident right away, because
//     generic code (the ELF loader, exec's stack setup) writes through user
//     virtual addresses while the map is active;
//   - translate() returns the window address for resident pages, so kernel
//     copies through the direct map see the live bytes.
//
// Two maps can't share a writable frame: on write-back, one would overwrite
// the other's bytes. MAP_SHARED between processes and copy-on-write fork
// don't work with this scheme.
//
// Pages backed by kernel memory (the image, or the heap, where the AIO rings
// live inside ring_slot objects) are never owned. The kernel keeps writing them
// through KSEG0 while the process holds its window copy, so the two are
// synced at the user/kernel boundary instead: user_entry() copies the window
// into the kernel page when an exception arrives from user mode, user_exit()
// copies it back before the eret. With one CPU, the window copy is current
// while the process runs and the kernel copy while the kernel does.
namespace astia::arch {
    namespace {
        using namespace astia::arch::mips;

        constexpr u64 kseg0_start = 0x80000000ull;
        constexpr u64 kseg1_start = 0xa0000000ull;
        constexpr u64 kseg_window = 0x20000000ull;
        constexpr u64 direct_mask = kseg_window - 1;

        constexpr u64 window_base  = 0x08800000ull;
        constexpr u64 window_end   = 0x0a000000ull;
        constexpr u64 window_pages = (window_end - window_base) / mips::page_size;

        constexpr usz max_maps         = 32;
        constexpr usz max_kernel_pages = 16;

        struct kernel_page {
            u64 address  = 0;
            u64 physical = 0;
        };

        struct map_entry {
            page_table  table{};
            map_entry*  parent      = nullptr;
            u64         root_frame  = 0;
            u32         root_frames = 0;
            bool        used        = false;
            kernel_page kernel_pages[max_kernel_pages]{};
            usz         kernel_page_count = 0;
        };

        map_entry  map_entries[max_maps];
        map_entry* window_owner[window_pages]{};
        // Backing frame of each resident window page, for live_physical().
        u64        window_frame[window_pages]{};
        map_entry* active_entry = nullptr;
        // Set when map_4k wrote the window directly; the next activate()
        // flushes the icache even if it copies nothing.
        bool icache_stale = false;

        bool direct_mapped(u64 address) {
            return address >= kseg0_start && address < kseg1_start + kseg_window;
        }

        u64 direct_physical(u64 address) {
            return address & direct_mask;
        }

        bool user_window(u64 address) {
            return address >= window_base && address < window_end;
        }

        usz window_index(u64 address) {
            return static_cast<usz>((address - window_base) >> mips::page_shift);
        }

        void* kseg0(u64 physical) {
            return reinterpret_cast<void*>(static_cast<usz>(kseg0_start + physical));
        }

        void copy_page(u64 to_physical, u64 from_physical) {
            __builtin_memcpy(kseg0(to_physical), kseg0(from_physical), mips::page_size);
        }

        /// Drop every compiled/cached instruction. jpcsp only reacts to
        /// `cache 0x01` at address 0 (the first line of the firmware's
        /// sceKernelIcacheInvalidateAll loop); hardware needs the whole loop.
        void icache_invalidate_all() {
            for (u32 line = 0; line < 0x4000; line += 64) {
                __asm__ volatile(".set push\n\t.set mips3\n\tcache 0x01, 0(%0)\n\t"
                                 "cache 0x03, 0(%0)\n\t.set pop"
                                 :
                                 : "r"(line)
                                 : "memory");
            }
        }

        /// Kernel image/initrd (below the window) or kernel heap: memory
        /// the kernel keeps using through KSEG0 after mapping it to a user.
        bool kernel_backed(u64 physical) {
            return physical < window_base || astia::mm::heap::contains(kseg0(physical));
        }

        /// The map's own frame for a window page. Kernel-backed pages don't
        /// count: they aren't paged through the window.
        bool frame_of(map_entry& entry, u64 address, u64& physical) {
            u64 flags = 0;

            return entry.table.translate(address & ~(mips::page_size - 1), physical,
                                         flags) &&
                   !kernel_backed(physical);
        }

        void forget_kernel_page(map_entry& entry, u64 address) {
            for (usz index = 0; index < entry.kernel_page_count; ++index) {
                if (entry.kernel_pages[index].address != address)
                    continue;

                entry.kernel_pages[index] = entry.kernel_pages[--entry.kernel_page_count];

                return;
            }
        }

        bool note_kernel_page(map_entry& entry, u64 address, u64 physical) {
            forget_kernel_page(entry, address);

            if (entry.kernel_page_count == max_kernel_pages)
                return false;

            entry.kernel_pages[entry.kernel_page_count++] = {address, physical};

            return true;
        }

        void copy_kernel_pages_in(map_entry& entry) {
            for (usz index = 0; index < entry.kernel_page_count; ++index) {
                copy_page(entry.kernel_pages[index].address,
                          entry.kernel_pages[index].physical);
            }
        }

        /// Copy the owner's window page back to its frame and forget it.
        void evict(usz index) {
            map_entry* owner = window_owner[index];

            if (owner == nullptr)
                return;

            const u64 address = window_base + static_cast<u64>(index) * mips::page_size;

            u64 frame = 0;

            if (frame_of(*owner, address, frame) && frame != address)
                copy_page(frame, address);

            window_owner[index] = nullptr;
            window_frame[index] = 0;
        }

        /// Make entry's copy of the page at `address` resident. False if the
        /// map has no frame there.
        bool make_resident(map_entry& entry, u64 address) {
            const usz index = window_index(address);

            if (window_owner[index] == &entry)
                return true;

            u64 frame = 0;

            if (!frame_of(entry, address, frame))
                return false;

            evict(index);

            if (frame != address)
                copy_page(address, frame);

            window_owner[index] = &entry;
            window_frame[index] = frame;

            return true;
        }

        map_entry* entry_of(paddr_t root) {
            for (map_entry& entry : map_entries) {
                if (entry.used && entry.table.root() == root)
                    return &entry;
            }

            return nullptr;
        }

        map_entry* free_entry() {
            for (map_entry& entry : map_entries) {
                if (!entry.used) {
                    entry      = map_entry{};
                    entry.used = true;

                    return &entry;
                }
            }

            return nullptr;
        }

        u64 allocate_frame(void* context, u32 pages) {
            if (!astia::mm::kernel_frames().initialized())
                return 0;

            auto* entry = static_cast<map_entry*>(context);

            const u64 frames =
                astia::mm::kernel_frames().alloc(pages, astia::mm::frame_flags::zeroed);

            if (frames == astia::mm::allocator::invalid_frame)
                return 0;

            if (entry != nullptr && entry->root_frames == 0 &&
                pages == mips::root_pages) {
                entry->root_frame  = frames;
                entry->root_frames = pages;
            }

            return frames;
        }

        void release_frame(void* context, u64 physical, u32 pages) {
            if (physical == 0 || !astia::mm::kernel_frames().initialized())
                return;

            auto* entry = static_cast<map_entry*>(context);

            if (entry != nullptr && entry->root_frame == physical) {
                entry->root_frame  = 0;
                entry->root_frames = 0;
            }

            astia::mm::kernel_frames().release(physical, pages);
        }

        u64 to_pte_flags(page_flags flags) {
            u64 value = 0;

            if (has_flag(flags, page_flags::present))
                value |= pte_present;

            if (has_flag(flags, page_flags::writable))
                value |= pte_writable;

            if (has_flag(flags, page_flags::user))
                value |= pte_user;

            if (has_flag(flags, page_flags::device))
                value |= pte_device;

            if (has_flag(flags, page_flags::no_execute))
                value |= pte_no_execute;

            return value;
        }

        void release_root(map_entry& entry) {
            // The map is going away: its window copies are garbage now.
            for (usz index = 0; index < window_pages; ++index) {
                if (window_owner[index] == &entry) {
                    window_owner[index] = nullptr;
                    window_frame[index] = 0;
                }
            }

            if (active_entry == &entry)
                active_entry = nullptr;

            if (entry.root_frames != 0)
                release_frame(&entry, entry.root_frame, entry.root_frames);
            else
                release_frame(nullptr, entry.table.root(), 1);

            entry = map_entry{};
        }
    } // namespace

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent) {
        other._root   = 0;
        other._parent = nullptr;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this != &other) {
            if (valid()) {
                if (map_entry* entry = entry_of(_root))
                    release_root(*entry);
            }

            _root         = other._root;
            _parent       = other._parent;
            other._root   = 0;
            other._parent = nullptr;
        }

        return *this;
    }

    page_map::~page_map() {
        if (valid()) {
            if (map_entry* entry = entry_of(_root))
                release_root(*entry);
        }
    }

    page_map page_map::create(const page_map* parent) {
        map_entry* entry = free_entry();
        if (entry == nullptr)
            return page_map{};

        if (!entry->table.create(page_allocator{entry, allocate_frame, release_frame})) {
            entry->used = false;

            return page_map{};
        }

        entry->parent = parent != nullptr ? entry_of(parent->root()) : nullptr;

        return page_map(entry->table.root(), parent);
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz count, page_flags flags) {
        return detail::map_pages(*this, virt, phys, count, flags);
    }

    bool page_map::map_4k(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (direct_mapped(virt))
            return phys == direct_physical(virt);

        map_entry* entry = entry_of(_root);
        if (entry == nullptr)
            return false;

        u64        previous_physical = 0;
        u64        previous_flags    = 0;
        const bool replacing =
            entry->table.translate(virt, previous_physical, previous_flags);

        const bool window     = user_window(virt);
        const bool same_frame = replacing && previous_physical == phys;

        // A new frame replaces the page: whatever the window held for this
        // map is stale. A protection change on the same frame keeps it.
        if (window && !same_frame && window_owner[window_index(virt)] == entry) {
            window_owner[window_index(virt)] = nullptr;
            window_frame[window_index(virt)] = 0;
        }

        if (window && kernel_backed(phys)) {
            // Nobody else may keep a copy of this window page now.
            evict(window_index(virt));

            if (!note_kernel_page(*entry, virt, phys))
                return false;
        }
        else if (window) {
            forget_kernel_page(*entry, virt);
        }

        if (!entry->table.map_4k(virt, phys, to_pte_flags(flags))) {
            astia::log::context<"arch">::child<"mips">::error(
                "map_4k failed virt=%llx phys=%llx",
                static_cast<unsigned long long>(virt),
                static_cast<unsigned long long>(phys));

            return false;
        }

        if (window && entry == active_entry) {
            if (kernel_backed(phys))
                copy_page(virt, phys);
            else
                (void) make_resident(*entry, virt);

            icache_stale = true;
        }

        return true;
    }

    bool page_map::map_2m(vaddr_t virt, paddr_t phys, page_flags flags) {
        if (direct_mapped(virt))
            return phys == direct_physical(virt);

        // User pages go through map_4k so each one gets window bookkeeping.
        if (user_window(virt))
            return false;

        map_entry* entry = entry_of(_root);
        if (entry == nullptr)
            return false;

        return entry->table.map_2m(virt, phys, to_pte_flags(flags));
    }

    bool page_map::unmap(vaddr_t virt) {
        if (direct_mapped(virt))
            return false;

        map_entry* entry = entry_of(_root);
        if (entry == nullptr)
            return false;

        // Write the live bytes back first: a caller may still read the frame
        // (file write-back, a region copy) after unmapping it.
        if (user_window(virt) && window_owner[window_index(virt)] == entry)
            evict(window_index(virt));

        if (user_window(virt))
            forget_kernel_page(*entry, virt);

        return entry->table.unmap(virt);
    }

    bool page_map::protect_4k(vaddr_t virt, page_flags flags) {
        map_entry* entry = entry_of(_root);
        if (entry == nullptr)
            return false;

        return entry->table.protect(virt, to_pte_flags(flags));
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        if (direct_mapped(virt))
            return direct_physical(virt);

        if (map_entry* entry = entry_of(_root)) {
            if (user_window(virt) && window_owner[window_index(virt)] == entry)
                return virt;

            u64 physical = 0;
            u64 flags    = 0;

            if (entry->table.translate(virt, physical, flags))
                return physical;
        }

        if (_parent != nullptr)
            return _parent->translate(virt);

        return invalid;
    }

    bool page_map::writable(vaddr_t virt) const {
        if (direct_mapped(virt))
            return true;

        if (map_entry* entry = entry_of(_root)) {
            u64 physical = 0;
            u64 flags    = 0;

            if (entry->table.translate(virt, physical, flags))
                return (flags & pte_writable) != 0;
        }

        return _parent != nullptr && _parent->writable(virt);
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        if (direct_mapped(virt))
            return false;

        if (map_entry* entry = entry_of(_root)) {
            u64 physical = 0;
            u64 flags    = 0;

            if (entry->table.translate(virt, physical, flags))
                return (flags & pte_user) != 0;
        }

        return _parent != nullptr && _parent->user_accessible(virt);
    }

    bool page_map::executable(vaddr_t virt) const {
        if (direct_mapped(virt))
            return true;

        if (map_entry* entry = entry_of(_root)) {
            u64 physical = 0;
            u64 flags    = 0;

            if (entry->table.translate(virt, physical, flags))
                return (flags & pte_device) == 0;
        }

        return _parent != nullptr && _parent->executable(virt);
    }

    void page_map::activate() const {
        map_entry* entry = entry_of(_root);

        if (entry == active_entry)
            return;

        const u32 state = mips::cpu::irq_save();

        active_entry = entry;

        bool copied = false;

        if (entry != nullptr) {
            for (usz index = 0; index < window_pages; ++index) {
                if (window_owner[index] == entry)
                    continue;

                const u64 address =
                    window_base + static_cast<u64>(index) * mips::page_size;

                u64 frame = 0;

                if (!frame_of(*entry, address, frame))
                    continue;

                (void) make_resident(*entry, address);

                copied = true;
            }

            copy_kernel_pages_in(*entry);
        }

        if (copied || icache_stale) {
            icache_invalidate_all();

            icache_stale = false;
        }

        mips::cpu::irq_restore(state);
    }

    void page_map::invalidate(vaddr_t) {}

    page_map* kernel_page_map() {
        static page_map map{};

        if (!map.valid() && astia::mm::kernel_frames().initialized()) {
            page_map created = page_map::create();

            if (created.valid())
                map = static_cast<page_map&&>(created);
        }

        return &map;
    }
} // namespace astia::arch

namespace astia::arch::mips {
    void nommu_user_entry() {
        if (active_entry == nullptr)
            return;

        for (usz index = 0; index < active_entry->kernel_page_count; ++index) {
            copy_page(active_entry->kernel_pages[index].physical,
                      active_entry->kernel_pages[index].address);
        }
    }

    u64 nommu_live_physical(u64 physical) {
        const u64 frame  = physical & ~(mips::page_size - 1);
        const u64 offset = physical - frame;

        for (usz index = 0; index < window_pages; ++index) {
            if (window_owner[index] != nullptr && window_frame[index] == frame)
                return window_base + static_cast<u64>(index) * mips::page_size + offset;
        }

        return physical;
    }

    void nommu_user_exit() {
        if (active_entry != nullptr)
            copy_kernel_pages_in(*active_entry);
    }

    /// No TLB, so nothing is ever refilled.
    bool handle_tlb_refill(u32) {
        return false;
    }

    /// Make freshly written user code visible to instruction fetch (exec and
    /// module load write text through data accesses).
    void sync_user_icache() {
        icache_invalidate_all();
    }
} // namespace astia::arch::mips
