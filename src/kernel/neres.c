/*
 * neres.c - resources, read out of the module that owns them.
 *
 * Milestone 16.4. `tools/ne.c` has been able to parse a resource table
 * since milestone 7 and nothing in the kernel had ever read one, which
 * is why a program's menus, strings and accelerators were all answered
 * with zero.
 *
 * A resource is not a file and not a section: it is a named blob inside
 * the module image, found through a two-level table. That shape is the
 * reason this file exists rather than a few lines in neload.c - every
 * one of LoadString, LoadMenu, LoadAccelerators and LoadIcon is the same
 * lookup followed by a different parser.
 *
 *      align_shift (2)
 *      TYPEINFO, repeated until a type id of zero:
 *          type_id (2)   high bit set: an integer type. clear: an offset
 *                        to a Pascal string, from the START of the table
 *          count   (2)
 *          reserved(4)
 *          NAMEINFO x count:
 *              offset (2)   << align_shift, from the start of the FILE
 *              length (2)   << align_shift
 *              flags  (2)
 *              id     (2)   integer or string offset, the same rule
 *              handle (2)
 *              usage  (2)
 *
 * **The alignment shift is why a resource can be anywhere in a file
 * larger than 64K.** Offsets are words, so they are stored in units of
 * 2^shift bytes; CALC.EXE uses a shift of 4, which is sixteen-byte
 * units. Reading them as bytes finds the right resource in a small
 * module and garbage in a real one, which is the failure shape worth
 * naming: it works until it is given something worth testing on.
 */

#include "neres.h"
#include "neload.h"
#include "user.h"
#include "serial.h"

/* ------------------------------------------------------------------ */
/* Which image belongs to which instance                              */
/* ------------------------------------------------------------------ */

/*
 * An HINSTANCE is a DGROUP selector, so resources are keyed by one - the
 * same key the local heap and the module name use.
 *
 * The IMAGE is recorded rather than the `struct ne_module`, because that
 * structure lives on the caller's stack for the length of the run and
 * this has to outlast it. The image itself is the boot module or the
 * file the loader read, and does not move.
 */
/* Modules with resources at once. 8 was a limit chosen here, and Excel 5
   with its libraries passed it - the ninth, its lexicon, was dropped in
   silence and read as "missing or damaged". */
#define RESMOD_MAX 64

/*
 * **A RESOURCE LIVES IN AN IMAGE, NOT IN A MODULE**, which is a
 * distinction nothing needed until 16.36: ExtractIcon is handed a
 * FILENAME and has to find an icon in a file that is not loaded, has no
 * selector and will never run. So the walk below takes `struct ne_image`
 * and the table maps a selector to one - one implementation with two
 * entry points, which is the shape bar_rect has in scroll.c and
 * missing_of has in neimports.py.
 */
struct resmod {
    uint16_t        sel;
    struct ne_image im;
};

static struct resmod g_mods[RESMOD_MAX];

void ne_res_register(uint16_t sel, const uint8_t *image, uint32_t size,
                     uint32_t hdr)
{
    int i;

    if (!sel || !image) return;

    for (i = 0; i < RESMOD_MAX; i++)
        if (g_mods[i].sel == sel || !g_mods[i].sel) break;
    if (i == RESMOD_MAX) {
        kprintf("res: all %d module slots are in use, 0x%04x has no "
                "resources\n", RESMOD_MAX, (uint32_t)sel);
        return;
    }

    g_mods[i].sel      = sel;
    g_mods[i].im.image = image;
    g_mods[i].im.size  = size;
    g_mods[i].im.hdr   = hdr;
}

/*
 * The module image is a boot module and outlives everything, but the
 * SLOT is not: it is keyed by a DGROUP selector, and a selector is
 * reissued to the next task. Leaving a dead task's entry behind means
 * the next module given that selector reads the previous one's
 * resources - which is a menu from the wrong program rather than an
 * error.
 */
void ne_res_release(uint16_t sel)
{
    int i;

    for (i = 0; i < RESMOD_MAX; i++)
        if (g_mods[i].sel == sel) {
            g_mods[i].sel      = 0;
            g_mods[i].im.image = 0;
        }
}

static const struct ne_image *mod_of(uint16_t sel)
{
    int i;

    for (i = 0; i < RESMOD_MAX; i++)
        if (g_mods[i].sel == sel && g_mods[i].im.image)
            return &g_mods[i].im;
    return NULL;
}

/* ------------------------------------------------------------------ */

static uint8_t rd8(const struct ne_image *m, uint32_t off)
{
    return off < m->size ? m->image[off] : 0;
}

static uint16_t rd16(const struct ne_image *m, uint32_t off)
{
    return (uint16_t)(rd8(m, off) | ((uint16_t)rd8(m, off + 1) << 8));
}

static int in_range(const struct ne_image *m, uint32_t off, uint32_t len)
{
    return off <= m->size && len <= m->size - off;
}

/*
 * Compare a Pascal string in the image against a C string, without
 * regard to case: resource names are case-insensitive, and a linker is
 * free to upper-case them. CALC's are "SC", "SM", "SA".
 */
static int pstr_eq(const struct ne_image *m, uint32_t off, const char *s)
{
    uint8_t n = rd8(m, off);
    int i;

    for (i = 0; i < n; i++) {
        char a = (char)rd8(m, off + 1 + (uint32_t)i);
        char b = s[i];

        if (!b) return 0;
        if (a >= 'a' && a <= 'z') a = (char)(a - 32);
        if (b >= 'a' && b <= 'z') b = (char)(b - 32);
        if (a != b) return 0;
    }
    return s[n] == 0;
}

/*
 * **A RESOURCE TYPE CAN BE A NAME, NOT ONLY A NUMBER**, and CLOCK.EXE is
 * what proved it matters: it keeps its settings in a resource of type
 * "DATA", which is a type nobody defined and every linker supports. A
 * finder that only understands the sixteen numbered types answers zero,
 * and CLOCK treats that as fatal and exits before creating its window.
 *
 * So `type` names one of the numbered kinds and `typename` names a
 * custom one, exactly as `id` and `name` do a line further down. The
 * symmetry is not decoration: both levels of the table use the same
 * rule, a top bit meaning "this is a number" and its absence meaning
 * "this is an offset to a Pascal string".
 */
/*
 * **AN NE IS AN MZ WITH AN NE HEADER SOMEWHERE INSIDE IT**, and the
 * offset at 0x3C is where. This is the loader's own opening check with
 * nothing else in it, because a file ExtractIcon is pointed at is
 * whatever the user named - it may be a DOS program, a text file or a
 * directory's worth of nothing, and every one of those has to come back
 * as "no icons here" rather than as a walk over somebody's data.
 */
int ne_image_open(struct ne_image *im, const uint8_t *buf, uint32_t size)
{
    uint32_t lfanew;

    if (!im || !buf) return 0;
    im->image = buf;
    im->size  = size;
    im->hdr   = 0;

    if (size < 0x40 || buf[0] != 'M' || buf[1] != 'Z') return 0;

    lfanew = (uint32_t)rd16(im, 0x3C)
           | ((uint32_t)rd16(im, 0x3E) << 16);
    if (lfanew > size || size - lfanew < 0x40) return 0;
    im->hdr = lfanew;

    return rd8(im, lfanew) == 'N' && rd8(im, lfanew + 1) == 'E';
}

const uint8_t *ne_image_res(const struct ne_image *m, int type,
                            const char *typename, uint16_t id,
                            const char *name, uint32_t *out_len)
{
    uint32_t tab, p;
    uint16_t shift;
    int guard = 0;

    if (out_len) *out_len = 0;
    if (!m || !m->image) return NULL;

    tab = m->hdr + rd16(m, m->hdr + 0x24);

    /*
     * A module with no resources points its resource table at the
     * resident name table, which is the format's way of saying "none".
     */
    if (rd16(m, m->hdr + 0x24) == rd16(m, m->hdr + 0x26)) return NULL;

    shift = rd16(m, tab);
    p = tab + 2;

    for (;;) {
        uint16_t type_id = rd16(m, p);
        uint16_t count;
        int i;

        if (type_id == 0) break;
        if (++guard > 256) break;

        count = rd16(m, p + 2);
        p += 8;

        {
            int match;

            if (typename)
                match = !(type_id & 0x8000)
                        && pstr_eq(m, tab + type_id, typename);
            else
                match = (type_id == (uint16_t)(0x8000 | type));

            if (!match) {
                /* Not the type wanted - but its entries still have to be
                   stepped over, which is why this skips rather than
                   stops. */
                p += (uint32_t)count * 12;
                continue;
            }
        }

        for (i = 0; i < count; i++, p += 12) {
            uint16_t rid = rd16(m, p + 6);
            uint32_t off, len;

            if (name) {
                /* A named resource: the id is an offset to a Pascal
                   string, relative to the start of the table. */
                if (rid & 0x8000) continue;
                if (!pstr_eq(m, tab + rid, name)) continue;
            } else {
                if (rid != (uint16_t)(0x8000 | id)) continue;
            }

            off = (uint32_t)rd16(m, p + 0) << shift;
            len = (uint32_t)rd16(m, p + 2) << shift;

            if (!in_range(m, off, len)) {
                kprintf("res: resource at 0x%08x len %u runs past the "
                        "image\n", off, len);
                return NULL;
            }

            if (out_len) *out_len = len;
            return m->image + off;
        }

        /* The right type, and not the right id. Nothing else has it. */
        return NULL;
    }

    return NULL;
}

const uint8_t *ne_res_find_typed(uint16_t inst, int type,
                                 const char *typename, uint16_t id,
                                 const char *name, uint32_t *out_len)
{
    return ne_image_res(mod_of(inst), type, typename, id, name, out_len);
}

/*
 * **HOW MANY RESOURCES OF A TYPE A MODULE HAS, AND WHAT THEIR IDS ARE**,
 * which is what ExtractIcon is actually asking: `nIconIndex` of -1 means
 * "how many icons are in this file" and 0..n-1 select them, so the count
 * is the number of RT_GROUP_ICON resources and the index is a position in
 * that list rather than an id.
 *
 * The ids of a type are not consecutive and are not sorted - they are
 * whatever the linker assigned - so a caller cannot derive one from the
 * other, which is why both of these exist.
 */
int ne_image_res_enum(const struct ne_image *m, int type, int index,
                      uint16_t *out_id)
{
    uint32_t tab, p;
    int guard = 0;

    if (out_id) *out_id = 0;
    if (!m || !m->image) return 0;

    tab = m->hdr + rd16(m, m->hdr + 0x24);
    if (rd16(m, m->hdr + 0x24) == rd16(m, m->hdr + 0x26)) return 0;

    p = tab + 2;
    for (;;) {
        uint16_t type_id = rd16(m, p);
        uint16_t count;

        if (type_id == 0) break;
        if (++guard > 256) break;

        count = rd16(m, p + 2);
        p += 8;

        if (type_id != (uint16_t)(0x8000 | type)) {
            p += (uint32_t)count * 12;
            continue;
        }

        /* Asking for the count rather than an entry. */
        if (index < 0) return (int)count;
        if (index >= (int)count) return 0;

        {
            uint16_t rid = rd16(m, p + (uint32_t)index * 12 + 6);

            /*
             * A NAMED resource has no integer id, so it cannot be
             * answered by number - and it is still one of the type, so
             * the COUNT above includes it. The caller is told it is
             * there and cannot be named, which is better than being
             * handed an offset into the string table as an id.
             */
            if (!(rid & 0x8000)) return 0;
            if (out_id) *out_id = (uint16_t)(rid & 0x7FFF);
            return 1;
        }
    }

    return 0;
}

/*
 * **AND THE RESOURCE ITSELF BY POSITION, NAMED OR NOT**, which is what
 * ExtractIcon wants and what the id alone cannot give it: a program
 * whose resource script says `CLOCK ICON clock.ico` has a NAMED group
 * icon, so its first icon has a position and no number. 3.1's
 * ExtractIcon found it; asked through ne_image_res_enum it was "no
 * icon", and every program written here that names its icon showed the
 * generic picture in Program Manager.
 */
const uint8_t *ne_image_res_at(const struct ne_image *m, int type,
                               int index, uint32_t *out_len)
{
    uint32_t tab, p, off, len;
    uint16_t shift;
    int guard = 0;

    if (out_len) *out_len = 0;
    if (!m || !m->image || index < 0) return NULL;

    tab = m->hdr + rd16(m, m->hdr + 0x24);
    if (rd16(m, m->hdr + 0x24) == rd16(m, m->hdr + 0x26)) return NULL;

    shift = rd16(m, tab);
    p = tab + 2;
    for (;;) {
        uint16_t type_id = rd16(m, p);
        uint16_t count;

        if (type_id == 0) break;
        if (++guard > 256) break;

        count = rd16(m, p + 2);
        p += 8;

        if (type_id != (uint16_t)(0x8000 | type)) {
            p += (uint32_t)count * 12;
            continue;
        }
        if (index >= (int)count) return NULL;

        p += (uint32_t)index * 12;
        off = (uint32_t)rd16(m, p + 0) << shift;
        len = (uint32_t)rd16(m, p + 2) << shift;
        if (!in_range(m, off, len)) return NULL;
        if (out_len) *out_len = len;
        return m->image + off;
    }

    return NULL;
}

const uint8_t *ne_res_find(uint16_t inst, int type, uint16_t id,
                           const char *name, uint32_t *out_len)
{
    return ne_res_find_typed(inst, type, NULL, id, name, out_len);
}

/* ------------------------------------------------------------------ */
/* Strings                                                            */
/* ------------------------------------------------------------------ */

/*
 * STRING RESOURCES ARE STORED SIXTEEN AT A TIME, and that is the only
 * surprising thing about them. There is no resource with id 42; there is
 * a resource with id 3 holding strings 32 to 47, and 42 is the tenth
 * entry inside it. So the lookup is a division and then a walk.
 *
 * Each entry is a length byte followed by that many characters and NO
 * terminator, and an absent string is a length of zero - which is why a
 * block can be present while the string a program wants is empty.
 */
int ne_res_string(uint16_t inst, uint16_t id, char *buf, int max)
{
    uint32_t len;
    const uint8_t *r = ne_res_find(inst, RT_STRING,
                                   (uint16_t)((id / 16) + 1), NULL, &len);
    uint32_t p = 0;
    int want = id % 16, i;

    if (!buf || max <= 0) return 0;
    buf[0] = 0;
    if (!r) return 0;

    for (i = 0; i < want; i++) {
        if (p >= len) return 0;
        p += (uint32_t)r[p] + 1;
    }
    if (p >= len) return 0;

    {
        int n = r[p];
        int j;

        if (n > max - 1) n = max - 1;
        for (j = 0; j < n; j++) buf[j] = (char)r[p + 1 + (uint32_t)j];
        buf[n] = 0;
        return n;
    }
}

/* ------------------------------------------------------------------ */
/* Menus                                                              */
/* ------------------------------------------------------------------ */

/*
 * A MENU resource is a tree written out depth first.
 *
 *      header: version (2, zero) and an offset (2, zero)
 *      then items, each:
 *          flags (2)
 *          id    (2)   ONLY when the item is not a popup
 *          text  (NUL-terminated)
 *          ...and if it is a popup, its own items follow immediately
 *
 * **MF_POPUP is what decides whether the id is there**, which is the one
 * thing a reader can get wrong in a way that still parses: take the id
 * from a popup and every string afterwards is two bytes out, so the menu
 * comes out with plausible garbage in it rather than failing.
 *
 * MF_END marks the last item AT ITS OWN LEVEL, so a nested popup's last
 * item and the bar's last item both carry it and the walk has to keep
 * track of which level it is on. That is why this recurses.
 */
#define MF_POPUP_BIT   0x0010
#define MF_END_BIT     0x0080

static uint32_t menu_items(const struct ne_image *m, uint32_t base,
                           uint32_t p, uint32_t limit, HMENU into,
                           int depth)
{
    if (depth > 8) return limit;               /* a malformed tree */

    for (;;) {
        uint16_t flags;
        uint16_t id = 0;
        char text[48];
        int i;

        if (p + 2 > limit) return p;
        flags = (uint16_t)(rd8(m, base + p) | ((uint16_t)rd8(m, base + p + 1) << 8));
        p += 2;

        if (!(flags & MF_POPUP_BIT)) {
            if (p + 2 > limit) return p;
            id = (uint16_t)(rd8(m, base + p) | ((uint16_t)rd8(m, base + p + 1) << 8));
            p += 2;
        }

        for (i = 0; i < (int)sizeof(text) - 1 && p < limit; i++) {
            char c = (char)rd8(m, base + p++);
            text[i] = c;
            if (!c) break;
        }
        text[sizeof(text) - 1] = 0;
        while (p < limit && rd8(m, base + p - 1) != 0) p++;   /* overlong */

        if (flags & MF_POPUP_BIT) {
            HMENU sub = CreatePopupMenu();

            if (sub) {
                p = menu_items(m, base, p, limit, sub, depth + 1);
                AppendMenu(into, (UINT)(flags & ~(MF_END_BIT)), (UINT)sub,
                           text);
            }
        } else {
            /*
             * **A SEPARATOR IN A RESOURCE DOES NOT CARRY MF_SEPARATOR.**
             * This said it did and that nothing special was needed here,
             * which was a claim about a format rather than about a
             * caller and was wrong in the same way: of the 198
             * separators the shipped desktop contains, **NOT ONE** has
             * the flag. Every one is an ordinary item with flags of
             * zero, an id of zero and an empty string - which is what a
             * resource compiler emits for `MENUITEM SEPARATOR`, because
             * MF_SEPARATOR is a flag a program passes to AppendMenu and
             * not one the format has.
             *
             * So every separator in every menu on this screen has been a
             * full-height blank row with no rule in it since 16.4, and -
             * worse than a cosmetic gap - a CLICKABLE one:
             * `popup_item_at` refuses a separator and sees none, so
             * clicking the space between two groups of items sent the
             * program WM_COMMAND with an id of zero. A wrong answer
             * rather than a missing feature.
             *
             * It is marked HERE rather than tested at each reader, so
             * that the height, the hit test, the paint and the keyboard
             * walk agree without being told - the rule `bar_rect` and
             * `just_step` follow.
             *
             * **AND THE ID HAS TO BE ZERO AS WELL**, which the first
             * version left out on the grounds that all 198 have one and
             * the narrower test would answer the same. It would not:
             * **WINHELP.EXE's menu 4000 carries THREE items with an id
             * of 2048 and no text**, which are slots it means to fill in
             * rather than gaps it means to show. An item with an id is
             * an item; a separator is the absence of one.
             */
            UINT f = (UINT)(flags & ~(MF_END_BIT));

            if (!text[0] && id == 0) f |= MF_SEPARATOR;
            AppendMenu(into, f, (UINT)id, text);
        }

        if (flags & MF_END_BIT) return p;
    }
}

HMENU ne_res_menu(uint16_t inst, uint16_t id, const char *name)
{
    const struct ne_image *m = mod_of(inst);
    const uint8_t *r;
    uint32_t len, base;
    HMENU bar;

    if (!m) return 0;

    r = ne_res_find(inst, RT_MENU, id, name, &len);
    if (!r || len < 4) return 0;

    base = (uint32_t)(r - m->image);

    /*
     * Everything allocated between here and the end of the walk belongs
     * to the task, the popups inside the bar as much as the bar - which
     * is why the marking brackets the build rather than tagging the one
     * handle that comes back.
     */
    menu_owner16(1);
    bar = CreateMenu();
    if (bar) {
        /* Past the version and offset words, both of which are zero in
           every menu any linker of the era emitted. */
        menu_items(m, base, 4, len, bar, 0);
    }
    menu_owner16(0);
    return bar;
}

/* ------------------------------------------------------------------ */
/* Accelerators                                                       */
/* ------------------------------------------------------------------ */

/*
 * Five bytes each: flags, the key, and the command to post. The last
 * entry carries 0x80 in its flags, which is the only terminator there
 * is - a table with a corrupt last entry runs off the end of itself, so
 * the length is the real bound and the flag is the expected one.
 */
const uint8_t *ne_res_accel(uint16_t inst, uint16_t id, const char *name,
                            int *count)
{
    uint32_t len;
    const uint8_t *r = ne_res_find(inst, RT_ACCELERATOR, id, name, &len);
    uint32_t p;
    int n = 0;

    if (count) *count = 0;
    if (!r) return NULL;

    for (p = 0; p + 5 <= len; p += 5) {
        n++;
        if (r[p] & 0x80) break;
    }

    if (count) *count = n;
    return r;
}
