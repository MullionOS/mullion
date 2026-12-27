#ifndef WINDOW_H
#define WINDOW_H

#include "user.h"

/*
 * The insides of USER, shared between window.c, defwnd.c, msgq.c and wm.c.
 * Applications see an HWND and nothing else.
 */

/* How much cbWndExtra a class may ask for, in words. A fixed ceiling is
   the price of not having a heap allocation per window - and 32 bytes
   was below Word 6's, whose "OpusFedt" class asks for 34 and whose
   refusal it reported as not enough memory to run Word. */
#define WND_EXTRA_WORDS  64

/* cbClsExtra, in words. Shared by every window of a class, and far
   rarer than the window's own: what a program keeps here is one cached
   object for all of them. */
#define CLS_EXTRA_WORDS  32

struct window {
    int      in_use;
    int      dying;     /* inside DestroyWindow: its children uncover nothing */
    HFONT    font;          /* WM_SETFONT's, handed back by WM_GETFONT */
    HWND     handle;
    int      cls;
    WNDPROC  proc;

    /*
     * A Win16 window procedure, as a far address, and zero when the
     * window's procedure is native C. The two are exclusive and the
     * message path checks this one first: a 1993 program's procedure is
     * 16-bit code that has to be entered at ring 3, which is a different
     * act from calling a function pointer.
     */
    DWORD    proc16;
    HBRUSH   background;
    DWORD    style;
    DWORD    exstyle;      /* WS_EX_, as CreateWindowEx was given */
    HMENU    menu;              /* 0 when the window has no menu bar */

    /*
     * **THE SYSTEM MENU IS THE WINDOW'S OWN AND IS BUILT ON DEMAND**,
     * because a program is entitled to edit it - eight of the shipped
     * twenty-four call GetSystemMenu, and CLOCK's "Always on Top" lives
     * on it and nowhere else. Zero until something asks; `DestroyWindow`
     * gives it back.
     */
    HMENU    sysmenu;

    /*
     * **THE MODULE THIS WINDOW BELONGS TO**, which is CreateWindow's
     * tenth argument and was read and thrown away until 16.27. It is a
     * DGROUP selector, so it is what `ne_res_find` wants - and that is
     * the whole reason it is kept: an SS_ICON static's window text is
     * the NAME of an icon in its own program's resources, and a control
     * that does not know which module it came from cannot look one up.
     * `GetWindowWord(GWW_HINSTANCE)` is how a program asks the same
     * question.
     */
    WORD     instance;

    /*
     * **AND THE TASK THAT CREATED IT**, which is not the same question:
     * an instance names a module, and a task is a module RUNNING. It is
     * what says whose message loop takes this window's messages and
     * whose stack its procedure runs on - see task.h - and what a task
     * ending destroys.
     */
    int      task;

    /* SetWindowPos(HWND_TOPMOST): kept in front of every sibling that
       is not, whoever is raised. Office Manager's toolbar is one. */
    int      topmost;

    /*
     * **THE CONTROL ID, WHICH IS THE SAME ARGUMENT AS THE MENU.**
     *
     * CreateWindow's ninth parameter is an HMENU for an overlapped
     * window and a control IDENTIFIER for a child - the same slot,
     * meaning two different things depending on WS_CHILD. That is not a
     * quirk to tidy away: it is why a control needs no extra call to be
     * given an id, and the id is what it reports with in WM_COMMAND.
     *
     * Taking it literally as a menu is what the first message box did,
     * and the result was a button that drew Program Manager's menu bar
     * inside itself - the window said ", menu" in the log and the menu
     * it had was somebody else's.
     */
    UINT     id;

    /*
     * **WHETHER A DROPPED FILE MAY LAND HERE**, which Windows kept in
     * WS_EX_ACCEPTFILES. There are no extended styles in this kernel, so
     * it is a field - the same answer the control id above got, for the
     * same reason: one bit per window is a bit, not a table.
     *
     * DragAcceptFiles sets it; File Manager reads it to decide whether
     * a window under the pointer will take what is being dragged.
     */
    int      accept_files;

    /*
     * Children. A window's rectangle is always in screen coordinates, even
     * for a child, so that hit testing and painting need no conversion;
     * moving a parent offsets its descendants instead. z orders a window
     * among its siblings only, higher being nearer the front, which is what
     * keeps a child group together when its parent is raised.
     */
    HWND     parent;
    int      z;

    /*
     * **AND THE OWNER, FOR A WINDOW THAT IS NOT A CHILD**, which is the
     * window a popup or a dialog belongs to. CreateWindow took a
     * non-child's `parent` argument and threw it away, which kept the
     * z order and the clipping right - a popup is not inside anything -
     * and lost the one thing the argument means for it: GW_OWNER
     * answered zero for every popup, and a destroyed active popup had
     * nobody to hand the activation to. 17.9. Zero for a child, which
     * has a parent instead.
     */
    HWND     owner;

    /*
     * Where this window sits when it is an icon, once it has been one:
     * a top-level window goes to the first free slot along the bottom of
     * the screen the first time and back to the same slot after, which
     * is what 3.x kept as WINDOWPLACEMENT's ptMinPosition. 17.9.
     */
    int16_t  icon_x, icon_y;
    int      icon_set;

    /*
     * The child that was last activated inside this one. An MDI frame
     * keeps its active child's caption lit even while the frame itself
     * holds the activation, which the reference capture shows plainly:
     * Program Manager and its active group are both navy at once.
     */
    HWND     active_child;

    /*
     * Which of its descendants held the focus when this window was last
     * DEACTIVATED, so that activating it again gives the focus back
     * there - see SetActiveWindow. Read only after checking it is still
     * a visible child, because a handle outlives nothing here.
     */
    HWND     last_focus;

    RECT     rect;              /* whole window, screen coordinates */
    RECT     client;            /* client area, screen coordinates */

    /* Where the window goes back to when it stops being an icon. Only
       meaningful while WS_MINIMIZE is set. */
    RECT     restore;

    /* The extra bytes the class asked for with cbWndExtra, which is where
       a window keeps its own state instead of in a table keyed by handle. */
    int      extra_bytes;
    WORD     extra[WND_EXTRA_WORDS];

    /*
     * The DC this window owns, when its class asked for CS_OWNDC. Zero
     * otherwise, which is every window in the shell. It is made on the
     * first GetDC rather than at CreateWindow, because a window that is
     * never drawn on should not hold one - and freed by DestroyWindow,
     * because a DC slot is reused.
     */
    HDC      own_dc;

    RECT     update;            /* invalid area, window coordinates */
    int      needs_paint;
    int      erase;
    int      in_ncpaint;        /* UpdateWindow's WM_NCPAINT is under way */

    /*
     * FlashWindow's doing: the caption drawn in the state the window is
     * NOT in. Kept rather than painted once, because any repaint of the
     * frame afterwards has to draw the same thing.
     */
    int      flashing;

    /*
     * A window's text, which for an EDIT control is its CONTENTS rather
     * than its caption - see edit.c. 64 was enough for a caption and is
     * not enough for a field somebody types a path into, which is what
     * raised it in 16.9.
     *
     * **AND 128 WAS NOT ENOUGH FOR A MESSAGE BOX.** CONTROL.EXE's
     * "cannot find the Control Panel components" runs to 130 characters
     * and came out cut off mid-word ON THE SCREEN, which is the one
     * place a limit chosen here shows.
     *
     * **SO IT IS NOT AN ARRAY ANY MORE.** A multi-line edit control's
     * text is its window text too - that is 16.9's rule and the whole
     * reason GetDlgItemText works without knowing a control's class -
     * and a multi-line edit holds a FILE. No fixed size is right for
     * both a caption and NOTEPAD's buffer, so the text grows: 256 to
     * start with, which is what a caption or a field ever needs, and
     * reallocated by SetWindowText when something larger arrives.
     *
     * `text_max` is the allocation rather than the length, and the text
     * is always NUL-terminated inside it.
     */
    char    *text;
    int      text_max;
};

struct window *win_get(HWND h);
int win_ctx(HWND h);            /* the context that answers for it */
void win_set_topmost(HWND h, int on);

/* Replace a window's text, growing the allocation if it has to. Zero
   when there was no memory, which leaves the old text in place. */
int win_set_text(struct window *w, const char *src);

/* Room for `need` bytes, keeping what is there. What a multi-line edit
   control calls when its text outgrows its buffer. */
int win_grow_text(struct window *w, int need);

/*
 * MoveWindow in SCREEN coordinates, for the code that already has them.
 * The public MoveWindow converts a child's position from its parent's
 * client area, which is what the API says; this is what it calls. See
 * window.c.
 */
BOOL win_move_screen(HWND hwnd, int x, int y, int cx, int cy, BOOL repaint);

/* SetParent: the child keeps its place in its parent's client terms,
   and a non-child's owner changes instead. See window.c. */
HWND win_set_parent(HWND h, HWND np);

/* What GetClassInfo reads, by name or by atom. */
struct win_class_info {
    DWORD   proc16;             /* WNDPROC_NATIVE for a class of ours */
    UINT    style;
    int     wnd_extra, cls_extra;
    WORD    module;
    HICON   icon;
    HCURSOR cursor;
    HBRUSH  background;
    DWORD   menu16;
};
int win_class_query(const char *name, int atom, struct win_class_info *out);

/* Every window starts with this much text, which is what a caption or a
   field ever needs. */
#define WIN_TEXT_MIN 256

/*
 * Every visible window, back to front, parents before their children. This
 * is the order things must be painted in and the reverse of the order they
 * must be hit-tested in.
 */
/*
 * **HOW MANY WINDOWS THERE CAN BE, AND WHY IT IS DECLARED HERE.**
 *
 * It lived in window.c, so anything else that had to size an array of
 * windows wrote a number instead - and `msgq.c` wrote 32, which was
 * right when it was written and silently wrong from 16.8 onwards, when a
 * dialog with a control per child made 64 necessary. A window past the
 * end of that array is never found dirty and therefore never painted,
 * which is a failure with no error in it.
 *
 * One definition is the fix; the literal was only ever a symptom of
 * there not being one.
 *
 * 96 as of 16.17, and the number came from a real template rather than
 * from headroom: PIFEDIT.EXE's PIF form is thirty-five controls, and a
 * shell with three group windows, an application, its dialog and a File
 * Open dialog on top of that passes sixty-four while everything in it
 * is behaving.
 *
 * **AND 512 SINCE SEVERAL TASKS RUN AT ONCE**: Excel 5 alone creates
 * forty-odd windows before its first message, and Office Manager, Word
 * and Excel together with the shell are all of those at once.
 */
#define MAX_WINDOWS  512

BOOL win_class_exists(const char *name);

/*
 * `win_class_word` asked of a class rather than of a window of it, which
 * is what a check about INIT ORDER needs: a class stores the HCURSOR it
 * was handed at registration, so one registered before the cursor shapes
 * were built carries nothing and no window of it will ever say so.
 */
WORD win_class_word_by_name(const char *name, int index);

/*
 * The CLASS's own window procedure, which is what `CallWindowProc` needs
 * when a program subclasses one of this kernel's controls and passes a
 * message back. The window's own procedure is the subclass; handing that
 * back is a loop.
 */
WNDPROC win_class_proc(HWND h);
WNDPROC win_native_proc(DWORD marker, HWND h);
void    win_set_after(HWND h, HWND after);
HWND GetDesktopWindow(void);
HWND GetParent(HWND hwnd);
BOOL IsWindowEnabled(HWND hwnd);
int  GetWindowTextLength(HWND hwnd);
HWND FindWindow(const char *cls, const char *title);
int  win_paint_order(HWND *out, int max);

/*
 * Mark everything above `h` that overlaps it. Called where a WM_PAINT is
 * handed out rather than where one is asked for, because the z order can
 * change in between - which is exactly what milestone 16.14 found.
 */
void win_invalidate_above(HWND h);
void win_invalidate_covering(HWND h);

/*
 * A parent's children in CREATION order, which is what a dialog reads: a
 * template lists its controls in order and WS_GROUP marks the first of
 * each run, so a group is a range through this list and not through the
 * z order a click rearranges.
 */
int  win_children(HWND parent, HWND *out, int max);

/* Every minimised top-level window in a row along the bottom of the
   screen - the Task List's Arrange Icons (41). The count arranged. */
int  win_arrange_desktop_icons(void);

/* The part of a window actually on screen: its rectangle clipped by every
   ancestor's client area. A child cannot draw outside its parent. */
void win_visible_rect(HWND h, RECT *out);

/* Whether h is anywhere up the parent chain from child. */
int  win_is_ancestor(HWND h, HWND child);
/* The top-level window h is inside, or h itself. */
HWND win_top(HWND h);
void win_child_activate(HWND h);

/* A maximised window moved back to where a maximised window goes. */
void win_rezoom(HWND h);
int  win_on_screen(HWND hwnd);

/* The style the window's class was registered with, which is how the
   message pump knows whether a class asked for double clicks. */
UINT win_class_style(HWND h);

/* The class's own extra bytes and its own fields, which are not the
   window's. See win_class_word for why the two are so easy to confuse
   and what keeps them apart. */
/*
 * WM_MOVE and WM_SIZE, which are TWO QUESTIONS and are sent
 * independently - 16.23's finding, and the reason this takes two flags
 * rather than one. Exposed because ShowScrollBar changes the client
 * area without moving the window.
 */
void win_send_size(HWND h, WPARAM how, int moved, int resized);

WORD win_class_word(HWND h, int index);
WORD win_set_class_word(HWND h, int index, WORD value);

/*
 * Whether a window's caption should be drawn active. That is not the same
 * question as "is it the active window": the chain runs both ways, up
 * through the ancestors of the active window and down through each one's
 * remembered active child.
 */
int  win_draws_active(HWND h);

/* Set when the desktop itself needs repainting, cleared once it has been. */
extern int g_desktop_dirty;

#endif
