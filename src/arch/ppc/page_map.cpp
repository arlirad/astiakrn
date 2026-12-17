#include <astia/arch/mmio.hpp>
#include <astia/arch/page_map.hpp>

#include "cpu.hpp"
#include "tlb.hpp"

// ppc32 page_map over the e500 software-managed TLB.
//
// TLB1 is a small fully-associative array of large static windows.  The early
// boot stage already installs the identity RAM window and the CCSR device
// window, so this implementation treats TLB1 as the translation database:
// map_4k/map_2m succeed when the requested translation is already covered by
// an installed window with the same physical backing, promote a single page
// into a large TLB1 window when the mapping permits it, and otherwise install
// a new TLB1 entry (a 4 KiB entry is legal in TLB1).
//
// Dynamic 4 KiB mappings that no TLB1 window can hold are the TLB0 backend's
// job: they will live in a software page table and be installed in TLB0
// lazily from the IVOR13/14 miss path.  TLB1 and TLB0 bookkeeping stay
// separate (tlb.hpp owns TLB1 only), so that backend can be added without
// reworking the windows installed here.  Until then every map shares the
// kernel's windows and there is no PID isolation.
namespace astia::arch {
    namespace {
        page_map kernel_map_storage{};
        paddr_t  next_root = 1;
    } // namespace

    page_map::~page_map() = default;

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent), _first_child(other._first_child),
          _next_sibling(other._next_sibling) {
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

    page_map page_map::create(const page_map* parent) {
        // A TLB-based map has no root table to allocate: the id names the map
        // and the actual translations live in TLB1.  Kernel windows are
        // shared through the parent link.
        const paddr_t root = next_root++;

        return page_map{root, parent};
    }

    bool page_map::map_4k(vaddr_t virt, paddr_t phys, page_flags flags) {
        constexpr u64 page_size = 4096;

        if ((virt & (page_size - 1)) != 0 || (phys & (page_size - 1)) != 0)
            return false;

        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing)) {
            // Already covered: succeed only if the window translates this
            // address to the requested frame.
            return existing.physical + (virt - existing.effective) == phys;
        }

        const bool device = has_flag(flags, page_flags::device);
        const bool user   = has_flag(flags, page_flags::user);
        const bool write  = has_flag(flags, page_flags::writable);
        const bool exec   = !has_flag(flags, page_flags::no_execute);

        // Large-page promotion: a window that translates every address to
        // itself can never alias another owner, so over-mapping it is safe
        // and collapses a page-by-page direct map into a few TLB1 entries.
        // A non-identity request only proves one page, so it never promotes;
        // a user mapping must keep its MAS3 permission bits, which promotion
        // does not carry.
        if (!user && virt == phys) {
            ppc::tlb::mapping promoted{};

            if (ppc::tlb::promote(virt, phys, device, true, promoted))
                return true;
        }

        return ppc::tlb::map({virt, phys, page_size, device, true, user, write, exec});
    }

    bool page_map::map_2m(vaddr_t virt, paddr_t phys, page_flags flags) {
        constexpr u64 block_size  = 2 * 1024 * 1024;
        constexpr u64 window_size = 4 * 1024 * 1024;

        if ((virt & (block_size - 1)) != 0 || (phys & (block_size - 1)) != 0)
            return false;

        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing))
            return existing.physical + (virt - existing.effective) == phys;

        const bool device = has_flag(flags, page_flags::device);
        const bool user   = has_flag(flags, page_flags::user);
        const bool write  = has_flag(flags, page_flags::writable);
        const bool exec   = !has_flag(flags, page_flags::no_execute);

        // TLB1 sizes are powers of four, so a 2 MiB request can only be
        // honoured by a larger aligned window that covers it.
        if (!user && virt == phys) {
            ppc::tlb::mapping promoted{};

            if (ppc::tlb::promote(virt, phys, device, true, promoted))
                return true;
        }

        if ((virt & (window_size - 1)) != 0 || (phys & (window_size - 1)) != 0)
            return false;

        return ppc::tlb::map({virt, phys, window_size, device, true, user, write, exec});
    }

    bool page_map::unmap(vaddr_t virt) {
        ppc::tlb::mapping existing{};

        if (!ppc::tlb::lookup(virt, existing))
            return false;

        // Only an exact window can be removed; a page inside a larger TLB1
        // entry would need splitting, which the TLB0 allocator will provide.
        if (existing.effective != virt)
            return false;

        return ppc::tlb::unmap(virt);
    }

    bool page_map::protect_4k(vaddr_t virt, page_flags flags) {
        ppc::tlb::mapping existing{};

        if (!ppc::tlb::lookup(virt, existing))
            return false;

        const bool user  = has_flag(flags, page_flags::user);
        const bool write = has_flag(flags, page_flags::writable);
        const bool exec  = !has_flag(flags, page_flags::no_execute);

        // Per-page protection is a MAS3 rewrite, which only an exact 4 KiB
        // window can carry; a page inside a larger identity window keeps the
        // window's permissions.
        if (existing.effective == virt && existing.size == 4096)
            return ppc::tlb::reprotect(virt, user, write, exec);

        return !user || existing.user;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing))
            return existing.physical + (virt - existing.effective);

        if (_parent != nullptr)
            return _parent->translate(virt);

        return invalid;
    }

    bool page_map::writable(vaddr_t virt) const {
        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing))
            return !existing.device && (!existing.user || existing.user_write);

        return _parent != nullptr && _parent->writable(virt);
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing))
            return existing.user;

        return _parent != nullptr && _parent->user_accessible(virt);
    }

    bool page_map::executable(vaddr_t virt) const {
        ppc::tlb::mapping existing{};

        if (ppc::tlb::lookup(virt, existing))
            return !existing.device && (!existing.user || existing.user_exec);

        return _parent != nullptr && _parent->executable(virt);
    }

    void page_map::activate() const {
        // Software TLB: the entries are already live.  Synchronize so a
        // mapping made just before activation is visible to the next fetch.
        ppc::tlb::synchronize();
    }

    void page_map::invalidate(vaddr_t virt) {
        (void) virt;

        // No portable invalidate-by-EA on e500v2 without a TLB search; the
        // TLB0 allocator will own that.  isync keeps the caller's subsequent
        // fetches ordered after the call.
        asm volatile("isync" : : : "memory");
    }

    void page_map::unlink_from_parent() {
        if (_parent == nullptr)
            return;

        auto*      parent = const_cast<page_map*>(_parent);
        page_map** link   = &parent->_first_child;

        while (*link != nullptr) {
            if (*link == this) {
                *link = _next_sibling;

                break;
            }

            link = &(*link)->_next_sibling;
        }

        _parent       = nullptr;
        _next_sibling = nullptr;
    }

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

    bool page_map::slot_is_shared(usz) const {
        return false;
    }

    core::spinlock& page_map::table_lock(usz) {
        return _lock;
    }

    page_map* kernel_page_map() {
        static bool initialized = false;
        if (!initialized) {
            kernel_map_storage = page_map::create();
            initialized        = true;
        }

        return &kernel_map_storage;
    }
} // namespace astia::arch
