/*
 * Cross-switch FP/vector preservation test.
 *
 * main pins a value in f14 and v20 (callee-saved), spawns /sbin/worker and
 * blocks in waitpid: the scheduler must switch to the child, which pins
 * different values in the same registers, and back.  After the wait, main
 * checks its own values survived.  A context switch that does not
 * save/restore the VSR file turns the checks into exit codes 0x5b (FP) or
 * 0x5c (vector).  Success is 0x5a, matching the other ppc64 init payloads.
 */
#include <sys/wait.h>

#include <unistd.h>

static unsigned long long main_fp = 0x4008000000000000ull; /* 3.0 */

static unsigned char main_vec[16] __attribute__((aligned(16))) = {
    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
    0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00,
};

static void set_f14(unsigned long long bits) {
    asm volatile("lfd 14, 0(%0)" : : "r"(&bits) : "memory");
}

static unsigned long long get_f14(void) {
    unsigned long long bits = 0;

    asm volatile("stfd 14, 0(%0)" : : "r"(&bits) : "memory");

    return bits;
}

static void set_v20(const void* source) {
    asm volatile("lvx 20, 0, %0" : : "r"(source) : "memory");
}

static void get_v20(void* destination) {
    asm volatile("stvx 20, 0, %0" : : "r"(destination) : "memory");
}

int main(void) {
    set_f14(main_fp);
    set_v20(main_vec);

    char* argv[] = {(char*) "worker", 0};
    char* envp[] = {0};

    const int child = spawnve("/sbin/worker", argv, envp);

    if (child < 0)
        _exit(0x61);

    int status = 0;

    /* Blocking wait: the scheduler switches to the child and back. */
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status))
        _exit(0x62);

    unsigned char seen[16] __attribute__((aligned(16)));

    if (get_f14() != main_fp)
        _exit(0x5b);

    get_v20(seen);

    for (int index = 0; index < 16; ++index) {
        if (seen[index] != main_vec[index])
            _exit(0x5c);
    }

    _exit(0x5a);
}
