/*
 * hlptest.c - src/kernel/hlp.c on the host, against hlpscan.py.
 *
 * The reader has no window, no handle and no file in it, so it compiles
 * here unchanged; this prints every topic's text in exactly the form
 * `hlpscan.py --text` does, and `tools/hlpcheck.sh` compares the two
 * over a set of files. Then it asks the indexes the questions a viewer
 * will: every jump's hash must name a topic, and every keyword's topics
 * must too.
 *
 *     cc -DHLP_HOST -Iinclude -o build/hlptest tools/hlptest.c \
 *        src/kernel/hlp.c
 *     build/hlptest --text FILE.HLP      the topics, as hlpscan prints them
 *     build/hlptest --check FILE.HLP     the indexes
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hlp.h"

void *hlp_alloc(uint32_t n) { return malloc(n); }
void  hlp_free(void *p)     { free(p); }

static struct hlp_para g_p;

static unsigned char *slurp(const char *path, uint32_t *len)
{
    FILE *f = fopen(path, "rb");
    unsigned char *d;
    long n;

    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    d = malloc((size_t)n);
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); d = NULL; }
    fclose(f);
    *len = (uint32_t)n;
    return d;
}

static void text(struct hlp *h)
{
    int t, r, f, e, i;
    char title[256];

    for (t = 0; t < h->ntopics; t++) {
        printf("\n== %s\n", hlp_topic_title(h, t, title, sizeof title));
        hlp_topic_recs(h, t, &f, &e);
        for (r = f; r < e; r++) {
            char line[8192];
            int n = 0;

            if (!hlp_para(h, r, &g_p)) continue;
            line[0] = 0;
            for (i = 0; i < g_p.nitems; i++) {
                struct hlp_item *it = &g_p.items[i];
                switch (it->kind) {
                case HI_TEXT:
                    if (n + it->len < (int)sizeof(line) - 8) {
                        memcpy(line + n, it->s, it->len);
                        n += it->len;
                    }
                    break;
                case HI_PARA:
                    line[n] = 0;
                    printf("  %s\n", line);
                    n = 0;
                    break;
                case HI_BREAK:
                    memcpy(line + n, " / ", 3);
                    n += 3;
                    break;
                case HI_TAB:
                    line[n++] = '\t';
                    break;
                default:
                    break;
                }
            }
        }
    }
}

static int check(struct hlp *h, const char *path)
{
    int t, r, f, e, i, jumps = 0, bad = 0, kw, k, kbad = 0, kt = 0;

    for (t = 0; t < h->ntopics; t++) {
        hlp_topic_recs(h, t, &f, &e);
        for (r = f; r < e; r++) {
            if (!hlp_para(h, r, &g_p)) continue;
            for (i = 0; i < g_p.nitems; i++) {
                struct hlp_item *it = &g_p.items[i];
                if (it->kind != HI_HOT) continue;
                if (it->hot != HK_JUMP && it->hot != HK_POPUP) continue;
                jumps++;
                if (hlp_find(h, hlp_ctx(h, it->hash), NULL) < 0) bad++;
            }
        }
    }
    kw = hlp_keywords(h);
    for (k = 0; k < kw; k++) {
        int c = 0, j;
        hlp_keyword(h, k, NULL, 0, &c);
        for (j = 0; j < c; j++) {
            kt++;
            if (hlp_find(h, hlp_keyword_topic(h, k, j), NULL) < 0) kbad++;
        }
    }
    printf("%s: \"%s\" %d topics %d records, contents %s, %d buttons, "
           "jumps %d unresolved %d, keywords %d topics %d unresolved %d\n",
           path, h->title, h->ntopics, h->nrecs,
           hlp_find(h, h->contents, NULL) >= 0 ? "ok" : "MISSING",
           h->nbuttons, jumps, bad, kw, kt, kbad);
    return bad == 0 && kbad == 0;
}

int main(int argc, char **argv)
{
    int i, ok = 1, mode;

    if (argc < 3) {
        fprintf(stderr, "usage: hlptest --text|--check FILE...\n");
        return 2;
    }
    mode = strcmp(argv[1], "--text") == 0;
    for (i = 2; i < argc; i++) {
        uint32_t len;
        unsigned char *d = slurp(argv[i], &len);
        struct hlp h;
        int r;

        if (!d) { printf("%s: cannot read\n", argv[i]); ok = 0; continue; }
        r = hlp_open(&h, d, len);
        if (r < 0) { printf("%s: refused %d\n", argv[i], r); ok = 0; }
        else if (mode) text(&h);
        else if (!check(&h, argv[i])) ok = 0;
        if (r >= 0) hlp_close(&h);
        free(d);
    }
    return ok ? 0 : 1;
}
