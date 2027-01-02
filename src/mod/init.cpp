#if defined(__powerpc64__)
#include <astia/di/context.hpp>
#include <astia/net/control.hpp>
#include <astia/net/link.hpp>
#include <astia/net/registry.hpp>
#endif
#include <astia/boot.hpp>
#include <astia/elf.hpp>
#include <astia/fs.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/net/driver.hpp>

#include "boot.hpp"
#include "initrd.hpp"
#include "module.hpp"
#include "syscall_abi.hpp"

// The "mod" init step: turn the bootloader's handoff into running code.
//
// The ramdisk the loader hands over (boot::boot_info::initrd) is a cpio
// archive: every ET_REL file it carries is a kernel module, and each of those
// is loaded and run. Modules besides the ramdisk are bare ELF images, loaded
// directly. Anything that is not an ELF image is reported and skipped — a
// single bad module must not brick the boot.
//
// Depends on `frames` (the frame allocator places section contents) and
// `boot_info` (the ramdisk and the module list).

extern unsigned char astia_devfs_module_image[];

#if defined(__powerpc64__) && defined(ASTIA_PPC64_RESIDENT_NET)
astia::core::task<void> astia_rtl8139_module_main();
astia::core::task<void> astia_eth_module_main();
astia::core::task<void> astia_ip_module_main();
astia::core::task<void> astia_udp_module_main();
astia::core::task<void> astia_tcp_module_main();
#endif
extern unsigned int astia_devfs_module_image_len;

bool astia_devfs_builtin_mount();
#if defined(__powerpc64__)
// The generic pseries kernel links devfs directly, because the ppc64 ET_REL
// loader is not reliable yet (astiakrn#422).
astia::core::task<void> module_main();
#endif

namespace astia::mod {
    namespace {
        using astia::u64;
        using astia::usz;

        /// This module's log source, and the initrd walk inside it.
        using logs        = astia::log::context<"mod">;
        using initrd_logs = logs::child<"initrd">;

        /// Load one image without running it; quiet on failure so a deferred
        /// module can be retried once its provider loaded.
        module_error try_load(span<const u8> data, const char* name, module_id& id) {
            module_load_options options{};

            options.resident = true;

            if (name != nullptr)
                module_name_from_path(name, options.name);

            return load_image(data, options, id);
        }

        /// Run a loaded module and log the outcome.  `name` labels an initrd
        /// file; when null the boot-module index `i` is used instead.
        void run_and_log(module_id id, const char* name, u64 i) {
            const auto run_error = run_boot(id);

            int rc = run_error == module_error::ok ? 0 : -1;

            if (run_error != module_error::ok) {
                if (name != nullptr)
                    logs::error("%s failed to run (%s)", name,
                                run_error == module_error::would_block
                                    ? "suspended before scheduler"
                                    : "entry rejected");
                else
                    logs::error("module %llu failed to run",
                                static_cast<unsigned long long>(i));
            }

            if (name != nullptr)
                logs::info("%s rc=%d", name, rc);
            else
                logs::info("module %llu rc=%d", static_cast<unsigned long long>(i), rc);

            if (run_error != module_error::ok)
                log::flush();
        }

        // Load one ELF image and run it, logging the outcome. `name` labels an
        // initrd file; when null the boot-module index `i` is used instead.
        // Boot modules are resident: once their entrypoint (and any driver
        // registration it performed) is live they can never be unloaded.
        void load_and_run(span<const u8> data, const char* name, u64 i) {
            elf::loader::relocatable_diagnostic    diagnostic{};
            const elf::loader::relocatable_problem problem =
                elf::loader::audit_relocatable(data, &diagnostic);

            if (problem != elf::loader::relocatable_problem::none) {
                char detail[160];

                elf::loader::relocatable_diagnostic_text(diagnostic, detail,
                                                         sizeof detail);

                const char* reason = detail;

                const int code = module_errno(module_error::load_failed);

                if (name != nullptr) {
                    logs::error("%s rejected: %s", name, reason);
                    logs::error("%s rc=%d", name, code);
                }
                else {
                    logs::error("module %llu rejected: %s",
                                static_cast<unsigned long long>(i), reason);
                    logs::error("module %llu rc=%d", static_cast<unsigned long long>(i),
                                code);
                }

                log::flush();

                return;
            }

            module_id          id{};
            const module_error load_error = try_load(data, name, id);

            if (load_error != module_error::ok) {
                const int code = module_errno(load_error);

                if (name != nullptr) {
                    logs::error("%s failed to load", name);
                    logs::error("%s rc=%d", name, code);
                }
                else {
                    logs::error("module %llu failed to load",
                                static_cast<unsigned long long>(i));
                    logs::error("module %llu rc=%d", static_cast<unsigned long long>(i),
                                code);
                }

                log::flush();

                return;
            }

            run_and_log(id, name, i);
        }

        /// Modules are the ET_REL files under `mod/`; every other initrd
        /// entry stays an ordinary file for initrdfs.
        bool is_module_path(const char* name) {
            return name != nullptr && name[0] == 'm' && name[1] == 'o' &&
                   name[2] == 'd' && name[3] == '/' && name[4] != '\0';
        }

        /// True for `mod/boot` and everything under it.  The directory is the
        /// policy switch: when it exists the kernel loads exactly that set and
        /// userspace (devd) owns every other module in the image.
        bool is_boot_path(const char* name) {
            constexpr char prefix[] = "mod/boot";

            for (usz i = 0; i + 1 < sizeof prefix; ++i) {
                if (name == nullptr || name[i] != prefix[i])
                    return false;
            }

            return name[sizeof prefix - 1] == '\0' || name[sizeof prefix - 1] == '/';
        }

        struct boot_policy {
            bool split = false;
        };

        bool detect_boot_path(void* context, const initrd::file& f) {
            if (is_boot_path(f.name))
                static_cast<boot_policy*>(context)->split = true;

            return true;
        }

        // Load the required resident devfs module from the embedded image.
#if defined(__powerpc64__) && defined(ASTIA_PPC64_RESIDENT_NET)
        // Resident network stack for the SSH MVP: the ET_REL loader cannot
        // run modules on ppc64 yet (#422), so the five modules are linked in
        // with renamed entries (see kernel/src/CMakeLists.txt).
        /// The MVP has no dhcpcd/netctl lane yet: give the first NIC the
        /// QEMU user-net address so sshd can listen.
        void configure_static_ipv4() {
            net::registry::reader view{*di::current().resolve<net::registry>()};

            logs::info("net: devices=%u", view.count());

            for (u32 index = 0; index < view.count(); ++index) {
                net::netdev* device = view.at(index);
                if (device == nullptr)
                    continue;

                const u8 address[] = {10, 0, 2, 15};

                const long up = net::set_admin_up(*device, true);
                const long assigned =
                    net::set_address(*device, net::protocol_id::ipv4,
                                     span<const u8>(address, sizeof address), 24);

                logs::info("net: static ipv4 up=%ld address=%ld", up, assigned);

                if (assigned == 0)
                    return;
            }
        }

        core::task<bool> load_resident_net() {
            const astia::error_t rtl = co_await astia_rtl8139_module_main();

            logs::info("resident: rtl8139=%d", static_cast<int>(rtl));

            const astia::error_t eth = co_await astia_eth_module_main();

            logs::info("resident: eth=%d", static_cast<int>(eth));

            const astia::error_t ip = co_await astia_ip_module_main();

            logs::info("resident: ip=%d", static_cast<int>(ip));

            const astia::error_t udp = co_await astia_udp_module_main();

            logs::info("resident: udp=%d", static_cast<int>(udp));

            const astia::error_t tcp = co_await astia_tcp_module_main();

            logs::info("resident: tcp=%d", static_cast<int>(tcp));

            if (rtl != astia::error_t::enone || eth != astia::error_t::enone ||
                ip != astia::error_t::enone || udp != astia::error_t::enone ||
                tcp != astia::error_t::enone)
                co_return false;

            configure_static_ipv4();

            co_return true;
        }
#endif

        [[maybe_unused]] bool load_required_devfs() {
#if defined(ASTIA_DEVFS_BUILTIN)
            // devfs is linked into this kernel: mount /dev directly, no ELF
            // module loading (the 32-bit MIPS port has no module loader).
            if (!astia_devfs_builtin_mount()) {
                logs::error("built-in devfs failed to mount /dev");

                log::flush();

                return false;
            }

            if (!astia::fs::device_namespace_ready()) {
                logs::error("built-in devfs did not mount /dev");

                log::flush();

                return false;
            }

            logs::info("devfs builtin rc=0");

            return true;
#else
            module_load_options options{};

            options.resident = true;

            constexpr char name[] = "devfs";

            for (usz i = 0; i + 1 < sizeof options.name && name[i] != '\0'; ++i) {
                options.name[i] = name[i];
            }

            module_id id{};

            const span<const u8> image(static_cast<const u8*>(astia_devfs_module_image),
                                       static_cast<usz>(astia_devfs_module_image_len));

            // A standalone kernel checkout has no modules/ tree, so the
            // embedded image is empty.  Treat that as an absent optional
            // resident rather than failing the whole init graph.
            if (image.empty()) {
                logs::info("devfs module absent; skipping resident module");

                return true;
            }

            const module_error load_error = load_image(image, options, id);

            if (load_error != module_error::ok) {
                logs::error("required devfs module failed to load: error=%d",
                            static_cast<int>(load_error));

                log::flush();

                return false;
            }

            if (const module_error run_error = run_boot(id);
                run_error != module_error::ok) {
                logs::error("required devfs module failed to run rc=%d",
                            static_cast<int>(run_error));

                log::flush();

                return false;
            }

            if (!astia::fs::device_namespace_ready()) {
                logs::error("required devfs module did not mount /dev");

                log::flush();

                return false;
            }

            logs::info("devfs resident rc=0");

            return true;
#endif
        }

        struct pending_module {
            span<const u8> data;
            const char*    name = nullptr;
        };

        /// One initrd module load pass.  Modules are queued first because a
        /// module may import symbols from another module that appears later
        /// in the image: a failed load is retried after the others load.
        struct initrd_load {
            const boot_policy* policy = nullptr;
            pending_module     items[max_modules];
            usz                count = 0;
        };

        bool visit_initrd_file(void* context, const initrd::file& f) {
            initrd_load* plan = static_cast<initrd_load*>(context);

            if (!is_module_path(f.name))
                return true;

            // With mod/boot present, only that set is the kernel's; the rest
            // is loaded on demand by userspace.
            if (plan->policy->split && !is_boot_path(f.name))
                return true;

            // ET_REL belongs to the kernel-module loader.  Executables
            // remain files in initrdfs and are launched by proc::spawnve.
            if (elf::loader::kind_of(f.data, f.size) != elf::loader::kind::relocatable)
                return true;

            if (plan->count < max_modules)
                plan->items[plan->count++] = {
                    span<const u8>(static_cast<const u8*>(f.data), f.size), f.name};

            return true;
        }

        /// Load and run the queued modules.  Retries while progress is made,
        /// then reports the modules that still cannot load.
        void load_pending(initrd_load& plan) {
            bool progress = true;

            while (progress) {
                progress = false;

                for (usz i = 0; i < plan.count;) {
                    module_id id{};

                    if (try_load(plan.items[i].data, plan.items[i].name, id) !=
                        module_error::ok) {
                        ++i;
                        continue;
                    }

                    run_and_log(id, plan.items[i].name, 0);

                    plan.items[i] = plan.items[--plan.count];
                    progress      = true;
                }
            }

            for (usz i = 0; i < plan.count; ++i) {
                load_and_run(plan.items[i].data, plan.items[i].name, 0);
            }
        }

        net::driver_owner resolve_net_owner() {
            const module_id id = active_module_id();

            if (!id.valid())
                return {};

            return {static_cast<u64>(id.slot), id.generation, true};
        }

        module_id owner_module(const net::driver_owner& owner) {
            return {static_cast<u32>(owner.identity), owner.generation};
        }

        bool acquire_net_owner(net::driver_owner owner) {
            if (!owner.module)
                return true;

            return acquire(owner_module(owner)) == module_error::ok;
        }

        void release_net_owner(net::driver_owner owner) {
            if (!owner.module)
                return;

            (void) release(owner_module(owner));
        }
    } // namespace

    static core::task<void> step_mod(init::context& ctx) {
        if (!ctx.info)
            co_return astia::error_t::eio;

        // Module code registers drivers through the kernel registry; resolve
        // those registrations to the module that is running, and pin the
        // image for every probe/start/selftest lease.
        install_owner_hooks();

        // Network link drivers use the same owner resolution, and every bind
        // lease holds a module reference so unload waits for in-flight
        // callbacks before unmapping the image.
        net::set_driver_lifetime_hooks(
            {&resolve_net_owner, &acquire_net_owner, &release_net_owner});

#if defined(__powerpc64__)
        if (const astia::error_t devfs_error = co_await ::module_main();
            devfs_error != astia::error_t::enone)
            co_return devfs_error;
#if defined(ASTIA_PPC64_RESIDENT_NET)
        if (!co_await load_resident_net())
            co_return astia::error_t::eio;
#endif
#else
        if (!load_required_devfs())
            co_return astia::error_t::eio;
#endif

        // This step runs before the fs mount, so it loads and publishes the
        // normalized archive first; fs/initrd_init.cpp later reuses it for
        // the root mount instead of decoding or opening the image again.
        const boot::module_info& ramdisk = ctx.info->initrd;

        if (ramdisk.paddr != 0 && ramdisk.size != 0) {
            if (!initrd::load_boot_archive(ramdisk.paddr,
                                           static_cast<usz>(ramdisk.size))) {
                initrd_logs::error(
                    "%s container failed: %s",
                    initrd::container_name(initrd::boot_archive_container()),
                    initrd::decode_error_name(initrd::boot_archive_error()));

                log::flush();

                co_return astia::error_t::eio;
            }
        }

        initrd::archive arc;

        if (initrd::boot_archive_ready() && initrd::open_boot_archive(arc)) {
            initrd_logs::info("%llu file(s)",
                              static_cast<unsigned long long>(initrd::count(arc)));

            boot_policy policy;

            // The directory entry can exist without any file under it, and
            // that is exactly the "userspace owns everything" case.
            initrd::each_directory(arc, detect_boot_path, &policy);
            initrd::each(arc, detect_boot_path, &policy);

            if (policy.split)
                initrd_logs::info("mod/boot present: userspace owns the other modules");

            initrd_load plan;

            plan.policy = &policy;

            initrd::each(arc, visit_initrd_file, &plan);
            load_pending(plan);
        }

        // Every other module the loader reported is a bare ELF image, or
        // something we do not understand.
        for (usz i = 0; i < ctx.info->module_count; ++i) {
            const boot::module_info& m = ctx.info->modules[i];

            if (m.paddr == 0 || m.size == 0)
                continue;

            mm::kernel_mapping mapping;

            if (!mapping.map(m.paddr, static_cast<usz>(m.size),
                             mm::mapping_flags::present | mm::mapping_flags::global |
                                 mm::mapping_flags::no_execute))
                continue;

            const void*          data = mapping.mapped_address();
            const span<const u8> image(static_cast<const u8*>(data),
                                       static_cast<usz>(m.size));

            if (elf::loader::kind_of(image) == elf::loader::kind::relocatable) {
                load_and_run(image, nullptr, i);
                continue;
            }

            logs::warning("module %llu is not an ELF image",
                          static_cast<unsigned long long>(i));
        }

        co_return astia::error_t::enone;
    }
} // namespace astia::mod

static const char* const astia_init_needs_mod[] = {"boot_info", "frames", "interrupts",
                                                   "fs",        "initrd", nullptr};

// The AArch64 module loader does not handle R_AARCH64_* relocations yet, so a
// missing resident devfs must not abort the bring-up boot.  x86 keeps the
// required semantics.
#if defined(__aarch64__)
constexpr bool astia_mod_step_optional = true;
#else
constexpr bool astia_mod_step_optional = false;
#endif

ASTIA_INIT_STEP_BASE(devices, mod, astia::mod::step_mod, astia_init_needs_mod, nullptr,
                     astia_mod_step_optional)
