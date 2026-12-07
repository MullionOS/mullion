/*
 * hellofile.c - the acceptance check for milestone 12.16, from the outside.
 *
 * Every call here goes through musl and the ordinary POSIX headers, so
 * what is being tested is not "does fd.c work" but "does this kernel
 * present a file system the way a program compiled for Linux expects".
 * Those are different questions, and only the second one matters: a
 * descriptor table that is correct and an interface that is subtly not
 * Linux's would pass a kernel-side test and fail every real program.
 *
 * It would compile and pass on Linux unchanged, which is the point.
 *
 * The refusals get as much attention as the successes. A file system
 * layer that never says no is one that has not checked anything, and
 * every bad descriptor accepted here is a program reading somebody
 * else's memory later.
 */

#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>

static int pass, fail;

static void ok(const char *what, int cond)
{
    if (cond) { pass++; return; }
    fprintf(stderr, "file: %s, FAILED (errno %d)\n", what, errno);
    fail++;
}

#define DIR_PATH  "/WIN311"
#define FILE_PATH "/WIN311/FDTEST.TXT"

static const char text[] = "the quick brown fox jumps over the lazy dog";

int main(void)
{
    char buf[128];
    struct stat st;
    int fd, fd2;
    ssize_t n;

    fprintf(stderr, "file: checking the descriptor table from user mode\n");

    /* ---- create, write, close ---- */

    mkdir(DIR_PATH, 0755);          /* may already exist; not a failure */

    fd = open(FILE_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ok("a file can be created", fd >= 0);
    if (fd < 0) goto done;

    n = write(fd, text, sizeof(text) - 1);
    ok("a whole string is written at once", n == (ssize_t)sizeof(text) - 1);

    ok("fstat sees the size before the file is closed",
       fstat(fd, &st) == 0 && st.st_size == (off_t)sizeof(text) - 1);
    ok("and calls it a regular file", S_ISREG(st.st_mode));

    ok("a descriptor closes", close(fd) == 0);

    /* ---- reopen and read back, exactly ---- */

    fd = open(FILE_PATH, O_RDONLY);
    ok("a file can be reopened", fd >= 0);
    if (fd < 0) goto done;

    memset(buf, 0, sizeof(buf));
    n = read(fd, buf, sizeof(buf));
    ok("everything written comes back", n == (ssize_t)sizeof(text) - 1);
    ok("and comes back unchanged", memcmp(buf, text, sizeof(text) - 1) == 0);

    ok("reading at the end gives zero", read(fd, buf, sizeof(buf)) == 0);

    /* ---- seeking ---- */

    ok("seeking to the start returns zero", lseek(fd, 0, SEEK_SET) == 0);
    ok("seeking to the end gives the size",
       lseek(fd, 0, SEEK_END) == (off_t)sizeof(text) - 1);

    ok("an absolute seek lands where asked", lseek(fd, 4, SEEK_SET) == 4);
    memset(buf, 0, sizeof(buf));
    ok("and reads from there",
       read(fd, buf, 5) == 5 && memcmp(buf, "quick", 5) == 0);

    ok("a relative seek is relative", lseek(fd, -5, SEEK_CUR) == 4);

    /* ---- pread does not move the position ---- */

    ok("the position is where the last seek left it",
       lseek(fd, 0, SEEK_CUR) == 4);
    memset(buf, 0, sizeof(buf));
    ok("pread reads from where it was told",
       pread(fd, buf, 5, 10) == 5 && memcmp(buf, "brown", 5) == 0);
    ok("and leaves the position alone", lseek(fd, 0, SEEK_CUR) == 4);

    /* ---- dup2 shares a position; that is the whole reason it exists ---- */

    fd2 = dup(fd);
    ok("a descriptor can be duplicated", fd2 >= 0);
    ok("the copy starts where the original was",
       lseek(fd2, 0, SEEK_CUR) == 4);

    lseek(fd2, 20, SEEK_SET);
    ok("moving one moves the other, because they share a position",
       lseek(fd, 0, SEEK_CUR) == 20);
    ok("closing the copy leaves the original open", close(fd2) == 0);
    ok("which still reads", lseek(fd, 0, SEEK_SET) == 0);

    /* dup2 onto itself must NOT close anything - the case everybody
       gets wrong, and the one that silently breaks a shell. */
    ok("dup2 onto itself is a no-op", dup2(fd, fd) == fd);
    ok("and leaves the descriptor open", lseek(fd, 0, SEEK_CUR) == 0);

    close(fd);

    /* ---- stat by path ---- */

    ok("stat by path finds it",
       stat(FILE_PATH, &st) == 0 && st.st_size == (off_t)sizeof(text) - 1);
    ok("access agrees it is there", access(FILE_PATH, F_OK) == 0);
    ok("a directory stats as a directory",
       stat(DIR_PATH, &st) == 0 && S_ISDIR(st.st_mode));

    /* ---- reading a directory ---- */

    {
        DIR *d = opendir(DIR_PATH);
        struct dirent *e;
        int found = 0, entries = 0;

        ok("a directory can be opened", d != NULL);
        if (d) {
            while ((e = readdir(d)) != NULL) {
                entries++;
                if (strcmp(e->d_name, "FDTEST.TXT") == 0) found = 1;
            }
            closedir(d);
        }
        ok("it lists something", entries > 0);
        ok("and the file we made is in it", found);
    }

    /* ---- pipes ---- */

    {
        int pfd[2];
        char got[16];

        ok("a pipe can be made", pipe(pfd) == 0);
        ok("what goes in", write(pfd[1], "pipe", 4) == 4);
        memset(got, 0, sizeof(got));
        ok("comes out", read(pfd[0], got, sizeof(got)) == 4
                        && memcmp(got, "pipe", 4) == 0);
        close(pfd[1]);
        ok("and closing the writer ends the stream",
           read(pfd[0], got, sizeof(got)) == 0);
        close(pfd[0]);
    }

    /* ---- the refusals ---- */

    ok("a descriptor that was never open is refused",
       read(999, buf, 1) < 0 && errno == EBADF);
    ok("closing it twice is refused", close(999) < 0);
    ok("a file that is not there is refused",
       open("/WIN311/NOSUCH.TXT", O_RDONLY) < 0 && errno == ENOENT);
    ok("O_EXCL refuses a file that is there",
       open(FILE_PATH, O_WRONLY | O_CREAT | O_EXCL, 0644) < 0
       && errno == EEXIST);
    ok("writing to a read-only descriptor is refused",
       (fd = open(FILE_PATH, O_RDONLY)) >= 0
       && write(fd, "x", 1) < 0 && errno == EBADF);
    if (fd >= 0) close(fd);
    ok("seeking a pipe is refused",
       lseek(0, 0, SEEK_SET) < 0 && errno == ESPIPE);

    /* ---- and the working directory ---- */

    ok("getcwd answers", getcwd(buf, sizeof(buf)) != NULL);
    ok("chdir into a real directory works", chdir(DIR_PATH) == 0);
    ok("a relative path resolves against it",
       access("FDTEST.TXT", F_OK) == 0);
    ok("chdir into a file is refused", chdir(FILE_PATH) < 0);

    unlink(FILE_PATH);
    ok("a file can be removed", access(FILE_PATH, F_OK) != 0);

done:
    fprintf(stderr, "file: %d of %d checks passed\n", pass, pass + fail);
    return fail ? 1 : 42;
}
