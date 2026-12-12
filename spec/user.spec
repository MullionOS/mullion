# user.spec - the USER entry points this kernel already implements.
#
# Ordinals are Windows' own; see the note in spec/gdi.spec for why that
# is not a detail.
#
# TWO KINDS OF LINE LIVE HERE, and the difference is the honest content
# of milestone 16.1. An entry whose arguments are all scalars names the
# native function DIRECTLY - there is no wrapper, no marshalling and no
# new code at all, which is what "expose what already exists" promised.
# An entry that takes a POINTER cannot, because a Win16 caller passes
# selector:offset and the kernel holds a flat 64-bit pointer. Those name
# a W16-prefixed handler in win16user.c which converts and calls.
#
# The conversion is only a conversion because of a decision made in
# milestone 5: RECT and PAINTSTRUCT are declared here field for field as
# the SDK declares them, so they are byte-identical to what a 1993
# program allocates and the handler passes the pointer straight through.
# Had they been written with our own widths, every one of these would
# have needed a copy in and a copy out.

# ---- the ones that need nothing ------------------------------------
6   POSTQUITMESSAGE  i     void  PostQuitMessage
7   EXITWINDOWS      lw    bool  ExitWindows
18  SETCAPTURE       w     word  SetCapture
19  RELEASECAPTURE   -     void  ReleaseCapture
31  ISICONIC         w     bool  IsIconic
42  SHOWWINDOW       wi    bool  ShowWindow
59  SETACTIVEWINDOW  w     word  SetActiveWindow
66  GETDC            w     word  W16GetDC
68  RELEASEDC        ww    int   ReleaseDC
107 DEFWINDOWPROC    wwwl  long  DefWindowProc
110 POSTMESSAGE      wwwl  bool  PostMessage
134 SETWINDOWWORD    wiw   word  SetWindowWord
135 GETWINDOWLONG    wi    long  GetWindowLong
136 SETWINDOWLONG    wil   long  SetWindowLong
157 GETMENU          w     word  GetMenu

# ---- rectangles ----------------------------------------------------
#
# A RECT here is the SDK's: four 16-bit fields, eight bytes, the same
# bytes a Win16 program has. The handler converts the POINTER and
# nothing else.
32  GETWINDOWRECT    wp    bool  W16GetWindowRect
33  GETCLIENTRECT    wp    bool  W16GetClientRect
81  FILLRECT         wpw   int   W16FillRect
125 INVALIDATERECT   wpw   bool  W16InvalidateRect

# ---- painting ------------------------------------------------------
#
# PAINTSTRUCT is likewise byte-identical, and BeginPaint writes into the
# caller's copy of it - which is the whole point of the structure and
# the reason it is an out parameter rather than a return value.
39  BEGINPAINT       wp    word  W16BeginPaint
40  ENDPAINT         wp    bool  W16EndPaint

# ---- strings -------------------------------------------------------
37  SETWINDOWTEXT    wp    bool  W16SetWindowText
411 APPENDMENU       wwwp  bool  W16AppendMenu

# ---- messages ------------------------------------------------------
#
# MSG is the one structure that was NOT byte-identical and had to be
# made so: our compiler aligned lParam to a four-byte boundary, making
# the structure twenty bytes where Win16's is eighteen. See user.h.
108 GETMESSAGE       pwww  bool  W16GetMessage
113 TRANSLATEMESSAGE p     bool  W16TranslateMessage
114 DISPATCHMESSAGE  p     long  W16DispatchMessage

# ---- the two that are not marshalling at all -----------------------
#
# RegisterClass takes a structure containing a WINDOW PROCEDURE, and a
# Win16 window procedure is 16-bit code at a far address. Neither of
# these is a conversion: they are the point at which this kernel has to
# be able to CALL a 1993 program back, which nothing here had ever done
# outside a self-test. See win16user.c.
41  CREATEWINDOW     ppdiiiiwwwp word W16CreateWindow
57  REGISTERCLASS    p     word  W16RegisterClass

# ---- the rest of what already exists -------------------------------
#
# See the note at the end of spec/gdi.spec. These are the USER entry
# points the shipped set wants that this kernel already had, which
# CLOCK happens not to use - SendMessage, wanted by 22 of the 24
# applications, being the clearest case of why the first application's
# list was the wrong thing to stop at.
28  CLIENTTOSCREEN  wp    bool   W16ClientToScreen
29  SCREENTOCLIENT  wp    bool   W16ScreenToClient
30  WINDOWFROMPOINT d     word   W16WindowFromPoint
36  GETWINDOWTEXT   wpi   int    W16GetWindowText
45  BRINGWINDOWTOTOP w    bool   BringWindowToTop
47  ISWINDOW        w     bool   IsWindow
49  ISWINDOWVISIBLE w     bool   IsWindowVisible
53  DESTROYWINDOW   w     bool   DestroyWindow
56  MOVEWINDOW      wiiiib bool  MoveWindow
60  GETACTIVEWINDOW -     word   GetActiveWindow
62  SETSCROLLPOS    wiib  int    SetScrollPos
63  GETSCROLLPOS    wi    int    GetScrollPos
64  SETSCROLLRANGE  wiiib int    SetScrollRange
65  GETSCROLLRANGE  wipp  void   W16GetScrollRange
83  FRAMERECT       wpw   int    W16FrameRect
84  DRAWICON        wiiw  bool   DrawIcon
109 PEEKMESSAGE     pwwww bool   W16PeekMessage
111 SENDMESSAGE     wwwl  long   SendMessage
127 VALIDATERECT    wp    bool   W16ValidateRect
133 GETWINDOWWORD   wi    word   GetWindowWord
151 CREATEMENU      -     word   CreateMenu
152 DESTROYMENU     w     bool   DestroyMenu
158 SETMENU         ww    bool   SetMenu
236 GETCAPTURE      -     word   GetCapture
415 CREATEPOPUPMENU -     word   CreatePopupMenu

# ---- the startup path, milestone 16.2 --------------------------------
#
# Nine of the thirteen entry points EVERY ONE of the twenty-four shipped
# applications imports; the other four were already native and are
# above. Nothing runs without these, so they are not any one
# application's requirement - they are the floor.
5   INITAPP         w     bool   Win16InitApp
124 UPDATEWINDOW    w     void   UpdateWindow
173 LOADCURSOR      wp    word   W16LoadCursor
174 LOADICON        wp    word   W16LoadIcon
176 LOADSTRING      wwpi  int    W16LoadString

# ---- the last two winapp.exe was waiting for ------------------------
#
# DrawText is real, in shape.c. MessageBox is NOT: it logs and returns
# IDOK, because a modal dialog is 16.8 and the loader will not run a
# module with one unresolved import. See win16user.c for the argument
# either way; it is recorded as a deviation rather than a feature.
1   MESSAGEBOX      wppw  int    W16MessageBox
85  DRAWTEXT        wpipw int    W16DrawText

# ---- resources, milestone 16.4 ---------------------------------------
#
# Every one of these is the same lookup in the module's own resource
# table followed by a different parser. LoadString was answering zero
# until 16.4 because nothing had ever read one.
159 GETSUBMENU      wi    word   W16GetSubMenu
177 LOADACCELERATORS wp   word   W16LoadAccelerators
178 TRANSLATEACCELERATOR wwp int W16TranslateAccelerator
150 LOADMENU        wp    word   W16LoadMenu


# ---- the rest of CLOCK's list, milestone 16.6 ------------------------
#
# Ordinals from the vendor's import library, as everywhere else.
10  SETTIMER        wwwp  word   W16SetTimer
12  KILLTIMER       ww    bool   W16KillTimer
13  GETTICKCOUNT    -     dword  W16GetTickCount
22  SETFOCUS        w     word   SetFocus
34  ENABLEWINDOW    wb    bool   EnableWindow
69  SETCURSOR       w     word   W16SetCursor
71  SHOWCURSOR      b     int    W16ShowCursor
72  SETRECT         piiii bool   W16SetRect
77  OFFSETRECT      pii   bool   W16OffsetRect
78  INFLATERECT     pii   bool   W16InflateRect
154 CHECKMENUITEM   www   dword  W16CheckMenuItem
155 ENABLEMENUITEM  www   bool   W16EnableMenuItem
156 GETSYSTEMMENU   wb    word   GetSystemMenu
179 GETSYSTEMMETRICS i    word   W16GetSystemMetrics
180 GETSYSCOLOR     i     dword  W16GetSysColor
232 SETWINDOWPOS    wwiiiiw bool W16SetWindowPos
243 GETDIALOGBASEUNITS - dword   W16GetDialogBaseUnits
272 ISZOOMED        w     bool   IsZoomed
287 GETLASTACTIVEPOPUP w  word   W16GetLastActivePopup
430 LSTRCMP         pp    int    W16lstrcmp

# ---- the dialog manager, milestone 16.8 ------------------------------
#
# Twenty entry points and ONE piece of work, which is the shape this
# project keeps meeting: DialogBoxParam is a line here and a template
# parser, a window, a control per item and a message loop behind it.
# See "The cheapest first target, and why it is not the smallest
# number" - WINVER wants fourteen of these and no message loop at all.
#
# Ordinals from the vendor's import library, as everywhere else.
87  DIALOGBOX       wpwp    int    W16DialogBox
88  ENDDIALOG       wi      bool   W16EndDialog
89  CREATEDIALOG    wpwp    word   W16CreateDialog
90  ISDIALOGMESSAGE wp      bool   W16IsDialogMessage
91  GETDLGITEM      wi      word   W16GetDlgItem
92  SETDLGITEMTEXT  wip     void   W16SetDlgItemText
93  GETDLGITEMTEXT  wipi    int    W16GetDlgItemText
94  SETDLGITEMINT   wiwb    void   W16SetDlgItemInt
95  GETDLGITEMINT   wipb    word   W16GetDlgItemInt
96  CHECKRADIOBUTTON wiii   void   W16CheckRadioButton
97  CHECKDLGBUTTON  wiw     void   W16CheckDlgButton
98  ISDLGBUTTONCHECKED wi   word   W16IsDlgButtonChecked
101 SENDDLGITEMMESSAGE wiwwl long  W16SendDlgItemMessage
103 MAPDIALOGRECT   wp      void   W16MapDialogRect
227 GETNEXTDLGGROUPITEM wwb word   W16GetNextDlgGroupItem
228 GETNEXTDLGTABITEM   wwb word   W16GetNextDlgTabItem
239 DIALOGBOXPARAM  wpwpl   int    W16DialogBoxParam
241 CREATEDIALOGPARAM wpwpl word   W16CreateDialogParam
277 GETDLGCTRLID    w       int    W16GetDlgCtrlID
308 DEFDLGPROC      wwwl    long   W16DefDlgProc


# ---- the caret, and the focus it follows, milestone 16.9 -------------
#
# An edit control cannot work without a caret, and the caret cannot work
# without the focus being a different thing from the activation - which
# 16.8 separated. See caret.c: there is exactly ONE in the system, it is
# drawn by inverting rather than painting, and it blinks inside the
# message loop rather than beside it.
23  GETFOCUS        -     word   GetFocus
163 CREATECARET     wwii  void   W16CreateCaret
164 DESTROYCARET    -     void   W16DestroyCaret
165 SETCARETPOS     ii    void   W16SetCaretPos
166 HIDECARET       w     void   W16HideCaret
167 SHOWCARET       w     void   W16ShowCaret
168 SETCARETBLINKTIME w   void   W16SetCaretBlinkTime
169 GETCARETBLINKTIME -   word   W16GetCaretBlinkTime
183 GETCARETPOS     p     void   W16GetCaretPos


# ---- the rest of CALC's list, milestone 16.10 -------------------------
#
# The clipboard is a subsystem and the rest is a line each, which is the
# shape "the second application costs 44, not 97" predicted - arriving
# two applications late because the dialog manager was the expensive
# part. Ordinals from the vendor's import library, as everywhere else.
104 MESSAGEBEEP     w     void   W16MessageBeep
137 OPENCLIPBOARD   w     bool   W16OpenClipboard
138 CLOSECLIPBOARD  -     bool   W16CloseClipboard
139 EMPTYCLIPBOARD  -     bool   W16EmptyClipboard
140 GETCLIPBOARDOWNER -   word   W16GetClipboardOwner
141 SETCLIPBOARDDATA ww   word   W16SetClipboardData
142 GETCLIPBOARDDATA w    word   W16GetClipboardData
143 COUNTCLIPBOARDFORMATS - int  W16CountClipboardFormats
144 ENUMCLIPBOARDFORMATS w word   W16EnumClipboardFormats
145 REGISTERCLIPBOARDFORMAT p word W16RegisterClipboardFormat
146 GETCLIPBOARDFORMATNAME wpi int W16GetClipboardFormatName
171 WINHELP         wpwd  bool   W16WinHelp
193 ISCLIPBOARDFORMATAVAILABLE w bool W16IsClipboardFormatAvailable
431 ANSIUPPER       p     dword  W16AnsiUpper
432 ANSILOWER       p     dword  W16AnsiLower



# ---- the rest of the rectangle family, milestone 16.13 ----------------
#
# Chosen by measurement rather than by taste: asked of the twenty-four
# applications, PtInRect was missing from twelve of them, CopyRect from
# nine, IntersectRect and InvertRect from seven each. Contiguous
# ordinals because the SDK grouped them, which is why SetRect and
# OffsetRect were already here with gaps between.
73  SETRECTEMPTY     p     bool   W16SetRectEmpty
74  COPYRECT         pp    bool   W16CopyRect
75  ISRECTEMPTY      p     bool   W16IsRectEmpty
76  PTINRECT         pd    bool   W16PtInRect
79  INTERSECTRECT    ppp   bool   W16IntersectRect
80  UNIONRECT        ppp   bool   W16UnionRect
82  INVERTRECT       wp    int    W16InvertRect
244 EQUALRECT        pp    bool   W16EqualRect
466 DRAWFOCUSRECT    wp    int    W16DrawFocusRect

# ---- what a program asks about a window, milestone 16.13 --------------
#
# FindWindow is how a program asks whether it is already running, which
# is most of what it was ever used for; GetDesktopWindow answers zero
# because the desktop is not a window here - see window.c, where that is
# the truth rather than a placeholder.
15  GETCURRENTTIME   -     dword  W16GetCurrentTime
35  ISWINDOWENABLED  w     bool   IsWindowEnabled
38  GETWINDOWTEXTLENGTH w  int    GetWindowTextLength
46  GETPARENT        w     word   W16GetParent
50  FINDWINDOW       pp    word   W16FindWindow
286 GETDESKTOPWINDOW -     word   GetDesktopWindow
471 LSTRCMPI         pp    int    W16lstrcmpi

# THE ONE ENTRY POINT THAT IS NOT PASCAL. wsprintf is variadic, so the
# callee cannot know how many bytes to clean - it is cdecl, the caller
# cleans, and the arguments are pushed right to left. No arguments here
# generates the `retf` with no immediate that needs, and the handler
# reads the caller's stack itself. See win16user.c.
420 _WSPRINTF       -     regs   Win16wsprintf

# And its sibling, which IS PASCAL again - because the arguments have
# been gathered into a block by whoever called it, so there is a count
# after all. Five of the twenty-four want it, and they are the same five
# that build registry key paths with `%s\protocol\StdFileEditingerb\%d`:
# the call that formats the path and the call that looks it up were
# always going to arrive together.
421 WVSPRINTF       ppp   int    W16wvsprintf

# ---- the keyboard state, milestone 16.15 -------------------------------
#
# GetKeyState is wanted by thirteen of the twenty-four, which was more
# than any other entry point this kernel did not answer - and it is also
# what Shift+Tab had been waiting on since 16.8. It is NOT the same
# question as GetAsyncKeyState: see keyboard.c, where the two arrays and
# the reason they differ are the whole of the subsystem.
106 GETKEYSTATE      i     int    GetKeyState
222 GETKEYBOARDSTATE p     void   W16GetKeyboardState
223 SETKEYBOARDSTATE p     void   W16SetKeyboardState
249 GETASYNCKEYSTATE i     int    GetAsyncKeyState

# ---- and the rest of what the twenty-four asked for ------------------
61  SCROLLWINDOW     wiipp int    W16ScrollWindow
67  GETWINDOWDC      w     word   W16GetWindowDC
70  SETCURSORPOS     ii    int    W16SetCursorPos
102 ADJUSTWINDOWRECT pdb   bool   W16AdjustWindowRect
118 REGISTERWINDOWMESSAGE p word  W16RegisterWindowMessage
119 GETMESSAGEPOS    -     dword  W16GetMessagePos
175 LOADBITMAP       wp    word   W16LoadBitmap
190 GETUPDATERECT    wpb   bool   W16GetUpdateRect
413 DELETEMENU       www   bool   DeleteMenu
472 ANSINEXT         d     dword  W16AnsiNext
473 ANSIPREV         dd    dword  W16AnsiPrev

# ---- milestone 16.17 --------------------------------------------------

# The Windows 2.x call the other five were split out of - see
# win16user.c. PIFEDIT.EXE wants it and nothing else here does.
153 CHANGEMENU      wwpww word   W16ChangeMenu

# How many items a menu has. Five of the twenty-four want it, and
# it takes no pointer, so the spec line IS the implementation.
263 GETMENUITEMCOUNT w   int    GetMenuItemCount

# ---- milestone 16.18 --------------------------------------------------

# A tab is a POSITION rather than a width, which is the whole of what
# this does that TextOut cannot - see win16user.c for the three
# conventions each of which produces a plausible wrong answer.
196 TABBEDTEXTOUT   wiipiipi dword W16TabbedTextOut

# ---- milestone 16.19: hooks, and what Control Panel goes looking for ---
#
# The hook id is an int because WH_MSGFILTER is -1, and a word would
# make it 65535 - the sign question this file has met three times.
# Which hooks are actually implemented was measured off the call sites
# in the distribution rather than chosen; see hook.h.
#
121 SETWINDOWSHOOK      ip    dword W16SetWindowsHook
234 UNHOOKWINDOWSHOOK   ip    bool  W16UnhookWindowsHook
235 DEFHOOKPROC         iwlp  long  W16DefHookProc

# In front of an item rather than after the last one. Seven of the
# twenty-four want it, and ChangeMenu's MF_INSERT is this call.
410 INSERTMENU      wwwwp bool  W16InsertMenu

# There are no installable drivers here - this system's mouse, keyboard
# and sound card are its own code rather than NE modules - so the list
# a program walks is empty and zero is the true answer.
254 GETDRIVERMODULEHANDLE w   word  W16GetDriverModuleHandle
257 GETNEXTDRIVER   wl    word  W16GetNextDriver

# Where a window is AND whether it is an icon, which is why a program
# saving its position between runs needs this rather than GetWindowRect.
370 GETWINDOWPLACEMENT wp bool  W16GetWindowPlacement

# Thirty settings behind one call. The desktop's working area is the
# screen, because nothing here reserves any of it - and 3.11 had no
# taskbar either.
483 SYSTEMPARAMETERSINFO wwpw bool W16SystemParametersInfo

# ---- milestone 16.21: MDI, properties, and the list ---------------------
#
# MDI is three entry points and a window class, and the class is the
# part neither instrument can see - see mdi.h. DefFrameProc takes the
# client as its SECOND argument, which is the only way the frame's
# procedure can say which window is the workspace.
#
445 DEFFRAMEPROC    wwwwl long  DefFrameProc
447 DEFMDICHILDPROC wwwl  long  DefMDIChildProc
451 TRANSLATEMDISYSACCEL wp bool W16TranslateMDISysAccel

# Walking the window list, which five of the twenty-four want. The order
# among siblings is the Z ORDER; see window.c.
262 GETWINDOW       ww    word  GetWindow

# A program's own data, hung on somebody else's window by name. The name
# may be an atom, which is refused rather than dereferenced.
24  REMOVEPROP      wp    word  W16RemoveProp
25  GETPROP         wp    word  W16GetProp
26  SETPROP         wpw   bool  W16SetProp

# The common file dialog offered to the four applications that draw
# their own. DlgDirList MODIFIES the specification it is given, which is
# the whole of its output besides the list box.
99  DLGDIRSELECT    wpi   bool  W16DlgDirSelect
100 DLGDIRLIST      wpiiw int   W16DlgDirList

# ---- milestone 16.22 --------------------------------------------------
#
# The update area is one rectangle, so InvalidateRgn is the region's box
# - more than was asked for and never less. SetSysColors is answered and
# does nothing, because the scheme here is the measured one; the call
# returns void, so a refusal is exactly as visible as success.
#
126 INVALIDATERGN        wwb   void  W16InvalidateRgn
17  GETCURSORPOS         p     void  W16GetCursorPos
181 SETSYSCOLORS         ipp   void  W16SetSysColors
186 SWAPMOUSEBUTTON      b     bool  SwapMouseButton
403 UNREGISTERCLASS      pw    bool  W16UnregisterClass

# ---- what one window is to another, milestone 16.24 --------------------
#
# Chosen the way 16.13, 16.15 and 16.17 chose theirs: by asking the twenty-four
# what they still wanted. GetClassName and FlashWindow are wanted by four
# each, EnumWindows by two - and all four are what RECORDER.EXE and its
# companion library were waiting on.
48  ISCHILD            ww    bool  IsChild
54  ENUMWINDOWS        pl    bool  W16EnumWindows
55  ENUMCHILDWINDOWS   wpl   bool  W16EnumChildWindows
58  GETCLASSNAME       wpi   int   W16GetClassName
105 FLASHWINDOW        wb    bool  FlashWindow
21  GETDOUBLECLICKTIME -     word  GetDoubleClickTime
20  SETDOUBLECLICKTIME w     void  SetDoubleClickTime

# ---- what WINHELP was waiting on, milestone 16.25 ----------------------
#
# Twenty-six entry points between USER, KERNEL and GDI, and almost all
# of them small - which is what made WINHELP the right target: it is the
# thing every other application's Help menu calls, and it was the
# closest real application after MPLAYER.
437 ANSIUPPERBUFF      pw    word  W16AnsiUpperBuff
438 ANSILOWERBUFF      pw    word  W16AnsiLowerBuff
123 CALLMSGFILTER      pi    bool  W16CallMsgFilter
122 CALLWINDOWPROC     dwwwd long  W16CallWindowProc
452 CREATEWINDOWEX     dppdiiiiwwwp word W16CreateWindowEx
160 DRAWMENUBAR        w     bool  W16DrawMenuBar
225 ENUMTASKWINDOWS    wpl   bool  W16EnumTaskWindows
230 GETNEXTWINDOW      ww    word  W16GetNextWindow
229 GETTOPWINDOW       w     word  W16GetTopWindow
456 LOADICONHANDLER    wb    dword W16LoadIconHandler
266 SETMESSAGEQUEUE    i     bool  W16SetMessageQueue
267 SHOWSCROLLBAR      wib   bool  W16ShowScrollBar
# Acrobat Exchange 2.0 disables an arrow it has nothing to scroll by.
482 ENABLESCROLLBAR    wii   bool  EnableScrollBar
188 SETSYSMODALWINDOW  w     word  W16SetSysModalWindow
189 GETSYSMODALWINDOW  -     word  W16GetSysModalWindow

# A logical palette is USER's rather than GDI's, which reads like a
# filing mistake and is not: realizing one changed the SCREEN.
282 SELECTPALETTE      www   word  W16SelectPalette
283 REALIZEPALETTE     w     word  W16RealizePalette

# The class's own extra bytes, which are not the window's: every window
# of the class shares them. The index is in BYTES and an odd one is
# refused rather than rounded, which is 16.8's rule for the window words.
129 GETCLASSWORD       wi    word  W16GetClassWord
130 SETCLASSWORD       wiw   word  W16SetClassWord
131 GETCLASSLONG       wi    long  W16GetClassLong

# Asking a menu what it holds, and a popup where the program says.
250 GETMENUSTATE       www   word  GetMenuState
264 GETMENUITEMID      wi    word  GetMenuItemID
161 GETMENUSTRING      wwpiw int   W16GetMenuString
414 MODIFYMENU         wwwwp bool  W16ModifyMenu
416 TRACKPOPUPMENU     wwiiiwp bool W16TrackPopupMenu

# Grey text, which is what a disabled item looks like in 3.x - the
# embossed grey with a white shadow under it is 95. See win16user.c.
185 GRAYSTRING         wwddiiiii bool W16GrayString

# The GLOBAL atom table, which is USER's because a global atom outlives
# the task that made it and USER is what outlived a task. The local half
# is KERNEL's. See atom.c.
268 GLOBALADDATOM      p     word  W16GlobalAddAtom
269 GLOBALDELETEATOM   w     word  W16GlobalDeleteAtom
270 GLOBALFINDATOM     p     word  W16GlobalFindAtom
271 GLOBALGETATOMNAME  wpi   word  W16GlobalGetAtomName

# Two questions about a character, and there is one character set here:
# the system font covers printable ASCII, which is what OemToAnsi
# already said in 16.15.
433 ISCHARALPHA        w     bool  W16IsCharAlpha
434 ISCHARALPHANUMERIC w     bool  W16IsCharAlphaNumeric

# ---- the serial port -----------------------------------------------
#
# Milestone 16.26. SIXTEEN CONTIGUOUS ORDINALS, 200 to 215, which is
# itself a fact worth noticing: the COMM API went into USER as a unit
# rather than growing an entry at a time. EnableCommNotification is 245
# and arrived with 3.1.
#
# Six binaries in the whole 3.11 distribution import any of them, and
# they are two kinds of caller: CARDFILE, PRINTMAN and MAIN.CPL open a
# port, write, check the error word and close, because they are
# PRINTING; TERMINAL, RASSER and RASMXS read as well. Three of the
# seventeen - TransmitCommChar, UngetCommChar and BuildCommDCB - are
# imported by nothing at all and are here because they are cheap.
#
# **SETCOMMSTATE TAKES ONE ARGUMENT WHERE EVERY OTHER ENTRY TAKES THE
# DEVICE ID FIRST**, because the id is a field inside the DCB. A line
# written from the pattern rather than from the vendor's header would
# clean two bytes too many off the caller's stack.
200 OPENCOMM             pww   int   W16OpenComm
201 SETCOMMSTATE         p     int   W16SetCommState
202 GETCOMMSTATE         ip    int   W16GetCommState
203 GETCOMMERROR         ip    int   W16GetCommError
204 READCOMM             ipi   int   W16ReadComm
205 WRITECOMM            ipi   int   W16WriteComm
206 TRANSMITCOMMCHAR     iw    int   W16TransmitCommChar
207 CLOSECOMM            i     int   W16CloseComm
208 SETCOMMEVENTMASK     iw    dword W16SetCommEventMask
209 GETCOMMEVENTMASK     ii    word  W16GetCommEventMask
210 SETCOMMBREAK         i     int   W16SetCommBreak
211 CLEARCOMMBREAK       i     int   W16ClearCommBreak
212 UNGETCOMMCHAR        iw    int   W16UngetCommChar
213 BUILDCOMMDCB         pp    int   W16BuildCommDCB
214 ESCAPECOMMFUNCTION   ii    long  W16EscapeCommFunction
215 FLUSHCOMM            ii    int   W16FlushComm
245 ENABLECOMMNOTIFICATION iwii bool W16EnableCommNotification

# ---- the network, which is a non-goal -------------------------------
#
# WNetGetCaps is the single most-wanted entry point this kernel did not
# answer - four of the twenty-four import it - and it is one line,
# because what it is asked is "which network services does this machine
# have" and the true answer is none. A program calls it first precisely
# so it can grey its network menu, so the honest answer is the path all
# four of them already have.
#
# The other twenty-eight WNet calls are measured and deliberately left:
# they are WfW 3.11's redirector, shared drives and shared print
# queues, which the non-goal list has named since the first page.
513 WNETGETCAPS          w     word  W16WNetGetCaps

# ---- icons that are objects, milestone 16.27 -------------------------
#
# LoadIcon has been a spec line since 16.2 and answered nothing for a
# resource, because an HICON was an index into a two-entry table. It is
# an object now - see icon.c - so these two mean something.
368 COPYICON       ww  word  W16CopyIcon
457 DESTROYICON    w   bool  W16DestroyIcon

# ---- what Paintbrush asks USER, milestone 16.33 ---------------------
#
# ClipCursor confines the pointer, which a program doing a drag needs so
# that the drag cannot be lost off the edge of the window it belongs to.
# GetMessageExtraInfo answers zero and zero is true: it reports what a
# driver attached to the message just retrieved, and an 8042 keyboard
# and a PS/2 mouse attach nothing.
16  CLIPCURSOR          p     void   W16ClipCursor
309 GETCLIPCURSOR       p     void   W16GetClipCursor
288 GETMESSAGEEXTRAINFO -     long   W16GetMessageExtraInfo

# ---- milestone 16.36: the three USER singles WRITE.EXE was waiting on --
#
# The tail of "What a whole desktop wants", seen from the far end: two of
# these three are imported by WRITE and by nothing else in the 245
# binaries the distribution ships, and the third by WRITE and one driver.
#
# **HiliteMenuItem HIGHLIGHTS A BAR ITEM WITHOUT OPENING IT**, which is
# something a program does rather than something the system does - WRITE
# brackets one of its own operations with it. MF_UNHILITE is ZERO, so
# "off" is the absence of MF_HILITE rather than a flag; see menu.c.
162 HILITEMENUITEM   wwww  bool  HiliteMenuItem

# **InSendMessage ANSWERS ABOUT THE MESSAGE BEING HANDLED**, not about
# the queue: a program asks it before doing anything that must not happen
# inside somebody else's call. A COUNT rather than a flag, because a
# window procedure reached by SendMessage may send another - see msgq.c.
192 INSENDMESSAGE    -     bool  InSendMessage

# **ScrollDC IS ScrollWindow WITH THE RECTANGLES HONOURED**, and writing
# it is what let ScrollWindow stop refusing its own two - which it had
# done with a note since 16.15 saying they needed a second clipping
# rectangle. They needed this instead.
221 SCROLLDC         wiippwp bool W16ScrollDC

# **17.9: WHAT CLIPBOOK VIEWER AND ITS LIBRARIES ASKED FOR.** The viewer
# chain is CLIPBRD's own; ChildWindowFromPoint, SubtractRect and
# GetClassInfo are COMMCTRL.DLL's; GetWindowTask and SetParent are
# DDEML.DLL's. All ten were measured by running neimports.py over the
# real binary and the three libraries beside it, none chosen. See
# clipboard.c for the chain and window.c for SetParent.
147 SETCLIPBOARDVIEWER   w     word   W16SetClipboardViewer
148 GETCLIPBOARDVIEWER   -     word   W16GetClipboardViewer
149 CHANGECLIPBOARDCHAIN ww    bool   W16ChangeClipboardChain
371 SETWINDOWPLACEMENT   wp    bool   W16SetWindowPlacement
191 CHILDWINDOWFROMPOINT wd    word   W16ChildWindowFromPoint
373 SUBTRACTRECT         ppp   bool   W16SubtractRect
404 GETCLASSINFO         wpp   bool   W16GetClassInfo
224 GETWINDOWTASK        w     word   W16GetWindowTask
233 SETPARENT            ww    word   W16SetParent

# ---- what Office 4.2's setup asks USER -------------------------------
#
# MSSETUP.DLL and ACMSETUP.EXE between them, measured with neimports.py
# against the CD: the shape on the screen, the invalid area kept out of
# a DC, a menu item taken out, leaving Windows to run a DOS program -
# refused, there is no DOS - and three network calls, which answer
# WN_NOT_SUPPORTED on the terms WNetGetCaps already set.
247 GETCURSOR            -     word  W16GetCursor
238 EXCLUDEUPDATERGN     ww    int   W16ExcludeUpdateRgn
412 REMOVEMENU           www   bool  RemoveMenu
246 EXITWINDOWSEXEC      pp    bool  W16ExitWindowsExec
512 WNETGETCONNECTION    ppp   word  W16WNetGetConnection
517 WNETADDCONNECTION    ppp   word  W16WNetAddConnection
518 WNETCANCELCONNECTION pb    word  W16WNetCancelConnection

# ---- the 3.1 hook forms, for Office 4.2's ODBCINST.DLL ---------------
# Over the same chains as SetWindowsHook; the HHOOK is the procedure.
291 SETWINDOWSHOOKEX     ipww  dword W16SetWindowsHookEx
292 UNHOOKWINDOWSHOOKEX  d     bool  W16UnhookWindowsHookEx
293 CALLNEXTHOOKEX       diwl  long  W16CallNextHookEx

# ---- for Office 4.2 -------------------------------------------------
112 WAITMESSAGE            -     void   W16WaitMessage
334 GETQUEUESTATUS         w     dword  W16GetQueueStatus
284 GETFREESYSTEMRESOURCES w     word   W16GetFreeSystemResources
115 REPLYMESSAGE           l     void   W16ReplyMessage
248 GETOPENCLIPBOARDWINDOW -     word   GetOpenClipboardWindow
259 BEGINDEFERWINDOWPOS    i         word   W16BeginDeferWindowPos
260 DEFERWINDOWPOS         wwwiiiiw  word   W16DeferWindowPos
261 ENDDEFERWINDOWPOS      w         bool   W16EndDeferWindowPos
170 ARRANGEICONICWINDOWS   w         word   W16ArrangeIconicWindows
258 MAPWINDOWPOINTS        wwpw      void   W16MapWindowPoints
237 GETUPDATERGN           wwb       int    W16GetUpdateRgn
290 REDRAWWINDOW           wpww      bool   W16RedrawWindow
44  OPENICON               w         bool   W16OpenIcon
335 GETINPUTSTATE          -         bool   W16GetInputState
435 ISCHARUPPER            w         bool   W16IsCharUpper
436 ISCHARLOWER            w         bool   W16IsCharLower
265 SHOWOWNEDPOPUPS        wb        void   W16ShowOwnedPopups
120 GETMESSAGETIME         -         long   W16GetMessageTime
458 DESTROYCURSOR          w         bool   W16DestroyCursor
417 GETMENUCHECKMARKDIMENSIONS -     dword  W16GetMenuCheckMarkDimensions
418 SETMENUITEMBITMAPS     wwwww     bool   W16SetMenuItemBitmaps
525 WNETCONNECTDIALOG      ww        word   W16WNetConnectDialog
527 WNETCONNECTIONDIALOG   ww        word   W16WNetConnectionDialog
319 SCROLLWINDOWEX         wiippwpw  int    W16ScrollWindowEx

# ---- for Excel 5 ----------------------------------------------------
240 DIALOGBOXINDIRECTPARAM wwwpl   int    W16DialogBoxIndirectParam
218 DIALOGBOXINDIRECT      wwwp    int    W16DialogBoxIndirect
242 CREATEDIALOGINDIRECTPARAM wpwpl word  W16CreateDialogIndirectParam
219 CREATEDIALOGINDIRECT   wpwp    word   W16CreateDialogIndirect
128 VALIDATERGN            ww      void   W16ValidateRgn

# ---- for PowerPoint 4 -----------------------------------------------
358 ISMENU                 w       bool   IsMenu
407 CREATEICON             wiiwwpp word   W16CreateIcon

# ---- for PowerPoint's Cue Cards (CCAPI200.DLL) ----------------------
43  CLOSEWINDOW            w       void   W16CloseWindow

# ---- for Excel's tutorial player, EXCELCBT.CBT ----------------------
116 POSTAPPMESSAGE         wwwd    bool   W16PostAppMessage

# ---- the real File Manager, run as an instrument ---------------------
# WINFILE.EXE's own imports, measured with neimports.py. Every network
# call is a refusal on WNetGetCaps's terms; no installable driver opens;
# DragObject is a drop that landed nowhere.
499 WNETERRORTEXT          wpw       bool   W16WNetErrorText
515 WNETBROWSEDIALOG       wwp       word   W16WNetBrowseDialog
523 WNETRESTORECONNECTION  wp        word   W16WNetRestoreConnection
526 WNETDISCONNECTDIALOG   ww        word   W16WNetDisconnectDialog
529 WNETPROPERTYDIALOG     wwwpw     word   W16WNetPropertyDialog
530 WNETGETDIRECTORYTYPE   pp        word   W16WNetGetDirectoryType
531 WNETDIRECTORYNOTIFY    wpw       word   W16WNetDirectoryNotify
532 WNETGETPROPERTYTEXT    wwppww    word   W16WNetGetPropertyText
252 OPENDRIVER             ppl       word   W16OpenDriver
253 CLOSEDRIVER            wll       long   W16CloseDriver
464 DRAGOBJECT             wwwdw     dword  W16DragObject

# ---- the real Print Manager, run as an instrument --------------------
# PRINTMAN.EXE's network queue calls, from the 3.1 network driver
# interface; argument sizes checked against its own call sites. Every one
# is a refusal on WNetGetCaps's terms.
501 WNETOPENJOB            ppwp      word   W16WNetOpenJob
502 WNETCLOSEJOB           wpp       word   W16WNetCloseJob
504 WNETHOLDJOB            pw        word   W16WNetHoldJob
505 WNETRELEASEJOB         pw        word   W16WNetReleaseJob
506 WNETCANCELJOB          pw        word   W16WNetCancelJob
508 WNETWATCHQUEUE         wppw      word   W16WNetWatchQueue
509 WNETUNWATCHQUEUE       p         word   W16WNetUnwatchQueue
510 WNETLOCKQUEUEDATA      ppp       word   W16WNetLockQueueData
511 WNETUNLOCKQUEUEDATA    p         word   W16WNetUnlockQueueData
516 WNETGETUSER            pp        word   W16WNetGetUser
519 WNETGETERROR           p         word   W16WNetGetError
520 WNETGETERRORTEXT       wpp       word   W16WNetGetErrorText

# ---- the Visual Basic 3 runtime, December 2026 ----------------------
187 ENDMENU                -         void   W16EndMenu
197 GETTABBEDTEXTEXTENT    wpiip     dword  W16GetTabbedTextExtent
