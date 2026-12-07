/*
 * compat.c - fixes for one program at a time.
 *
 * **WINDOWS 3.1 HAD THIS TOO**: WIN.INI's [Compatibility] section held
 * flags per module name for programs that depended on something the
 * system did not want to do for everybody. The table here is the same
 * idea, compiled in, so that nobody has to edit a file to make a program
 * run.
 *
 * **THE RULE FOR AN ENTRY**: the program refuses to run, or refuses a
 * feature, over something this system answers honestly for every other
 * program; the fix is invisible to the user; and it reaches that program
 * and no other. A fix every program wants belongs in the API, not here.
 *
 * Each entry says why, and the first time a fix is applied in a boot it
 * says so in the log.
 */

#include "compat.h"
#include "task.h"
#include "serial.h"

static const struct {
    const char *module;
    unsigned    flags;
    const char *why;
} g_compat[] = {
    /*
     * PowerPoint 4's Cue Cards, CCARD200.EXE, enumerates every font and
     * refuses to start unless one is named exactly "Arial", telling the
     * user to reinstall Windows. Arial is Microsoft's and is not shipped
     * here; requests for it are drawn in Liberation Sans, which has its
     * metrics. So Cue Cards alone is shown the Liberation families under
     * the names they stand in for. No font list on the screen shows them.
     */
    { "CCARD100", COMPAT_FONT_NAMES,
      "Cue Cards wants a font named Arial" },
};

#define COMPAT_N ((int)(sizeof g_compat / sizeof g_compat[0]))

static unsigned g_said;

static int same(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;

        if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (char)(y - 'a' + 'A');
        if (x != y) return 0;
    }
    return *a == *b;
}

unsigned compat_flags(void)
{
    const char *mod = task_module(task_cur());
    int i;

    if (!mod || !mod[0]) return 0;

    for (i = 0; i < COMPAT_N; i++) {
        if (!same(mod, g_compat[i].module)) continue;
        if (!(g_said & (1u << i))) {
            g_said |= 1u << i;
            kprintf("compat: %s - %s\n", g_compat[i].module, g_compat[i].why);
        }
        return g_compat[i].flags;
    }
    return 0;
}
