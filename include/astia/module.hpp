#pragma once

#include <astia/arch/interrupts.hpp>
#include <astia/common.hpp>
#include <astia/core/task.hpp>
#include <astia/hw/pci.hpp>
#include <astia/io.hpp>
#include <astia/mm/dma_buffer.hpp>
#include <astia/mm/iovec.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/net.hpp>
#include <astia/net/netdev.hpp>

namespace astia::module {
    using net_device     = net::netdev;
    using netdev         = net::netdev;
    using net_tx_request = net::tx_request;

    class msix_route final {
        public:
        msix_route() = default;
        ~msix_route();
        msix_route(const msix_route&)            = delete;
        msix_route& operator=(const msix_route&) = delete;
        msix_route(msix_route&& other) noexcept;
        msix_route& operator=(msix_route&& other) noexcept;

        bool request(hw::pci_device& device, arch::interrupt_vector_handler handler,
                     void* context);
        bool program();
        bool enable();
        bool unmask();
        bool disable();
        bool release();

        bool active() const {
            return _vector.valid();
        }

        u32 table_index() const {
            return _table_index;
        }

        bool registered() const {
            return _registered;
        }

        public:
        hw::pci_device*        _device = nullptr;
        arch::interrupt_vector _vector{};
        u32                    _table_offset    = 0;
        u32                    _table_index     = 0;
        u8                     _table_bar       = 0;
        bool                   _mapped_by_route = false;
        bool                   _registered      = false;
        bool                   _vector_masked   = false;
        bool                   _vector_unmasked = false;
        bool                   _disable_pending = false;
        bool                   _enabled         = false;
    };

    bool pci_enable_bus_master(hw::pci_device& device);

    inline bool pci_enable_bus_master(hw::pci_device* device) {
        return device != nullptr && module::pci_enable_bus_master(*device);
    }

    bool pci_disable_bus_master(hw::pci_device& device);

    inline bool pci_disable_bus_master(hw::pci_device* device) {
        return device != nullptr && module::pci_disable_bus_master(*device);
    }

    bool pci_disable_msix(hw::pci_device& device);

    inline bool pci_disable_msix(hw::pci_device* device) {
        return device != nullptr && pci_disable_msix(*device);
    }

    bool pci_restore_msix(hw::pci_device& device, u16 original_control);

    inline bool pci_restore_msix(hw::pci_device* device, u16 original_control) {
        return device != nullptr && pci_restore_msix(*device, original_control);
    }

    bool pci_map_bar(hw::pci_device& device, u8 index);

    inline bool pci_map_bar(hw::pci_device* device, u8 index) {
        return device != nullptr && module::pci_map_bar(*device, index);
    }

    bool pci_unmap_bar(hw::pci_device& device, u8 index);

    inline bool pci_unmap_bar(hw::pci_device* device, u8 index) {
        return device != nullptr && module::pci_unmap_bar(*device, index);
    }

    u64 pci_bar_mapped(const hw::pci_device& device, u8 index);

    inline u64 pci_bar_mapped(const hw::pci_device* device, u8 index) {
        return device == nullptr ? 0 : pci_bar_mapped(*device, index);
    }

    u64 pci_bar_size(const hw::pci_device& device, u8 index);

    inline u64 pci_bar_size(const hw::pci_device* device, u8 index) {
        return device == nullptr ? 0 : pci_bar_size(*device, index);
    }

    /// Move-only owner of one mapped PCI BAR. A refused unmap keeps ownership
    /// so the caller can retry; destruction attempts the release again.
    class pci_mmio_region final {
        public:
        pci_mmio_region() = default;

        ~pci_mmio_region() {
            (void) release();
        }

        pci_mmio_region(const pci_mmio_region&)            = delete;
        pci_mmio_region& operator=(const pci_mmio_region&) = delete;

        pci_mmio_region(pci_mmio_region&& other) noexcept
            : _device(other._device), _index(other._index), _base(other._base),
              _length(other._length), _owned(other._owned) {
            other.clear();
        }

        pci_mmio_region& operator=(pci_mmio_region&& other) noexcept {
            if (this != &other) {
                (void) release();

                _device = other._device;
                _index  = other._index;
                _base   = other._base;
                _length = other._length;
                _owned  = other._owned;

                other.clear();
            }

            return *this;
        }

        bool acquire(hw::pci_device& device, u8 index) {
            if (_owned || !module::pci_map_bar(device, index))
                return false;

            _device = &device;
            _index  = index;
            _base   = module::pci_bar_mapped(device, index);
            _length = module::pci_bar_size(device, index);
            _owned  = true;

            return true;
        }

        bool release() {
            if (!_owned)
                return true;

            if (!module::pci_unmap_bar(*_device, _index))
                return false;

            clear();

            return true;
        }

        /// Relinquish ownership without unmapping. Used when a device must
        /// stay quarantined with its BAR still mapped until reboot.
        void detach_without_release() {
            clear();
        }

        bool valid() const {
            return _owned;
        }

        explicit operator bool() const {
            return _owned;
        }

        u64 base() const {
            return _owned ? _base : 0;
        }

        u64 length() const {
            return _owned ? _length : 0;
        }

        u8 index() const {
            return _owned ? _index : 0;
        }

        private:
        void clear() {
            _device = nullptr;
            _index  = 0;
            _base   = 0;
            _length = 0;
            _owned  = false;
        }

        hw::pci_device* _device = nullptr;
        u8              _index  = 0;
        u64             _base   = 0;
        u64             _length = 0;
        bool            _owned  = false;
    };

    /// Acquire a BAR for the duration of `body` and release it even when the
    /// body fails. Returns true only when the body succeeded and the release
    /// was accepted.
    template <typename Body>
    bool with_mapped_bar(hw::pci_device& device, u8 index, Body&& body) {
        pci_mmio_region region;

        if (!region.acquire(device, index))
            return false;

        const bool result = body(region);

        return region.release() && result;
    }

    u32 pci_read32(const hw::pci_device& device, u16 offset);

    inline u32 pci_read32(const hw::pci_device* device, u16 offset) {
        return device == nullptr ? ~u32{0} : module::pci_read32(*device, offset);
    }

    u16 pci_read16(const hw::pci_device& device, u16 offset);

    inline u16 pci_read16(const hw::pci_device* device, u16 offset) {
        return device == nullptr ? ~u16{0} : module::pci_read16(*device, offset);
    }

    bool pci_write16(const hw::pci_device& device, u16 offset, u16 value);

    inline bool pci_write16(const hw::pci_device* device, u16 offset, u16 value) {
        return device != nullptr && module::pci_write16(*device, offset, value);
    }

    bool pci_msix_request(hw::pci_device* device, arch::interrupt_vector_handler handler,
                          void* context, msix_route* route);
    bool pci_msix_program(msix_route* route);
    bool pci_msix_enable(msix_route* route);
    bool pci_msix_unmask(msix_route* route);
    bool pci_msix_disable(msix_route* route);
    bool pci_msix_release(msix_route* route);

    class user_pin final {
        public:
        user_pin() = default;
        ~user_pin();
        user_pin(const user_pin&)            = delete;
        user_pin& operator=(const user_pin&) = delete;
        user_pin(user_pin&& other) noexcept;
        user_pin& operator=(user_pin&& other) noexcept;

        bool acquire(void* address, u32 length, io::direction direction);
        void release();

        bool valid() const {
            return static_cast<bool>(_value);
        }

        /// Physical address of the pin's first page.  May materialize a lazy
        /// page, so it is not const.  invalid_frame when the pin holds
        /// nothing, when the range is kernel memory (nothing was pinned),
        /// or when a lazy page could not be materialized.  A driver must not
        /// program DMA with invalid_frame: it must bounce through a DMA
        /// buffer or fail the operation.
        u64 physical() {
            return _value ? _value->physical() : mm::frame_allocator::invalid_frame;
        }

        private:
        mm::shptr<mm::iovec> _value;
    };

    bool copy_out(void* address, u32 length, const void* source);
    bool copy_in(void* destination, u32 length, const void* address);
    bool pin_user_write(void* address, u32 length, u64* physical, user_pin** token);
    bool pin_user_read(const void* address, u32 length, u64* physical, user_pin** token);
    void unpin(user_pin* token);
    core::task<i64> read_registered(const char* path, void* buffer, u32 length,
                                    u64 offset);
    core::task<i64> write_registered(const char* path, const void* buffer, u32 length,
                                     u64 offset);

    void log(const char* source, const char* message);
    void log_u64(const char* source, const char* label, u64 value);
    int  callback_context();

    /// Permanently mark the calling module non-unloadable. Only valid while
    /// the module owns its entrypoint context.
    bool make_resident();

    /// Identity of a module image.  Capture it with current_image() while the
    /// module owns its entrypoint; holding it later works from any context
    /// (driver probe/start/selftest) and fails once the image is unloaded.
    struct image_id {
        u32 slot       = ~u32{0};
        u64 generation = 0;

        constexpr bool valid() const {
            return slot != ~u32{0};
        }
    };

    /// The image the caller's entrypoint belongs to, or an invalid id outside
    /// a module entrypoint.
    image_id current_image();

    /// Take a reference on the calling module's image and return an opaque
    /// token, or nullptr outside a module entrypoint, once the module is
    /// quiescing, or when the token cannot be allocated. The reference keeps
    /// the image mapped; release it with release_image() after every object
    /// whose destructor can execute module text has been destroyed.
    void* hold_image();

    /// Take a reference on a previously captured image.  Returns nullptr when
    /// the image is no longer loaded.
    void* hold_image(image_id image);

    /// Drop the reference returned by hold_image().
    void release_image(void* token);
} // namespace astia::module
