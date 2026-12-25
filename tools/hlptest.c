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
 *     build/hlptest --tables FILE.HLP    every table row, as hlpscan prints
 *                                        them
 *     build/hlptest --pictures FILE.HLP  every picture, as hlpscan prints
 *                                        them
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

            if (h->recs[r].type != 0x20 || !hlp_para(h, r, &g_p)) continue;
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

/* Every table row as hlpscan.py --tables prints it. */
static void tables(struct hlp *h)
{
    int r, i, j;

    for (r = 0; r < h->nrecs; r++) {
        char line[8192];
        int n = 0, cell = -1;

        if (h->recs[r].type != 0x23 || !hlp_para(h, r, &g_p)) continue;
        printf("T %d %d ", g_p.ncols, g_p.tkind);
        if (g_p.tkind == 0 || g_p.tkind == 2) printf("%d", g_p.minw);
        else printf("-");
        for (j = 0; j < g_p.ncols; j++)
            printf("%s%d,%d", j ? " " : " ", g_p.colw[j], g_p.gap[j]);
        printf("\n");
        for (i = 0; i <= g_p.nitems; i++) {
            struct hlp_item *it = i < g_p.nitems ? &g_p.items[i] : NULL;

            if (!it || it->kind == HI_CELL) {
                if (cell >= 0) {
                    struct hlp_cell *c = &g_p.cells[cell];
                    line[n] = 0;
                    printf("  C %d %d %d %d %d %d %d %d: %s\n", c->col,
                           c->above, c->below, c->lines, c->left, c->right,
                           c->first, c->ntabs, line);
                }
                if (!it) break;
                cell = it->n;
                n = 0;
                continue;
            }
            switch (it->kind) {
            case HI_TEXT:
                if (n + it->len < (int)sizeof(line) - 8) {
                    memcpy(line + n, it->s, it->len);
                    n += it->len;
                }
                break;
            case HI_PARA:  line[n++] = '|'; break;
            case HI_BREAK: memcpy(line + n, " / ", 3); n += 3; break;
            case HI_TAB:   line[n++] = '\t'; break;
            default: break;
            }
        }
    }
}

static int check(struct hlp *h, const char *path)
{
    int t, r, f, e, i, jumps = 0, bad = 0, kw, k, kbad = 0, kt = 0;
    int pics = 0, pbad = 0;

    for (t = 0; t < h->ntopics; t++) {
        hlp_topic_recs(h, t, &f, &e);
        for (r = f; r < e; r++) {
            if (!hlp_para(h, r, &g_p)) continue;
            for (i = 0; i < g_p.nitems; i++) {
                struct hlp_item *it = &g_p.items[i];
                if (it->kind == HI_PICTURE) {
                    pics++;
                    if (hlp_pictures(h, it->n) < 1) pbad++;
                    continue;
                }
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
           "jumps %d unresolved %d, keywords %d topics %d unresolved %d, "
           "pictures %d unresolved %d\n",
           path, h->title, h->ntopics, h->nrecs,
           hlp_find(h, h->contents, NULL) >= 0 ? "ok" : "MISSING",
           h->nbuttons, jumps, bad, kw, kt, kbad, pics, pbad);
    return bad == 0 && kbad == 0 && pbad == 0;
}

static uint32_t fnv(const uint8_t *b, uint32_t n)
{
    uint32_t h = 0x811C9DC5u, i;
    for (i = 0; i < n; i++) h = (h ^ b[i]) * 0x01000193u;
    return h;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
           | (uint32_t)p[3] << 24;
}

/* Every picture, in the form hlpscan.py --pictures prints. A DDB is
   turned back over to be hashed, the reader having made it a DIB. */
static void pictures(struct hlp *h)
{
    int n, i, k;

    for (n = 0; n < 10000; n++) {
        int cnt = hlp_pictures(h, n);
        for (i = 0; i < cnt; i++) {
            struct hlp_pic pc;
            if (!hlp_picture(h, n, i, &pc)) {
                printf("|bm%d.%d UNREADABLE\n", n, i);
                continue;
            }
            if (pc.kind == HLP_PIC_METAFILE) {
                printf("|bm%d.%d metafile mode %d %dx%d %u bytes %08x %d hot\n",
                       n, i, pc.mapmode, pc.width, pc.height,
                       pc.mf_words * 2,
                       fnv((const uint8_t *)pc.mf, pc.mf_words * 2), pc.nhot);
            } else {
                uint32_t ncol = rd32(pc.dib + 32);
                uint32_t row = ((uint32_t)pc.width * pc.bits + 31) / 32 * 4;
                const uint8_t *px = pc.dib + 40 + 4 * ncol;
                uint32_t ph, pd;
                if (pc.type == 6) {
                    ph = fnv(pc.dib + 40, 4 * ncol);
                    pd = fnv(px, row * (uint32_t)pc.height);
                } else {
                    uint32_t srow = ((uint32_t)pc.width + 15) / 16 * 2, y;
                    uint8_t *t = malloc(srow * (uint32_t)pc.height);
                    for (y = 0; y < (uint32_t)pc.height; y++)
                        memcpy(t + y * srow,
                               px + ((uint32_t)pc.height - 1 - y) * row, srow);
                    ncol = 0;
                    ph = fnv(NULL, 0);
                    pd = fnv(t, srow * (uint32_t)pc.height);
                    free(t);
                }
                printf("|bm%d.%d type %d %dx%d dpi %dx%d %d bits %u colours "
                       "%08x %08x %d hot\n", n, i, pc.type, pc.width,
                       pc.height, pc.xdpi, pc.ydpi, pc.bits, ncol, ph, pd,
                       pc.nhot);
            }
            for (k = 0; k < pc.nhot; k++)
                printf("  hot %02x %d,%d %dx%d %08x %s\n", pc.hot[k].cmd,
                       pc.hot[k].x, pc.hot[k].y, pc.hot[k].w, pc.hot[k].h,
                       pc.hot[k].hash, pc.hot[k].ctx);
            hlp_picture_free(&pc);
        }
    }
}

int main(int argc, char **argv)
{
    int i, ok = 1, mode;

    if (argc < 3) {
        fprintf(stderr, "usage: hlptest --text|--pictures|--tables|--check FILE...\n");
        return 2;
    }
    mode = strcmp(argv[1], "--text") == 0 ? 1
         : strcmp(argv[1], "--pictures") == 0 ? 2
         : strcmp(argv[1], "--tables") == 0 ? 3 : 0;
    for (i = 2; i < argc; i++) {
        uint32_t len;
        unsigned char *d = slurp(argv[i], &len);
        struct hlp h;
        int r;

        if (!d) { printf("%s: cannot read\n", argv[i]); ok = 0; continue; }
        r = hlp_open(&h, d, len);
        if (r < 0) { printf("%s: refused %d\n", argv[i], r); ok = 0; }
        else if (mode == 1) text(&h);
        else if (mode == 2) pictures(&h);
        else if (mode == 3) tables(&h);
        else if (!check(&h, argv[i])) ok = 0;
        if (r >= 0) hlp_close(&h);
        free(d);
    }
    return ok ? 0 : 1;
}
