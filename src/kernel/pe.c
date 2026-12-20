/*
 * pe.c - a Win32 PE image, read and laid out (Win32s stage 1).
 *
 * From the published Portable Executable format: an MZ stub whose word at
 * 3Ch points at "PE\0\0", the COFF header, the PE32 optional header with
 * its data directories, and the section table. Every offset read out of
 * the file is checked against the file, and every address written into
 * the program's memory against that memory, because a program is somebody
 * else's file.
 *
 * Only the 386 and only PE32: a Win32s program is 32-bit x86 by
 * definition, and PE32+ is 64-bit Windows, which Win32s never ran.
 */

#include "pe.h"

static const char *g_err = "";

#define FAIL(m) do { g_err = (m); return -2; } while (0)

const char *pe_error(void) { return g_err; }

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16
         | (uint32_t)p[3] << 24;
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

int pe_probe(const uint8_t *file, uint32_t len, struct pe_image *img)
{
    uint32_t pe, opt, optsz, ndd;
    const uint8_t *o;

    if (len < 0x40 || file[0] != 'M' || file[1] != 'Z') return -1;
    pe = rd32(file + 0x3C);
    if (pe > len - 24 || file[pe] != 'P' || file[pe + 1] != 'E'
        || file[pe + 2] || file[pe + 3])
        return -1;

    if (rd16(file + pe + 4) != 0x14C) FAIL("a PE that is not for the 386");
    img->nsect = (uint16_t)rd16(file + pe + 6);
    optsz = rd16(file + pe + 20);
    img->dll = (rd16(file + pe + 22) & 0x2000) ? 1 : 0;
    opt = pe + 24;
    if (optsz < 96 || opt + optsz > len) FAIL("a PE whose optional header is short");
    o = file + opt;
    if (rd16(o) != 0x10B) FAIL("a PE32+ image, which is 64-bit Windows");

    img->entry = rd32(o + 16);
    img->base = rd32(o + 28);
    if (rd32(o + 32) != 0x1000 && rd32(o + 32) < 0x200)
        FAIL("a PE whose sections are not page aligned");
    img->size = rd32(o + 56);
    img->headers = rd32(o + 60);
    img->subsystem = (uint16_t)rd16(o + 68);
    img->stack = rd32(o + 72);
    ndd = rd32(o + 92);
    if (ndd > 16 || 96 + ndd * 8 > optsz) FAIL("a PE with a malformed directory");
    img->export_rva = ndd > 0 ? rd32(o + 96) : 0;
    img->export_size = ndd > 0 ? rd32(o + 100) : 0;
    img->import_rva = ndd > 1 ? rd32(o + 104) : 0;
    img->import_size = ndd > 1 ? rd32(o + 108) : 0;
    img->rsrc_rva = ndd > 2 ? rd32(o + 112) : 0;
    img->rsrc_size = ndd > 2 ? rd32(o + 116) : 0;
    img->reloc_rva = ndd > 5 ? rd32(o + 136) : 0;
    img->reloc_size = ndd > 5 ? rd32(o + 140) : 0;
    img->sections = opt + optsz;
    if (img->sections + (uint32_t)img->nsect * 40 > len)
        FAIL("a PE whose section table runs off the file");
    if (!img->size || img->size > 0x10000000u) FAIL("a PE of no size or an impossible one");
    if (img->headers > img->size || img->headers > len)
        FAIL("a PE whose headers do not fit");
    return 0;
}

int pe_load(const uint8_t *file, uint32_t len, const struct pe_image *img,
            uint8_t *mem, uint32_t memsize, uint32_t at)
{
    uint32_t i, j, delta;

    if (at > memsize || img->size > memsize - at) FAIL("the image does not fit");
    for (i = 0; i < img->size; i++) mem[at + i] = 0;
    for (i = 0; i < img->headers; i++) mem[at + i] = file[i];

    for (i = 0; i < img->nsect; i++) {
        const uint8_t *s = file + img->sections + i * 40;
        uint32_t vsz = rd32(s + 8), va = rd32(s + 12);
        uint32_t rsz = rd32(s + 16), raw = rd32(s + 20), n;

        /* a virtual size of nought means the raw size, which is what a
           linker that does not fill it in meant */
        if (!vsz) vsz = rsz;
        n = rsz < vsz ? rsz : vsz;
        /* uninitialised data has no bytes in the file, however large the
           raw size: Microsoft's linker 2.x gave .bss its size there and a
           file offset of nought, which read literally is the headers and
           the code copied over memory the program counts on being zero -
           Photoshop 3's heap table. Windows reads nothing for it. */
        if (!raw || (rd32(s + 36) & 0xC0) == 0x80) n = 0;
        if (va > img->size || vsz > img->size - va)
            FAIL("a section lies outside the image");
        if (n && (raw > len || n > len - raw))
            FAIL("a section's bytes run off the file");
        for (j = 0; j < n; j++) mem[at + va + j] = file[raw + j];
    }

    delta = at - img->base;
    if (!delta) return 0;
    if (!img->reloc_rva || !img->reloc_size)
        FAIL("the image cannot go where it asked and carries no relocations");
    if (img->reloc_rva > img->size || img->reloc_size > img->size - img->reloc_rva)
        FAIL("the relocations lie outside the image");

    /* blocks of a page RVA and a size, then 16-bit entries: a type in the
       top four bits and an offset in the page in the rest */
    for (i = 0; i + 8 <= img->reloc_size;) {
        const uint8_t *b = mem + at + img->reloc_rva + i;
        uint32_t page = rd32(b), bsz = rd32(b + 4);

        if (bsz < 8 || bsz > img->reloc_size - i) FAIL("a relocation block is malformed");
        for (j = 8; j + 2 <= bsz; j += 2) {
            uint32_t e = rd16(b + j), type = e >> 12, off = page + (e & 0xFFF);

            if (type == 0) continue;            /* padding */
            if (type != 3) FAIL("a relocation of a kind a 386 image does not use");
            if (off > img->size - 4) FAIL("a relocation outside the image");
            wr32(mem + at + off, rd32(mem + at + off) + delta);
        }
        i += bsz;
    }
    return 0;
}

static int in_image(const struct pe_image *img, uint32_t rva, uint32_t n)
{
    return rva < img->size && n <= img->size - rva;
}

static const char *str_at(const uint8_t *mem, uint32_t at,
                          const struct pe_image *img, uint32_t rva)
{
    uint32_t i;

    if (!in_image(img, rva, 1)) return 0;
    for (i = rva; i < img->size; i++)
        if (!mem[at + i]) return (const char *)mem + at + rva;
    return 0;
}

int pe_imports(uint8_t *mem, uint32_t memsize, uint32_t at,
               const struct pe_image *img, pe_resolve_fn fn, void *ctx)
{
    uint32_t d, missing = 0;

    (void)memsize;
    if (!img->import_rva) return 0;
    for (d = img->import_rva; ; d += 20) {
        const uint8_t *e = mem + at + d;
        uint32_t ilt, iat, t;
        const char *dll;

        if (!in_image(img, d, 20)) { g_err = "the import table runs off the image"; return -1; }
        ilt = rd32(e);
        iat = rd32(e + 16);
        if (!rd32(e + 12) && !iat) break;
        dll = str_at(mem, at, img, rd32(e + 12));
        if (!dll) { g_err = "an import names no library"; return -1; }
        if (!ilt) ilt = iat;            /* an old linker's single table */

        for (t = 0; ; t += 4) {
            uint32_t v, addr;
            const char *name = 0;
            uint32_t ord = 0;

            if (!in_image(img, ilt + t, 4) || !in_image(img, iat + t, 4)) {
                g_err = "an import list runs off the image";
                return -1;
            }
            v = rd32(mem + at + ilt + t);
            if (!v) break;
            if (v & 0x80000000u) ord = v & 0xFFFF;
            else {
                name = str_at(mem, at, img, v + 2);
                if (!name) { g_err = "an import's name is outside the image"; return -1; }
            }
            if (fn(ctx, dll, name, ord, &addr) == 0) wr32(mem + at + iat + t, addr);
            else missing++;
        }
    }
    return (int)missing;
}

/*
 * The export directory: the module's name, an ordinal base, a table of
 * function RVAs indexed by ordinal minus that base, and two parallel
 * tables of names and the index each one names, sorted by name - which a
 * linear search does not need.
 */
int pe_export(const uint8_t *mem, uint32_t at, const struct pe_image *img,
              const char *name, uint32_t ordinal, uint32_t *rva)
{
    const uint8_t *e;
    uint32_t nfunc, nname, funcs, names, ords, base, idx, i, f;

    if (!img->export_rva || !in_image(img, img->export_rva, 40)) return -1;
    e = mem + at + img->export_rva;
    base = rd32(e + 16);
    nfunc = rd32(e + 20);
    nname = rd32(e + 24);
    funcs = rd32(e + 28);
    names = rd32(e + 32);
    ords = rd32(e + 36);
    if (!in_image(img, funcs, nfunc * 4)) return -1;

    if (name) {
        if (!in_image(img, names, nname * 4) || !in_image(img, ords, nname * 2))
            return -1;
        for (i = 0; i < nname; i++) {
            const char *n = str_at(mem, at, img, rd32(mem + at + names + i * 4));
            const char *a = name;

            if (!n) continue;
            while (*a && *a == *n) { a++; n++; }
            if (*a || *n) continue;
            idx = rd16(mem + at + ords + i * 2);
            break;
        }
        if (i == nname) return -1;
    } else {
        if (ordinal < base) return -1;
        idx = ordinal - base;
    }
    if (idx >= nfunc) return -1;
    f = rd32(mem + at + funcs + idx * 4);
    if (!f) return -1;
    if (f >= img->export_rva && f < img->export_rva + img->export_size) {
        g_err = "an export forwarded to another module";
        return -1;
    }
    *rva = f;
    return 0;
}

/*
 * The resource directory is a tree three levels deep - type, name,
 * language - each level a table of entries named by number or by a
 * counted UTF-16 string, every offset relative to the directory's start.
 * The high bit of an entry's offset says it leads to another table rather
 * than to the data.
 */
static int res_level(const uint8_t *mem, uint32_t at, const struct pe_image *img,
                     uint32_t table, uint32_t id, const char *str, uint32_t *next)
{
    const uint8_t *t;
    uint32_t named, ids, i, base = img->rsrc_rva;

    if (!in_image(img, base + table, 16)) return -1;
    t = mem + at + base + table;
    named = rd16(t + 12);
    ids = rd16(t + 14);
    if (!in_image(img, base + table + 16, (named + ids) * 8)) return -1;
    for (i = 0; i < named + ids; i++) {
        const uint8_t *e = t + 16 + i * 8;
        uint32_t nm = rd32(e), off = rd32(e + 4);

        if (!str && id && (nm & 0x80000000u)) continue;
        if (str) {
            const uint8_t *u;
            uint32_t len, k;

            if (!(nm & 0x80000000u)) continue;
            nm &= 0x7FFFFFFFu;
            if (!in_image(img, base + nm, 2)) continue;
            u = mem + at + base + nm;
            len = rd16(u);
            if (!in_image(img, base + nm + 2, len * 2)) continue;
            for (k = 0; k < len && str[k]; k++) {
                uint32_t c = rd16(u + 2 + 2 * k), d = (uint8_t)str[k];

                if (c >= 'a' && c <= 'z') c -= 32;
                if (d >= 'a' && d <= 'z') d -= 32;
                if (c != d) break;
            }
            if (k != len || str[k]) continue;
        } else if (id && nm != id) continue;
        *next = off;
        return 0;
    }
    return -1;
}

int pe_res_name(const uint8_t *mem, uint32_t at, const struct pe_image *img,
                uint32_t type, const char *tstr, uint32_t index,
                uint32_t *id, char *name, int max)
{
    uint32_t off, base = img->rsrc_rva, nm, n, k;
    const uint8_t *t, *e;

    if (!img->rsrc_rva) return -1;
    if (res_level(mem, at, img, 0, type, tstr, &off) || !(off & 0x80000000u)) return -1;
    off &= 0x7FFFFFFFu;
    if (!in_image(img, base + off, 16)) return -1;
    t = mem + at + base + off;
    n = rd16(t + 12) + rd16(t + 14);
    if (index >= n || !in_image(img, base + off + 16 + index * 8, 8)) return -1;
    e = t + 16 + index * 8;
    nm = rd32(e);
    *id = 0;
    if (max > 0) name[0] = 0;
    if (!(nm & 0x80000000u)) { *id = nm & 0xFFFF; return 0; }
    nm &= 0x7FFFFFFFu;
    if (!in_image(img, base + nm, 2)) return -1;
    n = rd16(mem + at + base + nm);
    if (!in_image(img, base + nm + 2, n * 2)) return -1;
    for (k = 0; k < n && (int)k < max - 1; k++)
        name[k] = (char)rd16(mem + at + base + nm + 2 + 2 * k);
    if (max > 0) name[k] = 0;
    return 0;
}

int pe_resource(const uint8_t *mem, uint32_t at, const struct pe_image *img,
                uint32_t type, const char *tstr, uint32_t name, const char *nstr,
                uint32_t *rva, uint32_t *size)
{
    uint32_t leaf;

    return pe_resource_leaf(mem, at, img, type, tstr, name, nstr, &leaf, rva, size);
}

int pe_resource_leaf(const uint8_t *mem, uint32_t at, const struct pe_image *img,
                     uint32_t type, const char *tstr, uint32_t name, const char *nstr,
                     uint32_t *leaf, uint32_t *rva, uint32_t *size)
{
    uint32_t off;
    const uint8_t *d;

    if (!img->rsrc_rva) return -1;
    if (res_level(mem, at, img, 0, type, tstr, &off) || !(off & 0x80000000u)) return -1;
    if (res_level(mem, at, img, off & 0x7FFFFFFFu, name, nstr, &off)
        || !(off & 0x80000000u)) return -1;
    if (res_level(mem, at, img, off & 0x7FFFFFFFu, 0, 0, &off) || (off & 0x80000000u))
        return -1;
    if (!in_image(img, img->rsrc_rva + off, 16)) return -1;
    d = mem + at + img->rsrc_rva + off;
    *leaf = img->rsrc_rva + off;
    *rva = rd32(d);
    *size = rd32(d + 4);
    return in_image(img, *rva, *size) ? 0 : -1;
}
