/*
 * nosync.c - sync() as a no-op, preloaded into the disk tools only.
 *
 * sfdisk and sgdisk finish by calling sync(), which flushes EVERY
 * mounted filesystem - and under WSL that includes /mnt/c, the Windows
 * drive this repository sits on, which is a FUSE filesystem whose sync
 * has twice in one day (October 2026, milestone 17.9) never answered.
 * The partitioner then sits in uninterruptible sleep and the only way
 * out is restarting WSL.
 *
 * Nothing here needs the flush. The images are ordinary files that the
 * next step of the same script reads straight back through the same
 * kernel, and an image is rebuilt whenever it is asked for; a global
 * sync buys durability for somebody else's filesystems, which is not
 * this build's business. So mkdisk.sh preloads this into the two
 * partitioners and nothing else.
 */
void sync(void)
{
}

int syncfs(int fd)
{
    (void)fd;
    return 0;
}
