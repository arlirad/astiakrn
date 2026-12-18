/*
 * Child process for the cross-switch FP/vector test: pins different values in
 * the callee-saved f14/v20 and exits.  main in init.c checks afterwards that
 * its own values came back across the process switch.
 */
#include <unistd.h>

static unsigned long long child_fp = 0x4014000000000000ull; /* 5.0 */

static unsigned char child_vec[16] __attribute__((aligned(16))) = {
    0xde, 0xad, 0xbe, 0xef, 0xde, 0xad, 0xbe, 0xef,
    0xde, 0xad, 0xbe, 0xef, 0xde, 0xad, 0xbe, 0xef,
};

static void set_f14(unsigned long long bits) {
    asm volatile("lfd 14, 0(%0)" : : "r"(&bits) : "memory");
}

static void set_v20(const void* source) {
    asm volatile("lvx 20, 0, %0" : : "r"(source) : "memory");
}

int main(void) {
    set_f14(child_fp);
    set_v20(child_vec);

    _exit(0);
}
