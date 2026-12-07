/*
 * profile.c - the INI file API.
 *
 * Milestone 16.6. GetProfileString and its relatives are how a Win16
 * program remembered anything between runs: there was no registry, so
 * every setting lived in a text file of sections and key=value lines,
 * and WIN.INI was the shared one.
 *
 * Two families that look like four calls:
 *
 *   GetProfileString    reads WIN.INI, the system one
 *   GetPrivateProfileString  reads a file the caller names
 *
 * and the private one is the whole implementation - the system one is
 * the private one with the filename filled in. That is how Windows did
 * it too, and it is why WIN.INI has no special parsing.
 *
 * **THE DEFAULT IS THE POINT.** Every read takes one, and returns it
 * when the file, the section or the key is missing. So a system with no
 * INI files at all behaves exactly like a fresh installation rather than
 * like a broken one, which is what this kernel is: nothing has written a
 * WIN.INI, so every program gets the defaults its author chose. That is
 * a true answer and not a stub.
 */

#include "profile.h"
#include "vfs.h"
#include "serial.h"
#include "timer.h"

#define LINE_MAX 256

/* Case-insensitive, because section and key names are. */
static int ci_eq(const char *a, const char *b, int n)
{
    int i;

    for (i = 0; i < n; i++) {
        char x = a[i], y = b[i];

        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
        if (!x) return 1;
    }
    return 1;
}

static int str_len(const char *s)
{
    int n = 0;
    while (s && s[n]) n++;
    return n;
}

static void trim(char *s, int *len)
{
    int i = 0, n = *len;

    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t'
                     || s[n - 1] == '\r' || s[n - 1] == '\n')) n--;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;

    if (i) {
        int j;
        for (j = 0; j < n - i; j++) s[j] = s[i + j];
    }
    *len = n - i;
    s[*len] = 0;
}

/*
 * The whole file, read once into a buffer. An INI is small by
 * construction - it is edited by hand - so there is nothing to gain from
 * streaming it, and a single read means the parse cannot be confused by
 * a line that straddles a block.
 *
 * **"EDITED BY HAND" IS STILL THE WRONG REASON, AND PAINTBRUSH WAS NOT
 * THE EVIDENCE.** WIN.INI is not one program's settings, it is EVERY
 * program's, and a real one from a working installation runs to tens of
 * kilobytes - so 65536 rather than 8192 is the right number.
 *
 * What 16.33 read as Paintbrush outgrowing the cap was the padding bug
 * below. Transcribed onto the host and run, the old writer takes a
 * freshly generated 459-byte WIN.INI to 8173 bytes in THIRTY-ONE boots
 * on carriage returns alone, and is refused from then on. The cap was
 * fine; three quarters of the file was terminator. See "The INI file the
 * checks were destroying".
 */
#define FILE_MAX 65536

/*
 * **THE FILES ARE CACHED, AND WRITTEN BACK A SECOND AFTER THE LAST
 * WRITE**, which is what 3.1's KERNEL did and what a 1993 program
 * counts on without knowing it. Office Manager makes 192
 * WritePrivateProfileString calls while it starts - deleting every key
 * of its button list before writing them again - and 124 reads, and a
 * rewrite of MSOFFICE.INI per call cost the first real notebook four to
 * five seconds on its USB stick. Each one is now a pass over a buffer.
 *
 * Four files rather than one, because a program reads WIN.INI between
 * writes to its own, and one entry would write the other back at every
 * change of file. And THE CACHE MUST NOT BE SEEN THROUGH: anything else
 * that names a cached file through the VFS - a program opening WIN.INI
 * with _lopen, a stat, a delete, a rename - has it written back and
 * dropped first. That is `profile_vfs_touch`, which vfs.c calls; the
 * only thing it cannot see is a power cut inside the second, which
 * loses the settings of that second and nothing older.
 */
#define CACHE_N 4

struct ini_ent {
    char     path[VFS_MAX_PATH];
    char     buf[FILE_MAX + 1];
    int      len, valid, exists, dirty, truncated;
    uint32_t used, wrote;
};

static struct ini_ent  g_ent[CACHE_N];
static struct ini_ent *g_cur;           /* what the last load chose */
static const char     *g_buf;           /* its text, for next_line */
static int             g_inside;        /* our own VFS calls */
static uint32_t        g_clock;

/*
 * **AND A SHORT READ HAS TO BE DISTINGUISHABLE FROM A WHOLE ONE**,
 * because the rewrite puts back what was read: a read that stops at the
 * buffer and says nothing is a TRUNCATION of somebody's file, and the
 * call that does it returns success.
 *
 * It is not what damaged the WIN.INI 16.41 found, and saying so is the
 * point rather than a caveat - the old writer was run on the host and
 * REFUSES rather than truncating, at both of the caps it has had. This is
 * what would happen to a real one, which runs to tens of kilobytes on a
 * machine that has had programs installed. Refusing loses the setting the
 * caller wanted; carrying on loses the rest of the file: with this check
 * removed on purpose, vfstest.c's own 66560-byte file comes back 276 bytes
 * long, and profile_write returns success.
 *
 * The buffer is one byte longer than the cap so that a file exactly
 * filling it can be told from one that overflows it: reading FILE_MAX
 * bytes and getting them all means there is at least one more.
 */
static int g_truncated;

/* Paths compare as DOS compares them: case and slash direction aside. */
static int path_eq(const char *a, const char *b)
{
    for (;; a++, b++) {
        char x = *a, y = *b;

        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x == '/') x = '\\';
        if (y == '/') y = '\\';
        if (x != y) return 0;
        if (!x) return 1;
    }
}

static void flush_ent(struct ini_ent *e)
{
    struct vfs_file *f = NULL;

    if (!e->valid || !e->dirty) return;
    e->dirty = 0;
    g_inside = 1;
    if (vfs_create(e->path, &f) != 0 || !f) {
        /*
         * A read-only medium, which every program of the era handled
         * because a CD-ROM installation was ordinary - and asked of
         * `vfs_writable` before the write was accepted, so reaching
         * here is a directory that is not there.
         */
        kprintf("ini: cannot write \"%s\"\n", e->path);
        e->valid = 0;
    } else {
        vfs_write(f, e->buf, (uint32_t)e->len);
        vfs_close(f);
    }
    g_inside = 0;
}

static int load(const char *path, int *out_len)
{
    struct vfs_file *f = NULL;
    struct ini_ent *e = NULL;
    int n, i;

    *out_len = 0;
    g_truncated = 0;
    g_cur = NULL;
    if (!path) return 0;

    for (i = 0; i < CACHE_N; i++)
        if (g_ent[i].valid && path_eq(g_ent[i].path, path)) e = &g_ent[i];

    if (!e) {
        for (i = 0; i < CACHE_N && !e; i++)
            if (!g_ent[i].valid) e = &g_ent[i];
        if (!e) {                       /* the least recently used */
            e = &g_ent[0];
            for (i = 1; i < CACHE_N; i++)
                if (g_ent[i].used < e->used) e = &g_ent[i];
        }
        flush_ent(e);

        for (i = 0; path[i] && i < VFS_MAX_PATH - 1; i++) e->path[i] = path[i];
        e->path[i] = 0;
        e->len = e->exists = e->dirty = e->truncated = 0;
        e->buf[0] = 0;

        g_inside = 1;
        if (vfs_open(path, &f) == 0 && f) {
            n = (int)vfs_read(f, e->buf, FILE_MAX);
            vfs_close(f);
            if (n > 0) {
                e->exists = 1;
                if (n >= FILE_MAX) {
                    static int said;

                    e->truncated = 1;
                    if (!said) {
                        said = 1;
                        kprintf("ini: \"%s\" is larger than %d bytes - read "
                                "short, and it will not be rewritten\n",
                                path, FILE_MAX);
                    }
                    n = FILE_MAX;
                }
                e->buf[n] = 0;
                e->len = n;
            }
        }
        g_inside = 0;
        e->valid = 1;
    }

    e->used = ++g_clock;
    g_cur = e;
    g_buf = e->buf;
    g_truncated = e->truncated;
    if (!e->exists || e->len <= 0) return 0;
    *out_len = e->len;
    return 1;
}

/*
 * A VFS operation naming `path`, or a listing of a directory when
 * `listing` is set: a cached copy is written back first, and dropped
 * unless only a listing was asked for, because whoever names the file
 * may be about to change it.
 */
void profile_vfs_touch(const char *path, int listing)
{
    int i;

    if (g_inside || !path) return;
    for (i = 0; i < CACHE_N; i++) {
        struct ini_ent *e = &g_ent[i];

        if (!e->valid) continue;
        if (listing) { flush_ent(e); continue; }
        if (!path_eq(e->path, path)) continue;
        flush_ent(e);
        e->valid = 0;
    }
}

void profile_flush(void)
{
    int i;

    for (i = 0; i < CACHE_N; i++) flush_ent(&g_ent[i]);
}

void profile_tick(void)
{
    uint32_t now = timer_ms();
    int i;

    for (i = 0; i < CACHE_N; i++)
        if (g_ent[i].valid && g_ent[i].dirty
            && now - g_ent[i].wrote >= 1000)
            flush_ent(&g_ent[i]);
}

/*
 * One line, without its terminator, and the cursor left on the next.
 *
 * **THE `\r` OF A CRLF BELONGS TO THE TERMINATOR AND NOT TO THE LINE**,
 * which is the whole of 16.41: `profile_write` copied it into the line
 * and then appended a fresh `\r\n`, so every rewrite made every line one
 * byte longer. Several programs and this kernel's own storage check write
 * a key on every boot, so a generated 459-byte WIN.INI reached 938 bytes
 * in ONE boot - and every line of the one on this machine's own test
 * disk is at LINE_MAX with between 234 and 252 carriage returns in it.
 * That is what drove it past the 8192-byte cap above, which 16.33 raised
 * for a reason that was this bug rather than Paintbrush's settings.
 *
 * It is one function because the walk had been written out three times -
 * twice in the read paths, which call `trim` afterwards and so could not
 * see the bug, and once in the write path, which does not. That is the
 * shape `bar_rect` and `missing_of` are one function for.
 */
static int next_line(int len, int *p, char *out)
{
    int n = 0;

    while (*p < len && g_buf[*p] != '\n' && n < LINE_MAX - 1)
        out[n++] = g_buf[(*p)++];
    while (*p < len && g_buf[*p] != '\n') (*p)++;   /* an overlong line */
    if (*p < len) (*p)++;                           /* the newline */
    if (n && out[n - 1] == '\r') n--;               /* and its other half */
    out[n] = 0;
    return n;
}

/*
 * Find a key inside a section and copy its value out. Returns the number
 * of characters written, not counting the terminator, which is what the
 * API returns too.
 */
/*
 * **A NULL KEY ASKS FOR THE SECTION'S KEY NAMES, AND A NULL SECTION FOR
 * THE FILE'S SECTION NAMES.** That is documented behaviour rather than
 * a corner case, and it is the ONLY way a program can find out what is
 * in a file it did not write - which makes it how anything of the era
 * enumerated what was installed.
 *
 * Ours answered the default, and MPLAYER.EXE is what found it in 16.29:
 * it asks for the key names of `[mci]` in SYSTEM.INI to list the media
 * devices on the machine, got the empty default, and put up its own
 * "There are no MCI device drivers installed on your system" - which is
 * the CONTROL.EXE shape for the third time, an application's message
 * being true of what it could see and wrong about why.
 *
 * The names come back packed: each one NUL-terminated, with a second
 * NUL after the last, which is what a caller walks until it meets an
 * empty string. The length returned excludes that final terminator.
 */
static int enumerate(int len, const char *section, char *out, int max)
{
    int p, in_section = 0, at = 0;

    for (p = 0; p < len; ) {
        char line[LINE_MAX];
        int n, i, want = 0, wlen;
        const char *name;

        n = next_line(len, &p, line);
        trim(line, &n);

        if (!n || line[0] == ';') continue;

        if (line[0] == '[') {
            int e = 1;

            while (e < n && line[e] != ']') e++;
            line[e] = 0;
            if (!section) { want = 1; name = line + 1; wlen = e - 1; }
            else { in_section = ci_eq(line + 1, section, e); continue; }
        } else {
            if (!section || !in_section) continue;
            for (i = 0; i < n && line[i] != '='; i++) ;
            if (i >= n) continue;
            line[i] = 0;
            wlen = i;
            trim(line, &wlen);
            want = 1;
            name = line;
        }

        if (!want) continue;

        /* Two terminators have to fit: this name's and the final one. */
        if (at + wlen + 2 > max) return (max > 2) ? max - 2 : 0;
        for (i = 0; i < wlen; i++) out[at++] = name[i];
        out[at++] = 0;
    }

    out[at] = 0;                /* the empty string that ends the list */
    return at ? at - 1 : 0;
}

int profile_get(const char *path, const char *section, const char *key,
                const char *fallback, char *out, int max)
{
    int len, p, in_section = 0, i;

    if (!out || max <= 0) return 0;
    out[0] = 0;

    if (!load(path, &len)) goto use_default;

    if (!key) return enumerate(len, section, out, max);

    for (p = 0; p < len; ) {
        char line[LINE_MAX];
        int n;

        n = next_line(len, &p, line);
        trim(line, &n);

        if (!n || line[0] == ';') continue;

        if (line[0] == '[') {
            /*
             * A new section ends the previous one, which is why a key
             * found after the section it belongs to has left is NOT a
             * match - the commonest mistake in an INI reader is to stop
             * checking once the right section has been seen.
             */
            int e = 1;

            while (e < n && line[e] != ']') e++;
            line[e] = 0;
            in_section = section && ci_eq(line + 1, section, e);
            continue;
        }

        if (!in_section) continue;

        for (i = 0; i < n && line[i] != '='; i++) ;
        if (i >= n) continue;

        line[i] = 0;
        {
            int klen = i;
            trim(line, &klen);
            if (!ci_eq(line, key, klen + 1)) continue;
        }

        {
            char *v = line + i + 1;
            int vlen = n - i - 1;
            int j;

            trim(v, &vlen);
            if (vlen > max - 1) vlen = max - 1;
            for (j = 0; j < vlen; j++) out[j] = v[j];
            out[vlen] = 0;
            return vlen;
        }
    }

use_default:
    {
        int n = str_len(fallback);
        int j;

        if (n > max - 1) n = max - 1;
        for (j = 0; j < n; j++) out[j] = fallback[j];
        out[n] = 0;
        return n;
    }
}

/*
 * The integer form. Signed, because a program storing a window position
 * can store a negative one - and a decimal parse that refuses a minus
 * sign turns an off-screen window into one at zero.
 */
int profile_get_int(const char *path, const char *section, const char *key,
                    int fallback)
{
    char buf[32];
    int n = profile_get(path, section, key, "", buf, (int)sizeof(buf));
    int i = 0, sign = 1, v = 0;

    if (!n) return fallback;

    if (buf[0] == '-') { sign = -1; i = 1; }
    else if (buf[0] == '+') i = 1;

    if (!buf[i]) return fallback;

    for (; buf[i]; i++) {
        if (buf[i] < '0' || buf[i] > '9') break;
        v = v * 10 + (buf[i] - '0');
    }
    return v * sign;
}

/*
 * Writing, which milestone 16.6 deferred and 16.23 could take up because
 * the thing it was waiting for had happened.
 *
 * The deferral was not "this is hard". It was that a profile write goes
 * to the WINDOWS DIRECTORY and this kernel had none, so choosing where
 * to put one meant choosing where a system this project installs
 * actually lives. 16.19 made that decision - `C:\WIN311` - and 16.21 put a
 * real WIN.INI and SYSTEM.INI there on every volume `mkdisk.sh` builds,
 * so by the time REGEDIT.EXE asked to remember its window size the
 * question had an answer and the code was ordinary.
 *
 * **THE FILE IS REWRITTEN WHOLE**, which is not laziness: an INI is a
 * few kilobytes, a value that grows has to move everything after it,
 * and a rewrite is the only version of this that cannot leave a file
 * half edited. It also means one policy for the three cases - a key
 * replaced, a key added to a section that exists, and a section that
 * has to be created - rather than three.
 *
 * A NULL value DELETES the key, and a NULL key deletes the section.
 * That is the documented behaviour and it is what a program uses to
 * forget a setting; a version that wrote the word "(null)" would leave
 * something nobody could remove.
 */
static int put(char *out, int o, int max, const char *s)
{
    int i;

    for (i = 0; s && s[i]; i++)
        if (o < max - 1) out[o++] = s[i];
    return o;
}

#define OUT_MAX 65536
static char g_out[OUT_MAX];

BOOL profile_write(const char *path, const char *section, const char *key,
                   const char *value)
{
    int len, p, o = 0, in_section = 0, done = 0, seen_section = 0;

    /* All three null is the documented way to have the cache written. */
    if (path && !section && !key && !value) { profile_flush(); return 1; }
    if (!path || !section) return 0;

    if (!load(path, &len)) len = 0;         /* a file that is not there */

    /*
     * **A FILE THIS KERNEL COULD ONLY PARTLY READ IS NOT REWRITTEN.**
     * The rewrite puts back what was read, so going ahead on a short
     * read deletes everything past the cap - silently, because the call
     * succeeds. Refusing loses the one setting the caller wanted;
     * carrying on loses the rest of somebody's file. Ours never reached
     * this, and a real WIN.INI would: see the note on g_truncated.
     */
    if (g_truncated) {
        kprintf("ini: \"%s\" was read short, so it is left alone\n", path);
        return 0;
    }

    for (p = 0; p < len; ) {
        char line[LINE_MAX];
        char trimmed[LINE_MAX];
        int n, t;

        n = next_line(len, &p, line);

        for (t = 0; t <= n; t++) trimmed[t] = line[t];
        t = n;
        trim(trimmed, &t);

        if (t && trimmed[0] == '[') {
            int name = 1, e;

            for (e = 1; trimmed[e] && trimmed[e] != ']'; e++)
                ;
            /*
             * The key goes at the END of its section, so the section's
             * closing bracket - which is the next section's opening one
             * - is where an addition belongs.
             */
            if (in_section && !done && key) {
                o = put(g_out, o, OUT_MAX, key);
                o = put(g_out, o, OUT_MAX, "=");
                o = put(g_out, o, OUT_MAX, value);
                o = put(g_out, o, OUT_MAX, "\r\n");
                done = 1;
            }
            in_section = (e - name == str_len(section))
                       && ci_eq(trimmed + name, section, e - name);
            if (in_section) {
                seen_section = 1;
                /* A null key deletes the whole section, heading and
                   all, so nothing of it is copied. */
                if (!key) { done = 1; continue; }
            }
        } else if (in_section && t && trimmed[0] != ';') {
            int e;

            for (e = 0; trimmed[e] && trimmed[e] != '='; e++)
                ;
            if (e == str_len(key ? key : "")
                && key && ci_eq(trimmed, key, e)) {
                /* The key itself: replaced, or dropped when the value
                   is null. */
                if (value) {
                    o = put(g_out, o, OUT_MAX, key);
                    o = put(g_out, o, OUT_MAX, "=");
                    o = put(g_out, o, OUT_MAX, value);
                    o = put(g_out, o, OUT_MAX, "\r\n");
                }
                done = 1;
                continue;
            }
        }

        if (in_section && !key) continue;   /* deleting the section */

        o = put(g_out, o, OUT_MAX, line);
        o = put(g_out, o, OUT_MAX, "\r\n");
    }

    /* The section was the last one in the file, or there was no file. */
    if (!done && key && value) {
        if (!seen_section) {
            o = put(g_out, o, OUT_MAX, "[");
            o = put(g_out, o, OUT_MAX, section);
            o = put(g_out, o, OUT_MAX, "]\r\n");
        }
        o = put(g_out, o, OUT_MAX, key);
        o = put(g_out, o, OUT_MAX, "=");
        o = put(g_out, o, OUT_MAX, value);
        o = put(g_out, o, OUT_MAX, "\r\n");
    }

    if (o >= OUT_MAX - 1) {
        kprintf("ini: \"%s\" would exceed %d bytes, not written\n",
                path, OUT_MAX);
        return 0;
    }

    if (!vfs_writable(path) || !g_cur) {
        /*
         * A read-only medium, which every program of the era handled
         * because a CD-ROM installation was ordinary. Said once per
         * call rather than silently, because a setting that does not
         * persist is worth knowing about - and refused NOW, while the
         * caller can still be told, rather than a second later.
         */
        kprintf("ini: cannot write \"%s\"\n", path);
        return 0;
    }
    {
        int i;

        for (i = 0; i < o; i++) g_cur->buf[i] = g_out[i];
        g_cur->buf[o] = 0;
        g_cur->len = o;
        g_cur->exists = 1;
        g_cur->dirty = 1;
        g_cur->wrote = timer_ms();
    }
    return 1;
}

