#include "exception.hpp"

#include "cpu.hpp"

namespace astia::arch::ppc {
    extern "C" const u32 ppc_vector_table[16];

    namespace {
        // IVPR is SPR 0x03F; IVOR0..15 are SPR 400..415.
        constexpr u32 spr_ivpr   = 63;
        constexpr u32 ivor_base  = 400;
        constexpr u32 ivor_count = 16;

        exception_handler handlers[ivor_count]{};
        fault_reporter    reporter = nullptr;

        template <u32 Number>
        void install_ivor() {
            // IVPR supplies the upper 16 bits of the vector address; IVORn
            // only carries the offset inside that 64 KiB window.
            write_spr<ivor_base + Number>(ppc_vector_table[Number] & 0xffff);
        }
    } // namespace

    void install_vectors() {
        write_spr<spr_ivpr>(ppc_vector_table[0] & 0xffff0000);

        install_ivor<0>();
        install_ivor<1>();
        install_ivor<2>();
        install_ivor<3>();
        install_ivor<4>();
        install_ivor<5>();
        install_ivor<6>();
        install_ivor<7>();
        install_ivor<8>();
        install_ivor<9>();
        install_ivor<10>();
        install_ivor<11>();
        install_ivor<12>();
        install_ivor<13>();
        install_ivor<14>();
        install_ivor<15>();

        memory_sync();
        instruction_sync();
    }

    void set_handler(u32 exception, exception_handler handler) {
        if (exception < ivor_count)
            handlers[exception] = handler;
    }

    void set_fault_reporter(fault_reporter value) {
        reporter = value;
    }

    extern "C" void ppc_exception_dispatch(exception_frame* frame) {
        const u32 number = frame->exception;

        if (number < ivor_count && handlers[number] != nullptr) {
            handlers[number](*frame);

            return;
        }

        if (reporter != nullptr)
            reporter(*frame);

        halt();
    }
} // namespace astia::arch::ppc
