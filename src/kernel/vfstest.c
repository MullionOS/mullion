/*
 * vfstest.c - the storage stack's acceptance check.
 *
 * Reads back known bytes from the test disks tools/mkdisk.sh builds, and
 * says OK only if they are exactly right. "It read something" is not a
 * passing filesystem: a cluster chain walked wrongly returns plausible
 * data from the wrong place, and a short read looks like a small file.
 *
 * The checks are content and length, at the start and across a cluster
 * boundary, on every volume that mounted.
 */

#include "vfs.h"
#include "profile.h"
#include "serial.h"

#define HELLO_PATH  "\\HELLO.TXT"
#define HELLO_SIZE  64
#define BIG_PATH    "\\BIG.DAT"
#define BIG_SIZE    9000
#define DEEP_PATH   "\\SUB\\DEEP.TXT"

static int check_hello(char letter)
{
    char path[VFS_MAX_PATH];
    struct vfs_file *f;
    char buf[128];
    int n, i;

    path[0] = letter; path[1] = ':';
    for (i = 0; HELLO_PATH[i]; i++) path[2 + i] = HELLO_PATH[i];
    path[2 + i] = 0;

    if (vfs_open(path, &f) != 0) {
        kprintf("vfs: %s would not open\n", path);
        return -1;
    }

    if (f->size != HELLO_SIZE) {
        kprintf("vfs: %s is %lu bytes, expected %u\n",
                path, (unsigned long)f->size, (uint32_t)HELLO_SIZE);
        vfs_close(f);
        return -1;
    }

    n = vfs_read(f, buf, sizeof(buf));
    vfs_close(f);

    if (n != HELLO_SIZE) {
        kprintf("vfs: %s read %d bytes, expected %u\n",
                path, n, (uint32_t)HELLO_SIZE);
        return -1;
    }

    if (buf[0] != 'w' || buf[1] != 'i' || buf[2] != 'n' ||
        buf[3] != '3' || buf[4] != '1' || buf[5] != '1') {
        kprintf("vfs: %s does not start with the expected text\n", path);
        return -1;
    }
    return 0;
}

/*
 * BIG.DAT is "000000.000001.000002..." repeating, so the byte at any
 * offset is predictable. Checking across a cluster boundary is the point:
 * the first cluster reads correctly even when the chain walk is wrong.
 */
static int check_big(char letter)
{
    char path[VFS_MAX_PATH];
    struct vfs_file *f;
    uint8_t buf[64];
    uint32_t at;
    int n, i;

    path[0] = letter; path[1] = ':';
    for (i = 0; BIG_PATH[i]; i++) path[2 + i] = BIG_PATH[i];
    path[2 + i] = 0;

    if (vfs_open(path, &f) != 0) {
        kprintf("vfs: %s would not open\n", path);
        return -1;
    }
    if (f->size != BIG_SIZE) {
        kprintf("vfs: %s is %lu bytes, expected %u\n",
                path, (unsigned long)f->size, (uint32_t)BIG_SIZE);
        vfs_close(f);
        return -1;
    }

    /* 6000 is past a 4KB cluster and not on a sector boundary. */
    at = 6000;
    if (vfs_seek(f, (int32_t)at, VFS_SEEK_SET) != (int)at) {
        kprintf("vfs: %s would not seek to %u\n", path, at);
        vfs_close(f);
        return -1;
    }

    n = vfs_read(f, buf, 7);
    vfs_close(f);

    if (n != 7) {
        kprintf("vfs: %s read %d bytes at %u, expected 7\n", path, n, at);
        return -1;
    }

    /* Each record is seven bytes, so offset 6000 lands inside record
       857 at byte 1: the text there is "57857.0" read as seven bytes
       starting one in from "000857.". */
    {
        uint32_t rec = at / 7;
        uint32_t off = at % 7;
        char expect[8];
        uint32_t k;

        for (k = 0; k < 7; k++) {
            uint32_t r = rec + (off + k) / 7;
            uint32_t c = (off + k) % 7;
            expect[k] = (c == 6) ? '.'
                      : (char)('0' + ((r / (uint32_t)(c == 0 ? 100000 :
                                                      c == 1 ? 10000 :
                                                      c == 2 ? 1000 :
                                                      c == 3 ? 100 :
                                                      c == 4 ? 10 : 1)) % 10));
        }
        for (k = 0; k < 7; k++) {
            if (buf[k] != (uint8_t)expect[k]) {
                kprintf("vfs: %s byte %u is 0x%02x, expected 0x%02x\n",
                        path, at + k, (uint32_t)buf[k], (uint32_t)expect[k]);
                return -1;
            }
        }
    }
    return 0;
}

static int check_subdir(char letter)
{
    char path[VFS_MAX_PATH];
    struct vfs_dirent e;
    int i;

    path[0] = letter; path[1] = ':';
    for (i = 0; DEEP_PATH[i]; i++) path[2 + i] = DEEP_PATH[i];
    path[2 + i] = 0;

    if (vfs_stat(path, &e) != 0) {
        kprintf("vfs: %s not found\n", path);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* The write check.                                                    */
/* ------------------------------------------------------------------ */

/*
 * THIS WRITES TO A DISK, so it runs only on a volume whose label says
 * this project built it. That is not caution for its own sake: this
 * kernel is meant to boot on real hardware with the machine's own disks
 * attached, and a write self-check that ran on whatever mounted would
 * scribble on somebody's filesystem at every boot. The label is the
 * narrowest test available that a stranger's disk cannot accidentally
 * pass. The test is `vfs_label_is_ours`, the write gate's own.
 */
#define WR_FILE      "\\WRTEST.TXT"
#define WR_DIR       "\\WRTEST"
#define WR_NESTED    "\\WRTEST\\NESTED.TXT"
#define WR_LONG      "\\Written Long Name.txt"
#define WR_BYTES     9000

static int label_is_ours(const struct vfs_mount *m)
{
    return vfs_label_is_ours(m->label);
}

/* Position-dependent, so a byte read back at the wrong offset is wrong
   rather than merely plausible. */
static uint8_t pattern(uint32_t at)
{
    return (uint8_t)('A' + (at % 26));
}

static void path_for(char letter, const char *rest, char *out)
{
    int i;

    out[0] = letter;
    out[1] = ':';
    for (i = 0; rest[i]; i++) out[2 + i] = rest[i];
    out[2 + i] = 0;
}

static int write_file(char letter, const char *rest, uint32_t bytes)
{
    char path[VFS_MAX_PATH];
    struct vfs_file *f;
    uint8_t buf[512];
    uint32_t done = 0;

    path_for(letter, rest, path);

    if (vfs_create(path, &f) != 0) {
        kprintf("vfs: %s would not be created\n", path);
        return -1;
    }

    while (done < bytes) {
        uint32_t chunk = bytes - done;
        uint32_t i;
        int n;

        if (chunk > sizeof(buf)) chunk = sizeof(buf);
        for (i = 0; i < chunk; i++) buf[i] = pattern(done + i);

        n = vfs_write(f, buf, chunk);
        if (n != (int)chunk) {
            kprintf("vfs: %s wrote %d of %u at %u\n",
                    path, n, chunk, done);
            vfs_close(f);
            return -1;
        }
        done += chunk;
    }

    vfs_close(f);
    return 0;
}

/* Read it back through a fresh handle, so nothing is being checked
   against state the writer left in memory. */
static int verify_file(char letter, const char *rest, uint32_t bytes)
{
    char path[VFS_MAX_PATH];
    struct vfs_file *f;
    uint8_t buf[64];
    uint32_t at;
    int n, i;

    path_for(letter, rest, path);

    if (vfs_open(path, &f) != 0) {
        kprintf("vfs: %s would not open after writing\n", path);
        return -1;
    }

    if (f->size != bytes) {
        kprintf("vfs: %s is %u bytes after writing, expected %u\n",
                path, (unsigned long)f->size, bytes);
        vfs_close(f);
        return -1;
    }

    /* The start, and then a point past the first cluster on any
       plausible cluster size - which is where a chain that was extended
       wrongly returns believable data from the wrong place. */
    for (at = 0; at <= bytes - sizeof(buf); at += 8192) {
        if (vfs_seek(f, (int32_t)at, VFS_SEEK_SET) != (int)at) {
            kprintf("vfs: %s would not seek to %u\n", path, at);
            vfs_close(f);
            return -1;
        }

        n = vfs_read(f, buf, sizeof(buf));
        if (n != (int)sizeof(buf)) {
            kprintf("vfs: %s read %d at %u, expected %u\n",
                    path, n, at, (uint32_t)sizeof(buf));
            vfs_close(f);
            return -1;
        }

        for (i = 0; i < (int)sizeof(buf); i++) {
            if (buf[i] == pattern(at + (uint32_t)i)) continue;
            kprintf("vfs: %s byte %u is 0x%02x, expected 0x%02x\n",
                    path, at + (uint32_t)i, (uint32_t)buf[i],
                    (uint32_t)pattern(at + (uint32_t)i));
            vfs_close(f);
            return -1;
        }

        if (at + 8192 > bytes - sizeof(buf)) break;
    }

    vfs_close(f);
    return 0;
}

static int gone(char letter, const char *rest)
{
    char path[VFS_MAX_PATH];
    struct vfs_dirent e;

    path_for(letter, rest, path);
    if (vfs_stat(path, &e) != 0) return 0;

    kprintf("vfs: %s still exists after being removed\n", path);
    return -1;
}

/* The long name has to come back from a directory listing, because that
   is the only place it exists: the short alias is what the entry holds
   and what Win16 would see. */
static int verify_long(char letter)
{
    char root[4];
    struct vfs_dirent e;
    int i;

    root[0] = letter; root[1] = ':'; root[2] = '\\'; root[3] = 0;

    for (i = 0; vfs_readdir(root, i, &e) == 0; i++) {
        const char *want = "Written Long Name.txt";
        int j;

        for (j = 0; want[j]; j++)
            if (e.long_name[j] != want[j]) break;
        if (want[j] || e.long_name[j]) continue;

        kprintf("vfs:   wrote [%s] as %s\n", e.long_name, e.name);
        return 0;
    }

    kprintf("vfs: the long name did not come back from the listing\n");
    return -1;
}

/*
 * **ONE CALL, MANY CLUSTERS, BOTH WAYS.** fat_read and fat_write move
 * whole sectors as one run across contiguous clusters, and every other
 * check here moves at most 512 bytes a call - so a run that put a
 * cluster's sectors in the wrong place, or followed the chain one
 * cluster late, would pass all of them. 40000 bytes from an odd offset
 * is a partial head, whole sectors across several clusters and a
 * partial tail, written in one call and read back in one.
 */
#define RUN_PATH  "\\RUN.DAT"
#define RUN_BYTES 40000u
#define RUN_SKEW  7u

static int check_run(char letter)
{
    static uint8_t out[RUN_BYTES], in[RUN_BYTES];
    char path[VFS_MAX_PATH];
    struct vfs_file *f;
    uint32_t i;
    int n;

    path_for(letter, RUN_PATH, path);
    vfs_unlink(path);
    for (i = 0; i < RUN_BYTES; i++) out[i] = pattern(i * 7 + 3);

    if (vfs_create(path, &f) != 0) {
        kprintf("vfs: %s would not be created\n", path);
        return -1;
    }
    n = vfs_write(f, out, RUN_SKEW);
    if (n == (int)RUN_SKEW) n = vfs_write(f, out + RUN_SKEW, RUN_BYTES - RUN_SKEW);
    vfs_close(f);
    if (n != (int)(RUN_BYTES - RUN_SKEW)) {
        kprintf("vfs: %s took %d bytes of a run\n", path, n);
        return -1;
    }

    if (vfs_open(path, &f) != 0) return -1;
    for (i = 0; i < RUN_BYTES; i++) in[i] = 0;
    n = vfs_read(f, in, RUN_SKEW);
    if (n == (int)RUN_SKEW) n = vfs_read(f, in + RUN_SKEW, RUN_BYTES - RUN_SKEW);
    vfs_close(f);
    for (i = 0; i < RUN_BYTES; i++)
        if (in[i] != out[i]) {
            kprintf("vfs: %s differs at byte %u after a run (read %d)\n",
                    path, i, n);
            return -1;
        }
    if (vfs_unlink(path) != 0) { kprintf("vfs: %s survived\n", path); return -1; }
    return 0;
}

static int check_write(char letter)
{
    char path[VFS_MAX_PATH];

    /* A previous boot may have been interrupted between writing and
       cleaning up, so start by removing whatever is there. */
    path_for(letter, WR_NESTED, path); vfs_unlink(path);
    path_for(letter, WR_DIR,    path); vfs_unlink(path);
    path_for(letter, WR_FILE,   path); vfs_unlink(path);
    path_for(letter, WR_LONG,   path); vfs_unlink(path);

    if (write_file(letter, WR_FILE, WR_BYTES) != 0) return -1;
    if (verify_file(letter, WR_FILE, WR_BYTES) != 0) return -1;

    /* Truncating an existing file is the other half of create, and a
       shorter second write over a longer first one is where a stale
       size in the directory entry shows up. */
    if (write_file(letter, WR_FILE, 100) != 0) return -1;
    if (verify_file(letter, WR_FILE, 100) != 0) return -1;

    path_for(letter, WR_DIR, path);
    if (vfs_mkdir(path) != 0) {
        kprintf("vfs: %s would not be created\n", path);
        return -1;
    }
    if (write_file(letter, WR_NESTED, 3000) != 0) return -1;
    if (verify_file(letter, WR_NESTED, 3000) != 0) return -1;

    if (write_file(letter, WR_LONG, 40) != 0) return -1;
    if (verify_long(letter) != 0) return -1;

    if (check_run(letter) != 0) return -1;

    /* And take it all away again, so the next boot starts where this one
       did and the test disk does not fill up. */
    path_for(letter, WR_NESTED, path);
    if (vfs_unlink(path) != 0) { kprintf("vfs: %s survived\n", path); return -1; }
    path_for(letter, WR_DIR, path);
    if (vfs_unlink(path) != 0) { kprintf("vfs: %s survived\n", path); return -1; }
    path_for(letter, WR_FILE, path);
    if (vfs_unlink(path) != 0) { kprintf("vfs: %s survived\n", path); return -1; }
    path_for(letter, WR_LONG, path);
    if (vfs_unlink(path) != 0) { kprintf("vfs: %s survived\n", path); return -1; }

    if (gone(letter, WR_NESTED) != 0) return -1;
    if (gone(letter, WR_DIR) != 0)    return -1;
    if (gone(letter, WR_FILE) != 0)   return -1;

    /* The read-only checks run again afterwards, but do it here too:
       what would be lost is the volume the test just wrote to, and the
       cheapest time to notice is immediately. */
    if (check_hello(letter) != 0) return -1;
    if (check_big(letter) != 0)   return -1;

    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * The INI write, which is a file write and therefore belongs behind the
 * same label gate as the rest of them - 16.23 implemented it and this is
 * where it is checked, because putting it in profile.c would mean a
 * second copy of the rule that stops this kernel scribbling on
 * somebody's disk.
 *
 * Four cases, and each fails differently. A file that does not exist
 * has to be created with its section; a second key goes INTO that
 * section rather than after the file; a key written twice is replaced
 * rather than repeated - which a reader would hide, because it answers
 * with the first match; and a null value removes it.
 */
/*
 * How many bytes are actually on the disk. Counted by reading rather
 * than taken from a directory entry, because what is being checked is
 * what a reader would see - and 12.4 records that the length in the
 * entry is written back at close, which is one more thing that could be
 * the wrong number.
 */
static int ini_len(const char *path)
{
    struct vfs_file *f = NULL;
    char scratch[512];
    int total = 0, n;

    if (vfs_open(path, &f) != 0 || !f) return -1;
    while ((n = vfs_read(f, scratch, sizeof scratch)) > 0) total += n;
    vfs_close(f);
    return total;
}

static int check_ini(char letter)
{
    static const char name[] = "W311INI.TMP";
    char path[32], buf[64];
    int bad = 0, i;

    path[0] = letter;
    path[1] = ':';
    path[2] = '\\';
    for (i = 0; name[i]; i++) path[3 + i] = name[i];
    path[3 + i] = 0;

    vfs_unlink(path);

    if (!profile_write(path, "Test", "one", "first"))  return 1;
    if (!profile_write(path, "Test", "two", "second")) return 1;

    if (profile_get(path, "Test", "one", "", buf, sizeof buf) != 5
        || buf[0] != 'f') { kprintf("ini: key one wrong\n"); bad = 1; }
    if (profile_get(path, "Test", "two", "", buf, sizeof buf) != 6
        || buf[0] != 's') { kprintf("ini: key two wrong\n"); bad = 1; }

    /*
     * Replaced, not repeated. A reader answers with the FIRST match, so
     * a duplicate key is invisible from this side - what says the old
     * one went is that the old VALUE is no longer what comes back.
     */
    if (!profile_write(path, "Test", "one", "third")) return 1;
    if (profile_get(path, "Test", "one", "", buf, sizeof buf) != 5
        || buf[0] != 't') { kprintf("ini: key one not replaced\n"); bad = 1; }

    /* A second section, with the first still readable after it. */
    if (!profile_write(path, "Other", "one", "elsewhere")) return 1;
    if (profile_get(path, "Other", "one", "", buf, sizeof buf) != 9
        || profile_get(path, "Test", "one", "", buf, sizeof buf) != 5) {
        kprintf("ini: sections collided\n");
        bad = 1;
    }

    /* And a null value forgets it, without taking its neighbour. */
    if (!profile_write(path, "Test", "one", NULL)) return 1;
    if (profile_get(path, "Test", "one", "gone", buf, sizeof buf) != 4) {
        kprintf("ini: key one not deleted\n");
        bad = 1;
    }
    if (profile_get(path, "Test", "two", "", buf, sizeof buf) != 6) {
        kprintf("ini: delete took a neighbour\n");
        bad = 1;
    }

    /*
     * **AND THE FILE'S LENGTH, WHICH IS THE CASE THAT WAS MISSING.**
     *
     * Every assertion above reads back through `profile_get`, and
     * `trim` strips a carriage return - so a writer that added one to
     * every line on every rewrite passed all four of them, on every
     * boot, while the file it wrote grew without bound. That is a check
     * and a kernel consistently wrong together for the fifth time in
     * this project, and what ends it here is not a second generated
     * table but the one number the reader cannot launder: how many
     * bytes are on the disk.
     *
     * 19 is arithmetic rather than an observation: `[Test]\r\n` is
     * eight and `one=first\r\n` is eleven. Ten rewrites of a value of
     * the same length must leave it at nineteen, and the padding bug
     * made it grow by two a time.
     */
    vfs_unlink(path);
    if (!profile_write(path, "Test", "one", "first")) return 1;
    {
        int first = ini_len(path), again, k;

        if (first != 19) {
            kprintf("ini: a section and a key are %d bytes, not 19\n",
                    first);
            bad = 1;
        }
        for (k = 0; k < 10; k++)
            if (!profile_write(path, "Test", "one", "first")) return 1;
        again = ini_len(path);
        if (again != first) {
            kprintf("ini: ten rewrites took %d bytes to %d\n", first, again);
            bad = 1;
        }
        if (profile_get(path, "Test", "one", "", buf, sizeof buf) != 5) {
            kprintf("ini: the key did not survive ten rewrites\n");
            bad = 1;
        }
    }

    /*
     * **AND A FILE TOO LARGE TO READ WHOLE IS LEFT ALONE.** The rewrite
     * puts back what was read, so a short read is a truncation of
     * somebody's file. It is not what happened to the WIN.INI 16.41
     * found - the old writer refuses rather than truncating at both of
     * the caps it has had - and it is what would happen to a real one,
     * which on a machine with programs installed runs to tens of
     * kilobytes. The refusal is what has to be checked, because the
     * damage is silent: the call that does it succeeds.
     */
    vfs_unlink(path);
    {
        struct vfs_file *f = NULL;
        static char big[1024];
        int n, was;

        for (n = 0; n < (int)sizeof big; n++) big[n] = 'x';
        if (vfs_create(path, &f) != 0 || !f) return 1;
        for (n = 0; n < 65536 / (int)sizeof big + 1; n++)
            vfs_write(f, big, sizeof big);
        vfs_close(f);

        was = ini_len(path);
        if (profile_write(path, "Test", "one", "first")) {
            kprintf("ini: an oversized file was rewritten\n");
            bad = 1;
        }
        if (ini_len(path) != was) {
            kprintf("ini: an oversized file changed from %d to %d\n",
                    was, ini_len(path));
            bad = 1;
        }
    }

    vfs_unlink(path);
    if (!bad) kprintf("ini: %c: write, replace, delete, length and the "
                      "oversized refusal OK\n", letter);
    return bad;
}

/*
 * **THE FOREIGN RULE**, December 2026: a volume of ours marked foreign
 * for the length of the check, since every test disk is ours. What a
 * person writes goes through; the Windows directory refuses, whatever
 * its case; the refusal says why; and a scratch file is not made there.
 */
static int check_foreign(char letter)
{
    struct vfs_mount *m = vfs_by_letter(letter);
    char a[24], b[24], c[24];
    struct vfs_file *f = NULL;
    const char *why;
    int score = 0, i;

    for (i = 0; i < 24; i++) a[i] = b[i] = c[i] = 0;
    a[0] = b[0] = c[0] = letter;
    a[1] = b[1] = c[1] = ':';
    {
        const char *x = "\\FOREIGN.TXT", *y = "\\MULLION\\FOREIGN.TMP",
                   *z = "\\win311";

        for (i = 0; x[i]; i++) a[2 + i] = x[i];
        for (i = 0; y[i]; i++) b[2 + i] = y[i];
        for (i = 0; z[i]; i++) c[2 + i] = z[i];
    }

    m->foreign = 1;
    if (vfs_writable(a) && vfs_create(a, &f) == 0 && f) {
        if (vfs_write(f, "x", 1) == 1) score |= 1;
        vfs_close(f);
        if (vfs_unlink(a) == 0) score |= 2;
    }
    f = NULL;
    if (!vfs_writable(b)) score |= 4;
    if (vfs_create(b, &f) != 0) score |= 8;
    else if (f) { vfs_close(f); vfs_unlink(b); }
    if (!vfs_writable(c)) score |= 16;
    why = vfs_why_read_only(b);
    if (why && why[0] == letter) score |= 32;
    if (!vfs_why_read_only(a)) score |= 64;
    m->foreign = 0;
    if (vfs_writable(b)) score |= 128;

    kprintf("vfs: %c: the foreign rule %s, %d of 255\n", letter,
            score == 255 ? "OK" : "WRONG", score);
    return score == 255 ? 0 : -1;
}

void vfs_selftest(void)
{
    int letter, foreign_done = 0;
    int volumes = 0, good = 0;
    int writable = 0, wrote = 0;

    for (letter = 'C'; letter <= 'Z'; letter++) {
        struct vfs_mount *m = vfs_by_letter((char)letter);
        struct vfs_dirent e;
        int i, ok = 1;

        if (!m) continue;
        volumes++;

        if (check_hello((char)letter) != 0)  ok = 0;
        if (check_big((char)letter) != 0)    ok = 0;
        if (check_subdir((char)letter) != 0) ok = 0;

        /*
         * And the write check, on our own disks only. A volume that is
         * mounted read-only is not a failure - NTFS is read-only on
         * purpose and FAT12 declines - so the only thing reported is
         * whether the volumes that said they could write actually did.
         */
        if (!m->read_only && label_is_ours(m)) {
            writable++;
            if (check_write((char)letter) != 0) ok = 0;
            else wrote++;
            if (check_ini((char)letter) != 0) ok = 0;
            if (!foreign_done++ && check_foreign((char)letter) != 0) ok = 0;
        }

        /* And the directory listing, including the long name, which is
           the only part Win16 could never have seen. */
        {
            char root[4];
            root[0] = (char)letter; root[1] = ':'; root[2] = '\\'; root[3] = 0;

            for (i = 0; vfs_readdir(root, i, &e) == 0; i++)
                kprintf("vfs:   %c:\\%s  %lu bytes  [%s]\n",
                        letter, e.name, (unsigned long)e.size,
                        e.long_name[0] ? e.long_name : e.name);
        }

        if (ok) {
            kprintf("vfs: %c: OK\n", letter);
            good++;
        } else {
            kprintf("vfs: %c: FAILED\n", letter);
        }
    }

    if (!volumes) {
        kprintf("vfs: no volumes to check\n");
        return;
    }

    if (writable)
        kprintf("vfs: wrote and verified %d of %d writable volumes\n",
                wrote, writable);
    else
        kprintf("vfs: no writable volume of ours to check writing on\n");

    if (good == volumes) kprintf("vfs: all %d volumes OK\n", good);
}
