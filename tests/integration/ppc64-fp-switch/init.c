/*
 * Cross-switch FP/vector preservation test.
 *
 * main pins a value in f14 and v20 (callee-saved), joins a worker thread
 * that pins different values there, and checks its own values survived.
 * A context switch that does not save/restore the VSR file turns the checks
 * into exit codes 0x5b (FP) or 0x5c (vector).  Success is 0x5a, matching the
 * other ppc64 init payloads.
 */
#include <pthread.h>
#include <unistd.h>

static unsigned long long main_fp   = 0x4008000000000000ull; /* 3.0 */
static unsigned long long worker_fp = 0x4014000000000000ull; /* 5.0 */

static unsigned char main_vec[16] __attribute__((aligned(16))) = {
    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
    0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00,
};

static unsigned char worker_vec[16] __attribute__((aligned(16))) = {
    0xde, 0xad, 0xbe, 0xef, 0xde, 0xad, 0xbe, 0xef,
    0xde, 0xad, 0xbe, 0xef, 0xde, 0xad, 0xbe, 0xef,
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

static void* worker(void* argument) {
    (void) argument;

    set_f14(worker_fp);
    set_v20(worker_vec);

    return 0;
}

int main(void) {
    set_f14(main_fp);
    set_v20(main_vec);

    pthread_t thread;

    if (pthread_create(&thread, 0, worker, 0) != 0)
        _exit(0x61);

    pthread_join(thread, 0);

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
