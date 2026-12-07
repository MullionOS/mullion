#ifndef WIN311_MDI_H
#define WIN311_MDI_H

#include "user.h"

/*
 * MDI - the multiple document interface.
 *
 * **THIS IS NOT NEW MACHINERY. IT IS THE MACHINERY PROGRAM MANAGER
 * ALREADY HAS, GIVEN THE NAME THE API CALLS IT BY.** A frame window
 * with child windows inside it, each with its own caption and system
 * menu, clipped to a workspace, cascaded and tiled and arranged from a
 * Window menu that lists them - that is progman.c, and it has been
 * since 9.5. Milestone 5's per-parent z order, 9.3's child clipping and
 * the active-caption chain in window.h were all written for it.
 *
 * What was missing is that a 1993 program cannot reach any of it,
 * because USER offered it through a WINDOW CLASS and three entry
 * points rather than through the ordinary window calls:
 *
 *   MDICLIENT           the workspace, as a class an application creates
 *   DefFrameProc        what the FRAME's window procedure calls
 *   DefMDIChildProc     what a CHILD's does
 *   TranslateMDISysAccel   Ctrl+F4 and Ctrl+F6, in the message loop
 *
 * **AND THE CLASS IS INVISIBLE TO BOTH INSTRUMENTS**, which is the
 * third time this project has met that: `neimports.py` cannot see a
 * window class, and `dlgscan.py` reads dialog templates, where an MDI
 * client never appears. The same was true of the multi-line edit in
 * 16.20. What named this one was the three entry points beside it.
 */

/*
 * The messages, out of the vendor's own win16.h. They are a contiguous
 * block from WM_MDICREATE except for WM_MDISETMENU, which is 0x0230 and
 * not 0x022A - a gap worth keeping in view, because a table indexed
 * from WM_MDICREATE would put it seven entries past the end.
 */
#define WM_MDICREATE       0x0220
#define WM_MDIDESTROY      0x0221
#define WM_MDIACTIVATE     0x0222
#define WM_MDIRESTORE      0x0223
#define WM_MDINEXT         0x0224
#define WM_MDIMAXIMIZE     0x0225
#define WM_MDITILE         0x0226
#define WM_MDICASCADE      0x0227
#define WM_MDIICONARRANGE  0x0228
#define WM_MDIGETACTIVE    0x0229
#define WM_MDISETMENU      0x0230

#define MDITILE_VERTICAL      0x0000
#define MDITILE_HORIZONTAL    0x0001
#define MDITILE_SKIPDISABLED  0x0002

/*
 * **CLIENTCREATESTRUCT IS lpCreateParams**, which is what makes it the
 * one case this kernel had never had: a NATIVE window class created by
 * SIXTEEN-BIT code that has to read the creation parameter. See
 * `W16CreateWindow` in win16user.c, which threw it away until 16.21.
 *
 * Two 16-bit fields and no padding, so the structure a 1993 program
 * builds IS this one - the same reason RECT and POINT are declared the
 * way they are.
 */
typedef struct tagCLIENTCREATESTRUCT {
    HMENU hWindowMenu;      /* the frame's Window menu, where children list */
    UINT  idFirstChild;     /* the command id the first child reports with */
} CLIENTCREATESTRUCT;

void mdi_init(void);

/*
 * A window procedure's default for an MDI frame and for an MDI child.
 * Both are what a program calls in place of DefWindowProc.
 */
LRESULT DefFrameProc(HWND frame, HWND client, UINT msg, WPARAM wp, LPARAM lp);
LRESULT DefMDIChildProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

/* Ctrl+F4 and Ctrl+F6, answered before the accelerator table sees them.
   Non-zero means the message was consumed. */
BOOL mdi_sys_accel(HWND client, const MSG *msg);

/* Whether a window is an MDI client, which is how the frame painter and
   DefFrameProc tell one child from another. */
int mdi_is_client(HWND h);

/* A child moved or changed size: the client's scroll bars may change. */
void mdi_child_moved(HWND child);

/* A child was maximised, minimised, restored or retitled, so its frame's
   menu bar and caption are brought into step with it. */
void mdi_child_state(HWND child);

/* A window is being destroyed: if it carries a maximised child's boxes
   on a frame's bar, or is that child's client, they come off first. */
void mdi_window_gone(HWND h);

/* Native callers: a child from C strings, and a client's Window menu set
   after it is made. See mdi.c. */
HWND mdi_create_native(HWND client, const char *cls, const char *title,
                       int x, int y, int cx, int cy, DWORD style);
void mdi_client_setup(HWND client, HMENU winmenu, UINT firstid);

#endif
