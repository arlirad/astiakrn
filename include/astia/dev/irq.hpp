#pragma once

#include <astia/common.hpp>
#include <astia/dev/capabilities.hpp>

namespace astia::dev {
    class irqable;

    /// One interrupt source -- a legacy line or a message vector -- with the
    /// listeners attached to it.  The handle is shared: every listener attaches
    /// to the same object and the source is claimed while the list is not
    /// empty.
    class irq {
        public:
        virtual ~irq() = default;

        virtual bool attach(irqable& listener) = 0;
        virtual bool detach(irqable& listener) = 0;
        virtual bool unmask()                  = 0;
        virtual bool active() const            = 0;

        /// True when the claimed source delivers message-signaled interrupts
        /// (MSI/MSI-X) rather than a legacy line or the timer fallback.
        virtual bool message_signaled() const {
            return false;
        }

        /// True when the source is the timer-backed fallback rather than a
        /// hardware interrupt.
        virtual bool polled() const {
            return false;
        }

        /// Legacy line number, or the vector table index for a message.
        virtual u32 line() const = 0;

        /// Ask the source to deliver through its timer-backed fallback even
        /// when a message vector is available: a device whose driver does not
        /// configure MSI-X would never be signalled on that vector.
        virtual void prefer_polled(bool) {}
    };

    /// A listener on an interrupt source.  The interrupt dispatch calls irq()
    /// on every attached listener, in attachment order, in interrupt context.
    /// The listener owns the handle it uses, so device_info carries none.
    class irqable {
        public:
        virtual ~irqable() = default;

        virtual void irq() = 0;

        /// Bind the source this listener will use.
        void use(astia::dev::irq& source) {
            _irq = &source;
        }

        astia::dev::irq* source() const {
            return _irq;
        }

        /// Join and leave the source's list; no argument because the irqable
        /// is the listener.
        bool claim() {
            return _irq != nullptr && _irq->attach(*this);
        }

        bool release() {
            return _irq == nullptr || _irq->detach(*this);
        }

        bool unmask() {
            return _irq != nullptr && _irq->unmask();
        }

        private:
        astia::dev::irq* _irq = nullptr;
    };
} // namespace astia::dev
