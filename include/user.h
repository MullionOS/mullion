#ifndef USER_H
#define USER_H

#include "types.h"
#include "gdi.h"

/*
 * USER: window classes, windows, and the message loop.
 *
 * The shapes here are the SDK's, because milestone 6 hands these structures
 * to 16-bit code through generated thunks and every difference between our
 * idea of a WNDCLASS and the documented one becomes a translation step that
 * should not need to exist.
 */

typedef LRESULT (*WNDPROC)(HWND, UINT, WPARAM, LPARAM);

/* ---- messages ---------------------------------------------------- */

#define WM_NULL           0x0000
#define WM_CREATE         0x0001
#define WM_DESTROY        0x0002
#define WM_NCDESTROY      0x0082
#define WM_MOVE           0x0003
#define WM_SIZE           0x0005

/*
 * WM_SIZE's wParam, in 1993's spelling rather than 95's SIZE_RESTORED
 * family. A program lays its contents out here, so a window that is
 * never told its size is a program that never lays itself out.
 */
#define SIZENORMAL        0
#define SIZEICONIC        1
#define SIZEFULLSCREEN    2
#define WM_ACTIVATE       0x0006
#define WM_SETFOCUS       0x0007
#define WM_KILLFOCUS      0x0008
#define WM_SETTEXT        0x000C
#define WM_GETTEXT        0x000D
#define WM_GETTEXTLENGTH  0x000E
#define WM_PAINT          0x000F
#define WM_CLOSE          0x0010
#define WM_QUERYENDSESSION 0x0011
#define WM_QUIT           0x0012
#define WM_ENDSESSION     0x0016
#define WM_PAINTICON      0x0026

/* ExitWindows's return codes: 0 is "back to DOS", which here is off. */
#define EW_RESTARTWINDOWS 0x42
#define EW_REBOOTSYSTEM   0x43
#define WM_ERASEBKGND     0x0014

/* A control asking its parent - and a dialog asking itself - for the
   brush and colours to paint with: wParam the DC, lParam the control in
   the low word and what kind in the high. The answer is a brush. */
#define WM_CTLCOLOR       0x0019
#define CTLCOLOR_MSGBOX   0
#define CTLCOLOR_EDIT     1
#define CTLCOLOR_LISTBOX  2
#define CTLCOLOR_BTN      3
#define CTLCOLOR_DLG      4
#define CTLCOLOR_SCROLLBAR 5
#define CTLCOLOR_STATIC   6
#define WM_SHOWWINDOW     0x0018
#define WM_ENABLE         0x000A
#define WM_TIMER          0x0113

/* Posted by the COMM driver when a port crosses a threshold the program
   asked to be told about with EnableCommNotification - see comm.c. */
#define WM_COMMNOTIFY     0x0044

/*
 * **A DROPPED FILE.** wParam is an HDROP and the program is what frees
 * it - see win16shell.c, where the three calls that read one live. A
 * window only receives this if it asked with DragAcceptFiles, which is
 * the whole of what that call does.
 */
#define WM_DROPFILES      0x0233

#define WM_KEYDOWN        0x0100
#define WM_KEYUP          0x0101
#define WM_CHAR           0x0102
#define WM_DEADCHAR       0x0103
#define WM_SYSCHAR        0x0106
#define WM_SYSDEADCHAR    0x0107
#define WM_SYSKEYDOWN     0x0104
#define WM_SYSKEYUP       0x0105
#define WM_SYSCOMMAND     0x0112

#define WM_NCCREATE       0x0081
#define WM_NCCALCSIZE     0x0083
#define WM_NCHITTEST      0x0084
#define WM_NCPAINT        0x0085
#define WM_NCACTIVATE     0x0086
/*
 * **WM_SETCURSOR IS THE ONLY WAY A CLASS'S CURSOR REACHES THE SCREEN.**
 * The system sends it to the window under the pointer before every
 * mouse message, with the hit test code in the low word of lParam and
 * the message that prompted it in the high word, and DefWindowProc
 * answers it by calling SetCursor with the class's own.
 *
 * Measured rather than assumed: PBRUSH.EXE calls LoadCursor twice,
 * both times between two RegisterClass calls, and calls SetCursor NOT
 * ONCE in a whole run. So the class cursor is not an alternative route
 * - for the applications that ship it is the only one, exactly as 16.27
 * found for the class ICON one field along.
 */
#define WM_SETCURSOR      0x0020
#define WM_ACTIVATEAPP    0x001C
#define WM_CHILDACTIVATE  0x0022

/* A press in a window that is not active asks the window first: see
   mouse_activate in msgq.c. The answers are 3.1's own four. */
#define WM_MOUSEACTIVATE  0x0021
#define MA_ACTIVATE          1
#define MA_ACTIVATEANDEAT    2
#define MA_NOACTIVATE        3
#define MA_NOACTIVATEANDEAT  4

#define WM_NCMOUSEMOVE    0x00A0
#define WM_NCLBUTTONDOWN  0x00A1
#define WM_NCLBUTTONUP    0x00A2

#define WM_NCLBUTTONDBLCLK 0x00A3

#define WM_MOUSEMOVE      0x0200
#define WM_LBUTTONDOWN    0x0201
#define WM_LBUTTONUP      0x0202
#define WM_LBUTTONDBLCLK  0x0203
#define WM_RBUTTONDOWN    0x0204
#define WM_RBUTTONUP      0x0205
#define WM_RBUTTONDBLCLK  0x0206
#define WM_MBUTTONDOWN    0x0207
#define WM_MBUTTONUP      0x0208
#define WM_MBUTTONDBLCLK  0x0209

/* wParam bits on the mouse messages. */
#define MK_LBUTTON        0x0001
#define MK_RBUTTON        0x0002
#define MK_SHIFT          0x0004
#define MK_CONTROL        0x0008
#define MK_MBUTTON        0x0010

/* wParam values for WM_SYSCOMMAND. */
#define SC_SIZE           0xF000
#define SC_MOVE           0xF010
#define SC_MINIMIZE       0xF020
#define SC_MAXIMIZE       0xF030
#define SC_CLOSE          0xF060
#define SC_RESTORE        0xF120

/*
 * The Task List, which this kernel does not have - so the item is on the
 * system menu where 3.x put it and is greyed, which is how a menu says a
 * thing exists and cannot be done now. `SC_NEXTWINDOW` and
 * `SC_PREVWINDOW` are its neighbours in the SDK and are here because
 * WINTUTOR's CBT hook tests for them by number. `SC_NEXTWINDOW` is
 * also an MDI child's Next, Ctrl+F6, on USER.EXE's second system menu.
 */
#define SC_NEXTWINDOW     0xF040
#define SC_PREVWINDOW     0xF050
#define SC_TASKLIST       0xF130

/*
 * **SC_KEYMENU IS HOW A KEYSTROKE ASKS FOR A MENU**, and it is a message
 * rather than a call for two reasons that both matter here.
 *
 * It is what 3.x did: USER posted one when Alt was pressed and
 * DefWindowProc opened the menu, which is why a program could intercept
 * WM_SYSCOMMAND and decide otherwise.
 *
 * And it is what keeps a MODAL loop out of PeekMessage. The system menu
 * is opened with TrackPopupMenu, which pumps messages until it closes -
 * so a key handled where the key arrives would start a nested pump
 * inside a PeekMessage that is half way through an event it has already
 * taken off the queue. Posted instead, the loop runs from the program's
 * own DispatchMessage, which is where every other modal loop here runs.
 *
 * lParam carries the character, or zero for "just open the bar".
 */
#define SC_KEYMENU        0xF100

/*
 * ---- WinHelp commands ---------------------------------------------
 *
 * Read out of Open Watcom's own win16.h rather than remembered, on the
 * terms every constant here is: only HELP_QUIT has a caller, and it is
 * the one that must not be refused - see W16WinHelp, where a FALSE for
 * it stopped 21 of the twenty-four from closing.
 */
#define HELP_CONTEXT      0x0001
#define HELP_QUIT         0x0002
#define HELP_INDEX        0x0003
#define HELP_HELPONHELP   0x0004
#define HELP_SETINDEX     0x0005
#define HELP_CONTEXTPOPUP 0x0008
#define HELP_FORCEFILE    0x0009
#define HELP_KEY          0x0101
#define HELP_COMMAND      0x0102
#define HELP_PARTIALKEY   0x0105
#define HELP_MULTIKEY     0x0201
#define HELP_SETWINPOS    0x0203

/* ---- hit test codes ---------------------------------------------- */

#define HTERROR          (-2)
#define HTNOWHERE          0
#define HTCLIENT           1
#define HTCAPTION          2
#define HTSYSMENU          3
#define HTMENU             5
#define HTHSCROLL          6
#define HTVSCROLL          7
#define HTMINBUTTON        8
#define HTMAXBUTTON        9

/*
 * The eight sizing codes, and THE ORDER IS NOT THE OBVIOUS ONE: the two
 * top corners sit between HTTOP and HTBOTTOM, so a table written left,
 * right, top, bottom, and then the corners - which is how anybody would
 * write it from memory - puts HTBOTTOM at 13 where the real one has
 * HTTOPLEFT. Read out of Open Watcom's own win16.h rather than
 * remembered, on the terms 16.14 set after LOADMENU: a number invented
 * for our convenience sends a 1993 program somewhere plausible.
 *
 * HTBORDER stays what it has always been and is not one of these: it is
 * the code for a border that CANNOT be grabbed, which is exactly what a
 * window without WS_THICKFRAME has - so the answer this hit test already
 * gave is right for that case and wrong only for the other.
 */
#define HTLEFT            10
#define HTRIGHT           11
#define HTTOP             12
#define HTTOPLEFT         13
#define HTTOPRIGHT        14
#define HTBOTTOM          15
#define HTBOTTOMLEFT      16
#define HTBOTTOMRIGHT     17
#define HTBORDER          18

/*
 * WHICH WAY A SIZE IS GOING, IN SC_SIZE'S LOW NIBBLE - and this one is a
 * decision here rather than a measurement, because **the 3.x header does
 * not name these at all.** Win32 documents them as WMSZ_, and the
 * mechanism plainly predates the name, but nothing on hand says a 1993
 * program could read the direction out of an SC_SIZE. What a program CAN
 * do either way is what it would actually want: test `wp & 0xFFF0`
 * against SC_SIZE and refuse the resize, which is why DefWindowProc's own
 * switch masks the nibble off.
 */
#define WMSZ_LEFT          1
#define WMSZ_RIGHT         2
#define WMSZ_TOP           3
#define WMSZ_TOPLEFT       4
#define WMSZ_TOPRIGHT      5
#define WMSZ_BOTTOM        6
#define WMSZ_BOTTOMLEFT    7
#define WMSZ_BOTTOMRIGHT   8

/* ---- window styles ----------------------------------------------- */

#define WS_OVERLAPPED     0x00000000ul
#define WS_POPUP          0x80000000ul
#define WS_CHILD          0x40000000ul
#define WS_MINIMIZE       0x20000000ul
#define WS_MAXIMIZE       0x01000000ul
#define WS_VISIBLE        0x10000000ul
#define WS_DISABLED       0x08000000ul
#define WS_CLIPSIBLINGS   0x04000000ul
#define WS_CLIPCHILDREN   0x02000000ul
#define WS_BORDER         0x00800000ul
#define WS_DLGFRAME       0x00400000ul
#define WS_CAPTION        0x00C00000ul
#define WS_SYSMENU        0x00080000ul
#define WS_VSCROLL        0x00200000ul
#define WS_HSCROLL        0x00100000ul
#define WS_THICKFRAME     0x00040000ul
#define WS_MINIMIZEBOX    0x00020000ul
#define WS_MAXIMIZEBOX    0x00010000ul

/*
 * **WS_GROUP AND WS_TABSTOP ARE THE SAME BITS AS THE CAPTION BOXES**,
 * and that is the SDK's own numbering rather than a collision made here:
 * a child window has no minimise box and a top-level window is in no
 * group, so the two meanings never meet on one window. It is worth
 * knowing before somebody "fixes" it.
 */
#define WS_GROUP          0x00020000ul
#define WS_TABSTOP        0x00010000ul

#define WS_OVERLAPPEDWINDOW \
    (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME \
     | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)

/* Menu flags, with the SDK's values. */
#define MF_STRING         0x0000
#define MF_ENABLED        0x0000
#define MF_GRAYED         0x0001
#define MF_DISABLED       0x0002
#define MF_BITMAP         0x0004
#define MF_CHECKED        0x0008
#define MF_UNCHECKED      0x0000
#define MF_POPUP          0x0010
#define MF_MENUBARBREAK   0x0020
#define MF_MENUBREAK      0x0040
#define MF_HILITE         0x0080
#define MF_BYCOMMAND      0x0000
#define MF_BYPOSITION     0x0400
#define MF_SEPARATOR      0x0800
#define MF_HELP           0x4000  /* this bar item and those after it sit at the right */

/*
 * **MF_UNHILITE IS ZERO AND MF_MOUSESELECT IS THE TOP BIT**, both
 * measured against the vendor's `win16.h` rather than remembered - and
 * the first of them is why HiliteMenuItem reads the absence of a bit
 * rather than the presence of one. WRITE.EXE's two calls are
 * MF_HILITE|MF_MOUSESELECT and MF_MOUSESELECT alone, which is exactly
 * that pair; MF_MOUSESELECT says the highlight came from the pointer
 * and changes nothing about what is drawn.
 */
#define MF_UNHILITE       0x0000
#define MF_MOUSESELECT    0x8000

/* What WM_MENUSELECT says about the item: that it is on a window's
   system menu. 0x2000 in the vendor's `win16.h`. */
#define MF_SYSMENU        0x2000

/*
 * **ChangeMenu's ACTION flags**, which is the only place they appear.
 * ChangeMenu is the Windows 2.x call that AppendMenu, InsertMenu,
 * ModifyMenu, DeleteMenu and RemoveMenu were split out of in 3.0, and
 * these are what say which of the five it is being asked to be. A
 * caller naming none of them means insert, which is why MF_INSERT is
 * zero and why reading the flags with `&` and no default silently
 * appends where the program meant to insert.
 *
 * **MF_CHANGE AND MF_HILITE ARE BOTH 0x0080, AND THAT IS MICROSOFT'S
 * OWN COLLISION RATHER THAN A MISTAKE HERE.** It was checked against
 * the vendor's `win16.h` rather than assumed, because two names for one
 * bit is exactly what a transcription error looks like. They never meet:
 * one is an action for ChangeMenu, the other a state for HiliteMenuItem,
 * and no call takes both. A program that passed MF_HILITE to ChangeMenu
 * would be asking it to modify an item, which is the one consequence
 * worth knowing about.
 */
#define MF_INSERT         0x0000
#define MF_CHANGE         0x0080
#define MF_APPEND         0x0100
#define MF_DELETE         0x0200
#define MF_REMOVE         0x1000

#define WM_HSCROLL        0x0114
#define WM_VSCROLL        0x0115
#define WM_COMMAND        0x0111
#define WM_INITMENU       0x0116
#define WM_INITMENUPOPUP  0x0117
#define WM_MENUSELECT     0x011F

/* ShowWindow commands, with the SDK's numbering. */
#define SW_HIDE            0
#define SW_SHOWNORMAL      1
#define SW_SHOWMINIMIZED   2
#define SW_SHOWMAXIMIZED   3
#define SW_SHOWNOACTIVATE  4
#define SW_SHOW            5
#define SW_MINIMIZE        6
#define SW_SHOWMINNOACTIVE 7
#define SW_SHOWNA          8
#define SW_RESTORE         9

/* SW_MAXIMIZE IS SW_SHOWMAXIMIZED, one value under two names, which is
   the vendor's own header rather than an alias added here. */
#define SW_MAXIMIZE        SW_SHOWMAXIMIZED

/*
 * Class styles. CS_DBLCLKS is the one that matters here: without it a
 * window is told about two separate clicks, which is the documented
 * behaviour and the reason a class has to ask for double clicks rather
 * than being given them.
 */
#define CS_VREDRAW        0x0001
#define CS_HREDRAW        0x0002
#define CS_DBLCLKS        0x0008

/*
 * **A CLASS MAY ASK FOR A DC OF ITS OWN**, and a program that draws
 * constantly did: GetDC lends one of FIVE, so a window that wanted a
 * device context permanently could not have one out of the cache
 * without starving everybody else. CS_OWNDC is how it says so, and
 * `GetDC` on such a window answers the same DC every time while
 * `ReleaseDC` does nothing - which is why a program holds the handle
 * from WM_CREATE to WM_DESTROY and never gives it back.
 *
 * WINTUTOR.EXE is what needed it. It takes a DC for its frame and one
 * for its client and keeps both, so the third call failed and every
 * paint after it drew nothing - with the log blaming the cache rather
 * than the class.
 *
 * CS_CLASSDC is the same bargain shared between every window of a
 * class. Nothing in the twenty-four asks for it, so it is refused by
 * name rather than aliased onto CS_OWNDC: sharing a DC is exactly the
 * thing that would go wrong invisibly.
 */
#define CS_OWNDC          0x0020
#define CS_CLASSDC        0x0040

/*
 * GetWindowWord / SetWindowWord indices. Zero and above index the extra
 * bytes the class asked for with cbWndExtra; the negative ones name the
 * window's own fields, which is how the SDK spelled it.
 */
#define GWW_ID           (-12)
#define GWW_HWNDPARENT    (-8)
#define GWW_HINSTANCE     (-6)
#define GWL_STYLE        (-16)
#define GWL_EXSTYLE      (-20)

/*
 * **GWL_WNDPROC IS HOW SUBCLASSING WORKS**, and it is the other half of
 * CallWindowProc: a program reads the procedure a window has, puts its
 * own in, and calls the one it saved for everything it does not want.
 * WINHELP does it to every button on its own button bar.
 *
 * What comes back for a NATIVE class is a marker rather than an
 * address, because a 64-bit function pointer does not fit in a LONG -
 * and that is safe for the reason `W16CallWindowProc` gives: handing
 * the marker back means DefWindowProc, which is what USER did for a
 * class it owned.
 */
#define GWL_WNDPROC       (-4)
#define GWL_HINSTANCE     (-6)
#define GWL_HWNDPARENT    (-8)
#define GWL_ID           (-12)

/* What GetWindowLong answers for a window whose procedure is this
   kernel's own. Not zero, because zero means "no window procedure" and
   a program would refuse to subclass; not an address, because there is
   no sixteen-bit one to give. */
#define WNDPROC_NATIVE   0xFFFF0000ul

/*
 * **AND ITS LOW WORD SAYS WHOSE PROCEDURE IT IS** - the native class's
 * index plus one, or nought for "the window's own class". A program
 * SUPERCLASSING one of ours asks GetClassInfo("COMBOBOX") for the
 * procedure, registers a class of its own around it and passes what it
 * does not handle back through CallWindowProc - and with a bare marker
 * that call looked up the class of the WINDOW, which is the program's,
 * so every message fell to DefWindowProc. Excel 5 superclasses EDIT,
 * BUTTON, COMBOBOX, COMBOLBOX and SCROLLBAR this way.
 */
#define WNDPROC_IS_NATIVE(p) (((DWORD)(p) & 0xFFFF0000ul) == WNDPROC_NATIVE)

/*
 * GetClassWord / SetClassWord, whose extra bytes are the CLASS's rather
 * than the window's: every window of the class shares them, which is
 * what a program uses to keep one cached brush for all of them. The
 * negative indices name the class's own fields, exactly as the ones
 * above name the window's.
 */
#define GCW_HBRBACKGROUND (-10)
#define GCW_HCURSOR       (-12)
#define GCW_HICON         (-14)
#define GCW_HMODULE       (-16)
#define GCW_STYLE         (-26)
#define GCW_CBWNDEXTRA    (-18)
#define GCW_CBCLSEXTRA    (-20)
#define GCL_WNDPROC       (-24)

/*
 * **THE ONE EXTENDED STYLE THIS KERNEL HAS.** There are no extended
 * styles here - 16.17 made WS_EX_ACCEPTFILES a field on the window
 * because there was nowhere else for it to live - so this constant
 * exists for exactly one caller: CreateWindowEx, which has to read the
 * argument it is handed rather than throw it away.
 */
#define WS_EX_ACCEPTFILES  0x00000010ul

/*
 * DrawText flags, with the SDK's values. DT_LEFT and DT_TOP are zero,
 * which is not laziness in the original: left and top are what you get
 * by asking for nothing.
 */
#define DT_TOP             0x0000
#define DT_LEFT            0x0000
#define DT_CENTER          0x0001
#define DT_RIGHT           0x0002
#define DT_VCENTER         0x0004
#define DT_BOTTOM          0x0008
#define DT_WORDBREAK       0x0010
#define DT_SINGLELINE      0x0020
#define DT_EXPANDTABS      0x0040
#define DT_TABSTOP         0x0080
#define DT_NOCLIP          0x0100
#define DT_EXTERNALLEADING 0x0200
#define DT_CALCRECT        0x0400
#define DT_NOPREFIX        0x0800

/*
 * Dialog styles, which live in the high word of a template's style the
 * way every other window style does. DS_SETFONT is the one that changes
 * how the template is READ rather than how it looks: it adds a point
 * size and a typeface name after the caption, and a parser that ignores
 * it starts reading the first control where the font name is.
 */
#define DS_ABSALIGN       0x0001
#define DS_SYSMODAL       0x0002
#define DS_LOCALEDIT      0x0020
#define DS_SETFONT        0x0040
#define DS_MODALFRAME     0x0080
#define DS_NOIDLEMSG      0x0100

#define WM_INITDIALOG     0x0110
#define WM_SETFONT        0x0030
#define WM_GETFONT        0x0031
#define WM_GETDLGCODE     0x0087

/* MessageBox styles and the values it returns. */
#define MB_OK              0x0000
#define MB_OKCANCEL        0x0001
/*
 * **THREE BUTTONS, ADDED IN 17.2 BECAUSE NOTEPAD'S SAVE PROMPT IS
 * ONE.** "The text in the %% file has changed. Do you want to save
 * the changes?" is Yes, No and Cancel, and a two-button version of it
 * is not a smaller dialog - it is one that cannot express "do not
 * close after all", which is the whole reason the prompt exists.
 * 16.45 added the second button for the same kind of reason.
 *
 * The value is the vendor's, out of win16.h, like every other
 * constant that crosses this boundary.
 */
#define MB_YESNOCANCEL     0x0003
#define MB_YESNO           0x0004

#define IDOK               1
#define IDCANCEL           2
#define IDYES              6
#define IDNO               7

/*
 * GetSystemMetrics indices, with the SDK's numbering. The VALUES come
 * from wm.c, which is the code that draws the chrome - see the note
 * there for why they are not repeated anywhere else.
 */
#define SM_CXSCREEN         0
#define SM_CYSCREEN         1
#define SM_CXVSCROLL        2
#define SM_CYHSCROLL        3
#define SM_CYCAPTION        4
#define SM_CXBORDER         5
#define SM_CYBORDER         6
#define SM_CXDLGFRAME       7
#define SM_CYDLGFRAME       8
#define SM_CYVTHUMB         9
#define SM_CXHTHUMB        10
#define SM_CXICON          11
#define SM_CYICON          12
#define SM_CXCURSOR        13
#define SM_CYCURSOR        14
#define SM_CYMENU          15
#define SM_CXFULLSCREEN    16
#define SM_CYFULLSCREEN    17
#define SM_MOUSEPRESENT    19
#define SM_CYVSCROLL       20
#define SM_CXHSCROLL       21
#define SM_DEBUG           22
#define SM_SWAPBUTTON      23
#define SM_CXMIN           28
#define SM_CYMIN           29
#define SM_CXSIZE          30
#define SM_CYSIZE          31
#define SM_CXFRAME         32
#define SM_CYFRAME         33
#define SM_CXMINTRACK      34
#define SM_CYMINTRACK      35
#define SM_CMETRICS        36

/* GetSysColor indices, likewise. */
#define COLOR_SCROLLBAR             0
#define COLOR_BACKGROUND            1
#define COLOR_ACTIVECAPTION         2
#define COLOR_INACTIVECAPTION       3
#define COLOR_MENU                  4
#define COLOR_WINDOW                5
#define COLOR_WINDOWFRAME           6
#define COLOR_MENUTEXT              7
#define COLOR_WINDOWTEXT            8
#define COLOR_CAPTIONTEXT           9
#define COLOR_ACTIVEBORDER         10
#define COLOR_INACTIVEBORDER       11
#define COLOR_APPWORKSPACE         12
#define COLOR_HIGHLIGHT            13
#define COLOR_HIGHLIGHTTEXT        14
#define COLOR_BTNFACE              15
#define COLOR_BTNSHADOW            16
#define COLOR_GRAYTEXT             17
#define COLOR_BTNTEXT              18
#define COLOR_INACTIVECAPTIONTEXT  19
#define COLOR_BTNHIGHLIGHT         20

int      wm_metric(int index);
COLORREF wm_syscolor(int index);

/* Answered and does nothing: the scheme here is the measured one and the
   values are constants wm.c also draws with. See wm.c. */
void     SetSysColors(int n, const int *indices, const COLORREF *values);

/*
 * **THE TWO MEASURED SHAPES, WITH ONE HOME EACH.** The raised bevel and
 * the 7 by 4 triangle were measured off a native 3.11 capture in 9.2, and
 * by 16.16 each had been written out three times - wm.c, scroll.c, and
 * control.c's buttons - with a combo box's drop-down button about to
 * make a fourth. A second copy of a measured value is the copy that
 * drifts, which is what GetSystemMetrics living in wm.c already settles
 * for the numbers; these are the same rule for the pixels.
 *
 * `wm_raised` is face grey, one pixel of white along the top and left,
 * two of shadow along the bottom and right, shadow winning at the
 * corners. `wm_triangle` is seven across and four tall about (cx, cy).
 */
#define WM_TRI_UP     0
#define WM_TRI_DOWN   1
#define WM_TRI_LEFT   2
#define WM_TRI_RIGHT  3

void     wm_raised(HDC hdc, int x, int y, int w, int h);
void     wm_pressed(HDC hdc, int x, int y, int w, int h);
void     wm_triangle(HDC hdc, int cx, int cy, int dir);

/*
 * **AND THE SCROLL BAR'S ARROW IS A THIRD SHAPE**, which 16.50 found by
 * reading the display driver's own `OBM_UPARROW`: the triangle above
 * with a 3 by 3 STEM under it, seven tall in all. "Fidelity: measured"
 * had said since 9.2 that the two were the same glyph, and they are
 * not - the caption's is the bare triangle, which the same measurement
 * confirms exactly, and the reading was generalised to the scroll bar
 * where it does not hold. `cx`, `cy` and `dir` mean what they mean for
 * the triangle; the stem is on the far side of the base.
 */
void     wm_arrow(HDC hdc, int cx, int cy, int dir);

/* The same arrow on a button EnableScrollBar has disabled: grey, with
   white below and to the right - the display driver's OBM_*ARROWI. */
void     wm_arrow_inactive(HDC hdc, int cx, int cy, int dir);

/*
 * And the system menu glyph, the third measured shape: a 13 by 3
 * bar, black outlined with a white interior and a shadow below and
 * right, two columns in from the button's left edge and seven rows
 * down. `bx` and `by` are the button's own corner. It is exported
 * as of 16.50 because `OBM_CLOSE` carries it twice, and a bar
 * drawn a second time in obm.c is the drift this file's own
 * comment above exists to prevent.
 */
void     wm_sysmenu_bar(HDC hdc, int bx, int by);

/*
 * USER's own bitmaps - the ones a NULL instance asks LoadBitmap for.
 * `obm_load` answers a fresh HBITMAP the caller owns, or zero with a
 * line saying which one it was and how big the display driver says it
 * is. See obm.c, and CLAUDE.md for what those drivers say about the
 * chrome this project measured off a capture.
 */
WORD     obm_load(WORD id);
void     obm_selftest(void);

/*
 * Control styles and notifications, with the SDK's values.
 *
 * BS_DEFPUSHBUTTON is the one a dialog gives the button Enter chooses,
 * and it is drawn with an extra black border OUTSIDE the button - which
 * is why a default button looks slightly smaller than its neighbours
 * rather than larger.
 */
#define BS_PUSHBUTTON      0x0000
#define BS_DEFPUSHBUTTON   0x0001
#define BS_CHECKBOX        0x0002
#define BS_AUTOCHECKBOX    0x0003
#define BS_RADIOBUTTON     0x0004
#define BS_3STATE          0x0005
#define BS_AUTO3STATE      0x0006
#define BS_GROUPBOX        0x0007
#define BS_AUTORADIOBUTTON 0x0009
#define BS_OWNERDRAW       0x000B

/*
 * **THE BUTTON TYPE IS THE LOW FOUR BITS**, not a set of flags. A check
 * box is 2 and a radio button is 4, so testing `style & BS_CHECKBOX`
 * says yes to a radio button as well - which is a bug that draws the
 * right control most of the time.
 */
#define BS_TYPEMASK        0x000F
#define BS_LEFTTEXT        0x0020

/*
 * Static styles. **THE LOW FOUR BITS ARE A TYPE, NOT FLAGS** - the same
 * shape as BS_, and the same trap: SS_ICON is 3, so `style & SS_CENTER`
 * and `style & SS_RIGHT` are BOTH true for an icon. That is how WINVER's
 * dialog came to draw the word "WinVer" - the NAME of an icon resource -
 * as centred text in a white box, on top of its own copyright line.
 */
#define SS_LEFT           0x0000
#define SS_CENTER         0x0001
#define SS_RIGHT          0x0002
#define SS_ICON           0x0003
#define SS_BLACKRECT      0x0004
#define SS_GRAYRECT       0x0005
#define SS_WHITERECT      0x0006
#define SS_BLACKFRAME     0x0007
#define SS_GRAYFRAME      0x0008
#define SS_WHITEFRAME     0x0009
#define SS_SIMPLE         0x000B
#define SS_LEFTNOWORDWRAP 0x000C
#define SS_TYPEMASK       0x000F
#define SS_NOPREFIX       0x0080

/*
 * Edit styles. ES_LEFT is zero for the reason DT_LEFT is: left is what
 * you get by asking for nothing.
 */
#define ES_LEFT           0x0000
#define ES_CENTER         0x0001
#define ES_RIGHT          0x0002
#define ES_MULTILINE      0x0004
#define ES_UPPERCASE      0x0008
#define ES_LOWERCASE      0x0010
#define ES_PASSWORD       0x0020
#define ES_AUTOVSCROLL    0x0040
#define ES_AUTOHSCROLL    0x0080
#define ES_NOHIDESEL      0x0100
#define ES_COMBO          0x0200  /* unnamed in the SDK: the edit inside a combo box */
#define ES_OEMCONVERT     0x0400
#define ES_READONLY       0x0800
#define ES_WANTRETURN     0x1000

/*
 * **EVERY CONTROL MESSAGE BELOW IS WM_USER PLUS A SMALL NUMBER, AND
 * WIN32 RENUMBERED ALL OF THEM.** That is the trap this block sat in
 * until 16.16: BM_GETCHECK is 0x00F0 in Win32 and 0x0400 in Win16,
 * EM_GETSEL is 0x00B0 and 0x0400, and the whole set moved. These were
 * written from the Win32 numbering under a comment claiming they were
 * "the SDK's", which is the kind of sentence `ctlmsg_check` now exists
 * to stop anybody writing again - see include/ctlmsg.h.
 *
 * Nothing could see it. A dialog calling CheckDlgButton reaches the
 * control through this header on both sides, so it agreed with itself
 * perfectly; only a 1993 binary sending the message itself would have
 * found it, by getting no answer at all.
 *
 * Button messages. A check box keeps its own state, so a dialog asks it
 * rather than remembering - which is why CheckDlgButton is a SendMessage
 * and not a table in the dialog manager.
 */
#define BM_GETCHECK       0x0400
#define BM_SETCHECK       0x0401
#define BM_GETSTATE       0x0402
#define BM_SETSTATE       0x0403
#define BM_SETSTYLE       0x0404

/* The dialog's default push button: Enter presses it. */
#define DM_GETDEFID       0x0400
#define DM_SETDEFID       0x0401
#define DC_HASDEFID       0x534B

/*
 * Edit messages. An edit control keeps its text where every window
 * keeps its text, so there is no EM_SETTEXT: WM_SETTEXT is how a caller
 * fills one, which is why SetDlgItemText works on an edit without
 * knowing what it is.
 */
#define EM_GETSEL         0x0400
#define EM_SETSEL         0x0401
#define EM_GETRECT        0x0402
#define EM_SETRECT        0x0403
#define EM_SETRECTNP      0x0404
#define EM_GETMODIFY      0x0408
#define EM_SETMODIFY      0x0409
#define EM_GETLINECOUNT   0x040A
#define EM_LINEINDEX      0x040B
#define EM_SETHANDLE      0x040C
#define EM_GETHANDLE      0x040D
#define EM_LINESCROLL     0x0406
#define EM_LINELENGTH     0x0411
#define EM_REPLACESEL     0x0412
#define EM_GETLINE        0x0414
#define EM_LIMITTEXT      0x0415
#define EM_LINEFROMCHAR   0x0419
#define EM_SETTABSTOPS    0x041B
#define EM_GETFIRSTVISIBLELINE 0x041E
#define EM_SETREADONLY    0x041F

/*
 * Undo. The values are the VENDOR'S, out of the table `mkctlmsg.py`
 * generates from Open Watcom's own win16.h - which is what the boot
 * check compares these against, so a number typed from memory here
 * fails rather than works by luck. A first draft of this block did
 * exactly that and wrote arithmetic it had invented.
 */
#define EM_CANUNDO        0x0416
#define EM_UNDO           0x0417
#define EM_EMPTYUNDOBUFFER 0x041D

/*
 * **THE FOUR CLIPBOARD MESSAGES ARE NOT EM_ AT ALL**, which is what
 * 17.2 measured out of NOTEPAD.EXE: its Edit menu's Cut, Copy, Paste
 * and Delete items carry ids 768, 769, 770 and 771, and those ARE
 * these numbers. A program of the era did not implement cut and paste
 * - it forwarded the menu id to the focused control as a message.
 */
#define WM_CUT            0x0300
#define WM_COPY           0x0301
#define WM_PASTE          0x0302
#define WM_CLEAR          0x0303
#define WM_UNDO           0x0304

/*
 * What a control tells its parent through WM_COMMAND. The button's
 * BN_CLICKED is zero; an edit's codes are their own set and they are not
 * interchangeable, which is why the parent has to know what it asked.
 */
#define EN_SETFOCUS       0x0100
#define EN_KILLFOCUS      0x0200
#define EN_CHANGE         0x0300
#define EN_UPDATE         0x0400
#define EN_MAXTEXT        0x0501

/*
 * **THE LISTBOX**, milestone 16.16. Fifteen of the twenty-four shipped
 * applications put one in a dialog, in 59 controls between them, and it
 * is what the common File Open dialog is made of - see listbox.c, where
 * the same measurement settles what a list box here does and does not
 * do.
 *
 * The styles are the SDK's values. The two that matter are LBS_NOTIFY,
 * which all 59 set, and LBS_SORT, which 47 do.
 */
#define LBS_NOTIFY            0x0001
#define LBS_SORT              0x0002
#define LBS_NOREDRAW          0x0004
#define LBS_MULTIPLESEL       0x0008
#define LBS_OWNERDRAWFIXED    0x0010
#define LBS_OWNERDRAWVARIABLE 0x0020
#define LBS_HASSTRINGS        0x0040
#define LBS_USETABSTOPS       0x0080
#define LBS_NOINTEGRALHEIGHT  0x0100
#define LBS_MULTICOLUMN       0x0200
#define LBS_WANTKEYBOARDINPUT 0x0400
#define LBS_EXTENDEDSEL       0x0800
#define LBS_DISABLENOSCROLL   0x1000

/*
 * The messages. Every one is WM_USER plus a small number, which is why
 * they collide with an application's own WM_USER messages unless it is
 * sending them to a list box - and it always is.
 */
#define LB_ADDSTRING       0x0401
#define LB_INSERTSTRING    0x0402
#define LB_DELETESTRING    0x0403
#define LB_RESETCONTENT    0x0405
#define LB_SETSEL          0x0406
#define LB_SETCURSEL       0x0407
#define LB_GETSEL          0x0408
#define LB_GETCURSEL       0x0409
#define LB_GETTEXT         0x040A
#define LB_GETTEXTLEN      0x040B
#define LB_GETCOUNT        0x040C
#define LB_SELECTSTRING    0x040D
#define LB_DIR             0x040E
#define LB_GETTOPINDEX     0x040F
#define LB_FINDSTRING      0x0410
#define LB_GETSELCOUNT     0x0411
#define LB_GETSELITEMS     0x0412
#define LB_SETTABSTOPS     0x0413
DWORD tabbed_text_out(HDC hdc, int x, int y, const char *s, int n,
                      int ntabs, const int16_t *tabs, int origin);
#define LB_SETCOLUMNWIDTH  0x0416
#define LB_SETTOPINDEX     0x0418
#define LB_GETITEMRECT     0x0419
#define LB_GETITEMDATA     0x041A
#define LB_SETITEMDATA     0x041B
#define LB_SELITEMRANGE    0x041C
#define LB_SETCARETINDEX   0x041F
#define LB_GETCARETINDEX   0x0420
#define LB_SETITEMHEIGHT   0x0421
#define LB_GETITEMHEIGHT   0x0422
#define LB_FINDSTRINGEXACT 0x0423

/* The last one, which is what a range test needs and what a literal in
   one would get wrong the next time a message is added. */
#define LB_MSGLAST         LB_FINDSTRINGEXACT

/* **LB_ERR IS -1 AND EVERY CALLER CHECKS IT**, which is why an index and
   a failure share a return value at all: a list box index is small and
   never negative, so there was a spare one. */
#define LB_ERR        (-1)
#define LB_ERRSPACE   (-2)

/* What a list box tells its parent, in the high word of the WM_COMMAND
   lParam. LBN_DBLCLK is the one that opens a file. */
#define LBN_ERRSPACE  (-2)
#define LBN_SELCHANGE 1
#define LBN_DBLCLK    2
#define LBN_SELCANCEL 3
#define LBN_SETFOCUS  4
#define LBN_KILLFOCUS 5

/*
 * ---- OWNER DRAW, milestone 16.53 ----------------------------------
 *
 * **THE CONTROL OWNS THE RECTANGLE AND THE PARENT OWNS THE PIXELS.**
 * That inversion is the whole of what these four messages are: a list
 * box with LBS_OWNERDRAWFIXED still keeps the items, the selection, the
 * scrolling and the hit test, and asks its parent to put something in
 * each row rather than drawing a string there.
 *
 * **Measured before any of it was written**, which is what sized the
 * milestone: of the 59 LISTBOX controls the twenty-four shipped
 * applications carry, **22 are owner-drawn**, across six binaries - and
 * five of those six run here. That is the second most common list box
 * style after LBS_NOTIFY, which every one of the 59 sets.
 *
 * And **LBS_MULTICOLUMN is exactly 2, and both of them are icon
 * choosers** - PROGMAN's "Change Icon" and PACKAGER's "Insert Icon" -
 * which is 16.51's "Copy and Move are one dialog" in a different
 * resource: a count of two that turns out to name one thing.
 *
 * The numbers are the vendor's own, out of `win16.h` rather than from
 * memory, on the terms 16.16 set for the control messages after four of
 * the LB_ values had been typed in from Win32's numbering.
 */
#define WM_DRAWITEM       0x002B
#define WM_MEASUREITEM    0x002C
#define WM_DELETEITEM     0x002D
#define WM_VKEYTOITEM     0x002E
#define WM_CHARTOITEM     0x002F
#define WM_COMPAREITEM    0x0039

/* Which kind of thing is asking. One message serves menus, list boxes,
   combo boxes and buttons, so the parent has to be told which. */
#define ODT_MENU        1
#define ODT_LISTBOX     2
#define ODT_COMBOBOX    3
#define ODT_BUTTON      4

/* What to draw. These are a SET rather than a type: a row that has just
   been selected while the control has the focus is SELECT and FOCUS at
   once, and a full repaint is DRAWENTIRE with whichever of the other
   two the item's state calls for. */
#define ODA_DRAWENTIRE  0x0001
#define ODA_SELECT      0x0002
#define ODA_FOCUS       0x0004

/* What the item IS, which is a different question from what to draw:
   `itemAction` says which part of the picture is wanted and
   `itemState` says what the item's condition is. */
#define ODS_SELECTED    0x0001
#define ODS_GRAYED      0x0002
#define ODS_DISABLED    0x0004
#define ODS_CHECKED     0x0008
#define ODS_FOCUS       0x0010

/*
 * **PACKED, for the reason MSG is**, and checked against the size the
 * other side already decided. Five words, two handles, a RECT and a
 * DWORD: 22 is not a multiple of four, so a compiler left to itself
 * pads `itemData` to offset 24 and the structure to 28 bytes - and a
 * 1993 program reading the rectangle it was handed would get the first
 * seven fields right and the last one from the wrong place, which is
 * the failure shape 16.1 recorded for MSG and that takes longest to
 * see.
 *
 * Twenty-six bytes, measured by compiling the vendor's declaration with
 * an assertion on the size and on four field offsets - hwndItem at 10,
 * hDC at 12, rcItem at 14, itemData at 22 - with `sizeof(RECT) == 8` as
 * the control, because a probe whose every candidate is refused looks
 * exactly like a probe that could not run. Seventh structure through
 * that rule after TEXTMETRIC, MSG, LOGFONT, OPENFILENAME, CREATESTRUCT,
 * the DCB and EVENTMSG.
 *
 * One layout serves both sides because of it: a native parent is handed
 * a pointer to one of these and a 16-bit one is handed a far pointer to
 * a copy of the same bytes in a Win16 global block.
 */
typedef struct __attribute__((packed)) tagDRAWITEMSTRUCT {
    UINT     CtlType;
    UINT     CtlID;
    UINT     itemID;
    UINT     itemAction;
    UINT     itemState;
    HWND     hwndItem;
    HDC      hDC;
    RECT     rcItem;
    DWORD    itemData;
} DRAWITEMSTRUCT;

typedef char drawitem_is_26_bytes[sizeof(DRAWITEMSTRUCT) == 26 ? 1 : -1];

/* An owner-draw structure sent to a control's parent: as a far pointer
   to a copy in Win16 memory for a 16-bit parent, flat for a native one,
   and read back afterwards. See listbox.c. */
LRESULT ctl_ask_parent(HWND parent, UINT msg, WPARAM id, void *s, int bytes);

/*
 * MEASUREITEMSTRUCT, and `itemHeight` is IN-OUT the way MMTIME's first
 * word is: the control fills in what it would use and the parent writes
 * back what it wants. A parent that does not handle the message leaves
 * the control's own answer in place, which is what makes an unanswered
 * WM_MEASUREITEM a working list box rather than one of zero-height
 * rows.
 */
typedef struct __attribute__((packed)) tagMEASUREITEMSTRUCT {
    UINT     CtlType;
    UINT     CtlID;
    UINT     itemID;
    UINT     itemWidth;
    UINT     itemHeight;
    DWORD    itemData;
} MEASUREITEMSTRUCT;

typedef char measureitem_is_14_bytes[sizeof(MEASUREITEMSTRUCT) == 14 ? 1 : -1];

/*
 * DELETEITEMSTRUCT, which is the other half of `itemData`'s life: a
 * program that put a handle in an owner-drawn item's long has nothing
 * else to tell it the item has gone. Twelve bytes, measured the same
 * way - hwndItem at 6 and itemData at 8.
 */
typedef struct __attribute__((packed)) tagDELETEITEMSTRUCT {
    UINT     CtlType;
    UINT     CtlID;
    UINT     itemID;
    HWND     hwndItem;
    DWORD    itemData;
} DELETEITEMSTRUCT;

/*
 * WM_COMPAREITEM's block: how a SORTED owner-drawn list with no strings
 * finds an item's place, the list asking its parent which of two comes
 * first. Eighteen bytes, field for field the vendor's win16.h - the
 * answer is -1, 0 or 1, item 1 against item 2.
 */
typedef struct __attribute__((packed)) tagCOMPAREITEMSTRUCT {
    UINT     CtlType;
    UINT     CtlID;
    HWND     hwndItem;
    UINT     itemID1;
    DWORD    itemData1;
    UINT     itemID2;
    DWORD    itemData2;
} COMPAREITEMSTRUCT;

typedef char deleteitem_is_12_bytes[sizeof(DELETEITEMSTRUCT) == 12 ? 1 : -1];

/*
 * **THE COMBOBOX**, milestone 16.16. Eight of the twenty-four put one in
 * a dialog, in 52 controls between them - and 41 of those 52 are
 * CBS_DROPDOWNLIST, the form with no edit field at all, which is why
 * that is the one built first. CHARMAP's font list is one of them.
 *
 * **CBS_SIMPLE, CBS_DROPDOWN and CBS_DROPDOWNLIST ARE A TYPE IN THE LOW
 * TWO BITS, NOT THREE FLAGS**, which is the same trap `BS_` set in 16.8
 * and `SS_` set in 16.9 - and the third time this file has recorded it.
 * `style & CBS_TYPEMASK` is the only way to ask.
 */
#define CBS_SIMPLE            0x0001
#define CBS_DROPDOWN          0x0002
#define CBS_DROPDOWNLIST      0x0003
#define CBS_TYPEMASK          0x0003
#define CBS_OWNERDRAWFIXED    0x0010
#define CBS_OWNERDRAWVARIABLE 0x0020
#define CBS_AUTOHSCROLL       0x0040
#define CBS_OEMCONVERT        0x0080
#define CBS_SORT              0x0100
#define CBS_HASSTRINGS        0x0200
#define CBS_NOINTEGRALHEIGHT  0x0400
#define CBS_DISABLENOSCROLL   0x0800

/*
 * **THESE OVERLAP THE LB_ NUMBERS AND THAT IS NOT A MISTAKE.** Both sets
 * are WM_USER plus a small number, so CB_ADDSTRING (WM_USER+3) IS
 * LB_DELETESTRING - and it does not matter, because a message is
 * interpreted by the class of the window it is sent to. That is the
 * clearest consequence there is of a control being a window.
 */
#define CB_GETEDITSEL      0x0400
#define CB_LIMITTEXT       0x0401
#define CB_SETEDITSEL      0x0402
#define CB_ADDSTRING       0x0403
#define CB_DELETESTRING    0x0404
#define CB_DIR             0x0405
#define CB_GETCOUNT        0x0406
#define CB_GETCURSEL       0x0407
#define CB_GETLBTEXT       0x0408
#define CB_GETLBTEXTLEN    0x0409
#define CB_INSERTSTRING    0x040A
#define CB_RESETCONTENT    0x040B
#define CB_FINDSTRING      0x040C
#define CB_SELECTSTRING    0x040D
#define CB_SETCURSEL       0x040E
#define CB_SHOWDROPDOWN    0x040F
#define CB_GETITEMDATA     0x0410
#define CB_SETITEMDATA     0x0411
#define CB_GETDROPPEDCONTROLRECT 0x0412
#define CB_SETITEMHEIGHT   0x0413
#define CB_GETITEMHEIGHT   0x0414
#define CB_SETEXTENDEDUI   0x0415
#define CB_GETEXTENDEDUI   0x0416
#define CB_GETDROPPEDSTATE 0x0417
#define CB_FINDSTRINGEXACT 0x0418

#define CB_OKAY       0
#define CB_ERR        (-1)
#define CB_ERRSPACE   (-2)

#define CBN_ERRSPACE     (-1)
#define CBN_SELCHANGE    1
#define CBN_DBLCLK       2
#define CBN_SETFOCUS     3
#define CBN_KILLFOCUS    4
#define CBN_EDITCHANGE   5
#define CBN_EDITUPDATE   6
#define CBN_DROPDOWN     7
#define CBN_CLOSEUP      8
#define CBN_SELENDOK     9
#define CBN_SELENDCANCEL 10

/*
 * What WM_GETDLGCODE answers with: which keystrokes a control wants for
 * itself. Without it a dialog takes every one of them, and an edit
 * cannot be typed into.
 */
#define DLGC_WANTARROWS   0x0001
#define DLGC_WANTTAB      0x0002
#define DLGC_WANTALLKEYS  0x0004
#define DLGC_HASSETSEL    0x0008
#define DLGC_DEFPUSHBUTTON 0x0010
#define DLGC_UNDEFPUSHBUTTON 0x0020
#define DLGC_RADIOBUTTON  0x0040
#define DLGC_BUTTON       0x2000
#define DLGC_STATIC       0x0100
#define DLGC_WANTCHARS    0x0080

#define BN_CLICKED        0

/* A hit test result that says "I am not here": a click passes through
   to whatever is behind, which is what a label must do. */
#define HTTRANSPARENT    (-1)

/* PeekMessage flags. */
#define PM_NOREMOVE        0
#define PM_REMOVE          1
#define PM_NOYIELD         2

/*
 * CW_USEDEFAULT is a magic coordinate, not a real one.
 *
 * **SIGN-EXTENDED, and it has to be.** A Win16 caller pushes it as the
 * sixteen-bit 0x8000, and the thunk widens a coordinate by sign because
 * a negative coordinate is ordinary - so what reaches CreateWindow is
 * -32768, not +32768. Written the other way the sentinel never matches
 * anything a 1993 program sends, and the window is created at the far
 * top left of a coordinate space instead of where the system chooses.
 */
#define CW_USEDEFAULT     ((int)(int16_t)0x8000)

/* ---- structures --------------------------------------------------- */

/*
 * MSG, field for field as the SDK declares it, so the message loop can hand
 * it straight to a 16-bit WndProc once the thunks exist.
 *
 * **PACKED, and that is load-bearing rather than tidy.** The sentence
 * above was written in milestone 5 and was not true until 16.1 measured
 * it: three 16-bit fields followed by a 32-bit one is exactly the shape
 * a compiler pads, so lParam sat at offset 8 where Win16 puts it at 6,
 * and the structure was twenty bytes against Win16's eighteen. A Win16
 * program passing a far pointer to its own MSG would have had every
 * field from lParam onwards read from the wrong place - and the first
 * two fields, hwnd and message, would have been right, which is the
 * failure shape that takes longest to see.
 *
 * RECT and PAINTSTRUCT need none of this, having no field wider than a
 * word to align.
 */
typedef struct __attribute__((packed)) tagMSG {
    HWND     hwnd;
    WORD     message;
    WPARAM   wParam;
    LPARAM   lParam;
    DWORD    time;
    POINT    pt;
} MSG;

/*
 * Checked rather than believed. A structure shared with 1993 has a size
 * the other side already decided, so it is an assertion, not a property
 * of this file - and one that a future field added in the middle would
 * otherwise break silently.
 */
typedef char msg_is_18_bytes[sizeof(MSG) == 18 ? 1 : -1];

/*
 * EVENTMSG - one input event, as a journal hook sees it.
 *
 * **IT IS NOT A CUT-DOWN MSG.** There is no window in it, because an
 * event recorded before routing does not belong to one yet, and that is
 * the whole point of recording at this level: a macro played back into a
 * different arrangement of windows lands wherever the pointer now is,
 * which is what made Recorder's macros portable between sessions.
 *
 * Ten bytes, measured twice from RECORDER.DLL rather than remembered.
 * Its HC_GETNEXT path copies exactly **ten** bytes into the EVENTMSG the
 * system supplies, and its record path reads `es:[bx]` as the message,
 * `es:[bx+2]` as a virtual key, `es:[bx+4]` and the DWORD at
 * `es:[bx+6]` - which is the time, subtracted from the previous event's
 * to store a delay. So every field is read and the layout is pinned from
 * both ends. Checked against Open Watcom's own header on top of that,
 * because a structure shared with 1993 has a size the other side already
 * decided.
 *
 * `paramL` and `paramH` are deliberately not named after what they
 * carry, because what they carry depends on the message: for a key it is
 * the virtual key and the lParam's high word, and for a mouse message it
 * is x and y. The SDK spells them this way for the same reason.
 */
typedef struct __attribute__((packed)) tagEVENTMSG {
    WORD     message;
    WORD     paramL;
    WORD     paramH;
    DWORD    time;
} EVENTMSG;

typedef char eventmsg_is_10_bytes[sizeof(EVENTMSG) == 10 ? 1 : -1];

typedef struct {
    UINT     style;
    WNDPROC  lpfnWndProc;
    int      cbClsExtra;
    int      cbWndExtra;
    HINSTANCE hInstance;
    HICON    hIcon;
    HCURSOR  hCursor;
    HBRUSH   hbrBackground;
    LPCSTR   lpszMenuName;
    LPCSTR   lpszClassName;
} WNDCLASS;

typedef struct {
    HDC      hdc;
    BOOL     fErase;
    RECT     rcPaint;
    BOOL     fRestore;
    BOOL     fIncUpdate;
    BYTE     rgbReserved[16];
} PAINTSTRUCT;

/* ---- API ---------------------------------------------------------- */

void    user_init(void);
void    msgq_init(void);
void    wm_init(void);

ATOM    RegisterClass(const WNDCLASS *wc);

/*
 * The same, for a class registered by 16-bit code. It takes the pieces
 * rather than a WNDCLASS because the structure a Win16 caller passes is
 * not this one - ours holds 64-bit pointers where a 1993 program's holds
 * far pointers - so win16user.c is what reads it apart.
 */
ATOM    win_register_class16(const char *name, DWORD proc16,
                             HBRUSH background, UINT style, int wnd_extra,
                             int cls_extra, DWORD menu16,
                             HICON icon, HCURSOR cursor, WORD module);

/* The name behind an atom RegisterClass returned, or NULL. */
const char *win_class_name(ATOM a);

/* The class a window was made from, by name. */
const char *win_class_of(HWND hwnd);

/* Milestone 16.24: what one window is to another, and the walk behind it. */
BOOL    IsChild(HWND parent, HWND child);
int     GetClassName(HWND h, char *buf, int max);
BOOL    FlashWindow(HWND h, BOOL invert);
UINT    GetDoubleClickTime(void);
void    SetDoubleClickTime(UINT ms);
int     win_enum(HWND parent, int (*fn)(HWND, LPARAM, void *), LPARAM lp,
                 void *ctx);

/* Taking a class away, which is refused while a window still uses it. */
BOOL    UnregisterClass(LPCSTR name, HINSTANCE inst);

/* The update area is one rectangle here, so this is the region's box -
   more than was asked for and never less. See window.c. */
void    InvalidateRgn(HWND hwnd, HRGN hrgn, BOOL erase);

/* The far pointer to the menu name a 16-bit class was registered with,
   or zero. What a window of that class gets when it asks for no menu of
   its own - see the note on struct wndclass. */
DWORD   win_class_menu16(const char *name);

HWND    CreateWindow(LPCSTR className, LPCSTR windowName, DWORD style,
                     int x, int y, int w, int h,
                     HWND parent, HMENU menu, HINSTANCE inst, void *param);
BOOL    DestroyWindow(HWND hwnd);
BOOL    ShowWindow(HWND hwnd, int cmd);
BOOL    IsWindow(HWND hwnd);
BOOL    IsWindowVisible(HWND hwnd);
BOOL    IsIconic(HWND hwnd);
BOOL    IsZoomed(HWND hwnd);

/*
 * The extra bytes a class reserved with cbWndExtra, plus the handful of
 * window fields the negative indices name. A window keeps its own state
 * here rather than in a table the application has to key by handle.
 */
WORD    GetWindowWord(HWND hwnd, int index);
WORD    SetWindowWord(HWND hwnd, int index, WORD value);
LONG    GetWindowLong(HWND hwnd, int index);
LONG    SetWindowLong(HWND hwnd, int index, LONG value);

BOOL    GetWindowRect(HWND hwnd, RECT *r);
BOOL    GetClientRect(HWND hwnd, RECT *r);

/* Between a window's client coordinates and the screen's. GetClientRect
   reports a 0-based rectangle, so this is what turns it into a position. */
BOOL    ClientToScreen(HWND hwnd, POINT *pt);
BOOL    ScreenToClient(HWND hwnd, POINT *pt);

int     GetWindowText(HWND hwnd, LPSTR buf, int max);
BOOL    SetWindowText(HWND hwnd, LPCSTR text);

HWND    WindowFromPoint(POINT pt);
/*
 * Mouse capture. While a window holds it every mouse message goes to that
 * window wherever the pointer is, which is what makes dragging work once
 * the pointer leaves the caption it started on.
 */
HWND    SetCapture(HWND hwnd);
void    ReleaseCapture(void);
HWND    GetCapture(void);

BOOL    MoveWindow(HWND hwnd, int x, int y, int w, int h, BOOL repaint);

/* ---- menus -------------------------------------------------------- */

HMENU   CreateMenu(void);
HMENU   CreatePopupMenu(void);
BOOL    AppendMenu(HMENU menu, UINT flags, UINT id, LPCSTR text);
BOOL    DestroyMenu(HMENU menu);
BOOL    SetMenu(HWND hwnd, HMENU menu);
HMENU   GetSubMenu(HMENU menu, int pos);

/*
 * **A MENU LOADED FROM A RESOURCE BELONGS TO THE TASK THAT LOADED IT.**
 * The table holds sixteen and nothing ever gave one back, so the menus a
 * program loaded outlived it - and the sixth or seventh start of a
 * program in the life of the machine got "menu table full" and a window
 * with no menu bar, which is not an error anybody sees.
 *
 * Exactly the countdown 16.14 found in the local heap table and 12.16 found
 * in the process slots, in a third place. `menu_owner16` brackets the
 * one path that builds a menu for 16-bit code - the resource loader -
 * so ownership is recorded where it is created rather than guessed at
 * afterwards.
 */
void    menu_owner16(int on);
int     menu_release_task16(int task);

/* The most menus that have been in use at once, and how many there
   are. Reported at the boot checks: this table's size has been chosen
   twice and measured never, and when it filled in 17.1 what said so
   was a window with no menu bar three subsystems away. */
int     menu_peak(void);
int     menu_count(void);
HWND    SetFocus(HWND hwnd);

/*
 * Who receives keystrokes, which is a different question from who owns
 * the caption bar - see SetFocus in window.c. They are the same window
 * until a dialog gives the focus to one of its controls.
 */
HWND    GetFocus(void);
BOOL    EnableWindow(HWND hwnd, BOOL enable);
int     menu_set_state(HMENU menu, UINT item, UINT flags, UINT group);

/*
 * The window's own system menu, built on demand so that a program can
 * edit it. Its item ids are the SC_ values and choosing one sends
 * WM_SYSCOMMAND rather than WM_COMMAND, which is the only thing about it
 * the tracking has to know.
 */
HMENU   GetSystemMenu(HWND hwnd, BOOL revert);

/* Which of its items apply, asked afresh every time it is shown because
   the window's state is exactly what changes in between. */
void    menu_sys_update(HWND hwnd);
void    menu_sys_mdi(HWND hwnd);

/* The position of the item with this id - or this HMENU, for a popup -
   in the menu itself and not its submenus, or -1. */
int     menu_pos_of(HMENU menu, UINT id);

/* It belongs to the window, so it goes when the window does. */
void    menu_sys_window_gone(HWND hwnd);

/* Where an item is found, against arithmetic: a menu that ticks NO item
   looks exactly like one whose setting is off. */
void    menu_selftest(void);
void    menu_key_selftest(void);
void    menu_cascade_selftest(void);
void    dc_above_selftest(void);

/* A menu bar item highlighted by the PROGRAM rather than by the system.
   See menu.c, where the bar's own drawing serves both. */
BOOL    HiliteMenuItem(HWND hwnd, HMENU menu, UINT item, UINT flags);

/*
 * **WHETHER THE MESSAGE BEING HANDLED CAME FROM SendMessage**, which is
 * what a program asks before it does anything that must not happen
 * inside somebody else's call. See msgq.c.
 */
BOOL    InSendMessage(void);

/* A 16-bit task has ended; release what it owned. See window.c. */
void    win_task_ended(int task);
void    win_module_gone(WORD module);   /* a library's classes, as it unloads */
int     win_classes_gone(int (*gone)(DWORD proc16)); /* a 32-bit library's */
int     win_rects_above(HWND hwnd, int whole, RECT *out);   /* dc.c */
void    dc_exclude_above(HDC h, HWND hwnd);
int     accel_release_task16(int task);
HMENU   GetMenu(HWND hwnd);

void    menu_init(void);

/* Painting the bar, and the drop-down tracking the window manager drives. */
void    menu_paint_bar(HDC hdc, HWND hwnd, int x, int y, int w, int h);
int     menu_bar_hit(HWND hwnd, int x, int y);
void    menu_press(HWND hwnd, int x, int y);
void    menu_track(int x, int y);
void    menu_release(int x, int y);
void    menu_cancel(void);
int     menu_tracking(void);

/* Whether a point is inside the open drop-down. A press inside one
   selects; a press outside dismisses. See menu.c. */
int     menu_hits(int x, int y);

/* Whether an open drop-down overlaps a rectangle, which a paint has to
   wait for: the drop-down is on the screen rather than in a window, so
   nothing clips a window's paint against it. Null asks whether one is
   open at all. See menu.c. */
int     menu_popup_covers(const RECT *r);

/* A mouse message while a menu is open, at a SCREEN point: non-zero
   means the menu answered it and no window procedure is told. See
   menu.c, and DispatchMessage, which asks. */
int     menu_mouse(UINT msg, int x, int y);

/*
 * The keyboard route to the menus.
 *
 * `menu_key` is consulted from PeekMessage beside the keyboard hook and
 * for the same reason: an open menu owns the keyboard exactly as it owns
 * the mouse, so a key must not reach the focus. Non-zero means the key
 * is gone, which is what the hook already means there.
 *
 * `menu_key_enter` is what SC_KEYMENU lands on once DispatchMessage has
 * it, because a menu's modal pump has to run from the message loop
 * rather than from inside PeekMessage.
 */
int     menu_key(UINT msg, WORD vk);
void    menu_disarm_alt(void);
void    menu_key_enter(HWND hwnd, WORD ch);

HWND    GetActiveWindow(void);
HWND    SetActiveWindow(HWND hwnd);
BOOL    BringWindowToTop(HWND hwnd);

/*
 * Walking the window list, which is the only way a program can. The
 * order among siblings is the Z ORDER and not the creation order; see
 * window.c, where the two lists sit ten lines apart on purpose.
 */
#define GW_HWNDFIRST    0
#define GW_HWNDLAST     1
#define GW_HWNDNEXT     2
#define GW_HWNDPREV     3
#define GW_OWNER        4
#define GW_CHILD        5

HWND    GetWindow(HWND hwnd, UINT cmd);

/*
 * Window properties: a program's own data, hung on a window by name.
 * Four per window, kept in the window, so they are freed with it. See
 * window.c for why that is not a table.
 */
BOOL     SetProp(HWND hwnd, LPCSTR name, HANDLE16 value);
HANDLE16 GetProp(HWND hwnd, LPCSTR name);
HANDLE16 RemoveProp(HWND hwnd, LPCSTR name);

BOOL    InvalidateRect(HWND hwnd, const RECT *r, BOOL erase);
BOOL    ValidateRect(HWND hwnd, const RECT *r);
/*
 * void, not BOOL. Win32 gave this a return value and Win16 did not, and
 * the declaration here had the later one - which nothing noticed for as
 * long as nothing implemented it. A Win16 program's stack is balanced by
 * the callee, so the argument bytes are what matter and this would have
 * worked either way; the signature is the documented one because that is
 * the rule, not because it changes the code.
 */
void    UpdateWindow(HWND hwnd);

int     DrawText(HDC hdc, const char *s, int n, RECT *rc, UINT format);

HDC     BeginPaint(HWND hwnd, PAINTSTRUCT *ps);
BOOL    EndPaint(HWND hwnd, const PAINTSTRUCT *ps);
void    win_erase_now(HWND hwnd);       /* WM_ERASEBKGND before WM_PAINT */

LRESULT DefWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

BOOL    GetMessage(MSG *m, HWND hwnd, UINT first, UINT last);
BOOL    IsMenu(HMENU h);
BOOL    PeekMessage(MSG *m, HWND hwnd, UINT first, UINT last, UINT flags);
BOOL    TranslateMessage(const MSG *m);
LRESULT DispatchMessage(const MSG *m);

/*
 * Paint everything that is waiting, before something is drawn straight
 * onto the screen over it. What menu.c calls before it takes a
 * save-under; see msgq.c for why that is not an optimisation.
 */
void    msg_flush_paints(void);
void    msg_paint_selftest(void);

/*
 * Put the backbuffer on the panel - but only once nothing is still
 * waiting to paint, so the screen never shows a desktop that has been
 * filled and windows that have not yet been drawn back over it. A tenth
 * of a second is the most it waits. See msgq.c.
 */
void    msg_present(void);

/*
 * The same, for a program that draws without coming back to its message
 * loop - a splash screen over a long startup, a progress bar: what has
 * been drawn for a tenth of a second is presented, whatever is pending.
 * Asked by the Win16 dispatcher on every call.
 */
void    msg_present_due(void);
BOOL    PostMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
LRESULT SendMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
void    PostQuitMessage(int code);
void    msgq_clear_quit(void);
void    msgq_window_gone(HWND h);       /* drop what was posted to it */
BOOL    msgq_post_app(int ctx, UINT msg, WPARAM wp, LPARAM lp);
void    msgq_report(const char *when);  /* what is waiting, in the log */
int     msgq_ctx_has_work(int ctx);     /* see task.c */
LRESULT msgq_send_local(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

/* Painting the desktop and one window's non-client area. The window manager
   owns both; DefWindowProc calls the second on WM_NCPAINT. */
void    wm_paint_desktop(void);
void    wm_paint_nonclient(HWND hwnd);

/*
 * The desktop, which has no window and therefore no WM_PAINT. Painted
 * by PeekMessage before anything else, because it is behind everything -
 * and there rather than in a message loop, because only one message loop
 * is ours. See msgq.c.
 */
void    wm_paint_desktop_if_dirty(void);
int     wm_hit_test(HWND hwnd, int x, int y);
const char *wm_hit_name(int ht);
void    wm_client_rect(HWND hwnd, const RECT *window, RECT *client);

/* The same arithmetic for a window that does not exist yet, which is
   what AdjustWindowRect is asked about. One copy of the metrics. */
void    wm_frame_rect(const RECT *window, DWORD style, int has_menu,
                      RECT *client);

/* ---- milestone 16.15 ----------------------------------------------- */
BOOL    AdjustWindowRect(RECT *r, DWORD style, BOOL has_menu);
UINT    RegisterWindowMessage(const char *name);
BOOL    GetUpdateRect(HWND h, RECT *r, BOOL erase);
BOOL    DeleteMenu(HMENU menu, UINT item, UINT flags);
BOOL    RemoveMenu(HMENU menu, UINT item, UINT flags);
int     GetMenuItemCount(HMENU menu);

/* In front of an item rather than after the last one, which is the half
   of ChangeMenu 16.17 left out. Seven of the twenty-four want it. */
BOOL    InsertMenu(HMENU menu, UINT before, UINT flags, UINT id,
                   LPCSTR text);

/* ---- milestone 16.25 ----------------------------------------------- */

/*
 * Asking a menu what it holds, which is how a program greys its own
 * Paste item and how WINHELP rebuilds its History list. Every one takes
 * an item by id or by position and the flag decides which; that is the
 * argument to get right, because a position read as an id finds
 * whatever item happens to carry that number.
 *
 * **GetMenuState answers 0xFFFF for an item that is not there**, not
 * zero - zero is enabled and unchecked, which is an ordinary state.
 */
UINT    GetMenuState(HMENU menu, UINT item, UINT flags);
UINT    GetMenuItemID(HMENU menu, int pos);
int     GetMenuString(HMENU menu, UINT item, char *buf, int max, UINT flags);
BOOL    ModifyMenu(HMENU menu, UINT item, UINT flags, UINT id, LPCSTR text);

/*
 * A popup where the program says rather than under a bar item. Modal in
 * the sense 16.8 settled: nothing is disabled, the call does not return
 * until the menu is dismissed, and the loop it runs pumps everybody's
 * messages.
 */
#define TPM_LEFTALIGN     0x0000
#define TPM_CENTERALIGN   0x0004
#define TPM_RIGHTALIGN    0x0008

BOOL    TrackPopupMenu(HMENU menu, UINT flags, int x, int y, int reserved,
                       HWND owner, const RECT *unused);

POINT   msgq_last_pos(void);
DWORD   msgq_last_time(void);
HDC     GetWindowDC(HWND hwnd);
void    wm_menu_bar_origin(HWND hwnd, int *x, int *y);

/* Where the system menu's drop-down hangs: the bottom left of its box. */
void    wm_sysmenu_origin(HWND hwnd, int *x, int *y);
int     wm_menu_bar_height(void);

/* Dragging a window by its caption. The outline is inverted onto the
   screen and the window itself only moves when the button comes up. */
void    wm_move_begin(HWND hwnd, int x, int y);
void    wm_move_track(int x, int y);
void    wm_move_end(void);
int     wm_moving(void);

/* ---- milestone 16.42 ----------------------------------------------- */

/*
 * Dragging a window by its BORDER, which is the same state machine with
 * one difference: a move carries all four edges and a size carries the
 * one or two the pointer grabbed. `wm_move_end` needs no second version,
 * because it has always handed `win_move_screen` a width and a height.
 */
void    wm_size_begin(HWND hwnd, int ht, int x, int y);

/*
 * **AND BY THE KEYBOARD, 16.55**: Move and Size chosen from the system
 * menu, which arrive as SC_MOVE and SC_SIZE with no grab point. The arrow
 * keys drive the same outline, Enter ends it and Escape cancels it -
 * Escape cancels a mouse drag too. `wm_move_key` is consulted from
 * PeekMessage beside `menu_key`, because a drag by the keys owns the
 * keyboard the way an open menu does.
 */
void    wm_move_keys_begin(HWND hwnd, int sizing);
int     wm_move_key(UINT msg, WORD vk);
int     wm_move_by_keys(void);

/*
 * **WHICH EDGES A SIZE DRAG IS HOLDING, OR ZERO IF NONE IS**, as the HT
 * code the drag began on.
 *
 * It exists because CAPTURE FORCES HTCLIENT. `route` answers HTCLIENT
 * for any message that reaches a window holding the capture, which is
 * what keeps a drag tracking once the pointer has left the border it
 * started on - and it means WM_SETCURSOR is asked about the client area
 * for the whole of a drag, so the window answers with its class cursor
 * and the pointer reverts to the arrow exactly while you are sizing.
 *
 * 16.47 found that by photographing one. The window manager has the
 * answer and the hit test cannot, so this is where WM_SETCURSOR asks
 * first - a drag's cursor belongs to the drag rather than to the window
 * under the pointer.
 */
int     wm_drag_hittest(void);

/* The round trip between an HT code and the four edges, which is the
   only part of a drag cursor anything can reach: the shape itself is on
   the screen for exactly as long as somebody is dragging. */
void    wm_drag_selftest(void);

/*
 * The smallest a window may be dragged to: what its own chrome needs,
 * COMPUTED rather than chosen. A window narrower than two borders or
 * shorter than its caption has no client area at all, and 16.23 already
 * had to clamp that arithmetic once - so the floor is asked of the file
 * that draws the chrome rather than named again here.
 */
void    wm_min_size(HWND hwnd, int *cx, int *cy);

/* Where the sizing border is, against arithmetic: a corner zone that is
   the wrong length still produces a border that sizes, so nothing on the
   screen says whether the corners are reachable. */
void    wm_size_selftest(void);
void    focus_selftest(void);

#endif
