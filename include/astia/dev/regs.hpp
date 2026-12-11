#pragma once

#include <astia/common.hpp>
#include <astia/dev/capabilities.hpp>

namespace astia::dev {
    /// A named register: empty and constexpr, carrying the offset and width in
    /// its type.  Access it through regs::operator[], for example
    ///     regs[regs::interrupt_status] = 0xffff;
    template <auto Offset, typename T>
    struct reg_desc {
        static_assert(sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4,
                      "register width must be 1, 2 or 4 bytes");

        static constexpr usz offset = static_cast<usz>(Offset);
        using type                  = T;
    };

    /// C++ device-driver view of a mapped MMIO register block.  The wrapper
    /// owns no mapping and is not part of the public module contract; the caller owns
    /// the mapped address and must keep it valid for the wrapper's lifetime.
    template <typename T>
    class regs {
        static_assert(sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4,
                      "register width must be 1, 2 or 4 bytes");

        public:
        constexpr regs() = default;

        explicit regs(volatile void* base) : _base(static_cast<volatile u8*>(base)) {}

        volatile T& operator[](usz offset) const {
            return *reinterpret_cast<volatile T*>(_base + offset);
        }

        /// Named register: the descriptor is empty, so this is the same
        /// address arithmetic as the raw-offset form, resolved at compile time.
        template <auto Offset, typename U>
        volatile U& operator[](reg_desc<Offset, U>) const {
            return *reinterpret_cast<volatile U*>(_base + static_cast<usz>(Offset));
        }

        volatile void* base() const {
            return _base;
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
