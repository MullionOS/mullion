#ifndef WIN311_SEQ_H
#define WIN311_SEQ_H

#include "types.h"

/*
 * MCI's MIDI sequencer, milestone 29: a Standard MIDI File read once at
 * open into a list of channel messages in time order, each stamped in
 * milliseconds from the start, and played by the timer into the MIDI
 * synthesiser (midi.c). 3.1's sequencer was MCISEQ.DRV, which is
 * Microsoft's; this is the same job written here.
 *
 * Formats 0 and 1, metrical or SMPTE timing, running status, tempo
 * changes, and the RIFF form an .RMI file wraps the same bytes in. A
 * system exclusive event and every other meta event is skipped: there is
 * nothing in a synthesiser with a fixed bank for them to configure.
 */

struct seq_ev {
    uint32_t ms;
    uint32_t msg;               /* status in the low byte, as midiOut   */
};

struct seq {
    struct seq_ev *ev;
    uint32_t n;
    uint32_t len_ms;            /* the time of the last event           */
    uint16_t tracks, format;
    int16_t  div;               /* the header's division, as stored     */
    uint32_t tempo;             /* the opening tempo, us a quarter      */
};

#define SEQ_OK          0
#define SEQ_NOT_MIDI    1       /* no MThd, in or out of a RIFF         */
#define SEQ_TRUNCATED   2
#define SEQ_FORMAT      3       /* format 2, or a header that lies      */
#define SEQ_NOMEM       4

/* Parse `len` bytes. The events are kalloc'd; seq_free gives them back. */
int  seq_parse(const uint8_t *b, uint32_t len, struct seq *s);
void seq_free(struct seq *s);
const char *seq_error(int e);

/*
 * The player. One sequence plays at a time - there is one synthesiser -
 * and seq_play stops whatever was playing first. FROM and TO are
 * milliseconds; TO past the end means the end. 0 when the synthesiser
 * is a program's own just now.
 */
int      seq_play(struct seq *s, uint32_t from, uint32_t to);
void     seq_stop(struct seq *s);
uint32_t seq_position(struct seq *s);   /* where it has got, in ms    */
int      seq_playing(struct seq *s);    /* this one, and not finished */
int      seq_finished(struct seq *s);   /* reached TO since seq_play  */
void     seq_tick(void);                /* the timer                  */

void seq_selftest(void);

#endif
