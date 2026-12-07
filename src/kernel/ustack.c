/*
 * ustack.c - the stack a process actually starts on.
 *
 * Until 12.8 a new process got a stack pointer and nothing on it, which
 * is fine for a program written against this kernel and useless for any
 * other. A real libc's first instructions read argc off the stack, walk
 * past argv and the environment, and then walk the AUXILIARY VECTOR to
 * find the page size, the program headers and the thread-local storage
 * template. A zeroed stack means it reads an argc of nothing and an
 * auxv that terminates immediately, and what happens next depends on
 * which libc it is.
 *
 * So this builds the System V initial process stack, which is not a
 * convention anybody documented in one place but is what every x86-64
 * program expects:
 *
 *      RSP ->  argc
 *              argv[0] .. argv[argc-1]
 *              NULL
 *              envp[0] .. envp[n-1]
 *              NULL
 *              auxv pairs, terminated by AT_NULL
 *              the strings all of those point at
 *
 * RSP has to be sixteen-byte aligned at the entry point. The ABI states
 * that as a property of the stack at a function's entry, and _start is
 * not called - it is jumped to - so the alignment is this file's job.
 */

#include "ustack.h"
#include "addrspace.h"
#include "vm.h"
#include "mem.h"
#include "serial.h"

#define AT_NULL     0
#define AT_IGNORE   1
#define AT_PHDR     3
#define AT_PHENT    4
#define AT_PHNUM    5
#define AT_PAGESZ   6
#define AT_BASE     7
#define AT_FLAGS    8
#define AT_ENTRY    9
#define AT_UID      11
#define AT_EUID     12
#define AT_GID      13
#define AT_EGID     14
#define AT_CLKTCK   17
#define AT_SECURE   23
#define AT_RANDOM   25

/*
 * Writing to a stack that belongs to an address space which is not the
 * one loaded. Every page of it was mapped by the caller, so the physical
 * frame is findable, and the direct map is how the kernel reaches it.
 */
static int poke(struct addrspace *as, uint64_t at, uint64_t value)
{
    uint64_t frame = vm_lookup_in(as, at & ~0xFFFull);

    if (!frame) {
        kprintf("ustack: 0x%016lx is not mapped\n", at);
        return -1;
    }

    *(uint64_t *)((uint8_t *)phys_to_virt(frame) + (at & 0xFFF)) = value;
    return 0;
}

static int poke_bytes(struct addrspace *as, uint64_t at, const void *src,
                      uint64_t len)
{
    const uint8_t *s = (const uint8_t *)src;
    uint64_t i;

    for (i = 0; i < len; i++) {
        uint64_t frame = vm_lookup_in(as, (at + i) & ~0xFFFull);

        if (!frame) return -1;
        *((uint8_t *)phys_to_virt(frame) + ((at + i) & 0xFFF)) = s[i];
    }
    return 0;
}

static uint64_t str_len(const char *s)
{
    uint64_t n = 0;
    while (s[n]) n++;
    return n;
}

/* ------------------------------------------------------------------ */

uint64_t ustack_build(struct addrspace *as, uint64_t top,
                      const char *name, const struct elf_image *elf)
{
    /* One argument, no environment. Both are real arrays with real
       terminators rather than nothing, because a libc walks them. */
    const char *argv[2];
    const char *envp[1];

    argv[0] = name ? name : "program";
    argv[1] = NULL;
    envp[0] = NULL;

    return ustack_build_args(as, top, argv, envp, elf);
}

#define USTACK_MAX_STRINGS 128

uint64_t ustack_build_args(struct addrspace *as, uint64_t top,
                           const char *const *argv,
                           const char *const *envp,
                           const struct elf_image *elf)
{
    uint64_t sp = top;
    uint64_t random_at;
    uint64_t slots;
    uint64_t at_argv[USTACK_MAX_STRINGS], at_envp[USTACK_MAX_STRINGS];
    int argc = 0, envc = 0;
    int i;

    /* The auxiliary vector, as pairs. AT_RANDOM is sixteen bytes a
       stack protector seeds itself from; it is not random here and says
       so, because pretending otherwise would be worse than the gap. */
    static const uint8_t not_random[16] = {
        0x77, 0x69, 0x6E, 0x33, 0x31, 0x31, 0x20, 0x69,
        0x73, 0x20, 0x6E, 0x6F, 0x74, 0x20, 0x72, 0x6E
    };

    uint64_t aux[][2] = {
        { AT_PHDR,   elf->phdr },
        { AT_PHENT,  elf->phent },
        { AT_PHNUM,  elf->phnum },
        { AT_PAGESZ, PAGE_SIZE },
        /* Where the interpreter was loaded, and zero when there is
           none - which is how a dynamic linker that is itself the
           program under test tells the two cases apart. */
        { AT_BASE,   elf->interp_base },
        { AT_FLAGS,  0 },
        { AT_ENTRY,  elf->entry },
        { AT_UID,    0 },
        { AT_EUID,   0 },
        { AT_GID,    0 },
        { AT_EGID,   0 },
        { AT_CLKTCK, 100 },
        { AT_SECURE, 0 },
        { AT_RANDOM, 0 },               /* filled in below */
        { AT_NULL,   0 },
    };
    const int naux = (int)(sizeof(aux) / sizeof(aux[0]));

    /*
     * The strings go at the very top and everything below points at
     * them. They are written in reverse so that argv[0] ends up at the
     * highest address, which is what every other system does and what
     * a program printing its own command line expects to see.
     */
    while (argv && argv[argc]) argc++;
    while (envp && envp[envc]) envc++;

    if (argc > USTACK_MAX_STRINGS || envc > USTACK_MAX_STRINGS) {
        kprintf("ustack: %d arguments and %d environment entries is too "
                "many\n", argc, envc);
        return 0;
    }

    for (i = envc - 1; i >= 0; i--) {
        uint64_t len = str_len(envp[i]) + 1;

        sp -= len;
        at_envp[i] = sp;
        if (poke_bytes(as, sp, envp[i], len) != 0) return 0;
    }

    for (i = argc - 1; i >= 0; i--) {
        uint64_t len = str_len(argv[i]) + 1;

        sp -= len;
        at_argv[i] = sp;
        if (poke_bytes(as, sp, argv[i], len) != 0) return 0;
    }

    sp -= sizeof(not_random);
    random_at = sp;
    if (poke_bytes(as, sp, not_random, sizeof(not_random)) != 0) return 0;

    aux[naux - 2][1] = random_at;

    sp &= ~15ull;

    /*
     * Everything below here is eight bytes wide: argc, one argv, its
     * NULL, the environment's NULL, and the auxv pairs. The whole block
     * has to leave RSP sixteen-byte aligned, so an odd count gets one
     * word of padding - and getting that wrong is invisible until
     * something inside the libc touches an XMM register.
     */
    slots = 1 + (uint64_t)argc + 1 + (uint64_t)envc + 1
          + (uint64_t)naux * 2;
    if (slots & 1) sp -= 8;

    sp -= slots * 8;

    {
        uint64_t at = sp;

        if (poke(as, at, (uint64_t)argc) != 0) return 0;
        at += 8;

        for (i = 0; i < argc; i++) {
            if (poke(as, at, at_argv[i]) != 0) return 0;
            at += 8;
        }
        if (poke(as, at, 0) != 0) return 0;          /* argv NULL */
        at += 8;

        for (i = 0; i < envc; i++) {
            if (poke(as, at, at_envp[i]) != 0) return 0;
            at += 8;
        }
        if (poke(as, at, 0) != 0) return 0;          /* envp NULL */
        at += 8;

        for (i = 0; i < naux; i++) {
            if (poke(as, at, aux[i][0]) != 0) return 0;
            at += 8;
            if (poke(as, at, aux[i][1]) != 0) return 0;
            at += 8;
        }
    }

    if (sp & 15) {
        kprintf("ustack: built a misaligned stack at 0x%016lx\n", sp);
        return 0;
    }

    return sp;
}
