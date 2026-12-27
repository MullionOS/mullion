#ifndef VFS_H
#define VFS_H

#include "types.h"
#include "blk.h"

/*
 * One internal filesystem interface, with every driver behind it.
 *
 * The Win16 file API is a CONSUMER of this, not the interface itself.
 * That distinction is the whole design: Win16 code can only express 8.3
 * names and drive letters, and if that were the interface then a
 * filesystem which knows about long names would have nowhere to put them
 * and our own File Manager could never show one.
 *
 * Volumes are named by drive letter because that is what a Win16 path
 * carries and what File Manager will draw. A: and B: are floppies by
 * convention and are left alone; the first hard disk volume is C:.
 */

#define VFS_MAX_MOUNTS   16
#define VFS_MAX_FILES    128     /* several programs at once, each with a dozen */
#define VFS_MAX_PATH     128
#define VFS_NAME_LEN     13     /* 8.3 plus dot plus terminator */
#define VFS_LONG_LEN     64

#define VFS_ATTR_READONLY  0x01
#define VFS_ATTR_HIDDEN    0x02
#define VFS_ATTR_SYSTEM    0x04
#define VFS_ATTR_VOLUME    0x08
#define VFS_ATTR_DIRECTORY 0x10
#define VFS_ATTR_ARCHIVE   0x20

struct vfs_mount;

/*
 * What a directory entry looks like to everything above the driver. The
 * short name is what Win16 gets; the long name is for our own use, and
 * is a copy of the short one when the filesystem has nothing longer.
 */
struct vfs_dirent {
    char     name[VFS_NAME_LEN];
    char     long_name[VFS_LONG_LEN];
    uint8_t  attr;
    uint64_t size;          /* 64 bits since 21: an image may be larger
                               than 4 GB, on a volume that can hold one */
    uint32_t first;         /* the driver's own handle on the contents */

    /*
     * When it was last written, in seconds since 1970 - the form
     * `rtc_unix_time` uses, rather than whatever the filesystem stores,
     * because a sort by date is then one subtract. Unlike `first` and
     * `meta_lba` below, this is a NEUTRAL field and means the same thing
     * above every driver.
     *
     * **Zero means the driver does not know**, which is a real answer
     * rather than a placeholder: FAT writes a zero date when the clock
     * could not be read, and an NTFS root directory has no $FILE_NAME to
     * read one out of. A caller showing a date has to cope with having
     * none, and File Manager leaves the column blank for one.
     */
    int64_t  mtime;

    /*
     * Where this entry physically lives, so that a write can put a new
     * size back into it. Driver-defined and meaningless above the
     * driver: FAT uses the directory sector and the slot within it.
     * Zero means "no entry", which is what the root directory is.
     */
    uint32_t meta_lba;
    uint16_t meta_slot;
};

struct vfs_file {
    int               in_use;
    struct vfs_mount *mount;
    uint32_t          first;    /* first cluster, or whatever the driver uses */
    uint64_t          size;     /* both 64 bits since 21 - see vfs_dirent */
    uint64_t          pos;

    int               writable;
    int               dirty;    /* size or first changed since it was opened */
    uint32_t          meta_lba;
    uint16_t          meta_slot;

    /*
     * Where the driver last was in the file's own chain: the cluster and
     * its index from the start, so that the next read near the same place
     * starts there rather than at the first cluster. Zero is "nowhere";
     * a driver that writes clears it. See fat.c, and 18.3, which is what
     * made the walk from the start too slow to keep.
     */
    uint32_t          cur_cluster;
    uint32_t          cur_index;

    /* A write time to put on the file when it is closed, in seconds since
       1970, rather than the clock's: what a copy keeps, and DOS's
       AX=5701h. Zero is "now". See vfs_set_mtime. */
    int64_t           stamp;

    /* The write time the entry had when it was opened, zero unknown. */
    int64_t           mtime;

    /* The driver's own state for an open file, where `first` cannot
       name it: a network share's file handle, milestone 42. Set by the
       driver's open and given back by its release. */
    void             *drv;
};

struct vfs_ops {
    /* Claim the volume, or return non-zero to decline it. */
    int (*mount)(struct vfs_mount *m);

    /* Resolve a path to a directory entry. */
    int (*lookup)(struct vfs_mount *m, const char *path,
                  struct vfs_dirent *out);

    /* The index-th entry of a directory, or non-zero when there are no
       more. Enumeration by index rather than by cursor, because a cursor
       would need allocating and nothing here needs to be fast. */
    int (*readdir)(struct vfs_mount *m, const char *path, int index,
                   struct vfs_dirent *out);

    /* Read from an open file at its current position. Returns bytes
       read, which may be short at end of file, or negative on error. */
    int (*read)(struct vfs_file *f, void *buf, uint32_t len);

    /*
     * Writing. A driver that leaves these null is read-only, and that is
     * structural rather than a flag: there is no path to enable, so a
     * read-only filesystem cannot be written by accident. NTFS leaves
     * them null on purpose and should keep doing so until somebody
     * decides to implement the log file.
     */

    /* Write at the current position, extending the file where it runs
       off the end. Returns bytes written, or negative on error. */
    int (*write)(struct vfs_file *f, const void *buf, uint32_t len);

    /*
     * Create an entry, or truncate the one already there. A directory
     * is the same call with VFS_ATTR_DIRECTORY, because the difference
     * on disk is one attribute byte and two entries inside.
     */
    int (*create)(struct vfs_mount *m, const char *path, uint8_t attr,
                  struct vfs_dirent *out);

    /* Remove a file, or an empty directory. */
    int (*unlink)(struct vfs_mount *m, const char *path);

    /* Put a file's metadata back where it came from, and push the
       device's cache. Called by vfs_close, so nothing has to remember. */
    int (*flush)(struct vfs_file *f);

    /* Give a file a new name on the same volume, or refuse; null is a
       volume that cannot. A FILE, not a directory - 17.9. */
    int (*rename)(struct vfs_mount *m, const char *from, const char *to);

    /* How big a cluster is, how many there are and how many are free,
       or non-zero when the driver cannot say; null is the same refusal.
       What INT 21h AH=36h answers, which an installer asks before it
       unpacks anything - Office 4.2's SETUP.EXE refused without it. */
    int (*space)(struct vfs_mount *m, uint32_t *cluster_bytes,
                 uint32_t *total, uint32_t *avail);

    /* End an open file at its current position, giving back what lay
       past it; null is a volume that cannot. DOS's write of zero bytes,
       which Word 6 does to its scratch file. */
    int (*truncate)(struct vfs_file *f);

    /* Set a file's read-only, hidden, system and archive bits; null is
       a volume that cannot. DOS's AH=43h AL=01h, with which Word 6 hides
       the owner file it keeps beside an open template. */
    int (*setattr)(struct vfs_mount *m, const char *path, uint8_t attr);

    /* Give back what mount took, when a volume goes - a disk image taken
       out. Null is a driver with nothing to give back. */
    void (*unmount)(struct vfs_mount *m);

    /*
     * Milestone 42: a file that has to be OPENED on its volume rather
     * than read by where it is - a network share, whose server hands out
     * a handle and wants it back. `open` runs once a handle is built,
     * the path being what lookup or create was given, and non-zero
     * refuses; `release` runs at every close, dirty or not. Null for a
     * disk, which needs neither.
     */
    int  (*open)(struct vfs_file *f, const char *path);
    void (*release)(struct vfs_file *f);
};

/*
 * What a drive is, for the questions a 1993 program asks about it: a
 * fixed disk, or a floppy or a CD-ROM - which here are disk images, see
 * imgdev.c. GetDriveType answers DRIVE_REMOVABLE for a floppy and
 * DRIVE_REMOTE for a CD-ROM, which is what MSCDEX made a CD look like.
 */
#define VFS_KIND_FIXED   0
#define VFS_KIND_FLOPPY  1
#define VFS_KIND_CDROM   2
#define VFS_KIND_NET     3      /* a network share, milestone 42 */

struct vfs_mount {
    int                   in_use;
    char                  letter;       /* 'C', 'D', ... */
    char                  label[12];
    struct blk_dev       *dev;
    const struct vfs_ops *ops;
    void                 *priv;

    /* Set by the driver at mount time. A driver may decline to write a
       volume it could read perfectly well - FAT does exactly that for
       FAT12 - so this is not the same question as whether ops->write
       exists. */
    int                   read_only;
    int                   kind;         /* VFS_KIND_ */

    /* Writable, and not one of ours: its label does not begin MULLION.
       December 2026, decided by the person whose project this is: what
       a person does - File Manager, the prompt, a program they started -
       writes here, and what the system does on its own does not. Every
       file the system keeps for itself is in the Windows directory, so
       on such a volume that directory refuses; see vfs.c. */
    int                   foreign;
};

void vfs_init(void);

/* Try every driver against every partition and mount what answers. */
int  vfs_mount_all(void);

/* Whether a FAT volume this project did not build - one whose label does
   not begin MULLION - may be mounted writable. Off unless the command line
   says `rw=all`, since the first boot on real silicon. */
void vfs_set_foreign_writes(int on);
int  vfs_foreign_writes(void);

/*
 * **WHETHER A VOLUME IS ONE THIS PROJECT BUILT**, which is the one test
 * the write gate, the C: rule, the write self-check and the boot log all
 * make: its label begins MULLION - or WIN311, which is what this project
 * labelled its volumes before milestone 22, so that a stick or a test
 * disk made then is still ours. One function, because there were four
 * copies of it.
 */
int vfs_label_is_ours(const char *label);

/*
 * **WHICH OF OUR VOLUMES ARE THIS BOOT'S OWN**, milestone 25: the system
 * partition GRUB booted from and the volume that is C: and takes the boot
 * logs. A stick's are MULLIONSYS and MULLIONLOG, and its GRUB says
 * nothing; an installed disk's GRUB says `sys=MULLIONDSK home=MULLION` on
 * the command line - so with the stick and the disk both attached, each
 * boot takes its own pair whichever was lettered first. Set from the
 * command line before anything mounts; a label longer than eleven
 * characters, which FAT cannot hold, is ignored.
 */
void        vfs_set_boot_labels(const char *sys, const char *home);
const char *vfs_sys_label(void);
const char *vfs_home_label(void);

/*
 * **THE WINDOWS DIRECTORY**, `C:\MULLION` - or `C:\WIN311` on a volume of
 * ours made before milestone 22 that holds only that, so that what was
 * installed into it is still found. Chosen once, when the volumes are
 * mounted; GetWindowsDirectory and every path built on it read this.
 */
const char *vfs_system_dir(void);

struct vfs_mount *vfs_by_letter(char letter);

/*
 * One device as a volume at `letter`, `kind` saying what it is: the
 * drivers in `ops` are tried in order. 0 when one claimed it. And taking
 * one away again - refused, -2, while a file on it is open.
 */
int vfs_mount_dev(struct blk_dev *dev, char letter, int kind,
                  const struct vfs_ops *const *ops, int nops);
int vfs_unmount(char letter);

/*
 * A volume with no block device under it - a network share, milestone
 * 42: OPS with PRIV as its state, at LETTER, labelled LABEL. Writable
 * when the driver can write and WRITABLE says the share lets us; and
 * never one of ours, so the system keeps its own files off it.
 */
int vfs_mount_net(char letter, const struct vfs_ops *ops, void *priv,
                  const char *label, int writable);

/* The first letter from D: on that nothing holds, or 0. */
char vfs_free_letter(void);

/* The free space on a drive, through its driver's `space`: non-zero
   when there is no such drive or the driver cannot say. */
/* A whole file into the kernel heap, freed with kfree; NULL if it is not
   there or is larger than max. */
uint8_t *vfs_read_all(const char *path, uint32_t max, uint32_t *size,
                      int low);

int  vfs_space(char letter, uint32_t *cluster_bytes, uint32_t *total,
               uint32_t *avail);

/*
 * Paths are "C:\DIR\FILE.EXT" or "\DIR\FILE.EXT" or "FILE.EXT". Forward
 * slashes are accepted because they cost nothing and a mistake with one
 * is not worth an error.
 */
int  vfs_open(const char *path, struct vfs_file **out);
int  vfs_open_rw(const char *path, struct vfs_file **out);
int  vfs_read(struct vfs_file *f, void *buf, uint32_t len);
int  vfs_seek(struct vfs_file *f, int32_t off, int whence);
int64_t vfs_seek64(struct vfs_file *f, int64_t off, int whence);

/*
 * A size as DOS and Win16 can hold one: thirty-two bits, and a file past
 * 4 GB - which only an image on NTFS can be here - reported as the
 * largest size there is rather than as whatever its low half happens to
 * be, which would tell a program a 5 GB file is 1 GB.
 */
static inline uint32_t vfs_size32(uint64_t s)
{
    return s > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)s;
}
int  vfs_commit(struct vfs_file *f);
void vfs_close(struct vfs_file *f);

/* The write time the file is to carry when closed, seconds since 1970. */
int  vfs_set_mtime(struct vfs_file *f, int64_t t);
int  vfs_stat(const char *path, struct vfs_dirent *out);

/* Whether an 8.3 name matches a DOS wildcard. The name and the extension
   are matched separately, which is the rule rather than a shortcut - see
   vfs.c. */
int  vfs_match_dos(const char *pattern, const char *name);
int  vfs_readdir(const char *path, int index, struct vfs_dirent *out);

/*
 * Writing. vfs_create makes the file or empties the one already there
 * and hands back a handle open for writing, which is what every caller
 * of the DOS _lcreat wanted. vfs_mkdir is the same call underneath.
 */
int  vfs_create(const char *path, struct vfs_file **out);
int  vfs_write(struct vfs_file *f, const void *buf, uint32_t len);
int     vfs_truncate(struct vfs_file *f);
int     vfs_setattr(const char *path, uint8_t attr);
int     vfs_create_attr(const char *path, uint8_t attr, struct vfs_file **out);
int  vfs_mkdir(const char *path);
int  vfs_unlink(const char *path);
int  vfs_rename(const char *from, const char *to);   /* -2: two volumes */

/* Whether the volume a path names will accept a write, asked before
   trying rather than discovered at the first failure. */
int  vfs_writable(const char *path);

/* A disk plugged in after boot: each of its partitions mounted at the
   next free letter, and the count. And the reverse, answering how many
   of its volumes are still mounted because a file on them is open. */
int  vfs_mount_disk(struct blk_dev *disk);
int  vfs_unmount_disk(struct blk_dev *disk);

/* Why a path cannot be written, as a sentence for a message box - or
   NULL when it can. */
const char *vfs_why_read_only(const char *path);

/* SEEK_SET / SEEK_CUR / SEEK_END, with the values Win16's _llseek used. */
#define VFS_SEEK_SET 0
#define VFS_SEEK_CUR 1
#define VFS_SEEK_END 2

/* The drivers' tables, handed to the VFS at init. */
extern const struct vfs_ops g_fat_ops;
extern const struct vfs_ops g_ntfs_ops;
extern const struct vfs_ops g_iso_ops;
extern const struct vfs_ops g_exfat_ops;

/* The self-check: mount what is there and read back known bytes. */
void vfs_selftest(void);
void exfat_selftest(void);       /* exfat.c: what vfs_selftest cannot reach */

#endif
