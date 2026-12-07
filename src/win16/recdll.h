/*
 * recdll.h - what recorder.c and its companion library agree about.
 */
#ifndef WIN311_RECDLL_H
#define WIN311_RECDLL_H

/* recdll.c defines this as _export; the importer sees plain
   declarations and takes the entry points from the import list. */
#ifndef RECDLL_EXPORT
#define RECDLL_EXPORT
#endif

/* A macro's flags: the directory entry's word, and slot 0's first word.
   Read out of the real one's Record dialog (17.9). */
#define REC_SHIFT           0x01    /* the shortcut's modifiers */
#define REC_CTRL            0x02
#define REC_ALT             0x04
#define REC_F_WINDOW        0x08    /* mouse relative to the window */
#define REC_F_SAME          0x10    /* play back to the same application */
#define REC_F_RECSPEED      0x20    /* at the recorded speed, not fast */
#define REC_F_SHORTCUTS     0x40    /* shortcut keys work while it plays */
#define REC_F_LOOP          0x80    /* continuous loop */

/* What the Record Mouse combo says, as the library is told it. */
#define REC_MOUSE_CLICKS    0       /* clicks and drags */
#define REC_MOUSE_ALL       1       /* everything */
#define REC_MOUSE_IGNORE    2

/* What the library posts to the window it was given. */
#define RM_BREAK            (WM_USER + 100)     /* Ctrl+Break, recording */
#define RM_PLAYED           (WM_USER + 101)     /* wParam an RP_ code */
#define RM_HOTKEY           (WM_USER + 102)     /* wParam the id */

#define RP_DONE             0
#define RP_BREAK            1
#define RP_NESTED           2
#define RP_BUSY             3
#define RP_BAD              4

void FAR PASCAL RECDLL_EXPORT RecWindowName(HWND h, LPSTR out, int max);
BOOL FAR PASCAL RECDLL_EXPORT RecStart(HWND notify, WORD mouse, BOOL window_rel);
void FAR PASCAL RECDLL_EXPORT RecResume(void);
HGLOBAL FAR PASCAL RECDLL_EXPORT RecStop(BOOL keep, WORD FAR *len, BOOL FAR *mouse);
BOOL FAR PASCAL RECDLL_EXPORT RecRecording(void);
int  FAR PASCAL RECDLL_EXPORT PlayStart(HWND notify, HGLOBAL block, WORD flags);
void FAR PASCAL RECDLL_EXPORT PlayStop(void);
BOOL FAR PASCAL RECDLL_EXPORT PlayPlaying(void);
void FAR PASCAL RECDLL_EXPORT PlayBreakCheck(BOOL on);
void FAR PASCAL RECDLL_EXPORT HotSet(HWND notify, WORD FAR *keys, WORD FAR *ids, int n);
void FAR PASCAL RECDLL_EXPORT HotEnable(BOOL on);

LRESULT FAR PASCAL RECDLL_EXPORT JRHook(int code, WPARAM wp, LPARAM lp);
LRESULT FAR PASCAL RECDLL_EXPORT JPHook(int code, WPARAM wp, LPARAM lp);
LRESULT FAR PASCAL RECDLL_EXPORT KHook(int code, WPARAM wp, LPARAM lp);

#endif
