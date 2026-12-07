/*
 * hello64.c - the 64-bit user program this kernel runs.
 *
 * It is to milestone 12.6 what hello.c was to milestone 8: the smallest
 * thing that can only work if the whole path works. Here that path is an
 * ELF loaded into an address space of its own, entered at ring 3 through
 * IRETQ, trapping back through SYSCALL, and leaving through exit.
 *
 * Milestone 12.7 added the part that matters more: a process can now ask
 * for memory. Everything below the greeting is exercising that, because
 * mmap is what every malloc in existence is built on and a kernel
 * without one cannot run an ordinary C program however much else works.
 *
 * Freestanding and static: no libc, because there is not one yet, and
 * that is what 12.8 is for. What this does have is the ordinary x86-64
 * toolchain - nothing here knows it is running on this kernel rather
 * than on Linux, and the system call numbers and register convention are
 * the reason it does not have to.
 *
 * Built with the default code model and linked at 0x400000, which is
 * simply where a static executable goes. Nothing about this build is
 * special, and that is what the higher-half kernel bought.
 */

static long sys6(long nr, long a, long b, long c, long d, long e, long f)
{
    long ret;
    register long r10 __asm__("r10") = d;
    register long r8  __asm__("r8")  = e;
    register long r9  __asm__("r9")  = f;

    /*
     * The kernel's own convention, which is Linux's: number in RAX,
     * arguments in RDI, RSI, RDX, R10, R8, R9. RCX and R11 are destroyed
     * by the SYSCALL instruction itself and have to be declared
     * clobbered, or the compiler will keep something live in one.
     */
    __asm__ volatile ("syscall"
                      : "=a"(ret)
                      : "a"(nr), "D"(a), "S"(b), "d"(c),
                        "r"(r10), "r"(r8), "r"(r9)
                      : "rcx", "r11", "memory");
    return ret;
}

static long sys3(long nr, long a, long b, long c)
{
    return sys6(nr, a, b, c, 0, 0, 0);
}

static long sys1(long nr, long a)
{
    return sys6(nr, a, 0, 0, 0, 0, 0);
}

static unsigned long length(const char *s)
{
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static void say(const char *s)
{
    sys3(1, 1, (long)s, (long)length(s));
}

#define PROT_READ   1
#define PROT_WRITE  2
#define PROT_EXEC   4
#define MAP_PRIVATE   0x02
#define MAP_ANONYMOUS 0x20

static long mmap_anon(unsigned long len, long prot)
{
    return sys6(9, 0, (long)len, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

/*
 * Every check counts. The exit code is the number of things that went
 * wrong, so a failure says how many rather than only that there was one,
 * and each failure names itself by position - which matters in a program
 * with no debugger, where "something failed" is almost no information.
 */
static int g_failed;
static int g_checked;

static void say(const char *s);

static void say_num(unsigned long n)
{
    char buf[24];
    int i = (int)sizeof(buf);

    buf[--i] = 0;
    if (!n) buf[--i] = '0';
    while (n) { buf[--i] = (char)('0' + n % 10); n /= 10; }
    say(&buf[i]);
}

static void check(int ok)
{
    g_checked++;
    if (ok) return;

    g_failed++;
    say("mullion: check ");
    say_num((unsigned long)g_checked);
    say(" FAILED\n");
}

/*
 * The real entry point. _start is JUMPED to, not called, so the stack
 * pointer on arrival is the initial process stack itself - taking its
 * address from inside a C function would give a frame instead. This is
 * the same trick every libc's _start uses, for the same reason.
 */
void start_c(unsigned long *sp);

__asm__(".globl _start\n"
        "_start:\n"
        "  xor %rbp, %rbp\n"
        "  mov %rsp, %rdi\n"
        "  and $-16, %rsp\n"
        "  call start_c\n");

void start_c(unsigned long *sp)
{
    long pid;
    int code;

    say("mullion: hello from ring 3, 64-bit\n");

    /*
     * What a libc does before anything else: read argc, walk argv and
     * the environment, then walk the auxiliary vector. Getting any of it
     * wrong gives a libc that starts and then behaves strangely, so it
     * is checked here while there is still nothing to be confused by.
     */
    {
        unsigned long argc = sp[0];
        unsigned long *argv = &sp[1];
        unsigned long *envp, *auxv;
        unsigned long pagesz = 0, phent = 0, phnum = 0, phdr = 0, entry = 0;
        unsigned long i;

        check(argc == 1);
        check(argv[0] != 0);
        check(argv[argc] == 0);          /* argv is NULL terminated */

        envp = &argv[argc + 1];
        for (i = 0; envp[i]; i++) ;
        auxv = &envp[i + 1];

        for (i = 0; auxv[i]; i += 2) {
            switch (auxv[i]) {
            case 3:  phdr   = auxv[i + 1]; break;   /* AT_PHDR   */
            case 4:  phent  = auxv[i + 1]; break;   /* AT_PHENT  */
            case 5:  phnum  = auxv[i + 1]; break;   /* AT_PHNUM  */
            case 6:  pagesz = auxv[i + 1]; break;   /* AT_PAGESZ */
            case 9:  entry  = auxv[i + 1]; break;   /* AT_ENTRY  */
            default: break;
            }
        }

        check(pagesz == 4096);
        check(phent == 56);
        check(phnum >= 1);
        check(entry != 0);

        /*
         * AT_PHDR has to be readable and has to actually BE the program
         * headers, which is the part a wrong answer still passes: the
         * first header's type field is the cheapest thing to recognise.
         */
        check(phdr != 0);
        if (phdr) {
            unsigned int type = *(volatile unsigned int *)phdr;
            check(type == 6 || type == 1);       /* PT_PHDR or PT_LOAD */
        }
    }

    /* writev, which is how a libc's stdio actually writes. */
    {
        struct { const void *base; unsigned long len; } iov[2];

        iov[0].base = "mullion: "; iov[0].len = 9;
        iov[1].base = "writev\n";  iov[1].len = 7;
        check(sys3(20, 1, (long)iov, 2) == 16);
    }

    /* And the calls a libc makes at startup that are not about memory. */
    {
        unsigned char st[144];

        check(sys3(5, 1, (long)st, 0) == 0);     /* fstat(stdout) */
        check(sys3(16, 1, 0x5401, 0) == -25);    /* ioctl TCGETS -> ENOTTY */
        check(sys3(0, 0, (long)st, 16) == 0);    /* read(stdin) -> EOF */
        check(sys1(218, (long)st) >= 1);         /* set_tid_address */
        /*
         * rt_sigprocmask, WITH THE SIGSET SIZE, which is its fourth
         * argument and which Linux checks. This used to be a
         * three-argument call that passed a size of zero and got a
         * zero back, because the kernel's version was a stub that
         * ignored everything - and when 12.19 made it real the check
         * failed. The check was wrong, not the kernel.
         */
        check(sys6(14, 0, 0, 0, 8, 0, 0) == 0);
        check(sys6(14, 0, 0, 0, 4, 0, 0) == -22);  /* a size nobody has */
    }

    pid = sys1(39, 0);                           /* getpid() */
    check(pid >= 1);

    /*
     * A floating point multiply. Doubles live in XMM registers, so this
     * could not have run before 12.8 turned SSE on - and the result
     * surviving says the state was there when the kernel handed the
     * processor back. volatile so it is a real multiply at run time
     * rather than a constant the compiler folded away.
     */
    {
        volatile double a = 3.5;
        volatile double b = 12.0;

        check((int)(a * b) == 42);
    }

    /* The kernel must REFUSE a pointer this process has no business
       handing it. Testing that from here is the point: the check is only
       worth something against a caller that is actually trying. */
    check(sys3(1, 1, 0x1000, 16) == -14);        /* EFAULT */
    check(sys3(1, 1, 0, 16) == -14);
    check(sys1(9999, 0) == -38);                 /* ENOSYS */

    /* ---- what 12.7 added ---- */

    {
        long p = mmap_anon(16384, PROT_READ | PROT_WRITE);
        volatile char *m = (volatile char *)p;
        int i, ok = 1;

        check(p > 0);

        if (p > 0) {
            /* Fresh anonymous memory is required to be zero, and a
               kernel that skipped that would hand one process another's
               freed pages. */
            for (i = 0; i < 16384; i++) if (m[i]) ok = 0;
            check(ok);

            for (i = 0; i < 16384; i += 4096) m[i] = (char)(i / 4096 + 1);
            ok = 1;
            for (i = 0; i < 16384; i += 4096)
                if (m[i] != (char)(i / 4096 + 1)) ok = 0;
            check(ok);

            /* Read-only, then readable but not writable. Writing would
               fault and there is no way to survive that yet, so only the
               call is checked. */
            check(sys3(10, p, 4096, PROT_READ) == 0);

            /* A hole in the middle, which is the case that makes a
               region split rather than disappear. */
            check(sys3(11, p + 4096, 4096, 0) == 0);

            check(sys3(11, p, 16384, 0) == 0);
        }
    }

    /*
     * W^X, from the outside. A kernel that allows this allows a bug
     * anywhere in a future browser to become executable code, and it is
     * the one property here worth testing adversarially.
     */
    check(mmap_anon(4096, PROT_READ | PROT_WRITE | PROT_EXEC) < 0);
    check(sys3(10, 0x400000, 4096, PROT_WRITE | PROT_EXEC) < 0);

    /* mmap of nothing, and of a file, are both refusals rather than
       surprises. */
    check(mmap_anon(0, PROT_READ) < 0);
    check(sys6(9, 0, 4096, PROT_READ, MAP_PRIVATE, 3, 0) < 0);

    /* brk, malloc's other way in. Asking returns where it is; setting
       moves it and the memory has to be there afterwards. */
    {
        long start = sys1(12, 0);
        long grown;

        check(start > 0);
        grown = sys1(12, start + 8192);
        check(grown >= start + 8192);

        if (grown >= start + 8192) {
            volatile char *b = (volatile char *)start;

            b[0] = 7;
            b[8191] = 9;
            check(b[0] == 7 && b[8191] == 9);
        }

        check(sys1(12, start) == start);         /* and back down */
    }

    /*
     * The FS base, which is where thread-local storage is anchored. A
     * libc sets this before it runs anything else, so a kernel that
     * cannot do it cannot host one - and reading it back is the only way
     * to know the MSR write happened rather than being dropped.
     */
    {
        long want = 0x400000 + 0x800;
        long got = 0;

        check(sys3(158, 0x1002, want, 0) == 0);  /* ARCH_SET_FS */
        check(sys3(158, 0x1003, (long)&got, 0) == 0);
        check(got == want);

        /* And that it actually took effect, rather than only being
           recorded: read through FS and see what is really there. */
        {
            unsigned long via_fs;

            __asm__ volatile ("mov %%fs:0, %0" : "=r"(via_fs));
            check(via_fs == *(unsigned long *)want);
        }

        check(sys3(158, 0x9999, 0, 0) < 0);      /* an unknown code */
    }

    code = g_failed ? g_failed : 42;
    say("mullion: ");
    say_num((unsigned long)(g_checked - g_failed));
    say(" of ");
    say_num((unsigned long)g_checked);
    say(g_failed ? " checks passed, SOME FAILED\n" : " checks passed\n");

    sys1(60, code);                              /* exit(code) */

    /* exit does not return, but the compiler does not know that. */
    for (;;) ;
}
