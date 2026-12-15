#pragma once

#include <astia/common.hpp>
#include <astia/input/event.hpp>
#include <astia/input/key.hpp>

namespace astia::ps2 {
    /// The PS/2 decoder's vocabulary is the input core's common key identity:
    /// this driver owns the set-2 to logical-key mapping, nothing else.
    using key       = astia::input::key;
    using key_event = astia::input::key_event;

    class set2_decoder {
        public:
        key_event feed(u8 byte);
        void      reset();

        private:
        enum class state : u8 {
            normal,
            break_code,
            extended,
            extended_break,
            pause,
        };

        key_event handle_prefix(u8 byte);

        state _state       = state::normal;
        u32   _pause_index = 0;
    };
} // namespace astia::ps2
