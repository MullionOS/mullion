/*
 * hellodyn.c - the acceptance check for milestone 12.21, from user mode.
 *
 * This program is DYNAMICALLY LINKED, which is the whole point of it.
 * Everything else that has ever run on this kernel was static, and the
 * question 12.21 exists to answer is whether that had to stay true - so
 * the interesting part of this file is not what it does but how it was
 * built and what had to happen before `main` was reached at all.
 *
 * WHAT HAD TO HAPPEN. The kernel read PT_INTERP out of this binary,
 * went and found `/lib/ld-musl-x86_64.so.1` - on a real filesystem, or
 * among the boot modules if there is no disk - loaded THAT as a second
 * ELF at a base of its choosing, put the base in AT_BASE and this
 * program's own entry point in AT_ENTRY, and jumped into the
 * interpreter rather than into here. The interpreter then relocated
 * itself, relocated this program, resolved every symbol, and called
 * the entry it was given. None of that is kernel code.
 *
 * SO THE CHECKS BELOW ARE ABOUT EVIDENCE rather than about function.
 * A dynamic program that prints "hello" proves nothing: a static one
 * does that too, and if the kernel had quietly ignored PT_INTERP and
 * entered this directly, the failure would be a jump into an unrelocated
 * PLT rather than anything legible. So each check asks for something
 * that can only be true if the linking actually happened.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <elf.h>

static int pass, fail;

static void ok(const char *what, int cond)
{
    if (cond) { pass++; return; }
    fprintf(stderr, "dyn: %s, FAILED (errno %d)\n", what, errno);
    fail++;
}

/*
 * A function in the shared libc, called through the PLT. Taking its
 * address and calling it indirectly keeps the compiler from turning it
 * into something inlined and local.
 */
static size_t (*g_strlen)(const char *) = strlen;

int main(void)
{
    unsigned long base, entry, phdr, phnum;

    fprintf(stderr, "dyn: checking a dynamically linked program\n");

    /*
     * AT_BASE IS THE PROOF. It is where the kernel put the interpreter,
     * and it is zero for every static program ever run here. A non-zero
     * value means a second ELF was loaded before this one ran.
     */
    base  = getauxval(AT_BASE);
    entry = getauxval(AT_ENTRY);
    phdr  = getauxval(AT_PHDR);
    phnum = getauxval(AT_PHNUM);

    ok("the kernel loaded an interpreter", base != 0);
    ok("and told us where this program's own entry is", entry != 0);
    ok("and the interpreter is not where the program is", base != entry);
    ok("the program headers are still reachable", phdr != 0 && phnum > 0);

    /*
     * And the headers say what this program is. A binary with a
     * PT_INTERP that is running at all is a binary whose interpreter
     * ran; finding the header from inside is what says the kernel
     * passed on an honest AT_PHDR while it did so.
     */
    {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)phdr;
        unsigned long i;
        int saw_interp = 0, saw_dynamic = 0;

        for (i = 0; i < phnum; i++) {
            if (ph[i].p_type == PT_INTERP)  saw_interp = 1;
            if (ph[i].p_type == PT_DYNAMIC) saw_dynamic = 1;
        }

        ok("this binary really does ask for an interpreter", saw_interp);
        ok("and really does have a dynamic section", saw_dynamic);
    }

    /*
     * A call into the shared libc through the PLT. If the interpreter
     * had not resolved this, the jump would land in an unrelocated
     * entry and the program would be gone before it could report.
     */
    ok("a call through the PLT reaches the libc", g_strlen("twelve u") == 8);

    /*
     * The libc's own state works, which is a stronger claim than one
     * call: stdio, malloc and the thread pointer all live in the
     * shared object and all had to be relocated.
     */
    {
        char *p = malloc(64);

        ok("malloc out of the shared libc works", p != 0);
        if (p) {
            int n = snprintf(p, 64, "%s/%d", "dynamic", 12);

            ok("and so does snprintf", n == 10 && strcmp(p, "dynamic/12") == 0);
            free(p);
        }
    }

    /*
     * And the thing the measurement said a real loader needs and this
     * program did not: a FILE-BACKED mmap. Every dynamic linker in the
     * world loads a shared object with one of these per PT_LOAD, so a
     * kernel that only has anonymous mappings can link against its own
     * libc and nothing else.
     */
    {
        int fd = open("/mnt/c/HELLO.TXT", O_RDONLY);

        if (fd < 0) {
            fprintf(stderr, "dyn: no test file to map, skipped\n");
        } else {
            char *m = mmap(0, 64, PROT_READ, MAP_PRIVATE, fd, 0);

            ok("a file can be mapped", m != MAP_FAILED);
            if (m != MAP_FAILED) {
                ok("and the mapping holds the file's bytes",
                   memcmp(m, "win311 storage", 14) == 0);
                ok("and it can be unmapped", munmap(m, 64) == 0);
            }

            /* A shared file mapping is refused rather than faked: it
               would have to write back, and there is no page cache. */
            m = mmap(0, 64, PROT_READ, MAP_SHARED, fd, 0);
            ok("a shared file mapping is refused", m == MAP_FAILED);

            /* And an offset that is not page aligned. */
            m = mmap(0, 64, PROT_READ, MAP_PRIVATE, fd, 1);
            ok("an unaligned offset is refused", m == MAP_FAILED);

            close(fd);
        }
    }

    ok("an anonymous mapping still works",
       mmap(0, 4096, PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != MAP_FAILED);
    ok("and one with a descriptor as well is refused",
       mmap(0, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, 0, 0)
       == MAP_FAILED);

    fprintf(stderr, "dyn: %d of %d checks passed\n", pass, pass + fail);
    return fail ? 1 : 42;
}
