/*
 * le.c - the LE format a 32-bit DOS extender's program is, read and loaded.
 *
 * Milestone 18.3, which 18.2 sized: every 32-bit game in the set it
 * measured is DOS/4GW over a Watcom LE, so this is one format and one
 * loader rather than a family of them. The format is the public one - the
 * header, the object table, the object page map and the fixup page and
 * record tables - and what this reads of it was settled against DOOM's and
 * Descent's own files before a line was written:
 *
 *     DOOM.EXE     3 objects   108 pages   12104 fixups, all but one a
 *                                          32-bit offset
 *     DCNTSHR.EXE  2 objects   160 pages   20907 fixups, one a selector
 *
 * **THE LE IS NOT AT THE FRONT OF THE FILE.** A bound DOS/4GW program is a
 * real-mode stub, then a chain of Rational's "BW" images, then the program
 * exactly as Watcom linked it - its own MZ stub with e_lfanew pointing at
 * the LE. The data-page offset in the LE header is relative to THAT inner
 * image, not to the file: DOOM's LE is at 0x27ACC and its pages at the
 * inner image's 0x1CE00, which is 0x25214 + 0x1CE00 in the file. Found
 * the same way in both files - 0x28B8 bytes of inner stub in each - and
 * found by looking backwards from the LE for an MZ whose e_lfanew lands
 * on it, rather than by parsing a chain no document on hand describes.
 *
 * **ONE PAGE MAP ENTRY IS FOUR BYTES, THE PAGE NUMBER BIG-END FIRST**:
 * DOOM's run 00 00 01 00, 00 00 02 00 and on to 00 00 6C 00, which is 1
 * to 108 in the top three bytes with flags of zero in the fourth.
 *
 * And the fixups. A record may straddle a page boundary - its source
 * offset is then negative in the second page's list, or runs past 4096 in
 * the first's - and it is in both lists. Every kind applied here is
 * computed from scratch rather than added to what is there, so applying
 * it twice writes the same bytes twice; an additive record is refused,
 * there being none in either file.
 */

#include "le.h"
#include "serial.h"

static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* An LE header we can believe: byte and word order zero, a 286 to 486. */
static int le_at(const uint8_t *f, uint32_t len, uint32_t at)
{
    uint16_t cpu;

    if (at + 0xB0 > len) return 0;
    if (f[at] != 'L' || f[at + 1] != 'E' || f[at + 2] || f[at + 3]) return 0;
    cpu = u16(f + at + 8);
    return cpu >= 1 && cpu <= 3;
}

int le_probe(const uint8_t *f, uint32_t len, struct le_image *img)
{
    uint32_t at, ot, i, k;
    const uint8_t *h;

    if (len < 0x40 || f[0] != 'M' || f[1] != 'Z') return -1;

    img->le = 0;
    at = u32(f + 0x3C);
    if (at < len && le_at(f, len, at)) img->le = at;
    for (at = 0x40; !img->le && at + 4 < len; at++)
        if (f[at] == 'L' && f[at + 1] == 'E' && le_at(f, len, at)) img->le = at;
    if (!img->le) return -1;

    /* The inner image: an MZ behind the LE whose e_lfanew lands on it. */
    img->inner = 0;
    for (k = 0x40; k <= img->le && k <= 0x100000; k++) {
        uint32_t mz = img->le - k;
        if (f[mz] == 'M' && f[mz + 1] == 'Z' && mz + 0x40 <= len
            && u32(f + mz + 0x3C) == k) {
            img->inner = mz;
            break;
        }
    }

    h = f + img->le;
    if (u32(h + 0x28) != 4096) {
        kprintf("le: page size %u, only 4096 is read\n", u32(h + 0x28));
        return -1;
    }
    img->nobj = (int)u32(h + 0x44);
    if (img->nobj < 1 || img->nobj > LE_MAX_OBJECTS) {
        kprintf("le: %d objects\n", img->nobj);
        return -1;
    }
    ot = img->le + u32(h + 0x40);
    if (ot + 24u * (uint32_t)img->nobj > len) return -1;
    for (i = 0; i < (uint32_t)img->nobj; i++) {
        const uint8_t *o = f + ot + 24 * i;
        img->obj[i].vsize = u32(o);
        img->obj[i].base  = u32(o + 4);
        img->obj[i].flags = u32(o + 8);
        img->obj[i].code  = (u32(o + 8) & 0x0004) != 0;
        img->obj[i].big   = (u32(o + 8) & 0x2000) != 0;
    }
    img->fixups = 0;
    return 0;
}

int le_load(const uint8_t *f, uint32_t len, struct le_image *img,
            uint8_t *mem, uint32_t memlen, uint32_t at,
            uint16_t code_sel, uint16_t data_sel)
{
    const uint8_t *h = f + img->le;
    uint32_t npages = u32(h + 0x14);
    uint32_t last   = u32(h + 0x2C);
    uint32_t ot     = img->le + u32(h + 0x40);
    uint32_t pm     = img->le + u32(h + 0x48);
    uint32_t fpt    = img->le + u32(h + 0x68);
    uint32_t frt    = img->le + u32(h + 0x6C);
    uint32_t data   = img->inner + u32(h + 0x80);
    uint32_t pagebase[256];
    uint32_t i, p;

    if (npages > 256 || pm + 4 * npages > len || fpt + 4 * (npages + 1) > len) {
        kprintf("le: %u pages\n", npages);
        return -1;
    }

    /* Where each object goes, and which loaded page each page map slot is. */
    img->end = at;
    for (i = 0; i < (uint32_t)img->nobj; i++) {
        const uint8_t *o = f + ot + 24 * i;
        uint32_t first = u32(o + 12), count = u32(o + 16);
        uint32_t base  = at + img->obj[i].base;

        if ((uint64_t)base + img->obj[i].vsize > memlen) {
            kprintf("le: object %u does not fit at 0x%x\n", i + 1, base);
            return -1;
        }
        img->obj[i].base = base;
        {
            uint32_t z;
            for (z = 0; z < img->obj[i].vsize; z++) mem[base + z] = 0;
        }
        for (p = 0; p < count; p++) {
            uint32_t slot = first - 1 + p;
            const uint8_t *e;
            uint32_t page, src, n, z;

            if (slot >= npages) return -1;
            e = f + pm + 4 * slot;
            page = (uint32_t)e[0] << 16 | (uint32_t)e[1] << 8 | e[2];
            if (page == 0 || page > npages || e[3] != 0) {
                kprintf("le: page map slot %u is page %u flags %u\n",
                        slot, page, (uint32_t)e[3]);
                return -1;
            }
            pagebase[slot] = base + p * 4096;
            src = data + (page - 1) * 4096;
            n = page == npages ? last : 4096;
            if (p * 4096 + n > img->obj[i].vsize) n = img->obj[i].vsize - p * 4096;
            if (src + n > len) return -1;
            for (z = 0; z < n; z++) mem[base + p * 4096 + z] = f[src + z];
        }
        if (base + img->obj[i].vsize > img->end)
            img->end = base + img->obj[i].vsize;
    }

    /* The fixups, page by page. */
    for (p = 0; p < npages; p++) {
        uint32_t a = frt + u32(f + fpt + 4 * p);
        uint32_t b = frt + u32(f + fpt + 4 * (p + 1));

        while (a < b) {
            uint8_t src, fl;
            uint32_t nsrc = 1, s, obj, tofs = 0, value;
            int16_t offs[1] = { 0 };
            const uint8_t *list = 0;

            if (a + 2 > len) return -1;
            src = f[a]; fl = f[a + 1]; a += 2;
            if ((fl & 3) != 0) {
                kprintf("le: fixup target type %u, only internal is read\n",
                        (uint32_t)(fl & 3));
                return -1;
            }
            if (fl & 0x04) {
                kprintf("le: an additive fixup\n");
                return -1;
            }
            if (src & 0x20) { nsrc = f[a]; a += 1; }
            else            { offs[0] = (int16_t)u16(f + a); a += 2; }
            if (fl & 0x40) { obj = u16(f + a); a += 2; }
            else           { obj = f[a]; a += 1; }
            if ((src & 0x0F) != 2) {
                if (fl & 0x10) { tofs = u32(f + a); a += 4; }
                else           { tofs = u16(f + a); a += 2; }
            }
            if (src & 0x20) { list = f + a; a += 2 * nsrc; }
            if (obj < 1 || obj > (uint32_t)img->nobj) return -1;

            value = img->obj[obj - 1].base + tofs;

            for (s = 0; s < nsrc; s++) {
                int32_t off = list ? (int16_t)u16(list + 2 * s) : offs[0];
                int64_t site = (int64_t)pagebase[p] + off;
                uint16_t sel = img->obj[obj - 1].code ? code_sel : data_sel;
                uint8_t *w;

                if (site < 0 || site + 6 > memlen) return -1;
                w = mem + site;
                switch (src & 0x0F) {
                case 0x07:                      /* 32-bit offset          */
                    w[0] = (uint8_t)value; w[1] = (uint8_t)(value >> 8);
                    w[2] = (uint8_t)(value >> 16); w[3] = (uint8_t)(value >> 24);
                    break;
                case 0x05:                      /* 16-bit offset          */
                    w[0] = (uint8_t)value; w[1] = (uint8_t)(value >> 8);
                    break;
                case 0x02:                      /* 16-bit selector        */
                    w[0] = (uint8_t)sel; w[1] = (uint8_t)(sel >> 8);
                    break;
                case 0x06:                      /* 16:32 pointer          */
                    w[0] = (uint8_t)value; w[1] = (uint8_t)(value >> 8);
                    w[2] = (uint8_t)(value >> 16); w[3] = (uint8_t)(value >> 24);
                    w[4] = (uint8_t)sel; w[5] = (uint8_t)(sel >> 8);
                    break;
                case 0x08: {                    /* 32-bit self-relative   */
                    uint32_t rel = value - (uint32_t)(site + 4);
                    w[0] = (uint8_t)rel; w[1] = (uint8_t)(rel >> 8);
                    w[2] = (uint8_t)(rel >> 16); w[3] = (uint8_t)(rel >> 24);
                    break;
                }
                default:
                    kprintf("le: fixup source type 0x%x\n", (uint32_t)src);
                    return -1;
                }
                img->fixups++;
            }
        }
    }

    {
        uint32_t eo = u32(h + 0x18), so = u32(h + 0x20);
        if (eo < 1 || eo > (uint32_t)img->nobj || so < 1 || so > (uint32_t)img->nobj)
            return -1;
        img->eip = img->obj[eo - 1].base + u32(h + 0x1C);
        img->esp = img->obj[so - 1].base + u32(h + 0x24);
    }
    return 0;
}
