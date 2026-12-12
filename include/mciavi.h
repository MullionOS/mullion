#ifndef WIN311_MCIAVI_H
#define WIN311_MCIAVI_H

#include "types.h"
#include "user.h"
#include "riff.h"

/*
 * mciavi.c - the picture half of MCI's AVIVideo device, milestone 32.
 *
 * The device is mci.c's waveaudio device with a picture beside it: the
 * file's sound is decoded to PCM when it is opened and played through
 * the same waveform path, and the frame shown is the one the sound has
 * reached - so the two cannot drift apart. A file with no sound is
 * given silence of its length, so one clock serves both. What is here
 * is the rest: the frames, the codecs, and the window they are drawn in.
 */

struct mci_video;

void mciavi_init(void);

/*
 * Take a whole AVI file image (which this keeps on success, its frames
 * being offsets into it) and answer its sound as PCM - in `fmt`, a
 * kalloc'd `*pcm` of `*pcm_len` bytes - and the picture state in `*out`.
 * `title` names the window the picture plays in. Answers 0 or an MCI
 * error.
 */
DWORD mciavi_load(uint8_t *img, uint32_t size, const char *title,
                  DWORD parent, struct mci_video **out,
                  struct riff_wave *fmt, uint8_t **pcm, uint32_t *pcm_len);
void  mciavi_free(struct mci_video *v);

uint32_t mciavi_frames(const struct mci_video *v);
uint32_t mciavi_usec(const struct mci_video *v);
uint32_t mciavi_width(const struct mci_video *v);
uint32_t mciavi_height(const struct mci_video *v);
uint32_t mciavi_codec(const struct mci_video *v);

/* Bring the picture to `frame` and draw it where it is shown. */
void mciavi_show(struct mci_video *v, uint32_t frame);
/* A play begins: the default window comes up, as MCIAVI's did. */
void mciavi_started(struct mci_video *v);

/* MCI_WINDOW: a window of the program's (0 puts the default back), a
   ShowWindow state, and the default window's caption. */
HWND mciavi_window(const struct mci_video *v);
void mciavi_set_window(struct mci_video *v, HWND h);
void mciavi_window_state(struct mci_video *v, int cmd);
void mciavi_window_text(struct mci_video *v, const char *text);

/* MCI_PUT and MCI_WHERE: the source rectangle in the frame and the
   destination in the window, as left, top, width and height. */
#define MCIAVI_SOURCE      1
#define MCIAVI_DESTINATION 2
#define MCIAVI_WINDOW      3
void mciavi_put(struct mci_video *v, int which, const RECT *r);
void mciavi_where(const struct mci_video *v, int which, RECT *r);

/* MCI_UPDATE: draw the current frame into a DC the program supplies. */
void mciavi_paint(struct mci_video *v, HDC hdc);

void mciavi_selftest(void);

#endif
