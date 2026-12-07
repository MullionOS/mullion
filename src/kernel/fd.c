/*
 * fd.c - file descriptors, and the open files behind them.
 *
 * See fd.h for the shape. What is worth reading here is why the small
 * things are the way they are, because most of this file is small
 * things and each of them is somebody's assumption about Unix.
 */

#include "fd.h"
#include "vfs.h"
#include "thread.h"
#include "serial.h"
#include "rtc.h"
#include "sock.h"
#include "poll.h"
#include "timer.h"
#include "signal.h"

enum file_kind {
    K_FREE = 0,
    K_CONSOLE,
    K_FILE,
    K_DIR,
    K_PIPE,
    K_SOCK,
    K_EPOLL,
    K_EVENT
};

#define PIPE_BYTES 4096

struct pipe {
    uint8_t  buf[PIPE_BYTES];
    uint32_t head, tail;
    int      readers, writers;
};

struct file {
    /*
     * Whether the slot is taken, kept SEPARATELY from what is in it.
     * Using the kind for both was a bug: file_alloc zeroes the slot
     * before handing it back, which sets the kind to K_FREE again, so a
     * second allocation before the caller filled in the kind returned
     * the same slot. Every caller but one sets the kind on the next
     * line and never noticed; fd_pipe allocates twice and got one pipe
     * with both ends pointing at the write end.
     */
    int             in_use;
    int             refs;
    enum file_kind  kind;
    int             flags;

    struct vfs_file *vf;            /* K_FILE */
    char            path[VFS_MAX_PATH];  /* K_FILE and K_DIR */
    int             dir_index;      /* K_DIR: how far getdents has read */

    struct pipe    *pipe;           /* K_PIPE */
    int             pipe_write_end;

    int             console;        /* K_CONSOLE: 0 in, 1 out, 2 err */
    int             sock;           /* K_SOCK: an index into sock.c */
    int             ep;             /* K_EPOLL: an index into poll.c */

    /*
     * K_EVENT. The counter lives in the open file description rather
     * than in the descriptor, which is the whole reason that level
     * exists: an eventfd duplicated into a child is ONE counter, and
     * that is the only thing anybody uses one for.
     */
    uint64_t        ev_count;
    int             ev_semaphore;
};

/* Defined with the rest of the eventfd machinery, below the pipes;
   declared here because fd_read and fd_write come first. */
static int64_t event_read(struct file *f, uint8_t *buf, uint64_t len);
static int64_t event_write(struct file *f, const uint8_t *buf, uint64_t len);

static struct file g_files[FILE_MAX];
static struct pipe g_pipes[8];

/* ------------------------------------------------------------------ */

static uint32_t slen(const char *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    return n;
}

static void scopy(char *dst, const char *src, uint32_t cap)
{
    uint32_t i = 0;

    while (src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

/* ------------------------------------------------------------------ */

static struct file *file_alloc(void)
{
    int i;

    for (i = 0; i < FILE_MAX; i++)
        if (!g_files[i].in_use) {
            int k;

            for (k = 0; k < (int)sizeof(g_files[i]); k++)
                ((uint8_t *)&g_files[i])[k] = 0;
            g_files[i].in_use = 1;
            g_files[i].refs = 1;
            return &g_files[i];
        }

    return NULL;
}

static void file_unref(struct file *f)
{
    if (!f) return;
    if (--f->refs > 0) return;

    if (f->kind == K_FILE && f->vf) vfs_close(f->vf);
    if (f->kind == K_SOCK) sock_destroy(f->sock);

    if (f->kind == K_EPOLL) ep_free(f->ep);

    if (f->kind == K_PIPE && f->pipe) {
        if (f->pipe_write_end) f->pipe->writers--;
        else f->pipe->readers--;
        if (!f->pipe->readers && !f->pipe->writers) f->pipe->head =
                                                    f->pipe->tail = 0;

        /* The last writer going away is an event: it turns a reader's
           wait into an end of file, and nothing else will say so. */
        poll_wake();
    }

    f->kind = K_FREE;
    f->in_use = 0;
}

static int file_index(const struct file *f)
{
    return (int)(f - g_files);
}

/* ------------------------------------------------------------------ */

static struct file *get(struct process *p, int fd)
{
    if (!p || fd < 0 || fd >= FD_MAX) return NULL;
    if (p->fd[fd] < 0 || p->fd[fd] >= FILE_MAX) return NULL;
    if (!g_files[p->fd[fd]].in_use) return NULL;

    return &g_files[p->fd[fd]];
}

static int lowest_free(struct process *p, int from)
{
    int i;

    for (i = from; i < FD_MAX; i++)
        if (p->fd[i] < 0) return i;

    return -24;                                 /* EMFILE */
}

void fd_boot(void)
{
    int i;

    for (i = 0; i < FILE_MAX; i++) {
        g_files[i].kind = K_FREE;
        g_files[i].in_use = 0;
    }
    for (i = 0; i < 8; i++) { g_pipes[i].readers = 0; g_pipes[i].writers = 0; }
}

void fd_open_process(struct process *p)
{
    int i;

    for (i = 0; i < FD_MAX; i++) { p->fd[i] = -1; p->fd_cloexec[i] = 0; }
    p->cwd[0] = '/';
    p->cwd[1] = 0;

    /*
     * The three a libc expects to inherit. They are three separate open
     * file descriptions rather than one shared three ways, because a
     * program may close stdin without closing stdout and the reference
     * counting has to agree with that.
     */
    for (i = 0; i < 3; i++) {
        struct file *f = file_alloc();

        if (!f) return;
        f->kind = K_CONSOLE;
        f->console = i;
        f->flags = i ? O_WRONLY : O_RDONLY;
        p->fd[i] = file_index(f);
    }
}

void fd_exit_process(struct process *p)
{
    int i;

    for (i = 0; i < FD_MAX; i++) {
        if (p->fd[i] >= 0 && p->fd[i] < FILE_MAX)
            file_unref(&g_files[p->fd[i]]);
        p->fd[i] = -1;
    }
}

/* ------------------------------------------------------------------ */

/*
 * A Linux path, turned into something the VFS understands.
 *
 * The VFS names volumes by drive letter, because that is what a Win16
 * path carries. A Linux program says "/etc/hosts" and means the root of
 * whatever it is running on. So the root IS the first mounted volume,
 * and /mnt/<letter> names any of them explicitly - which is the escape
 * hatch a program needs when there is more than one disk.
 */
static char first_volume(void)
{
    char c;

    for (c = 'C'; c <= 'Z'; c++)
        if (vfs_by_letter(c)) return c;

    return 0;
}

int fd_resolve(struct process *p, int dirfd, const char *path,
               char *out, uint32_t outlen)
{
    char joined[VFS_MAX_PATH];
    const char *rest;
    char letter;
    uint32_t at = 0, i;

    if (!path) return -14;                      /* EFAULT */

    /*
     * A relative path is resolved against the working directory, and
     * dirfd is only honoured as AT_FDCWD. Anything else would need the
     * directory a descriptor names, which means keeping its path - and
     * nothing has asked yet, so it is refused rather than guessed at.
     */
    if (path[0] != '/') {
        if (dirfd != AT_FDCWD) return -22;      /* EINVAL */

        scopy(joined, p ? p->cwd : "/", sizeof(joined));
        at = slen(joined);
        if (at && joined[at - 1] != '/' && at + 1 < sizeof(joined))
            joined[at++] = '/';
        for (i = 0; path[i] && at + 1 < sizeof(joined); i++)
            joined[at++] = path[i];
        joined[at] = 0;
    } else {
        scopy(joined, path, sizeof(joined));
    }

    /* /mnt/<letter>/... names a volume outright. */
    if (joined[0] == '/' && lower(joined[1]) == 'm' && lower(joined[2]) == 'n'
        && lower(joined[3]) == 't' && joined[4] == '/' && joined[5]) {
        letter = (char)(lower(joined[5]) - 32);
        rest = (joined[6] == '/') ? joined + 6
             : (joined[6] == 0)   ? "/" : NULL;
        if (!rest) return -2;                   /* ENOENT: /mnt/cx */
    } else {
        letter = first_volume();
        rest = joined;
    }

    if (!letter || !vfs_by_letter(letter)) return -2;

    /* "C:" then the path with forward slashes turned into backslashes,
       which is the one difference the VFS actually cares about. */
    if (outlen < 4) return -36;                 /* ENAMETOOLONG */
    out[0] = letter;
    out[1] = ':';
    at = 2;

    if (!rest[0] || (rest[0] == '/' && !rest[1])) {
        out[at++] = '\\';
        out[at] = 0;
        return 0;
    }

    for (i = 0; rest[i] && at + 1 < outlen; i++)
        out[at++] = (rest[i] == '/') ? '\\' : rest[i];
    out[at] = 0;

    return rest[i] ? -36 : 0;
}

/* ------------------------------------------------------------------ */

static void fill_stat(struct linux_stat *st, uint32_t mode, int64_t size)
{
    uint32_t i;
    int64_t now = rtc_unix_time();

    for (i = 0; i < sizeof(*st); i++) ((uint8_t *)st)[i] = 0;

    st->st_mode    = mode;
    st->st_nlink   = 1;
    st->st_size    = size;
    st->st_blksize = 4096;
    st->st_blocks  = (size + 511) / 512;
    st->st_atime_sec = st->st_mtime_sec = st->st_ctime_sec = now;
}

int64_t fd_stat(const char *vfspath, struct linux_stat *st)
{
    struct vfs_dirent de;

    if (vfs_stat(vfspath, &de) != 0) return -2;  /* ENOENT */

    if (de.attr & VFS_ATTR_DIRECTORY) fill_stat(st, S_IFDIR | 0755, 0);
    else fill_stat(st, S_IFREG | 0644, de.size);

    return 0;
}

int64_t fd_access(const char *vfspath, int mode)
{
    struct vfs_dirent de;

    (void)mode;
    return vfs_stat(vfspath, &de) == 0 ? 0 : -2;
}

/* ------------------------------------------------------------------ */

int64_t fd_open(struct process *p, const char *vfspath, int flags, int mode)
{
    struct vfs_dirent de;
    struct file *f;
    int fd, exists;

    (void)mode;

    fd = lowest_free(p, 0);
    if (fd < 0) return fd;

    exists = vfs_stat(vfspath, &de) == 0;

    /* A directory is opened for reading it as a list, and only that.
       Writing one is the filesystem's job, not a caller's. */
    if (exists && (de.attr & VFS_ATTR_DIRECTORY)) {
        if ((flags & 3) != O_RDONLY) return -21;        /* EISDIR */

        f = file_alloc();
        if (!f) return -23;                             /* ENFILE */
        f->kind = K_DIR;
        f->flags = flags;
        scopy(f->path, vfspath, sizeof(f->path));
        p->fd[fd] = file_index(f);
        return fd;
    }

    if (flags & O_DIRECTORY) return exists ? -20 : -2;  /* ENOTDIR */
    if (!exists && !(flags & O_CREAT)) return -2;
    if (exists && (flags & O_CREAT) && (flags & O_EXCL)) return -17; /* EEXIST */

    f = file_alloc();
    if (!f) return -23;

    {
        struct vfs_file *vf = NULL;
        int rc;

        /*
         * O_TRUNC and O_CREAT on a file that is not there are the same
         * operation underneath: vfs_create makes it or empties it. That
         * is why the VFS has no separate truncate and does not need one.
         */
        if ((!exists && (flags & O_CREAT)) || (flags & O_TRUNC))
            rc = vfs_create(vfspath, &vf);
        else if ((flags & 3) == O_RDONLY)
            rc = vfs_open(vfspath, &vf);
        else
            rc = vfs_open_rw(vfspath, &vf);

        if (rc != 0 || !vf) {
            f->kind = K_FREE;
            f->in_use = 0;
            /* A write to a volume that will not take one is EROFS, and
               saying so is more use than ENOENT on a file that exists. */
            return (!vfs_writable(vfspath) && (flags & 3) != O_RDONLY)
                   ? -30 : -2;
        }

        f->kind = K_FILE;
        f->vf = vf;
        f->flags = flags;
        scopy(f->path, vfspath, sizeof(f->path));

        if (flags & O_APPEND) vfs_seek(vf, 0, VFS_SEEK_END);
    }

    p->fd[fd] = file_index(f);
    return fd;
}

int64_t fd_close(struct process *p, int fd)
{
    struct file *f = get(p, fd);

    if (!f) return -9;                          /* EBADF */

    file_unref(f);
    p->fd[fd] = -1;
    return 0;
}

/* ------------------------------------------------------------------ */

static int64_t pipe_read(struct file *f, uint8_t *buf, uint64_t len)
{
    struct pipe *pi = f->pipe;
    uint64_t n = 0;

    /*
     * Wait for something, unless nobody can ever write again - in which
     * case end of file is the answer rather than a hang.
     *
     * 12.16 slept a millisecond at a time here and gave up after two
     * thousand tries, which is neither a wait nor a timeout: a pipe
     * quietly failed with EAGAIN after two seconds whatever the caller
     * had asked for. This blocks with no deadline, and pipe_write and
     * the close of the last writer are the two things that end it.
     */
    while (pi->head == pi->tail) {
        if (!pi->writers) return 0;
        if (f->flags & O_NONBLOCK) return -11;  /* EAGAIN */
        if (sig_interrupted()) return -(int64_t)ERESTARTSYS;
        poll_block(0);
    }

    while (n < len && pi->head != pi->tail) {
        buf[n++] = pi->buf[pi->tail];
        pi->tail = (pi->tail + 1) % PIPE_BYTES;
    }

    return (int64_t)n;
}

static int64_t pipe_write(struct file *f, const uint8_t *buf, uint64_t len)
{
    struct pipe *pi = f->pipe;
    uint64_t n = 0;

    /*
     * Writing to a pipe nobody will read is EPIPE - AND SIGPIPE, whose
     * default action kills the process. That combination looks
     * redundant and is not: the signal is what makes a shell pipeline
     * end when its reader exits, and the errno is what a program that
     * ignores the signal gets instead. A kernel offering only the
     * errno makes every such program hang on to a pipe for ever.
     */
    if (!pi->readers) {
        sig_raise_self(SIGPIPE, 0, 0);
        return -32;
    }

    while (n < len) {
        uint32_t next = (pi->head + 1) % PIPE_BYTES;

        if (next == pi->tail) break;            /* full */
        pi->buf[pi->head] = buf[n++];
        pi->head = next;
    }

    if (n) poll_wake();
    return n ? (int64_t)n : -11;
}

int64_t fd_read(struct process *p, int fd, void *buf, uint64_t len)
{
    struct file *f = get(p, fd);

    if (!f) return -9;
    if ((f->flags & 3) == O_WRONLY) return -9;
    if (!len) return 0;

    switch (f->kind) {
    case K_CONSOLE:
        /* There is no console input path to user mode yet, and end of
           file is what a reader can do something sensible with. */
        return 0;

    case K_FILE: {
        int n = vfs_read(f->vf, buf, (uint32_t)(len > 0x40000000 ? 0x40000000
                                                                 : len));
        return n < 0 ? -5 : n;                  /* EIO */
    }

    case K_PIPE:
        return pipe_read(f, (uint8_t *)buf, len);

    case K_SOCK:
        return sock_recv(f->sock, buf, len, 0, NULL);

    case K_EVENT:
        return event_read(f, (uint8_t *)buf, len);

    case K_EPOLL:
        return -22;                             /* EINVAL */

    default:
        return -21;                             /* EISDIR */
    }
}

int64_t fd_write(struct process *p, int fd, const void *buf, uint64_t len)
{
    struct file *f = get(p, fd);
    const char *s = (const char *)buf;

    if (!f) return -9;
    if (f->kind != K_CONSOLE && (f->flags & 3) == O_RDONLY) return -9;
    if (!len) return 0;

    switch (f->kind) {
    case K_CONSOLE: {
        uint64_t i;

        if (f->console == 0) return -9;

        /* One character at a time rather than through kprintf: this is
           user text and must never be read as a format string. */
        if (len > 4096) len = 4096;
        for (i = 0; i < len; i++) serial_putc(s[i]);
        return (int64_t)len;
    }

    case K_FILE: {
        int n;

        if (f->flags & O_APPEND) vfs_seek(f->vf, 0, VFS_SEEK_END);
        n = vfs_write(f->vf, buf, (uint32_t)(len > 0x40000000 ? 0x40000000
                                                              : len));
        return n < 0 ? -28 : n;                 /* ENOSPC */
    }

    case K_PIPE:
        return pipe_write(f, (const uint8_t *)buf, len);

    case K_SOCK:
        return sock_send(f->sock, buf, len, 0, NULL);

    case K_EVENT:
        return event_write(f, (const uint8_t *)buf, len);

    case K_EPOLL:
        return -22;                             /* EINVAL */

    default:
        return -9;
    }
}

/*
 * pread and pwrite do NOT move the position, which is their whole
 * purpose: two threads can read different parts of one file without
 * agreeing about where it is. With one lock and one seek underneath,
 * the position is saved and restored instead.
 */
int64_t fd_pread(struct process *p, int fd, void *buf, uint64_t len,
                 int64_t off)
{
    struct file *f = get(p, fd);
    int64_t here, n;

    if (!f) return -9;
    if (f->kind != K_FILE) return -29;          /* ESPIPE */

    here = (int64_t)f->vf->pos;
    if (vfs_seek64(f->vf, off, VFS_SEEK_SET) < 0) return -22;
    n = fd_read(p, fd, buf, len);
    vfs_seek64(f->vf, here, VFS_SEEK_SET);

    return n;
}

int64_t fd_pwrite(struct process *p, int fd, const void *buf, uint64_t len,
                  int64_t off)
{
    struct file *f = get(p, fd);
    int64_t here, n;

    if (!f) return -9;
    if (f->kind != K_FILE) return -29;

    here = (int64_t)f->vf->pos;
    if (vfs_seek64(f->vf, off, VFS_SEEK_SET) < 0) return -22;
    n = fd_write(p, fd, buf, len);
    vfs_seek64(f->vf, here, VFS_SEEK_SET);

    return n;
}

int64_t fd_seek(struct process *p, int fd, int64_t off, int whence)
{
    struct file *f = get(p, fd);
    int64_t r;

    if (!f) return -9;

    /* A pipe and a console have no position, and saying so is what tells
       stdio to stop trying. */
    if (f->kind != K_FILE) return -29;          /* ESPIPE */
    if (whence < 0 || whence > 2) return -22;

    r = vfs_seek64(f->vf, off, whence);
    if (r < 0) return -22;

    return (int64_t)f->vf->pos;
}

/* ------------------------------------------------------------------ */

int64_t fd_dup(struct process *p, int fd, int newfd, int flags)
{
    struct file *f = get(p, fd);
    int target;

    if (!f) return -9;

    if (newfd < 0) {
        target = lowest_free(p, 0);
        if (target < 0) return target;
    } else {
        if (newfd >= FD_MAX) return -9;

        /* dup2 onto itself is a no-op and must NOT close anything,
           which is the one case everybody gets wrong. */
        if (newfd == fd) return fd;

        target = newfd;
        if (p->fd[target] >= 0) fd_close(p, target);
    }

    f->refs++;
    p->fd[target] = file_index(f);
    (void)flags;
    return target;
}

#define F_DUPFD   0
#define F_GETFD   1
#define F_SETFD   2
#define F_GETFL   3
#define F_SETFL   4

int64_t fd_fcntl(struct process *p, int fd, int cmd, uint64_t arg)
{
    struct file *f = get(p, fd);

    if (!f) return -9;

    switch (cmd) {
    case F_DUPFD:
        {
            int target = lowest_free(p, (int)arg);

            if (target < 0) return target;
            f->refs++;
            p->fd[target] = file_index(f);
            return target;
        }

    case F_GETFD:
        return p->fd_cloexec[fd] ? 1 : 0;       /* FD_CLOEXEC */
    case F_SETFD:
        p->fd_cloexec[fd] = (arg & 1) ? 1 : 0;
        return 0;
    case F_GETFL:
        return f->flags;
    case F_SETFL:
        /* Only the flags that may be changed after opening. */
        f->flags = (f->flags & ~(O_APPEND | O_NONBLOCK))
                 | ((int)arg & (O_APPEND | O_NONBLOCK));
        return 0;
    default:
        return -22;
    }
}

int64_t fd_fstat(struct process *p, int fd, struct linux_stat *st)
{
    struct file *f = get(p, fd);

    if (!f) return -9;

    switch (f->kind) {
    case K_CONSOLE:
        /* A character device, which tells stdio not to seek and not to
           assume a size. */
        fill_stat(st, S_IFCHR | 0620, 0);
        st->st_rdev = 0x0501;
        st->st_blksize = 1024;
        return 0;

    case K_PIPE:
        fill_stat(st, S_IFIFO | 0600, 0);
        return 0;

    case K_SOCK:
        fill_stat(st, S_IFSOCK | 0600, 0);
        return 0;

    case K_DIR:
        fill_stat(st, S_IFDIR | 0755, 0);
        return 0;

    case K_EPOLL:
    case K_EVENT:
        /* Linux hangs these off an anonymous inode with no file type
           at all. A FIFO is the nearest thing that has a name, and the
           part that matters is that stdio must not try to seek one -
           the default case below would have read f->vf, which these
           two do not have. */
        fill_stat(st, S_IFIFO | 0600, 0);
        return 0;

    default:
        fill_stat(st, S_IFREG | 0644, f->vf->size);
        return 0;
    }
}

int64_t fd_isatty(struct process *p, int fd)
{
    struct file *f = get(p, fd);

    /*
     * ENOTTY, truthfully. This is a serial log rather than a terminal,
     * and claiming otherwise would mean inventing a termios. The
     * consequence is that stdio buffers fully rather than by line, so
     * output appears at the flush - which is correct and is worth
     * knowing when a program looks silent.
     */
    return f ? -25 : -9;
}

/* ------------------------------------------------------------------ */

struct linux_dirent64 {
    uint64_t d_ino;
    int64_t  d_off;
    uint16_t d_reclen;
    uint8_t  d_type;
    char     d_name[1];
};

#define DT_DIR  4
#define DT_REG  8

int64_t fd_getdents(struct process *p, int fd, void *buf, uint64_t len)
{
    struct file *f = get(p, fd);
    uint8_t *out = (uint8_t *)buf;
    uint64_t at = 0;

    if (!f) return -9;
    if (f->kind != K_DIR) return -20;           /* ENOTDIR */

    for (;;) {
        struct vfs_dirent de;
        struct linux_dirent64 *d;
        const char *name;
        uint32_t nlen, reclen;

        if (vfs_readdir(f->path, f->dir_index, &de) != 0) break;

        /* The long name is the one a modern program wants; the short
           one is what Win16 gets, and the two never meet. */
        name = de.long_name[0] ? de.long_name : de.name;
        nlen = slen(name);

        /* Every entry is a multiple of eight long, because the struct
           after it has to be aligned and the caller walks by reclen. */
        reclen = (uint32_t)((19 + nlen + 1 + 7) & ~7u);
        if (at + reclen > len) {
            if (!at) return -22;                /* EINVAL: buffer too small */
            break;
        }

        d = (struct linux_dirent64 *)(out + at);
        d->d_ino = de.first ? de.first : (uint64_t)(f->dir_index + 1);
        d->d_off = f->dir_index + 1;
        d->d_reclen = (uint16_t)reclen;
        d->d_type = (de.attr & VFS_ATTR_DIRECTORY) ? DT_DIR : DT_REG;
        scopy(d->d_name, name, nlen + 1);

        at += reclen;
        f->dir_index++;
    }

    return (int64_t)at;
}

/* ------------------------------------------------------------------ */

/*
 * What a descriptor could do right now.
 *
 * ASKED, NEVER REMEMBERED. Every answer below is computed from the
 * thing behind the descriptor at the moment of the call - a pipe's
 * byte count, a socket's state machine, a counter - so there is no
 * cached readiness that can be left stale by a path that forgot to
 * update it. The cost is a walk of a few pointers per descriptor per
 * scan, which is nothing, and the thing bought is that a readiness bug
 * has nowhere to live.
 */
int fd_poll(struct process *p, int fd, short events)
{
    struct file *f = get(p, fd);
    short r = 0;

    if (!f) return POLLNVAL;

    switch (f->kind) {
    case K_CONSOLE:
        /*
         * Always ready, both ways, and stdin included. There is no
         * console input path to user mode, so a read of it returns end
         * of file immediately - and END OF FILE IS A READABLE
         * CONDITION. Reporting stdin as not-ready would be a lie that
         * hangs a program waiting for input it can never get.
         */
        r = POLLIN | POLLOUT;
        break;

    case K_FILE:
    case K_DIR:
        /*
         * A regular file is always ready. That is not a simplification
         * of something better: a disk read makes the thread wait, but
         * it never "would block" in poll's sense, and there is no way
         * for poll to say otherwise. Linux answers the same.
         */
        r = POLLIN | POLLOUT;
        break;

    case K_PIPE: {
        struct pipe *pi = f->pipe;

        if (f->pipe_write_end) {
            if (((pi->head + 1) % PIPE_BYTES) != pi->tail) r |= POLLOUT;

            /* Nobody left to read it. A write would be EPIPE, so this
               is an error rather than a hangup - which is the
               distinction a writer actually acts on. */
            if (!pi->readers) r |= POLLERR;
        } else {
            if (pi->head != pi->tail) r |= POLLIN;

            /* The last writer has gone. POLLIN as well as POLLHUP,
               because the read that reports the end is still a read
               the program has to make. */
            if (!pi->writers) r |= POLLIN | POLLHUP;
        }
        break;
    }

    case K_SOCK:
        r = (short)sock_poll(f->sock);
        break;

    case K_EPOLL:
        /* An epoll set is itself pollable, which matters to anything
           that nests one inside another - libuv does. */
        if (ep_ready(p, f->ep)) r |= POLLIN;
        break;

    case K_EVENT:
        if (f->ev_count) r |= POLLIN;
        if (f->ev_count < 0xFFFFFFFFFFFFFFFEull) r |= POLLOUT;
        break;

    default:
        return POLLNVAL;
    }

    /*
     * A caller gets what it asked for, plus the three conditions it is
     * never allowed to opt out of. That last part is the specification
     * rather than a courtesy: a program that polls for POLLOUT alone
     * must still be told the connection died, or it waits for a write
     * that will never become possible.
     */
    return r & (events | POLLERR | POLLHUP | POLLNVAL);
}

/* ------------------------------------------------------------------ */

void fd_close_on_exec(struct process *p)
{
    int i;

    for (i = 0; i < FD_MAX; i++)
        if (p->fd_cloexec[i] && p->fd[i] >= 0) fd_close(p, i);
}

/*
 * A child's descriptors.
 *
 * THE OPEN FILE DESCRIPTION IS SHARED, not copied, which is the whole
 * point of the two-level table: a parent and a child writing to the
 * same redirected output take turns rather than overwriting each
 * other, because the position is one number both of them move. Copying
 * would give a child that starts writing at wherever the parent was
 * when it forked and stays there.
 */
void fd_clone_process(struct process *child, struct process *parent)
{
    int i;

    for (i = 0; i < FD_MAX; i++) {
        child->fd[i] = parent->fd[i];
        child->fd_cloexec[i] = parent->fd_cloexec[i];

        if (child->fd[i] >= 0 && child->fd[i] < FILE_MAX)
            g_files[child->fd[i]].refs++;
    }
}

int64_t fd_epoll_create(struct process *p, int flags)
{
    struct file *f;
    int fd, ep;

    (void)flags;

    fd = lowest_free(p, 0);
    if (fd < 0) return fd;

    ep = ep_alloc();
    if (ep < 0) return -24;                     /* EMFILE */

    f = file_alloc();
    if (!f) { ep_free(ep); return -23; }

    f->kind  = K_EPOLL;
    f->ep    = ep;
    f->flags = O_RDWR;
    p->fd[fd] = file_index(f);
    return fd;
}

int64_t fd_epoll_of(struct process *p, int fd)
{
    struct file *f = get(p, fd);

    if (!f) return -9;
    if (f->kind != K_EPOLL) return -22;         /* EINVAL */
    return f->ep;
}

/*
 * An eventfd: a counter that a write adds to and a read takes away,
 * and - the only reason anybody wants one - a descriptor that poll can
 * watch. It is how a thread interrupts another thread's event loop,
 * which is what libuv uses it for and why it is on this milestone.
 */
int64_t fd_eventfd(struct process *p, uint64_t initval, int flags)
{
    struct file *f;
    int fd = lowest_free(p, 0);

    if (fd < 0) return fd;

    f = file_alloc();
    if (!f) return -23;

    f->kind         = K_EVENT;
    f->ev_count     = initval;
    f->ev_semaphore = (flags & EFD_SEMAPHORE) ? 1 : 0;
    f->flags        = O_RDWR | (flags & O_NONBLOCK);
    p->fd[fd] = file_index(f);
    return fd;
}

static int64_t event_read(struct file *f, uint8_t *buf, uint64_t len)
{
    uint64_t v;
    int i;

    /* Eight bytes or nothing. A short buffer is EINVAL rather than a
       partial counter, because half of a count means nothing. */
    if (len < 8) return -22;

    while (!f->ev_count) {
        if (f->flags & O_NONBLOCK) return -11;  /* EAGAIN */
        if (sig_interrupted()) return -(int64_t)ERESTARTSYS;
        poll_block(0);
    }

    if (f->ev_semaphore) { v = 1; f->ev_count--; }
    else                 { v = f->ev_count; f->ev_count = 0; }

    for (i = 0; i < 8; i++) buf[i] = (uint8_t)(v >> (i * 8));

    poll_wake();                /* room to write again */
    return 8;
}

static int64_t event_write(struct file *f, const uint8_t *buf, uint64_t len)
{
    uint64_t v = 0;
    int i;

    if (len < 8) return -22;
    for (i = 0; i < 8; i++) v |= (uint64_t)buf[i] << (i * 8);

    /* 0xFFFFFFFFFFFFFFFF is reserved: the counter may reach one less
       than it and no further, which is what makes an overflow
       blockable rather than a wrap. */
    if (v == 0xFFFFFFFFFFFFFFFFull) return -22;

    while (f->ev_count + v > 0xFFFFFFFFFFFFFFFEull) {
        if (f->flags & O_NONBLOCK) return -11;
        if (sig_interrupted()) return -(int64_t)ERESTARTSYS;
        poll_block(0);
    }

    f->ev_count += v;
    poll_wake();
    return 8;
}

/* ------------------------------------------------------------------ */

int64_t fd_pipe(struct process *p, int out[2], int flags)
{
    struct pipe *pi = NULL;
    struct file *rf, *wf;
    int rfd, wfd, i;

    for (i = 0; i < 8; i++)
        if (!g_pipes[i].readers && !g_pipes[i].writers) { pi = &g_pipes[i];
                                                          break; }
    if (!pi) return -24;

    rfd = lowest_free(p, 0);
    if (rfd < 0) return rfd;

    rf = file_alloc();
    if (!rf) return -23;
    p->fd[rfd] = file_index(rf);                /* claim it before the next */

    wfd = lowest_free(p, 0);
    if (wfd < 0) { rf->in_use = 0; p->fd[rfd] = -1; return wfd; }

    wf = file_alloc();
    if (!wf) { rf->in_use = 0; p->fd[rfd] = -1; return -23; }

    pi->head = pi->tail = 0;
    pi->readers = 1;
    pi->writers = 1;

    rf->kind = K_PIPE; rf->pipe = pi; rf->pipe_write_end = 0;
    rf->flags = O_RDONLY | (flags & O_NONBLOCK);

    wf->kind = K_PIPE; wf->pipe = pi; wf->pipe_write_end = 1;
    wf->flags = O_WRONLY | (flags & O_NONBLOCK);

    p->fd[wfd] = file_index(wf);

    out[0] = rfd;
    out[1] = wfd;
    return 0;
}

/* ------------------------------------------------------------------ */

/*
 * A socket, wrapped in a descriptor. Everything after this treats it as
 * one - read, write, close and poll all work on it - which is the whole
 * reason Unix made a socket a descriptor in the first place.
 */
int64_t fd_socket(struct process *p, int domain, int type, int protocol)
{
    int fd = lowest_free(p, 0);
    int64_t s;
    struct file *f;

    if (fd < 0) return fd;

    s = sock_create(domain, type, protocol);
    if (s < 0) return s;

    f = file_alloc();
    if (!f) { sock_destroy((int)s); return -23; }

    f->kind = K_SOCK;
    f->sock = (int)s;
    f->flags = O_RDWR;
    p->fd[fd] = file_index(f);
    return fd;
}

/* The socket behind a descriptor, or a negative errno. */
int64_t fd_sock_of(struct process *p, int fd)
{
    struct file *f = get(p, fd);

    if (!f) return -9;
    return f->kind == K_SOCK ? f->sock : -88;   /* ENOTSOCK */
}

/* accept returns a new socket, which needs a descriptor of its own. */
int64_t fd_adopt_sock(struct process *p, int s)
{
    int fd = lowest_free(p, 0);
    struct file *f;

    if (fd < 0) { sock_destroy(s); return fd; }

    f = file_alloc();
    if (!f) { sock_destroy(s); return -23; }

    f->kind = K_SOCK;
    f->sock = s;
    f->flags = O_RDWR;
    p->fd[fd] = file_index(f);
    return fd;
}

int64_t fd_getcwd(struct process *p, char *buf, uint64_t len)
{
    uint32_t n = slen(p->cwd) + 1;

    if (len < n) return -34;                    /* ERANGE */
    scopy(buf, p->cwd, (uint32_t)len);
    return n;
}

int64_t fd_chdir(struct process *p, const char *path)
{
    char vfspath[VFS_MAX_PATH];
    struct vfs_dirent de;
    int rc = fd_resolve(p, AT_FDCWD, path, vfspath, sizeof(vfspath));

    if (rc != 0) return rc;
    if (vfs_stat(vfspath, &de) != 0) return -2;
    if (!(de.attr & VFS_ATTR_DIRECTORY)) return -20;

    scopy(p->cwd, path, sizeof(p->cwd));
    return 0;
}
