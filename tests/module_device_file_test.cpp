#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/core/resume_queue.hpp>
#include <astia/dev/blk/blkdev.hpp>
#include <astia/dev/device_file.hpp>
#include <astia/fs.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/share.hpp>
#include <astia/module.hpp>

#include "../src/mod/module.hpp"
#include "arena.hpp"
#include "support/test.hpp"
#include <sys/mman.h>

#include <cstdint>
#include <cstring>
using astia::operator""_kib;

extern "C" void* astia_task_context_get();
extern "C" void* astia_task_context_set(void* value);

#if defined(__clang__)
#define ASTIA_NO_SANITIZE_FUNCTION __attribute__((no_sanitize("function")))
#else
#define ASTIA_NO_SANITIZE_FUNCTION
#endif

extern unsigned char module_device_file_blob[];
extern unsigned int  module_device_file_blob_len;

extern "C" int device_file_lifetime_probe();

namespace astia::proc {
    mm::shptr<fs::open_file> controlling_terminal() {
        return {};
    }
} // namespace astia::proc

namespace astia::proc {
    class process;

    process* current_process() {
        return nullptr;
    }
} // namespace astia::proc

namespace {
    using astia::u32;
    using astia::u64;
    using astia::u8;

    alignas(16) u8 module_device_file_heap_storage[256_kib];

    bool no_mapping(u64, u64) {
        return true;
    }

    class lifetime_block final : public astia::dev::blk::blkdev {
        public:
        explicit lifetime_block(const char* name) : blkdev(name, 4096, 512) {}

        protected:
        long read_blocks(void* buffer, u32 length, u64) override {
            if (buffer != nullptr)
                __builtin_memset(buffer, 0, length);

            return length;
        }

        long write_blocks(const void*, u32 length, u64) override {
            return length;
        }
    };

    struct loader_state {
        unsigned mapped   = 0;
        unsigned unmapped = 0;
        void*    dso      = nullptr;
    };

    astia::mm::shptr<astia::dev::device_file> module_file;
    astia::fs::device_node_handle             module_handle{};
    char module_name[astia::fs::max_device_node_name]{};

    void initialize_runtime() {
        static bool initialized = false;
        if (initialized)
            return;

        astia_test::map_arena();

        astia::mm::memory_map map;

        map.add(astia_test::arena_base, astia_test::arena_size,
                astia::mm::memory_type::usable);
        astia::mm::kernel_frames().init(map);
        astia::mm::heap::configure(module_device_file_heap_storage,
                                   sizeof module_device_file_heap_storage, no_mapping);
        ASTIA_CHECK(astia::mm::heap::init());
        ASTIA_CHECK(astia::fs::init());
        ASTIA_CHECK(astia::fs::activate_device_namespace() == 0);

        astia::mod::install_owner_hooks();

        initialized = true;
    }

    void* map_image(void* context, u64, astia::usz size, astia::usz, bool fixed) {
        if (fixed)
            return nullptr;

        auto* state = static_cast<loader_state*>(context);
        void* image = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (image == MAP_FAILED)
            return nullptr;

        ++state->mapped;

        state->dso = image;

        return image;
    }

    void unmap_image(void* context, void* image, astia::usz size) {
        auto* state = static_cast<loader_state*>(context);

        munmap(image, size);
        ++state->unmapped;
    }

    astia::u64 resolve_image(void* context, const char* name) {
        auto* state = static_cast<loader_state*>(context);

        if (std::strcmp(name, "__dso_handle") == 0)
            return reinterpret_cast<std::uintptr_t>(state->dso);

        if (std::strcmp(name, "device_file_lifetime_probe") == 0)
            return reinterpret_cast<std::uintptr_t>(&device_file_lifetime_probe);

        if (std::strcmp(name, "_Znwm") == 0)
            return reinterpret_cast<std::uintptr_t>(
                static_cast<void* (*) (astia::usz)>(&::operator new));

        if (std::strcmp(name, "_ZdlPv") == 0)
            return reinterpret_cast<std::uintptr_t>(
                static_cast<void (*)(void*)>(&::operator delete));

        if (std::strcmp(name, "_ZN5astia4core13cancel_resumeENSt7__n486116"
                              "coroutine_handleIvEEy") == 0)
            return reinterpret_cast<std::uintptr_t>(&astia::core::cancel_resume);

        if (std::strcmp(name, "astia_task_context_get") == 0)
            return reinterpret_cast<std::uintptr_t>(&astia_task_context_get);

        if (std::strcmp(name, "astia_task_context_set") == 0)
            return reinterpret_cast<std::uintptr_t>(&astia_task_context_set);

        return 0;
    }

    ASTIA_NO_SANITIZE_FUNCTION void
    invoke_initializer(astia::elf::loader::init_fn initializer) {
        initializer();
    }

    ASTIA_NO_SANITIZE_FUNCTION void
    invoke_finalizer(astia::elf::loader::init_fn finalizer) {
        finalizer();
    }

    ASTIA_NO_SANITIZE_FUNCTION astia::core::task<void>
                               invoke_entry(astia::core::task<void> (*entry)()) {
        return entry();
    }

    astia::elf::loader::env environment(loader_state& state) {
        astia::elf::loader::env env{};

        env.ctx     = &state;
        env.map     = map_image;
        env.unmap   = unmap_image;
        env.resolve = resolve_image;

        return env;
    }

    astia::span<const u8> blob(unsigned char* data, unsigned length) {
        return {data, length};
    }

    template <typename T>
    T run_task_sync(astia::core::task<T> task) {
        task.resume();

        while (!task.done()) {
            astia::core::drain_resumes();

            if (!task.done())
                task.resume();
        }

        return *task.value();
    }

    astia::mod::module_id load_module_sync(loader_state& state, const char* name) {
        astia::mod::module_load_options options{};

        std::strncpy(options.name, name, sizeof options.name - 1);

        astia::mod::module_id         id{};
        const astia::elf::loader::env env = environment(state);

        ASTIA_CHECK(astia::mod::load_image(
                        blob(module_device_file_blob, module_device_file_blob_len), env,
                        options, id) == astia::mod::module_error::ok);
        ASTIA_CHECK(run_task_sync(astia::mod::run(id)) == astia::mod::module_error::ok);
        ASTIA_CHECK(run_task_sync(astia::mod::exit(id)) == astia::mod::module_error::ok);

        return id;
    }

    void drop_module_file() {
        module_file = {};
    }

    void unregister_module_node() {
        if (module_handle.valid())
            ASTIA_CHECK(astia::fs::unregister_device_node(module_handle) == 0);

        module_handle = {};
    }

    astia::mm::shptr<astia::fs::open_file>
    open_device_file(const char* name, astia::mm::shptr<astia::fs::file>& node,
                     astia::mm::shptr<astia::fs::device_node_lease>& lease) {
        ASTIA_CHECK(astia::fs::open_device_node(name, node, lease) == 0);

        auto file = astia::mm::share<astia::fs::open_file>(
            node, static_cast<u32>(ASTIA_AIO_O_RDONLY));

        ASTIA_CHECK(file);

        if (file)
            file->attach_node_lease(lease);

        return file;
    }
} // namespace

extern "C" int device_file_lifetime_probe() {
    auto device = astia::mm::share<lifetime_block>("lifetime-block");
    if (!device)
        return -ENOMEM;

    auto file = astia::dev::make_device_file(device);
    if (!file)
        return -ENOMEM;

    astia::fs::device_node_descriptor descriptor{};

    descriptor.name        = module_name;
    descriptor.node        = file;
    descriptor.type        = astia::fs::file_type::block;
    descriptor.permissions = astia::fs::default_block_device_permissions;

    if (astia::fs::register_device_node(descriptor, module_handle) < 0)
        return -ENODEV;

    module_file = file;

    return 0;
}

namespace astia::mod::host_test {
    astia::core::task<void> invoke_entry(astia::core::task<void> (*entry)()) {
        return ::invoke_entry(entry);
    }

    void invoke_initializer(elf::loader::init_fn initializer) {
        ::invoke_initializer(initializer);
    }

    void invoke_finalizer(elf::loader::init_fn finalizer) {
        ::invoke_finalizer(finalizer);
    }
} // namespace astia::mod::host_test

ASTIA_TEST(module_device_file_open_blocks_unload_until_last_close) {
    initialize_runtime();

    std::strncpy(module_name, "lifetime-open", sizeof module_name - 1);

    loader_state                state{};
    const astia::mod::module_id id = load_module_sync(state, "lifetime-open");

    astia::mod::module_info info{};

    ASTIA_CHECK(astia::mod::lookup(id, info) == astia::mod::module_error::ok);
    ASTIA_CHECK(info.active_refs == 1);

    {
        astia::mm::shptr<astia::fs::file>              node1;
        astia::mm::shptr<astia::fs::file>              node2;
        astia::mm::shptr<astia::fs::device_node_lease> lease1;
        astia::mm::shptr<astia::fs::device_node_lease> lease2;

        auto first  = open_device_file(module_name, node1, lease1);
        auto second = open_device_file(module_name, node2, lease2);

        node1  = {};
        node2  = {};
        lease1 = {};
        lease2 = {};

        unregister_module_node();
        drop_module_file();

        ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::busy);

        first = {};

        ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::busy);

        second = {};

        ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);
    }

    ASTIA_CHECK(state.mapped == 2);
    ASTIA_CHECK(state.unmapped == 2);
}

ASTIA_TEST(module_device_file_close_waits_for_the_last_open_file) {
    initialize_runtime();

    std::strncpy(module_name, "lifetime-close", sizeof module_name - 1);

    loader_state                state{};
    const astia::mod::module_id id = load_module_sync(state, "lifetime-close");

    astia::mm::shptr<astia::fs::file>              node;
    astia::mm::shptr<astia::fs::device_node_lease> lease;

    auto file = open_device_file(module_name, node, lease);

    node  = {};
    lease = {};

    unregister_module_node();
    drop_module_file();

    auto closing = astia::mod::close(id);

    closing.resume();
    ASTIA_CHECK(!closing.done());
    ASTIA_CHECK(astia::core::drain_resumes() == 0);

    file = {};

    ASTIA_CHECK(astia::core::drain_resumes() == 1);
    ASTIA_CHECK(closing.done());
    ASTIA_CHECK(closing.value() != nullptr &&
                *closing.value() == astia::mod::module_error::ok);
    ASTIA_CHECK(state.unmapped == 2);
}

ASTIA_TEST(module_device_file_normal_open_close_allows_unload) {
    initialize_runtime();

    std::strncpy(module_name, "lifetime-normal", sizeof module_name - 1);

    loader_state                state{};
    const astia::mod::module_id id = load_module_sync(state, "lifetime-normal");

    {
        astia::mm::shptr<astia::fs::file>              node;
        astia::mm::shptr<astia::fs::device_node_lease> lease;

        auto file = open_device_file(module_name, node, lease);

        node  = {};
        lease = {};

        file = {};
    }

    unregister_module_node();
    drop_module_file();

    ASTIA_CHECK(astia::mod::unload(id) == astia::mod::module_error::ok);
    ASTIA_CHECK(state.mapped == 2);
    ASTIA_CHECK(state.unmapped == 2);
}
