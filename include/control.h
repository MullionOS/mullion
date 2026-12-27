#ifndef WIN311_CONTROL_H
#define WIN311_CONTROL_H

/*
 * The predefined control classes. See control.c: a control is a window,
 * which is the whole of what made them work - a program creates one
 * with CreateWindow and it answers messages like anything else.
 */
void control_init(void);

/* Whether a click on `h` passes to what is beneath it: a label, or a
   group box, still on USER's own procedure - which is what their
   WM_NCHITTEST would answer, HTTRANSPARENT. See control.c. */
int  ctl_hit_transparent(HWND h);

/* How wide a check box or radio button must be to show all of its
   label, the mark and its gap included; 0 for any other control, or one
   whose label sits on the left. dialog.c widens a template's to it. */
int  btn_fit_width(HWND h);

/* A check box (13x13, measured) or a radio button at x,y: state 0, 1 or
   2, pushed for the two-pixel frame, dither for a one-bit sheet's middle
   state. BUTTON and USER's OBM_CHECKBOXES both draw with it. */
void btn_mark(HDC hdc, int x, int y, int radio, int state, int pushed,
              int dither);

/* The EDIT control, which is large enough to live in its own file.
   Registered by control_init rather than called by anything else. */
void edit_init(void);

/* The LISTBOX, for the same reason and on the same terms. Milestone 16.16
   chose it by measuring every DIALOG resource the twenty-four shipped
   applications carry: fifteen of them use one. See listbox.c. */
void listbox_init(void);

/*
 * **THE NATIVE DOOR INTO A LIST BOX.** Its LB_ messages carry Win16 far
 * pointers, because an LPARAM is thirty-two bits and a pointer here is
 * sixty-four - so this kernel's own code cannot fill one by sending it a
 * message, exactly as it cannot set a caption by sending WM_SETTEXT.
 */
int  listbox_add(HWND lb, const char *s);
void listbox_reset(HWND lb);
int  listbox_count(HWND lb);
int  listbox_cursel(HWND lb);
void listbox_select(HWND lb, int index);
int  listbox_text(HWND lb, int index, char *buf, int max);

/*
 * **THE HALF OF 16.53 A BOOT CAN CHECK.** Owner draw and multiple
 * columns are a layout and a message: the message needs a parent that
 * draws, which is a program and therefore a photograph, and the LAYOUT
 * is arithmetic. `lb_cell` and `lb_cell_at` take a description rather
 * than a window for exactly that reason - see listbox.c.
 */
int  lb_geom_selftest(void);
int  lb_multi_selftest(void);

/*
 * The COMBOBOX, which is a list box with a window round it - see
 * combo.c. 52 of the shipped desktop's controls are one, and 41 of
 * those are CBS_DROPDOWNLIST.
 */
void combo_init(void);

/*
 * What the list box inside a combo box reported, turned into what a
 * combo box is documented to report. Called by listbox.c, which does not
 * otherwise know it might be inside one, and answering non-zero when the
 * list DID belong to a combo - because a notification that reached the
 * combo must not also go to whatever the list's parent happens to be.
 */
int combo_list_notified(HWND list, int code);
int combo_is_list(HWND list);

int  combo_add(HWND combo, const char *s);
int  combo_count(HWND combo);
int  combo_cursel(HWND combo);
int  combo_text(HWND combo, char *buf, int max);
void combo_select(HWND combo, int index);
void combo_set_text(HWND combo, const char *s);

/*
 * Where a wrapped line breaks, checked against character indices
 * somebody can count. The four line functions read nothing but the
 * window, so the fixture is a `struct window` on the stack - which is
 * what lets this run with no screen, no control and no message loop.
 */
void ed_wrap_selftest(void);

/* The one undo record, given up when its control is destroyed - a
   handle is reused, so a record left behind would offer the next
   control somebody else's text to put back. */
void ed_window_gone(HWND h);
int  ed_clip_selftest(void);

#endif
