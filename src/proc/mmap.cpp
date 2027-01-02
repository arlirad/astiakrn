#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/phys_window.hpp>

#include "mmap_chunk.hpp"
#include "mmap_place.hpp"
#include "process.hpp"
#include "scheduler.hpp"

void* operator new(astia::usz size, void* where) noexcept;

namespace astia::proc {
    namespace {
        /// Source of unmap owners.  Zero means "not being torn down"; a
        /// wrapped counter skips it.
        u32 unmap_sequence = 0;

        /// VMA nodes are nullable kernel allocations.  Use the heap's
        /// optional-returning API explicitly rather than relying on the
        /// global non-throwing kernel `operator new` convention; this
        /// makes every failure path below visibly ownership-safe.
        mmap_region* alloc_region() {
            auto storage = mm::heap::alloc(sizeof(mmap_region));
            if (!storage)
                return nullptr;

            return ::new (storage.value) mmap_region{};
        }

        void free_region(mmap_region* value) {
            if (value == nullptr)
                return;

            value->~mmap_region();
            mm::heap::free(value);
        }

        constexpr usz clone_page_batch          = 64;
        constexpr usz clone_saved_writable_unit = 64;

        class clone_gate_guard {
            public:
            explicit clone_gate_guard(core::spinlock& lock) : _lock(lock) {
                while (!_lock.try_lock()) {
                    scheduler::yield();
                }
            }

            ~clone_gate_guard() {
                _lock.unlock();
            }

            clone_gate_guard(const clone_gate_guard&)            = delete;
            clone_gate_guard& operator=(const clone_gate_guard&) = delete;

            private:
            core::spinlock& _lock;
        };

        /// Drop the address space's one reference on `victim`'s
        /// backing: a surviving neighbour of the same region (split
        /// siblings are adjacent) inherits it, otherwise the last
        /// mapping of that region is going away.
        void drop_backing(mmap_region* head, mmap_region* victim) {
            if (!victim->holds_ref)
                return;

            // Siblings split from a single mapping hold one reference
            // between them, so a surviving reference-less sibling inherits
            // it.  The search spans the whole list: a CoW split separates
            // its flanks with the copied page's own node, so the survivor
            // need not be adjacent to the node that carried the reference.
            mmap_region* heir = nullptr;

            for (mmap_region* it = head; it != nullptr; it = it->next) {
                if (it == victim || it->backing != victim->backing || it->holds_ref)
                    continue;

                heir = it;

                break;
            }

            // No reference-less survivor: every remaining sibling already
            // owns one (the per-reference siblings a fork clones), so this
            // node's reference dies with its coverage.
            if (heir != nullptr)
                heir->holds_ref = true;
            else
                victim->backing->release_ref();

            victim->holds_ref = false;
        }

        void release_nodes(mmap_region* nodes) {
            while (nodes != nullptr) {
                mmap_region* next = nodes->next;

                free_region(nodes);

                nodes = next;
            }
        }

        /// Pages of `source` inside [base, limit) that carry a mapping.
        /// A stack region materialises its high end first, so only the slice
        /// above the current frontier counts; every other region maps all of
        /// its pages.
        usz mapped_pages_in(const mmap_region& source, u64 base, u64 limit) {
            if (limit <= base)
                return 0;

            const u64 page_bytes = mm::phys_region::frame_size;

            if (!source.stack)
                return static_cast<usz>((limit - base) / page_bytes);

            const u64 frontier = source.end() - source.mapped_pages * page_bytes;
            const u64 mapped   = base > frontier ? base : frontier;

            return mapped < limit ? static_cast<usz>((limit - mapped) / page_bytes) : 0;
        }

        /// Write the [base, limit) slice of `source` into `node`, keeping the
        /// backing page, file offset, and stack frontier in step.  `node` must
        /// not alias `source`.
        void fill_region_segment(mmap_region* node, const mmap_region& source, u64 base,
                                 u64 limit, map_protection prot, bool holds_ref,
                                 bool pending, mmap_region* next) {
            const u64 page_bytes = mm::phys_region::frame_size;

            *node              = source;
            node->next         = next;
            node->base         = base;
            node->pages        = static_cast<usz>((limit - base) / page_bytes);
            node->prot         = prot;
            node->mapped_pages = mapped_pages_in(source, base, limit);
            node->holds_ref    = holds_ref;
            node->pending      = pending;
            node->unloading    = false;
            node->unload_owner = 0;
            node->region_page =
                source.region_page + static_cast<usz>((base - source.base) / page_bytes);
            node->file_offset = source.file_offset + (base - source.base);
        }

        bool overlaps_reserved_user_range(u64 base, u64 bytes) {
            return user_range_overlaps_reserved(base, bytes);
        }

        /// The AIO ring slots are mapped directly, bypassing the VMA list, so
        /// no ordinary mapping (placed or fixed) may cover their window even
        /// though no region describes it.  The window follows the ring's own
        /// slot count, not the smaller ABI hint.
        bool in_aio_ring_window(u64 at, u64 want) {
            const u64 ring_first = user_ring_base;
            const u64 ring_last =
                ring_first + static_cast<u64>(resource_limits::queue::aio_ring_slots) *
                                 user_ring_slot_span;

            return at < ring_last && ring_first < at + want;
        }

        /// The PCIe ECAM and MMIO windows are kernel device mappings too: a
        /// user mapping that covered them would replace the config space or a
        /// BAR PTE, so both are excluded regardless of stack or floor.
        bool in_pci_window(u64 at, u64 want) {
            const auto overlaps = [&](u64 first, u64 bytes) {
                return bytes != 0 && at < first + bytes && first < at + want;
            };

            return overlaps(user_pci_ecam_base, user_pci_ecam_bytes) ||
                   overlaps(user_pci_mmio_base, user_pci_mmio_bytes);
        }

        /// Placement over a base-sorted list: an aligned, free hint
        /// wins (a busy hint is ignored, Linux-style); otherwise the
        /// highest hole that fits below the ceiling — first-fit from
        /// the top keeps MORECORE-style growth monotonic.  0 = no
        /// room.  Thread stacks are ordinary mmap regions too: the area
        /// above user_mmap_top holds the process TLS blocks, so a stack
        /// placed there would overwrite them.
        ///
        /// The floor never drops below the layout policy's user window:
        /// a caller passing 0 (the stack, to escape the mmap arena floor)
        /// must still not place a mapping under image_base, where the
        /// kernel's own identity window lives on unified-address-space
        /// ports and where the range-taking syscalls would refuse to
        /// touch the mapping afterwards.
        u64 place(mmap_region* list, u64 hint, u64 want,
                  const mm::address_space* space = nullptr, u64 floor = 0) {
            const u64 page_bytes  = mm::phys_region::frame_size;
            const u64 arena_floor = floor > user_image_base ? floor : user_image_base;

            // The mmap syscalls validate their lengths, but placement is
            // shared with kernel-internal callers (stack builder, TLS clone)
            // that pass a region size straight through.  A span that wraps
            // at the arena ceiling would defeat place_mapping's hint check
            // and the page probe's `at + offset` arithmetic.
            if (page_bytes == 0 || !span_fits_below(user_mmap_top, want))
                return 0;

            return place_mapping(
                list, hint, want, user_mmap_top, arena_floor, page_bytes,
                [&](u64 at) -> bool {
                    for (mmap_region* it = list; it != nullptr; it = it->next) {
                        if (at < it->end() && it->base < at + want)
                            return true;
                    }

                    return false;
                },
                [&](u64 at) -> bool {
                    /* The AIO ring slots are mapped directly, bypassing the
                     * VMA list, so placement must keep their whole window
                     * free even though no region describes it.  The VMA list
                     * and the page tables can disagree (a range may be
                     * reserved without an entry, or entries may outlive the
                     * node): never hand out a span with a translated page. */
                    if (at == 0)
                        return false;

                    if (in_aio_ring_window(at, want))
                        return false;

                    if (in_pci_window(at, want))
                        return false;

                    if (space == nullptr)
                        return true;

                    // The bounded probe below only stays correct inside the
                    // user window, where the VMA list and ring window above
                    // are the authority: check that premise instead of
                    // assuming place_mapping kept the candidate in range.
                    // valid_user_range takes a usz length, so reject a span
                    // that does not round-trip through it (32-bit ports).
                    const usz length = static_cast<usz>(want);

                    if (static_cast<u64>(length) != want ||
                        !space->valid_user_range(at, length))
                        return false;

                    return pages_absent(
                        at, want, page_bytes,
                        [&](u64 page) {
                            return space->translate(page) != mm::address_space::invalid;
                        },
                        placement_probe_pages,
                        [&](u64 page) { return space->absent_slot_bytes(page); });
                });
        }

        /// A range may gain write access only when every shared file
        /// mapping in it authorized writes at map time.  Re-check the
        /// retained descriptor as well: the decision must follow the
        /// open file description held by the VMA, not the caller's
        /// request.
        bool permits_write(const mmap_region& region) {
            if (!region.shared || !region.file)
                return true;

            return region.may_write &&
                   mapping_may_write(region.shared, region.file.get());
        }

        bool is_zero_device(const fs::open_file& file) {
            const char* path = file.path();

            static constexpr char zero_path[] = "/dev/zero";

            if (path == nullptr)
                return false;

            usz i = 0;

            while (zero_path[i] != '\0') {
                if (path[i] != zero_path[i])
                    return false;

                ++i;
            }

            return path[i] == '\0';
        }
    } // namespace

    mmap_region* process::find_region(u64 addr) {
        arch::interrupt_spinlock_guard guard(_mmap_lock);

        for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
            if (!it->pending && it->covers(addr))
                return it;
        }

        return nullptr;
    }

    i32 process::resolve_shared_futex(u64 addr, shared_futex_mapping& out) {
        out.release();

        const u64 page_bytes = mm::phys_region::frame_size;

        if ((addr & 3u) != 0 || (addr & (page_bytes - 1)) > page_bytes - sizeof(u32))
            return -EINVAL;

        arch::interrupt_spinlock_guard guard(_mmap_lock);
        mmap_region*                   vma = nullptr;

        for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
            if (!it->pending && it->covers(addr)) {
                vma = it;

                break;
            }
        }

        if (vma == nullptr || !vma->shared || vma->backing == nullptr)
            return -EINVAL;

        const usz page =
            vma->region_page + static_cast<usz>((addr - vma->base) / page_bytes);

        if (page >= vma->backing->pages() || !vma->backing->share_range(page, 1))
            return -EFAULT;

        auto identity = vma->backing->identity();

        if (!identity || !vma->backing->map_page(out.mapping, page)) {
            (void) vma->backing->release_range(page, 1);

            return -EFAULT;
        }

        out.backing  = vma->backing;
        out.identity = static_cast<mm::shptr<mm::phys_region_identity>&&>(identity);
        out.offset   = static_cast<usz>(addr & (page_bytes - 1));
        out.page     = page;
        out.word     = reinterpret_cast<u32*>(
            static_cast<u8*>(out.mapping.address()) + out.offset);

        return 0;
    }

    i32 process::pin_user(u64 addr, usz len, bool destination, mm::iovec& out) {
        if (!_address_space.attached() || len == 0)
            return 0;

        const u64 page_bytes = mm::phys_region::frame_size;
        const u64 last       = addr + len;
        if (last < addr)
            return -EINVAL;

        auto find = [this](u64 address) -> mmap_region* {
            for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
                if (!it->pending && it->covers(address))
                    return it;
            }
            return nullptr;
        };

        i32 status = 0;

        {
            arch::interrupt_spinlock_guard guard(_mmap_lock);

            // The caller sees one contiguous range, but the address space may
            // split it across adjacent mappings (a DSO's copy-on-write
            // segments are page-granular).  Consecutive pieces that continue
            // the same backing region stay one iovec entry; a real region
            // boundary starts the next.  Pinning is all-or-nothing: on
            // failure the entries this call added are dropped below.
            for (u64 cursor = addr; cursor < last;) {
                mmap_region* vma = find(cursor);
                if (vma == nullptr) {
                    status = -EFAULT;

                    break;
                }

                if (vma->stack && !grow_stack(vma, cursor, destination)) {
                    status = -EFAULT;

                    break;
                }

                const u64 first     = cursor & ~(page_bytes - 1);
                const usz page      = static_cast<usz>((first - vma->base) / page_bytes);
                const usz offset    = static_cast<usz>(cursor - first);
                u64       piece_end = vma->end() < last ? vma->end() : last;
                usz       count =
                    static_cast<usz>((piece_end - first + page_bytes - 1) / page_bytes);
                usz length = static_cast<usz>(piece_end - cursor);

                mm::phys_region* region = vma->backing;

                const usz region_page = vma->region_page + page;

                while (piece_end < last) {
                    mmap_region* next = find(piece_end);

                    if (next == nullptr || next->backing != region ||
                        next->region_page != region_page + count)
                        break;

                    if (next->stack && !grow_stack(next, piece_end, destination)) {
                        status = -EFAULT;

                        break;
                    }

                    const u64 next_end = next->end() < last ? next->end() : last;

                    count += static_cast<usz>((next_end - piece_end + page_bytes - 1) /
                                              page_bytes);
                    length += static_cast<usz>(next_end - piece_end);
                    piece_end = next_end;
                }

                if (status < 0)
                    break;

                if (!out.append(region, region_page, count, offset, length,
                                destination)) {
                    status = -ENOMEM;

                    break;
                }

                cursor = piece_end;
            }
        }

        if (status < 0)
            out.release();

        return status;
    }

    bool process::install_mapping(u64 hint, usz pages, map_protection prot,
                                  mm::phys_region*                region,
                                  const mm::shptr<fs::open_file>& file, u64 file_offset,
                                  u64& base_out, usz region_page, bool shared, bool stack,
                                  u64 fixed_base, bool cow, bool beyond_eof, u64 floor,
                                  bool internal_reserved) {
        const u64 page_bytes = mm::phys_region::frame_size;

        // `pages` is a validated syscall length or an internal region size;
        // converting it to bytes must not wrap before placement and the
        // rlimit accounting below ever see it.
        if (!pages_fit_in_bytes(static_cast<u64>(pages), page_bytes))
            return false;

        // A copy-on-write range is writable as a VMA but starts read-only in
        // the page tables, so the first store faults into a private copy.
        const auto pte_prot =
            cow ? static_cast<map_protection>(static_cast<u32>(prot) &
                                              ~static_cast<u32>(map_protection::write))
                : prot;
        const auto flags4 = pte_flags(pte_prot);
        auto*      entry  = alloc_region();
        if (entry == nullptr)
            return false;

        // The pending node is the address-space reservation.  It remains in
        // the sorted list while the expensive page-table work runs unlocked;
        // all readers which could dereference its backing explicitly ignore
        // pending nodes, while placement still treats it as occupied.
        u64  base     = 0;
        bool reserved = false;

        {
            arch::interrupt_spinlock_guard guard(_mmap_lock);

            const u64 want = pages * page_bytes;

            if (fixed_base != 0) {
                base = fixed_base;

                if ((base % page_bytes) != 0 || base + want < base ||
                    base + want > user_address_limit ||
                    !is_user_address_canonical(base) ||
                    !is_user_address_canonical(base + want - 1) ||
                    (!internal_reserved && overlaps_reserved_user_range(base, want)))
                    base = 0;

                for (mmap_region* it = _mmap_regions; base != 0 && it != nullptr;
                     it              = it->next) {
                    if (base < it->end() && it->base < base + want)
                        base = 0;
                }
            }
            else {
                base = place(_mmap_regions, hint, want, &_address_space, floor);
            }

            astia_rlimit address_limit{};

            (void) get_rlimit(RLIMIT_AS, &address_limit);

            if (base != 0 && pages * page_bytes <= address_limit.current &&
                _mapped_bytes <= address_limit.current - pages * page_bytes) {
                entry->base         = base;
                entry->pages        = pages;
                entry->prot         = prot;
                entry->shared       = shared;
                entry->may_write    = mapping_may_write(shared, file.get());
                entry->stack        = stack;
                entry->demand_zero  = !stack && region->lazy() && !beyond_eof;
                entry->beyond_eof   = beyond_eof;
                entry->mapped_pages = stack ? 1 : pages;
                entry->pending      = true;
                entry->holds_ref    = true;
                entry->backing      = region;
                entry->region_page  = region_page;
                entry->file         = file;
                entry->file_offset  = file_offset;
                _mapped_bytes += pages * page_bytes;

                mmap_region** link = &_mmap_regions;

                while (*link != nullptr && (*link)->base < base) {
                    link = &(*link)->next;
                }

                entry->next = *link;
                *link       = entry;
                reserved    = true;
            }
        }

        if (!reserved) {
            free_region(entry);

            return false;
        }

        const u64 first_page = stack ? pages - 1 : 0;
        const u64 map_pages  = stack ? 1 : pages;

        auto& mapping = _address_space;

        mm::mapping_transaction transaction(mapping, base + first_page * page_bytes,
                                            static_cast<usz>(map_pages));

        for (u64 page = first_page; page < first_page + map_pages; ++page) {
            if (stack && !region->ensure_page(region_page + page, true)) {
                {
                    arch::interrupt_spinlock_guard guard(_mmap_lock);
                    mmap_region**                  link = &_mmap_regions;

                    while (*link != nullptr && *link != entry) {
                        link = &(*link)->next;
                    }

                    if (*link == entry) {
                        *link = entry->next;
                        _mapped_bytes -= pages * page_bytes;
                    }
                }

                free_region(entry);

                return false;
            }

            // A lazy region may not have this page yet: leave it absent and
            // let the first access materialise it.  Eager regions always
            // have every page, so this changes nothing for them.
            const u64 frame = region->page_base(region_page + page);

            if (frame == mm::allocator::invalid_frame) {
                if (!transaction.skip(base + page * page_bytes, 1)) {
                    transaction.rollback();

                    {
                        arch::interrupt_spinlock_guard guard(_mmap_lock);
                        mmap_region**                  link = &_mmap_regions;

                        while (*link != nullptr && *link != entry) {
                            link = &(*link)->next;
                        }

                        if (*link == entry) {
                            *link = entry->next;
                            _mapped_bytes -= pages * page_bytes;
                        }
                    }

                    free_region(entry);

                    return false;
                }

                continue;
            }

            if (!transaction.map(
                    base + page * page_bytes, frame, 1,
                    mm::mapping_flags_from_bits(static_cast<u64>(flags4)))) {
                {
                    arch::interrupt_spinlock_guard guard(_mmap_lock);
                    mmap_region**                  link = &_mmap_regions;

                    while (*link != nullptr && *link != entry) {
                        link = &(*link)->next;
                    }

                    if (*link == entry) {
                        *link = entry->next;
                        _mapped_bytes -= pages * page_bytes;
                    }
                }

                // Free after dropping _mmap_lock: heap locking is deliberately
                // not nested under this address-space lock.
                free_region(entry);

                return false;
            }
        }

        transaction.commit();

        {
            arch::interrupt_spinlock_guard guard(_mmap_lock);

            // No operation removes a pending reservation; retain the check
            // so publication remains an explicit transaction boundary.
            if (entry->pending)
                entry->pending = false;
        }

        base_out = base;

        return true;
    }

    bool process::map_shared_range(u64 base, usz pages, map_protection prot,
                                   mm::phys_region* region, u32 region_page, bool cow) {
        u64 out = 0;

        return install_mapping(base, pages, prot, region, mm::shptr<fs::open_file>{}, 0,
                               out, region_page, false, false, base, cow, false, 0, true);
    }

    bool process::grow_stack(mmap_region* vma, u64 addr, bool write) {
        if (vma == nullptr || !vma->stack || vma->pending || !_address_space.attached() ||
            !vma->covers(addr) || (write && !has(vma->prot, map_protection::write)))
            return false;

        const u64 page_bytes = mm::phys_region::frame_size;
        const u64 virt       = addr & ~(page_bytes - 1);
        const u64 frontier   = vma->end() - vma->mapped_pages * page_bytes;

        if (virt >= frontier)
            return _address_space.translate(virt) != mm::address_space::invalid;

        const usz first = static_cast<usz>((virt - vma->base) / page_bytes);
        const usz stop  = vma->pages - vma->mapped_pages;

        const auto flags = pte_flags(vma->prot);

        for (usz page = first; page < stop; ++page) {
            const usz backing_page = vma->region_page + page;

            if (!vma->backing->ensure_page(backing_page, true))
                return false;

            auto page_flags = flags;

            if (!vma->backing->uniquely_held(backing_page))
                page_flags = static_cast<mm::mapping_flags>(
                    static_cast<u64>(page_flags) &
                    ~static_cast<u64>(mm::mapping_flags::writable));

            const u64 mapped = vma->base + page * page_bytes;

            if (_address_space.translate(mapped) == mm::address_space::invalid &&
                !_address_space.map(mapped, vma->backing->page_base(backing_page), 1,
                                    page_flags))
                return false;

            ++vma->mapped_pages;
        }

        return _address_space.translate(virt) != mm::address_space::invalid;
    }

    bool process::materialize_lazy_page(mmap_region* vma, u64 virt, usz backing_page,
                                        bool write) {
        if (vma == nullptr || vma->backing == nullptr || vma->pending ||
            (write && !has(vma->prot, map_protection::write)))
            return false;

        if (!vma->backing->ensure_page(backing_page, true))
            return false;

        // A shared mapping writes straight into the backing frame, so a
        // materialised page is writable for it.  A private lazy page still has
        // to split in cow_fault(), so only a sole owner gets the write bit
        // here.
        const bool writable = vma->shared || vma->backing->uniquely_held(backing_page);

        const auto flags = pte_flags(
            writable
                ? vma->prot
                : static_cast<map_protection>(static_cast<u32>(vma->prot) &
                                              ~static_cast<u32>(map_protection::write)));

        return _address_space.map(virt, vma->backing->page_base(backing_page), 1, flags);
    }

    u64 process::map_anonymous(vaddr_t addr, bytes_t len, map_protection prot,
                               map_flags flags) {
        // v1: private anonymous memory; shared mappings come with the
        // page cache and IPC.
        if (!has(flags, map_flags::priv))
            return -EINVAL;

        if (!has(flags, map_flags::anonymous))
            return -ENOSYS;

        if (has(flags, map_flags::stack) &&
            (!has(flags, map_flags::priv) || !has(flags, map_flags::anonymous)))
            return -EINVAL;

        if (!_address_space.attached() || len == 0)
            return -EINVAL;

        if (static_cast<u64>(len) > ~u64{0} - mm::page_mask)
            return -EINVAL;

        const u64 page_bytes = mm::phys_region::frame_size;
        const u64 pages      = (static_cast<u64>(len) + page_bytes - 1) / page_bytes;

        if (pages > (u64{1} << 20)) { // 4 GiB ceiling per call
            return -ENOMEM;
        }

        const u64 want  = pages * page_bytes;
        const int fixed = has(flags, map_flags::fixed);
        // The main stack lives below the TLS arena floor on purpose; only
        // ordinary anonymous mappings are kept above it.
        const bool stack = has(flags, map_flags::stack);
        const u64  floor = stack ? 0 : user_mmap_floor;

        // A fixed mapping never replaces the reserved band below the floor
        // (the riscv32 ECAM window and TLS arena) - not even with the stack
        // flag, whose exemption is for placement only.
        if (fixed && (addr == 0 || (addr % page_bytes) != 0 || addr < user_mmap_floor ||
                      addr + want < addr || addr + want > user_address_limit ||
                      in_aio_ring_window(addr, want) || in_pci_window(addr, want) ||
                      overlaps_reserved_user_range(addr, want)))
            return -EINVAL;

        astia_rlimit address_limit{};

        (void) get_rlimit(RLIMIT_AS, &address_limit);

        if (want > address_limit.current || _mapped_bytes > address_limit.current - want)
            return -ENOMEM;

        // MAP_NORESERVE keeps the virtual range and its address-space
        // accounting, but defers physical commitment until first use.  The
        // same demand-zero backing already supports growing user stacks.
        const bool lazy =
            has(flags, map_flags::stack) || has(flags, map_flags::noreserve);

        auto* region = lazy ? mm::phys_region::create_lazy(pages)
                            : mm::phys_region::create(pages, true);
        if (region == nullptr)
            return -ENOMEM;

        if (fixed) {
            /* MAP_FIXED replaces whatever covers the range. */
            (void) unmap(addr, want);
        }

        u64        base = 0;
        const bool installed =
            install_mapping(addr, pages, prot, region, {}, 0, base, 0, false, stack,
                            fixed ? addr : 0, false, false, floor);
        if (!installed) {
            region->release();

            return -ENOMEM;
        }

        return base;
    }

    core::task<u64> process::map_file(fd_t fd, vaddr_t addr, bytes_t len,
                                      map_protection prot, map_flags flags,
                                      offset_t off) {
        // File mappings: private mappings capture bytes into fresh frames at
        // map time (snapshot semantics, the same kernel-side read the ELF
        // loader trusts); shared mappings attach to the file's frames.  A
        // range past the end of the object is reserved but left faulting
        // with SIGBUS, matching POSIX's whole-page rule.
        if ((!has(flags, map_flags::priv) && !has(flags, map_flags::shared)) ||
            (has(flags, map_flags::priv) && has(flags, map_flags::shared)))
            co_return -EINVAL;

        if (has(flags, map_flags::anonymous))
            co_return -EINVAL;

        if (has(flags, map_flags::stack))
            co_return -EINVAL;

        if (!_address_space.attached() || len == 0)
            co_return -EINVAL;

        if (static_cast<u64>(len) > ~u64{0} - mm::page_mask)
            co_return -EINVAL;

        const u64 page_bytes = mm::phys_region::frame_size;

        if ((off % page_bytes) != 0) { // POSIX: file offset page-aligned
            co_return -EINVAL;
        }

        const u64 pages = (static_cast<u64>(len) + page_bytes - 1) / page_bytes;

        if (pages > (u64{1} << 20))
            co_return -ENOMEM;

        const u64 want  = pages * page_bytes;
        const int fixed = has(flags, map_flags::fixed);

        if (fixed &&
            (addr == 0 || (addr % page_bytes) != 0 || addr + want < addr ||
             addr + want > user_address_limit || in_aio_ring_window(addr, want) ||
             in_pci_window(addr, want) || overlaps_reserved_user_range(addr, want)))
            co_return -EINVAL;

        astia_rlimit address_limit{};

        (void) get_rlimit(RLIMIT_AS, &address_limit);

        if (want > address_limit.current || _mapped_bytes > address_limit.current - want)
            co_return -ENOMEM;

        if (off + want < off)
            co_return -EINVAL;

        auto file = _descriptors.get(fd);
        if (!file)
            co_return -EBADF;

        const long file_size = file->size();

        if (file_size < 0 && has(flags, map_flags::priv)) {
            // Private mappings of a device without contents are only the
            // anonymous zero device; shared mappings resolve a region
            // through the mappable contract below (DRM fake offsets).
            if (!file->mode().is_character_device() || !is_zero_device(*file))
                co_return -ENODEV;

            const u32 access_mode = file->flags() & fs::open_file_access_mask;

            if (has(prot, map_protection::read) &&
                access_mode == static_cast<u32>(fs::open_file_status_flags::write))
                co_return -EACCES;

            auto* region = mm::phys_region::create(pages, true);
            if (region == nullptr)
                co_return -ENOMEM;

            if (fixed)
                (void) unmap(addr, want);

            u64 base = 0;

            if (!install_mapping(addr, pages, prot, region, {}, 0, base, 0, false, false,
                                 fixed ? addr : 0)) {
                region->release();

                co_return -ENOMEM;
            }

            co_return base;
        }

        const u32 access_mode = file->flags() & fs::open_file_access_mask;

        if (has(prot, map_protection::read) &&
            access_mode == static_cast<u32>(fs::open_file_status_flags::write))
            co_return -EACCES;

        if (has(flags, map_flags::shared) && has(prot, map_protection::write) &&
            access_mode == 0)
            co_return -EACCES;

        // A mapping may run past the end of the object.  The pages the file
        // backs are mapped normally; the rest reserves its address range
        // with no PTE, so an access faults with SIGBUS (POSIX: references to
        // whole pages past the end of the object).  Returns the tail's base,
        // or 0 when the install failed.
        const auto map_tail = [&](usz tail, u64 tail_offset, u64 fixed_base,
                                  bool shared) -> u64 {
            auto* region = mm::phys_region::create_lazy(tail);
            if (region == nullptr)
                return 0;

            u64 base = 0;

            if (!install_mapping(addr, tail, prot, region, file, tail_offset, base, 0,
                                 shared, false, fixed_base, false, true)) {
                region->release();

                return 0;
            }

            return base;
        };

        if (has(flags, map_flags::shared)) {
            u64 region_offset = 0;

            auto* shared_region = file->mapping_at(off, region_offset);

            // A backend without shared frames has no MAP_SHARED at all; it
            // is not the same as a file whose current end is shorter than
            // the mapping (that tail faults with SIGBUS).  An unsized device
            // with no region at this offset keeps the historical -ENODEV.
            if (shared_region == nullptr)
                co_return file_size < 0 ? -ENODEV : -ENOSYS;

            // mapping_at() hands back one reference for us.  The VMA takes
            // its own references below (share_range + install_mapping), so
            // drop ours on every path out of this scope.
            struct region_reference {
                mm::phys_region* region;

                ~region_reference() {
                    region->release_ref();
                }
            } region_guard{shared_region};

            if ((region_offset % page_bytes) != 0)
                co_return -EINVAL;

            if (fixed)
                (void) unmap(addr, want);

            const u64 first64 = region_offset / page_bytes;
            const usz first = first64 < shared_region->pages() ? static_cast<usz>(first64)
                                                               : shared_region->pages();
            const usz backed =
                first < shared_region->pages()
                    ? static_cast<usz>(shared_region->pages() - first < pages
                                           ? shared_region->pages() - first
                                           : pages)
                    : 0;
            const usz tail = static_cast<usz>(pages) - backed;

            u64 base = 0;

            if (backed != 0) {
                if (!shared_region->share_range(first, backed))
                    co_return -EAGAIN;

                if (!install_mapping(addr, backed, prot, shared_region, file, off, base,
                                     first, true, false, fixed ? addr : 0)) {
                    shared_region->release_range(first, backed);

                    co_return -ENOMEM;
                }
            }

            if (tail != 0) {
                const u64 tail_offset = off + static_cast<u64>(backed) * page_bytes;
                const u64 tail_base =
                    map_tail(tail, tail_offset,
                             backed != 0 ? base + static_cast<u64>(backed) * page_bytes
                             : fixed     ? addr
                                         : 0,
                             true);

                if (tail_base == 0) {
                    if (backed != 0)
                        (void) unmap(base, static_cast<u64>(backed) * page_bytes);

                    co_return -ENOMEM;
                }

                if (backed == 0)
                    base = tail_base;
            }

            // POSIX mmap: establishing the mapping marks the file's access
            // time.  A shared mapping reads no file bytes, so record it here.
            (void) file->accessed();

            co_return base;
        }

        const u64 remaining =
            off < static_cast<u64>(file_size) ? static_cast<u64>(file_size) - off : 0;
        const u64 needed = remaining / page_bytes + (remaining % page_bytes != 0);
        const u64 valid  = needed < pages ? needed : pages;
        const usz tail   = static_cast<usz>(pages - valid);

        if (fixed)
            (void) unmap(addr, want);

        u64 base = 0;

        if (valid != 0) {
            auto* region = mm::phys_region::create(static_cast<usz>(valid), true);
            if (region == nullptr)
                co_return -ENOMEM;

            bool io_ok = true;
            mm::phys_window window;

            for (u64 page = 0; page < valid && io_ok; ++page) {
                const u64 at    = off + page * page_bytes;
                const u64 left  = remaining - page * page_bytes;
                const u64 chunk = left < page_bytes ? left : page_bytes;

                if (!region->map_page(window, static_cast<usz>(page))) {
                    io_ok = false;
                    break;
                }

                auto got = co_await file->read(
                    span<u8>(static_cast<u8*>(window.address()), static_cast<usz>(chunk)), at,
                    {});

                io_ok = got && got.value >= 0 && static_cast<u64>(got.value) == chunk;
            }

            if (!io_ok) {
                region->release();

                co_return -EIO;
            }

            if (!install_mapping(addr, static_cast<usz>(valid), prot, region, file, off,
                                 base, 0, false, false, fixed ? addr : 0)) {
                region->release();

                co_return -ENOMEM;
            }
        }

        if (tail != 0) {
            const u64 tail_base = map_tail(tail, off + valid * page_bytes,
                                           valid != 0 ? base + valid * page_bytes
                                           : fixed    ? addr
                                                      : 0,
                                           false);
            if (tail_base == 0) {
                if (valid != 0)
                    (void) unmap(base, valid * page_bytes);

                co_return -ENOMEM;
            }

            if (valid == 0)
                base = tail_base;
        }

        (void) file->accessed();

        co_return base;
    }

    u64 process::map_file_sync(fd_t fd, vaddr_t addr, bytes_t len, map_protection prot,
                               map_flags flags, offset_t off) {
        auto task = map_file(fd, addr, len, prot, flags, off);

        task.resume();

        if (!task.done())
            return static_cast<u64>(-EAGAIN);

        if (task.failed())
            return static_cast<u64>(error_errno(task.error()));

        return *task.value();
    }

    bool process::covers(u64 addr, usz len) {
        if (len == 0 || addr > ~u64{0} - len)
            return false;

        const u64 end    = addr + len;
        u64       cursor = addr;

        arch::interrupt_spinlock_guard guard(_mmap_lock);

        for (mmap_region* it = _mmap_regions; it != nullptr && cursor < end;
             it              = it->next) {
            if (it->pending || it->end() <= cursor)
                continue;

            if (it->base > cursor)
                return false;

            cursor = it->end();
        }

        return cursor >= end;
    }

    i32 process::unmap(u64 addr, usz len) {
        if (!_address_space.attached() || len == 0 ||
            (addr % mm::phys_region::frame_size) != 0)
            return -EINVAL;

        const u64 page_bytes = mm::phys_region::frame_size;
        const u64 pages      = (static_cast<u64>(len) + page_bytes - 1) / page_bytes;

        if (pages > (u64{1} << 20) || addr + pages * page_bytes < addr)
            return -EINVAL;

        const u64 first = addr;
        const u64 last  = addr + pages * page_bytes;

        u32 owner = 0;

        do {
            owner = astia::atomic_ref<u32>(unmap_sequence)
                        .fetch_add(1, astia::memory_order::relaxed) +
                    1;
        } while (owner == 0);

        // A boundary inside a region splits it in two: the surviving head and
        // tail each need a node.  Only the regions covering `first` and `last`
        // can need one, and at most one region covers both, so two spare nodes
        // always suffice.  Allocate them before the first lock acquisition:
        // once the range is marked pending, teardown cannot fail.
        mmap_region* spare = nullptr;

        for (u32 i = 0; i < 2; ++i) {
            mmap_region* node = alloc_region();
            if (node == nullptr) {
                release_nodes(spare);

                return -ENOMEM;
            }

            node->next = spare;
            spare      = node;
        }

        auto take_spare = [&]() {
            mmap_region* node = spare;
            if (node != nullptr) {
                spare      = node->next;
                node->next = nullptr;
            }

            return node;
        };

        {
            arch::interrupt_spinlock_guard guard(_mmap_lock);

            mmap_region* it = _mmap_regions;

            while (it != nullptr) {
                mmap_region* next = it->next;

                if (it->pending || it->end() <= first || it->base >= last) {
                    it = next;

                    continue;
                }

                const mmap_region source = *it;

                const u64  old_base    = source.base;
                const u64  old_end     = source.end();
                const u64  middle_from = old_base < first ? first : old_base;
                const u64  middle_to   = old_end > last ? last : old_end;
                const bool head        = middle_from > old_base;
                const bool tail        = middle_to < old_end;

                mmap_region* middle_node = nullptr;
                mmap_region* tail_node   = nullptr;

                if (head) {
                    middle_node = take_spare();

                    if (tail) {
                        tail_node = take_spare();

                        fill_region_segment(it, source, old_base, middle_from,
                                            source.prot, source.holds_ref, false,
                                            middle_node);
                        fill_region_segment(middle_node, source, middle_from, middle_to,
                                            source.prot, false, true, tail_node);
                        fill_region_segment(tail_node, source, middle_to, old_end,
                                            source.prot, false, false, next);
                    }
                    else {
                        fill_region_segment(it, source, old_base, middle_from,
                                            source.prot, source.holds_ref, false,
                                            middle_node);
                        fill_region_segment(middle_node, source, middle_from, middle_to,
                                            source.prot, false, true, next);
                    }
                }
                else if (tail) {
                    middle_node = it;
                    tail_node   = take_spare();

                    fill_region_segment(middle_node, source, middle_from, middle_to,
                                        source.prot, source.holds_ref, true, tail_node);
                    fill_region_segment(tail_node, source, middle_to, old_end,
                                        source.prot, false, false, next);
                }
                else {
                    // Wholly inside the range: this node reserves it while the
                    // page tables come down.
                    middle_node = it;

                    middle_node->pending = true;
                }

                middle_node->unloading    = true;
                middle_node->unload_owner = owner;
                _mapped_bytes -= middle_to - middle_from;

                it = next;
            }
        }

        // Take the page tables down one bounded batch at a time.  The pending
        // nodes keep the range reserved and lookup/fault/pin already skip
        // them, so the whole range appears unmapped from the first batch.
        for_each_mmap_chunk(first / page_bytes, pages, [&](const mmap_chunk& chunk) {
            const u64 chunk_first = chunk.first * page_bytes;
            const u64 chunk_last  = chunk.end() * page_bytes;

            arch::interrupt_spinlock_guard guard(_mmap_lock);

            for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
                if (!it->unloading || it->unload_owner != owner ||
                    it->end() <= chunk_first || it->base >= chunk_last)
                    continue;

                const u64 drop_from = it->base < chunk_first ? chunk_first : it->base;
                const u64 drop_to   = it->end() > chunk_last ? chunk_last : it->end();

                for (u64 virt = drop_from; virt < drop_to; virt += page_bytes) {
                    _address_space.unmap(virt);
                    mm::address_space::invalidate(virt);
                }

                it->backing->unmap_range(
                    it->region_page + (drop_from - it->base) / page_bytes,
                    static_cast<usz>((drop_to - drop_from) / page_bytes));
            }
        });

        // Detach the reservations in one pass so readers never see a
        // half-removed list; node teardown happens outside the lock.
        mmap_region* removed = nullptr;

        {
            arch::interrupt_spinlock_guard guard(_mmap_lock);

            mmap_region* prev = nullptr;
            mmap_region* it   = _mmap_regions;

            while (it != nullptr) {
                mmap_region* next = it->next;

                if (!it->unloading || it->unload_owner != owner) {
                    prev = it;
                    it   = next;

                    continue;
                }

                drop_backing(_mmap_regions, it);

                if (prev == nullptr)
                    _mmap_regions = next;
                else
                    prev->next = next;

                it->next = removed;
                removed  = it;
                it       = next;
            }
        }

        release_nodes(removed);
        release_nodes(spare);

        return 0;
    }

    i32 process::protect(u64 addr, usz len, map_protection prot) {
        if (!_address_space.attached() || len == 0 ||
            (addr % mm::phys_region::frame_size) != 0 ||
            static_cast<u64>(len) > ~u64{0} - mm::page_mask)
            return -EINVAL;

        const u64 page_bytes = mm::phys_region::frame_size;
        const u64 pages      = (static_cast<u64>(len) + mm::page_mask) / page_bytes;

        if (pages == 0 || pages > (u64{1} << 20) || pages > (~u64{0} / page_bytes))
            return -EINVAL;

        const u64 first = addr;
        const u64 last  = addr + pages * page_bytes;

        if (last < first || last > user_address_limit)
            return -EINVAL;

        const bool want_write = has(prot, map_protection::write);

        while (true) {
            usz  needed = 0;
            bool valid  = true;
            bool denied = false;

            {
                arch::interrupt_spinlock_guard guard(_mmap_lock);

                u64 cursor = first;

                mmap_region* it = _mmap_regions;

                while (cursor < last) {
                    while (it != nullptr && it->end() <= cursor) {
                        it = it->next;
                    }

                    if (it == nullptr || it->pending || it->base > cursor) {
                        valid = false;

                        break;
                    }

                    const u64 end = it->end() < last ? it->end() : last;
                    if (end <= cursor) {
                        valid = false;

                        break;
                    }

                    if (want_write && !permits_write(*it))
                        denied = true;

                    if (cursor > it->base)
                        ++needed;

                    if (end < it->end())
                        ++needed;

                    cursor = end;
                    it     = it->next;
                }
            }

            if (!valid)
                return -EINVAL;

            if (denied)
                return -EACCES;

            mmap_region* spare = nullptr;

            usz spare_count = 0;

            while (spare_count < needed) {
                mmap_region* node = alloc_region();
                if (node == nullptr) {
                    release_nodes(spare);

                    return -ENOMEM;
                }

                node->next = spare;
                spare      = node;

                ++spare_count;
            }

            bool valid_surgery = true;
            bool write_denied  = false;
            bool retry         = false;
            bool success       = false;

            // Record the new protection in the VMA list before touching any
            // PTE.  The PTE pass below drops _mmap_lock between bounded
            // batches, so a write fault can land after its page was made
            // read-only but before the region list is updated.  Updating the
            // regions first makes cow_fault's `has(vma->prot, write)` check
            // re-validate against the new protection instead of the old
            // writable one, so it refuses to re-install a writable PTE.
            {
                arch::interrupt_spinlock_guard guard(_mmap_lock);

                usz current_needed = 0;
                u64 cursor         = first;

                mmap_region* it = _mmap_regions;

                while (cursor < last) {
                    while (it != nullptr && it->end() <= cursor) {
                        it = it->next;
                    }

                    if (it == nullptr || it->pending || it->base > cursor) {
                        valid_surgery = false;

                        break;
                    }

                    const u64 end = it->end() < last ? it->end() : last;
                    if (end <= cursor) {
                        valid_surgery = false;

                        break;
                    }

                    if (want_write && !permits_write(*it)) {
                        write_denied = true;

                        break;
                    }

                    if (cursor > it->base)
                        ++current_needed;

                    if (end < it->end())
                        ++current_needed;

                    cursor = end;
                    it     = it->next;
                }

                if (!valid_surgery) {
                    success = false;
                }
                else if (write_denied) {
                    success = false;
                }
                else if (current_needed > spare_count) {
                    retry = true;
                }
                else {
                    cursor = first;
                    it     = _mmap_regions;

                    while (cursor < last) {
                        while (it != nullptr && it->end() <= cursor) {
                            it = it->next;
                        }

                        const mmap_region source = *it;

                        const u64  end    = source.end() < last ? source.end() : last;
                        const u64  middle = cursor > source.base ? cursor : source.base;
                        const bool left   = middle > source.base;
                        const bool right  = end < source.end();

                        mmap_region* middle_node = it;
                        mmap_region* right_node  = nullptr;
                        auto         take_spare  = [&]() {
                            mmap_region* node = spare;

                            spare      = spare->next;
                            node->next = nullptr;

                            --spare_count;

                            return node;
                        };

                        if (left) {
                            middle_node = take_spare();

                            if (right) {
                                right_node = take_spare();

                                fill_region_segment(it, source, source.base, middle,
                                                    source.prot, source.holds_ref, false,
                                                    middle_node);
                                fill_region_segment(middle_node, source, middle, end,
                                                    prot, false, false, right_node);
                                fill_region_segment(right_node, source, end, source.end(),
                                                    source.prot, false, false,
                                                    source.next);
                            }
                            else {
                                fill_region_segment(it, source, source.base, middle,
                                                    source.prot, source.holds_ref, false,
                                                    middle_node);
                                fill_region_segment(middle_node, source, middle, end,
                                                    prot, false, false, source.next);
                            }
                        }
                        else {
                            if (right) {
                                right_node = take_spare();

                                fill_region_segment(middle_node, source, middle, end,
                                                    prot, source.holds_ref, false,
                                                    right_node);
                                fill_region_segment(right_node, source, end, source.end(),
                                                    source.prot, false, false,
                                                    source.next);
                            }
                            else {
                                fill_region_segment(middle_node, source, middle, end,
                                                    prot, source.holds_ref, false,
                                                    source.next);
                            }
                        }

                        cursor = end;
                        it = right_node != nullptr ? right_node->next : middle_node->next;
                    }

                    success = true;
                }
            }

            if (!success) {
                release_nodes(spare);

                if (write_denied)
                    return -EACCES;

                if (retry)
                    continue;

                return -EINVAL;
            }

            i32 status = 0;

            // Change page-table permissions one bounded batch at a time now
            // that every affected region already carries `prot`.
            for_each_mmap_chunk(first / page_bytes, pages, [&](const mmap_chunk& chunk) {
                if (status != 0)
                    return;

                const u64 chunk_first = chunk.first * page_bytes;
                const u64 chunk_last  = chunk.end() * page_bytes;

                arch::interrupt_spinlock_guard guard(_mmap_lock);

                u64 cursor = chunk_first;

                mmap_region* it = _mmap_regions;

                while (cursor < chunk_last) {
                    while (it != nullptr && it->end() <= cursor) {
                        it = it->next;
                    }

                    if (it == nullptr || it->pending || it->base > cursor) {
                        status = -EINVAL;

                        return;
                    }

                    const u64 end = it->end() < chunk_last ? it->end() : chunk_last;
                    if (end <= cursor) {
                        status = -EINVAL;

                        return;
                    }

                    const u64 middle = cursor > it->base ? cursor : it->base;
                    const usz page   = static_cast<usz>((middle - it->base) / page_bytes +
                                                        it->region_page);
                    const usz count  = static_cast<usz>((end - middle) / page_bytes);

                    for (usz offset = 0; offset < count; ++offset) {
                        const u64 virt = middle + offset * page_bytes;

                        if (_address_space.translate(virt) == mm::address_space::invalid)
                            continue;

                        auto flags = pte_flags(it->prot);

                        if (!it->shared && has(it->prot, map_protection::write) &&
                            !it->backing->uniquely_held(page + offset))
                            flags = static_cast<mm::mapping_flags>(
                                static_cast<u64>(flags) &
                                ~static_cast<u64>(mm::mapping_flags::writable));

                        if (!_address_space.protect(virt, 1, flags)) {
                            status = -ENOMEM;

                            return;
                        }
                    }

                    cursor = end;
                    it     = it->next;
                }
            });

            release_nodes(spare);

            // Fail-safe: the region list already records the new, tighter
            // protection, so a PTE write that fails part-way (out of memory,
            // or a racing munmap reserving a node) leaves some pages with
            // their old permissions.  A stale writable page still cannot
            // fault its write bit back — cow_fault sees the updated region —
            // and re-issuing mprotect finishes the walk.  Linux's
            // change_protection behaves the same way.
            return status;
        }
    }

    core::task<i32> process::msync(u64 addr, usz len, u32 flags) {
        const u64 page_bytes = mm::phys_region::frame_size;
        const u32 modes      = flags & (MS_SYNC | MS_ASYNC);

        if ((flags & ~(MS_SYNC | MS_ASYNC | MS_INVALIDATE)) != 0 ||
            (modes != MS_SYNC && modes != MS_ASYNC))
            co_return -EINVAL;

        if (len == 0 || (addr % page_bytes) != 0 ||
            static_cast<u64>(len) > ~u64{0} - mm::page_mask)
            co_return -EINVAL;

        const u64 pages = (static_cast<u64>(len) + mm::page_mask) / page_bytes;

        if (pages == 0 || pages > (u64{1} << 20) || pages > ~u64{0} / page_bytes)
            co_return -EINVAL;

        const u64 last = addr + pages * page_bytes;

        if (last < addr || last > user_address_limit)
            co_return -EINVAL;

        struct sync_request {
            mm::shptr<fs::open_file> file;
            mm::phys_region*         mapping = nullptr;
            u64                      offset  = 0;
            u64                      length  = 0;
        };

        auto collect = [&](sync_request* requests, usz capacity, usz& count) -> i32 {
            count               = 0;
            u64          cursor = addr;
            mmap_region* it     = _mmap_regions;
            while (cursor < last) {
                while (it != nullptr && it->end() <= cursor) {
                    it = it->next;
                }

                if (it == nullptr || it->pending || it->base > cursor)
                    return -EINVAL;

                const u64 end = it->end() < last ? it->end() : last;
                if (end <= cursor)
                    return -EINVAL;

                // Reserved past-EOF pages carry no file data: nothing to
                // write back, and their placeholder region is not the
                // file's mapping.
                if (it->beyond_eof) {
                    cursor = end;
                    it     = it->next;

                    continue;
                }

                if (it->shared) {
                    if (!it->file)
                        return -ENODEV;

                    const u64 delta = cursor - it->base;

                    if (it->file_offset > ~u64{0} - delta)
                        return -EOVERFLOW;

                    if (count == ~usz{0})
                        return -ENOMEM;

                    if (requests != nullptr && count < capacity) {
                        requests[count].file    = it->file;
                        requests[count].mapping = it->backing;
                        requests[count].offset  = it->file_offset + delta;
                        requests[count].length  = end - cursor;
                    }

                    ++count;
                }

                cursor = end;
                it     = it->next;
            }
            return 0;
        };

        struct sync_request* requests = nullptr;

        usz request_count = 0;

        while (true) {
            usz needed = 0;
            i32 result = 0;

            {
                arch::interrupt_spinlock_guard guard(_mmap_lock);

                result = collect(nullptr, 0, needed);
            }

            if (result < 0)
                co_return result;

            if (needed != 0) {
                if (needed > ~usz{0} / sizeof(sync_request))
                    co_return -ENOMEM;

                auto storage = mm::heap::alloc(needed * sizeof(sync_request));
                if (!storage)
                    co_return -ENOMEM;

                requests = reinterpret_cast<sync_request*>(storage.value);

                for (usz i = 0; i < needed; ++i) {
                    ::new (requests + i) sync_request{};
                }
            }

            usz actual = 0;

            {
                arch::interrupt_spinlock_guard guard(_mmap_lock);

                result = collect(requests, needed, actual);
            }

            if (result < 0) {
                for (usz i = 0; i < needed; ++i) {
                    requests[i].~sync_request();
                }

                if (requests != nullptr)
                    mm::heap::free(requests);

                co_return result;
            }

            if (actual == needed) {
                request_count = needed;

                break;
            }

            for (usz i = 0; i < needed; ++i) {
                requests[i].~sync_request();
            }

            if (requests != nullptr)
                mm::heap::free(requests);

            requests = nullptr;
        }

        i32 result = 0;

        for (usz i = 0; i < request_count; ++i) {
            auto contract = requests[i].file->parent()->as_mappable();
            if (!contract) {
                result = -ENODEV;

                break;
            }

            auto synced = co_await contract->sync_mapping(
                requests[i].mapping, requests[i].offset, requests[i].length, flags, {});
            if (!synced) {
                result = static_cast<i32>(error_errno(synced.error));

                break;
            }

            if (synced.value < 0) {
                result = static_cast<i32>(synced.value);

                break;
            }
        }

        for (usz i = 0; i < request_count; ++i) {
            requests[i].~sync_request();
        }

        if (requests != nullptr)
            mm::heap::free(requests);

        co_return result;
    }

    i32 process::msync_sync(u64 addr, usz len, u32 flags) {
        auto task = msync(addr, len, flags);

        task.resume();

        if (!task.done())
            return -EAGAIN;

        if (task.failed())
            return static_cast<i32>(error_errno(task.error()));

        return *task.value();
    }

    bool process::register_mapping(u64 base, usz pages, map_protection prot,
                                   mm::phys_region* region) {
        return register_mapping_range(base, pages, prot, region, 0, true);
    }

    bool process::register_mapping_range(u64 base, usz pages, map_protection prot,
                                         mm::phys_region* region, usz region_page,
                                         bool holds_ref) {
        // PTEs are the caller's job — exec segments, the user stack,
        // and the TLS block map their own — and so is adopting the
        // frames; this only files the VMA so fork and CoW see the
        // range.  The entry takes over `region`'s reference.
        if (region == nullptr || pages == 0)
            return false;

        auto* entry = alloc_region();
        if (entry == nullptr)
            return false;

        entry->base         = base;
        entry->pages        = pages;
        entry->mapped_pages = pages;
        entry->prot         = prot;
        entry->may_write    = mapping_may_write(false, nullptr);
        entry->demand_zero  = region->lazy();
        entry->holds_ref    = holds_ref;
        entry->backing      = region;
        entry->region_page  = region_page;

        const u64 bytes  = pages * mm::phys_region::frame_size;
        bool      linked = false;

        {
            arch::interrupt_spinlock_guard guard(_mmap_lock);
            astia_rlimit                   address_limit{};

            (void) get_rlimit(RLIMIT_AS, &address_limit);

            if (bytes <= address_limit.current &&
                _mapped_bytes <= address_limit.current - bytes) {
                _mapped_bytes += bytes;

                mmap_region** link = &_mmap_regions;

                while (*link != nullptr && (*link)->base < base) {
                    link = &(*link)->next;
                }

                entry->next = *link;
                *link       = entry;
                linked      = true;
            }
        }

        if (!linked)
            free_region(entry);

        return linked;
    }

    core::task<bool> process::clone_address_space_cow(process* child) {
        if (!_address_space.attached() || child == nullptr ||
            child->_address_space.attached() || child->_mmap_regions != nullptr)
            co_return false;

        mm::address_space map = mm::address_space::create();

        if (!map.valid())
            co_return false;

        clone_gate_guard serialized(_clone_gate);

        const u64 page_bytes = mm::phys_region::frame_size;

        mmap_region*  child_regions  = nullptr;
        mmap_region** child_tail     = &child_regions;
        u8*           saved_writable = nullptr;

        usz  saved_writable_capacity = 0;
        usz  cow_pages               = 0;
        u64  cursor                  = 0;
        bool have_cursor             = false;

        auto free_saved = [&]() {
            if (saved_writable != nullptr) {
                mm::heap::free(saved_writable);

                saved_writable          = nullptr;
                saved_writable_capacity = 0;
            }
        };

        auto grow_saved = [&](usz needed) {
            if (needed <= saved_writable_capacity)
                return true;

            usz capacity = saved_writable_capacity == 0 ? clone_saved_writable_unit
                                                        : saved_writable_capacity;

            while (capacity < needed) {
                if (capacity > ~usz{0} / 2) {
                    capacity = needed;

                    break;
                }

                capacity *= 2;
            }

            auto storage = mm::heap::alloc(capacity);
            if (!storage)
                return false;

            if (saved_writable != nullptr)
                mm::heap::free(saved_writable);

            saved_writable          = storage.value;
            saved_writable_capacity = capacity;

            return true;
        };

        auto rollback = [&](usz saved_count) {
            usz state_at = 0;

            for (mmap_region* it = child_regions; it != nullptr; it = it->next) {
                const bool cow = !it->shared && has(it->prot, map_protection::write);
                if (!cow)
                    continue;

                arch::interrupt_spinlock_guard guard(_mmap_lock);

                for (u64 page = 0; page < it->pages; ++page) {
                    if (state_at < saved_count && saved_writable[state_at] != 0) {
                        const u64 virt = it->base + page * page_bytes;
                        const u64 phys = it->backing->page_base(it->region_page + page);

                        if (phys != mm::allocator::invalid_frame &&
                            _address_space.translate(virt) == phys)
                            (void) _address_space.map(virt, phys, 1, pte_flags(it->prot));
                    }

                    ++state_at;
                }
            }

            while (child_regions != nullptr) {
                mmap_region* victim = child_regions;

                child_regions = victim->next;

                for (usz page = 0; page < victim->pages; ++page) {
                    (void) map.unmap(victim->base + page * page_bytes);
                }

                victim->backing->unmap_range(victim->region_page, victim->pages);

                if (victim->holds_ref)
                    victim->backing->release_ref();

                free_region(victim);
            }

            free_saved();
        };

        while (true) {
            auto* entry = alloc_region();
            if (entry == nullptr) {
                rollback(0);

                co_return false;
            }

            mmap_region* source = nullptr;

            bool pending         = false;
            bool needs_growth    = false;
            bool share_failed    = false;
            bool cow_overflow    = false;
            usz  entry_cow_pages = 0;

            {
                arch::interrupt_spinlock_guard guard(_mmap_lock);

                for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
                    if (have_cursor && it->base <= cursor)
                        continue;

                    source = it;

                    break;
                }

                if (source != nullptr) {
                    if (source->pending) {
                        pending = true;
                    }
                    else {
                        entry_cow_pages =
                            (!source->shared && has(source->prot, map_protection::write))
                                ? source->pages
                                : 0;
                        cow_overflow = entry_cow_pages > ~usz{0} - cow_pages;

                        if (!cow_overflow) {
                            if (cow_pages + entry_cow_pages > saved_writable_capacity) {
                                needs_growth = true;
                            }
                            else {
                                *entry           = *source;
                                entry->holds_ref = true;
                                entry->next      = nullptr;

                                if (!source->backing->share_range(source->region_page,
                                                                  source->pages))
                                    share_failed = true;
                            }
                        }
                    }
                }
            }

            if (pending) {
                free_region(entry);
                rollback(0);

                co_return false;
            }

            if (cow_overflow) {
                free_region(entry);
                rollback(0);

                co_return false;
            }

            if (needs_growth) {
                free_region(entry);

                if (!grow_saved(cow_pages + entry_cow_pages)) {
                    rollback(0);

                    co_return false;
                }

                continue;
            }

            if (share_failed) {
                free_region(entry);
                rollback(0);

                co_return false;
            }

            if (source == nullptr) {
                free_region(entry);

                break;
            }

            *child_tail = entry;
            child_tail  = &entry->next;
            cow_pages += entry_cow_pages;
            cursor      = entry->base;
            have_cursor = true;
        }

        // #886 guard: a child VMA that shares a page with its neighbour maps
        // the same virtual page twice, so the second base page map fails.  The list is
        // sorted by base, so adjacent ranges are the only overlap candidates;
        // name both ranges instead of failing with just a virtual address.
        {
            using fork_logs = astia::log::context<"proc">::child<"fork">;

            mmap_region* previous = nullptr;

            for (mmap_region* it = child_regions; it != nullptr; it = it->next) {
                const u64 end = it->base + static_cast<u64>(it->pages) * page_bytes;

                if (previous != nullptr) {
                    const u64 previous_end =
                        previous->base + static_cast<u64>(previous->pages) * page_bytes;

                    if (previous_end > it->base)
                        fork_logs::warning(
                            "vma ranges overlap: %llx-%llx then %llx-%llx",
                            static_cast<unsigned long long>(previous->base),
                            static_cast<unsigned long long>(previous_end),
                            static_cast<unsigned long long>(it->base),
                            static_cast<unsigned long long>(end));
                }

                previous = it;
            }
        }

        if (scheduler::runnable_ready())
            scheduler::yield();

        usz saved_count = 0;

        for (mmap_region* it = child_regions; it != nullptr; it = it->next) {
            const bool cow = !it->shared && has(it->prot, map_protection::write);

            const auto child_flags =
                pte_flags(cow ? static_cast<map_protection>(
                                    static_cast<u32>(it->prot) &
                                    ~static_cast<u32>(map_protection::write))
                              : it->prot);

            bool failed = false;

            for (usz first = 0; first < it->pages && !failed;) {
                const usz remaining = it->pages - first;
                const usz batch =
                    remaining < clone_page_batch ? remaining : clone_page_batch;

                {
                    arch::interrupt_spinlock_guard guard(_mmap_lock);

                    for (usz page = first; page < first + batch; ++page) {
                        const u64 virt = it->base + page * page_bytes;
                        const u64 phys = it->backing->page_base(it->region_page + page);

                        if (phys == mm::allocator::invalid_frame) {
                            if (cow)
                                saved_writable[saved_count++] = 0;

                            continue;
                        }

                        if (!map.map(virt, phys, 1, child_flags)) {
                            failed = true;

                            break;
                        }

                        if (cow) {
                            const bool writable =
                                _address_space.translate(virt) == phys &&
                                _address_space.writable(virt);

                            saved_writable[saved_count++] = writable ? 1 : 0;

                            if (writable &&
                                !_address_space.protect(virt, 1, child_flags)) {
                                failed = true;

                                break;
                            }
                        }
                    }
                }

                if (failed)
                    break;

                first += batch;
            }

            if (failed) {
                rollback(saved_count);

                co_return false;
            }
        }

        child->_address_space = static_cast<mm::address_space&&>(map);
        child->_mapped_bytes  = _mapped_bytes;
        child->_mmap_regions  = child_regions;

        constexpr i32 inherited_limits[] = {RLIMIT_NOFILE, RLIMIT_AS, RLIMIT_STACK,
                                            RLIMIT_FSIZE, RLIMIT_NPROC};

        for (const i32 resource : inherited_limits) {
            astia_rlimit limit{};

            if (get_rlimit(resource, &limit) == 0)
                (void) child->set_rlimit(resource, limit);
        }

        child->_tls_tcb    = _tls_tcb;
        child->_exec_image = _exec_image;

        free_saved();

        co_return true;
    }

    bool process::cow_fault(u64 addr, bool write) {
        // v1 repairs write faults on private writable mappings only:
        // reads land on present pages, and demand-paging/exec faults
        // stay fatal for now.  The user half runs to 0x800000000000 —
        // user_mmap_top is only the *placement* ceiling; the stack
        // and TLS blocks sit above it and still CoW.
        if (!_address_space.attached() || addr >= user_address_limit)
            return false;

        const u64 page_bytes = mm::phys_region::frame_size;

        arch::interrupt_spinlock_guard guard(_mmap_lock);
        mmap_region*                   vma = nullptr;

        for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
            if (!it->pending && it->covers(addr)) {
                vma = it;

                break;
            }
        }

        if (vma == nullptr) {
            return false; // not ours, or a genuine violation
        }

        // The range past the object's end is reserved but never populated:
        // the fault is a SIGBUS, which the signal path derives from the VMA.
        if (vma->beyond_eof)
            return false;

        const bool held         = vma->holds_ref; // captured before the split
        const u64  virt         = addr & ~(page_bytes - 1);
        const u64  page         = (virt - vma->base) / page_bytes;
        const usz  backing_page = vma->region_page + page;

        auto* back = vma->backing;

        if (vma->stack && _address_space.translate(virt) == mm::address_space::invalid)
            return grow_stack(vma, addr, write);

        if (vma->demand_zero &&
            _address_space.translate(virt) == mm::address_space::invalid) {
            if (!materialize_lazy_page(vma, virt, backing_page, write))
                return false;

            // A shared page now points at the backing frame, and a sole private
            // owner has its write bit back.  Only a shared private page falls
            // through to the ordinary CoW split below.
            if (vma->shared || !write || back->uniquely_held(backing_page))
                return true;
        }

        if (!write || vma->shared || !has(vma->prot, map_protection::write)) {
            return false; // not ours, or a genuine violation
        }

        const auto flags = pte_flags(vma->prot);

        if (back->destination_pinned(backing_page)) {
            // A device is filling this frame for a read the caller is
            // waiting on.  Splitting now would hand this faulting
            // instruction a fresh copy while the device keeps writing the
            // frame the operation pinned, so the read's bytes would land
            // where the caller can never see them.  Decline: writing into
            // a buffer an in-flight read is filling is a userspace race,
            // and a loud fault beats a silently lost read.
            return false;
        }

        if (back->uniquely_held(backing_page)) {
            // Sole mapper left among the sharers: the write bit comes
            // straight back, no copy.
            return _address_space.map(virt, back->page_base(backing_page), 1, flags);
        }

        // Allocate the VMA nodes before changing the PTE.  If either
        // allocation fails, the fault remains unresolved and the
        // original mapping is still valid; never leave a PTE pointing
        // at a copied page with no VMA to own it.
        auto* middle = alloc_region();
        if (middle == nullptr)
            return false;

        mmap_region* right = nullptr;

        if (page + 1 < vma->pages) {
            right = alloc_region();
            if (right == nullptr) {
                free_region(middle);

                return false;
            }
        }

        auto* copy = back->copy_page(backing_page);
        if (copy == nullptr) {
            free_region(right);
            free_region(middle);

            return false; // out of frames: stay fatal
        }

        if (!_address_space.map(virt, copy->base(), 1, flags)) {
            copy->release();
            free_region(right);
            free_region(middle);

            return false;
        }

        if (!back->unmap_range(backing_page, 1)) {
            (void) _address_space.map(virt, back->page_base(backing_page), 1, flags);
            copy->release();
            free_region(right);
            free_region(middle);

            return false;
        }

        // Split the VMA around the copied page, Linux-style: the page
        // itself becomes the copy's sole mapping, the flanks keep the
        // shared backing.  Both new nodes are allocated before the
        // list is touched.
        const u64 old_base        = vma->base;
        const usz old_pages       = vma->pages;
        const usz old_mapped      = vma->mapped_pages;
        const usz old_frontier    = old_pages - old_mapped;
        const usz old_region_page = vma->region_page;
        const u64 old_offset      = vma->file_offset;

        mmap_region* old_next = vma->next;

        middle->base         = virt;
        middle->pages        = 1;
        middle->prot         = vma->prot;
        middle->stack        = vma->stack;
        middle->demand_zero  = vma->demand_zero;
        middle->beyond_eof   = vma->beyond_eof;
        middle->mapped_pages = 1;
        middle->holds_ref    = true; // sole owner of the copy
        middle->backing      = copy;
        middle->region_page  = 0;
        middle->file         = vma->file;
        middle->file_offset  = old_offset + (virt - old_base);

        if (right != nullptr) {
            right->base         = virt + page_bytes;
            right->pages        = old_pages - page - 1;
            right->prot         = vma->prot;
            right->stack        = vma->stack;
            right->demand_zero  = vma->demand_zero;
            right->beyond_eof   = vma->beyond_eof;
            right->mapped_pages = old_pages - page - 1;
            right->holds_ref    = false;
            right->backing      = vma->backing;
            right->region_page  = old_region_page + page + 1;
            right->file         = vma->file;
            right->file_offset  = old_offset + (right->base - old_base);
            right->next         = old_next;
            middle->next        = right;
        }
        else {
            middle->next = old_next;
        }

        if (page > 0) {
            // This entry becomes the left flank, keeping the group's
            // backing reference.
            vma->pages        = page;
            vma->mapped_pages = page > old_frontier ? page - old_frontier : 0;
            vma->next         = middle;
        }
        else {
            // The fault hit the first page: the entry becomes the
            // middle owning the copy and stops covering `back`, so its
            // reference (if this node carries one) needs a new owner.
            vma->base         = middle->base;
            vma->pages        = 1;
            vma->stack        = middle->stack;
            vma->mapped_pages = 1;
            vma->holds_ref    = true; // this node now owns `copy`
            vma->backing      = middle->backing;
            vma->region_page  = 0;
            vma->file         = middle->file;
            vma->file_offset  = middle->file_offset;
            vma->next         = middle->next;

            free_region(middle);

            if (held) {
                // A surviving covering sibling that carries no
                // reference inherits this one (siblings split from one
                // mapping share a single reference); when every survivor
                // already holds its own — the per-reference siblings a
                // fork clones — or none survives, the reference dies
                // with this node's coverage of `back`.
                mmap_region* heir = nullptr;

                // Every survivor, not just the neighbours: a split
                // separates the flanks of one backing with the copied
                // page's node (see drop_backing).
                for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
                    if (it->backing != back || it->holds_ref)
                        continue;

                    heir = it;

                    break;
                }

                if (heir != nullptr)
                    heir->holds_ref = true;
                else
                    back->release_ref();
            }
        }

        return true;
    }

    bool process::fault_is_bus(u64 addr) {
        if (!_address_space.attached() || addr >= user_address_limit)
            return false;

        arch::interrupt_spinlock_guard guard(_mmap_lock);

        for (mmap_region* it = _mmap_regions; it != nullptr; it = it->next) {
            if (!it->pending && it->covers(addr))
                return it->beyond_eof;
        }

        return false;
    }
} // namespace astia::proc
