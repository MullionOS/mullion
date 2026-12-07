/*
 * ne.c - New Executable (NE) parser and dumper.
 *
 * Parses 16-bit Windows / OS-2 NE binaries: header, segment table, entry
 * table, resident and non-resident name tables, module references, imported
 * names, resources, and per-segment relocation records including the
 * non-additive patch-site chain that is threaded through the segment image.
 *
 * Build:   cc -std=c99 -Wall -Wextra -O2 -o nedump ne.c
 * Usage:   ./nedump [-v] <file.exe|file.dll>
 *
 * The parser is host-endian independent: every multi-byte field is read
 * through rd16/rd32 with bounds checking. Nothing is written back, so this
 * is safe to point at any binary you have lying around.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Bounds-checked little-endian accessors                              */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *data;
    size_t   size;
} buf_t;

static int g_verbose = 0;
static int g_bad = 0;               /* set when something did not add up */

static void warn(const char *fmt, ...);

static int in_range(const buf_t *b, size_t off, size_t len)
{
    return off <= b->size && len <= b->size - off;
}

static uint8_t rd8(const buf_t *b, size_t off)
{
    if (!in_range(b, off, 1)) { warn("read past end at 0x%zx", off); return 0; }
    return b->data[off];
}

static uint16_t rd16(const buf_t *b, size_t off)
{
    if (!in_range(b, off, 2)) { warn("read past end at 0x%zx", off); return 0; }
    return (uint16_t)(b->data[off] | (b->data[off + 1] << 8));
}

static uint32_t rd32(const buf_t *b, size_t off)
{
    if (!in_range(b, off, 4)) { warn("read past end at 0x%zx", off); return 0; }
    return (uint32_t)b->data[off]
         | ((uint32_t)b->data[off + 1] << 8)
         | ((uint32_t)b->data[off + 2] << 16)
         | ((uint32_t)b->data[off + 3] << 24);
}

#include <stdarg.h>
static void warn(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("  ! ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    g_bad = 1;
}

/* Pascal-style counted string: [len][chars]. Returns bytes consumed. */
static size_t rd_pstr(const buf_t *b, size_t off, char *out, size_t outsz)
{
    uint8_t len = rd8(b, off);
    size_t  n   = len < outsz - 1 ? len : outsz - 1;
    if (!in_range(b, off + 1, len)) { out[0] = 0; return 1; }
    memcpy(out, b->data + off + 1, n);
    out[n] = 0;
    return 1 + len;
}

/* ------------------------------------------------------------------ */
/* NE header                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
    size_t   base;          /* file offset of the NE header             */
    uint8_t  ver, rev;
    uint16_t entry_off, entry_len;
    uint16_t flags;
    uint16_t autodata;
    uint16_t heap, stack;
    uint32_t csip, sssp;
    uint16_t n_seg, n_mod, nrname_len;
    uint16_t seg_tab, rsrc_tab, res_tab, mod_tab, imp_tab;
    uint32_t nrname_off;
    uint16_t n_movent, align, n_rsrcseg;
    uint8_t  exetype, otherflags;
} ne_hdr_t;

/* Program flags (offset 0x0C) */
#define NE_FFLAGS_LIBMODULE   0x8000
#define NE_FFLAGS_SELFLOAD    0x0800
#define NE_FFLAGS_WIN32S      0x0010  /* actually "linker error" in some docs */

/* Segment flags */
#define NE_SEGFLAG_DATA       0x0001
#define NE_SEGFLAG_ALLOCATED  0x0002
#define NE_SEGFLAG_LOADED     0x0004
#define NE_SEGFLAG_MOVEABLE   0x0010
#define NE_SEGFLAG_SHAREABLE  0x0020
#define NE_SEGFLAG_PRELOAD    0x0040
#define NE_SEGFLAG_EXECUTEONLY 0x0080 /* READONLY for data segments */
#define NE_SEGFLAG_RELOCINFO  0x0100
#define NE_SEGFLAG_DISCARDABLE 0x1000

/* Relocation address types (byte 0) */
#define NE_RADDR_LOWBYTE      0
#define NE_RADDR_SELECTOR     2
#define NE_RADDR_POINTER32    3   /* seg:off, 4 bytes */
#define NE_RADDR_OFFSET16     5
#define NE_RADDR_POINTER48    11
#define NE_RADDR_OFFSET32     13

/* Relocation types (byte 1, low nibble) */
#define NE_RELTYPE_INTERNAL   0
#define NE_RELTYPE_ORDINAL    1
#define NE_RELTYPE_NAME       2
#define NE_RELTYPE_OSFIXUP    3
#define NE_RELFLAG_ADDITIVE   4

static int parse_hdr(const buf_t *b, ne_hdr_t *h)
{
    size_t nb;

    if (b->size < 0x40 || rd16(b, 0) != 0x5A4D) {   /* 'MZ' */
        fprintf(stderr, "not an MZ executable\n");
        return -1;
    }
    nb = rd32(b, 0x3C);
    if (!in_range(b, nb, 0x40)) {
        fprintf(stderr, "e_lfanew (0x%zx) points outside the file\n", nb);
        return -1;
    }
    if (rd16(b, nb) != 0x454E) {                    /* 'NE' */
        fprintf(stderr, "no NE signature at 0x%zx (this may be MZ-only, PE or LE)\n", nb);
        return -1;
    }

    h->base       = nb;
    h->ver        = rd8 (b, nb + 0x02);
    h->rev        = rd8 (b, nb + 0x03);
    h->entry_off  = rd16(b, nb + 0x04);
    h->entry_len  = rd16(b, nb + 0x06);
    h->flags      = rd16(b, nb + 0x0C);
    h->autodata   = rd16(b, nb + 0x0E);
    h->heap       = rd16(b, nb + 0x10);
    h->stack      = rd16(b, nb + 0x12);
    h->csip       = rd32(b, nb + 0x14);
    h->sssp       = rd32(b, nb + 0x18);
    h->n_seg      = rd16(b, nb + 0x1C);
    h->n_mod      = rd16(b, nb + 0x1E);
    h->nrname_len = rd16(b, nb + 0x20);
    h->seg_tab    = rd16(b, nb + 0x22);
    h->rsrc_tab   = rd16(b, nb + 0x24);
    h->res_tab    = rd16(b, nb + 0x26);
    h->mod_tab    = rd16(b, nb + 0x28);
    h->imp_tab    = rd16(b, nb + 0x2A);
    h->nrname_off = rd32(b, nb + 0x2C);
    h->n_movent   = rd16(b, nb + 0x30);
    h->align      = rd16(b, nb + 0x32);
    h->n_rsrcseg  = rd16(b, nb + 0x34);
    h->exetype    = rd8 (b, nb + 0x36);
    h->otherflags = rd8 (b, nb + 0x37);

    if (h->align == 0) h->align = 9;        /* documented default: 512 bytes */
    if (h->align > 16) { warn("implausible sector shift %u, clamping to 9", h->align);
                         h->align = 9; }
    return 0;
}

static const char *exetype_name(uint8_t t)
{
    switch (t) {
    case 1:  return "OS/2";
    case 2:  return "Windows";
    case 3:  return "European MS-DOS 4.x";
    case 4:  return "Windows 386";
    case 5:  return "BOSS";
    default: return "unknown";
    }
}

static void dump_hdr(const ne_hdr_t *h)
{
    printf("NE header at file offset 0x%zx\n", h->base);
    printf("  linker version      %u.%u\n", h->ver, h->rev);
    printf("  target              %s (type %u)\n", exetype_name(h->exetype), h->exetype);
    printf("  module type         %s\n",
           (h->flags & NE_FFLAGS_LIBMODULE) ? "DLL" : "application");
    printf("  program flags       0x%04x  (DGROUP: %s%s%s)\n", h->flags,
           (h->flags & 3) == 0 ? "none" :
           (h->flags & 3) == 1 ? "SINGLEDATA" :
           (h->flags & 3) == 2 ? "MULTIPLEDATA" : "reserved",
           (h->flags & NE_FFLAGS_SELFLOAD) ? ", SELFLOAD" : "",
           (h->flags & 0x2000) ? ", errors" : "");
    printf("  auto data segment   %u\n", h->autodata);
    printf("  initial heap/stack  0x%04x / 0x%04x\n", h->heap, h->stack);
    printf("  entry CS:IP         seg %u : 0x%04x\n", h->csip >> 16, h->csip & 0xFFFF);
    printf("  initial SS:SP       seg %u : 0x%04x\n", h->sssp >> 16, h->sssp & 0xFFFF);
    printf("  segments            %u\n", h->n_seg);
    printf("  module references   %u\n", h->n_mod);
    printf("  movable entries     %u\n", h->n_movent);
    printf("  sector shift        %u  (%u bytes)\n", h->align, 1u << h->align);
    printf("\n");
}

/* ------------------------------------------------------------------ */
/* Segment table                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    uint16_t sector;        /* file offset >> align; 0 means no file data */
    uint16_t file_len;      /* 0 means 65536                              */
    uint16_t flags;
    uint16_t min_alloc;     /* 0 means 65536                              */
    size_t   file_off;      /* resolved                                   */
    size_t   reloc_off;     /* file_off + file_len, valid if RELOCINFO    */
} ne_seg_t;

static ne_seg_t *read_segments(const buf_t *b, const ne_hdr_t *h)
{
    ne_seg_t *segs;
    size_t base = h->base + h->seg_tab;
    unsigned i;

    if (h->n_seg == 0) return NULL;
    segs = calloc(h->n_seg, sizeof *segs);
    if (!segs) { perror("calloc"); exit(1); }

    for (i = 0; i < h->n_seg; i++) {
        size_t e = base + i * 8;
        segs[i].sector    = rd16(b, e + 0);
        segs[i].file_len  = rd16(b, e + 2);
        segs[i].flags     = rd16(b, e + 4);
        segs[i].min_alloc = rd16(b, e + 6);
        segs[i].file_off  = (size_t)segs[i].sector << h->align;
        segs[i].reloc_off = segs[i].file_off + (segs[i].file_len ? segs[i].file_len : 0x10000);

        if (segs[i].sector && !in_range(b, segs[i].file_off, 1))
            warn("segment %u data at 0x%zx is outside the file", i + 1, segs[i].file_off);
    }
    return segs;
}

static void seg_flag_str(uint16_t f, char *out, size_t n)
{
    snprintf(out, n, "%s%s%s%s%s%s%s",
             (f & NE_SEGFLAG_DATA)        ? "DATA "        : "CODE ",
             (f & NE_SEGFLAG_MOVEABLE)    ? "MOVEABLE "    : "FIXED ",
             (f & NE_SEGFLAG_PRELOAD)     ? "PRELOAD "     : "",
             (f & NE_SEGFLAG_DISCARDABLE) ? "DISCARDABLE " : "",
             (f & NE_SEGFLAG_SHAREABLE)   ? "SHARED "      : "",
             (f & NE_SEGFLAG_EXECUTEONLY) ? "EXECONLY "    : "",
             (f & NE_SEGFLAG_RELOCINFO)   ? "RELOCS"       : "");
}

static void dump_segments(const ne_hdr_t *h, const ne_seg_t *segs)
{
    unsigned i;
    char fl[96];

    printf("Segment table (%u entries)\n", h->n_seg);
    printf("  #  file off   file len   alloc    flags\n");
    for (i = 0; i < h->n_seg; i++) {
        unsigned flen  = segs[i].file_len  ? segs[i].file_len  : 0x10000;
        unsigned alloc = segs[i].min_alloc ? segs[i].min_alloc : 0x10000;
        seg_flag_str(segs[i].flags, fl, sizeof fl);
        printf("  %-2u 0x%08zx 0x%05x  0x%05x  %s%s\n",
               i + 1, segs[i].file_off, flen, alloc, fl,
               (i + 1 == h->autodata) ? " <- DGROUP" : "");
    }
    printf("\n");
}

/* ------------------------------------------------------------------ */
/* Name tables, module references, imported names                      */
/* ------------------------------------------------------------------ */

static void dump_name_table(const buf_t *b, size_t off, size_t limit,
                            const char *title)
{
    char name[256];
    int first = 1;

    printf("%s\n", title);
    while (off < limit) {
        uint8_t len = rd8(b, off);
        size_t  adv;
        uint16_t ord;

        if (len == 0) break;
        adv = rd_pstr(b, off, name, sizeof name);
        ord = rd16(b, off + adv);
        if (first)
            printf("  module: %s\n", name);
        else
            printf("  @%-5u %s\n", ord, name);
        first = 0;
        off += adv + 2;
    }
    printf("\n");
}

/* Resolve a module reference index (1-based) to its name. */
static void module_name(const buf_t *b, const ne_hdr_t *h, uint16_t idx,
                        char *out, size_t outsz)
{
    uint16_t name_off;
    if (idx == 0 || idx > h->n_mod) { snprintf(out, outsz, "<mod %u?>", idx); return; }
    name_off = rd16(b, h->base + h->mod_tab + (idx - 1) * 2);
    rd_pstr(b, h->base + h->imp_tab + name_off, out, outsz);
    if (!out[0]) snprintf(out, outsz, "<mod %u?>", idx);
}

static void dump_modules(const buf_t *b, const ne_hdr_t *h)
{
    unsigned i;
    char name[256];

    if (h->n_mod == 0) { printf("Module reference table: empty\n\n"); return; }
    printf("Module reference table (%u entries)\n", h->n_mod);
    for (i = 1; i <= h->n_mod; i++) {
        module_name(b, h, (uint16_t)i, name, sizeof name);
        printf("  %-2u %s\n", i, name);
    }
    printf("\n");
}

/* ------------------------------------------------------------------ */
/* Entry table                                                         */
/* ------------------------------------------------------------------ */

/*
 * Bundles of entries. Each bundle: [count][type]. count == 0 terminates.
 *   type == 0x00  -> count unused ordinals, no per-entry data
 *   type == 0xFF  -> movable, 6 bytes each: flags, 0xCD 0x3F (INT 3Fh),
 *                    segment number, offset word
 *   otherwise     -> fixed in segment <type>, 3 bytes each: flags, offset word
 *
 * The INT 3Fh in movable entries is the entry thunk: when the segment has
 * been discarded, executing it traps into the loader, which reloads the
 * segment and patches the thunk to a real far jump.
 */
static void dump_entries(const buf_t *b, const ne_hdr_t *h)
{
    size_t off   = h->base + h->entry_off;
    size_t limit = off + h->entry_len;
    unsigned ord = 1;

    printf("Entry table\n");
    if (h->entry_len <= 1) { printf("  (empty)\n\n"); return; }

    while (off < limit) {
        uint8_t count = rd8(b, off);
        uint8_t type  = rd8(b, off + 1);
        unsigned i;

        if (count == 0) break;
        off += 2;

        if (type == 0x00) {
            printf("  @%u..@%u  unused\n", ord, ord + count - 1);
            ord += count;
            continue;
        }
        for (i = 0; i < count; i++, ord++) {
            uint8_t flags = rd8(b, off);
            if (type == 0xFF) {
                uint8_t  seg    = rd8 (b, off + 3);
                uint16_t eoff   = rd16(b, off + 4);
                uint16_t thunk  = rd16(b, off + 1);
                printf("  @%-5u movable  seg %-2u : 0x%04x  %s%s\n",
                       ord, seg, eoff,
                       (flags & 1) ? "EXPORTED " : "",
                       thunk == 0x3FCD ? "" : "[missing INT 3Fh thunk]");
                if (thunk != 0x3FCD)
                    warn("entry @%u: expected INT 3Fh thunk, found 0x%04x", ord, thunk);
                off += 6;
            } else {
                uint16_t eoff = rd16(b, off + 1);
                printf("  @%-5u fixed    seg %-2u : 0x%04x  %s\n",
                       ord, type, eoff, (flags & 1) ? "EXPORTED" : "");
                off += 3;
            }
        }
    }
    printf("\n");
}

/* ------------------------------------------------------------------ */
/* Resources                                                           */
/* ------------------------------------------------------------------ */

static const char *rt_name(uint16_t id)
{
    switch (id & 0x7FFF) {
    case 1:  return "CURSOR";       case 2:  return "BITMAP";
    case 3:  return "ICON";         case 4:  return "MENU";
    case 5:  return "DIALOG";       case 6:  return "STRING";
    case 7:  return "FONTDIR";      case 8:  return "FONT";
    case 9:  return "ACCELERATOR";  case 10: return "RCDATA";
    case 11: return "MESSAGETABLE"; case 12: return "GROUP_CURSOR";
    case 14: return "GROUP_ICON";   case 16: return "VERSION";
    default: return "?";
    }
}

/*
 * A STRING resource, which is SIXTEEN counted strings rather than one.
 *
 * Block n holds ids n*16-16 through n*16-1, each a length byte and that
 * many characters, with a zero length for an id the program does not
 * use. That is why the ids are sparse and why a program's "string 9" is
 * the tenth entry of block 1 rather than anything findable by counting
 * non-empty ones.
 *
 * Printed because milestone 17 has to REPRODUCE what an application
 * says, and what it says is here rather than in a memory of it. 16.43
 * read CLOCK.EXE's string 9 by hand to find "Always on &Top"; this is
 * that, for every string of every file, once.
 */
static int g_strings;

static void dump_string_table(const buf_t *b, size_t off, unsigned len,
                              unsigned block)
{
    size_t end = off + len;
    unsigned i;

    for (i = 0; i < 16 && off < end; i++) {
        unsigned n = rd8(b, off);

        off++;
        if (n == 0) continue;
        printf("        string %-5u \"", block * 16 - 16 + i);
        while (n-- && off < end) {
            unsigned c = rd8(b, off++);
            if (c == '\t') printf("\\t");
            else if (c == '\n') printf("\\n");
            else if (c == '\r') printf("\\r");
            else if (c < 0x20 || c > 0x7E) printf("\\x%02x", c);
            else putchar((int)c);
        }
        printf("\"\n");
    }
}

static void dump_resources(const buf_t *b, const ne_hdr_t *h)
{
    size_t   off;
    uint16_t shift;

    if (h->rsrc_tab == 0 || h->rsrc_tab == h->res_tab) {
        printf("Resource table: none\n\n");
        return;
    }
    off   = h->base + h->rsrc_tab;
    shift = rd16(b, off);
    off  += 2;

    printf("Resource table (alignment shift %u)\n", shift);
    for (;;) {
        uint16_t type_id = rd16(b, off);
        uint16_t count;
        unsigned i;
        char nbuf[256];

        if (type_id == 0) break;
        count = rd16(b, off + 2);
        off  += 8;                       /* type_id, count, reserved dword */

        if (type_id & 0x8000)
            printf("  type %s (%u), %u resource%s\n",
                   rt_name(type_id), type_id & 0x7FFF, count, count == 1 ? "" : "s");
        else {
            rd_pstr(b, h->base + h->rsrc_tab + type_id, nbuf, sizeof nbuf);
            printf("  type \"%s\", %u resource%s\n", nbuf, count, count == 1 ? "" : "s");
        }

        for (i = 0; i < count; i++) {
            uint16_t roff = rd16(b, off + 0);
            uint16_t rlen = rd16(b, off + 2);
            uint16_t rid  = rd16(b, off + 6);
            if (rid & 0x8000)
                printf("      id %-6u  file 0x%08zx  len %u\n",
                       rid & 0x7FFF, (size_t)roff << shift, (unsigned)rlen << shift);
            else {
                rd_pstr(b, h->base + h->rsrc_tab + rid, nbuf, sizeof nbuf);
                printf("      \"%s\"  file 0x%08zx  len %u\n",
                       nbuf, (size_t)roff << shift, (unsigned)rlen << shift);
            }
            if (g_strings && (type_id & 0x7FFF) == 6 &&
                (type_id & 0x8000))
                dump_string_table(b, (size_t)roff << shift,
                                  (unsigned)rlen << shift,
                                  rid & 0x7FFF);
            off += 12;
        }
    }
    printf("\n");
}

/* ------------------------------------------------------------------ */
/* Relocations                                                         */
/* ------------------------------------------------------------------ */

static const char *addr_type_name(uint8_t t)
{
    switch (t) {
    case NE_RADDR_LOWBYTE:   return "LOBYTE  ";
    case NE_RADDR_SELECTOR:  return "SELECTOR";
    case NE_RADDR_POINTER32: return "FARPTR  ";
    case NE_RADDR_OFFSET16:  return "OFFSET  ";
    case NE_RADDR_POINTER48: return "PTR48   ";
    case NE_RADDR_OFFSET32:  return "OFF32   ";
    default:                 return "???     ";
    }
}

/*
 * Walk the patch-site chain for a non-additive fixup.
 *
 * This is the part that bites everyone. For a non-additive relocation the
 * word at the patch site is NOT program data: it is the offset of the next
 * patch site needing the same value. The loader writes the resolved value
 * at each stop, reading the next offset BEFORE overwriting it, and stops on
 * 0xFFFF or on a self-reference. Additive fixups have no chain: the value is
 * added to whatever is already there, at exactly one site.
 */
static unsigned walk_chain(const buf_t *b, const ne_seg_t *seg, uint16_t start,
                           unsigned seg_num, int print)
{
    size_t   seg_len = seg->file_len ? seg->file_len : 0x10000;
    uint16_t off     = start;
    unsigned n       = 0;

    while (off != 0xFFFF) {
        uint16_t next;

        if ((size_t)off + 2 > seg_len) {
            warn("segment %u: chain leaves the segment at 0x%04x", seg_num, off);
            break;
        }
        next = rd16(b, seg->file_off + off);
        if (print) printf("%s0x%04x", n ? " -> " : "", off);
        n++;

        if (next == off) break;             /* self-reference terminates too */
        if (n > 4096) { warn("segment %u: runaway fixup chain at 0x%04x", seg_num, off);
                        break; }
        off = next;
    }
    return n;
}

static void dump_relocs(const buf_t *b, const ne_hdr_t *h, const ne_seg_t *segs)
{
    unsigned i;

    for (i = 0; i < h->n_seg; i++) {
        const ne_seg_t *s = &segs[i];
        size_t   off;
        uint16_t count, r;
        unsigned total_sites = 0;

        if (!(s->flags & NE_SEGFLAG_RELOCINFO)) continue;
        if (!s->sector) { warn("segment %u claims relocations but has no data", i + 1);
                          continue; }

        off   = s->reloc_off;
        count = rd16(b, off);
        off  += 2;
        printf("Relocations for segment %u (%u record%s)\n",
               i + 1, count, count == 1 ? "" : "s");

        for (r = 0; r < count; r++) {
            uint8_t  atype = rd8 (b, off + 0);
            uint8_t  rtype = rd8 (b, off + 1);
            uint16_t site  = rd16(b, off + 2);
            uint16_t t1    = rd16(b, off + 4);
            uint16_t t2    = rd16(b, off + 6);
            int additive   = (rtype & NE_RELFLAG_ADDITIVE) != 0;
            char target[544];
            char mod[256];
            unsigned sites;

            switch (rtype & 3) {
            case NE_RELTYPE_INTERNAL:
                if ((t1 & 0xFF) == 0xFF)
                    snprintf(target, sizeof target, "internal movable entry @%u", t2);
                else
                    snprintf(target, sizeof target, "internal seg %u:0x%04x", t1 & 0xFF, t2);
                break;
            case NE_RELTYPE_ORDINAL:
                module_name(b, h, t1, mod, sizeof mod);
                snprintf(target, sizeof target, "%s.@%u", mod, t2);
                break;
            case NE_RELTYPE_NAME: {
                char fn[256];
                module_name(b, h, t1, mod, sizeof mod);
                rd_pstr(b, h->base + h->imp_tab + t2, fn, sizeof fn);
                snprintf(target, sizeof target, "%s.%s", mod, fn);
                break;
            }
            default:
                snprintf(target, sizeof target, "osfixup type %u", t1);
                break;
            }

            printf("  %s %-9s %-42s ",
                   addr_type_name(atype), additive ? "ADDITIVE" : "chained", target);

            if (additive) {
                printf("at 0x%04x\n", site);
                sites = 1;
            } else {
                sites = walk_chain(b, s, site, i + 1, g_verbose);
                if (g_verbose) printf("  (%u site%s)\n", sites, sites == 1 ? "" : "s");
                else           printf("%u site%s from 0x%04x\n",
                                      sites, sites == 1 ? "" : "s", site);
            }
            total_sites += sites;
            off += 8;
        }
        printf("  %u record%s, %u patch site%s total\n\n",
               count, count == 1 ? "" : "s",
               total_sites, total_sites == 1 ? "" : "s");
    }
}

/* ------------------------------------------------------------------ */

static buf_t read_file(const char *path)
{
    buf_t b = { NULL, 0 };
    FILE *f = fopen(path, "rb");
    long  n;

    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fprintf(stderr, "%s: empty\n", path); exit(1); }

    b.data = malloc((size_t)n);
    b.size = (size_t)n;
    if (!b.data || fread(b.data, 1, b.size, f) != b.size) {
        fprintf(stderr, "%s: read failed\n", path);
        exit(1);
    }
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    const char *path = NULL;
    buf_t     b;
    ne_hdr_t  h;
    ne_seg_t *segs;
    int i;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) g_verbose = 1;
        else if (!strcmp(argv[i], "-s")) g_strings = 1;
        else path = argv[i];
    }
    if (!path) {
        fprintf(stderr, "usage: %s [-v] [-s] <file>\n"
                        "  -v  print every patch site in each fixup chain\n"
                        "  -s  print what each STRING resource says\n", argv[0]);
        return 2;
    }

    b = read_file(path);
    printf("%s (%zu bytes)\n\n", path, b.size);

    if (parse_hdr(&b, &h) != 0) return 1;
    dump_hdr(&h);

    segs = read_segments(&b, &h);
    if (segs) dump_segments(&h, segs);

    dump_name_table(&b, h.base + h.res_tab, h.base + h.mod_tab,
                    "Resident name table (exports kept in memory)");
    if (h.nrname_len)
        dump_name_table(&b, h.nrname_off, h.nrname_off + h.nrname_len,
                        "Non-resident name table (module description, other exports)");

    dump_modules(&b, &h);
    dump_entries(&b, &h);
    dump_resources(&b, &h);
    if (segs) dump_relocs(&b, &h, segs);

    free(segs);
    free(b.data);

    if (g_bad) {
        printf("Finished with warnings.\n");
        return 1;
    }
    printf("OK\n");
    return 0;
}
