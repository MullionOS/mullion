#ifndef FONT_H
#define FONT_H

#include "types.h"

/*
 * The system font: 8 wide by 13 tall cells, proportionally spaced, drawn
 * for this project. The bitmap lives in font_data.c and is generated from
 * the artwork in tools/mkfont.py.
 *
 * This is the font resource, not a way to draw with it. Drawing belongs to
 * GDI's TextOut, which takes its colours, background mode and clipping from
 * a DC; before milestone 4 there was no DC and this header carried its own
 * drawing calls, which meant two text paths that could disagree.
 *
 * Glyph coverage is printable ASCII only. Anything outside that range maps
 * to FONT_MISSING rather than reading off the end of the table, because a
 * caption in some OEM code page should look wrong, not crash.
 */

#define FONT_HEIGHT   13
#define FONT_FIRST    0x20
#define FONT_LAST     0x7E
#define FONT_COUNT    (FONT_LAST - FONT_FIRST + 1)
#define FONT_MISSING  '?'

/*
 * **THE BREAK CHARACTER HAS ONE HOME**, because two things read it:
 * GetTextMetrics answers with it as tmBreakChar, and justification
 * distributes its extra space among the occurrences of it. Two copies
 * of one measurement is how the one nobody draws with drifts, which is
 * the rule GetSystemMetrics has followed since 16.6.
 */
#define FONT_BREAK_CHAR ' '

/* The baseline, as a row within the cell. Glyphs that descend use the two
   rows below it. A DC with TA_BASELINE alignment will want this. */
#define FONT_BASELINE 9

extern const uint8_t g_sysfont_bits[FONT_COUNT][FONT_HEIGHT];
extern const uint8_t g_sysfont_adv[FONT_COUNT];

void font_init(void);

int  font_height(void);
int  font_char_width(char c);

/* Index into the tables above, clamped to the covered range. */
int  font_glyph_index(char c);

/* Width of the first n characters, or of the whole string when n < 0. */
int  font_text_width(const char *s, int n);
int  font_text_width_bold(const char *s, int n);

/*
 * **tmAveCharWidth AND tmMaxCharWidth, AND THIS IS THEIR ONE HOME.**
 *
 * The average is the mean advance over the fifty-two letters, which is
 * how a text metric is defined rather than something to approximate -
 * and it is read by two callers that must not disagree:
 * GetDialogBaseUnits, which decides how wide a dialog template comes
 * out, and GetTextMetrics, which is what an application lays its own
 * contents out against. A second copy is the copy that drifts, which is
 * the argument GetSystemMetrics settled for the chrome.
 */
int  font_avg_width(void);
int  font_max_width(void);

/*
 * **THE FACE NAME, WITH ONE HOME.** 16.48 found three copies of the
 * string - `EnumFontFamilies` enumerating it, `GetTextFace` answering
 * it, and `metafile.c` writing it into a recorded LOGFONT - and
 * `SystemParametersInfo` was about to be a fourth. That is the shape
 * this project keeps recording, arriving in a string rather than a
 * number.
 *
 * It is "System" because that is what 3.x called the system font, and it
 * is a NAME rather than the typeface: the glyphs are drawn here for the
 * copyright reason "Visual fidelity" sets out, and a program asking
 * which face it is laying out against has to be told the one the API
 * names or it will go looking for another.
 */
#define FONT_FACE_NAME "System"

#endif
