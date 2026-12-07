#ifndef IPP_H
#define IPP_H

#include "types.h"

/*
 * IPP, CLIENT SIDE - milestone 19.3: a document sent to a printer on the
 * network as a Print-Job over HTTP, which is RFC 8010 and 8011 and is
 * what every printer sold this decade answers on port 631.
 *
 * **ONE OPERATION, AND THE DOCUMENT IS PWG RASTER.** IPP Everywhere
 * promises that format; a printer that also takes PDF is not asked to,
 * because the Brother this was written for says "pdf-versions-supported
 * none" and a page drawn here is pixels already.
 *
 * A document is handed to a spooler thread and EndDoc returns, the way
 * Print Manager let a program go back to work while the printer was
 * still being fed.
 */

/*
 * A document being built: physical frames below 4GB through the direct
 * map, because a page of photographs is tens of megabytes and the
 * kernel heap is sixty-four.
 */
struct ipp_buf {
    uint8_t *data;
    uint32_t len, cap;
    uint64_t phys;
    uint32_t frames;
};

/* Room for `more` bytes past `len`; 0 if there is not. */
int  ipp_buf_reserve(struct ipp_buf *b, uint32_t more);
void ipp_buf_free(struct ipp_buf *b);

/* Whether `uri` is one this client sends to: ipp://host[:port]/path. */
int  ipp_is_uri(const char *uri);

/*
 * **WHAT A JOB ASKS OF THE PRINTER BEYOND THE PAGES**: two-sided, a print
 * quality, a paper source - each sent only when it is not the printer's
 * default, so a printer that offers none of them is asked nothing new.
 */
#define IPP_SIDES_ONE    0
#define IPP_SIDES_LONG   1
#define IPP_SIDES_SHORT  2

struct ipp_opts {
    int  copies;
    int  sides;             /* IPP_SIDES_ */
    int  quality;           /* print-quality: 3 draft, 4 normal, 5 high;
                               0 the printer's own */
    char source[24];        /* media-source keyword, "" the printer's */
};

/*
 * **WHAT THE PRINTER SAYS ABOUT ITSELF**, from Get-Printer-Attributes:
 * its state, why, and which of the job's choices it can honour. The
 * back-side keyword is how it wants a duplex sheet's second page drawn,
 * which the encoder has to know before it encodes one.
 */
#define IPP_STATE_IDLE        3
#define IPP_STATE_PROCESSING  4
#define IPP_STATE_STOPPED     5

#define IPP_MAX_SOURCES 8

struct ipp_caps {
    int  state;             /* IPP_STATE_, 0 if it did not say */
    char reasons[128];      /* printer-state-reasons, comma-separated */
    char model[64];         /* printer-make-and-model */
    int  duplex;            /* two-sided-long-edge among sides-supported */
    int  qualities;         /* bit q set for print-quality q supported */
    int  nsources;
    char sources[IPP_MAX_SOURCES][24];
    char back[16];          /* pwg-raster-document-sheet-back */
};

/*
 * Ask the printer at `uri`. Zero and `c` filled in, or a negative error
 * as ipp_print's. Waits at most a few seconds: it is asked from a dialog.
 */
int  ipp_query(const char *uri, struct ipp_caps *c);

/*
 * The printer's state as a sentence for a person - "Ready", "Printing",
 * or what stopped it - from what ipp_query answered.
 */
void ipp_state_text(const struct ipp_caps *c, char *out, int max);

/*
 * Queue `doc` for the printer at `uri` - `device` on `port`, as WIN.INI
 * names it - as `job`, the name a program gave StartDoc, with `o`'s
 * choices. The buffer is the spooler's afterwards and `doc` is left
 * empty. Zero if it was queued.
 */
int  ipp_submit(const char *uri, const char *device, const char *port,
                const char *job, const struct ipp_opts *o,
                struct ipp_buf *doc);

/*
 * **THE QUEUE, AS PRINT MANAGER SEES IT** - see printman.c. A document is
 * queued, paused by a person, or being sent; a printer is held when a
 * person paused it or when a document could not be sent to it, which
 * 3.1 called stalled, and its documents wait until it is resumed.
 */
#define IPP_JOB_QUEUED   0
#define IPP_JOB_PAUSED   1
#define IPP_JOB_SENDING  2

#define IPP_HELD_NONE    0
#define IPP_HELD_PAUSED  1
#define IPP_HELD_STALLED 2

struct ipp_job {
    int      id;
    char     device[64];
    char     port[32];
    char     name[64];
    int      state;             /* IPP_JOB_ */
    uint32_t size, sent;        /* bytes, and how many have gone */
    int64_t  when;              /* seconds since 1970, when it was queued */
};

/* The documents waiting, in the order they will go: how many. */
int  ipp_jobs(struct ipp_job *out, int max);

/* 1 when done. A document being sent cannot be paused or moved; one
   deleted while it is sent stops at the next chunk. */
int  ipp_job_pause(int id, int pause);
int  ipp_job_delete(int id);
int  ipp_job_move(int id, int up);

/* IPP_HELD_ for the printer on `port`; pausing or resuming it. A resumed
   printer that had stalled tries its first document again. */
int  ipp_printer_held(const char *port);
void ipp_printer_pause(const char *port, int pause);

/* How many documents are queued; a count that changes with every change
   to the queue, so a window knows when to look again. */
int      ipp_pending(void);
uint32_t ipp_changes(void);

/* Send now, on this thread: what ipp_submit's thread does. The job id
   the printer gave, or a negative error. */
int  ipp_print(const char *uri, const char *job, const struct ipp_opts *o,
               const uint8_t *doc, uint32_t len);

/*
 * **A JOB THAT FAILED AFTER EndDoc HAS NOBODY TO TELL**, the program
 * having gone back to work - so the spooler leaves a sentence here for
 * Print Manager, which shows it as its Background Printing options say,
 * or Program Manager under that name when Print Manager is not running.
 * 1 and the sentence once, then 0.
 */
int  ipp_take_alert(char *out, int max);

#endif
