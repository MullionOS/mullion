#ifndef WIN311_VERSION_H
#define WIN311_VERSION_H

/*
 * WHICH BUILD THIS IS: the version in VERSION, the build number - the
 * commits on the branch it was built from - and the commit, with a +
 * when the tree had changes not yet committed. tools/mkversion.sh writes
 * them into build/version.h at every build, and only version.c reads
 * that, so a new commit recompiles one file.
 */
const char *mullion_version(void);    /* "0.19" */
const char *mullion_build(void);      /* "363" */
const char *mullion_commit(void);     /* "d3ec3ef", or "d3ec3ef+" */

/* "Mullion 0.19, build 363 (d3ec3ef)" - the stamp and the log's line. */
const char *mullion_identity(void);

#endif
