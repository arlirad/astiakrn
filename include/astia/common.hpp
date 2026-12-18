#pragma once

namespace astia {
    /// Common type definitions and constants
    using u8  = unsigned char;
    using u16 = unsigned short;
    using u32 = unsigned int;
    using u64 = unsigned long long;

    using i8  = signed char;
    using i16 = short;
    using i32 = int;
    using i64 = long long;

    using usz = __SIZE_TYPE__;
    using isz = __PTRDIFF_TYPE__;

    struct fd_t {
        i32 value        = -1;
        constexpr fd_t() = default;

        constexpr explicit fd_t(i32 raw) : value(raw) {}

        constexpr bool operator==(fd_t other) const {
            return value == other.value;
        }
        constexpr bool operator!=(fd_t other) const {
            return value != other.value;
        }
    };

    template <typename Tag>
    struct domain_id {
        u32 value             = 0;
        constexpr domain_id() = default;

        constexpr explicit domain_id(u32 raw) : value(raw) {}

        constexpr explicit operator u32() const {
            return value;
        }

        constexpr bool operator==(domain_id other) const {
            return value == other.value;
        }
        constexpr bool operator!=(domain_id other) const {
            return value != other.value;
        }
    };

    struct uid_tag;
    struct gid_tag;
    struct pid_tag;
    struct pgrp_tag;
    using uid_t  = domain_id<uid_tag>;
    using gid_t  = domain_id<gid_tag>;
    using pid_t  = domain_id<pid_tag>;
    using pgrp_t = domain_id<pgrp_tag>;

    constexpr pid_t pid_from_raw(u32 raw) {
        return pid_t{raw};
    }

    constexpr pgrp_t pgrp_from_raw(u32 raw) {
        return pgrp_t{raw};
    }

    /// Explicitly name the ABI conversion at syscall boundaries.
    template <typename Tag>
    constexpr u32 raw_id(domain_id<Tag> id) {
        return static_cast<u32>(id);
    }

    /// Explicit vocabulary for values that otherwise tend to be naked u64s
    /// or machine-sized integers at subsystem boundaries. These are aliases,
    /// not wrapper types, so they preserve the existing ABI and arithmetic.
    using byte_t   = u8;
    using bytes_t  = usz;
    using count_t  = usz;
    using offset_t = usz;
    using paddr_t  = u64;
    using vaddr_t  = u64;

    inline constexpr usz cache_line_bytes = 64;

    /// Kernel page geometry.  Keep the size and its low-bit mask together so
    /// generic memory code does not grow independent copies of the geometry.
    namespace mm {
        // A port whose MMU page size is not the compile-time default (for
        // A port whose MMU page size is not the compile-time default (for
        // example 64 KiB PowerPC or 16 KiB MIPS configurations) sets
        // ASTIA_PAGE_SIZE_OVERRIDE in its build flags instead of editing this
        // chain.  Keep the chain append-only: add new architectures after the
        // last case, never reorder it.
#if defined(ASTIA_PAGE_SIZE_OVERRIDE)
        inline constexpr usz page_size = ASTIA_PAGE_SIZE_OVERRIDE;
#elif defined(__x86_64__)
        inline constexpr usz page_size = 4096;
#elif defined(__aarch64__)
        inline constexpr usz page_size = 4096;
#elif defined(__arm__)
        inline constexpr usz page_size = 4096;
#elif defined(__riscv)
        inline constexpr usz page_size = 4096;
#elif defined(__mips__)
        inline constexpr usz page_size = 4096;
#elif defined(__i386__)
        inline constexpr usz page_size = 4096;
#elif defined(__powerpc__) || defined(__PPC__)
        inline constexpr usz page_size = 4096;
#else
#error "Astia kernel page geometry is unsupported on this target"
#endif
        inline constexpr u64 page_mask = page_size - 1;
    } // namespace mm

    /// Time conversion factors used by kernel clocks and deadlines. These are
    /// constants rather than converting duration types so existing raw-count
    /// arithmetic and ABI representations remain unchanged.
    inline constexpr u64 nanoseconds_per_microsecond  = 1000ull;
    inline constexpr u64 microseconds_per_millisecond = 1000ull;
    inline constexpr u64 milliseconds_per_second      = 1000ull;

    inline constexpr u64 nanoseconds_per_millisecond = 1000000ull;
    inline constexpr u64 microseconds_per_second     = 1000000ull;

    inline constexpr u64 nanoseconds_per_second = 1000000000ull;

    inline constexpr u64 seconds_per_minute = 60ull;
    inline constexpr u64 minutes_per_hour   = 60ull;
    inline constexpr u64 hours_per_day      = 24ull;

    inline constexpr u64 nanoseconds_per_minute =
        seconds_per_minute * nanoseconds_per_second;
    inline constexpr u64 nanoseconds_per_hour = minutes_per_hour * nanoseconds_per_minute;
    inline constexpr u64 nanoseconds_per_day  = hours_per_day * nanoseconds_per_hour;

    /// Duration literals in nanoseconds, the kernel's raw time unit: `500_ms`
    /// is the same count `timeout_ns()` and the timer deadlines take.  `_min`
    /// and `_day` avoid the names chrono spells differently.
    consteval u64 operator""_ns(unsigned long long value) {
        return value;
    }

    consteval u64 operator""_us(unsigned long long value) {
        return value * nanoseconds_per_microsecond;
    }

    consteval u64 operator""_ms(unsigned long long value) {
        return value * nanoseconds_per_millisecond;
    }

    consteval u64 operator""_s(unsigned long long value) {
        return value * nanoseconds_per_second;
    }

    consteval u64 operator""_min(unsigned long long value) {
        return value * nanoseconds_per_minute;
    }

    consteval u64 operator""_h(unsigned long long value) {
        return value * nanoseconds_per_hour;
    }

    consteval u64 operator""_day(unsigned long long value) {
        return value * nanoseconds_per_day;
    }

    /// Binary byte-size units.  `wide_bytes_t` carries the units that do not
    /// fit a 64-bit address space (ZiB, YiB) without wrapping silently.  32-bit
    /// targets have no 128-bit integer type; there the widest unit is the
    /// 64-bit one and the two 128-bit literals are not provided.
#if defined(__SIZEOF_INT128__)
    __extension__ using wide_bytes_t = unsigned __int128;
#else
    using wide_bytes_t = u64;
#endif

    consteval bytes_t operator""_b(unsigned long long value) {
        return static_cast<bytes_t>(value);
    }

    consteval bytes_t operator""_kib(unsigned long long value) {
        return static_cast<bytes_t>(value * 1024ull);
    }

    consteval bytes_t operator""_mib(unsigned long long value) {
        return static_cast<bytes_t>(value * 1024ull * 1024ull);
    }

    consteval bytes_t operator""_gib(unsigned long long value) {
        return static_cast<bytes_t>(value * 1024ull * 1024ull * 1024ull);
    }

    consteval bytes_t operator""_tib(unsigned long long value) {
        return static_cast<bytes_t>(wide_bytes_t{value} << 40);
    }

    consteval bytes_t operator""_pib(unsigned long long value) {
        return static_cast<bytes_t>(wide_bytes_t{value} << 50);
    }

    consteval bytes_t operator""_eib(unsigned long long value) {
        return static_cast<bytes_t>(wide_bytes_t{value} << 60);
    }

#if defined(__SIZEOF_INT128__)
    consteval wide_bytes_t operator""_zib(unsigned long long value) {
        return wide_bytes_t{value} << 70;
    }

    consteval wide_bytes_t operator""_yib(unsigned long long value) {
        return wide_bytes_t{value} << 80;
    }
#endif
} // namespace astia
