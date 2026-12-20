#pragma once

#include <astia/common.hpp>
#include <astia/core/endian.hpp>

namespace astia::hw {
    /// Typed bit set for one register: the value keeps its origin type, so a
    /// command bit is not silently the same as an interrupt bit.
    template <typename T>
    class bits {
        public:
        constexpr bits() = default;

        constexpr explicit bits(T value) : _value(value) {}

        constexpr operator T() const {
            return _value;
        }

        friend constexpr bits operator|(bits left, bits right) {
            return bits{static_cast<T>(left._value | right._value)};
        }

        friend constexpr bits operator&(bits left, bits right) {
            return bits{static_cast<T>(left._value & right._value)};
        }

        friend constexpr bits operator^(bits left, bits right) {
            return bits{static_cast<T>(left._value ^ right._value)};
        }

        friend constexpr bits operator~(bits value) {
            return bits{static_cast<T>(~value._value)};
        }

        constexpr bits& operator|=(bits other) {
            _value = static_cast<T>(_value | other._value);

            return *this;
        }

        constexpr bits& operator&=(bits other) {
            _value = static_cast<T>(_value & other._value);

            return *this;
        }

        private:
        T _value{};
    };

    /// One multi-bit field of a register: the offset and width live in the
    /// type, and constructing with a value already encodes it, so
    ///     fifo_threshold{3}
    /// is the shifted mask and can be OR-ed into a full register value.
    template <unsigned Shift, unsigned Width = 1, typename T = u32>
    class field {
        static constexpr unsigned type_bits = sizeof(T) * 8;

        static_assert(Width >= 1 && Width <= type_bits);
        static_assert(Shift < type_bits && Width <= type_bits - Shift);

        public:
        static constexpr T width_mask = Width >= type_bits
                                            ? static_cast<T>(~T{})
                                            : static_cast<T>((T{1} << Width) - 1);
        static constexpr T mask       = static_cast<T>(width_mask << Shift);

        using value_type = T;

        constexpr field() = default;

        constexpr explicit field(T value) : _encoded(encode(value)) {}

        constexpr operator T() const {
            return _encoded;
        }

        static constexpr T encode(T value) {
            return static_cast<T>((value << Shift) & mask);
        }

        static constexpr T get(T register_value) {
            return static_cast<T>((register_value & mask) >> Shift);
        }

        /// Read-modify-write: clear the field, then insert the new value.
        static constexpr T update(T register_value, T value) {
            return static_cast<T>((register_value & ~mask) | encode(value));
        }

        /// Same, with the new value already carried by this field object:
        ///     status = tx_length{length}.update(status);
        constexpr T update(T register_value) const {
            return static_cast<T>((register_value & ~mask) | _encoded);
        }

        private:
        T _encoded{};
    };

    /// A named register: empty and constexpr, carrying the offset and the
    /// wire type in its type.  The owner resolves it against its MMIO base.
    template <auto Offset, typename T>
    struct reg {
        static_assert(sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4,
                      "register width must be 1, 2 or 4 bytes");
        // A register lives at a naturally aligned MMIO offset; a wider type at
        // an odd offset would force the access to be split.
        static_assert(static_cast<usz>(Offset) % sizeof(T) == 0,
                      "MMIO register offset must be naturally aligned");

        static constexpr usz offset = static_cast<usz>(Offset);
        using type                  = T;
    };

    /// Reference to one register of a mapped block: the wire wrapper does the
    /// byte order, the reference adds the field-level operations.  It holds
    /// only the pointer and is meant to be a temporary.
    namespace detail {
        /// Shared polled wait: `reader` is re-read on every iteration until
        /// `mask` bits equal `value` or the iteration budget runs out.
        template <typename T, typename Reader>
        bool wait_register(Reader reader, T value, T mask, u32 spin_limit) {
            for (u32 spins = 0; spins < spin_limit; ++spins) {
                if ((reader() & mask) == (value & mask))
                    return true;
            }

            return false;
        }

        /// Iteration budget for polled waits when a caller does not pass one.
        /// Early-boot call sites should pass their own explicit limit.
        inline constexpr u32 default_spin_limit = 1u << 20;
    } // namespace detail

    template <typename Wire>
    class reg_ref {
        public:
        using value_type = typename Wire::value_type;

        explicit reg_ref(volatile void* address)
            : _address(static_cast<volatile u8*>(address)) {}

        operator value_type() const {
            return Wire::load_mmio(_address);
        }

        reg_ref& operator=(value_type value) {
            Wire::store_mmio(_address, value);

            return *this;
        }

        /// Polled-only wait (sleep-free): spin until `mask` bits of the
        /// register equal `value`.  The limit is in iterations because early
        /// boot may have no armed timer, so this never depends on one.
        /// Interrupt-driven waits are a later concern.  Returns false when the
        /// limit expires.
        ///
        /// Edge semantics: with a non-zero budget, `mask == 0` holds on the
        /// first read; `spin_limit == 0` performs no read at all and returns
        /// false.
        [[nodiscard]] bool wait_for(value_type value, value_type mask,
                                    u32 spin_limit = detail::default_spin_limit) const {
            return detail::wait_register([this] { return Wire::load_mmio(_address); },
                                         value, mask, spin_limit);
        }

        /// Polled-only wait: spin until every bit in `mask` is clear.
        [[nodiscard]] bool wait_while(value_type mask,
                                      u32 spin_limit = detail::default_spin_limit) const {
            return wait_for(value_type{}, mask, spin_limit);
        }

        /// Batched update with operator<<: the first field reads once, the
        /// scope writes once when the full expression ends.  The scope is a
        /// temporary and must not outlive the statement:
        ///     _registers.rx_config() << fifo{3} << buffer{2};
        class update_scope {
            public:
            template <typename Field>
            update_scope(const reg_ref& owner, Field field)
                : _owner(&owner), _value(static_cast<value_type>(owner)) {
                _value = field.update(_value);
            }

            update_scope(const update_scope&)            = delete;
            update_scope& operator=(const update_scope&) = delete;

            ~update_scope() {
                if (_owner != nullptr)
                    Wire::store_mmio(_owner->_address, _value);
            }

            template <typename Field>
            update_scope& operator<<(Field field) {
                _value = field.update(_value);

                return *this;
            }

            private:
            const reg_ref* _owner;
            value_type     _value;
        };

        template <typename Field>
        update_scope operator<<(Field field) const {
            return update_scope{*this, field};
        }

        private:
        volatile u8* _address;
    };

    /// C++ device-driver view of a mapped MMIO register block.  The wrapper
    /// owns no mapping and is not part of the public module contract; the caller owns
    /// the mapped address and must keep it valid for the wrapper's lifetime.
    class regs {
        public:
        constexpr regs() = default;

        explicit regs(volatile void* base) : _base(static_cast<volatile u8*>(base)) {}

        volatile void* base() const {
            return _base;
        }

        /// Typed access at a runtime offset.
        template <typename T>
        volatile T& at(usz offset) const {
            static_assert(sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4,
                          "register width must be 1, 2 or 4 bytes");

            return *reinterpret_cast<volatile T*>(_base + offset);
        }

        /// Resolve an empty register descriptor against this block.  This is
        /// the only way in: there is no bracket form, the named accessors of a
        /// device map are built on it.
        template <auto Offset, typename T>
        reg_ref<T> ref(reg<Offset, T>) const {
            return reg_ref<T>{_base + static_cast<usz>(Offset)};
        }

        private:
        volatile u8* _base = nullptr;
    };

    /// C++ device-driver view of a port-space register block.  Port I/O is
    /// architecture-owned and intentionally separated from MMIO: a port
    /// number is not a dereferenceable address.  The backend is explicit so
    /// host tests and other architectures cannot accidentally select x86 I/O.
    /// A backend's reads must be volatile (inline asm or a volatile load), or
    /// the polled waits on its references may be folded under optimization.
    template <typename T, typename Backend>
    class ports {
        static_assert(sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4,
                      "port width must be 1, 2 or 4 bytes");

        public:
        constexpr ports() = default;

        explicit constexpr ports(u16 base) : _base(base) {}

        class ref {
            public:
            constexpr explicit ref(u16 port) : _port(port) {}

            operator T() const {
                if constexpr (sizeof(T) == 1)
                    return Backend::read8(_port);
                else if constexpr (sizeof(T) == 2)
                    return Backend::read16(_port);
                else
                    return Backend::read32(_port);
            }

            void operator=(T value) const {
                if constexpr (sizeof(T) == 1)
                    Backend::write8(_port, value);
                else if constexpr (sizeof(T) == 2)
                    Backend::write16(_port, value);
                else
                    Backend::write32(_port, value);
            }

            /// Polled-only wait (sleep-free): spin until `mask` bits of the
            /// port equal `value`, with the same iteration-budget contract and
            /// edge semantics as reg_ref::wait_for.  Returns false when the
            /// limit expires.
            [[nodiscard]] bool
            wait_for(T value, T mask, u32 spin_limit = detail::default_spin_limit) const {
                return detail::wait_register([this] { return static_cast<T>(*this); },
                                             value, mask, spin_limit);
            }

            /// Polled-only wait: spin until every bit in `mask` is clear.
            [[nodiscard]] bool
            wait_while(T mask, u32 spin_limit = detail::default_spin_limit) const {
                return wait_for(T{}, mask, spin_limit);
            }

            private:
            u16 _port;
        };

        constexpr ref operator[](u32 offset) const {
            return ref{static_cast<u16>(_base + offset)};
        }

        constexpr u16 base() const {
            return _base;
        }

        private:
        u16 _base = 0;
    };
} // namespace astia::hw
