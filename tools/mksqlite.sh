#!/bin/sh
# Build SQLite against our musl, statically, as a boot module.
#
# This is the measurement milestone 12.15 was decided with, kept so that
# it can be repeated rather than believed. SQLite is the right program
# for it and not an arbitrary one: a quarter of a million lines of C
# that nobody here wrote, public domain so there is no licence
# question, shipped as one amalgamated file so no build system has to
# be ported first - and a DATABASE, so it exercises exactly the part of
# the substrate this kernel does not have.
#
# The result is build/sqlite.elf, which the Makefile picks up if it is
# there and ignores if it is not.
#
#     sh tools/mksqlite.sh
#
# Needs `make musl` to have run, and a network.

set -e

repo=$(cd "$(dirname "$0")/.." && pwd)
musl="$repo/build/musl/out/bin/musl-gcc"
work="$repo/build/sqlite-src"

if [ ! -x "$musl" ]; then
    echo "no musl-gcc: run 'make musl' first" >&2
    exit 1
fi

mkdir -p "$work"
cd "$work"

if [ ! -f sqlite3.c ]; then
    curl -sL --max-time 180 -o sqlite.zip \
        https://sqlite.org/2025/sqlite-amalgamation-3500400.zip
    unzip -o -q sqlite.zip
    mv sqlite-amalgamation-*/sqlite3.c . 2>/dev/null || true
    mv sqlite-amalgamation-*/sqlite3.h . 2>/dev/null || true
fi

echo "sqlite3.c is $(wc -l < sqlite3.c) lines"

cat > driver.c <<'EOF'
#include <stdio.h>
#include "sqlite3.h"

/*
 * A real database engine on a kernel with no open(). What this produces
 * is not "did it work" - the file-backed half plainly cannot - but a
 * list of exactly which system calls a quarter of a million lines of
 * somebody else's C needs before it could. See sysname.c, which names
 * them and counts them.
 */
int main(void)
{
    sqlite3 *db = 0;
    char *err = 0;
    int rc;

    fprintf(stderr, "sqlite: version %s\n", sqlite3_libversion());

    rc = sqlite3_open(":memory:", &db);
    fprintf(stderr, "sqlite: open in memory -> %d\n", rc);

    if (rc == SQLITE_OK) {
        rc = sqlite3_exec(db,
            "CREATE TABLE t(a INTEGER, b TEXT);"
            "INSERT INTO t VALUES(1,'one'),(2,'two'),(3,'three');",
            0, 0, &err);
        fprintf(stderr, "sqlite: create and insert -> %d\n", rc);

        {
            sqlite3_stmt *st = 0;
            int n = 0;

            if (sqlite3_prepare_v2(db, "SELECT a, b FROM t ORDER BY a;",
                                   -1, &st, 0) == SQLITE_OK) {
                while (sqlite3_step(st) == SQLITE_ROW) {
                    fprintf(stderr, "sqlite: row %d = %s\n",
                            sqlite3_column_int(st, 0),
                            sqlite3_column_text(st, 1));
                    n++;
                }
                sqlite3_finalize(st);
            }
            fprintf(stderr, "sqlite: %d rows read back\n", n);
        }
        sqlite3_close(db);
    }

    /* And one in a FILE, which is where the missing calls live. */
    rc = sqlite3_open("/test.db", &db);
    fprintf(stderr, "sqlite: open a file -> %d\n", rc);
    if (rc == SQLITE_OK) sqlite3_close(db);

    return 42;
}
EOF

"$musl" -static -O1 -o "$repo/build/sqlite.elf" driver.c sqlite3.c -I. \
    -DSQLITE_THREADSAFE=0 \
    -DSQLITE_OMIT_LOAD_EXTENSION \
    -DSQLITE_DEFAULT_MEMSTATUS=0 \
    -DSQLITE_OMIT_WAL

echo "build/sqlite.elf ready"
