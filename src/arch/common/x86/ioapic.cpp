#include <astia/arch/x86/ioapic.hpp>

namespace astia::arch::x86 {
    namespace {
        volatile u32* register_at(volatile u8* base, u32 offset) {
            return reinterpret_cast<volatile u32*>(base + offset);
        }
    } // namespace

    u32 ioapic_read(volatile u8* base, u32 reg) {
        *register_at(base, ioapic_selector) = reg;

        return *register_at(base, ioapic_window);
    }

    void ioapic_write(volatile u8* base, u32 reg, u32 value) {
        *register_at(base, ioapic_selector) = reg;
        *register_at(base, ioapic_window)   = value;
    }

    u32 ioapic_redirection_count(volatile u8* base) {
        return ((ioapic_read(base, ioapic_version) >> 16) & 0xffu) + 1u;
    }

    bool ioapic_route(volatile u8* base, u32 gsi, redirection_entry entry) {
        if (base == nullptr || gsi >= ioapic_redirection_count(base))
            return false;

        ioapic_write(base, ioapic_redirection + 2u * gsi, entry.low);
        ioapic_write(base, ioapic_redirection + 2u * gsi + 1u, entry.high);

        return true;
    }
} // namespace astia::arch::x86
