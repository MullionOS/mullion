/*
 * atom.c - a string interned as a number, with a count.
 *
 * See atom.h for what the two tables are and why the comparison ignores
 * case. Everything here is that plus a reference count, which is the
 * one part a caller can get wrong in a way that shows up somewhere
 * else: AddAtom twice and DeleteAtom once leaves the string in the
 * table for ever, which is what a program that forgets does and is what
 * the count exists to make survivable rather than fatal.
 */

#include "task.h"
#include "atom.h"
#include "serial.h"

struct atom {
    int  in_use;
    int  refs;
    int  by_task;
    char name[ATOM_LEN];
};

static struct atom g_local[ATOM_MAX];
static struct atom g_global[ATOM_MAX];

static struct atom *table_of(int global)
{
    return global ? g_global : g_local;
}

static int same(const char *a, const char *b)
{
    int i;

    for (i = 0; a[i] || b[i]; i++) {
        char x = a[i], y = b[i];

        if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (char)(y - 'a' + 'A');
        if (x != y) return 0;
    }
    return 1;
}

ATOM atom_find(int global, const char *name)
{
    struct atom *t = table_of(global);
    int i;

    if (!name || !name[0]) return 0;
    for (i = 0; i < ATOM_MAX; i++)
        if (t[i].in_use && same(t[i].name, name))
            return (ATOM)(ATOM_FIRST + i);
    return 0;
}

ATOM atom_add(int global, const char *name)
{
    struct atom *t = table_of(global);
    ATOM found;
    int i, j;

    if (!name || !name[0]) return 0;

    /* **THE SAME STRING IS THE SAME ATOM**, which is the whole point:
       two programs that never met arrive at one number for one name. */
    found = atom_find(global, name);
    if (found) {
        t[found - ATOM_FIRST].refs++;
        return found;
    }

    for (i = 0; i < ATOM_MAX; i++) {
        if (t[i].in_use) continue;
        for (j = 0; name[j] && j < ATOM_LEN - 1; j++) t[i].name[j] = name[j];
        t[i].name[j] = 0;
        t[i].in_use = 1;
        t[i].refs = 1;
        t[i].by_task = global ? 0 : task_cur();
        return (ATOM)(ATOM_FIRST + i);
    }

    kprintf("atom: the %s table is full at %d\n",
            global ? "global" : "local", ATOM_MAX);
    return 0;
}

/*
 * **DeleteAtom ANSWERS ZERO ON SUCCESS AND THE ATOM ON FAILURE**, which
 * is the opposite sense from almost everything else in the API and is
 * what the documentation says. A caller testing it as a boolean has it
 * exactly inverted.
 */
ATOM atom_delete(int global, ATOM a)
{
    struct atom *t = table_of(global);
    int i;

    if (a < ATOM_FIRST) return 0;        /* an integer atom is not in a table */
    i = a - ATOM_FIRST;
    if (i >= ATOM_MAX || !t[i].in_use) return a;

    if (--t[i].refs > 0) return 0;
    t[i].in_use = 0;
    t[i].name[0] = 0;
    return 0;
}

/*
 * The name back, and the count EXCLUDES the terminator - the same
 * question GetClassName answers the same way in 16.24, and the opposite
 * of what RegQueryValue answers in 16.23. Worth keeping the three
 * together, because they are three calls that look identical and are
 * not.
 *
 * **AN INTEGER ATOM HAS A NAME TOO**, and it is `#1234`. A program that
 * registered a class with MAKEINTATOM and then asks for its name gets
 * that string back, which is what the original did.
 */
UINT atom_name(int global, ATOM a, char *buf, int max)
{
    struct atom *t = table_of(global);
    int i, n = 0;

    if (!buf || max <= 0) return 0;
    buf[0] = 0;

    if (a < ATOM_FIRST) {
        unsigned v = a;
        char tmp[8];
        int k = 0;

        if (!a) return 0;
        do { tmp[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < 7);
        if (n < max - 1) buf[n++] = '#';
        while (k-- && n < max - 1) buf[n++] = tmp[k];
        buf[n] = 0;
        return (UINT)n;
    }

    i = a - ATOM_FIRST;
    if (i >= ATOM_MAX || !t[i].in_use) return 0;
    for (n = 0; t[i].name[n] && n < max - 1; n++) buf[n] = t[i].name[n];
    buf[n] = 0;
    return (UINT)n;
}


/*
 * **ONLY THE LOCAL TABLE IS SWEPT**, and that is the difference between
 * the two rather than an oversight. A global atom is meant to outlive
 * the task that made it - DDE is two programs agreeing about a name,
 * and the second one may start after the first has gone - so freeing
 * them here would take away the thing they are for.
 */
void atom_task_ended(int task)
{
    int i, n = 0;

    for (i = 0; i < ATOM_MAX; i++) {
        if (!g_local[i].in_use || g_local[i].by_task != task) continue;
        g_local[i].in_use = 0;
        g_local[i].refs = 0;
        g_local[i].name[0] = 0;
        n++;
    }
    if (n) kprintf("atom: %d local atom(s) the task left behind\n", n);
}

int atom_selftest(void)
{
    char buf[ATOM_LEN];
    ATOM a, b, c;
    int pass = 0, total = 0;

    a = atom_add(1, "mullion.test");
    b = atom_add(1, "MULLION.TEST");

    /* One name, one number, whichever way it is spelled. */
    total++; if (a && a == b) pass++;
    else kprintf("atom: %u and %u for one name\n", a, b);

    /* And a different name is a different number. */
    c = atom_add(1, "mullion.other");
    total++; if (c && c != a) pass++;
    else kprintf("atom: a second name got %u\n", c);

    /* The name back, without its terminator in the count. */
    total++;
    if (atom_name(1, a, buf, sizeof(buf)) == 12 && same(buf, "mullion.test"))
        pass++;
    else kprintf("atom: name came back \"%s\"\n", buf);

    /*
     * Added twice, so one delete must NOT take it away - and the answer
     * to a successful delete is zero, which is the sense every caller
     * gets wrong.
     */
    total++; if (atom_delete(1, a) == 0 && atom_find(1, "mullion.test") == a)
        pass++;
    else kprintf("atom: one delete of two took it away\n");

    total++; if (atom_delete(1, a) == 0 && atom_find(1, "mullion.test") == 0)
        pass++;
    else kprintf("atom: the second delete left it there\n");

    /* An integer atom is not in the table and names itself. */
    total++;
    if (atom_name(1, 1234, buf, sizeof(buf)) == 5 && same(buf, "#1234"))
        pass++;
    else kprintf("atom: integer atom named \"%s\"\n", buf);

    /* The two tables are separate: a global atom is not a local one. */
    total++;
    if (atom_find(0, "mullion.other") == 0) pass++;
    else kprintf("atom: the global table answered a local lookup\n");

    atom_delete(1, c);

    kprintf("atom: %d of %d checks passed\n", pass, total);
    return pass == total;
}
