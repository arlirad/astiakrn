#include <astia/sysvars.hpp>

#include <new>

namespace astia::sysvars {
    bool string::write(span<const char> value) {
        if (value.size() + 1 > string_capacity_max)
            return false;

        auto* payload = new (std::nothrow) text;
        if (payload == nullptr)
            return false;

        payload->length = static_cast<u32>(value.size());

        for (usz i = 0; i < value.size(); ++i) {
            payload->bytes[i] = value[i];
        }

        payload->bytes[value.size()] = '\0';

        // A failed control-block allocation destroys the payload and leaves
        // the previous value published.
        text_ptr next(payload);

        if (!next)
            return false;

        text_ptr previous;

        {
            core::spinlock_guard guard(_lock);

            previous = static_cast<text_ptr&&>(_value);
            _value   = static_cast<text_ptr&&>(next);
        }

        // `previous` is released here, outside the lock: the last snapshot
        // may free the old text in this thread.
        return true;
    }

    bool string::write(const char* value) {
        if (value == nullptr)
            return false;

        usz length = 0;

        while (length < string_capacity_max && value[length] != '\0') {
            ++length;
        }

        return write(span<const char>(value, length));
    }

    u32 string::value_size() const {
        const auto snapshot = read();

        return snapshot ? snapshot->length + 1 : 1;
    }

    bool string::load(span<char> out, usz& length) const {
        if (out.empty())
            return false;

        // The snapshot keeps the immutable text alive through the copy, so
        // the actual bytes are read without the cell lock.
        const auto snapshot = read();

        length = snapshot ? snapshot->length : 0;

        if (out.size() < length + 1)
            return false;

        for (usz i = 0; i < length; ++i) {
            out[i] = snapshot->bytes[i];
        }

        out[length] = '\0';

        return true;
    }
} // namespace astia::sysvars
