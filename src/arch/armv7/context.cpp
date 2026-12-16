#include "context.hpp"

namespace astia::arch::armv7 {
    namespace {
        // r4-r12 plus the return address: ten words keeps the frame 8-byte
        // aligned for the AAPCS call into the entry function.
        constexpr u32 frame_words = 10;

        constexpr u32 entry_index    = 0; // r4
        constexpr u32 argument_index = 1; // r5
        constexpr u32 link_index     = 9; // restored into pc
    } // namespace

    bool context_prepare(context& value, void* stack_top, context_entry entry,
                         void* argument) {
        if (stack_top == nullptr || entry == nullptr)
            return false;

        const usz top = reinterpret_cast<usz>(stack_top);

        if ((top & 7u) != 0)
            return false;

        auto* frame = reinterpret_cast<u32*>(top) - frame_words;

        for (u32 index = 0; index < frame_words; ++index) {
            frame[index] = 0;
        }

        frame[entry_index]    = static_cast<u32>(reinterpret_cast<usz>(entry));
        frame[argument_index] = static_cast<u32>(reinterpret_cast<usz>(argument));
        frame[link_index] =
            static_cast<u32>(reinterpret_cast<usz>(&armv7_context_bootstrap));

        value.sp = static_cast<u32>(reinterpret_cast<usz>(frame));

        return true;
    }
} // namespace astia::arch::armv7
