#include "dl_unload_host.h"
#include "support/test.hpp"
#include <sys/mman.h>

#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace {
    constexpr uint64_t image_span     = 0x4000;
    constexpr uint64_t dynamic_offset = 0x100;
    constexpr uint64_t dynamic_size   = 0x100;
    constexpr uint64_t strtab_offset  = 0x800;
    constexpr uint64_t symtab_offset  = 0x900;
    constexpr uint64_t hash_offset    = 0xa00;
    constexpr uint64_t init_offset    = 0xb00;
    constexpr uint64_t tls_offset     = 0xc00;

    Elf64_Phdr make_phdr(uint32_t type, uint32_t flags, uint64_t vaddr, uint64_t filesz,
                         uint64_t memsz) {
        Elf64_Phdr header = {};

        header.p_type   = type;
        header.p_flags  = flags;
        header.p_vaddr  = vaddr;
        header.p_filesz = filesz;
        header.p_memsz  = memsz;

        return header;
    }

    struct image_fixture {
        uint8_t*   memory;
        Elf64_Phdr phdr[8];
        uint32_t   phnum;
        Elf64_Dyn* dynamic;

        image_fixture() {
            void* mapped = mmap(nullptr, image_span, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mapped == MAP_FAILED)
                std::abort();

            memory = static_cast<uint8_t*>(mapped);

            std::memset(memory, 0, image_span);

            phnum = 0;
            phdr[phnum++] =
                make_phdr(PT_LOAD, PF_R | PF_W | PF_X, 0, image_span, image_span);
            phdr[phnum++] =
                make_phdr(PT_DYNAMIC, PF_R, dynamic_offset, dynamic_size, dynamic_size);

            dynamic = reinterpret_cast<Elf64_Dyn*>(memory + dynamic_offset);

            dynamic[0] = Elf64_Dyn{DT_STRTAB, strtab_offset};
            dynamic[1] = Elf64_Dyn{DT_STRSZ, 1};
            dynamic[2] = Elf64_Dyn{DT_SYMTAB, symtab_offset};
            dynamic[3] = Elf64_Dyn{DT_SYMENT, sizeof(Elf64_Sym)};
            dynamic[4] = Elf64_Dyn{DT_HASH, hash_offset};
            dynamic[5] = Elf64_Dyn{DT_NULL, 0};

            memory[strtab_offset] = '\0';

            auto* hash = reinterpret_cast<uint32_t*>(memory + hash_offset);

            hash[0] = 1; /* nbucket */
            hash[1] = 1; /* nchain: one symbol */
            hash[2] = 0; /* bucket[0] */
            hash[3] = 0; /* chain[0] */
        }

        image_fixture(const image_fixture&)            = delete;
        image_fixture& operator=(const image_fixture&) = delete;

        ~image_fixture() {
            (void) munmap(memory, image_span);
        }

        uint64_t base() const {
            return reinterpret_cast<uint64_t>(memory);
        }

        uint64_t entry_count() const {
            return dynamic_size / sizeof(Elf64_Dyn);
        }

        void append_tag(int64_t tag, uint64_t value) {
            for (uint64_t index = 0; index < entry_count() - 1; ++index) {
                if (dynamic[index].d_tag != DT_NULL)
                    continue;

                dynamic[index]     = Elf64_Dyn{tag, value};
                dynamic[index + 1] = Elf64_Dyn{DT_NULL, 0};

                return;
            }
        }

        void set_tag(int64_t tag, uint64_t value) {
            for (uint64_t index = 0; dynamic[index].d_tag != DT_NULL; ++index) {
                if (dynamic[index].d_tag == tag) {
                    dynamic[index].d_val = value;

                    return;
                }
            }

            append_tag(tag, value);
        }

        void set_dynamic_vaddr(uint64_t vaddr, uint64_t filesz = dynamic_size) {
            phdr[1] = make_phdr(PT_DYNAMIC, PF_R, vaddr, filesz, filesz);
        }

        void add_tls(uint64_t vaddr, uint64_t filesz, uint64_t memsz) {
            phdr[phnum++] = make_phdr(PT_TLS, PF_R, vaddr, filesz, memsz);
        }

        void add_init_arrays() {
            auto* init_array = reinterpret_cast<uint64_t*>(memory + init_offset);

            init_array[0] = base() + 0x300;
            init_array[1] = 0;

            append_tag(DT_INIT, 0x300);
            append_tag(DT_INIT_ARRAY, init_offset);
            append_tag(DT_INIT_ARRAYSZ, 2 * sizeof(uint64_t));
            append_tag(DT_FINI, 0x300);
            append_tag(DT_FINI_ARRAY, init_offset);
            append_tag(DT_FINI_ARRAYSZ, 2 * sizeof(uint64_t));
        }
    };

    int load(image_fixture& image) {
        astia_dl_test_reset();

        return astia_dl_test_module_init(0, image.base(), image.phdr, image.phnum);
    }
} // namespace

ASTIA_TEST(dl_image_rejects_dynamic_outside_pt_load) {
    image_fixture image;

    image.set_dynamic_vaddr(0x5000);

    ASTIA_CHECK(load(image) != 0);
}

ASTIA_TEST(dl_image_rejects_dynamic_table_crossing_load_end) {
    image_fixture image;

    image.set_dynamic_vaddr(0x3ff0, 0x20);

    ASTIA_CHECK(load(image) != 0);
}

ASTIA_TEST(dl_image_rejects_strtab_outside_pt_load) {
    image_fixture image;

    image.set_tag(DT_STRTAB, 0x5000);

    ASTIA_CHECK(load(image) != 0);
}

ASTIA_TEST(dl_image_rejects_strtab_size_beyond_pt_load) {
    image_fixture image;

    image.set_tag(DT_STRSZ, 0x8000);

    ASTIA_CHECK(load(image) != 0);
}

ASTIA_TEST(dl_image_rejects_symtab_outside_pt_load) {
    image_fixture image;

    image.set_tag(DT_SYMTAB, 0x5000);

    ASTIA_CHECK(load(image) != 0);
}

ASTIA_TEST(dl_image_rejects_rela_table_beyond_pt_load) {
    image_fixture image;

    image.append_tag(DT_RELA, 0x3f00);
    image.append_tag(DT_RELASZ, 0x200);

    ASTIA_CHECK(load(image) != 0);
}

ASTIA_TEST(dl_image_rejects_tls_vaddr_memsz_overflow) {
    image_fixture image;

    image.add_tls(UINT64_MAX - 0x10, 0, 0x20);

    ASTIA_CHECK(load(image) != 0);
}

ASTIA_TEST(dl_image_rejects_init_array_beyond_pt_load) {
    image_fixture image;

    image.append_tag(DT_INIT_ARRAY, init_offset);
    image.append_tag(DT_INIT_ARRAYSZ, 0x8000);

    ASTIA_CHECK(load(image) != 0);
}

ASTIA_TEST(dl_image_rejects_init_array_containing_out_of_image_target) {
    image_fixture image;

    auto* init_array = reinterpret_cast<uint64_t*>(image.memory + init_offset);

    init_array[0] = 0x5000;

    image.append_tag(DT_INIT_ARRAY, init_offset);
    image.append_tag(DT_INIT_ARRAYSZ, sizeof(uint64_t));

    ASTIA_CHECK(load(image) != 0);
}

ASTIA_TEST(dl_image_accepts_valid_image) {
    image_fixture image;

    image.add_tls(tls_offset, 0x10, 0x20);
    image.add_init_arrays();

    ASTIA_CHECK(load(image) == 0);

    const ld_module* module = astia_dl_test_module_at(0);

    ASTIA_CHECK(module != nullptr);
    ASTIA_CHECK(module->dynamic_section ==
                reinterpret_cast<const Elf64_Dyn*>(image.base() + dynamic_offset));
    ASTIA_CHECK(module->dynamic_size == dynamic_size);
    ASTIA_CHECK(module->strtab ==
                reinterpret_cast<const char*>(image.base() + strtab_offset));
    ASTIA_CHECK(module->strtab_size == 1);
    ASTIA_CHECK(module->symtab ==
                reinterpret_cast<const Elf64_Sym*>(image.base() + symtab_offset));
    ASTIA_CHECK(module->symbol_count == 1);
    ASTIA_CHECK(module->init == image.base() + 0x300);
    ASTIA_CHECK(module->init_array ==
                reinterpret_cast<const uint64_t*>(image.base() + init_offset));
    ASTIA_CHECK(module->init_array_size == 2 * sizeof(uint64_t));
    ASTIA_CHECK(module->tls_vaddr == image.base() + tls_offset);
    ASTIA_CHECK(module->tls_filesz == 0x10);
    ASTIA_CHECK(module->tls_memsz == 0x20);
}
