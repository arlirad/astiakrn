#include "dl.hpp"

#include <astia/log.hpp>
#include <astia/memory.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/share.hpp>
#include <astia/rcu/tree.hpp>
#include <astia/rcu/vector.hpp>

#include "dl_address_space.hpp"
#include "dl_registry.hpp"
#include "exec/hooks.hpp"
#include "proc/events.hpp"
#include "proc/process.hpp"

#include <new>

namespace astia::dl {
    namespace {
        using proc::map_protection;
        using proc::process;

        /// Images the registry can hold at once.
        constexpr u32 max_images = 24;

        /// Every image is placed on this boundary, so any PT_LOAD `p_align`
        /// up to it keeps its congruence.  Eight MiB leaves room for at least
        /// four 2 MiB images; below that the per-image rounding would allow
        /// too few (the A10's 3 MiB gap would fit exactly one).  Fall back to
        /// the common 64 KiB PT_LOAD alignment on those ports; images asking
        /// for a larger `p_align` are refused by map_span().
        constexpr u64 dynamic_image_gap =
            proc::user_dynamic_image_last - proc::user_dynamic_image_first;
        constexpr u64 alignment = dynamic_image_gap >= 8_mib ? 2_mib : 64_kib;

        mm::shptr<image> g_images[max_images]{};
        u32              g_image_count = 0;

        /// One allocator owns the whole dynamic-image gap.  Holes left by a
        /// non-LIFO unload are reused before the high-water mark advances, so
        /// churn cannot permanently walk the range.  `g_lock` serialises every
        /// reserve/release; the loader itself is serialised by `g_loading`.
        constinit detail::address_range_allocator<max_images> g_address_space{
            proc::user_dynamic_image_first, proc::user_dynamic_image_last, alignment};

        bool           g_loading = false;
        core::spinlock g_lock;

        using binding      = detail::binding<mm::shptr<image>>;
        using binding_list = rcu::vector<mm::shptr<binding>, 8>;
        using row_registry = rcu::tree<u64, mm::shptr<binding_list>>;

        alignas(row_registry) u8 g_rows_storage[sizeof(row_registry)];
        row_registry* g_rows = nullptr;

        u64 page_align_up(u64 value) {
            const u64 page = mm::phys_region::frame_size;

            return (value + page - 1) & ~(page - 1);
        }

        u64 page_align_down(u64 value) {
            const u64 page = mm::phys_region::frame_size;

            return value & ~(page - 1);
        }

        /// Translate typed ELF segment flags to the kernel's mapping
        /// vocabulary.  The two bit orders are deliberately different.
        map_protection protection_of(elf_segment_flag flags) {
            map_protection prot = map_protection::none;

            if (has(flags, elf_segment_flag::read))
                prot = prot | map_protection::read;

            if (has(flags, elf_segment_flag::write))
                prot = prot | map_protection::write;

            if (has(flags, elf_segment_flag::execute))
                prot = prot | map_protection::exec;

            return prot;
        }

        mm::shptr<image> find_image(u64 mount, u64 inode, u64 size) {
            for (u32 i = 0; i < g_image_count; ++i) {
                auto& value = g_images[i];

                if (value && value->ident_mount == mount && value->ident_inode == inode &&
                    value->ident_size == size)
                    return value;
            }

            return {};
        }

        mm::shptr<binding_list> find_row(process* owner) {
            if (g_rows == nullptr || owner == nullptr)
                return {};

            auto found = g_rows->retain(reinterpret_cast<u64>(owner));

            return found ? static_cast<mm::shptr<binding_list>&&>(found.value)
                         : mm::shptr<binding_list>{};
        }

        mm::shptr<binding_list> make_row(process* owner) {
            auto existing = find_row(owner);
            if (existing)
                return existing;

            auto list = mm::share<binding_list>();
            if (!list)
                return {};

            if (!g_rows->insert(reinterpret_cast<u64>(owner), 0, list))
                return find_row(owner);

            return list;
        }

        /// Remove an image whose last mapping is gone.  The registry's
        /// reference is dropped here; the caller's handle keeps the object
        /// alive until it goes out of scope.
        void unlink_image(image* value) {
            for (u32 i = 0; i < g_image_count; ++i) {
                if (g_images[i].get() != value)
                    continue;

                g_images[i]                 = g_images[g_image_count - 1];
                g_images[g_image_count - 1] = {};

                --g_image_count;
                (void) g_address_space.release({value->base, value->reserved});
                break;
            }
        }

        void release_items(const mm::shptr<binding_list>& list) {
            if (!list)
                return;

            binding_list::reader reader(*list);

            for (u32 i = 0; i < reader.size(); ++i) {
                auto* img = reader[i]->img.get();

                if (--img->map_count == 0)
                    unlink_image(img);
            }
        }

        void drop_ref(image* value) {
            core::spinlock_guard guard(g_lock);

            if (--value->map_count == 0)
                unlink_image(value);
        }

        struct load_context {
            mm::shptr<fs::open_file>    file;
            core::cltoken               token;
            detail::address_reservation reservation{};
            mm::phys_region*            region = nullptr;
            u64                         base   = 0;
            u64                         mapped = 0;
            usz                         span   = 0;
        };

        void* map_span(void* opaque, u64 hint, usz size, usz align, bool fixed) {
            auto& context = *static_cast<load_context*>(opaque);

            astia::log::context<"dl">::info(
                "map_span hint=%llx size=%llx align=%llx fixed=%u",
                static_cast<unsigned long long>(hint),
                static_cast<unsigned long long>(size),
                static_cast<unsigned long long>(align), fixed ? 1u : 0u);

            // A PT_LOAD p_align above the port's image alignment cannot be
            // honoured: on a small-gap port that alignment is 64 KiB, so the
            // loader's images must keep p_align <= 64 KiB.
            if (context.region != nullptr || size == 0 || align == 0 ||
                (align & (align - 1)) != 0 || fixed || align > alignment ||
                hint > ~u64{0} - static_cast<u64>(size))
                return nullptr;

            detail::address_reservation reservation{};

            {
                core::spinlock_guard guard(g_lock);

                reservation = g_address_space.reserve(static_cast<u64>(size) + hint);
            }

            if (!reservation.valid()) {
                astia::log::context<"dl">::error(
                    "map_span reserve failed hint=%llx size=%llx",
                    static_cast<unsigned long long>(hint),
                    static_cast<unsigned long long>(size));

                return nullptr;
            }

            astia::log::context<"dl">::info(
                "map_span reserved base=%llx span=%llx",
                static_cast<unsigned long long>(reservation.base),
                static_cast<unsigned long long>(reservation.span));

            const u64 pages = (static_cast<u64>(size) + mm::phys_region::frame_size - 1) /
                              mm::phys_region::frame_size;

            // Frames materialize page by page as the loader writes the file
            // contents, so an image never needs one contiguous physical run
            // (whose aligned buddy block is what a fragmented allocator
            // eventually fails to find).
            auto* region = mm::phys_region::create_lazy(static_cast<usz>(pages));

            if (region == nullptr) {
                core::spinlock_guard guard(g_lock);

                (void) g_address_space.release(reservation);

                return nullptr;
            }

            context.reservation = reservation;
            context.region      = region;
            context.base        = reservation.base;
            context.mapped      = context.base + hint;
            context.span        = size;

            return reinterpret_cast<void*>(context.mapped);
        }

        /// Write SOURCE at ADDRESS inside the image, materializing the pages.
        bool write_span(load_context& context, u64 address, const u8* source,
                        usz length) {
            if (address < context.mapped || address - context.mapped > context.span ||
                length > context.span - (address - context.mapped))
                return false;

            usz       offset     = static_cast<usz>(address - context.mapped);
            const usz page_bytes = mm::phys_region::frame_size;

            while (length != 0) {
                const usz page   = offset / page_bytes;
                const usz within = offset % page_bytes;
                usz       take   = page_bytes - within;

                if (take > length)
                    take = length;

                if (!context.region->ensure_page(page, true))
                    return false;

                auto* destination = static_cast<u8*>(context.region->page_direct(page));
                if (destination == nullptr)
                    return false;

                memcpy(destination + within, source, take);

                source += take;
                offset += take;
                length -= take;
            }

            return true;
        }

        bool copy_span(void* opaque, u64 address, span<const u8> source) {
            auto& context = *static_cast<load_context*>(opaque);

            return write_span(context, address, source.data(), source.size());
        }

        void unmap_span(void* opaque, void*, usz) {
            auto& context = *static_cast<load_context*>(opaque);

            if (context.region != nullptr) {
                context.region->release();

                context.region = nullptr;
            }

            if (context.reservation.valid()) {
                core::spinlock_guard guard(g_lock);

                (void) g_address_space.release(context.reservation);

                context.reservation = {};
            }
        }

        core::task<i64> read_span(void* opaque, span<u8> destination, u64 offset) {
            auto& context = *static_cast<load_context*>(opaque);

            auto result =
                co_await context.file->read_exact(destination, offset, context.token);
            if (!result)
                co_return result.error;

            co_return result.value;
        }

        core::task<i64> read_to_span(void* opaque, u64 address, usz length, u64 offset) {
            auto& context = *static_cast<load_context*>(opaque);

            if (address < context.mapped || address - context.mapped > context.span ||
                length > context.span - (address - context.mapped))
                co_return error_t::efault;

            usz       position   = static_cast<usz>(address - context.mapped);
            const usz page_bytes = mm::phys_region::frame_size;
            usz       remaining  = length;

            while (remaining != 0) {
                const usz page   = position / page_bytes;
                const usz within = position % page_bytes;
                usz       take   = page_bytes - within;

                if (take > remaining)
                    take = remaining;

                if (!context.region->ensure_page(page, true))
                    co_return error_t::enomem;

                auto* destination = static_cast<u8*>(context.region->page_direct(page));
                if (destination == nullptr)
                    co_return error_t::enomem;

                auto result = co_await context.file->read_exact(
                    span<u8>(destination + within, take), offset, context.token);
                if (!result)
                    co_return result.error;

                offset += take;
                position += take;
                remaining -= take;
            }

            co_return length;
        }

        core::task<mm::shptr<image>> load_image(mm::shptr<fs::open_file> file, u64 mount,
                                                u64 inode, u64 size, core::cltoken token,
                                                bool defer_symbols) {
            auto value = mm::share<image>();
            if (!value)
                co_return error_t::enomem;

            load_context context{static_cast<mm::shptr<fs::open_file>&&>(file), token};

            elf::loader::async_env environment{&context,  map_span,  nullptr,
                                               read_span, copy_span, unmap_span};

            environment.read_to             = read_to_span;
            environment.defer_symbol_relocs = defer_symbols;

            auto loaded = co_await elf::loader::load_executable_stream(environment, size);
            if (!loaded) {
                unmap_span(&context, nullptr, 0);

                co_return loaded.error;
            }

            auto& result = loaded.value;

            if (result.nsegs == 0 || result.phdr_vaddr == 0 || result.interp_size != 0) {
                unmap_span(&context, nullptr, 0);

                co_return error_t::einval;
            }

            auto* region = context.region;
            if (region == nullptr) {
                unmap_span(&context, nullptr, 0);

                co_return error_t::enomem;
            }

            context.region = nullptr; // ownership moves to the image

            const u64 span_start = reinterpret_cast<u64>(result.base) - result.load_bias;
            const u64 page_bytes = mm::phys_region::frame_size;

            value->region      = region;
            value->base        = result.load_bias;
            value->span        = result.size;
            value->entry       = reinterpret_cast<u64>(result.entry);
            value->phdr        = result.phdr_vaddr;
            value->phnum       = result.phnum;
            value->phent       = result.phent;
            value->ident_mount = mount;
            value->ident_inode = inode;
            value->ident_size  = size;

            bool valid = true;

            for (u32 i = 0; i < result.nsegs; ++i) {
                const auto& source = result.segs[i];

                // lld emits empty PT_LOADs (filesz = memsz = 0) for padding;
                // they describe no pages and must not become VMAs.
                if (source.memsz == 0)
                    continue;

                const u64 start = page_align_down(source.vaddr);
                const u64 end   = page_align_up(source.vaddr + source.memsz);

                if (end <= start || start < span_start ||
                    (start - span_start) % page_bytes != 0 || end - start > result.size ||
                    value->segment_count == elf::loader::max_segments) {
                    valid = false;

                    break;
                }

                const auto flags = mapper<elf_segment_flag>::from(source.flags);
                if (!flags) {
                    valid = false;

                    break;
                }

                value->segments[value->segment_count++] = {
                    start,
                    end - start,
                    protection_of(flags.value),
                    static_cast<u32>((start - span_start) / page_bytes),
                };
            }

            if (!valid || value->segment_count == 0) {
                region->release();
                unmap_span(&context, nullptr, 0);

                co_return error_t::einval;
            }

            value->reserved = context.reservation.span;

            co_return value;
        }

        bool map_into(process& target, image* value) {
            const u64 page_bytes = mm::phys_region::frame_size;
            u32       mapped     = 0;

            for (; mapped < value->segment_count; ++mapped) {
                auto& item = value->segments[mapped];

                const auto pages = static_cast<usz>(item.bytes / page_bytes);

                if (!value->region->share_range(item.region_page, pages))
                    break;

                if (!target.map_shared_range(
                        value->base + item.vaddr, pages, item.prot, value->region,
                        item.region_page, proc::has(item.prot, map_protection::write))) {
                    value->region->release_range(item.region_page, pages);
                    break;
                }
            }

            if (mapped == value->segment_count)
                return true;

            for (u32 i = 0; i < mapped; ++i) {
                (void) target.unmap(value->base + value->segments[i].vaddr,
                                    value->segments[i].bytes);
            }

            return false;
        }
    } // namespace

    namespace {
        core::task<exec::interpreter_info> load_for_exec(process&    target,
                                                         const char* path) {
            if (path == nullptr)
                co_return error_t::einval;

            auto opened = co_await fs::open_path(path);

            if (!opened || !opened.value)
                co_return error_t::enoent;

            auto file = opened.value;

            if (file->size() <= 0)
                co_return error_t::einval;

            auto mapped = co_await map(target, file, 0, /*defer_symbols=*/false);
            if (!mapped)
                co_return mapped.error;

            co_return exec::interpreter_info{mapped.value.base, mapped.value.entry};
        }

        bool adopt_bindings(process& target, process& staging) {
            return adopt(target, staging);
        }
    } // namespace

    bool init() {
        if (g_rows == nullptr)
            g_rows = ::new (g_rows_storage) row_registry;

        if (!exec::register_hooks({&load_for_exec, &adopt_bindings}))
            return false;

        proc::events::teardown::add("dl", core::hook::priority::late,
                                    [](proc::process& target) {
                                        release(target);

                                        return core::hook::outcome::pass;
                                    });
        proc::events::forked::add("dl", core::hook::priority::normal,
                                  [](proc::process& child, proc::process& parent) {
                                      return clone(child, parent)
                                                 ? core::hook::outcome::pass
                                                 : core::hook::outcome::stop;
                                  });

        return true;
    }

    core::task<info> map(process& target, mm::shptr<fs::open_file> file, u32 flags,
                         bool defer_symbols) {
        if (flags != 0)
            co_return error_t::einval;

        if (!file)
            co_return error_t::ebadf;

        if (!fs::open_file_readable(file->flags()))
            co_return error_t::eacces;

        const long size = file->size();
        if (size <= 0)
            co_return error_t::einval;

        const u64 mount = reinterpret_cast<u64>(file->mount_owner());
        const u64 inode = file->parent() ? file->parent()->inode() : 0;

        mm::shptr<image> value;

        info    existing{};
        error_t pending = error_t::enone;

        bool found = false;

        bool created = false;

        {
            core::spinlock_guard guard(g_lock);

            auto row = find_row(&target);
            if (row) {
                binding_list::reader reader(*row);

                for (u32 i = 0; i < reader.size(); ++i) {
                    const auto& item = reader[i];

                    if (item->img->ident_mount != mount ||
                        item->img->ident_inode != inode ||
                        item->img->ident_size != static_cast<u64>(size))
                        continue;

                    (void) item->handles.fetch_add(1, memory_order::acq_rel);

                    existing = info{item->img->base, item->img->span,  item->img->entry,
                                    item->img->phdr, item->img->phnum, item->img->phent};
                    found    = true;

                    break;
                }
            }

            if (!found) {
                value = find_image(mount, inode, static_cast<u64>(size));
                if (value) {
                    if (value->loading)
                        pending = error_t::eagain;
                    else
                        ++value->map_count;
                }
                else if (g_loading || g_image_count == max_images) {
                    pending = error_t::eagain;
                }
                else {
                    g_loading = true;
                    created   = true;
                }
            }
        }

        if (found)
            co_return existing;

        if (pending != error_t::enone)
            co_return pending;

        if (created) {
            auto loaded = co_await load_image(file, mount, inode, static_cast<u64>(size),
                                              target.io_token(), defer_symbols);
            if (!loaded) {
                {
                    core::spinlock_guard guard(g_lock);

                    g_loading = false;
                }

                co_return loaded.error;
            }

            value = loaded.value;

            const u64 advance = value->reserved;

            mm::phys_region* rejected = nullptr;

            {
                core::spinlock_guard guard(g_lock);

                g_loading = false;

                if (g_image_count == max_images || advance == 0) {
                    (void) g_address_space.release({value->base, advance});

                    rejected = value->region;
                }
                else {
                    value->map_count          = 1;
                    value->loading            = false;
                    g_images[g_image_count++] = value;
                }
            }

            if (rejected != nullptr) {
                rejected->release();

                co_return error_t::enomem;
            }
        }

        if (!map_into(target, value.get())) {
            drop_ref(value.get());

            co_return error_t::enomem;
        }

        bool bound = false;

        {
            core::spinlock_guard guard(g_lock);

            auto list = find_row(&target);
            if (!list)
                list = make_row(&target);

            if (list) {
                auto item = mm::share<binding>(value, value->base, 1);
                if (item) {
                    binding_list::writer writer(*list);

                    bound = writer.push_back(item);
                }
            }
        }

        if (!bound) {
            for (u32 i = 0; i < value->segment_count; ++i) {
                (void) target.unmap(value->base + value->segments[i].vaddr,
                                    value->segments[i].bytes);
            }

            drop_ref(value.get());

            co_return error_t::enospc;
        }

        co_return info{value->base, value->span,  value->entry,
                       value->phdr, value->phnum, value->phent};
    }

    i64 unmap(process& target, u64 base) {
        mm::shptr<image>        value;
        mm::shptr<binding>      selected;
        mm::shptr<binding_list> list;

        {
            core::spinlock_guard guard(g_lock);

            list = find_row(&target);
            if (!list)
                return -EINVAL;

            binding_list::reader reader(*list);

            for (u32 i = 0; i < reader.size(); ++i) {
                if (reader[i]->base != base)
                    continue;

                selected = reader[i];

                break;
            }

            if (!selected)
                return -EINVAL;

            const u32 previous = selected->handles.fetch_sub(1, memory_order::acq_rel);
            if (previous == 0) {
                (void) selected->handles.fetch_add(1, memory_order::acq_rel);

                return -EINVAL;
            }

            if (previous > 1)
                return 0;

            value = selected->img;

            binding_list::writer writer(*list);

            if (!writer.erase([&](const mm::shptr<binding>& item) {
                    return item.get() == selected.get();
                })) {
                (void) selected->handles.fetch_add(1, memory_order::acq_rel);

                return -EINVAL;
            }
        }

        for (u32 i = 0; i < value->segment_count; ++i) {
            (void) target.unmap(value->base + value->segments[i].vaddr,
                                value->segments[i].bytes);
        }

        drop_ref(value.get());

        return 0;
    }

    void release(process& target) {
        core::spinlock_guard guard(g_lock);

        auto list = find_row(&target);
        if (!list)
            return;

        release_items(list);

        mm::shptr<binding_list> removed;

        (void) g_rows->remove(reinterpret_cast<u64>(&target), removed);
    }

    bool adopt(process& target, process& staging) {
        core::spinlock_guard guard(g_lock);

        if (&target == &staging)
            return true;

        auto source      = find_row(&staging);
        auto destination = find_row(&target);

        bool source_empty = true;

        if (source) {
            binding_list::reader source_reader(*source);

            source_empty = source_reader.size() == 0;
        }

        if (source_empty) {
            if (destination) {
                release_items(destination);

                mm::shptr<binding_list> removed;

                (void) g_rows->remove(reinterpret_cast<u64>(&target), removed);
            }

            return true;
        }

        if (!g_rows->insert_or_assign(reinterpret_cast<u64>(&target), 0, source))
            return false;

        if (destination)
            release_items(destination);

        mm::shptr<binding_list> removed;

        (void) g_rows->remove(reinterpret_cast<u64>(&staging), removed);

        return true;
    }

    bool clone(process& child, process& parent) {
        core::spinlock_guard guard(g_lock);

        auto source = find_row(&parent);
        if (!source)
            return true;

        binding_list::reader reader(*source);

        if (reader.size() == 0)
            return true;

        if (find_row(&child))
            return false;

        auto destination = mm::share<binding_list>();
        if (!destination)
            return false;

        bool ok = true;

        {
            binding_list::writer writer(*destination);

            for (u32 i = 0; i < reader.size(); ++i) {
                auto item = reader[i];
                auto copy = mm::share<binding>(item->img, item->base, 1);

                if (!copy || !writer.push_back(copy)) {
                    ok = false;

                    break;
                }

                ++item->img->map_count;
            }
        }

        if (!ok) {
            release_items(destination);

            return false;
        }

        if (!g_rows->insert(reinterpret_cast<u64>(&child), 0, destination)) {
            release_items(destination);

            return false;
        }

        return true;
    }

    image::~image() {
        if (region != nullptr)
            region->release();
    }
} // namespace astia::dl
