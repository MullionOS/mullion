/*
 * hellomusl.c - a program built against a real libc.
 *
 * This is the point of milestone 12.8, and it is deliberately ordinary.
 * There is nothing about this kernel in it: it includes stdio, calls
 * printf and malloc and strcmp, and would compile and run unchanged on
 * Linux. If it works here, the kernel can host a libc, and "can host a
 * libc" is the difference between a hobby kernel and something a
 * third-party library can be built against.
 *
 * It is built with musl - MIT, so compatible with this tree - linked
 * statically, by the ordinary x86-64 toolchain with no port and no
 * patches. That is possible only because the system call numbers and
 * register convention were chosen to be Linux's back in 12.6, when it
 * would have been just as easy to invent some.
 *
 * What it exercises, in order of how much it would hurt to lose:
 *
 *   - libc startup: __libc_start_main reads argc, argv, envp and the
 *     auxiliary vector off the initial stack and sets up thread-local
 *     storage through arch_prctl before main runs.
 *   - malloc, which is mmap underneath.
 *   - stdio, which is writev underneath, buffered because ioctl says
 *     this is not a terminal.
 *   - exit, which flushes that buffer on the way out.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    int failed = 0;
    char *small, *large;
    int i;

    printf("musl: hello from a real libc\n");
    printf("musl: argc=%d argv[0]=%s\n", argc, argc > 0 ? argv[0] : "(none)");

    /* malloc, which is mmap and brk underneath and is the single thing
       most likely to be broken by a kernel that got either wrong. */
    small = malloc(64);
    large = malloc(512 * 1024);
    if (!small || !large) {
        printf("musl: malloc failed\n");
        failed++;
    } else {
        memset(small, 0xAB, 64);
        memset(large, 0xCD, 512 * 1024);

        for (i = 0; i < 64; i++)
            if ((unsigned char)small[i] != 0xAB) { failed++; break; }
        for (i = 0; i < 512 * 1024; i += 4093)
            if ((unsigned char)large[i] != 0xCD) { failed++; break; }

        free(small);
        free(large);
    }

    /* A few library functions that have nothing to do with the kernel,
       as a check that the libc itself is intact rather than merely
       starting. */
    if (strcmp("win311", "win311") != 0) failed++;
    if (strlen("0123456789") != 10) failed++;

    {
        char buf[64];

        snprintf(buf, sizeof(buf), "%s-%d-%04x", "fmt", 42, 0xBEEF);
        if (strcmp(buf, "fmt-42-beef") != 0) {
            printf("musl: snprintf gave \"%s\"\n", buf);
            failed++;
        }
    }

    /* Floating point through the library, which needs SSE and needs the
       state to survive every trap taken between here and there. */
    {
        double d = 3.5 * 12.0;

        if ((int)d != 42) failed++;
    }

    if (failed) {
        printf("musl: %d checks FAILED\n", failed);
        return failed;
    }

    printf("musl: all checks passed\n");
    return 42;
}
