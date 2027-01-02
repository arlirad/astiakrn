#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>

// M1 identity implementation of the shared page_map API for MIPS32.
//
// MIPS runs the kernel in KSEG0, the fixed unmapped window where virtual
// 0x8000_0000 + physical is the identity for the first 512 MiB of physical
// address space.  There is no TLB management here: no page-table walk, no
// hardware root register, no address-space switch.  The model below only
// records which identity extents are owned by which map so the generic memory
// and heap code can ask the questions it needs (translate / writable / ...).
//
// M2a replaces this with a real TLB refill path and per-process address
// spaces.  Until then:
//   - base and large page helpers accept only KSEG0 identity mappings,
//   - activate()/invalidate() are no-ops (KSEG0 is always active),
//   - kernel_page_map() is a static map pre-populated with the direct window.
namespace astia::arch {
    namespace {
        constexpr u64 direct_window = 0x20000000ull; // KSEG0 covers 512 MiB.
        constexpr u64 page_bytes    = 4096;
        constexpr u64 block_bytes   = 2ull * 1024 * 1024;
        constexpr u64 block_pages   = block_bytes / page_bytes;

        constexpr usz max_maps    = 8;
        constexpr usz max_extents = 512;

        struct extent {
            vaddr_t    base  = 0;
            paddr_t    phys  = 0;
            u64        pages = 0;
            page_flags flags = page_flags::none;
            bool       used  = false;
        };

        struct map_state {
            extent          entries[max_extents]{};
            usz             count  = 0;
            bool            used   = false;
            const page_map* parent = nullptr;
        };

        map_state states[max_maps]{};
        u64       root_markers[max_maps]{};

        map_state* state_of(paddr_t root) {
            for (usz index = 0; index < max_maps; ++index) {
                if (states[index].used &&
                    root == reinterpret_cast<paddr_t>(&root_markers[index]))
                    return &states[index];
            }

            return nullptr;
        }

        map_state* alloc_state() {
            for (usz index = 0; index < max_maps; ++index) {
                if (!states[index].used) {
                    states[index]      = map_state{};
                    states[index].used = true;

                    return &states[index];
                }
            }

            return nullptr;
        }

        void release_state(paddr_t root) {
            if (map_state* state = state_of(root))
                *state = map_state{};
        }

        bool identity_fits(vaddr_t virt, paddr_t phys) {
            return virt >= kernel_base && virt < kernel_base + direct_window &&
                   phys == virt - kernel_base;
        }

        extent* find_extent(map_state& state, vaddr_t address) {
            for (usz index = 0; index < state.count; ++index) {
                extent& entry = state.entries[index];

                if (!entry.used)
                    continue;

                const u64 bytes = entry.pages * page_bytes;

                if (address >= entry.base && address < entry.base + bytes)
                    return &entry;
            }

            return nullptr;
        }

        extent* append_extent(map_state& state) {
            for (usz index = 0; index < state.count; ++index) {
                if (!state.entries[index].used)
                    return &state.entries[index];
            }

            if (state.count >= max_extents)
                return nullptr;

            return &state.entries[state.count++];
        }

        bool overlaps(const map_state& state, vaddr_t base, u64 bytes) {
            for (usz index = 0; index < state.count; ++index) {
                const extent& entry = state.entries[index];

                if (!entry.used)
                    continue;

                const u64 entry_bytes = entry.pages * page_bytes;

                if (base < entry.base + entry_bytes && entry.base < base + bytes)
                    return true;
            }

            return false;
        }

        /// Carve `[address, address + page_bytes)` out of `entry` so it can be
        /// unmapped or have its flags changed alone.  On return `entry` is
        /// the isolated page (possibly moved to a new slot).
        bool split_page(map_state& state, extent& entry, vaddr_t address) {
            const u64 offset = address - entry.base;

            if (offset == 0 && entry.pages == 1)
                return true;

            const vaddr_t base = entry.base;
            const paddr_t phys = entry.phys;

            const u64 pages = entry.pages;

            const page_flags flags = entry.flags;

            const u64 before = offset / page_bytes;
            const u64 after  = pages - before - 1;

            entry.base  = address;
            entry.phys  = phys + before * page_bytes;
            entry.pages = 1;

            if (before != 0) {
                extent* left = append_extent(state);
                if (left == nullptr)
                    return false;

                *left = {base, phys, before, flags, true};
            }

            if (after != 0) {
                extent* right = append_extent(state);
                if (right == nullptr)
                    return false;

                *right = {address + page_bytes, phys + (before + 1) * page_bytes, after,
                          flags, true};
            }

            return true;
        }
    } // namespace

    page_map::page_map(page_map&& other) noexcept
        : _root(other._root), _parent(other._parent) {
        other._root   = 0;
        other._parent = nullptr;
    }

    page_map& page_map::operator=(page_map&& other) noexcept {
        if (this != &other) {
            if (valid())
                release_state(_root);

            _root         = other._root;
            _parent       = other._parent;
            other._root   = 0;
            other._parent = nullptr;
        }

        return *this;
    }

    page_map::~page_map() {
        if (valid())
            release_state(_root);
    }

    page_map page_map::create(const page_map* parent) {
        map_state* state = alloc_state();
        if (state == nullptr)
            return page_map{};

        const usz index = static_cast<usz>(state - states);

        const paddr_t root = reinterpret_cast<paddr_t>(&root_markers[index]);

        state->parent = parent;

        if (parent != nullptr && parent->valid()) {
            if (map_state* source = state_of(parent->root())) {
                for (usz entry = 0; entry < source->count; ++entry) {
                    const extent& kernel_entry = source->entries[entry];

                    if (!kernel_entry.used || kernel_entry.base < kernel_base)
                        continue;

                    extent* copy = append_extent(*state);
                    if (copy == nullptr)
                        break;

                    *copy = kernel_entry;
                }
            }
        }

        return page_map(root, parent);
    }

    bool page_map::map_base_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        map_state* state = state_of(_root);

        if (state == nullptr || (virt & (page_bytes - 1)) != 0 ||
            (phys & (page_bytes - 1)) != 0 || !identity_fits(virt, phys))
            return false;

        if (extent* existing = find_extent(*state, virt)) {
            if (existing->base == virt && existing->pages == 1) {
                existing->flags = flags;

                return true;
            }

            if (!split_page(*state, *existing, virt))
                return false;

            existing->flags = flags;

            return true;
        }

        if (overlaps(*state, virt, page_bytes))
            return false;

        extent* entry = append_extent(*state);
        if (entry == nullptr)
            return false;

        *entry = {virt, phys, 1, flags, true};

        return true;
    }

    bool page_map::map_large_page(vaddr_t virt, paddr_t phys, page_flags flags) {
        map_state* state = state_of(_root);

        if (state == nullptr || (virt & (block_bytes - 1)) != 0 ||
            (phys & (block_bytes - 1)) != 0 || !identity_fits(virt, phys))
            return false;

        if (overlaps(*state, virt, block_bytes))
            return false;

        extent* entry = append_extent(*state);
        if (entry == nullptr)
            return false;

        *entry = {virt, phys, block_pages, flags, true};

        return true;
    }

    bool page_map::unmap(vaddr_t virt) {
        map_state* state = state_of(_root);

        if (state == nullptr || (virt & (page_bytes - 1)) != 0)
            return false;

        extent* entry = find_extent(*state, virt);
        if (entry == nullptr)
            return false;

        // A block-aligned request removes the whole extent; anything else
        // only removes the covering 4 KiB page.
        if (entry->base == virt && entry->pages > 1) {
            *entry = extent{};

            return true;
        }

        if (entry->pages == 1) {
            *entry = extent{};

            return true;
        }

        if (!split_page(*state, *entry, virt))
            return false;

        *entry = extent{};

        return true;
    }

    bool page_map::protect_page(vaddr_t virt, page_flags flags) {
        map_state* state = state_of(_root);

        if (state == nullptr || (virt & (page_bytes - 1)) != 0)
            return false;

        extent* entry = find_extent(*state, virt);
        if (entry == nullptr)
            return false;

        if (!split_page(*state, *entry, virt))
            return false;

        entry->flags = flags;

        return true;
    }

    paddr_t page_map::translate(vaddr_t virt) const {
        map_state* state = state_of(_root);
        if (state != nullptr) {
            if (extent* entry = find_extent(*state, virt))
                return entry->phys + (virt - entry->base);
        }

        if (_parent != nullptr)
            return _parent->translate(virt);

        return invalid;
    }

    bool page_map::writable(vaddr_t virt) const {
        map_state* state = state_of(_root);
        if (state != nullptr) {
            if (extent* entry = find_extent(*state, virt))
                return has_flag(entry->flags, page_flags::writable);
        }

        return _parent != nullptr && _parent->writable(virt);
    }

    bool page_map::user_accessible(vaddr_t virt) const {
        map_state* state = state_of(_root);
        if (state != nullptr) {
            if (extent* entry = find_extent(*state, virt))
                return has_flag(entry->flags, page_flags::user);
        }

        return _parent != nullptr && _parent->user_accessible(virt);
    }

    bool page_map::executable(vaddr_t virt) const {
        map_state* state = state_of(_root);
        if (state != nullptr) {
            if (extent* entry = find_extent(*state, virt))
                return !has_flag(entry->flags, page_flags::no_execute);
        }

        return _parent != nullptr && _parent->executable(virt);
    }

    void page_map::activate() const {
        // KSEG0 is always active; there is no root register to load.
    }

    void page_map::invalidate(vaddr_t) {
        // No TLB entries are created in M1.
    }

    page_map* kernel_page_map() {
        static page_map map = [] {
            page_map value = page_map::create();

            if (value.valid()) {
                for (u64 address = kernel_base; address < kernel_base + direct_window;
                     address += block_bytes) {
                    (void) value.map_large_page(address, address - kernel_base,
                                                page_flags::present |
                                                    page_flags::writable);
                }
            }

            return value;
        }();

        return &map;
    }
} // namespace astia::arch
