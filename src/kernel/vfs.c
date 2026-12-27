/*
 * vfs.c - mount table, path parsing, and the open file table.
 *
 * Deliberately thin. Everything that knows about a filesystem lives in a
 * driver behind vfs_ops, and everything that knows about Win16 lives
 * above in dosfs.c. What is left is the part both need and neither should
 * own: which volume a path names, and what an open file is.
 */

#include "vfs.h"
#include "blk.h"
#include "profile.h"
#include "serial.h"
#include "kalloc.h"

static struct vfs_mount g_mounts[VFS_MAX_MOUNTS];
static struct vfs_file  g_files[VFS_MAX_FILES];

/* ------------------------------------------------------------------ */

static char up(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

void vfs_init(void)
{
    int i;

    for (i = 0; i < VFS_MAX_MOUNTS; i++) g_mounts[i].in_use = 0;
    for (i = 0; i < VFS_MAX_FILES; i++)  g_files[i].in_use = 0;

    vfs_mount_all();
}

struct vfs_mount *vfs_by_letter(char letter)
{
    int i;

    letter = up(letter);
    for (i = 0; i < VFS_MAX_MOUNTS; i++)
        if (g_mounts[i].in_use && g_mounts[i].letter == letter)
            return &g_mounts[i];
    return NULL;
}

/*
 * A whole file into the kernel heap, or NULL. The caller frees it with
 * kfree. Written once here because the loader, the library loader,
 * ExtractIcon and VER each wanted it and three of them had their own.
 */
uint8_t *vfs_read_all(const char *path, uint32_t max, uint32_t *size, int low)
{
    struct vfs_file *f = NULL;
    uint8_t *buf;
    uint32_t want, got = 0;
    int n;

    if (vfs_open(path, &f) != 0 || !f) return NULL;
    want = f->size;
    if (!want || want > max) { vfs_close(f); return NULL; }
    buf = (uint8_t *)(low ? kalloc_low(want) : kalloc(want));
    if (!buf) { vfs_close(f); return NULL; }
    while (got < want && (n = vfs_read(f, buf + got, want - got)) > 0)
        got += (uint32_t)n;
    vfs_close(f);
    if (got != want) { kfree(buf); return NULL; }
    *size = got;
    return buf;
}

int vfs_space(char letter, uint32_t *cluster_bytes, uint32_t *total,
              uint32_t *avail)
{
    struct vfs_mount *m = vfs_by_letter(letter);

    if (!m || !m->ops->space) return -1;
    return m->ops->space(m, cluster_bytes, total, avail);
}

/*
 * Offer every partition to every driver. A driver claims a volume by
 * recognising it, which is the only honest test: a partition type byte is
 * a hint that installers get wrong, and GPT does not have one at all in
 * any useful sense.
 */
/* Without regard to case: exFAT keeps a label as it was typed, and a
 * stick named "Mullion" in Explorer is as much ours as one in capitals. */
static int prefix_is(const char *s, const char *p)
{
    for (; *p; s++, p++) {
        char c = *s;

        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if (c != *p) return 0;
    }
    return 1;
}

int vfs_label_is_ours(const char *label)
{
    return prefix_is(label, "MULLION") || prefix_is(label, "WIN311");
}

static int label_is_ours(const struct vfs_mount *m)
{
    return vfs_label_is_ours(m->label);
}

/*
 * **THE SYSTEM'S OWN FILES STAY OFF A FOREIGN VOLUME.** Everything the
 * system writes for itself - the INI files, the registry, the password
 * list, the help and applets an update copies - is in the Windows
 * directory, \MULLION or \WIN311, and the boot logs and the slots are
 * found by label. So on a volume that is not ours that directory
 * refuses, which is the whole of the protection, and on a machine with
 * no volume of ours C:\MULLION names a place nothing will be written.
 * REST is the path after the drive letter and colon.
 */
static int sys_dir_name(const char *rest)
{
    static const char *const names[] = { "MULLION", "WIN311" };
    int n;

    while (*rest == '\\' || *rest == '/') rest++;
    for (n = 0; n < 2; n++) {
        const char *p = names[n], *s = rest;

        while (*p) {
            char c = *s++;

            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            if (c != *p) break;
            p++;
        }
        if (!*p && (*s == 0 || *s == '\\' || *s == '/')) return 1;
    }
    return 0;
}

static int system_refuses(const struct vfs_mount *m, const char *rest)
{
    if (!m->foreign || !sys_dir_name(rest)) return 0;
    kprintf("vfs: %c: is not one of Mullion's disks, so the system keeps "
            "its own files off it\n", m->letter);
    return 1;
}

/* This boot's own system and C: volumes, by label; see vfs.h. */
static char g_sys_label[12]  = "MULLIONSYS";
static char g_home_label[12] = "MULLIONLOG";

static void set_label(char *dst, const char *src)
{
    int i;

    for (i = 0; src[i] && src[i] != ' '; i++)
        if (i >= 11) return;                    /* not a FAT label */
    if (!i) return;
    for (i = 0; src[i] && src[i] != ' '; i++) dst[i] = src[i];
    dst[i] = 0;
}

void vfs_set_boot_labels(const char *sys, const char *home)
{
    if (sys) set_label(g_sys_label, sys);
    if (home) set_label(g_home_label, home);
}

const char *vfs_sys_label(void)  { return g_sys_label; }
const char *vfs_home_label(void) { return g_home_label; }

static int label_is(const struct vfs_mount *m, const char *want)
{
    int i;

    for (i = 0; want[i]; i++) if (m->label[i] != want[i]) return 0;
    return m->label[i] == 0;
}

/* The Windows directory's name, and the whole path; see vfs.h. */
static const char *g_sysname = "MULLION";
static char g_sysdir[12] = "C:\\MULLION";

const char *vfs_system_dir(void) { return g_sysdir; }

static void set_sysdir(const char *name)
{
    int i;

    g_sysname = name;
    g_sysdir[0] = 'C'; g_sysdir[1] = ':'; g_sysdir[2] = '\\';
    for (i = 0; name[i] && i < 8; i++) g_sysdir[3 + i] = name[i];
    g_sysdir[3 + i] = 0;
}

/*
 * **THE VOLUME HOLDING THE WINDOWS DIRECTORY IS C:**, which is what C:
 * meant on the machines 3.x ran on - the drive it was installed on - and
 * what every `C:\WIN311` in this kernel assumed from 16.19, and every
 * `C:\MULLION` has since milestone 22.
 *
 * Letters went in the order the disks were found, which made that true
 * under QEMU and false on the first real machine: the notebook's own
 * system partition was C:, its Windows volume D:, and the stick it booted
 * from F: - so there was no Windows directory anywhere a program looked,
 * nothing could save a setting, and Sound Recorder had nothing to play.
 * The stick carries the directory now, and whichever writable volume of
 * ours holds it moves to the front; the others keep their order behind it.
 *
 * Ours means the label, the same test the write gate makes - so a
 * stranger's disk that happens to have a WIN311 directory never becomes
 * C:. Under QEMU the first test volume already is the one, and nothing
 * moves.
 */
/*
 * **AND ITS NAME WAS WIN311 UNTIL MILESTONE 22**, so a volume of ours made
 * before then holds `\WIN311` with whatever was installed into it. A
 * volume holding `\MULLION` wins; failing that, one holding `\WIN311` -
 * and then that is the Windows directory, so its WIN.INI, its MSAPPS and
 * its settings are still the ones read. Nothing renames it.
 */
static int holds(const struct vfs_mount *m, const char *name)
{
    struct vfs_dirent d;
    char path[16];
    int i;

    path[0] = m->letter; path[1] = ':'; path[2] = '\\';
    for (i = 0; name[i]; i++) path[3 + i] = name[i];
    path[3 + i] = 0;
    return vfs_stat(path, &d) == 0 && (d.attr & VFS_ATTR_DIRECTORY);
}

/*
 * **THIS BOOT'S OWN C: FIRST**, milestone 25: the volume labelled as the
 * command line's `home=` says - MULLIONLOG on a stick, MULLION on an
 * installed disk - when one holds the directory, and only then the
 * lowest-lettered of ours. The internal disk is lettered before a USB
 * stick, so without this a stick booted on a machine Mullion is installed
 * on would take the disk's C:, settings and all.
 */
static int find_system(const char *name)
{
    int i, sys = -1, own = 0;

    for (i = 0; i < VFS_MAX_MOUNTS; i++) {
        struct vfs_mount *m = &g_mounts[i];
        int mine;

        if (!m->in_use || m->read_only || !label_is_ours(m)) continue;
        if (!holds(m, name)) continue;
        mine = label_is(m, g_home_label);
        if (sys < 0 || (mine && !own)
            || (mine == own && m->letter < g_mounts[sys].letter)) {
            sys = i;
            own = mine;
        }
    }
    return sys;
}

static void system_first(void)
{
    char was;
    int i, sys;

    set_sysdir("MULLION");
    if ((sys = find_system("MULLION")) < 0 &&
        (sys = find_system("WIN311")) >= 0)
        set_sysdir("WIN311");

    if (sys < 0) {
        kprintf("vfs: no volume of ours holds \\MULLION, so there is no "
                "system directory\n");
        return;
    }
    if (g_sysname[0] == 'W')
        kprintf("vfs: %s holds \\WIN311 and no \\MULLION, so that is the "
                "system directory\n", g_mounts[sys].label);
    if (g_mounts[sys].letter == 'C') return;

    was = g_mounts[sys].letter;
    for (i = 0; i < VFS_MAX_MOUNTS; i++)
        if (g_mounts[i].in_use && g_mounts[i].letter < was)
            g_mounts[i].letter++;
    g_mounts[sys].letter = 'C';

    kprintf("vfs: %s holds \\%s, so it is C: rather than %c:\n",
            g_mounts[sys].label, g_sysname, was);
    for (i = 0; i < VFS_MAX_MOUNTS; i++)
        if (g_mounts[i].in_use)
            kprintf("vfs:   %c: %s on %s\n", g_mounts[i].letter,
                    g_mounts[i].label[0] ? g_mounts[i].label : "(no label)",
                    g_mounts[i].dev->name);
}

int vfs_mount_all(void)
{
    /*
     * FAT first, because it is cheaper to reject: NTFS costs a boot
     * sector read and a signature test either way, but a FAT volume
     * answers on the first driver rather than the second.
     */
    static const struct vfs_ops *const drivers[] = { &g_fat_ops, &g_ntfs_ops,
                                                     &g_exfat_ops };
    const int ndrivers = (int)(sizeof(drivers) / sizeof(drivers[0]));

    char letter = 'C';
    int  n = blk_count();
    int  i, d, mounted = 0;

    for (i = 0; i < n; i++) {
        struct blk_dev *dev = blk_at(i);

        /* Whole disks are not volumes. A filesystem written straight to
           an unpartitioned disk exists, but it is not what anything here
           is going to meet. */
        if (!dev || !dev->parent) continue;

        for (d = 0; d < ndrivers; d++) {
            struct vfs_mount *m = NULL;
            int slot;

            for (slot = 0; slot < VFS_MAX_MOUNTS; slot++)
                if (!g_mounts[slot].in_use) { m = &g_mounts[slot]; break; }
            if (!m) {
                kprintf("vfs: mount table full\n");
                return mounted;
            }

            m->in_use   = 1;
            m->letter   = letter;
            m->dev      = dev;
            m->ops      = drivers[d];
            m->priv     = NULL;
            m->label[0] = 0;
            m->kind     = VFS_KIND_FIXED;

            /* Read-only until a driver says otherwise. That is the safe
               direction to be wrong in: a volume wrongly believed
               read-only refuses a write, where one wrongly believed
               writable loses somebody's data. */
            m->read_only = 1;
            m->foreign   = 0;

            if (drivers[d]->mount(m) == 0) {
                kprintf("vfs: %c: is %s on %s, %s\n",
                        m->letter, m->label[0] ? m->label : "(no label)",
                        dev->name, m->read_only ? "read-only"
                        : m->foreign ? "read-write for you, not the system"
                        : "read-write");
                letter++;
                mounted++;
                break;
            }

            m->in_use = 0;
        }
    }

    if (!mounted) kprintf("vfs: nothing mounted\n");
    else system_first();
    return mounted;
}

/* ------------------------------------------------------------------ */

int vfs_mount_dev(struct blk_dev *dev, char letter, int kind,
                  const struct vfs_ops *const *ops, int nops)
{
    int slot, d;

    if (!dev || vfs_by_letter(letter)) return -1;
    for (d = 0; d < nops; d++) {
        struct vfs_mount *m = NULL;

        for (slot = 0; slot < VFS_MAX_MOUNTS; slot++)
            if (!g_mounts[slot].in_use) { m = &g_mounts[slot]; break; }
        if (!m) {
            kprintf("vfs: mount table full\n");
            return -1;
        }
        m->in_use    = 1;
        m->letter    = letter;
        m->dev       = dev;
        m->ops       = ops[d];
        m->priv      = NULL;
        m->label[0]  = 0;
        m->read_only = 1;
        m->foreign   = 0;
        m->kind      = kind;
        if (ops[d]->mount(m) == 0) {
            kprintf("vfs: %c: is %s on %s, %s\n", m->letter,
                    m->label[0] ? m->label : "(no label)", dev->name,
                    m->read_only ? "read-only"
                    : m->foreign ? "read-write for you, not the system"
                    : "read-write");
            return 0;
        }
        m->in_use = 0;
    }
    return -1;
}

int vfs_mount_net(char letter, const struct vfs_ops *ops, void *priv,
                  const char *label, int writable)
{
    struct vfs_mount *m = NULL;
    int slot, i;

    if (vfs_by_letter(letter)) return -1;
    for (slot = 0; slot < VFS_MAX_MOUNTS; slot++)
        if (!g_mounts[slot].in_use) { m = &g_mounts[slot]; break; }
    if (!m) {
        kprintf("vfs: mount table full\n");
        return -1;
    }
    m->in_use    = 1;
    m->letter    = letter;
    m->dev       = NULL;
    m->ops       = ops;
    m->priv      = priv;
    for (i = 0; label[i] && i < (int)sizeof m->label - 1; i++)
        m->label[i] = label[i];
    m->label[i]  = 0;
    m->read_only = !writable || !ops->write;
    m->foreign   = 1;
    m->kind      = VFS_KIND_NET;
    kprintf("vfs: %c: is the network share %s, %s\n", m->letter, m->label,
            m->read_only ? "read-only" : "read-write for you, not the system");
    return 0;
}

char vfs_free_letter(void)
{
    char c;

    for (c = 'D'; c <= 'Z'; c++)
        if (!vfs_by_letter(c)) return c;
    return 0;
}

int vfs_unmount(char letter)
{
    struct vfs_mount *m = vfs_by_letter(letter);
    int i;

    if (!m) return -1;
    for (i = 0; i < VFS_MAX_FILES; i++)
        if (g_files[i].in_use && g_files[i].mount == m) return -2;
    if (m->ops->unmount) m->ops->unmount(m);
    kprintf("vfs: %c: taken away\n", m->letter);
    m->in_use = 0;
    m->dev = NULL;
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * Split "C:\DIR\FILE.EXT" into a volume and the rest. A path with no
 * drive letter goes to C:, which is what DOS did with no current-drive
 * concept to consult - and there is no current drive here on purpose,
 * because it is process state and there are no processes.
 */
static struct vfs_mount *split_path(const char *path, const char **rest)
{
    struct vfs_mount *m;

    if (!path) return NULL;

    if (path[0] && path[1] == ':') {
        m = vfs_by_letter(path[0]);
        path += 2;
    } else {
        m = vfs_by_letter('C');
    }

    while (*path == '\\' || *path == '/') path++;
    *rest = path;
    return m;
}

int vfs_stat(const char *path, struct vfs_dirent *out)
{
    const char *rest;
    struct vfs_mount *m = split_path(path, &rest);

    profile_vfs_touch(path, 0);

    if (!m || !out) return -1;
    return m->ops->lookup(m, rest, out);
}

int vfs_readdir(const char *path, int index, struct vfs_dirent *out)
{
    const char *rest;
    struct vfs_mount *m = split_path(path, &rest);

    if (index == 0) profile_vfs_touch(path, 1);
    if (!m || !out) return -1;
    return m->ops->readdir(m, rest, index, out);
}

/* The one place a handle is built, so that opening and creating cannot
   disagree about what an open file is. */
static int file_alloc(struct vfs_mount *m, const struct vfs_dirent *e,
                      int writable, struct vfs_file **out)
{
    int i;

    for (i = 0; i < VFS_MAX_FILES; i++) {
        if (g_files[i].in_use) continue;

        g_files[i].in_use    = 1;
        g_files[i].mount     = m;
        g_files[i].first     = e->first;
        g_files[i].size      = e->size;
        g_files[i].pos       = 0;
        g_files[i].cur_cluster = 0;
        g_files[i].cur_index   = 0;
        g_files[i].stamp     = 0;
        g_files[i].mtime     = e->mtime;
        g_files[i].writable  = writable;
        g_files[i].dirty     = 0;
        g_files[i].meta_lba  = e->meta_lba;
        g_files[i].meta_slot = e->meta_slot;
        g_files[i].drv       = NULL;
        *out = &g_files[i];
        return 0;
    }

    kprintf("vfs: %d files already open\n", VFS_MAX_FILES);
    return -1;
}

static int open_ex(const char *path, int writable, struct vfs_file **out)
{
    const char *rest;
    struct vfs_mount *m = split_path(path, &rest);
    struct vfs_dirent e;

    profile_vfs_touch(path, 0);

    if (!m || !out) return -1;

    if (writable && (m->read_only || !m->ops->write
                     || system_refuses(m, rest))) {
        if (m->read_only) kprintf("vfs: %c: is read-only\n", m->letter);
        return -1;
    }

    if (m->ops->lookup(m, rest, &e) != 0) return -1;

    /* Opening a directory is not an error worth inventing a handle for:
       readdir is how you look inside one. */
    if (e.attr & VFS_ATTR_DIRECTORY) return -1;

    if (file_alloc(m, &e, writable, out) != 0) return -1;
    if (m->ops->open && m->ops->open(*out, rest) != 0) {
        (*out)->in_use = 0;
        return -1;
    }
    return 0;
}

int vfs_open(const char *path, struct vfs_file **out)
{
    return open_ex(path, 0, out);
}

int vfs_open_rw(const char *path, struct vfs_file **out)
{
    return open_ex(path, 1, out);
}

int vfs_writable(const char *path)
{
    const char *rest;
    struct vfs_mount *m = split_path(path, &rest);

    return m && !m->read_only && m->ops->write && !system_refuses(m, rest)
           ? 1 : 0;
}

const char *vfs_why_read_only(const char *path)
{
    static char why[96];
    const char *rest, *what;
    struct vfs_mount *m = split_path(path, &rest);
    char d[3];
    int i = 0, k;

    if (!m) return "There is no such drive.";
    if (!m->read_only && m->ops->write && !(m->foreign && sys_dir_name(rest)))
        return NULL;

    if (m->kind == VFS_KIND_NET && m->read_only)
        what = " is a network share that lets you only read it.";
    else if (m->foreign)
        what = " is not one of Mullion's disks, so the system keeps its own "
               "files off it.";
    else if (!blk_can_write(m->dev))
        what = " cannot be written to: the disk itself refuses.";
    else if (m->kind == VFS_KIND_CDROM || m->ops == &g_iso_ops)
        what = " is a CD, which is only read.";
    else if (m->ops == &g_ntfs_ops)
        what = " is NTFS, which Mullion can only read.";
    else if (m->ops == &g_fat_ops)
        what = " is a FAT12 disk, which Mullion can only read.";
    else if (m->ops == &g_exfat_ops)
        what = " is exFAT with two FATs, which Mullion can only read.";
    else
        what = " is read-only.";

    d[0] = m->letter; d[1] = ':'; d[2] = 0;
    for (k = 0; d[k] && i < (int)sizeof why - 1; k++) why[i++] = d[k];
    for (k = 0; what[k] && i < (int)sizeof why - 1; k++) why[i++] = what[k];
    why[i] = 0;
    return why;
}

/*
 * With the attributes a DOS create named: hidden, system and read-only
 * as well as archive. A hidden file is one a directory search without
 * the hidden bit does not find - which is what Word 6's owner file,
 * ~$RESENT.DOT beside the template it guards, relies on to stay out of
 * its own scan of the STARTUP directory.
 */
int vfs_create_attr(const char *path, uint8_t attr, struct vfs_file **out)
{
    const char *rest;
    struct vfs_mount *m = split_path(path, &rest);
    struct vfs_dirent e;

    profile_vfs_touch(path, 0);
    if (!m || !out) return -1;
    if (m->read_only || !m->ops->create || system_refuses(m, rest)) {
        if (m->read_only) kprintf("vfs: %c: is read-only\n", m->letter);
        return -1;
    }

    if (m->ops->create(m, rest, (uint8_t)(VFS_ATTR_ARCHIVE | attr), &e) != 0)
        return -1;

    if (file_alloc(m, &e, 1, out) != 0) return -1;
    if (m->ops->open && m->ops->open(*out, rest) != 0) {
        (*out)->in_use = 0;
        return -1;
    }
    return 0;
}

int vfs_create(const char *path, struct vfs_file **out)
{
    return vfs_create_attr(path, 0, out);
}

int vfs_mkdir(const char *path)
{
    const char *rest;
    struct vfs_mount *m = split_path(path, &rest);
    struct vfs_dirent e;

    if (!m) return -1;
    if (m->read_only || !m->ops->create || system_refuses(m, rest)) {
        if (m->read_only) kprintf("vfs: %c: is read-only\n", m->letter);
        return -1;
    }

    return m->ops->create(m, rest, VFS_ATTR_DIRECTORY, &e);
}

int vfs_unlink(const char *path)
{
    const char *rest;
    struct vfs_mount *m = split_path(path, &rest);

    profile_vfs_touch(path, 0);
    if (!m) return -1;
    if (m->read_only || !m->ops->unlink || system_refuses(m, rest)) {
        if (m->read_only) kprintf("vfs: %c: is read-only\n", m->letter);
        return -1;
    }

    return m->ops->unlink(m, rest);
}

/*
 * **RENAMING, WHICH DOS HAD AND THIS DID NOT UNTIL 17.9.** Recorder saves
 * a macro file by writing a temporary one beside it, deleting the old
 * and renaming the new over it - INT 21h AH=41h and AH=56h - so without
 * this its Save could not finish. One volume only: a rename across two
 * drive letters is a copy, which DOS refused too, with "not same
 * device".
 */
int vfs_rename(const char *from, const char *to)
{
    const char *rf, *rt;
    struct vfs_mount *mf = split_path(from, &rf);
    struct vfs_mount *mt = split_path(to, &rt);

    profile_vfs_touch(from, 0);
    profile_vfs_touch(to, 0);
    if (!mf || !mt) return -1;
    if (mf != mt) return -2;
    if (mf->read_only || !mf->ops->rename || system_refuses(mf, rf)
        || system_refuses(mf, rt)) {
        kprintf("vfs: %c: is read-only\n", mf->letter);
        return -1;
    }
    return mf->ops->rename(mf, rf, rt);
}

int vfs_setattr(const char *path, uint8_t attr)
{
    const char *rest;
    struct vfs_mount *m = split_path(path, &rest);

    profile_vfs_touch(path, 0);
    if (!m || m->read_only || !m->ops->setattr || system_refuses(m, rest))
        return -1;
    return m->ops->setattr(m, rest, attr);
}

int vfs_truncate(struct vfs_file *f)
{
    if (!f || !f->in_use || !f->writable) return -1;
    if (!f->mount->ops->truncate) return -1;
    return f->mount->ops->truncate(f);
}

int vfs_write(struct vfs_file *f, const void *buf, uint32_t len)
{
    if (!f || !f->in_use || !buf) return -1;
    if (!f->writable) {
        kprintf("vfs: write to a handle that was not opened for it\n");
        return -1;
    }
    if (!len) return 0;
    if (!f->mount->ops->write) return -1;

    return f->mount->ops->write(f, buf, len);
}

int vfs_read(struct vfs_file *f, void *buf, uint32_t len)
{
    if (!f || !f->in_use || !buf) return -1;
    if (f->pos >= f->size) return 0;

    if (len > f->size - f->pos) len = f->size - f->pos;
    if (!len) return 0;

    return f->mount->ops->read(f, buf, len);
}

/*
 * A position is 64 bits since 21, an image file being allowed past 4 GB,
 * and this is the seek that can reach one. vfs_seek is the 32-bit door
 * DOS and Win16 have always had, and goes through it.
 */
int64_t vfs_seek64(struct vfs_file *f, int64_t off, int whence)
{
    int64_t at;

    if (!f || !f->in_use) return -1;

    switch (whence) {
    case VFS_SEEK_SET: at = off; break;
    case VFS_SEEK_CUR: at = (int64_t)f->pos + off; break;
    case VFS_SEEK_END: at = (int64_t)f->size + off; break;
    default: return -1;
    }

    /*
     * Seeking past the end is legal and produces no data; seeking before
     * the start is not. DOS agreed on both.
     *
     * A file open for writing is the exception: seeking past the end and
     * writing there is how a sparse file was made, and clamping would
     * silently put the bytes somewhere else. The clamp stays for a
     * read-only handle, where there is nothing past the end to reach.
     */
    if (at < 0) return -1;
    if (at > (int64_t)f->size && !f->writable) at = f->size;

    f->pos = (uint64_t)at;
    return (int64_t)f->pos;
}

int vfs_seek(struct vfs_file *f, int32_t off, int whence)
{
    int64_t r = vfs_seek64(f, off, whence);

    return r < 0 ? -1 : (int)r;
}

/*
 * Closing is what makes a written file real: the data went to the disk
 * as it was written, but the new length lives in a directory entry that
 * nothing has updated yet. Doing it here rather than asking every caller
 * to remember is the difference between a file that is the right size
 * and one that reads back as zero bytes.
 */
/* What close does before letting go, without letting go: DOS's Commit
   File, which a program asks so that a crash after it loses nothing. */
int vfs_commit(struct vfs_file *f)
{
    if (!f || !f->in_use) return -1;
    if (f->dirty && f->mount->ops->flush)
        return f->mount->ops->flush(f) < 0 ? -1 : 0;
    return 0;
}

/*
 * **A COPY KEEPS THE DATE OF WHAT IT COPIED**, which 3.1's File Manager
 * did and ours could not: the write time is the driver's to set at the
 * flush, and it set the clock's. The stamp is applied when the file is
 * flushed or closed, which is when the driver writes the entry anyway;
 * a driver that cannot keep one ignores it.
 */
int vfs_set_mtime(struct vfs_file *f, int64_t t)
{
    if (!f || !f->in_use || !f->writable) return -1;
    f->stamp = t;
    f->dirty = 1;
    return 0;
}

void vfs_close(struct vfs_file *f)
{
    if (!f || !f->in_use) return;

    if (f->dirty && f->mount->ops->flush)
        f->mount->ops->flush(f);
    if (f->mount->ops->release)
        f->mount->ops->release(f);

    f->in_use = 0;
}

/* ------------------------------------------------------------------ */
/* The 8.3 wildcard rule                                               */
/* ------------------------------------------------------------------ */

/*
 * **A DOS WILDCARD IS NOT A GLOB.** `*` runs to the end of its FIELD -
 * the name or the extension - rather than to the end of the string, and
 * the two fields are matched separately. That is why `*.TXT` matches
 * `README.TXT` and why `A*B.TXT` matches nothing that `A*.TXT` does not:
 * the star swallows the rest of the field and the `B` never gets a
 * chance.
 *
 * Matching the two fields separately is therefore the rule and not an
 * optimisation. A single-string glob gets `*.*` right and `*.TXT` wrong
 * on a name with two dots in it.
 *
 * It lives here rather than in the file dialog that first needed it
 * because it has two callers now - GetOpenFileName and DlgDirList, which
 * is the same listing offered to a program that means to draw its own -
 * and a second copy of a matching rule is a second answer to one
 * question.
 */
static char dos_upper(char c)
{
    return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
}

static void split83(const char *name, char *base, char *ext)
{
    int i = 0, j = 0;

    while (name[i] && name[i] != '.' && j < 8)
        base[j++] = dos_upper(name[i++]);
    base[j] = 0;
    while (name[i] && name[i] != '.') i++;
    if (name[i] == '.') i++;

    j = 0;
    while (name[i] && j < 3) ext[j++] = dos_upper(name[i++]);
    ext[j] = 0;
}

static int match_field(const char *pat, const char *s)
{
    int i = 0, j = 0;

    for (;;) {
        if (!pat[i]) return !s[j];
        if (pat[i] == '*') return 1;            /* to the end of the field */
        if (!s[j]) {
            /* A pattern longer than the name still matches if the rest
               is nothing but question marks, which is what DOS did. */
            while (pat[i] == '?') i++;
            return !pat[i];
        }
        if (pat[i] != '?' && pat[i] != s[j]) return 0;
        i++; j++;
    }
}

int vfs_match_dos(const char *pattern, const char *name)
{
    char pb[16], pe[16], nb[16], ne[16];

    if (!pattern || !name) return 0;
    split83(pattern, pb, pe);
    split83(name, nb, ne);
    return match_field(pb, nb) && match_field(pe, ne);
}

static int g_foreign_writes;

void vfs_set_foreign_writes(int on) { g_foreign_writes = on; }
int  vfs_foreign_writes(void)       { return g_foreign_writes; }

/* ------------------------------------------------------------------ */

static char free_letter(void)
{
    char c;

    for (c = 'C'; c <= 'Z'; c++) if (!vfs_by_letter(c)) return c;
    return 0;
}

int vfs_mount_disk(struct blk_dev *disk)
{
    static const struct vfs_ops *const drivers[] = { &g_fat_ops, &g_ntfs_ops,
                                                     &g_exfat_ops };
    int i, j, n = 0;

    for (i = 0; i < blk_count(); i++) {
        struct blk_dev *p = blk_at(i);
        char letter;
        int had = 0;

        if (!p || !p->in_use || p->parent != disk) continue;
        for (j = 0; j < VFS_MAX_MOUNTS; j++)
            if (g_mounts[j].in_use && g_mounts[j].dev == p) had = 1;
        if (had || !(letter = free_letter())) continue;
        if (vfs_mount_dev(p, letter, VFS_KIND_FIXED, drivers, 3) == 0) n++;
    }
    return n;
}

int vfs_unmount_disk(struct blk_dev *disk)
{
    int j, left = 0;

    for (j = 0; j < VFS_MAX_MOUNTS; j++) {
        struct vfs_mount *m = &g_mounts[j];

        if (!m->in_use || !m->dev || (m->dev != disk && m->dev->parent != disk))
            continue;
        if (vfs_unmount(m->letter) != 0) left++;
    }
    return left;
}
