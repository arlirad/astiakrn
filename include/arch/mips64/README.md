# MIPS64 header overlay

`include/arch/mips64/` precedes `include/` on the include path for this port, so
a header such as `<astia/arch/signal.hpp>` resolves to the MIPS64 copy when one
exists here.

The Malta bring-up stage does not need any overlays yet: it uses
`astia/common.hpp` and its own arch/platform headers from
`src/arch/mips64/` and `src/plat/malta/`.  Port-specific ABI headers
(`interrupt_frame.hpp`, `raw_syscall.h`, `signal_context.h`, ...) belong here
when the generic kernel graph is ported.
