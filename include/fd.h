#ifndef FD_H
#define FD_H

#include "types.h"

/*
 * File descriptors, and the open files behind them.
 *
 * This is milestone 12.16, and the measurements in 12.15 say it is the
 * single largest thing standing between this kernel and running
 * third-party software: SQLite got as far as creating a table and
 * reading rows back before it wanted a file, and every one of the
 * traced programs asks for openat within a few calls of starting.
 *
 * THE STRUCTURE IS THE CLASSIC TWO-LEVEL ONE and it is not
 * over-engineering. A descriptor is a small integer belonging to a
 * process; what it points AT is an "open file description" holding the
 * position and the flags. They are separate because dup2 makes two
 * descriptors share one position - a write through one moves the other
 * - and a design with the offset in the descriptor cannot express
 * that. It is also what makes the console shareable between three
 * descriptors without three copies of anything.
 *
 * PATHS ARE TRANSLATED, because the VFS beneath this names volumes by
 * drive letter - which is what a Win16 path carries and what File
 * Manager draws - and a Linux program says "/etc/hosts". So:
 *
 *      /foo/bar        the first mounted volume, C:\foo\bar
 *      /mnt/c/foo      that volume named explicitly
 *      /mnt/d/foo      any other one
 *
 * That mapping is a decision rather than an accident: a program that
 * asks for an absolute path should find something, and a program that
 * wants a particular volume should be able to say so.
 */

#define FD_MAX      64          /* descriptors per process */
#define FD_CWD_MAX 128          /* how long a working directory may be */
#define FILE_MAX   128          /* open file descriptions, system wide */

struct process;

/* The Linux x86-64 struct stat, which is an ABI rather than a choice:
   a libc casts what comes back straight onto its own definition. */
struct linux_stat {
    uint64_t st_dev;
    uint64_t st_ino;
    uint64_t st_nlink;
    uint32_t st_mode;
    uint32_t st_uid;
    uint32_t st_gid;
    uint32_t __pad0;
    uint64_t st_rdev;
    int64_t  st_size;
    int64_t  st_blksize;
    int64_t  st_blocks;
    int64_t  st_atime_sec,  st_atime_nsec;
    int64_t  st_mtime_sec,  st_mtime_nsec;
    int64_t  st_ctime_sec,  st_ctime_nsec;
    int64_t  __unused[3];
};

#define S_IFIFO  0010000
#define S_IFCHR  0020000
#define S_IFDIR  0040000
#define S_IFREG  0100000
#define S_IFSOCK 0140000

/* The open flags, as Linux numbers them. Octal, because that is how
   every header in the world writes them and a decimal 64 here would be
   unrecognisable as O_CREAT. */
#define O_RDONLY     0
#define O_WRONLY     01
#define O_RDWR       02
#define O_CREAT      0100
#define O_EXCL       0200
#define O_TRUNC      01000
#define O_APPEND     02000
#define O_NONBLOCK   04000
#define O_DIRECTORY  0200000
#define O_CLOEXEC    02000000

#define AT_FDCWD            (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_EMPTY_PATH       0x1000

void fd_boot(void);

/* Three console descriptors, which is what a libc expects to inherit. */
void fd_open_process(struct process *p);
void fd_exit_process(struct process *p);

/*
 * Every one of these returns a negative errno rather than -1, because
 * the syscall layer above wants the number and inventing a global errno
 * in a kernel is how you get one that is wrong under threads.
 */
int64_t fd_open(struct process *p, const char *path, int flags, int mode);
int64_t fd_close(struct process *p, int fd);
int64_t fd_read(struct process *p, int fd, void *buf, uint64_t len);
int64_t fd_write(struct process *p, int fd, const void *buf, uint64_t len);
int64_t fd_pread(struct process *p, int fd, void *buf, uint64_t len,
                 int64_t off);
int64_t fd_pwrite(struct process *p, int fd, const void *buf, uint64_t len,
                  int64_t off);
int64_t fd_seek(struct process *p, int fd, int64_t off, int whence);
int64_t fd_dup(struct process *p, int fd, int newfd, int flags);
int64_t fd_fcntl(struct process *p, int fd, int cmd, uint64_t arg);
int64_t fd_fstat(struct process *p, int fd, struct linux_stat *st);
int64_t fd_stat(const char *path, struct linux_stat *st);
int64_t fd_access(const char *path, int mode);
int64_t fd_getdents(struct process *p, int fd, void *buf, uint64_t len);
int64_t fd_pipe(struct process *p, int out[2], int flags);

/*
 * What this descriptor could do right now, in poll's own bits - see
 * poll.h. Returns POLLNVAL for a descriptor the process does not have,
 * which is what poll reports and what select turns into EBADF.
 */
int     fd_poll(struct process *p, int fd, short events);

/*
 * Close everything marked FD_CLOEXEC. Called by execve and by nothing
 * else - the flag existed as a no-op until there was an exec for it to
 * mean something at.
 */
void    fd_close_on_exec(struct process *p);

/* Give a child the same descriptors, sharing the open file
   descriptions - which is what makes a shell's redirections work and
   why two processes can move one file position. */
void    fd_clone_process(struct process *child, struct process *parent);

int64_t fd_epoll_create(struct process *p, int flags);
int64_t fd_epoll_of(struct process *p, int fd);
int64_t fd_eventfd(struct process *p, uint64_t initval, int flags);

/* Sockets, which are descriptors like everything else - see sock.h. */
int64_t fd_socket(struct process *p, int domain, int type, int protocol);
int64_t fd_sock_of(struct process *p, int fd);
int64_t fd_adopt_sock(struct process *p, int s);
int64_t fd_isatty(struct process *p, int fd);

/* The working directory, which is a string until something needs more. */
int64_t fd_getcwd(struct process *p, char *buf, uint64_t len);
int64_t fd_chdir(struct process *p, const char *path);

/*
 * Resolve a Linux path against the process's directory and turn it into
 * something the VFS understands. Exposed because openat, statat and
 * their relatives all need the same answer.
 */
int fd_resolve(struct process *p, int dirfd, const char *path,
               char *out, uint32_t outlen);

#endif
