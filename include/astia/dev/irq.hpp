#pragma once

#include <astia/common.hpp>
#include <astia/dev/capabilities.hpp>

namespace astia::dev {
    /// A listener on an interrupt source.  The interrupt dispatch calls irq()
    /// on every attached listener, in attachment order, in interrupt context.
    class irqable {
        public:
        virtual ~irqable() = default;

        virtual void irq() = 0;
    };

    /// One interrupt source -- a legacy line or a message vector -- with the
    /// listeners attached to it.  The handle is shared: every listener attaches
    /// to the same object and the source is claimed while the list is not
    /// empty.  device_info hands the handle out; irqable is the callback.
    class irq {
        public:
        virtual ~irq() = default;

        virtual bool attach(irqable& listener) = 0;
        virtual bool detach(irqable& listener) = 0;
        virtual bool unmask()                  = 0;
        virtual bool active() const            = 0;

        /// Legacy line number, or the vector table index for a message.
        virtual u32 line() const = 0;
    };
} // namespace astia::dev
