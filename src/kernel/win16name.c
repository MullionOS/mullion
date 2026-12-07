/*
 * win16name.c - what a Win16 module wanted and did not get.
 *
 * See win16name.h for why this exists. The table itself is in
 * win16names_gen.c and is generated from an import library; this is
 * only the lookup and the tally.
 */

#include "win16name.h"
#include "win16.h"
#include "serial.h"

#define MISSING_MAX 128

struct missing {
    /*
     * Wide enough for any real module name - KEYBOARD and MMSYSTEM are
     * the longest at eight - and then some. It was ten, which was
     * enough for every name a Win16 module actually uses and not enough
     * for the one this file invents for a movable entry: the store
     * TRUNCATED and the comparison did not, so every entry looked new
     * and ninety-nine of them arrived as thirty-one.
     *
     * The lesson is the general one rather than the arithmetic: a
     * compare against a truncated copy has to truncate the same way,
     * or the two never agree and nothing deduplicates.
     */
    char     module[20];
    uint16_t ordinal;
    char     name[28];
    uint32_t times;
};

static struct missing g_missing[MISSING_MAX];
static int g_nmissing;
static int g_overflowed;

/* ------------------------------------------------------------------ */

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void copy(char *dst, const char *src, int cap)
{
    int i = 0;

    while (src && src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

/* ------------------------------------------------------------------ */

const char *win16_name_of(const char *module, int ordinal)
{
    int i;

    for (i = 0; i < g_win16_name_count; i++)
        if (g_win16_names[i].ordinal == (uint16_t)ordinal &&
            same(g_win16_names[i].module, module))
            return g_win16_names[i].name;

    return NULL;
}

void win16_reset_missing(void)
{
    g_nmissing = 0;
    g_overflowed = 0;
}

void win16_missing(const char *module, int ordinal, const char *name)
{
    int i;

    /*
     * Counted rather than listed twice. A module importing the same
     * entry from six call sites is one missing function, and a report
     * that says otherwise makes the list look six times longer than
     * the work.
     */
    for (i = 0; i < g_nmissing; i++) {
        /*
         * Compared against a copy truncated exactly as the stored one
         * was, so that a name too long for the field still matches
         * itself. Comparing the stored short form against the caller's
         * long one is what made this fail to deduplicate at all.
         */
        char m[sizeof(g_missing[0].module)];

        copy(m, module, (int)sizeof(m));

        if (g_missing[i].ordinal == (uint16_t)ordinal &&
            same(g_missing[i].module, m) &&
            (ordinal || same(g_missing[i].name, name ? name : ""))) {
            g_missing[i].times++;
            return;
        }
    }

    if (g_nmissing >= MISSING_MAX) { g_overflowed = 1; return; }

    copy(g_missing[g_nmissing].module, module,
         (int)sizeof(g_missing[0].module));

    /*
     * The documented name if the table has one, the name the module
     * itself used otherwise. A module importing by name from a module
     * of our own is the second case, and there is nothing to look up.
     */
    {
        const char *known = ordinal ? win16_name_of(module, ordinal) : NULL;

        copy(g_missing[g_nmissing].name, known ? known : name,
             (int)sizeof(g_missing[0].name));
    }

    g_missing[g_nmissing].ordinal = (uint16_t)ordinal;
    g_missing[g_nmissing].times   = 1;
    g_nmissing++;
}

int win16_missing_count(void)
{
    return g_nmissing;
}

void win16_report(const char *module_name)
{
    int i;

    if (!g_nmissing) {
        kprintf("w16: \"%s\" asked for nothing this kernel lacks\n",
                module_name);
        return;
    }

    kprintf("w16: \"%s\" wants %d entry points this kernel does not have:\n",
            module_name, g_nmissing);

    for (i = 0; i < g_nmissing; i++) {
        if (g_missing[i].name[0])
            kprintf("w16:   %s.%s", g_missing[i].module, g_missing[i].name);
        else
            kprintf("w16:   %s.@%u", g_missing[i].module,
                    (uint32_t)g_missing[i].ordinal);

        if (g_missing[i].ordinal)
            kprintf(" (ordinal %u)", (uint32_t)g_missing[i].ordinal);
        if (g_missing[i].times > 1)
            kprintf(", %u sites", g_missing[i].times);
        kprintf("\n");
    }

    if (g_overflowed)
        kprintf("w16:   ...and more than %d distinct, which is where this "
                "stopped counting\n", MISSING_MAX);
}

/* ------------------------------------------------------------------ */

/*
 * **EVERY SPEC ORDINAL, AGAINST THE ONE THE VENDOR PUBLISHED.**
 *
 * gdi.spec has carried a warning since 16.1 - "an ordinal invented for
 * our convenience would send a 1993 binary to a function of the same
 * shape and the wrong meaning, a failure with no connection to its
 * cause" - and in 16.14 one of them turned out to be exactly that.
 * LOADMENU was written down as USER.215, where the vendor's own import
 * library says 150 and says 215 is FLUSHCOMM. So WINMINE.EXE could not
 * find LoadMenu and nothing said why, because a relocation names an
 * ORDINAL and the name beside it here is a comment as far as the loader
 * is concerned.
 *
 * **AND THE INSTRUMENT AGREED WITH THE MISTAKE.** tools/neimports.py
 * counts an entry point as implemented if the spec names it by ordinal
 * OR by name, which is right for a module of our own and wrong here: a
 * spec line with the correct name and the wrong number reads as done on
 * the host and is missing in the kernel. The survey said WINMINE was
 * eight entry points short. It was nine.
 *
 * So the two tables are compared at boot rather than by anybody
 * remembering to look. Both are GENERATED - one from the spec files,
 * one from an import library - so this is one generated table checked
 * against another, and neither of them can be quietly edited into
 * agreement. A module the name table has never heard of is skipped,
 * which is every entry of WIN311, the module this project invented for
 * itself.
 */
void win16_check_ordinals(void)
{
    int i, checked = 0, wrong = 0;

    for (i = 0; i < g_win16_count; i++) {
        const struct win16_entry *e = &g_win16_entries[i];
        const char *real = win16_name_of(e->module, e->ordinal);

        if (!real) continue;            /* not a module the vendor named */
        checked++;

        if (!same(real, e->name)) {
            wrong++;
            kprintf("w16: %s.%d is %s and the spec calls it %s\n",
                    e->module, e->ordinal, real, e->name);
        }
    }

    if (wrong)
        kprintf("w16: %d of %d ordinals disagree with the published "
                "table\n", wrong, checked);
    else
        kprintf("w16: %d ordinals agree with the published table\n",
                checked);
}
