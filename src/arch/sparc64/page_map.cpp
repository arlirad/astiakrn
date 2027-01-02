// SPARC64 page-map backend.
//
// The UltraSPARC-IIi MMU is software managed: a page map owns a software
// record of its mappings (for translate/protect) and, while it is the active
// map, the corresponding TSB entries.  TLB entries are demand-filled by the
// miss handlers in traps.S; this file only changes the TSB and demaps stale
// TLB entries.
//
// The generic class stores a single paddr_t root, so _root is a 1-based index
// into a static registry of map states (0 is the invalid map).  Parent maps
// are flattened into the child at create time, matching the early-stage
// parent semantics of the other ports.

#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/core/spinlock.hpp>

#include "board.hpp"
#include "mmu.hpp"

namespace astia::arch {
    namespace mmu = astia::arch::sparc64::mmu;

    namespace {
        constexpr u32 map_capacity = 8;
        // The heap maps 32 MiB (4096 8 KiB pages) plus the image and
        // device windows, so the software record needs thousands of entries.
        constexpr u32 entry_capacity = 8192;

        constexpr u64 kernel_load_delta =
            astia::plat::sparc64_sun4u::kernel_virtual_base - 0x400000;

        struct entry {
            vaddr_t    virt  = 0;
            paddr_t    phys  = 0;
            page_flags flags = page_flags::none;
            u64        size  = 0;
        };

        struct map_state {
            bool  used   = false;
            bool  active = false;
            u32   count  = 0;
            entry entries[entry_capacity]{};

            // The entry array is far larger than the early stack: copying a
            // map_state by value would underflow it.  Deleting the copies
            // makes that a compile error instead of a runtime trap.
            map_state()                            = default;
            map_state(const map_state&)            = delete;
            map_state& operator=(const map_state&) = delete;
        };

        map_state states[map_capacity];
        page_map* kernel_map_instance = nullptr;

        // The map registry is touched from process context and from the
        // IRQ-reachable user-fault resolver, so every access takes this with
        // interrupts masked (astiakrn#850).
        core::spinlock state_lock;

        map_state* state_of(paddr_t root) {
            if (root == 0 || root > map_capacity)
                return nullptr;

            return &states[root - 1];
        }

        entry* find_entry(map_state& state, vaddr_t virt) {
            for (u32 index = 0; index < state.count; ++index) {
                entry& candidate = state.entries[index];

                if (virt >= candidate.virt && virt < candidate.virt + candidate.size)
                    return &candidate;
            }

            return nullptr;
        }

        const entry* find_entry(const map_state& state, vaddr_t virt) {
            return find_entry(const_cast<map_state&>(state), virt);
        }

        entry* record_entry(map_state& state, vaddr_t virt) {
            if (entry* existing = find_entry(state, virt)) {
                *existing = entry{virt, 0, page_flags::none, 0};

                return existing;
            }

            if (state.count == entry_capacity)
                return nullptr;

            entry& added = state.entries[state.count++];

            added = entry{virt, 0, page_flags::none, 0};

            return &added;
        }

        bool install(vaddr_t virt, paddr_t phys, page_flags flags) {
            const mmu::page_kind kind = has_flag(flags, page_flags::device)
                                            ? mmu::page_kind::device
                                            : mmu::page_kind::normal;

            return mmu::tsb_add_mapping(virt, phys, kind, kernel_load_delta,
                                        has_flag(flags, page_flags::user));
        }

        page_flags translate_flags(page_flags flags) {
            page_flags result = page_flags::present;

            if (has_flag(flags, page_flags::writable))
                result = result | page_flags::writable;

            if (has_flag(flags, page_flags::user))
                result = result | page_flags::user;

            if (has_flag(flags, page_flags::no_execute))
                result = result | page_flags::no_execute;

            if (has_flag(flags, page_flags::device))
                result = result | page_flags::device;

            return result;
        }
    } // namespace

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent), _first_child(other._first_child),
          _next_sibling(other._next_sibling) {
        other._root         = 0;
        other._parent       = nullptr;
        other._first_child  = nullptr;
        other._next_sibling = nullptr;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        interrupt_spinlock_guard guard(state_lock);

        if (this == &other)
            return *this;

        if (map_state* state = state_of(_root))
            state->used = false;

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
        interrupt_spinlock_guard guard(state_lock);

        if (map_state* state = state_of(_root))
            state->used = false;
    }

    page_map page_map::create(const page_map* parent) {
        interrupt_spinlock_guard guard(state_lock);

        for (u32 index = 0; index < map_capacity; ++index) {
            if (states[index].used)
                continue;

            // Clear field by field: assigning a map_state{} temporary would
            // copy the whole entry array through the stack, which cannot hold
            // it.  count = 0 makes the stale entries unreachable.
            states[index].active = false;
            states[index].count  = 0;
            states[index].used   = true;

            if (parent != nullptr) {
                if (const map_state* source = state_of(parent->_root)) {
                    for (u32 entry_index = 0; entry_index < source->count;
                         ++entry_index) {
                        states[index].entries[entry_index] = source->entries[entry_index];
                    }

                    states[index].count = source->count;
                }
            }

            return page_map{static_cast<paddr_t>(index + 1), parent};
        }

        return page_map{};
    }

    bool page_map::map(vaddr_t virt, paddr_t phys, usz count, page_flags flags) {
        return detail::map_pages(*this, virt, phys, count, flags);
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        map_state*               state = state_of(_root);
        interrupt_spinlock_guard guard(state_lock);

        if (state == nullptr)
            return false;

        // The MMU page is 8 KiB: collapse 4 KiB-granular requests onto it.
        // The offset within the page must agree for both addresses.
        constexpr u64 page_mask = mmu::page_size_8k - 1;

        if ((virt & page_mask) != (phys & page_mask))
            return false;

        virt &= ~page_mask;
        phys &= ~page_mask;

        entry* recorded = record_entry(*state, virt);
        if (recorded == nullptr)
            return false;

        *recorded = entry{virt, phys, translate_flags(flags), mmu::page_size_8k};

        if (!state->active)
            return true;

        return install(virt, phys, flags);
    }

    bool page_map::map_large_page(vaddr_t, paddr_t, page_flags) {
        // SPARC V9 has no 2 MiB page: 8 KiB, 64 KiB, 512 KiB and 4 MiB only.
        return false;
    }

    bool page_map::unmap(vaddr_t virt) {
        map_state*               state = state_of(_root);
        interrupt_spinlock_guard guard(state_lock);

        if (state == nullptr)
            return false;

        for (u32 index = 0; index < state->count; ++index) {
            entry& candidate = state->entries[index];

            if (virt < candidate.virt || virt >= candidate.virt + candidate.size)
                continue;

            candidate = state->entries[--state->count];

            if (state->active)
                mmu::tsb_remove_mapping(virt, kernel_load_delta);

            return true;
        }

        return false;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        map_state*               state = state_of(_root);
        interrupt_spinlock_guard guard(state_lock);

        if (state == nullptr)
            return false;

        entry* existing = find_entry(*state, virt);
        if (existing == nullptr)
            return false;

        existing->flags = translate_flags(flags);

        if (state->active) {
            mmu::tsb_remove_mapping(virt, kernel_load_delta);

            return install(existing->virt, existing->phys, flags);
        }

        return true;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        if (const map_state* state = state_of(_root)) {
            interrupt_spinlock_guard guard(state_lock);

            if (const entry* found = find_entry(*state, virt))
                return found->phys + (virt - found->virt);
        }

        if (_parent != nullptr)
            return _parent->translate(virt);

        return invalid;
    }

    bool page_map::writable(vaddr_t virt) const {
        if (const map_state* state = state_of(_root)) {
            interrupt_spinlock_guard guard(state_lock);

            if (const entry* found = find_entry(*state, virt))
                return has_flag(found->flags, page_flags::writable);
        }

        return _parent != nullptr && _parent->writable(virt);
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        if (const map_state* state = state_of(_root)) {
            interrupt_spinlock_guard guard(state_lock);

            if (const entry* found = find_entry(*state, virt))
                return has_flag(found->flags, page_flags::user);
        }

        return _parent != nullptr && _parent->user_accessible(virt);
    }

    bool page_map::executable(vaddr_t virt) const {
        if (const map_state* state = state_of(_root)) {
            interrupt_spinlock_guard guard(state_lock);

            if (const entry* found = find_entry(*state, virt))
                return !has_flag(found->flags, page_flags::no_execute);
        }

        return _parent == nullptr || _parent->executable(virt);
    }

    void page_map::activate() const {
        map_state*               state = state_of(_root);
        interrupt_spinlock_guard guard(state_lock);

        if (state == nullptr)
            return;

        for (map_state& candidate : states) {
            candidate.active = false;
        }

        state->active = true;

        // The hardware has one TSB, shared by every map, so entries recorded
        // while this map was inactive (a process image mapped during exec,
        // before the switch) have to be installed now.  Installing is
        // idempotent: an existing matching tag is left alone.
        for (u32 index = 0; index < state->count; ++index) {
            const entry& recorded = state->entries[index];

            (void) install(recorded.virt, recorded.phys, recorded.flags);
        }
    }

    void page_map::invalidate(vaddr_t virt) {
        mmu::demap(virt);
    }

    page_map* kernel_page_map() {
        return kernel_map_instance;
    }

    // Called by the sun4u boot handoff before the generic init steps: make the
    // kernel address space current.  The TSB itself was installed by the early
    // bring-up stage.
    extern "C" void astia_sparc64_initialize_page_map() {
        if (kernel_map_instance != nullptr)
            return;

        static page_map storage = page_map::create(nullptr);

        if (!storage.valid())
            return;

        storage.activate();

        kernel_map_instance = &storage;
    }
} // namespace astia::arch
