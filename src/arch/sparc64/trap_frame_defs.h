#ifndef ASTIA_ARCH_SPARC64_TRAP_FRAME_DEFS_H
#define ASTIA_ARCH_SPARC64_TRAP_FRAME_DEFS_H

// Trap frame layout shared by traps.S and trap_dispatch.cpp.  This header
// must stay preprocessor-only: traps.S includes it through cpp.
//
// The frame records the trapped window (o0-o7, l0-l7, i0-i7) plus the trap
// state registers.  It deliberately has no %g registers: at TL=1 the handler
// runs on the alternate globals, and the interrupted code's normal globals are
// not visible here.

#define TRAP_FRAME_SP 0
#define TRAP_FRAME_O0 8
#define TRAP_FRAME_O1 16
#define TRAP_FRAME_O2 24
#define TRAP_FRAME_O3 32
#define TRAP_FRAME_O4 40
#define TRAP_FRAME_O5 48
#define TRAP_FRAME_O7 56
#define TRAP_FRAME_L0 64
#define TRAP_FRAME_L1 72
#define TRAP_FRAME_L2 80
#define TRAP_FRAME_L3 88
#define TRAP_FRAME_L4 96
#define TRAP_FRAME_L5 104
#define TRAP_FRAME_L6 112
#define TRAP_FRAME_L7 120
#define TRAP_FRAME_I0 128
#define TRAP_FRAME_I1 136
#define TRAP_FRAME_I2 144
#define TRAP_FRAME_I3 152
#define TRAP_FRAME_I4 160
#define TRAP_FRAME_I5 168
#define TRAP_FRAME_I6 176
#define TRAP_FRAME_I7 184
#define TRAP_FRAME_TPC 192
#define TRAP_FRAME_TNPC 200
#define TRAP_FRAME_TSTATE 208
#define TRAP_FRAME_TT 216
#define TRAP_FRAME_SIZE 224

// Syscall return image (astia::arch::syscall_return) used by the ta entry:
// mode, o0-o5, tpc, tnpc, tstate, sp, o7, l0-l7, i6, i7, i0-i5.  %i0-%i5 are
// captured for fork: they are the trap window's ins, which alias the next
// window's outs and cannot be reconstructed from the rest of the image.
#define SYSCALL_IMAGE_MODE 0
#define SYSCALL_IMAGE_O 8
#define SYSCALL_IMAGE_TPC 56
#define SYSCALL_IMAGE_TNPC 64
#define SYSCALL_IMAGE_TSTATE 72
#define SYSCALL_IMAGE_SP 80
#define SYSCALL_IMAGE_O7 88
#define SYSCALL_IMAGE_CALLEE 96
#define SYSCALL_IMAGE_I6 160
#define SYSCALL_IMAGE_I7 168
#define SYSCALL_IMAGE_I0 176
#define SYSCALL_IMAGE_I1 184
#define SYSCALL_IMAGE_I2 192
#define SYSCALL_IMAGE_I3 200
#define SYSCALL_IMAGE_I4 208
#define SYSCALL_IMAGE_I5 216
#define SYSCALL_IMAGE_SIZE 224

#endif
