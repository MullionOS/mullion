#ifndef WIN311_METAFILE_H
#define WIN311_METAFILE_H

#include "types.h"
#include "gdi.h"

/*
 * The metafile: a device context that RECORDS instead of drawing, and a
 * player that turns the recording back into calls.
 *
 * Seven of the twenty-four shipped applications import one of these nine
 * entry points, which is the top of the subsystem list after 16.23 - and
 * what they use it for is one thing rather than seven. A metafile is how
 * a picture moved between programs in 1993: PBRUSH, PACKAGER and
 * SOUNDREC RECORD one to put on the clipboard or hand to an OLE
 * container, WINHELP and WRITE PLAY one, and CLIPBRD and PRINTMAN walk
 * one record at a time. CF_METAFILEPICT is what the clipboard from 16.10
 * has been missing.
 *
 * **THE HIGH BYTE OF A RECORD NUMBER IS HOW MANY WORDS THE CALL
 * PUSHED.** META_RECTANGLE is 0x041B and Rectangle takes four words
 * after the DC; META_LINETO is 0x0213 and LineTo takes two; META_SAVEDC
 * is 0x001E and SaveDC takes none; META_TEXTOUT is 0x0521 because x, y,
 * a far pointer and a count are five. The low byte is GDI's own
 * function index. That is not a mnemonic, it is what the numbers ARE,
 * and it is the same fact as the one below.
 *
 * **AND THE PARAMETERS ARE A PASCAL STACK FRAME READ UPWARDS.** Decision
 * 5 says arguments are pushed left to right, so the LAST one is at the
 * lowest address - and a record is the stack from there. That is why
 * META_RECTANGLE stores bottom, right, top, left, why every coordinate
 * pair reads y before x, and why META_TEXTOUT stores the count, then
 * the string where the far pointer was, then y, then x.
 *
 * **META_EXTTEXTOUT IS THE EXCEPTION, AND IT WAS MEASURED RATHER THAN
 * DERIVED.** It stores Y, X, count, options, an optional rectangle and
 * then the string - the coordinates reversed and the rest forwards -
 * because it arrived in 3.0 and was laid out by hand. A reader that
 * applied the stack rule to it, which is right for every other record
 * in this list, would read its length as its options and draw nothing.
 * PRINTMAN.EXE's own metafile is what settled it: `053b 06af 0022 0000`
 * in front of thirty-four characters, and 0x22 is thirty-four.
 */

typedef HANDLE16 HMETAFILE;

/* The record numbers, as Open Watcom's own win16.h spells them. Only the
   ones this player understands are here; everything else is skipped by
   number, which is what the format is for. */
#define META_EOF                    0x0000
#define META_SAVEDC                 0x001E
#define META_REALIZEPALETTE         0x0035
#define META_SETPALENTRIES          0x0037
#define META_CREATEPALETTE          0x00F7
#define META_SETBKMODE              0x0102
#define META_SETMAPMODE             0x0103
#define META_SETROP2                0x0104
#define META_SETRELABS              0x0105
#define META_SETPOLYFILLMODE        0x0106
#define META_SETSTRETCHBLTMODE      0x0107
#define META_SETTEXTCHAREXTRA       0x0108
#define META_RESTOREDC              0x0127
#define META_SELECTOBJECT           0x012D
#define META_SETTEXTALIGN           0x012E
#define META_DELETEOBJECT           0x01F0
#define META_SETBKCOLOR             0x0201
#define META_SETTEXTCOLOR           0x0209
#define META_SETTEXTJUSTIFICATION   0x020A
#define META_SETWINDOWORG           0x020B
#define META_SETWINDOWEXT           0x020C
#define META_SETVIEWPORTORG         0x020D
#define META_SETVIEWPORTEXT         0x020E
#define META_LINETO                 0x0213
#define META_MOVETO                 0x0214
#define META_OFFSETCLIPRGN          0x0220
#define META_SETMAPPERFLAGS         0x0231
#define META_SELECTPALETTE          0x0234
#define META_CREATEPENINDIRECT      0x02FA
#define META_CREATEFONTINDIRECT     0x02FB
#define META_CREATEBRUSHINDIRECT    0x02FC
#define META_CREATEBITMAPINDIRECT   0x02FD
#define META_POLYGON                0x0324
#define META_POLYLINE               0x0325
#define META_EXCLUDECLIPRECT        0x0415
#define META_INTERSECTCLIPRECT      0x0416
#define META_ELLIPSE                0x0418
#define META_RECTANGLE              0x041B
#define META_SETPIXEL               0x041F
#define META_TEXTOUT                0x0521
#define META_ROUNDRECT              0x061C
#define META_PATBLT                 0x061D
#define META_ESCAPE                 0x0626
#define META_CREATEPATTERNBRUSH     0x01F9
#define META_CREATEREGION           0x06FF
#define META_BITBLT                 0x0922
#define META_EXTTEXTOUT             0x0A32
#define META_STRETCHBLT             0x0B23
#define META_DIBBITBLT              0x0940
#define META_DIBSTRETCHBLT          0x0B41
#define META_DIBCREATEPATTERNBRUSH  0x0142
#define META_STRETCHDIB             0x0F43
#define META_SETDIBTODEV            0x0D33

/*
 * **THE HEADER IS EIGHTEEN BYTES AND `mtSize` COUNTS WORDS.** Not
 * bytes: a metafile that reads as twice its length is what taking that
 * for granted produces, and it reads perfectly for the first half.
 */
#pragma pack(1)
typedef struct {
    uint16_t mtType;            /* 1 memory, 2 disk */
    uint16_t mtHeaderSize;      /* nine words, always */
    uint16_t mtVersion;         /* 0x0300 for 3.x */
    uint32_t mtSize;            /* the whole thing, IN WORDS */
    uint16_t mtNoObjects;
    uint32_t mtMaxRecord;       /* the largest record, in words */
    uint16_t mtNoParameters;
} METAHEADER;
#pragma pack()

typedef char metaheader_is_18_bytes[sizeof(METAHEADER) == 18 ? 1 : -1];

#define META_VERSION_30   0x0300

/* A placeable metafile - the 0x9AC6CDD7 form a .WMF on disk usually
   carries - is twenty-two bytes of bounding box in front of an ordinary
   one. Recognised on read and never written; see GetMetaFile. */
#define META_PLACEABLE_KEY  0x9AC6CDD7u

HDC       CreateMetaFile(const char *path);
HMETAFILE CloseMetaFile(HDC hdc);
BOOL      PlayMetaFile(HDC hdc, HMETAFILE hmf);
BOOL      DeleteMetaFile(HMETAFILE hmf);
HMETAFILE GetMetaFile(const char *path);
HMETAFILE CopyMetaFile(HMETAFILE src, const char *path);

/*
 * The recorder's hooks. A GDI entry point that can be recorded asks
 * `d->meta` and calls one of these instead of drawing; there is no
 * single chokepoint because Rectangle, TextOut and LineTo reach the
 * surface separately, which is exactly how Windows had it - every
 * output function asked the DC what kind it was.
 */
int  meta_record(HMETAFILE hmf, uint16_t fn, const uint16_t *parms, int n);

/*
 * A record in three parts, which is what META_TEXTOUT needs and why it
 * is not two: the count, then the STRING where the far pointer was, then
 * the y and the x that were pushed before it. The bytes are padded to a
 * word, because a record is measured in words and an odd string would
 * otherwise put every later parameter half a word out.
 */
int  meta_record_parts(HMETAFILE hmf, uint16_t fn,
                       const uint16_t *head, int nhead,
                       const void *bytes, int nbytes,
                       const uint16_t *tail, int ntail);
int  meta_select(HMETAFILE hmf, HGDIOBJ obj);
int  meta_select_palette(HMETAFILE hmf, HGDIOBJ pal);
void meta_deleted(HGDIOBJ obj);

/* What the metafile holds, for the two entry points that hand the bits
   over: SetMetaFileBits takes a global block and GetMetaFileBits gives
   one back. See the note beside them. */
const uint16_t *meta_bits(HMETAFILE hmf, uint32_t *words);

/* A metafile handle given to the global memory calls: whether it is one,
   its size, and the global block its words are copied into on the first
   lock - which is what the handle was in 3.1. */
int   meta_is(WORD h);
DWORD meta_bytes(WORD h);
WORD  meta_global(WORD h);
HMETAFILE meta_from_bits(const uint16_t *words, uint32_t nwords);

/*
 * One record played against a caller-supplied object table, which is
 * what PlayMetaFileRecord is and what PlayMetaFile uses for each of its
 * own. `table` is `ntable` handles; a create record fills the next
 * empty slot.
 */
BOOL meta_play_record(HDC hdc, HGDIOBJ *table, int ntable,
                      const uint16_t *rec);

/* Walking one, for EnumMetaFile: the offset of the first record, and
   the next one after `off`. Both in WORDS from the start. */
uint32_t meta_first(HMETAFILE hmf);
uint32_t meta_next(HMETAFILE hmf, uint32_t off);
uint32_t meta_objects(HMETAFILE hmf);
uint32_t meta_maxrecord(HMETAFILE hmf);

/* Released when the task that made them ends, on the rule this project
   has recorded seven times: a fixed table with nothing that frees a
   slot is a countdown. */
void meta_task_ended(int task);

int  meta_selftest(void);

#endif
