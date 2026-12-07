/*
 * childprog.c - the program the 12.20 check starts.
 *
 * It exists to be executed BY SOMETHING ELSE, from a filesystem, which
 * is the milestone in one sentence. Everything it does is evidence for
 * the parent: it proves it received the argv and envp it was given, and
 * it exits with a status the parent can read back.
 *
 * It is not a boot module and is not loaded by the kernel at startup.
 * It gets onto the machine by being copied onto the test disk, and into
 * memory by execve.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    const char *marker = getenv("WIN311_MARKER");
    int bad = 0;

    /*
     * The arguments have to arrive EXACTLY, because the parent built
     * them in an address space that no longer exists - the kernel
     * copied them out before it tore that down, and a kernel that read
     * them afterwards would find this program's own memory there.
     */
    if (argc != 3)                            bad |= 1;
    if (argc > 1 && strcmp(argv[1], "second") != 0) bad |= 2;
    if (argc > 2 && strcmp(argv[2], "third")  != 0) bad |= 4;
    if (!marker || strcmp(marker, "handed over") != 0) bad |= 8;

    fprintf(stderr, "child: argc %d, argv[1] %s, marker %s\n",
            argc, argc > 1 ? argv[1] : "(none)",
            marker ? marker : "(none)");

    if (bad) {
        fprintf(stderr, "child: what arrived was wrong, code %d\n", bad);
        return 1;
    }

    /*
     * An inherited descriptor. The parent wrote a line into a pipe and
     * left the read end open across the exec, so reading it here proves
     * two things at once: that descriptors survive execve, and that the
     * ones marked close-on-exec did not.
     */
    {
        char buf[64];
        ssize_t n = read(3, buf, sizeof(buf) - 1);

        if (n > 0) {
            buf[n] = 0;
            fprintf(stderr, "child: descriptor 3 said \"%s\"\n", buf);
            if (strcmp(buf, "inherited") != 0) return 2;
        } else {
            fprintf(stderr, "child: descriptor 3 gave nothing\n");
            return 3;
        }

        /* And this one was marked to go. Reading it must fail. */
        if (read(4, buf, 1) >= 0) {
            fprintf(stderr, "child: descriptor 4 survived and should not "
                            "have\n");
            return 4;
        }
    }

    /* 37 rather than 0, so that the parent checking the status is
       checking a number that could only have come from here. */
    return 37;
}
