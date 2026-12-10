/*
 * registry.c - the registration database. Milestone 16.23.
 *
 * Seven entry points, one root, one unnamed string per key. See
 * registry.h for what the shipped applications actually keep in it,
 * which was read out of their data segments rather than out of the SDK.
 *
 * ---------------------------------------------------------------------
 * WHERE IT LIVES, WHICH IS A DECISION RATHER THAN A FORMAT
 *
 * Windows kept this in REG.DAT, a binary file of its own. Ours is a
 * text file of `path=value` lines, and choosing that costs nothing
 * observable - which is a MEASURED claim rather than a hopeful one.
 * REGEDIT.EXE is the one program in the distribution whose whole
 * purpose is to show what is in the database, and it reaches it through
 * the seven calls below and through nothing else: it imports
 * RegOpenKey, RegCreateKey, RegCloseKey, RegDeleteKey, RegSetValue,
 * RegQueryValue and RegEnumKey, and no file call that could open a
 * database. So the format is invisible to the only thing that looks.
 *
 * **IT IS NOT CALLED REG.DAT, AND THAT IS THE POINT.** Somebody running
 * this on a real machine may have their own Windows 3.11 REG.DAT
 * sitting in the same directory, and a file we cannot read is a file we
 * must not overwrite. A different name cannot collide; the signature on
 * the first line means that even a file with our name is refused unless
 * we wrote it.
 *
 * Reading Microsoft's REG.DAT is a SEPARATE decision, deliberately not
 * taken here. The argument for it is the one the storage section makes
 * about FAT - being able to read a disk from a machine that exists is
 * what makes a system usable - and the argument against is that it is a
 * binary format to reverse for a database the user can rebuild by
 * starting their applications once. Written down rather than half done.
 *
 * ---------------------------------------------------------------------
 * AN EMPTY REGISTRY IS A FRESH INSTALLATION, NOT A BROKEN ONE
 *
 * The same argument 16.6 recorded for the INI files, and it is stronger
 * here because the failure is visible: with nothing registered, File
 * Manager says "There is no application associated with this file" and
 * Object Packager says "Server application can not be found". Both are
 * that application's own wording, and both are TRUE of a machine on
 * which nothing has been installed.
 */

#include "task.h"
#include "registry.h"
#include "vfs.h"
#include "serial.h"
#include "win16.h"
#include "timer.h"

/* In the Windows directory, wherever vfs.c found it. The signature was
   "; win311 ..." before milestone 22, and a file carrying that is read. */
#define REG_FILE    reg_file()
#define REG_SIG     "; Mullion registration database"
#define REG_OLD_SIG "; win311 registration database"

static const char *reg_file(void)
{
    static char path[32];
    const char *d = vfs_system_dir();
    const char *t = "\\REGISTRY.TXT";
    int n = 0;

    while (*d) path[n++] = *d++;
    while (*t) path[n++] = *t++;
    path[n] = 0;
    return path;
}

struct key {
    int  in_use;
    int  has_value;
    char path[REG_PATH_MAX];
    char value[REG_VALUE_MAX];
};

/*
 * REG_KEYS_MAX was 256, chosen on the twenty-four applications'
 * classes, and **Office 4.2's setup filled it with OLE2.REG alone**:
 * 251 lines of interfaces and class ids, each of which makes its parent
 * keys as well, and its other six .REG files add about 350 lines more.
 * 4096 is a measured demand of under two thousand with room above it,
 * and a megabyte on a machine whose floor is four gigabytes.
 */
static struct key g_keys[REG_KEYS_MAX];
static int g_dirty;
static int g_loaded;

/* ---- strings ------------------------------------------------------ */

static char upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

/* Key paths are compared without regard to case, like every other name
   in this API - a class name, a window class, an atom. */
static int path_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (upper(*a) != upper(*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

static int path_len(const char *s)
{
    int n = 0;
    while (s && s[n]) n++;
    return n;
}

static void path_copy(char *dst, const char *src, int max)
{
    int i = 0;

    if (max <= 0) return;
    while (src && src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

/* Is `sub` the whole of `path`'s first component onwards - that is,
   does path begin with sub followed by a separator? */
static int under(const char *path, const char *base)
{
    int n = path_len(base);
    int i;

    if (!n) return 1;                       /* everything is under the root */
    for (i = 0; i < n; i++)
        if (!path[i] || upper(path[i]) != upper(base[i])) return 0;
    return path[n] == '\\';
}

/* ---- the store ---------------------------------------------------- */

static struct key *find(const char *path)
{
    int i;

    if (!path) return NULL;
    for (i = 0; i < REG_KEYS_MAX; i++)
        if (g_keys[i].in_use && path_eq(g_keys[i].path, path))
            return &g_keys[i];
    return NULL;
}

int reg_exists(const char *path)
{
    if (!path || !path[0]) return 1;        /* the root is always there */
    return find(path) != NULL;
}

int reg_count(void)
{
    int i, n = 0;

    for (i = 0; i < REG_KEYS_MAX; i++)
        if (g_keys[i].in_use) n++;
    return n;
}

static struct key *add(const char *path)
{
    int i;

    for (i = 0; i < REG_KEYS_MAX; i++) {
        if (g_keys[i].in_use) continue;
        g_keys[i].in_use = 1;
        g_keys[i].has_value = 0;
        g_keys[i].value[0] = 0;
        path_copy(g_keys[i].path, path, REG_PATH_MAX);
        return &g_keys[i];
    }
    kprintf("reg: no room for \"%s\", %d keys\n", path, REG_KEYS_MAX);
    return NULL;
}

/*
 * **EVERY ANCESTOR IS CREATED WITH THE KEY.** A tree stored as a flat
 * list of full paths would otherwise have holes in it: registering
 * `PBrush\shell\open\command` and nothing else leaves `PBrush\shell`
 * unlisted, so RegEnumKey of `PBrush` finds nothing and REGEDIT shows
 * an empty branch above a key that plainly exists.
 */
int reg_create(const char *path)
{
    char part[REG_PATH_MAX];
    int i;

    if (!path || !path[0]) return 1;        /* the root */
    if (path_len(path) >= REG_PATH_MAX) {
        kprintf("reg: path longer than %d, refused\n", REG_PATH_MAX - 1);
        return 0;
    }

    for (i = 0; ; i++) {
        if (path[i] == '\\' || !path[i]) {
            int j;

            for (j = 0; j < i; j++) part[j] = path[j];
            part[i] = 0;
            if (i && !find(part) && !add(part)) return 0;
            if (!path[i]) break;
        }
    }
    g_dirty = 1;
    return 1;
}

int reg_set(const char *path, const char *value)
{
    struct key *k;

    if (!path || !path[0] || !value) return 0;
    if (path_len(value) >= REG_VALUE_MAX) {
        kprintf("reg: value for \"%s\" longer than %d, refused\n",
                path, REG_VALUE_MAX - 1);
        return 0;
    }
    if (!reg_create(path)) return 0;

    k = find(path);
    if (!k) return 0;
    path_copy(k->value, value, REG_VALUE_MAX);
    k->has_value = 1;
    g_dirty = 1;
    return 1;
}

int reg_get(const char *path, char *out, int max)
{
    struct key *k;

    if (!out || max <= 0) return -1;
    out[0] = 0;

    if (!path || !path[0]) return -1;       /* the root has no value */
    k = find(path);
    if (!k) return -1;
    if (!k->has_value) return 0;            /* the key is there and empty */

    path_copy(out, k->value, max);
    return path_len(out);
}

/*
 * **A 16-BIT RegDeleteKey TAKES THE SUBKEYS WITH IT**, where NT's
 * refuses a key that has any. That is a real difference and it is the
 * era's behaviour rather than a simplification: there was no security
 * to enforce and no transaction to get wrong, so the call did what a
 * program asking to unregister a class means by it.
 */
int reg_delete(const char *path)
{
    int i, n = 0;

    if (!path || !path[0]) return 0;        /* not the root */

    for (i = 0; i < REG_KEYS_MAX; i++) {
        if (!g_keys[i].in_use) continue;
        if (!path_eq(g_keys[i].path, path) && !under(g_keys[i].path, path))
            continue;
        g_keys[i].in_use = 0;
        n++;
    }
    if (n) g_dirty = 1;
    return n;
}

/*
 * The IMMEDIATE subkeys of a key, by index. A key K is an immediate
 * subkey of P when it is under P and what follows has no separator of
 * its own - so enumerating the root finds `PBrush` and `.BMP` and not
 * `PBrush\shell`.
 *
 * In the store's own order, which is the order keys were created, and
 * that is what Windows did too: the sorting REGEDIT's tree appears to
 * have is REGEDIT's.
 */
int reg_enum(const char *path, int index, char *out, int max)
{
    int base = path ? path_len(path) : 0;
    int i, seen = 0;

    if (!out || max <= 0 || index < 0) return 0;
    out[0] = 0;

    for (i = 0; i < REG_KEYS_MAX; i++) {
        const char *p, *tail;

        if (!g_keys[i].in_use) continue;
        p = g_keys[i].path;

        if (base) {
            if (!under(p, path)) continue;
            tail = p + base + 1;
        } else {
            tail = p;
        }

        {
            int j;
            for (j = 0; tail[j]; j++)
                if (tail[j] == '\\') break;
            if (tail[j]) continue;          /* a grandchild, not a child */
        }

        if (seen++ != index) continue;
        path_copy(out, tail, max);
        return 1;
    }
    return 0;
}

/* ---- the file ----------------------------------------------------- */

#define FILE_MAX (512 * 1024)   /* REG_KEYS_MAX lines of up to 256 */
static char g_buf[FILE_MAX];

void reg_init(void)
{
    struct vfs_file *f = NULL;
    int n, p, keys = 0;

    if (g_loaded) return;
    g_loaded = 1;

    if (vfs_open(REG_FILE, &f) != 0 || !f) {
        kprintf("reg: no %s, starting empty\n", REG_FILE);
        return;
    }
    n = (int)vfs_read(f, g_buf, FILE_MAX - 1);
    vfs_close(f);
    if (n <= 0) return;
    g_buf[n] = 0;

    /*
     * The signature, which is a refusal rather than a formality. A file
     * under this name that we did not write is one whose contents mean
     * something else, and reading it would produce keys nobody
     * registered - the plausible wrong answer this project keeps
     * meeting.
     */
    {
        const char *sig = g_buf[2] == 'w' ? REG_OLD_SIG : REG_SIG;

        for (p = 0; sig[p]; p++) {
            if (g_buf[p] == sig[p]) continue;
            kprintf("reg: %s is not ours, ignored\n", REG_FILE);
            return;
        }
    }

    for (p = 0; p < n; ) {
        char line[REG_PATH_MAX + REG_VALUE_MAX + 2];
        int len = 0, eq;

        while (p < n && g_buf[p] != '\n'
               && len < (int)sizeof(line) - 1) line[len++] = g_buf[p++];
        while (p < n && g_buf[p] != '\n') p++;
        if (p < n) p++;
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' ')) len--;
        line[len] = 0;

        if (!len || line[0] == ';') continue;

        for (eq = 0; eq < len && line[eq] != '='; eq++)
            ;
        if (eq >= REG_PATH_MAX) continue;

        if (eq == len) {                    /* a key with no value */
            if (reg_create(line)) keys++;
        } else {
            line[eq] = 0;
            if (reg_set(line, line + eq + 1)) keys++;
        }
    }
    g_dirty = 0;
    kprintf("reg: %d keys from %s\n", keys, REG_FILE);
}

/*
 * Written whole on every change, because it is a few kilobytes and a
 * registry that only reaches the disk when something remembers to flush
 * it is one that loses what the last program registered.
 *
 * A volume that will not take it says so once. That is the honest
 * answer on a read-only mount and it is not a failure of the call the
 * program made: what it asked for is in the store and works for as long
 * as this machine is running.
 */
static int put(int at, const char *s)
{
    if (at < 0) return -1;
    while (*s) {
        if (at >= FILE_MAX) return -1;
        g_buf[at++] = *s++;
    }
    return at;
}

static void save(void)
{
    struct vfs_file *f = NULL;
    int i, n;

    if (!g_dirty) return;
    g_dirty = 0;

    if (vfs_create(REG_FILE, &f) != 0 || !f) {
        kprintf("reg: cannot write %s, changes are for this boot only\n",
                REG_FILE);
        return;
    }

    /*
     * Built in one buffer and written once. A write per fragment was
     * four per key, and Office's setup saves after every one of six
     * hundred keys into a file of a hundred kilobytes.
     */
    n = put(0, REG_SIG);
    n = put(n, "\r\n");
    for (i = 0; i < REG_KEYS_MAX && n >= 0; i++) {
        if (!g_keys[i].in_use) continue;
        n = put(n, g_keys[i].path);
        if (g_keys[i].has_value) {
            n = put(n, "=");
            n = put(n, g_keys[i].value);
        }
        n = put(n, "\r\n");
    }
    if (n > 0) vfs_write(f, g_buf, (uint32_t)n);
    else kprintf("reg: %s does not fit, not written\n", REG_FILE);
    vfs_close(f);
}

/*
 * **WRITTEN HALF A SECOND AFTER THE LAST CHANGE, NOT AFTER EVERY ONE.**
 * The store was saved whole on each call, which was a few kilobytes when
 * the callers were the twenty-four applications; Office 4.2's setup
 * registers six hundred keys into a file of a hundred, and six hundred
 * rewrites of it is a long wait under emulation and longer on a USB
 * stick. So a change marks the store and PeekMessage writes it once the
 * changes stop - and a task's end and the machine's shutdown write it
 * whatever the clock says, which are the two moments a change could
 * otherwise be lost.
 */
static DWORD g_changed_at;

static void changed(void)
{
    g_changed_at = timer_ms();
}

void reg_tick(void)
{
    if (g_dirty && timer_ms() - g_changed_at >= 500) save();
}

void reg_flush(void)
{
    save();
}

/* ---- open keys ---------------------------------------------------- */

/*
 * **A FIXED TABLE WITH NOTHING THAT FREES A SLOT IS A COUNTDOWN**, and
 * this is the first time in this project that rule has been applied
 * before the bug rather than after it - the local heaps in 16.14, the
 * process slots in 12.16, the menus in 16.15, the scroll state in 16.17, the
 * dialog slots in 16.18 and the module names in 16.19 each cost a debugging
 * session first.
 *
 * What is different here is the CONSEQUENCE. A leaked window procedure
 * gets called; a leaked key does not, because nothing calls through an
 * HKEY. So the hazard is only ever the table filling, and the fix is
 * only ever RegCloseKey and the sweep at the end of a task.
 */
#define OPEN_MAX 32
#define HKEY_FIRST 0x100ul

struct open_key {
    int  in_use;
    int  task16;
    char path[REG_PATH_MAX];
};

static struct open_key g_open[OPEN_MAX];
static int g_owner16;

void reg_owner16(int on)
{
    g_owner16 = on ? 1 : 0;
}

static const char *path_of(HKEY key)
{
    unsigned i;

    if (key == HKEY_CLASSES_ROOT) return "";
    if (key < HKEY_FIRST) return NULL;
    i = (unsigned)(key - HKEY_FIRST);
    if (i >= OPEN_MAX || !g_open[i].in_use) return NULL;
    return g_open[i].path;
}

/* base + "\" + sub, with either half possibly empty. */
static int join(const char *base, const char *sub, char *out)
{
    int n = 0, i;

    if (base) for (i = 0; base[i]; i++) {
        if (n >= REG_PATH_MAX - 1) return 0;
        out[n++] = base[i];
    }
    if (sub && sub[0]) {
        if (n) {
            if (n >= REG_PATH_MAX - 1) return 0;
            out[n++] = '\\';
        }
        for (i = 0; sub[i]; i++) {
            if (n >= REG_PATH_MAX - 1) return 0;
            out[n++] = sub[i];
        }
    }
    /* A caller that wrote a trailing separator means the key, not a
       child of it with an empty name. */
    while (n && out[n - 1] == '\\') n--;
    out[n] = 0;
    return 1;
}

static HKEY open_new(const char *path)
{
    int i;

    for (i = 0; i < OPEN_MAX; i++) {
        if (g_open[i].in_use) continue;
        g_open[i].in_use = 1;
        g_open[i].task16 = g_owner16 ? task_cur() : 0;
        path_copy(g_open[i].path, path, REG_PATH_MAX);
        return HKEY_FIRST + (DWORD)i;
    }
    kprintf("reg: %d keys open at once, no room for another\n", OPEN_MAX);
    return 0;
}

int reg_task_ended(int task)
{
    int i, n = 0;

    save();

    for (i = 0; i < OPEN_MAX; i++) {
        if (!g_open[i].in_use || !task || g_open[i].task16 != task) continue;
        g_open[i].in_use = 0;
        n++;
    }
    return n;
}

/* ---- the API ------------------------------------------------------ */

LONG RegOpenKey(HKEY key, const char *sub, HKEY *out)
{
    const char *base = path_of(key);
    char full[REG_PATH_MAX];

    if (!out) return ERROR_INVALID_PARAMETER;
    *out = 0;
    if (!base) return ERROR_INVALID_PARAMETER;
    if (!join(base, sub, full)) return ERROR_BADKEY;

    if (!reg_exists(full)) return ERROR_BADKEY;

    *out = open_new(full);
    return *out ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
}

LONG RegCreateKey(HKEY key, const char *sub, HKEY *out)
{
    const char *base = path_of(key);
    char full[REG_PATH_MAX];

    if (!out) return ERROR_INVALID_PARAMETER;
    *out = 0;
    if (!base) return ERROR_INVALID_PARAMETER;
    if (!join(base, sub, full)) return ERROR_BADKEY;

    if (!reg_create(full)) return ERROR_OUTOFMEMORY;
    changed();

    *out = open_new(full);
    return *out ? ERROR_SUCCESS : ERROR_OUTOFMEMORY;
}

LONG RegCloseKey(HKEY key)
{
    unsigned i;

    /* Closing the root is legal and does nothing, which is what every
       program that closes what it was handed depends on. */
    if (key == HKEY_CLASSES_ROOT) return ERROR_SUCCESS;
    if (key < HKEY_FIRST) return ERROR_INVALID_PARAMETER;

    i = (unsigned)(key - HKEY_FIRST);
    if (i >= OPEN_MAX || !g_open[i].in_use) return ERROR_INVALID_PARAMETER;
    g_open[i].in_use = 0;
    return ERROR_SUCCESS;
}

LONG RegDeleteKey(HKEY key, const char *sub)
{
    const char *base = path_of(key);
    char full[REG_PATH_MAX];

    if (!base) return ERROR_INVALID_PARAMETER;
    if (!join(base, sub, full)) return ERROR_BADKEY;
    if (!full[0]) return ERROR_BADKEY;      /* not the root */

    if (!reg_delete(full)) return ERROR_BADKEY;
    changed();
    return ERROR_SUCCESS;
}

LONG RegSetValue(HKEY key, const char *sub, DWORD type,
                 const char *value, LONG cb)
{
    const char *base = path_of(key);
    char full[REG_PATH_MAX];

    (void)cb;       /* REG_SZ is NUL-terminated; Windows ignored it too */

    if (!base || !value) return ERROR_INVALID_PARAMETER;
    if (type != REG_SZ) {
        kprintf("reg: value type %u, only REG_SZ exists in 3.x\n",
                (unsigned)type);
        return ERROR_INVALID_PARAMETER;
    }
    if (!join(base, sub, full)) return ERROR_BADKEY;
    if (!full[0]) return ERROR_BADKEY;

    if (!reg_set(full, value)) return ERROR_OUTOFMEMORY;
    changed();
    return ERROR_SUCCESS;
}

/*
 * **lpcb IS IN AND OUT**: the caller's buffer size going in, and the
 * bytes copied INCLUDING the terminator coming out. A version that
 * answers the string length leaves every caller one byte short of what
 * it needs to allocate, which is a bug that only shows on the one path
 * where the value exactly fills the buffer.
 */
LONG RegQueryValue(HKEY key, const char *sub, char *out, LONG *cb)
{
    const char *base = path_of(key);
    char full[REG_PATH_MAX];
    int n;

    if (!base || !out || !cb) return ERROR_INVALID_PARAMETER;
    if (*cb <= 0) return ERROR_INVALID_PARAMETER;
    if (!join(base, sub, full)) return ERROR_BADKEY;

    n = reg_get(full, out, (int)*cb);
    if (n < 0) { *cb = 0; return ERROR_BADKEY; }

    *cb = (LONG)(n + 1);
    return ERROR_SUCCESS;
}

/*
 * The only thing a caller may rely on is that non-zero ends the loop,
 * which is what every program of the era tested - the era's SHELL.DLL
 * documented no separate "no more items" code and shellapi.h defines
 * none. ERROR_BADKEY is the nearest true statement: there is no key at
 * that index.
 */
LONG RegEnumKey(HKEY key, DWORD index, char *out, LONG cb)
{
    const char *base = path_of(key);

    if (!base || !out || cb <= 0) return ERROR_INVALID_PARAMETER;
    if (!reg_enum(base, (int)index, out, (int)cb)) return ERROR_BADKEY;
    return ERROR_SUCCESS;
}

/* ---- the check ---------------------------------------------------- */

/*
 * Arithmetic on a tree this builds itself, so it depends on no disk and
 * on nothing having been registered - a check that read the machine's
 * own REGISTRY.TXT would pass or fail according to which volume booted.
 *
 * Every case is one a wrong implementation gets wrong differently: a
 * missing ancestor, an enumeration that finds grandchildren, a delete
 * that spares a subtree, a case-sensitive compare, a length that
 * forgets the terminator.
 */
/*
 * **A .REG FILE, MERGED: WHAT `regedit /s` DID FOR A SETUP PROGRAM.**
 * The 3.1 format is a first line of REGEDIT and then one key a line,
 * `HKEY_CLASSES_ROOT\path = value`, the value possibly empty and a line
 * with no " = " a key with none. There was one root, so the root's name
 * is taken off and the rest is a path here. Acrobat 2.0's installer
 * writes its file associations, its print command and its OLE server
 * this way and runs Regedit.exe on them - a program decision 9 keeps out
 * of every public image, so the registry's own code reads the file.
 * TEXT is the whole file; the answer is how many keys were set, or -1
 * when it is not a .REG file at all.
 */
int reg_merge_text(const char *text, int len)
{
    static const char root[] = "HKEY_CLASSES_ROOT";
    char line[REG_PATH_MAX + REG_VALUE_MAX + 8];
    int at = 0, n = 0, first = 1;

    while (at < len) {
        int k = 0, i, eq = -1;

        while (at < len && text[at] != '\n' && text[at] != '\r') {
            if (k < (int)sizeof(line) - 1) line[k++] = text[at];
            at++;
        }
        while (at < len && (text[at] == '\n' || text[at] == '\r')) at++;
        line[k] = 0;
        while (k > 0 && line[k - 1] == ' ') line[--k] = 0;
        if (first) {
            first = 0;
            if (k != 7 || (line[0] | 0x20) != 'r' || (line[1] | 0x20) != 'e'
                || (line[2] | 0x20) != 'g' || (line[3] | 0x20) != 'e'
                || (line[4] | 0x20) != 'd' || (line[5] | 0x20) != 'i'
                || (line[6] | 0x20) != 't')
                return -1;
            continue;
        }
        for (i = 0; root[i]; i++)
            if ((line[i] | 0x20) != (root[i] | 0x20)) break;
        if (root[i] || line[i] != '\\') continue;       /* not ours */
        for (i = (int)sizeof(root); line[i]; i++)
            if (line[i] == ' ' && line[i + 1] == '=' &&
                (line[i + 2] == ' ' || !line[i + 2])) {
                eq = i;
                break;
            }
        if (eq < 0) {
            if (reg_create(line + sizeof(root))) n++;
            continue;
        }
        line[eq] = 0;
        if (reg_set(line + sizeof(root),
                    line[eq + 2] ? line + eq + 3 : "")) n++;
    }
    return n;
}

int reg_merge_file(const char *path)
{
    struct vfs_file *f;
    static char buf[32768];
    int len, n;

    if (vfs_open(path, &f) != 0) return -1;
    len = vfs_read(f, buf, sizeof(buf) - 1);
    vfs_close(f);
    if (len < 0) return -1;
    buf[len] = 0;
    n = reg_merge_text(buf, len);
    kprintf("reg: %s merged, %d keys\n", path, n);
    return n;
}

static int expect(int ok, const char *what)
{
    if (!ok) kprintf("reg: FAIL %s\n", what);
    return ok ? 1 : 0;
}

int reg_selftest(void)
{
    char buf[REG_PATH_MAX];
    LONG cb;
    HKEY h = 0, h2 = 0;
    int n = 0, total = 0;
    int saved = g_dirty;

    /* A branch of exactly the shape PBRUSH.EXE registers. */
    reg_set("W311Test\\shell\\open\\command", "test.exe %1");

    total++; n += expect(reg_exists("W311Test"), "ancestor created");
    total++; n += expect(reg_exists("W311Test\\shell"), "middle created");
    total++; n += expect(!reg_exists("W311Test\\shell\\open\\x"), "no extra");

    /* A key that exists with no value is not a key that is missing. */
    total++; n += expect(reg_get("W311Test\\shell", buf, sizeof buf) == 0,
                         "empty key answers 0");
    total++; n += expect(reg_get("W311Test\\nope", buf, sizeof buf) == -1,
                         "missing key answers -1");

    total++; n += expect(reg_get("w311TEST\\SHELL\\Open\\COMMAND",
                                 buf, sizeof buf) == 11
                         && buf[0] == 't', "case-insensitive");

    /* Enumeration is IMMEDIATE children only. */
    reg_create("W311Test\\protocol");
    total++; n += expect(reg_enum("W311Test", 0, buf, sizeof buf)
                         && buf[0] == 's' && buf[5] == 0, "enum child 0");
    total++; n += expect(reg_enum("W311Test", 1, buf, sizeof buf)
                         && buf[0] == 'p', "enum child 1");
    total++; n += expect(!reg_enum("W311Test", 2, buf, sizeof buf),
                         "enum ends");

    /* Through the API, where a path is split across two arguments. */
    total++; n += expect(RegOpenKey(HKEY_CLASSES_ROOT, "W311Test", &h)
                         == ERROR_SUCCESS && h, "open");
    cb = sizeof buf;
    total++; n += expect(RegQueryValue(h, "shell\\open\\command", buf, &cb)
                         == ERROR_SUCCESS && cb == 12, "query counts the NUL");
    total++; n += expect(RegOpenKey(h, "nope", &h2) == ERROR_BADKEY && !h2,
                         "open refuses a missing key");
    total++; n += expect(RegCloseKey(h) == ERROR_SUCCESS, "close");
    total++; n += expect(RegCloseKey(HKEY_CLASSES_ROOT) == ERROR_SUCCESS,
                         "closing the root is legal");

    total++; n += expect(RegSetValue(HKEY_CLASSES_ROOT, "W311Test", 2,
                                     "x", 1) == ERROR_INVALID_PARAMETER,
                         "only REG_SZ");

    /* A delete takes the subtree, which is 16-bit behaviour. */
    total++; n += expect(reg_delete("W311Test") == 5, "delete takes 5");
    total++; n += expect(!reg_exists("W311Test\\shell\\open"), "subtree gone");

    /* A .REG file as Acrobat 2.0's installer writes one: a value, an
       empty value, a key with no " = ", and a root that is not ours. */
    {
        static const char text[] =
            "REGEDIT\r\n"
            "HKEY_CLASSES_ROOT\\W311Reg = Hello there\r\n"
            "HKEY_CLASSES_ROOT\\W311Reg\\Insertable = \r\n"
            "HKEY_CLASSES_ROOT\\W311Reg\\shell\r\n"
            "HKEY_LOCAL_MACHINE\\W311Reg\\Other = no\r\n";

        total++; n += expect(reg_merge_text(text, (int)sizeof(text) - 1) == 3,
                             "merge sets three keys");
        total++; n += expect(reg_get("W311Reg", buf, (int)sizeof buf) >= 0
                             && buf[0] == 'H' && buf[11] == 0,
                             "merged value whole");
        total++; n += expect(reg_exists("W311Reg\\Insertable")
                             && reg_exists("W311Reg\\shell")
                             && !reg_exists("W311Reg\\Other"),
                             "merged keys, and only ours");
        total++; n += expect(reg_merge_text("REGEDIT4\r\n", 10) == -1,
                             "not a 3.1 .REG file");
        reg_delete("W311Reg");
    }

    kprintf("reg: %d of %d checks passed, %d keys\n", n, total, reg_count());
    g_dirty = saved;
    return n == total;
}
