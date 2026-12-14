/*
 * rt21.c - Indeo Video 2.1 (RT21), decoded as Intel's own IR21_R.DLL
 * decodes it. See include/rt21.h and docs/notes/indeo2.md; every rule
 * here names the driver address it was read at.
 */
#include "rt21.h"

static const char *g_err = "";
#define FAIL(m) do { g_err = (m); return -1; } while (0)

const char *rt21_error(void) { return g_err; }

/* ---- the tables -------------------------------------------------- */

#define NSYM 143                /* symbols in the code (seg1:1ECE)    */

static int     g_loaded;
static uint8_t g_nbits[8];      /* bits after each class's prefix     */
static uint16_t g_cum[8];       /* symbols up to the end of each class */
static uint8_t g_sym[NSYM];     /* 1..127 a pair, 129..144 a run       */
static int16_t g_key[4][128][2]; /* the key-frame deltas, four tables  */

int rt21_tables_loaded(void) { return g_loaded; }

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
         | (uint32_t)p[3] << 24;
}

/*
 * The code (seg1:1D9A, 1E7E, 1ECE): eight words of class widths, eight
 * of cumulative counts, eight of code lengths, then the symbols, each
 * doubled. A code of class k is k one bits, a zero, and n[k] bits of
 * index; its length is k + 1 + n[k], at most 14 (the lookup's width).
 */
static int code_at(const uint8_t *p)
{
    uint32_t k, cum = 0, i;
    uint8_t seen[160];
    int last_pair = 0, last_run = 128;

    for (k = 0; k < 8; k++) {
        uint32_t n = rd16(p + 2 * k), c = rd16(p + 16 + 2 * k);
        uint32_t l = rd16(p + 32 + 2 * k);

        if (n < 1 || n > 13 || l != k + 1 + n || l > 14) return 0;
        cum += 1u << n;
        if (c != cum) return 0;
    }
    if (cum < NSYM) return 0;
    for (i = 0; i < 160; i++) seen[i] = 0;
    for (i = 0; i < NSYM; i++) {
        uint32_t w = rd16(p + 48 + 2 * i), s = w / 2;

        if ((w & 1) || s < 1 || s > 144 || s == 128 || seen[s]) return 0;
        seen[s] = 1;
        /* pairs in table order, runs in length order: the one ordering
           the symbols carry is where the runs sit among the pairs */
        if (s < 128) { if ((int)s < last_pair) return 0; last_pair = (int)s; }
        else { if ((int)s < last_run) return 0; last_run = (int)s; }
    }
    return 1;
}

/*
 * A key-frame table (segments 3 to 6): 128 pairs of words, each 80h
 * plus a delta; the first and last pairs zero, and between them groups
 * the four-fold symmetry makes - a diagonal (a, a) and its negation, or
 * (a, b), (-a, -b), (b, a), (-b, -a).
 */
static int table_at(const uint8_t *p)
{
    uint32_t i;
    int d[128][2];

    for (i = 0; i < 128; i++) {
        uint32_t a = rd16(p + 4 * i), b = rd16(p + 4 * i + 2);

        if (a > 0xFF || b > 0xFF) return 0;
        d[i][0] = (int)a - 0x80;
        d[i][1] = (int)b - 0x80;
    }
    if (d[0][0] || d[0][1] || d[127][0] || d[127][1]) return 0;
    for (i = 1; i < 127;) {
        int a = d[i][0], b = d[i][1];

        if (a == 0 && b == 0) return 0;
        if (a == b) {
            if (i + 1 >= 127 || d[i + 1][0] != -a || d[i + 1][1] != -b) return 0;
            i += 2;
        } else {
            if (i + 3 >= 127 || d[i + 1][0] != -a || d[i + 1][1] != -b
                || d[i + 2][0] != b || d[i + 2][1] != a
                || d[i + 3][0] != -b || d[i + 3][1] != -a) return 0;
            i += 4;
        }
    }
    return i == 127;
}

/*
 * Tables 1 to 3 are one set of real values B with table k the
 * truncation of B * 2^(k/4), table 0 being B truncated, and 127 where
 * that would pass it - worked out from the driver's own tables, which
 * fit no other scale. Checked in millionths: an interval of B for each
 * coordinate, from every table, that has to be non-empty.
 */
#define E12 1000000000000LL
static const int64_t S4[4] = { 1000000, 1189207, 1414214, 1681793 };

static int64_t div_floor(int64_t a, int64_t b)
{
    int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

static int scales_ok(int16_t t[4][128][2])
{
    uint32_t i, c, k;

    for (i = 0; i < 128; i++)
        for (c = 0; c < 2; c++) {
            int64_t lo = -E12, hi = E12;

            for (k = 0; k < 4; k++) {
                int64_t v = t[k][i][c], l, h;

                if (v >= 127) { l = div_floor(127 * E12, S4[k]); h = hi; }
                else if (v <= -127) { l = lo; h = -div_floor(127 * E12, S4[k]); }
                else if (v > 0) { l = div_floor(v * E12, S4[k]);
                                  h = div_floor((v + 1) * E12, S4[k]) + 1; }
                else if (v < 0) { l = div_floor((v - 1) * E12, S4[k]);
                                  h = div_floor(v * E12, S4[k]) + 1; }
                else { l = -div_floor(E12, S4[k]) - 1;
                       h = div_floor(E12, S4[k]) + 1; }
                if (l > lo) lo = l;
                if (h < hi) hi = h;
            }
            if (lo > hi) return 0;
        }
    return 1;
}

int rt21_tables(const uint8_t *dll, uint32_t len)
{
    static int16_t t[4][128][2];
    uint32_t o, code = 0, ncode = 0, ntab = 0, at[8], i, k, j;

    for (o = 0; o + 48 + 2 * NSYM <= len; o += 2)
        if (code_at(dll + o)) { code = o; ncode++; }
    if (ncode != 1)
        FAIL(ncode ? "IR21_R.DLL has more than one thing shaped like its code"
                   : "no Indeo 2.1 code in this IR21_R.DLL");
    for (o = 0; o + 512 <= len; o += 2)
        if (dll[o] == 0x80 && dll[o + 1] == 0 && table_at(dll + o)) {
            if (ntab < 8) at[ntab] = o;
            ntab++;
        }
    if (ntab != 4) FAIL("not the four Indeo 2.1 delta tables in this IR21_R.DLL");

    /* in order of size: table k's first diagonal grows with k */
    for (i = 0; i < 4; i++)
        for (j = i + 1; j < 4; j++)
            if (rd16(dll + at[j] + 4) < rd16(dll + at[i] + 4)) {
                uint32_t x = at[i]; at[i] = at[j]; at[j] = x;
            }
    for (k = 0; k < 4; k++)
        for (i = 0; i < 128; i++) {
            t[k][i][0] = (int16_t)(rd16(dll + at[k] + 4 * i) - 0x80);
            t[k][i][1] = (int16_t)(rd16(dll + at[k] + 4 * i + 2) - 0x80);
        }
    if (!scales_ok(t))
        FAIL("an IR21_R.DLL whose delta tables are not one set at four scales");

    for (k = 0; k < 8; k++) {
        g_nbits[k] = (uint8_t)rd16(dll + code + 2 * k);
        g_cum[k] = rd16(dll + code + 16 + 2 * k);
    }
    for (i = 0; i < NSYM; i++) g_sym[i] = (uint8_t)(rd16(dll + code + 48 + 2 * i) / 2);
    for (k = 0; k < 4; k++)
        for (i = 0; i < 128; i++) {
            g_key[k][i][0] = t[k][i][0];
            g_key[k][i][1] = t[k][i][1];
        }
    g_loaded = 1;
    return 0;
}

/* ---- decoding ---------------------------------------------------- */

struct bits {
    const uint8_t *p;
    uint32_t len, pos;
    int over;
};

static uint32_t bit(struct bits *b)
{
    uint32_t i = b->pos >> 3, v;

    if (i >= b->len) { b->over = 1; return 0; }
    v = (uint32_t)(b->p[i] >> (b->pos & 7)) & 1;
    b->pos++;
    return v;
}

/* One symbol (seg2:0032): read least significant bit first. */
static int symbol(struct bits *b)
{
    uint32_t k = 0, j = 0, n, idx;

    while (bit(b)) {
        if (++k > 7 || b->over) return -1;
    }
    for (n = 0; n < g_nbits[k]; n++) j = j * 2 + bit(b);
    idx = (k ? g_cum[k - 1] : 0) + j;
    if (b->over || idx >= NSYM) return -1;
    return g_sym[idx];
}

static uint8_t clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* The inter-frame delta (seg1:1FE6): three quarters of the key-frame
   one, truncated toward zero as the driver's C does it - where ffmpeg
   rounds down, which is the one place the two decode differently. */
static int inter(int d, int like_ffmpeg)
{
    int t = 3 * d;

    if (like_ffmpeg) return t >> 2;
    return t / 4;
}

/*
 * A plane (seg2:0000 for a key frame, seg2:0129 for the rest): pairs of
 * pixels along the rows. A key frame's first row takes the table's
 * values as pixels and a run as grey; every later pixel is the one a
 * row above plus the delta, and a run copies. An inter frame adds the
 * smaller deltas to the picture already there and a run leaves it.
 */
static int plane(struct bits *b, uint8_t *buf, uint32_t w, uint32_t h,
                 int key, int16_t (*tab)[2], int like_ffmpeg)
{
    uint32_t n = w * h, i = 0, end = n, off = 0;
    int row0 = key;

    while (i < end) {
        int s = symbol(b);
        uint32_t c, x;

        if (s < 0) FAIL("an RT21 frame that runs off its end");
        if (row0 && i >= w) {
            /* the driver's second loop reads the row above at the
               distance its first loop ended at (seg2:0089) */
            row0 = 0;
            off = i;
            end = i + n - w;
        }
        if (s > 128) {
            c = (uint32_t)(s - 128) * 2;
            if (key)
                for (x = i; x < i + c && x < n; x++)
                    buf[x] = row0 ? 0x80 : buf[x - off];
            i += c;
            continue;
        }
        if (s == 128) FAIL("an RT21 symbol past the delta table");
        for (x = 0; x < 2 && i + x < n; x++) {
            int d = tab[s][x];

            if (!key) buf[i + x] = clamp8(buf[i + x] + inter(d, like_ffmpeg));
            else if (row0) buf[i + x] = (uint8_t)(0x80 + d);
            else buf[i + x] = clamp8(buf[i + x - off] + d);
        }
        i += 2;
    }
    return 0;
}

uint32_t rt21_size(uint32_t w, uint32_t h)
{
    if (!w || !h || w > RT21_MAXW || h > RT21_MAXH || (w & 3) || (h & 3)) return 0;
    return w * h + 2 * (w / 4) * (h / 4);
}

int rt21_init(struct rt21 *s, void *mem, uint32_t w, uint32_t h)
{
    uint8_t *m = (uint8_t *)mem;
    uint32_t i, size = rt21_size(w, h);

    if (!size) FAIL("an RT21 picture of a size this decoder does not take");
    s->w = w; s->h = h;
    s->cw = w / 4; s->ch = h / 4;
    s->y = m;
    s->v = m + w * h;
    s->u = s->v + s->cw * s->ch;
    for (i = 0; i < size; i++) m[i] = i < w * h ? 0 : 0x80;
    s->like_ffmpeg = 0;
    return 0;
}

int rt21_frame(struct rt21 *s, const uint8_t *p, uint32_t len)
{
    struct bits b;
    uint32_t idx;
    int key;

    if (len <= 0x30) return 0;          /* a repeat of the frame before */
    /* the header's own check (seg1:0D0D), as Indeo 3's - which the
       driver fails with -100 and nothing decoded, where ffmpeg decodes
       the frame: a film can carry frames whose word at 6 is set and
       left out of the check */
    if (!s->like_ffmpeg
        && (rd32(p) ^ rd32(p + 4) ^ rd32(p + 12) ^ 0x46524D48u) != rd32(p + 8))
        FAIL("an RT21 frame whose header does not check");
    if (!g_loaded) FAIL("RT21 needs the tables in IR21_R.DLL, and there is none here");
    key = (rd16(p + 0x12) & 4) != 0;
    idx = rd16(p + 0x22);
    if (idx > 3) FAIL("an RT21 frame asking for a fifth delta table");
    b.p = p + 0x30; b.len = len - 0x30; b.pos = 0; b.over = 0;
    /* Y, then V and U with the table of half the index (seg1:1958) */
    if (plane(&b, s->y, s->w, s->h, key, g_key[idx], s->like_ffmpeg)) return -1;
    if (plane(&b, s->v, s->cw, s->ch, key, g_key[idx >> 1], s->like_ffmpeg)) return -1;
    if (plane(&b, s->u, s->cw, s->ch, key, g_key[idx >> 1], s->like_ffmpeg)) return -1;
    return 0;
}

void rt21_planes(const struct rt21 *s, uint8_t *y, uint8_t *v, uint8_t *u)
{
    uint32_t i;

    for (i = 0; i < s->w * s->h; i++) y[i] = s->y[i];
    for (i = 0; i < s->cw * s->ch; i++) { v[i] = s->v[i]; u[i] = s->u[i]; }
}

/* ---- the boot check ---------------------------------------------- */

/*
 * Everything here is made up, so that the check carries none of
 * Intel's numbers: a code of our own widths and order, a delta set of
 * our own, and an 8 by 4 picture whose every pixel is worked out on
 * paper.
 */
static uint8_t g_img[3000];

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static uint32_t make_image(void)
{
    static const uint8_t nb[8] = { 2, 2, 3, 3, 4, 4, 5, 6 };
    uint32_t n = 0, k, i, cum = 0, s;
    int64_t base[31][2];

    for (i = 0; i < 40; i++) g_img[n++] = (uint8_t)(0x51 + i);
    for (k = 0; k < 8; k++) { cum += 1u << nb[k]; put16(g_img + n + 2 * k, nb[k]);
                              put16(g_img + n + 16 + 2 * k, cum);
                              put16(g_img + n + 32 + 2 * k, k + 1 + nb[k]); }
    n += 48;
    /* symbols: pair 1, run 1, pair 2, then pairs 3 to 127, runs 2 to 16 */
    put16(g_img + n, 2 * 1); put16(g_img + n + 2, 2 * 129); put16(g_img + n + 4, 2 * 2);
    for (s = 3, i = 3; s <= 127; s++, i++) put16(g_img + n + 2 * i, 2 * s);
    for (s = 130; s <= 144; s++, i++) put16(g_img + n + 2 * i, 2 * s);
    n += 2 * NSYM;
    for (i = 0; i < 30; i++) g_img[n++] = (uint8_t)(0x31 + i);
    /* a base of our own, in millionths: a diagonal of 5.2, then 31
       groups of four */
    for (i = 0; i < 31; i++) {
        base[i][0] = (int64_t)(-2000000 + 1700000 * (int64_t)i);
        base[i][1] = (int64_t)(4300000 + 2900000 * (int64_t)i);
    }
    for (k = 0; k < 4; k++) {
        uint8_t *t = g_img + n;
        uint32_t e = 1;
        int64_t dd = 5200000 * S4[k] / 1000000;

        #define T(v) ((v) >= 127000000 ? 127 : (v) <= -127000000 ? -127 : (int)((v) / 1000000))
        put16(t, 0x80); put16(t + 2, 0x80);
        put16(t + 4 * e, (uint32_t)(0x80 + T(dd))); put16(t + 4 * e + 2, (uint32_t)(0x80 + T(dd))); e++;
        put16(t + 4 * e, (uint32_t)(0x80 - T(dd))); put16(t + 4 * e + 2, (uint32_t)(0x80 - T(dd))); e++;
        for (i = 0; i < 31; i++) {
            int a = T(base[i][0] * S4[k] / 1000000), b = T(base[i][1] * S4[k] / 1000000);

            put16(t + 4 * e, (uint32_t)(0x80 + a)); put16(t + 4 * e + 2, (uint32_t)(0x80 + b)); e++;
            put16(t + 4 * e, (uint32_t)(0x80 - a)); put16(t + 4 * e + 2, (uint32_t)(0x80 - b)); e++;
            put16(t + 4 * e, (uint32_t)(0x80 + b)); put16(t + 4 * e + 2, (uint32_t)(0x80 + a)); e++;
            put16(t + 4 * e, (uint32_t)(0x80 - b)); put16(t + 4 * e + 2, (uint32_t)(0x80 - a)); e++;
        }
        #undef T
        put16(t + 4 * 127, 0x80); put16(t + 4 * 127 + 2, 0x80);
        n += 512;
        for (i = 0; i < 6; i++) g_img[n++] = (uint8_t)(0x11 + i);
    }
    return n;
}

struct bw { uint8_t *p; uint32_t pos; };

static void putbits(struct bw *w, uint32_t code, uint32_t len)
{
    uint32_t i;

    for (i = 0; i < len; i++) {           /* the first bit is code's top */
        uint32_t v = (code >> (len - 1 - i)) & 1;

        w->p[w->pos >> 3] = (uint8_t)(w->p[w->pos >> 3] | v << (w->pos & 7));
        w->pos++;
    }
}

/* Class 0, three bits: a zero then two of index. Index 0 is pair 1
   (+5, +5), 1 a run of one pair, 2 pair 2 (-5, -5). */
#define P1  0u
#define R1  1u
#define P2  2u

static uint32_t make_frame(uint8_t *f, int key, const uint32_t *codes, uint32_t n)
{
    struct bw w;
    uint32_t i, len;

    for (i = 0; i < 0x30 + 16; i++) f[i] = 0;
    w.p = f + 0x30; w.pos = 0;
    for (i = 0; i < n; i++) putbits(&w, codes[i], 3);
    len = 0x30 + (w.pos + 7) / 8;
    f[0] = key ? 0 : 1;
    f[0x12] = key ? 4 : 0;
    f[0x0C] = (uint8_t)(len - 0x30);
    {
        uint32_t c = rd32(f) ^ rd32(f + 4) ^ rd32(f + 12) ^ 0x46524D48u;
        f[8] = (uint8_t)c; f[9] = (uint8_t)(c >> 8);
        f[10] = (uint8_t)(c >> 16); f[11] = (uint8_t)(c >> 24);
    }
    return len;
}

int rt21_selftest_bits(void)
{
    static uint8_t mem[96], f[96];
    static struct rt21 s;
    /* An 8 by 8 picture, chroma 2 by 2 - the driver decodes a symbol
       before it tests the end, so a plane needs a second row.
       Key: Y row 0 pair 1 x4 (133), row 1 pair 2 x4 (128), row 2 runs
       (copied, 128), row 3 pair 1 x4 (133), rows 4 to 7 runs (133);
       V pair 2 (123) then a run (123); U a run (grey, 128) then pair 1
       (133). */
    static const uint32_t kf[] = { P1, P1, P1, P1, P2, P2, P2, P2,
                                   R1, R1, R1, R1, P1, P1, P1, P1,
                                   R1, R1, R1, R1, R1, R1, R1, R1,
                                   R1, R1, R1, R1, R1, R1, R1, R1,
                                   P2, R1, R1, P1 };
    /* Inter: Y rows 0 and 1 pair 2 (-5, three quarters: -3, or -4 by
       floor), the rest runs; V pair 1 (+3) then a run; U two runs. */
    static const uint32_t pf[] = { P2, P2, P2, P2, P2, P2, P2, P2,
                                   R1, R1, R1, R1, R1, R1, R1, R1,
                                   R1, R1, R1, R1, R1, R1, R1, R1,
                                   R1, R1, R1, R1, R1, R1, R1, R1,
                                   P1, R1, R1, R1 };
    uint32_t n, i, len;
    int score = 0, ok, pass;

    /* table 2's diagonal moved to (9, 9) and (-9, -9): still symmetric,
       so only the four scales can refuse it */
    n = make_image();
    {
        uint8_t *t2 = g_img + 40 + 48 + 2 * NSYM + 30 + 2 * (512 + 6), keep[8];

        for (i = 0; i < 8; i++) keep[i] = t2[4 + i];
        put16(t2 + 4, 0x89); put16(t2 + 6, 0x89);
        put16(t2 + 8, 0x77); put16(t2 + 10, 0x77);
        if (rt21_tables(g_img, n) != 0 && !g_loaded) score |= 1;
        for (i = 0; i < 8; i++) t2[4 + i] = keep[i];
    }
    if (rt21_tables(g_img, n) == 0 && g_loaded && g_key[0][1][0] == 5
        && g_key[3][1][0] == 8) score |= 2;

    for (pass = 0; pass < 2; pass++) {
        if (rt21_init(&s, mem, 8, 8)) break;
        s.like_ffmpeg = pass;
        len = make_frame(f, 1, kf, sizeof(kf) / 4);
        if (rt21_frame(&s, f, len) == 0 && pass == 0) score |= 4;
        if (pass == 0) {
            ok = 1;
            for (i = 0; i < 64; i++)
                if (s.y[i] != (i >= 8 && i < 24 ? 128 : 133)) ok = 0;
            if (ok) score |= 8;
            if (s.v[0] == 123 && s.v[3] == 123 && s.u[0] == 128 && s.u[1] == 128
                && s.u[2] == 133 && s.u[3] == 133) score |= 16;
        }
        len = make_frame(f, 0, pf, sizeof(pf) / 4);
        if (rt21_frame(&s, f, len) != 0) continue;
        ok = 1;
        for (i = 0; i < 64; i++) {
            int want = i >= 8 && i < 24 ? 128 : 133;

            if (i < 16) want += pass ? -4 : -3;
            if (s.y[i] != want) ok = 0;
        }
        if (ok) score |= pass ? 128 : 32;
        if (pass == 0 && s.v[0] == 126 && s.v[2] == 123 && s.u[0] == 128
            && s.u[2] == 133) score |= 64;
    }
    g_loaded = 0;                          /* a real driver's, or none */
    return score;
}

void kprintf(const char *fmt, ...);        /* serial.h; the host tools define it */

void rt21_selftest(void)
{
    int b = rt21_selftest_bits();

    kprintf("rt21: selftest %s, %d of 255\n", b == 255 ? "OK" : "WRONG", b);
}
