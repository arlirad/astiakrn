/*
 * Startup-frame probe for execve argument limits.
 *
 * Run through /bin/exec_argv_probe by init_libc's exec argument test:
 *   argc == 1        a vector with only argv[0] was accepted
 *   argv[1]=="long300" and argv[2] is 300 'x' bytes
 *   argv[1]=="many200" and argv[2..201] are "entry-000".."entry-199"
 *   argv[1]=="many254" and argv[2..255] are "entry-000".."entry-253"
 *   argv[1]=="envlimit" and envp[0..255] are "env-000".."env-255"
 * Exits 0 when the frame matches, a small step number otherwise.
 */
#include <astia/api/syscalls.h>

static unsigned long text_length(const char* text) {
    unsigned long length = 0;

    while (text[length] != '\0') {
        ++length;
    }

    return length;
}

static int text_equal(const char* left, const char* right) {
    unsigned long i = 0;

    while (left[i] != '\0' && left[i] == right[i]) {
        ++i;
    }

    return left[i] == right[i];
}

static int long_argument_ok(unsigned long argc, char* const* argv) {
    if (argc != 3)
        return 2;

    if (text_length(argv[2]) != 300)
        return 3;

    for (unsigned long i = 0; i < 300; ++i) {
        if (argv[2][i] != 'x')
            return 4;
    }

    return 0;
}

static int tagged_entries_ok(char* const* entries, unsigned long count,
                             const char* prefix) {
    const unsigned long prefix_length = text_length(prefix);

    for (unsigned long i = 0; i < count; ++i) {
        char          expected[16];
        unsigned long at = 0;

        if (entries[i] == (char*) 0)
            return 0;

        for (unsigned long j = 0; j < prefix_length; ++j) {
            expected[at++] = prefix[j];
        }

        expected[at++] = '-';
        expected[at++] = (char) ('0' + (i / 100) % 10);
        expected[at++] = (char) ('0' + (i / 10) % 10);
        expected[at++] = (char) ('0' + i % 10);
        expected[at]   = '\0';

        if (!text_equal(entries[i], expected))
            return 0;
    }

    return 1;
}

static int many_arguments_ok(unsigned long argc, char* const* argv) {
    if (argc != 202)
        return 5;

    return tagged_entries_ok(argv + 2, 200, "entry") ? 0 : 6;
}

static int limit_arguments_ok(unsigned long argc, char* const* argv) {
    if (argc != 256)
        return 7;

    return tagged_entries_ok(argv + 2, 254, "entry") ? 0 : 8;
}

static int limit_environment_ok(unsigned long argc, char* const* argv) {
    if (argc != 2)
        return 9;

    char* const* envp = argv + argc + 1;

    if (!tagged_entries_ok(envp, 256, "env"))
        return 10;

    return envp[256] == (char*) 0 ? 0 : 11;
}

static int frame_status(const unsigned long* frame) {
    const unsigned long argc = frame[0];

    char* const* argv = (char* const*) (frame + 1);

    if (argc == 1)
        return 0;

    if (argc >= 2 && text_equal(argv[1], "long300"))
        return long_argument_ok(argc, argv);

    if (argc >= 2 && text_equal(argv[1], "many200"))
        return many_arguments_ok(argc, argv);

    if (argc >= 2 && text_equal(argv[1], "many254"))
        return limit_arguments_ok(argc, argv);

    if (argc >= 2 && text_equal(argv[1], "envlimit"))
        return limit_environment_ok(argc, argv);

    if (argc >= 2 && (text_equal(argv[1], "argover") || text_equal(argv[1], "envover")))
        return 12;

    return 1;
}

long c_main(const unsigned long* frame) {
    astia_exit(frame_status(frame));
}

__asm__(".globl _start\n"
        "_start:\n"
        "    movq %rsp, %rdi\n"
        "    call c_main\n"
        "    ud2\n");
