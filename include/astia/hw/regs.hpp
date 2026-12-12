#pragma once

#include <astia/common.hpp>
#include <astia/core/endian.hpp>

namespace astia::hw {
    /// A named register: empty and constexpr, carrying the offset and width in
    /// its type.  Access it through regs::operator[], for example
    ///     regs[regs::interrupt_status] = 0xffff;
    template <auto Offset, typename T>
    struct reg {
        static_assert(sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4,
                      "register width must be 1, 2 or 4 bytes");

        static constexpr usz offset = static_cast<usz>(Offset);
        using type                  = T;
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

        /// Little-endian register access: the wire wrapper owns the byte
        /// order, so the caller reads and writes plain values.
        template <typename T>
        volatile astia::core::le<T>& le(usz offset) const {
            return *reinterpret_cast<volatile astia::core::le<T>*>(_base + offset);
        }

        /// Named register: the descriptor is empty, so the offset and the
        /// width are resolved at compile time.
        template <auto Offset, typename T>
        volatile T& operator[](reg<Offset, T>) const {
            return *reinterpret_cast<volatile T*>(_base + static_cast<usz>(Offset));
        }

        private:
        volatile u8* _base = nullptr;
    };

    /// C++ device-driver view of a port-space register block.  Port I/O is
    /// architecture-owned and intentionally separated from MMIO: a port
    /// number is not a dereferenceable address.  The backend is explicit so
    /// host tests and other architectures cannot accidentally select x86 I/O.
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
} // namespace astia::dev
