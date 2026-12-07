#ifndef WIN311_NERES_H
#define WIN311_NERES_H

#include "types.h"
#include "gdi.h"

/*
 * Resources, read out of the module that owns them. See neres.c.
 *
 * Keyed by HINSTANCE, which is a DGROUP selector here as it was in 1993,
 * so everything a program can ask about itself - its heap, its name and
 * its resources - is reached through the same handle.
 */

/* Resource types, with the numbers the format defines. */
#define RT_CURSOR        1
#define RT_BITMAP        2
#define RT_ICON          3
#define RT_MENU          4
#define RT_DIALOG        5
#define RT_STRING        6
#define RT_ACCELERATOR   9
#define RT_GROUP_CURSOR 12
#define RT_GROUP_ICON   14
#define RT_VERSION      16

/*
 * **A RESOURCE LIVES IN AN IMAGE, AND A LOADED MODULE IS ONE OF THOSE.**
 * The distinction did not matter until 16.36: ExtractIcon is handed a
 * FILENAME and has to find an icon in a file with no selector that will
 * never run, so the walk takes this and the selector table maps onto it.
 * `hdr` is the file offset of the NE header.
 */
struct ne_image {
    const uint8_t *image;
    uint32_t       size;
    uint32_t       hdr;
};

/* Whether a buffer holds an NE at all, and where its header is. */
int  ne_image_open(struct ne_image *im, const uint8_t *buf, uint32_t size);

const uint8_t *ne_image_res(const struct ne_image *im, int type,
                            const char *typename, uint16_t id,
                            const char *name, uint32_t *out_len);

/*
 * With `index` negative, how many resources of that type there are; with
 * an index, the id of that one. Two questions because the ids of a type
 * are neither consecutive nor sorted, so neither answers the other.
 */
int  ne_image_res_enum(const struct ne_image *im, int type, int index,
                       uint16_t *out_id);

/* The bytes of the index'th resource of a type, named or numbered. */
const uint8_t *ne_image_res_at(const struct ne_image *im, int type,
                               int index, uint32_t *out_len);

void ne_res_register(uint16_t dgroup_sel, const uint8_t *image,
                     uint32_t size, uint32_t hdr);

/* And release it when the task that owned the selector has ended. */
void ne_res_release(uint16_t dgroup_sel);

/*
 * A resource by type and either an integer id or a name. `name` NULL
 * means use `id`. Returns a pointer into the module image, which is
 * read-only and outlives the caller, or NULL.
 */
const uint8_t *ne_res_find(uint16_t inst, int type, uint16_t id,
                           const char *name, uint32_t *out_len);

/*
 * The same, for a resource whose TYPE is a name rather than one of the
 * numbered kinds. Custom types are ordinary - CLOCK.EXE keeps its
 * settings in one called "DATA" - and a finder that cannot look one up
 * answers zero to a question the program treats as fatal.
 */
const uint8_t *ne_res_find_typed(uint16_t inst, int type,
                                 const char *typename, uint16_t id,
                                 const char *name, uint32_t *out_len);

int   ne_res_string(uint16_t inst, uint16_t id, char *buf, int max);
HMENU ne_res_menu(uint16_t inst, uint16_t id, const char *name);
const uint8_t *ne_res_accel(uint16_t inst, uint16_t id, const char *name,
                            int *count);

#endif
