#pragma once

#include <astia/common.hpp>

namespace astia::core {
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    inline constexpr bool host_little_endian = true;
#elif __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    inline constexpr bool host_little_endian = false;
#else
#error "unsupported host byte order"
#endif

    enum class byte_order : u8 { little, big };

    template <typename T>
    constexpr T byteswap(T value) {
        static_assert(sizeof(T) == 1 || sizeof(T) == 2 || sizeof(T) == 4 ||
                      sizeof(T) == 8);
        T result = 0;

        for (usz index = 0; index < sizeof(T); ++index) {
            result = static_cast<T>(result << 8);
            result = static_cast<T>(result | (value & static_cast<T>(0xff)));
            value  = static_cast<T>(value >> 8);
        }

        return result;
    }

    namespace detail {
        /// Storage type used on the wire.  Enums are stored as their
        /// underlying integer type; every other type as itself.
        template <typename T, bool IsEnum = __is_enum(T)>
        struct wire_type {
            using type = T;
        };

        template <typename T>
        struct wire_type<T, true> {
            using type = __underlying_type(T);
        };

        template <typename T>
        T assemble(const u8* source) {
            T     native{};
            auto* destination = reinterpret_cast<u8*>(&native);

            for (usz index = 0; index < sizeof(T); ++index) {
                destination[index] = source[index];
            }

            return native;
        }

        template <typename T>
        void disassemble(u8* destination, T value) {
            const auto* source = reinterpret_cast<const u8*>(&value);

            for (usz index = 0; index < sizeof(T); ++index) {
                destination[index] = source[index];
            }
        }

        template <typename T>
        T load(const u8* source, byte_order order) {
            T native = assemble<T>(source);

            const bool little = order == byte_order::little;
            if (little != host_little_endian)
                native = byteswap(native);

            return native;
        }

        template <typename T>
        void store(u8* destination, T value, byte_order order) {
            const bool little = order == byte_order::little;
            if (little != host_little_endian)
                value = byteswap(value);

            disassemble(destination, value);
        }
    } // namespace detail

    template <typename T>
    class le {
        using storage_type = typename detail::wire_type<T>::type;

        static_assert(sizeof(storage_type) == 1 || sizeof(storage_type) == 2 ||
                      sizeof(storage_type) == 4 || sizeof(storage_type) == 8);

        public:
        using value_type = T;

        le() = default;

        explicit le(T value) {
            set(value);
        }

        T get() const {
            return static_cast<T>(detail::load<storage_type>(_bytes, byte_order::little));
        }

        /// MMIO form: one wide volatile access, because a device register is a
        /// single unit and byte accesses are not equivalent for every device.
        T get() const volatile {
            return load_mmio(_bytes);
        }

        operator T() const {
            return get();
        }

        operator T() const volatile {
            return get();
        }

        le& operator=(T value) {
            set(value);

            return *this;
        }

        /// void on purpose: a discarded volatile reference would make GCC
        /// warn that the implicit dereference does not access the object.
        void operator=(T value) volatile {
            set(value);
        }

        void set(T value) {
            detail::store(_bytes, static_cast<storage_type>(value), byte_order::little);
        }

        /// MMIO form: one wide volatile access, because a device register is a
        /// single unit and byte accesses are not equivalent for every device.
        void set(T value) volatile {
            store_mmio(_bytes, value);
        }

        static T load_mmio(const volatile void* address) {
            const storage_type wire =
                *reinterpret_cast<const volatile storage_type*>(address);

            return static_cast<T>(host_little_endian ? wire : byteswap(wire));
        }

        static void store_mmio(volatile void* address, T value) {
            const storage_type wire = static_cast<storage_type>(value);

            *reinterpret_cast<volatile storage_type*>(address) =
                host_little_endian ? wire : byteswap(wire);
        }

        static T load(const void* source) {
            return static_cast<T>(detail::load<storage_type>(
                static_cast<const u8*>(source), byte_order::little));
        }

        void store(void* destination) const {
            detail::store(static_cast<u8*>(destination), static_cast<storage_type>(get()),
                          byte_order::little);
        }

        private:
        // The MMIO forms cast this storage to storage_type*, so it must carry
        // the wire type's alignment, not just byte alignment.
        alignas(storage_type) u8 _bytes[sizeof(T)]{};
    };

    template <typename T>
    class be {
        using storage_type = typename detail::wire_type<T>::type;

        static_assert(sizeof(storage_type) == 1 || sizeof(storage_type) == 2 ||
                      sizeof(storage_type) == 4 || sizeof(storage_type) == 8);

        public:
        using value_type = T;

        be() = default;

        explicit be(T value) {
            set(value);
        }

        T get() const {
            return static_cast<T>(detail::load<storage_type>(_bytes, byte_order::big));
        }

        /// MMIO form: one wide volatile access, because a device register is a
        /// single unit and byte accesses are not equivalent for every device.
        T get() const volatile {
            return load_mmio(_bytes);
        }

        operator T() const {
            return get();
        }

        operator T() const volatile {
            return get();
        }

        be& operator=(T value) {
            set(value);

            return *this;
        }

        /// void on purpose: a discarded volatile reference would make GCC
        /// warn that the implicit dereference does not access the object.
        void operator=(T value) volatile {
            set(value);
        }

        void set(T value) {
            detail::store(_bytes, static_cast<storage_type>(value), byte_order::big);
        }

        /// MMIO form: one wide volatile access, because a device register is a
        /// single unit and byte accesses are not equivalent for every device.
        void set(T value) volatile {
            store_mmio(_bytes, value);
        }

        static T load_mmio(const volatile void* address) {
            const storage_type wire =
                *reinterpret_cast<const volatile storage_type*>(address);

            return static_cast<T>(host_little_endian ? byteswap(wire) : wire);
        }

        static void store_mmio(volatile void* address, T value) {
            const storage_type wire = static_cast<storage_type>(value);

            *reinterpret_cast<volatile storage_type*>(address) =
                host_little_endian ? byteswap(wire) : wire;
        }

        static T load(const void* source) {
            return static_cast<T>(detail::load<storage_type>(
                static_cast<const u8*>(source), byte_order::big));
        }

        void store(void* destination) const {
            detail::store(static_cast<u8*>(destination), static_cast<storage_type>(get()),
                          byte_order::big);
        }

        private:
        // The MMIO forms cast this storage to storage_type*, so it must carry
        // the wire type's alignment, not just byte alignment.
        alignas(storage_type) u8 _bytes[sizeof(T)]{};
    };

    /// The CPU's own byte order: no swap on load or store.  This is the right
    /// wire for a register block whose byte order follows the CPU (the common
    /// MMIO case); le/be are for buses that fix an order.
    template <typename T>
    class native {
        using storage_type = typename detail::wire_type<T>::type;

        static_assert(sizeof(storage_type) == 1 || sizeof(storage_type) == 2 ||
                      sizeof(storage_type) == 4 || sizeof(storage_type) == 8);

        public:
        using value_type = T;

        native() = default;

        explicit native(T value) {
            set(value);
        }

        T get() const {
            return static_cast<T>(detail::assemble<storage_type>(_bytes));
        }

        /// MMIO form: one wide volatile access, because a device register is a
        /// single unit and byte accesses are not equivalent for every device.
        T get() const volatile {
            return load_mmio(_bytes);
        }

        operator T() const {
            return get();
        }

        operator T() const volatile {
            return get();
        }

        native& operator=(T value) {
            set(value);

            return *this;
        }

        /// void on purpose: a discarded volatile reference would make GCC
        /// warn that the implicit dereference does not access the object.
        void operator=(T value) volatile {
            set(value);
        }

        void set(T value) {
            detail::disassemble(_bytes, static_cast<storage_type>(value));
        }

        /// MMIO form: one wide volatile access, because a device register is a
        /// single unit and byte accesses are not equivalent for every device.
        void set(T value) volatile {
            store_mmio(_bytes, value);
        }

        static T load_mmio(const volatile void* address) {
            return static_cast<T>(
                *reinterpret_cast<const volatile storage_type*>(address));
        }

        static void store_mmio(volatile void* address, T value) {
            *reinterpret_cast<volatile storage_type*>(address) =
                static_cast<storage_type>(value);
        }

        static T load(const void* source) {
            return static_cast<T>(
                detail::assemble<storage_type>(static_cast<const u8*>(source)));
        }

        void store(void* destination) const {
            detail::disassemble(static_cast<u8*>(destination),
                                static_cast<storage_type>(get()));
        }

        private:
        // The MMIO forms cast this storage to storage_type*, so it must carry
        // the wire type's alignment, not just byte alignment.
        alignas(storage_type) u8 _bytes[sizeof(T)]{};
    };
} // namespace astia::core
