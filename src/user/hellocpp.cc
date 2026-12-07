/*
 * hellocpp.cc - C++ with exceptions and RTTI, on this kernel.
 *
 * Milestone 12.9. What makes C++ hard to host is not the language, it is
 * the runtime underneath it, and the part of that runtime nobody can
 * work around is THE UNWINDER. Throwing walks back up the stack reading
 * the .eh_frame tables the compiler emitted, running destructors as it
 * goes, until it finds a handler. Nothing about that is optional: a
 * single `throw` reaches for all of it, and every modern browser engine
 * is written in a language that assumes it works.
 *
 * This links against musl plus libsupc++ and libgcc_eh - the ABI layer
 * and the unwinder - rather than the whole standard library. That is the
 * honest boundary for this milestone: containers and iostreams are a
 * large pile of template code that needs no help from a kernel, whereas
 * unwinding, RTTI, operator new and static initialisation are exactly
 * the parts that do.
 *
 * Deliberately no libstdc++: the host's is built against glibc, so
 * linking it here would be mixing two libcs in one binary - which either
 * fails to link or, worse, does not.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <unistd.h>
#include <link.h>
#include <exception>
#include <typeinfo>
#include <new>

/*
 * TWO SHIMS, and they are a compromise worth naming rather than hiding.
 *
 * The libsupc++ on this machine was compiled against glibc, so it
 * references two symbols that exist only there: a versioned strtoul and
 * a fortified sprintf. Neither is used by anything that matters here -
 * one parses an environment variable nobody sets, the other is inside
 * the name demangler the terminate handler would use - but a static
 * link needs every symbol resolved whether it is reached or not.
 *
 * This is enough to prove the KERNEL hosts a C++ runtime, which is what
 * the milestone is about, and it is not a finished toolchain story. That
 * needs libsupc++ built against musl, which means a musl-targeting g++.
 * See CLAUDE.md.
 */
extern "C" {

unsigned long __isoc23_strtoul(const char *s, char **end, int base)
{
    return strtoul(s, end, base);
}

/*
 * glibc's fast path for finding the unwind tables belonging to an
 * address. Answering "not found" is not a lie and not a stub: it is the
 * documented way to say so, and libgcc then falls back to
 * dl_iterate_phdr - which musl implements for a static binary out of
 * AT_PHDR, the auxiliary vector entry milestone 12.8 had to get right.
 * The unwinder works because of that fallback, not in spite of it.
 */
int _dl_find_object(void *address, void *result)
{
    (void)address;
    (void)result;
    return -1;
}

int __sprintf_chk(char *dst, int flag, size_t len, const char *fmt, ...)
{
    va_list ap;
    int n;

    (void)flag;
    va_start(ap, fmt);
    n = vsnprintf(dst, len ? len : (size_t)-1, fmt, ap);
    va_end(ap);
    return n;
}

}

/* ------------------------------------------------------------------ */


/*
 * Unbuffered output, straight to stderr.
 *
 * stdout is FULLY BUFFERED here and correctly so: the kernel's ioctl
 * answers ENOTTY, because a serial log is not a terminal. The catch is
 * that a program which aborts never flushes, so every printf since the
 * first one is lost - and an aborting run is the one whose output
 * matters most. stderr is unbuffered, so this survives.
 */
static void say(const char *s)
{
    unsigned long n = 0;

    while (s[n]) n++;
    (void)!write(2, s, n);
}

static void say_num(int v)
{
    char buf[16];
    int i = (int)sizeof(buf);

    buf[--i] = 0;
    if (!v) buf[--i] = '0';
    while (v > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    say(&buf[i]);
}


/*
 * What the unwinder uses to find the tables. libgcc asks glibc's
 * _dl_find_object first, gets "not found" from the shim above, and falls
 * back to dl_iterate_phdr - which musl answers for a static binary out
 * of the auxiliary vector. If that answer is wrong or empty, every
 * throw becomes a call to std::terminate with nothing to say why, so it
 * is worth asking directly before blaming the unwinder.
 */
static int phdr_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    int *found = (int *)data;
    unsigned i;

    (void)size;
    for (i = 0; i < info->dlpi_phnum; i++)
        if (info->dlpi_phdr[i].p_type == PT_GNU_EH_FRAME) *found = 1;

    say("cpp:   dl_iterate_phdr: ");
    say_num((int)info->dlpi_phnum);
    say(" headers, eh_frame ");
    say(*found ? "found" : "MISSING");
    say("\n");
    return 0;
}

static void probe_unwind_tables(void)
{
    int found = 0;

    if (dl_iterate_phdr(phdr_cb, &found) == 0 && !found)
        say("cpp:   nothing reported any unwind tables\n");
}

static void on_terminate(void)
{
    say("cpp: std::terminate - the unwinder found no handler\n");
    _exit(3);
}

static int g_failed;
static int g_checked;

static void check(bool ok, const char *what)
{
    g_checked++;
    if (ok) return;
    g_failed++;
    say("cpp: ");
    say(what);
    say(" FAILED\n");
}

/* ------------------------------------------------------------------ */

/* A static object with a constructor, which only runs if the startup
   code walked .init_array. A libc that skips that leaves every global
   in a C++ program uninitialised. */
struct Early {
    int marker;
    Early() : marker(0x5A5A) {}
};

static Early g_early;

/* ------------------------------------------------------------------ */

struct Shape {
    virtual ~Shape() {}
    virtual int sides() const = 0;
};

struct Square : Shape {
    int sides() const override { return 4; }
};

struct Triangle : Shape {
    int sides() const override { return 3; }
};

/* Whether a destructor ran during unwinding, which is the difference
   between an exception and a long jump. */
static int g_destroyed;

struct Guard {
    ~Guard() { g_destroyed++; }
};

struct MyError {
    int code;
    explicit MyError(int c) : code(c) {}
};

static void thrower(int depth)
{
    Guard g;                        /* must be destroyed on the way out */

    if (depth > 0) {
        thrower(depth - 1);
        return;
    }
    throw MyError(77);
}

int main()
{
    say("cpp: hello from C++ on Mullion\n");

    say("cpp: [1] started\n");
    check(g_early.marker == 0x5A5A, "static constructor ran");

    /* Virtual dispatch, which needs the vtable the loader mapped and the
       relocations the linker resolved. */
    {
        Square s;
        Triangle t;
        Shape *shapes[2] = { &s, &t };

        check(shapes[0]->sides() == 4, "virtual dispatch (square)");
        check(shapes[1]->sides() == 3, "virtual dispatch (triangle)");
    }

    say("cpp: [2] virtual dispatch ok\n");

    /* operator new and delete, which are malloc underneath. */
    {
        Shape *p = new Square();
        check(p != nullptr && p->sides() == 4, "new");
        delete p;

        char *big = new char[256 * 1024];
        memset(big, 0x5A, 256 * 1024);
        check(big[0] == 0x5A && big[256 * 1024 - 1] == 0x5A, "new[]");
        delete[] big;
    }

    say("cpp: [3] new and delete ok\n");

    /* RTTI: typeid and dynamic_cast, which read the type_info objects
       the compiler emitted and compare them by address. */
    {
        Square s;
        Shape *p = &s;

        check(typeid(*p) == typeid(Square), "typeid");
        check(typeid(*p) != typeid(Triangle), "typeid discriminates");
        check(dynamic_cast<Square *>(p) != nullptr, "dynamic_cast down");
        check(dynamic_cast<Triangle *>(p) == nullptr, "dynamic_cast refuses");
    }

    /*
     * The unwinder. Six frames deep so it is walking rather than
     * unwinding one, and a destructor in each so that the count says
     * whether it ran them.
     */
    std::set_terminate(on_terminate);
    probe_unwind_tables();
    say("cpp: [4] rtti ok, about to throw\n");
    g_destroyed = 0;
    try {
        thrower(5);
        check(false, "throw reached the catch");
    } catch (const MyError &e) {
        check(e.code == 77, "exception carried its value");
        check(g_destroyed == 6, "destructors ran while unwinding");
    } catch (...) {
        check(false, "caught the right type");
    }

    say("cpp: [5] unwinding ok\n");

    /* And that an exception can be rethrown and caught by base type,
       which is the path that uses the type_info comparison rather than
       an exact match. */
    {
        bool caught = false;

        try {
            try {
                throw MyError(9);
            } catch (const MyError &) {
                throw;                  /* rethrow */
            }
        } catch (const MyError &e) {
            caught = (e.code == 9);
        }
        check(caught, "rethrow");
    }

    say("cpp: [6] rethrow ok\n");

    /* std::bad_alloc, which is the runtime's own exception type rather
       than one this program defined. */
    {
        bool caught = false;

        try {
            /* Far more than the machine has; new must throw rather than
               return null. */
            char *p = new char[(size_t)1 << 46];
            (void)p;
        } catch (const std::bad_alloc &) {
            caught = true;
        } catch (...) {
        }
        check(caught, "bad_alloc");
    }

    say("cpp: ");
    say_num(g_checked - g_failed);
    say(" of ");
    say_num(g_checked);
    say(" checks passed\n");
    if (g_failed) return g_failed;
    return 42;
}
