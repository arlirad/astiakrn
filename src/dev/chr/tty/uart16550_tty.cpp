#include "uart16550_tty.hpp"

#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/timer.hpp>
#include <astia/memory.hpp>

#include "../../console.hpp"
#include "../../device_file.hpp"
#include "aio.hpp"
#include "proc.hpp"
#include "virtual_tty.hpp"

/*
 * COM1 (the classic 0x3F8 port pair), driven two ways — as a device
 * in the blk/char/net split: a uart16550 is a tty, so the line
 * discipline (termios, TCGETS/TCSETS, the divisor speed table) lives
 * in the tty layer, the byte moving in the driver, and the ring
 * engine reaches the port through the generic device adapters.
 *
 * Polled face: polled_putc() spins on LSR.THRE and writes THR.
 * Bounded — a wedged UART drops the byte instead of hanging the
 * caller, which matters because every early-boot log line and every
 * fatal exception dump goes through here before any init step has run.
 *
 * Async face: the receive FIFO drains into the per-port byte queue
 * from the IRQ4 handler, which then nudges the ring engine
 * (sys::io_device_ready).  A parked OP_READ wakes with the bytes that
 * arrived; OP_WRITE drains the UART through the dispatch path.  The
 * boot selftest closes the loop in UART loopback mode: what it writes
 * through the ring comes back through the receive interrupt, so the
 * submit -> park -> IRQ -> complete cycle is proven on every boot
 * without any external uart16550 input.
 *
 * Locking: the byte queue is single-producer (the IRQ) and
 * single-consumer (whichever face pops — guarded by the interrupt gate
 * because both ring dispatch and the IRQ's own retry may consume).
 */

namespace astia::dev {
    namespace {
        // 16550 register offsets from the port base.
        constexpr u32 reg_data = 0; // RBR (r) / THR (w) / DLL (DLAB on)
        constexpr u32 reg_ier  = 1; // IER / DLM (DLAB on)
        constexpr u32 reg_fcr  = 2; // FCR (w)
        constexpr u32 reg_lcr  = 3;
        constexpr u32 reg_mcr  = 4;
        constexpr u32 reg_lsr  = 5;

        constexpr u8 lsr_data_ready = 0x01;
        constexpr u8 lsr_thre       = 0x20;
        constexpr u8 lsr_temt       = 0x40;

        constexpr u8 ier_rx_ready = 0x01; // ERBFI: data-ready interrupt
        constexpr u8 ier_tx_empty = 0x02; // ETBEI: transmitter-empty interrupt

        constexpr u8 fcr_enable = 0x07; // FIFOs on, both cleared, 1-byte trigger
        constexpr u8 lcr_dlab   = 0x80;
        constexpr u8 lcr_break  = 0x40;
        constexpr u8 lcr_8n1    = 0x03;

        constexpr u8   mcr_dtr        = 0x01;
        constexpr u8   mcr_rts        = 0x02;
        constexpr u8   mcr_out2       = 0x08; // gates the IRQ line onto the PIC
        constexpr u8   mcr_loopback   = 0x10;
        constexpr char device_path[]  = "/dev/tts0";
        constexpr char console_path[] = "/dev/console";

        // Tags are private to this boot selftest; completion order is not fixed.
        enum : u64 {
            ring_tag_open            = 0xC0DE00,
            ring_tag_read            = 0xC0DE01,
            ring_tag_write           = 0xC0DE02,
            ring_tag_collect         = 0xC0DE03,
            ring_tag_close           = 0xC0DE04,
            ring_tag_dup             = 0xC0DE05,
            ring_tag_dup2            = 0xC0DE06,
            ring_tag_alias_close     = 0xC0DE07,
            ring_tag_repeated_read   = 0xC0DE08,
            ring_tag_canonical_read  = 0xC0DE09,
            ring_tag_canonical_write = 0xC0DE0A,
        };

        constexpr char ring_payload[]       = "ping";
        constexpr u32  ring_payload_len     = sizeof(ring_payload) - 1;
        constexpr char repeated_payload[]   = "echo\n";
        constexpr u32  repeated_payload_len = sizeof(repeated_payload) - 1;

        // QEMU answers THR instantly and real hardware shifts a byte in
        // under 100 µs at 115200; the cap fires only on a dead port,
        // where losing a console byte beats wedging the boot.
        // Bounded polling policy so a broken UART cannot hang the caller.
        constexpr u32 transmitter_ready_spin_limit = 1u << 22;

        // Upper bound on the busy hold of a break; reached only when the
        // nanosecond clock has stalled.
        constexpr u32 break_hold_spin_limit = 1u << 24;

        // At least one character time at 115200 baud is ~87 us; a decisecond
        // is the historical hold and comfortably covers any line rate.
        constexpr u64 break_hold_ns = 100'000'000ull;

        // Function-local: a namespace-scope uart16550_tty would register its
        // destructor in .init_array, and the x86_64 entry runs no static
        // constructors (astiakrn#419/#1255).  The initializer is a constant
        // expression, so the polled console still works before (and without)
        // any constructor having run, while RX state and cursors stay
        // writable.
        //
        // First use is single-threaded: only boot code calls the polled
        // console before threads exist, and the kernel builds with
        // -fno-threadsafe-statics, so the .bss guard is read without a lock.
        // The guard is valid from the first instruction: both boot paths
        // zero .bss before entry (the EFI stub zeroes p_memsz - p_filesz in
        // zero_segment_area() in src/boot/efi/uki/loader.cpp; QEMU's PVH ELF
        // loader does the same), so the first call always sees a zero guard
        // and runs the initializer.
#ifndef ASTIA_UART16550_HOST_TEST
        uart16550_tty& com1() {
            static uart16550_tty value{"tts0", uart16550_platform_pio,
                                       uart16550_platform_irq, uart16550_base};

            return value;
        }

        // Function-local so the kernel keeps no .init_array entry for the
        // destructor registration: the object lives for the whole kernel.
        // First use is single-threaded (boot), like com1().
        device_file& com1_file() {
            static device_file value{&com1()};

            return value;
        }

        void uart16550_irq_handler() {
            com1().irq();
        }

        void console_putc(char c) {
            com1().polled_putc(c);
        }

        void console_puts(const char* s) {
            while (*s != '\0') {
                console_putc(*s++);
            }
        }
#endif

#ifndef ASTIA_UART16550_HOST_TEST
        // The selftest body.  Returns null on success, else a reason —
        // the caller reports it only after loopback is off, because
        // while the loop is closed every console byte goes back into
        // the receive FIFO instead of out the port.
        const char* ring_selftest_body(astia_rings* ring, char* got) {
            // Open the device through the VFS first.  The rest of this
            // test deliberately uses the returned descriptor rather
            // than the standard descriptors installed at init time.
            astia_sqe* s = astia_sqe_slot(ring);
            if (s == nullptr)
                return "sq full (open)";

            *s           = astia_sqe{};
            s->op        = OP_OPENAT;
            s->fd        = -1; // current VFS has one exact-path namespace
            s->address   = reinterpret_cast<u64>(device_path);
            s->op_flags  = ASTIA_AIO_O_RDWR;
            s->aux       = 0;
            s->user_data = ring_tag_open;

            astia_sq_publish(ring, 1);

            if (sys::io_submit(ring, 1) < 0)
                return "open kick failed";

            astia_cqe* open_cqe = astia_cq_peek(ring);

            if (open_cqe == nullptr || open_cqe->user_data != ring_tag_open ||
                open_cqe->result < 0)
                return "open mismatch";

            i32 fd = open_cqe->result;

            astia_cq_consume(ring, 1);

            // dup shares the open file description, then dup2 aliases
            // that same description at an explicitly selected handle.
            s = astia_sqe_slot(ring);
            if (s == nullptr)
                return "sq full (dup)";

            *s           = astia_sqe{};
            s->op        = OP_DUP;
            s->fd        = fd;
            s->user_data = ring_tag_dup;

            astia_sq_publish(ring, 1);

            if (sys::io_submit(ring, 1) < 0)
                return "dup kick failed";

            astia_cqe* dup_cqe = astia_cq_peek(ring);

            if (dup_cqe == nullptr || dup_cqe->user_data != ring_tag_dup ||
                dup_cqe->result < 0)
                return "dup mismatch";

            const i32 dup_fd = dup_cqe->result;

            astia_cq_consume(ring, 1);

            s = astia_sqe_slot(ring);
            if (s == nullptr)
                return "sq full (dup2)";

            *s           = astia_sqe{};
            s->op        = OP_DUP2;
            s->fd        = dup_fd;
            s->offset    = 5;
            s->user_data = ring_tag_dup2;

            astia_sq_publish(ring, 1);

            if (sys::io_submit(ring, 1) < 0)
                return "dup2 kick failed";

            astia_cqe* dup2_cqe = astia_cq_peek(ring);

            if (dup2_cqe == nullptr || dup2_cqe->user_data != ring_tag_dup2 ||
                dup2_cqe->result != 5)
                return "dup2 mismatch";

            astia_cq_consume(ring, 1);

            // Close the original two aliases and continue using only
            // the dup2 target.  The shared open_file must survive both
            // closes and remain usable through descriptor 5.
            const i32 aliases[2] = {fd, dup_fd};

            for (u32 alias = 0; alias < 2; ++alias) {
                const i32 close_fd = aliases[alias];

                s = astia_sqe_slot(ring);
                if (s == nullptr)
                    return "sq full (alias close)";

                *s    = astia_sqe{};
                s->op = OP_CLOSE;
                s->fd = close_fd;
                s->user_data =
                    ring_tag_alias_close + static_cast<u64>(close_fd == dup_fd);

                astia_sq_publish(ring, 1);

                if (sys::io_submit(ring, 1) < 0)
                    return "alias close kick failed";

                astia_cqe* c = astia_cq_peek(ring);

                if (c == nullptr || c->result != 0)
                    return "alias close mismatch";

                astia_cq_consume(ring, 1);
            }

            fd = 5;

            // As a userspace client would: fill SQEs through the ABI
            // helpers, publish, kick.  The READ goes in first so it is
            // guaranteed to park — no data exists yet — and the WRITE
            // is what frees it, from IRQ4, once the bytes loop back.
            s = astia_sqe_slot(ring);
            if (s == nullptr)
                return "sq full";

            *s           = astia_sqe{};
            s->op        = OP_READ;
            s->fd        = fd;
            s->address   = reinterpret_cast<u64>(got);
            s->length    = ring_payload_len;
            s->user_data = ring_tag_read;

            astia_sq_publish(ring, 1);

            s = astia_sqe_slot(ring);
            if (s == nullptr)
                return "sq full (write)";

            *s           = astia_sqe{};
            s->op        = OP_WRITE;
            s->fd        = fd;
            s->address   = reinterpret_cast<u64>(ring_payload);
            s->length    = ring_payload_len;
            s->user_data = ring_tag_write;

            astia_sq_publish(ring, 1);

            // One kick submits both and waits for both completions; the
            // read's arrives from the receive interrupt, the write's
            // from the dispatch itself.  100 ticks is a generous second.
            const long rc = sys::io_submit(ring, 2);
            if (rc < 0)
                return "kick failed";

            // Reap by tag: completion order is not an ABI promise.
            long first_read_count  = -1;
            long first_write_count = -1;

            for (u32 wait = 0;
                 wait < 100000 && (first_read_count < 0 || first_write_count < 0);
                 ++wait) {
                while (astia_cqe* c = astia_cq_peek(ring)) {
                    if (c->user_data == ring_tag_read)
                        first_read_count = c->result;
                    else if (c->user_data == ring_tag_write)
                        first_write_count = c->result;

                    astia_cq_consume(ring, 1);
                }

                astia::arch::cpu::relax();
            }

            if (first_write_count != static_cast<long>(ring_payload_len) ||
                first_read_count < 1)
                return "first pass mismatch";

            u32 have = static_cast<u32>(first_read_count);

            // The interrupt may complete the parked read on the first
            // looped-back byte, so the tail of the payload arrives
            // through follow-up reads — park, wake, repeat until the
            // string is whole.
            for (u32 round = 0; have < ring_payload_len && round < 8; ++round) {
                s = astia_sqe_slot(ring);
                if (s == nullptr)
                    return "sq full (collect)";

                *s           = astia_sqe{};
                s->op        = OP_READ;
                s->fd        = fd;
                s->address   = reinterpret_cast<u64>(got + have);
                s->length    = ring_payload_len - have;
                s->user_data = ring_tag_collect + round;

                astia_sq_publish(ring, 1);

                const long r2 = sys::io_submit(ring, 1);
                if (r2 < 0)
                    return "collect kick failed";

                astia_cqe* c = astia_cq_peek(ring);

                if (c == nullptr || c->user_data != ring_tag_collect + round ||
                    c->result < 1)
                    return "collect mismatch";

                have += static_cast<u32>(c->result);

                astia_cq_consume(ring, 1);
            }

            if (have != ring_payload_len)
                return "short read";

            if (memcmp(got, ring_payload, ring_payload_len) != 0)
                return "payload mismatch";

            termios canonical_termios{};

            if (com1().ioctl(TCGETS, &canonical_termios, sizeof(canonical_termios)) < 0)
                return "canonical termios get failed";

            canonical_termios.c_iflag     = ICRNL;
            canonical_termios.c_oflag     = 0;
            canonical_termios.c_lflag     = ICANON;
            canonical_termios.c_cc[VMIN]  = 1;
            canonical_termios.c_cc[VTIME] = 0;

            if (com1().ioctl(TCSETSF, &canonical_termios, sizeof(canonical_termios)) < 0)
                return "canonical termios set failed";

            char canonical_bytes[repeated_payload_len]{};

            s = astia_sqe_slot(ring);
            if (s == nullptr)
                return "sq full (canonical read)";

            *s           = astia_sqe{};
            s->op        = OP_READ;
            s->fd        = 0;
            s->address   = reinterpret_cast<u64>(canonical_bytes);
            s->length    = repeated_payload_len;
            s->user_data = ring_tag_canonical_read;

            astia_sq_publish(ring, 1);

            s = astia_sqe_slot(ring);
            if (s == nullptr)
                return "sq full (canonical write)";

            *s           = astia_sqe{};
            s->op        = OP_WRITE;
            s->fd        = fd;
            s->address   = reinterpret_cast<u64>(repeated_payload);
            s->length    = repeated_payload_len;
            s->user_data = ring_tag_canonical_write;

            astia_sq_publish(ring, 1);

            if (sys::io_submit(ring, 2) < 0)
                return "canonical kick failed";

            long canonical_read_count  = -1;
            long canonical_write_count = -1;
            u32  canonical_cqes        = 0;

            for (u32 wait = 0; wait < 100000 && canonical_cqes < 2; ++wait) {
                while (astia_cqe* c = astia_cq_peek(ring)) {
                    ++canonical_cqes;

                    if (c->user_data == ring_tag_canonical_read)
                        canonical_read_count = c->result;
                    else if (c->user_data == ring_tag_canonical_write)
                        canonical_write_count = c->result;
                    else
                        return "canonical duplicate completion";

                    astia_cq_consume(ring, 1);
                }

                astia::arch::cpu::relax();
            }

            if (canonical_cqes != 2 ||
                canonical_read_count != static_cast<long>(repeated_payload_len) ||
                canonical_write_count != static_cast<long>(repeated_payload_len) ||
                memcmp(canonical_bytes, repeated_payload, repeated_payload_len) != 0)
                return "canonical mismatch";

            termios raw_repeated_termios{};

            if (com1().ioctl(TCGETS, &raw_repeated_termios,
                             sizeof(raw_repeated_termios)) < 0)
                return "termios setup failed";

            raw_repeated_termios.c_iflag     = 0;
            raw_repeated_termios.c_oflag     = 0;
            raw_repeated_termios.c_lflag     = 0;
            raw_repeated_termios.c_cc[VMIN]  = 1;
            raw_repeated_termios.c_cc[VTIME] = 0;

            if (com1().ioctl(TCSETS, &raw_repeated_termios,
                             sizeof(raw_repeated_termios)) < 0)
                return "termios setup failed";

            com1().drain_rx();

            char repeated_bytes[repeated_payload_len]{};

            for (u32 round = 0; round < repeated_payload_len; ++round) {
                s = astia_sqe_slot(ring);
                if (s == nullptr)
                    return "sq full";

                *s           = astia_sqe{};
                s->op        = OP_READ;
                s->fd        = fd;
                s->address   = reinterpret_cast<u64>(&repeated_bytes[round]);
                s->length    = 1;
                s->user_data = ring_tag_repeated_read + round;

                astia_sq_publish(ring, 1);

                if (sys::io_submit(ring, 1) != 1)
                    return "read kick failed";

                com1().polled_putc(repeated_payload[round]);

                astia_cqe* c = nullptr;

                for (u32 wait = 0; wait < 100000; ++wait) {
                    c = astia_cq_peek(ring);
                    if (c != nullptr)
                        break;

                    astia::arch::cpu::relax();
                }

                if (c == nullptr || c->user_data != ring_tag_repeated_read + round ||
                    c->result != 1 || repeated_bytes[round] != repeated_payload[round])
                    return "repeated read mismatch";

                astia_cq_consume(ring, 1);
            }

            // Close through the same ring path.  This also proves the
            // returned descriptor was a real VFS file, not just a
            // transient device-table alias.
            s = astia_sqe_slot(ring);
            if (s == nullptr)
                return "sq full (close)";

            *s           = astia_sqe{};
            s->op        = OP_CLOSE;
            s->fd        = fd;
            s->user_data = ring_tag_close;

            astia_sq_publish(ring, 1);

            if (sys::io_submit(ring, 1) < 0)
                return "close kick failed";

            astia_cqe* close_cqe = astia_cq_peek(ring);

            if (close_cqe == nullptr || close_cqe->user_data != ring_tag_close ||
                close_cqe->result != 0)
                return "close mismatch";

            astia_cq_consume(ring, 1);

            return nullptr;
        }
#endif
    } // namespace

    bool uart16550_tty::tx_byte(u8 c) {
        for (u32 i = 0; i < transmitter_ready_spin_limit; ++i) {
            const auto status = _ports.read8(reg_lsr);
            if (!status)
                return false;

            if ((status.value & lsr_thre) != 0) {
                if (!_ports.write8(reg_data, c) || !_ports.write8(reg_ier, ier_rx_ready))
                    return false;

                return true;
            }
        }

        // tty::submit parks a write that cannot make progress. RX interrupts
        // cannot wake it when the transmitter becomes empty.
        if (!_ports.write8(reg_ier, static_cast<u8>(ier_rx_ready | ier_tx_empty)))
            return false;

        return false;
    }

    void uart16550_tty::polled_putc(char c) {
        (void) tx_byte(static_cast<u8>(c));
    }

    void uart16550_tty::rx_drain() {
        arch::interrupt_guard gate;
        core::spinlock_guard  lock(_rx_lock);

        bool ready = false;

        while (true) {
            const auto status = _ports.read8(reg_lsr);

            if (!status || (status.value & lsr_data_ready) == 0)
                break;

            const auto byte = _ports.read8(reg_data);
            if (!byte)
                break;

            if (tty_receive(byte.value) == tty_input_result::ready)
                ready = true;

            (void) virtual_tty_forward_input(byte.value);
        }

        if (ready)
            tty_input_ready();
    }

    void uart16550_tty::drain_rx() {
        (void) tty_discard_input();
    }

    long uart16550_tty::tty_discard_input() {
        arch::interrupt_guard gate;
        core::spinlock_guard  lock(_rx_lock);

        while (true) {
            const auto status = _ports.read8(reg_lsr);
            if (!status)
                return -EIO;

            if ((status.value & lsr_data_ready) == 0)
                break;

            if (!_ports.read8(reg_data))
                return -EIO;
        }

        return tty::tty_discard_input();
    }

    long uart16550_tty::tty_drain_output() {
        for (u32 i = 0; i < transmitter_ready_spin_limit; ++i) {
            const auto status = _ports.read8(reg_lsr);
            if (!status)
                return -EIO;

            if ((status.value & lsr_temt) != 0)
                return 0;
        }

        return -EIO;
    }

    long uart16550_tty::tty_send_break(int duration) {
        (void) duration;

        const auto lcr = _ports.read8(reg_lcr);
        if (!lcr)
            return -EIO;

        if (!_ports.write8(reg_lcr, static_cast<u8>(lcr.value | lcr_break)))
            return -EIO;

        // The break is a level on TXD, and a receiver only recognizes it
        // after at least one character time low.  The tty ioctl holds
        // _ioctl_lock with interrupts disabled, so the timer tick cannot
        // advance here; hold against the free-running nanosecond clock
        // (TSC/HPET) instead, bounded so a dead clock cannot wedge the
        // caller (astiakrn#1283).
        const u64 start = arch::timer_ns();

        for (u32 spin = 0; spin < break_hold_spin_limit; ++spin) {
            if (arch::timer_ns() - start >= break_hold_ns)
                break;
        }

        return _ports.write8(reg_lcr, lcr.value) ? 0 : -EIO;
    }

    // Read and write are implemented by tty; this class only owns the UART.

    void uart16550_tty::irq() {
        const auto ier = _ports.read8(reg_ier);
        const auto lsr = _ports.read8(reg_lsr);

        const bool tx_ready =
            ier && lsr && (ier.value & ier_tx_empty) != 0 && (lsr.value & lsr_thre) != 0;

        rx_drain();

        if (tx_ready && _ready_file != nullptr)
            sys::io_device_ready_context(_ready_file);
    }

    bool uart16550_tty::loopback(bool on) {
        const u8 mcr = mcr_dtr | mcr_rts | mcr_out2;

        return _ports.write8(reg_mcr, on ? static_cast<u8>(mcr | mcr_loopback) : mcr);
    }

    bool uart16550_tty::tty_putc(u8 byte) {
        return tx_byte(byte);
    }

    bool uart16550_tty::tty_output_ready() const {
        const auto status = _ports.read8(reg_lsr);
        if (!status)
            return false;

        if ((status.value & lsr_thre) != 0)
            return true;

        (void) _ports.write8(reg_ier, static_cast<u8>(ier_rx_ready | ier_tx_empty));

        return false;
    }

    bool uart16550_tty::write_byte(u8 byte) {
        return tx_byte(byte);
    }

    void uart16550_tty::tty_ready() {
        if (_ready_file != nullptr)
            sys::io_device_ready_context(_ready_file);
    }

    long uart16550_tty::tty_speed(speed_t speed) {
        // POSIX speed index -> 16550 divisor at the 1.8432 MHz clock
        // (baud = 115200 / divisor).  The line runs at exactly the
        // rates the table names; anything else is refused rather than
        // silently approximated.
        u16 divisor = 0;

        switch (speed) {
        case B0:
            divisor = 0; // line suspended

            break;
        case B300:
            divisor = 384;

            break;
        case B1200:
            divisor = 96;

            break;
        case B2400:
            divisor = 48;

            break;
        case B4800:
            divisor = 24;

            break;
        case B9600:
            divisor = 12;

            break;
        case B19200:
            divisor = 6;

            break;
        case B38400:
            divisor = 3;

            break;
        case B57600:
            divisor = 2;

            break;
        case B115200:
            divisor = 1;

            break;
        default:
            return -EINVAL;
        }

        const auto lcr = _ports.read8(reg_lcr);
        const auto ier = _ports.read8(reg_ier);

        if (!lcr || !ier)
            return -EIO;

        if (!_ports.write8(reg_lcr, static_cast<u8>(lcr.value | lcr_dlab)) ||
            !_ports.write8(reg_data, static_cast<u8>(divisor & 0xFF)) ||
            !_ports.write8(reg_ier, static_cast<u8>(divisor >> 8)) ||
            !_ports.write8(reg_lcr, lcr.value) || !_ports.write8(reg_ier, ier.value))
            return -EIO;

        return 0;
    }

    bool uart16550_tty::init_uart() {
        return _ports.write8(reg_ier, 0x00) &&     // interrupts off during bring-up
               _ports.write8(reg_lcr, lcr_dlab) && // divisor latch on
               _ports.write8(reg_data, 0x01) &&    // divisor low byte: 1 -> 115200
               _ports.write8(reg_ier, 0x00) && // divisor high byte (IER shares the latch)
               _ports.write8(reg_lcr, lcr_8n1) && // 8N1, latch off
               _ports.write8(reg_fcr, fcr_enable) &&
               _ports.write8(reg_mcr, mcr_dtr | mcr_rts | mcr_out2);
    }

#ifndef ASTIA_UART16550_HOST_TEST
    namespace {
        bool register_uart_node(const char* name) {
            fs::device_node_descriptor descriptor{};

            descriptor.name        = name;
            descriptor.node        = mm::shptr<fs::file>::borrowed(&com1_file());
            descriptor.type        = fs::file_type::character;
            descriptor.permissions = fs::default_character_device_permissions;
            descriptor.capabilities =
                static_cast<u32>(fs::device_node_capability::readable) |
                static_cast<u32>(fs::device_node_capability::writable) |
                static_cast<u32>(fs::device_node_capability::pollable) |
                static_cast<u32>(fs::device_node_capability::ioctlable);

            fs::device_node_handle handle{};

            return fs::register_device_node(descriptor, handle) == 0;
        }
    } // namespace

    bool uart16550_tty::init_irq() {
        // A polled-only port still publishes its device nodes and becomes the
        // diagnostic console; only the receive interrupt is skipped.
        const bool interrupt_line = _irq.valid();

        if (interrupt_line && !_irq.claim(uart16550_irq_handler))
            return false;

        if (!register_uart_node("tts0") || !register_uart_node("console"))
            return false;

        _ready_file = &com1_file();

        if (!register_console(console_path, &com1()))
            return false;

        if (!interrupt_line)
            return true;

        if (!_ports.write8(reg_ier, ier_rx_ready)) // data-ready interrupts on
            return false;

        return _irq.unmask();
    }

    bool uart16550_init() {
        return com1().init_uart();
    }

    bool uart16550_init_irq() {
        return com1().init_irq();
    }

    bool uart16550_ring_selftest() {
        console_puts("astia: uart16550 ring: start\n");

        struct termios saved_termios {};

        if (com1().ioctl(TCGETS, &saved_termios, sizeof(saved_termios)) < 0)
            return false;

        struct termios raw_termios = saved_termios;

        raw_termios.c_iflag     = 0;
        raw_termios.c_oflag     = 0;
        raw_termios.c_lflag     = 0;
        raw_termios.c_cc[VMIN]  = tty_defaults::min_bytes;
        raw_termios.c_cc[VTIME] = 0;

        if (com1().ioctl(TCSETS, &raw_termios, sizeof(raw_termios)) < 0)
            return false;

        astia_rings* ring = nullptr;

        if (sys::io_setup(8, 0, &ring) < 0 || ring == nullptr) {
            (void) com1().ioctl(TCSETS, &saved_termios, sizeof(saved_termios));
            console_puts("astia: uart16550 ring: no ring\n");

            return false;
        }

        // Start from an empty line, then let the port talk to itself.
        com1().drain_rx();

        if (!com1().loopback(true)) {
            (void) com1().ioctl(TCSETS, &saved_termios, sizeof(saved_termios));

            return false;
        }

        char got[ring_payload_len] = {};

        const char* why = ring_selftest_body(ring, got);

        // Close the loop before reporting: while it is open, console
        // output feeds the receive FIFO instead of leaving the port.
        (void) com1().loopback(false);
        // The ring selftest consumes its own ring_payload through a separate
        // descriptor, but the tty line discipline is shared with stdin.
        // Discard any residual loopback bytes before userspace inherits the
        // console, otherwise zsh starts with a phantom `ping` command.
        com1().drain_rx();

        if (why != nullptr) {
            console_puts("astia: uart16550 ring: ");
            console_puts(why);
            console_puts("\n");
        }

        const bool restored =
            com1().ioctl(TCSETS, &saved_termios, sizeof(saved_termios)) == 0;

        (void) sys::io_destroy(ring);

        return why == nullptr && restored;
    }

    void uart16550_console_puts(const char* text) {
        if (text == nullptr)
            return;

        while (*text != '\0') {
            com1().polled_putc(*text++);
        }
    }
#endif
} // namespace astia::dev
