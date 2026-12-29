#include <astia/arch/layout.hpp>
#include <astia/arch/page_map.hpp>
#include <astia/arch/user_layout.hpp>
#include <astia/mm/address_space.hpp>

namespace astia::arch {
    page_map* kernel_page_map() __attribute__((weak));
}

namespace astia::mm {
    namespace {
        arch::page_flags arch_flags(mapping_flags flags) {
            return static_cast<arch::page_flags>(static_cast<u64>(flags));
        }
    } // namespace

    address_space::~address_space() {
        if (_owned)
            delete static_cast<arch::page_map*>(_native);
    }

    address_space::address_space(address_space&& other) noexcept
        : _native(other._native), _owned(other._owned) {
        other._native = nullptr;
        other._owned  = false;
    }

    address_space& address_space::operator=(address_space&& other) noexcept {
        if (this != &other) {
            if (_owned)
                delete static_cast<arch::page_map*>(_native);

            _native       = other._native;
            _owned        = other._owned;
            other._native = nullptr;
            other._owned  = false;
        }

        return *this;
    }

    address_space address_space::view(void* native) {
        return address_space(native, false);
    }

    address_space address_space::create(const address_space* parent) {
        const auto* parent_map =
            parent == nullptr ? arch::kernel_page_map()
                              : static_cast<const arch::page_map*>(parent->_native);
        auto* map = new arch::page_map(arch::page_map::create(parent_map));

        if (map == nullptr || !map->valid()) {
            delete map;

            return {};
        }

        return address_space(map, true);
    }

    address_space address_space::kernel() {
        return address_space(arch::kernel_page_map(), false);
    }

    bool address_space::attached() const {
        return _native != nullptr;
    }

    bool address_space::valid() const {
        return attached() && static_cast<const arch::page_map*>(_native)->valid();
    }

    bool address_space::map(vaddr_t virt, paddr_t phys, usz count, mapping_flags flags) {
        return valid() && static_cast<arch::page_map*>(_native)->map(virt, phys, count,
                                                                     arch_flags(flags));
    }

    bool address_space::map_exclusive(vaddr_t virt, paddr_t phys, usz count,
                                      mapping_flags flags) {
        u64 value = static_cast<u64>(flags);

        value &= ~static_cast<u64>(mapping_flags::global);
        value |= static_cast<u64>(arch::page_flags::local);

        return valid() && static_cast<arch::page_map*>(_native)->map(
                              virt, phys, count, static_cast<arch::page_flags>(value));
    }

    bool address_space::unmap(vaddr_t virt) {
        return valid() && static_cast<arch::page_map*>(_native)->unmap(virt);
    }

    bool address_space::protect(vaddr_t virt, usz count, mapping_flags flags) {
        return valid() &&
               static_cast<arch::page_map*>(_native)->protect(virt, count, arch_flags(flags));
    }

    paddr_t address_space::translate(vaddr_t virt) const {
        return valid() ? static_cast<const arch::page_map*>(_native)->translate(virt)
                       : invalid;
    }

    bool address_space::writable(vaddr_t virt) const {
        return valid() && static_cast<const arch::page_map*>(_native)->writable(virt);
    }

    bool address_space::user_accessible(vaddr_t virt) const {
        return valid() &&
               static_cast<const arch::page_map*>(_native)->user_accessible(virt);
    }

    bool address_space::executable(vaddr_t virt) const {
        return valid() && static_cast<const arch::page_map*>(_native)->executable(virt);
    }

    bool address_space::valid_user_range(u64 address, usz length) const {
        if (length == 0)
            return true;

        if (address == 0 || !arch::user_layout_policy::is_canonical(address) ||
            address >= arch::user_layout_policy::address_limit)
            return false;

        const u64 last = address + static_cast<u64>(length) - 1;

        if (last < address || last >= arch::user_layout_policy::address_limit)
            return false;

        return arch::user_layout_policy::is_canonical(last);
    }

    namespace astia::arch {
        /// Optional port hook behind address_space::absent_slot_bytes: given the
        /// native page map and a virtual address, the bytes to the end of its
        /// top-level slot when that slot holds no translation.  Weak so ports
        /// without a slot view link unchanged.
        u64 absent_slot_bytes(const void* native, u64 virt) __attribute__((weak));
    } // namespace astia::arch

    u64 address_space::absent_slot_bytes(vaddr_t virt) const {
        if (!valid() || astia::arch::absent_slot_bytes == nullptr)
            return 0;

        return astia::arch::absent_slot_bytes(_native, virt);
    }

    bool address_space::validate(u64 address, usz length, access required) const {
        if (length == 0)
            return true;

        if (!valid_user_range(address, length))
            return false;

        const u64 first = address & ~page_mask;
        const u64 last  = (address + length - 1) & ~page_mask;

        for (u64 page = first;; page += page_size) {
            if (!user_accessible(page))
                return false;

            if ((required == access::write && !writable(page)) ||
                (required == access::execute && !executable(page)))
                return false;

            if (page == last)
                return true;
        }
    }

    void address_space::activate() const {
        if (valid())
            static_cast<const arch::page_map*>(_native)->activate();
    }

    void address_space::invalidate(vaddr_t virt) {
        arch::page_map::invalidate(virt);
    }

    mapping_transaction::mapping_transaction(address_space& space, vaddr_t first,
                                             usz pages)
        : _space(&space), _first(first), _pages(pages) {}

    mapping_transaction::~mapping_transaction() {
        if (!_finished)
            rollback();
    }

    bool mapping_transaction::map(vaddr_t virt, paddr_t phys, usz count,
                                  mapping_flags flags) {
        if (_finished || _space == nullptr || count == 0 ||
            count > _pages - _mapped)
            return false;

        const u64 expected = _first + static_cast<u64>(_mapped) * page_size;
        if (expected < _first || virt != expected ||
            count > (~u64{0} - virt) / page_size)
            return false;

        for (usz page = 0; page < count; ++page) {
            const vaddr_t address = virt + static_cast<u64>(page) * page_size;

            if (_space->translate(address) != address_space::invalid)
                return false;
        }

        if (!_space->map(virt, phys, count, flags)) {
            for (usz page = 0; page < count; ++page) {
                const vaddr_t address = virt + static_cast<u64>(page) * page_size;

                if (_space->translate(address) != address_space::invalid) {
                    (void) _space->unmap(address);
                    address_space::invalidate(address);
                }
            }

            return false;
        }

        _mapped += count;

        return true;
    }

    bool mapping_transaction::skip(vaddr_t virt, usz count) {
        if (_finished || _space == nullptr || count == 0 ||
            count > _pages - _mapped)
            return false;

        const u64 expected = _first + static_cast<u64>(_mapped) * page_size;
        if (expected < _first || virt != expected ||
            count > (~u64{0} - virt) / page_size)
            return false;

        _mapped += count;

        return true;
    }

    void mapping_transaction::commit() {
        _finished = true;
    }

    void mapping_transaction::rollback() {
        if (_finished || _space == nullptr)
            return;

        for (usz page = 0; page < _mapped; ++page) {
            const vaddr_t virt = _first + page * page_size;

            (void) _space->unmap(virt);
            address_space::invalidate(virt);
        }

        _finished = true;
        _mapped   = 0;
    }
} // namespace astia::mm
