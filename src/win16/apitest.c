/*
 * apitest.c - the acceptance check for milestone 16.1.
 *
 * Exposing an entry point and that entry point WORKING are different
 * claims, and only the first one is easy to see: the loader reports a
 * module as fully resolved the moment every import has an address to
 * write, whether or not the thing at that address does what its name
 * says. So this module calls them.
 *
 * Built by Open Watcom against the REAL names and REAL ordinals - USER.66
 * is GetDC because Windows said so - so nothing about what it imports is
 * this project's choice. It has no C runtime, for the same reason
 * hello.c has none.
 *
 * It returns one number that can only come out right if every step
 * worked, which is the idiom every check in this project uses: a test
 * that reports which parts passed can be satisfied by a subset, and a
 * test that returns an arithmetic result cannot.
 *
 * THE THREE THINGS IT IS ACTUALLY FOR, in increasing order of how likely
 * each was to be wrong:
 *
 *  1. The argument path. Handles, coordinates, colours and longs, in
 *     PASCAL order, with the callee cleaning the stack.
 *  2. SIGN EXTENSION. A Win16 int is two bytes and ours is four, so a
 *     negative coordinate has to be widened rather than zero-filled.
 *     Reading -3 as 65533 is not a crash and not a refusal; it is a line
 *     drawn somewhere else. MoveTo returns the PREVIOUS position, so
 *     asking for a negative one and reading it back is the whole check.
 *  3. THE OTHER DIRECTION. A window procedure here is 16-bit code, and
 *     CreateWindow reaches it before it returns. If the callback is
 *     wrong there is no result at all rather than a wrong one.
 */

typedef unsigned short WORD;
typedef unsigned long  DWORD;
typedef long           LONG;

#define NULL16 ((void __far *)0)

/* ---- GDI, by the ordinals in spec/gdi.spec -------------------------- */

extern DWORD __far __pascal SETBKCOLOR(WORD hdc, DWORD c);
extern DWORD __far __pascal MOVETO(WORD hdc, int x, int y);
extern WORD  __far __pascal GETSTOCKOBJECT(int index);
extern WORD  __far __pascal CREATESOLIDBRUSH(DWORD c);
extern int   __far __pascal DELETEOBJECT(WORD obj);
extern WORD  __far __pascal SELECTOBJECT(WORD hdc, WORD obj);
extern DWORD __far __pascal GETTEXTEXTENT(WORD hdc, const char __far *s,
                                          int n);
extern int   __far __pascal TEXTOUT(WORD hdc, int x, int y,
                                    const char __far *s, int n);

/* ---- USER ----------------------------------------------------------- */

extern WORD  __far __pascal GETDC(WORD hwnd);
extern int   __far __pascal RELEASEDC(WORD hwnd, WORD hdc);
extern int   __far __pascal ISWINDOW(WORD hwnd);
extern WORD  __far __pascal CREATEMENU(void);
extern int   __far __pascal DESTROYMENU(WORD hmenu);
extern int   __far __pascal GETCLIENTRECT(WORD hwnd, void __far *rc);
extern WORD  __far __pascal REGISTERCLASS(const void __far *wc);
extern int   __far __pascal GETFILETITLE(const char __far *path,
                                        char __far *out, WORD max);
extern DWORD __far __pascal COMMDLGEXTENDEDERROR(void);
extern void  __far __pascal DRAGACCEPTFILES(WORD hwnd, int accept);
extern WORD  __far __pascal CHANGEMENU(WORD menu, WORD idChange,
                                       const char __far *text,
                                       WORD idNew, WORD flags);
extern WORD  __far __pascal CREATEIC(const char __far *driver,
                                     const char __far *device,
                                     const char __far *output,
                                     const void __far *init);
extern int   __far __pascal GETMENUITEMCOUNT(WORD menu);
extern WORD  __far __pascal GETMENU(WORD hwnd);
extern int   __far __pascal GETDEVICECAPS(WORD hdc, int index);
extern int   __far __pascal SETMAPMODE(WORD hdc, int mode);
extern int   __far __pascal GETMAPMODE(WORD hdc);
extern DWORD __far __pascal SETWINDOWORG(WORD hdc, int x, int y);
extern DWORD __far __pascal SETWINDOWEXT(WORD hdc, int x, int y);
extern DWORD __far __pascal SETVIEWPORTEXT(WORD hdc, int x, int y);
extern DWORD __far __pascal GETWINDOWEXT(WORD hdc);
extern DWORD __far __pascal GETVIEWPORTEXT(WORD hdc);
extern int   __far __pascal LPTODP(WORD hdc, short __far *pts, int n);
extern int   __far __pascal DPTOLP(WORD hdc, short __far *pts, int n);
extern int   __far __pascal MULDIV(int a, int b, int c);
extern int   __far __pascal SAVEDC(WORD hdc);
extern int   __far __pascal RESTOREDC(WORD hdc, int saved);
extern DWORD __far __pascal SETWINDOWSHOOK(int id, void __far *proc);
extern int   __far __pascal UNHOOKWINDOWSHOOK(int id, void __far *proc);

/* Milestone 16.40: the three hooks that are about INPUT, which is why
   this pass is the only one in the module that needs PeekMessage. */
typedef struct {
    WORD hwnd, message, wParam;
    LONG lParam;
    DWORD time;
    WORD ptx, pty;
} MSG16;
extern int   __far __pascal PEEKMESSAGE(MSG16 __far *m, WORD hwnd,
                                        WORD first, WORD last, WORD flags);
extern void  __far __pascal POSTQUITMESSAGE(int code);
extern void  __far __pascal GETCURSORPOS(void __far *pt);
extern LONG  __far __pascal DEFHOOKPROC(int code, WORD wp, LONG lp,
                                        DWORD __far *next);
extern WORD  __far __pascal LOADLIBRARY(const char __far *name);
extern void  __far __pascal FREELIBRARY(WORD lib);
extern WORD  __far __pascal GETMODULEHANDLE(const char __far *name);
extern WORD  __far __pascal GETWINDOWSDIRECTORY(char __far *buf, WORD max);
extern WORD  __far __pascal SETERRORMODE(WORD mode);
extern int   __far __pascal SETWINDOWTEXT(WORD hwnd, const char __far *s);

/* Milestone 16.21: properties, the window list, and the directory listing
   USER did for the applications that draw their own File Open dialog. */
extern int   __far __pascal SETPROP(WORD hwnd, const char __far *name,
                                    WORD value);
extern WORD  __far __pascal GETPROP(WORD hwnd, const char __far *name);
extern WORD  __far __pascal REMOVEPROP(WORD hwnd, const char __far *name);
extern WORD  __far __pascal GETWINDOW(WORD hwnd, WORD cmd);
extern int   __far __pascal DLGDIRLIST(WORD dlg, char __far *spec,
                                       int idlist, int idpath, WORD ftype);
extern int   __far __pascal DLGDIRSELECT(WORD dlg, char __far *out,
                                         int idlist);
extern int   __far __pascal GETTEMPFILENAME(WORD drive,
                                            const char __far *prefix,
                                            WORD unique, char __far *buf);
/* **THE SDK NUMBERS THIS FROM ZERO**: 0 is A:, 1 is B:, 2 is C:, which
   is where INT 21h's own convention differs by one and keeps zero for
   the current drive. Zero BACK means there is no such drive, which is
   the census pass 33 takes. */
extern WORD  __far __pascal GETDRIVETYPE(WORD drive);
extern int   __far __pascal GETWINDOWTEXT(WORD hwnd, char __far *buf,
                                          int max);
extern int   __far __pascal INSERTMENU(WORD menu, WORD before, WORD flags,
                                       WORD id, const char __far *text);
extern int   __far __pascal APPENDMENU(WORD menu, WORD flags, WORD id,
                                       const char __far *text);
extern int   __far __pascal DELETEMENU(WORD menu, WORD item, WORD flags);
extern DWORD __far __pascal GETPROCADDRESS(WORD module,
                                           const char __far *name);
extern LONG  __far __pascal DEFDLGPROC(WORD dlg, WORD msg, WORD wp,
                                       LONG lp);
extern WORD  __far __pascal CREATEWINDOW(
        const char __far *cls, const char __far *name, DWORD style,
        int x, int y, int w, int h,
        WORD parent, WORD menu, WORD inst, void __far *param);
extern LONG  __far __pascal SENDMESSAGE(WORD hwnd, WORD msg, WORD wp,
                                        LONG lp);
extern LONG  __far __pascal DEFWINDOWPROC(WORD hwnd, WORD msg, WORD wp,
                                          LONG lp);
extern int   __far __pascal DESTROYWINDOW(WORD hwnd);

/* ---- KERNEL, the local heap ----------------------------------------- */

extern WORD  __far __pascal LOCALALLOC(WORD flags, WORD bytes);
extern WORD  __far __pascal LOCALFREE(WORD handle);
extern WORD  __far __pascal LOCALSIZE(WORD handle);
extern WORD  __far __pascal LOCALLOCK(WORD handle);
extern WORD  __far __pascal LOCALREALLOC(WORD handle, WORD bytes,
                                         WORD flags);
extern WORD  __far __pascal LOCALHANDLE(WORD ptr);
extern WORD  __far __pascal LOCALHANDLEDELTA(WORD count);

/* ---- resources, milestone 16.4 -------------------------------------- */

extern int   __far __pascal LOADSTRING(WORD inst, WORD id,
                                       char __far *buf, int max);
extern WORD  __far __pascal LOADMENU(WORD inst, const char __far *name);
extern WORD  __far __pascal GETSUBMENU(WORD menu, int pos);
extern WORD  __far __pascal LOADACCELERATORS(WORD inst,
                                             const char __far *name);

/* ---- the dialog manager, milestone 16.8 ----------------------------- */

extern int   __far __pascal DIALOGBOXPARAM(WORD inst,
                                           const char __far *tmpl,
                                           WORD owner, void __far *proc,
                                           LONG param);
extern int   __far __pascal ENDDIALOG(WORD dlg, int result);
extern WORD  __far __pascal GETDLGITEM(WORD dlg, int id);
extern int   __far __pascal GETDLGCTRLID(WORD ctl);
extern void  __far __pascal SETDLGITEMTEXT(WORD dlg, int id,
                                           const char __far *s);
extern int   __far __pascal GETDLGITEMTEXT(WORD dlg, int id,
                                           char __far *buf, int max);
extern void  __far __pascal SETDLGITEMINT(WORD dlg, int id, WORD v,
                                          int sign);
extern WORD  __far __pascal GETDLGITEMINT(WORD dlg, int id,
                                          int __far *ok, int sign);
extern LONG  __far __pascal SENDDLGITEMMESSAGE(WORD dlg, int id,
                                              WORD msg, WORD wp, LONG lp);
extern void  __far __pascal CHECKDLGBUTTON(WORD dlg, int id, WORD check);
extern WORD  __far __pascal ISDLGBUTTONCHECKED(WORD dlg, int id);


/* ---- the serial port, milestone 16.26 ----------------------------- */
extern int  __far __pascal OPENCOMM(const char __far *name,
                                    WORD inq, WORD outq);
extern int  __far __pascal CLOSECOMM(int id);
extern int  __far __pascal GETCOMMSTATE(int id, void __far *dcb);
extern int  __far __pascal SETCOMMSTATE(const void __far *dcb);
extern int  __far __pascal GETCOMMERROR(int id, void __far *stat);
extern int  __far __pascal FLUSHCOMM(int id, int queue);
extern int  __far __pascal SETCOMMBREAK(int id);
extern int  __far __pascal CLEARCOMMBREAK(int id);
extern int  __far __pascal BUILDCOMMDCB(const char __far *def,
                                        void __far *dcb);
extern LONG __far __pascal ESCAPECOMMFUNCTION(int id, int fn);

extern void __far * __far __pascal MAKEPROCINSTANCE(void __far *proc,
                                                    WORD inst);

/* ---- the rest of CALC's list, milestone 16.10 ----------------------- */

extern int   __far __pascal GETTEXTMETRICS(WORD hdc, void __far *tm);
extern DWORD __far __pascal GETDIALOGBASEUNITS(void);
extern DWORD __far __pascal ANSIUPPER(DWORD ref);
extern int   __far __pascal OPENCLIPBOARD(WORD hwnd);
extern int   __far __pascal CLOSECLIPBOARD(void);
extern int   __far __pascal EMPTYCLIPBOARD(void);
extern WORD  __far __pascal SETCLIPBOARDDATA(WORD fmt, WORD data);
extern WORD  __far __pascal GETCLIPBOARDDATA(WORD fmt);
extern int   __far __pascal ISCLIPBOARDFORMATAVAILABLE(WORD fmt);
extern WORD  __far __pascal REGISTERCLIPBOARDFORMAT(const char __far *n);
extern void  __far __pascal MESSAGEBEEP(WORD type);

/*
 * TEXTMETRIC, thirty-one bytes packed, which is what the vendor's own
 * header comes to. Declared here rather than included because this
 * module has no C runtime and no windows.h - the same reason the window
 * class is written out above.
 */
#pragma pack(1)
struct textmetric16 {
    short tmHeight;
    short tmAscent;
    short tmDescent;
    short tmInternalLeading;
    short tmExternalLeading;
    short tmAveCharWidth;
    short tmMaxCharWidth;
    short tmWeight;
    char  tmItalic, tmUnderlined, tmStruckOut;
    char  tmFirstChar, tmLastChar, tmDefaultChar, tmBreakChar;
    char  tmPitchAndFamily, tmCharSet;
    short tmOverhang;
    short tmDigitizedAspectX;
    short tmDigitizedAspectY;
};
#pragma pack()

extern WORD  __far __pascal CREATEPEN(int style, int width, DWORD colour);
extern int   __far __pascal ROUNDRECT(WORD hdc, int l, int t, int r, int b,
                                      int ew, int eh);
extern DWORD __far __pascal GETPIXEL(WORD hdc, int x, int y);

/*
 * USER's own bitmaps, milestone 16.50. A NULL instance is what asks for
 * one, and the id is a number in 32734..32767 - which is why this is
 * the one LoadBitmap call site in the module that passes no module
 * handle at all.
 */
extern WORD __far __pascal LOADBITMAP(WORD inst, DWORD name);
extern int  __far __pascal GETOBJECT(WORD obj, int n, void __far *buf);

/*
 * **FOURTEEN BYTES, AND THE OFFSETS ARE THE POINT**: on the kernel's
 * side of the boundary there is one declaration of a BITMAP and here
 * there is another, which is 16.26's DCB argument for the sixth time.
 * Two sixteen-bit fields, a third, a byte, a byte, and a far pointer -
 * a shape a compiler is free to pad differently from what anybody
 * remembers.
 */
typedef struct {
    short  bmType;
    short  bmWidth;
    short  bmHeight;
    short  bmWidthBytes;
    char   bmPlanes;
    char   bmBitsPixel;
    void __far *bmBits;
} BITMAP16;
extern int   __far __pascal PATBLT(WORD hdc, int x, int y,
                                   int cx, int cy, DWORD rop);

/* ---- the rectangle family, milestone 16.13 ------------------------- */

struct rect16 { short left, top, right, bottom; };

/*
 * LOGFONT, fifty bytes packed, declared here for the reason TEXTMETRIC
 * above is: this module has no C runtime and no windows.h. **And that
 * is the point of checking it from here** - on the kernel's side of the
 * boundary there is one declaration of this structure and here there is
 * another, so four shorts, eight bytes and a thirty-two byte array
 * landing where both sides expect is a fact rather than an assumption.
 */
#pragma pack(1)
struct logfont16 {
    short lfHeight, lfWidth, lfEscapement, lfOrientation, lfWeight;
    char  lfItalic, lfUnderline, lfStrikeOut, lfCharSet;
    char  lfOutPrecision, lfClipPrecision, lfQuality, lfPitchAndFamily;
    char  lfFaceName[32];
};
#pragma pack()

/* ---- regions, milestone 16.22 -------------------------------------- */

struct point16 { short x, y; };

#define RGN_AND16       1
#define RGN_OR16        2
#define RGN_XOR16       3
#define RGN_DIFF16      4

#define RGN_ERROR16     0
#define NULLREGION16    1
#define SIMPLEREGION16  2
#define COMPLEXREGION16 3

#define ALTERNATE16     1
#define WINDING16       2

extern WORD __far __pascal CREATERECTRGN(int l, int t, int r, int b);
extern WORD __far __pascal CREATEPOLYGONRGN(const struct point16 __far *pts,
                                            int n, int mode);
extern int  __far __pascal SETRECTRGN(WORD h, int l, int t, int r, int b);
extern int  __far __pascal COMBINERGN(WORD dst, WORD a, WORD b, int op);
extern int  __far __pascal OFFSETRGN(WORD h, int dx, int dy);
extern int  __far __pascal PTINREGION(WORD h, int x, int y);
extern int  __far __pascal RECTINREGION(WORD h,
                                        const struct rect16 __far *rc);
extern int  __far __pascal EQUALRGN(WORD a, WORD b);
extern int  __far __pascal GETRGNBOX(WORD h, struct rect16 __far *out);
extern int  __far __pascal SELECTCLIPRGN(WORD hdc, WORD h);

/*
 * The registration database, milestone 16.23. An HKEY is a DWORD and
 * there is one root, one value type and no value names - see
 * registry.h, where what 3.1 actually kept in here is written down.
 */
#define HKEY_CLASSES_ROOT16     1L
#define REG_SZ16                1
#define ERROR_SUCCESS16         0L

extern long __far __pascal REGOPENKEY(long key, const char __far *sub,
                                      long __far *out);
extern long __far __pascal REGCREATEKEY(long key, const char __far *sub,
                                        long __far *out);
extern long __far __pascal REGCLOSEKEY(long key);
extern long __far __pascal REGDELETEKEY(long key, const char __far *sub);
extern long __far __pascal REGSETVALUE(long key, const char __far *sub,
                                       long type, const char __far *val,
                                       long cb);
extern long __far __pascal REGQUERYVALUE(long key, const char __far *sub,
                                         char __far *out, long __far *cb);
extern long __far __pascal REGENUMKEY(long key, long index,
                                      char __far *out, long cb);

extern int  __far __cdecl  WSPRINTF(char __far *out,
                                   const char __far *fmt, ...);
extern int  __far __pascal WVSPRINTF(char __far *out, const char __far *fmt,
                                     const void __far *args);
extern long __far __pascal GETTEXTCOLOR(WORD hdc);
extern long __far __pascal SETTEXTCOLOR(WORD hdc, long c);

/*
 * Milestone 16.24: a companion library of our own, imported STATICALLY -
 * so the loader has to have found the file, loaded it, run its entry
 * point and resolved these four ordinals against its entry table before
 * this module can start at all.
 */
extern int  __far __pascal ISCHILD(WORD parent, WORD child);
extern int  __far __pascal GETCLASSNAME(WORD hwnd, char __far *buf, int max);
extern int  __far __pascal FLASHWINDOW(WORD hwnd, int invert);
extern WORD __far __pascal GETDOUBLECLICKTIME(void);

/*
 * Subclassing, which is what `GWL_WNDPROC` is for: a program reads the
 * window procedure, puts its own in, and calls the one it saved. For one
 * of THIS kernel's classes what it reads back is a marker, because a
 * 64-bit function pointer does not fit in a LONG - and what
 * CallWindowProc has to do with that marker is reach the CLASS's own
 * procedure. See 16.49.
 */
extern long __far __pascal GETWINDOWLONG(WORD hwnd, int index);
extern long __far __pascal CALLWINDOWPROC(long proc, WORD hwnd, WORD msg,
                                          WORD wp, long lp);
#define WM_GETTEXTLENGTH 0x000E

/*
 * SystemParametersInfo, which 16.48 made a second door onto numbers the
 * kernel already has. `lpvParam` is a far pointer to whatever the index
 * names - a word, a RECT or a LOGFONT - so it is declared void here and
 * the caller is what knows.
 */
extern int  __far __pascal SYSTEMPARAMETERSINFO(WORD action, WORD param,
                                                void __far *lpv, WORD ini);
extern int  __far __pascal GETTEXTFACE(WORD hdc, int count,
                                       char __far *out);
extern void __far __pascal SETDOUBLECLICKTIME(WORD ms);
extern int  __far __pascal APIDLLADD(int a, int b);
extern WORD __far __pascal APIDLLCOUNT(void);
extern WORD __far __pascal APIDLLINST(void);
extern WORD __far __pascal APIDLLHEAP(void);
extern WORD __far __pascal APIDLLMAGIC(void);

/*
 * MSG, eighteen bytes packed, declared here for the same reason
 * TEXTMETRIC is: there is no windows.h in a module with no C runtime.
 * A message filter is handed a far pointer to one of these, and reading
 * it is the whole check - see ApiTestFilter.
 */
#pragma pack(1)
struct msg16 {
    WORD  hwnd;
    WORD  message;
    WORD  wParam;
    LONG  lParam;
    DWORD time;
    short ptx, pty;
};
#pragma pack()

extern int  __far __pascal SETRECT(struct rect16 __far *r,
                                   int l, int t, int rr, int b);
extern int  __far __pascal SETRECTEMPTY(struct rect16 __far *r);
extern int  __far __pascal COPYRECT(struct rect16 __far *d,
                                    const struct rect16 __far *s);
extern int  __far __pascal ISRECTEMPTY(const struct rect16 __far *r);
extern int  __far __pascal PTINRECT(const struct rect16 __far *r, DWORD pt);
extern int  __far __pascal INTERSECTRECT(struct rect16 __far *d,
                                         const struct rect16 __far *a,
                                         const struct rect16 __far *b);
extern int  __far __pascal UNIONRECT(struct rect16 __far *d,
                                     const struct rect16 __far *a,
                                     const struct rect16 __far *b);
extern int  __far __pascal EQUALRECT(const struct rect16 __far *a,
                                     const struct rect16 __far *b);
extern int  __far __pascal LSTRCMPI(const char __far *a, const char __far *b);
extern WORD __far __pascal GETPARENT(WORD hwnd);
extern int  __far __pascal GETWINDOWTEXTLENGTH(WORD hwnd);
extern WORD __far __pascal GETDESKTOPWINDOW(void);
extern int  __far __pascal ISWINDOWENABLED(WORD hwnd);
extern WORD __far __pascal FINDWINDOW(const char __far *cls,
                                      const char __far *title);

#define PT16(x, y) (((DWORD)(WORD)(y) << 16) | (DWORD)(WORD)(x))

/* ---- the DIB reader, milestone 16.14 ------------------------------- */

extern WORD __far __pascal CREATEDIBITMAP(WORD hdc, const void __far *bmih,
                                          DWORD init, const void __far *bits,
                                          const void __far *bmi, WORD usage);
extern int  __far __pascal SETDIBITSTODEVICE(WORD hdc, int x, int y,
                                             WORD cx, WORD cy, int sx, int sy,
                                             WORD start, WORD scans,
                                             const void __far *bits,
                                             const void __far *bmi, WORD usage);
extern WORD __far __pascal CREATECOMPATIBLEDC(WORD hdc);
extern int  __far __pascal DELETEDC(WORD hdc);

#define CBM_INIT        0x04L
#define DIB_RGB_COLORS  0
#define DIB_PAL_COLORS  1

#include "dibart_gen.h"

#define CF_TEXT 1

/* ---- icons that are objects, milestone 16.27 ------------------------
 *
 * **LoadIcon's SECOND ARGUMENT IS A DWORD AND NOT A POINTER**, because
 * it is either: a far pointer to a name, or a small integer with a zero
 * selector, which is what MAKEINTRESOURCE builds. Declaring it as a
 * pointer would make `IDI_APPLICATION` a cast at every call site and
 * hide the fact that the two forms share one slot.
 */
extern WORD __far __pascal LOADICON(WORD inst, DWORD name);
extern int  __far __pascal DRAWICON(WORD hdc, int x, int y, WORD icon);
extern WORD __far __pascal COPYICON(WORD inst, WORD icon);
extern int  __far __pascal DESTROYICON(WORD icon);

/*
 * The cursor half, milestone 16.34. `LoadCursor` is the same call one
 * resource type along and has been a spec line since 16.2; what it
 * could not do until now is read one out of the module, which is the
 * only thing PBRUSH.EXE ever asks it for.
 */
extern WORD __far __pascal LOADCURSOR(WORD inst, DWORD name);
extern WORD __far __pascal SETCURSOR(WORD cursor);
extern int  __far __pascal SHOWCURSOR(int show);
extern WORD __far __pascal GETCLASSWORD(WORD hwnd, int index);
extern WORD __far __pascal GETWINDOWWORD(WORD hwnd, int index);
extern int  __far __pascal FILLRECT(WORD hdc, const struct rect16 __far *r,
                                    WORD brush);

#define GWW_HINSTANCE (-6)

/* ---- the waveform output device, milestone 16.28 --------------------
 *
 * **WHAT THIS PASS IS FOR IS THE STRUCTURES**, which is the DCB
 * argument from 16.26 one module along: wave.c has a check of its own
 * and it can prove everything about the device - the conversion, the
 * drain, the split between the timer and the message loop - and what it
 * cannot prove is that a 1993 program's WAVEHDR is the same thirty-two
 * bytes as the kernel's, because on that side of the boundary there is
 * only one declaration.
 *
 * So they are written out here field for field rather than taken from
 * the header the kernel's were measured against, for the reason this
 * file declares everything it uses: what is being checked is the
 * LAYOUT, and one declaration cannot disagree with itself.
 */

#pragma pack(push, 1)
typedef struct {
    DWORD lpData;
    DWORD dwBufferLength;
    DWORD dwBytesRecorded;
    DWORD dwUser;
    DWORD dwFlags;
    DWORD dwLoops;
    DWORD lpNext;
    DWORD reserved;
} TWAVEHDR;

typedef struct {
    WORD  wFormatTag;
    WORD  nChannels;
    DWORD nSamplesPerSec;
    DWORD nAvgBytesPerSec;
    WORD  nBlockAlign;
} TWAVEFORMAT;

typedef struct {
    TWAVEFORMAT wf;
    WORD        wBitsPerSample;
} TPCMWAVEFORMAT;

typedef struct {
    WORD  wMid;
    WORD  wPid;
    WORD  vDriverVersion;
    char  szPname[32];
    DWORD dwFormats;
    WORD  wChannels;
    DWORD dwSupport;
} TWAVEOUTCAPS;

/* MMTIME's first word is the KIND, and the caller sets it before the
   call - so it is an in-out field rather than an output, which is what
   check 12 is about. */
typedef struct {
    WORD  wType;
    WORD  pad;
    DWORD val;
} TMMTIME;
#pragma pack(pop)

extern WORD  __far __pascal MMSYSTEMGETVERSION(void);
extern DWORD __far __pascal TIMEGETTIME(void);
extern DWORD __far __pascal GETTICKCOUNT(void);

extern WORD __far __pascal WAVEOUTGETNUMDEVS(void);
extern WORD __far __pascal WAVEINGETNUMDEVS(void);
extern WORD __far __pascal MIDIOUTGETNUMDEVS(void);
extern WORD __far __pascal MIDIINGETNUMDEVS(void);
extern WORD __far __pascal AUXGETNUMDEVS(void);

extern WORD __far __pascal WAVEOUTGETDEVCAPS(WORD id, void __far *caps,
                                             WORD size);
extern WORD __far __pascal WAVEOUTGETERRORTEXT(WORD err, char __far *text,
                                               WORD size);
extern WORD __far __pascal WAVEOUTOPEN(WORD __far *out, WORD id,
                                       const void __far *fmt,
                                       DWORD callback, DWORD instance,
                                       DWORD flags);
extern WORD __far __pascal WAVEOUTCLOSE(WORD h);
extern WORD __far __pascal WAVEOUTPREPAREHEADER(WORD h, void __far *hdr,
                                                WORD size);
extern WORD __far __pascal WAVEOUTUNPREPAREHEADER(WORD h, void __far *hdr,
                                                  WORD size);
extern WORD __far __pascal WAVEOUTWRITE(WORD h, void __far *hdr, WORD size);
extern WORD __far __pascal WAVEOUTRESET(WORD h);
extern WORD __far __pascal WAVEOUTPAUSE(WORD h);
extern WORD __far __pascal WAVEOUTRESTART(WORD h);
extern WORD __far __pascal WAVEOUTGETPOSITION(WORD h, void __far *mmt,
                                              WORD size);
extern WORD __far __pascal WAVEOUTGETID(WORD h, WORD __far *id);
extern WORD __far __pascal WAVEOUTGETVOLUME(WORD id, DWORD __far *v);
extern WORD __far __pascal WAVEINOPEN(WORD __far *out, WORD id,
                                      const void __far *fmt,
                                      DWORD callback, DWORD instance,
                                      DWORD flags);
extern WORD __far __pascal WAVEINGETDEVCAPS(WORD id, void __far *caps,
                                            WORD size);
extern WORD __far __pascal WAVEINCLOSE(WORD h);

#define MMSYSERR_NOERROR      0
#define MMSYSERR_BADDEVICEID  2
#define MMSYSERR_INVALHANDLE  5
#define MMSYSERR_NODRIVER     6
#define MMSYSERR_NOTSUPPORTED 8
#define MMSYSERR_BADERRNUM    9
#define WAVERR_BADFORMAT      32
#define WAVERR_STILLPLAYING   33
#define WAVERR_UNPREPARED     34

#define WHDR_DONE             0x0001
#define WHDR_PREPARED         0x0002
#define WHDR_INQUEUE          0x0010

#define WAVE_FORMAT_PCM       1
#define WAVE_FORMAT_QUERY     1
#define WAVE_MAPPER           0xFFFF
#define WAVE_FORMAT_ALL       0x0FFF

#define MM_TIME_BYTES         0x0004
#define MM_TIME_SMPTE         0x0020


/* ---- MCI, milestone 16.29 -------------------------------------------
 *
 * **WHAT THIS PASS IS FOR IS THE PARAMETER BLOCKS**, which is the DCB
 * argument from 16.26 for the third time: mci.c has a check of its own
 * that can prove the whole device - the reader, the time formats, the
 * play - and what it cannot prove is that a 1993 program's
 * MCI_OPEN_PARMS is the same twenty bytes as the kernel's, because on
 * that side of the boundary there is only one declaration.
 *
 * **AND THE RESERVED WORDS ARE THE POINT.** MCI_OPEN_PARMS puts a UINT
 * at offset 4 and then PADS BY HAND, so its first far pointer is at 8
 * rather than at 6 - which is not something a reader can derive, only
 * measure. Declared here field for field rather than included from
 * <mmsystem.h> for the reason this file declares everything it uses:
 * what is being checked is the LAYOUT, and one declaration cannot
 * disagree with itself.
 */

#pragma pack(push, 1)
typedef struct {
    DWORD dwCallback;
    WORD  wDeviceID;
    WORD  wReserved0;
    const char __far *lpstrDeviceType;
    const char __far *lpstrElementName;
    const char __far *lpstrAlias;
} TMCI_OPEN;

typedef struct {
    DWORD dwCallback;
    DWORD dwFrom;
    DWORD dwTo;
} TMCI_PLAY;

typedef struct {
    DWORD dwCallback;
    DWORD dwReturn;
    DWORD dwItem;
    DWORD dwTrack;
} TMCI_STATUS;

typedef struct {
    DWORD dwCallback;
    DWORD dwReturn;
    DWORD dwItem;
} TMCI_CAPS;

typedef struct {
    DWORD dwCallback;
    DWORD dwTimeFormat;
    DWORD dwAudio;
} TMCI_SET;

typedef struct {
    DWORD dwCallback;
    char __far *lpstrReturn;
    DWORD dwRetSize;
} TMCI_INFO;

typedef struct {
    DWORD dwCallback;
    char __far *lpstrReturn;
    DWORD dwRetSize;
    DWORD dwNumber;
    WORD  wDeviceType;
    WORD  wReserved0;
} TMCI_SYSINFO;
#pragma pack(pop)

extern DWORD __far __pascal MCISENDCOMMAND(WORD id, WORD msg, DWORD flags,
                                           void __far *parms);
extern DWORD __far __pascal MCISENDSTRING(const char __far *cmd,
                                          char __far *ret, WORD len,
                                          WORD hwnd);
extern WORD  __far __pascal MCIGETERRORSTRING(DWORD err, char __far *buf,
                                              WORD len);
extern WORD  __far __pascal SNDPLAYSOUND(const char __far *name, WORD flags);

#define MCI_OPEN                0x0803
#define MCI_CLOSE               0x0804
#define MCI_PLAY                0x0806
#define MCI_SEEK                0x0807
#define MCI_STOP                0x0808
#define MCI_INFO                0x080A
#define MCI_GETDEVCAPS          0x080B
#define MCI_SET                 0x080D
#define MCI_SYSINFO             0x0810
#define MCI_STATUS              0x0814

#define MCI_OPEN_ELEMENT        0x00000200L
#define MCI_OPEN_ALIAS          0x00000400L
#define MCI_OPEN_TYPE           0x00002000L
#define MCI_STATUS_ITEM         0x00000100L
#define MCI_GETDEVCAPS_ITEM     0x00000100L
#define MCI_SET_TIME_FORMAT     0x00000400L
#define MCI_INFO_FILE           0x00000200L
#define MCI_SYSINFO_QUANTITY    0x00000100L
#define MCI_SYSINFO_NAME        0x00000400L
#define MCI_TO                  0x00000008L

#define MCI_STATUS_LENGTH       1L
#define MCI_STATUS_MODE         4L
#define MCI_STATUS_TIME_FORMAT  6L
#define MCI_GETDEVCAPS_CAN_PLAY   8L
#define MCI_GETDEVCAPS_CAN_RECORD 1L
#define MCI_GETDEVCAPS_DEVICE_TYPE 4L

#define MCI_FORMAT_MILLISECONDS 0
#define MCI_FORMAT_BYTES        8

#define MCI_DEVTYPE_WAVEFORM_AUDIO 522
#define MCI_MODE_STOP              525

#define MCIERR_INVALID_DEVICE_ID    257
#define MCIERR_UNRECOGNIZED_COMMAND 261
#define MCIERR_INVALID_DEVICE_NAME  263
#define MCIERR_FILE_NOT_FOUND       275
#define MCIERR_DEVICE_TYPE_REQUIRED 287
#define MCIERR_NULL_PARAMETER_BLOCK 297
#define MCIERR_DEVICE_NOT_INSTALLED 306

/* ---- the ternary raster operations, milestone 16.15 ----------------- */

extern WORD __far __pascal CREATECOMPATIBLEBITMAP(WORD hdc, int w, int h);
extern DWORD __far __pascal SETPIXEL(WORD hdc, int x, int y, DWORD c);
extern int  __far __pascal BITBLT(WORD hdc, int x, int y, int w, int h,
                                  WORD src, int sx, int sy, DWORD rop);
extern int  __far __pascal STRETCHBLT(WORD hdc, int x, int y, int w, int h,
                                      WORD src, int sx, int sy,
                                      int sw, int sh, DWORD rop);

#define SRCCOPY     0x00CC0020L
#define SRCPAINT    0x00EE0086L
#define SRCAND      0x008800C6L
#define SRCINVERT   0x00660046L
#define SRCERASE    0x00440328L
#define NOTSRCCOPY  0x00330008L
#define NOTSRCERASE 0x001100A6L
#define MERGEPAINT  0x00BB0226L
#define PATCOPY     0x00F00021L
#define PATINVERT   0x005A0049L
#define DSTINVERT   0x00550009L
#define BLACKNESS   0x00000042L
#define WHITENESS   0x00FF0062L

/* RGB(r,g,b) - red in the LOW byte, which is the whole point below. */
#define RGB16(r, g, b) ((DWORD)(r) | ((DWORD)(g) << 8) | ((DWORD)(b) << 16))
extern void  __far __pascal FREEPROCINSTANCE(void __far *proc);

/* ---- the global heap, milestone 16.5 -------------------------------- */

extern WORD  __far __pascal GLOBALALLOC(WORD flags, DWORD bytes);
extern DWORD __far __pascal GLOBALLOCK(WORD handle);
extern WORD  __far __pascal GLOBALUNLOCK(WORD handle);
extern DWORD __far __pascal GLOBALSIZE(WORD handle);
extern WORD  __far __pascal GLOBALFREE(WORD handle);
extern WORD  __far __pascal GLOBALHANDLE(WORD sel);

/* ---- the window class, in the 1993 layout --------------------------- */

/*
 * Twenty-six bytes, and every pointer in it is far. Packed explicitly
 * rather than trusted to the compiler's default, because the layout is a
 * fact about Windows and not about this build.
 */
#pragma pack(1)
struct wndclass16 {
    WORD               style;
    void __far        *lpfnWndProc;
    short              cbClsExtra;
    short              cbWndExtra;
    WORD               hInstance;
    WORD               hIcon;
    WORD               hCursor;
    WORD               hbrBackground;
    const char __far  *lpszMenuName;
    const char __far  *lpszClassName;
};
#pragma pack()

#define WM_CREATE  0x0001
#define WM_USER    0x0400

/* All in DGROUP, so every one of these is reached through the data
   selector the loader set up rather than anywhere the kernel chose. */
static const char classname[] = "apitest";
static const char title[]     = "API test";
static const char sample[]    = "abc";
static const char menuname[]  = "APITESTMENU";
static const char accelname[] = "APITESTACCEL";
static const char dlgname[]   = "APITESTDLG";
static const char clsdlgname[] = "APITESTCLSDLG";
static const char clsdlgcls[]  = "ApiTestCls";
static const char longpath[]   = "C:\\SUB\\DEEP\\FILE.TXT";
static const char barepath[]   = "D:README";
static const char display[]    = "DISPLAY";
static const char added[]      = "&Added";
static const char changed[]   = "changed";
static const char dlgclass[]  = "#32770";
static const char nosuchcls[] = "no such class";
static const char typed[]       = "hello";
static const char mixed[]       = "aBc";
static const char upper[]       = "ABC";
/* The Windows directory with `tail` after it, into `out`. */
static void in_windir(char *out, int max, const char *tail)
{
    int n = GETWINDOWSDIRECTORY(out, max - 16), i;

    if (n < 0 || n > max - 16) n = 0;
    for (i = 0; tail[i]; i++) out[n++] = tail[i];
    out[n] = 0;
}

static const char fmtname[]     = "Mullion test format";
static const char replacement[] = "IP";
static const char expected[]    = "hIPlo";
static char strbuf[64];
static struct wndclass16 wc;
static short rect[4];
static short pts[4];
static const char commdlgdll[] = "COMMDLG.DLL";
static const char nosuchdll[]  = "NOSUCH.DLL";
static const char userdll[]    = "USER";
static const char opennamestr[] = "GETOPENFILENAME";
static const char msgboxstr[]  = "MESSAGEBOX";
static const char editclass[]  = "EDIT";
static const char threelines[] = "one\r\ntwo\r\nthree";
static const char first[]      = "One";
static const char second[]     = "Two";
static const char third[]      = "Three";

/* Milestone 16.21. The property names are two, plus the first one shouted,
   because a property name is case-insensitive and an exact comparison
   answers zero and looks like a missing property. */
static const char propone[]    = "apitest.one";
static const char proptwo[]    = "apitest.two";
static const char propshout[]  = "APITEST.ONE";

static const char brdir[]      = "[SUB]";
static const char brdrv[]      = "[-c-]";
static const char plain[]      = "README.TXT";
static const char tmpprefix[]  = "syd";

#define GW_HWNDFIRST 0
#define GW_HWNDLAST  1
#define GW_HWNDNEXT  2
#define GW_HWNDPREV  3
#define GW_OWNER     4
#define GW_CHILD     5

/* Set by the window procedure, read afterwards: the only evidence that
   16-bit code ran on the kernel's say-so rather than the other way
   round. */
static WORD created;

/*
 * The window procedure. This is the direction that did not exist before
 * 16.1: the kernel enters this at ring 3, on this module's own stack,
 * with this module's DGROUP in DS.
 *
 * WM_USER folds all four arguments into the result so that a swapped or
 * truncated one cannot produce the expected number - lParam in
 * particular, which is pushed as two words high half first and is the
 * easiest thing in the call to get backwards.
 */
/* Just enough to compare a resource string against what the .rc says. */
static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

LONG __far __pascal ApiTestProc(WORD hwnd, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_CREATE) {
        created = 1;
        return 0;
    }
    if (msg == WM_USER)
        return (LONG)wp + lp + (LONG)(hwnd != 0 ? 1 : 0);

    return DEFWINDOWPROC(hwnd, msg, wp, lp);
}

#define WM_INITDIALOG 0x0110

/* What a journal hook records, and what a keyboard one filters. */
#define WM_KEYDOWN    0x0100
#define WM_MOUSEMOVE  0x0200
#define WM_QUIT       0x0012
#define EM_GETLINECOUNT 0x040A
#define EM_LINEINDEX    0x040B
#define EM_SETHANDLE    0x040C
#define EM_GETHANDLE    0x040D
#define EM_LINELENGTH   0x0411
#define EM_GETLINE      0x0414
#define EM_LINEFROMCHAR 0x0419

#define IDD_LABEL 100
#define IDD_CHECK 101
#define IDD_EDIT  102
#define IDD_LIST  103
#define IDD_COMBO 104

/* ---- the LISTBOX, milestone 16.16 ---------------------------------- */

#define LBS_NOTIFY         0x0001
#define LBS_SORT           0x0002

#define LB_ADDSTRING       0x0401
#define LB_INSERTSTRING    0x0402
#define LB_DELETESTRING    0x0403
#define LB_RESETCONTENT    0x0405
#define LB_SETCURSEL       0x0407
#define LB_GETCURSEL       0x0409
#define LB_GETTEXT         0x040A
#define LB_GETTEXTLEN      0x040B
#define LB_GETCOUNT        0x040C
#define LB_SELECTSTRING    0x040D
#define LB_FINDSTRING      0x0410
#define LB_GETITEMDATA     0x041A
#define LB_SETITEMDATA     0x041B
#define LB_FINDSTRINGEXACT 0x0423

#define LB_ERR   (-1)

/*
 * The COMBOBOX, milestone 16.16. CB_ and LB_ overlap - both are WM_USER
 * plus a small number - and what tells them apart is the CLASS of the
 * window the message is sent to, not the number. These are Win16's,
 * which are not Win32's.
 */
#define CBS_SIMPLE          0x0001L
#define CBS_DROPDOWN        0x0002L
#define CBS_DROPDOWNLIST    0x0003L
#define CBS_SORT            0x0100L

#define CB_ADDSTRING        (WM_USER + 3)
#define CB_DELETESTRING     (WM_USER + 4)
#define CB_GETCOUNT         (WM_USER + 6)
#define CB_GETCURSEL        (WM_USER + 7)
#define CB_GETLBTEXT        (WM_USER + 8)
#define CB_GETLBTEXTLEN     (WM_USER + 9)
#define CB_INSERTSTRING     (WM_USER + 10)
#define CB_RESETCONTENT     (WM_USER + 11)
#define CB_FINDSTRING       (WM_USER + 12)
#define CB_SELECTSTRING     (WM_USER + 13)
#define CB_SETCURSEL        (WM_USER + 14)
#define CB_SHOWDROPDOWN     (WM_USER + 15)
#define CB_GETITEMDATA      (WM_USER + 16)
#define CB_SETITEMDATA      (WM_USER + 17)
#define CB_GETDROPPEDSTATE  (WM_USER + 23)
#define CB_FINDSTRINGEXACT  (WM_USER + 24)

#define CB_ERR              (-1)
#define IDD_OK      1

/*
 * The edit control's own messages, milestone 16.9 - **and these five were
 * Win32's numbers until 16.16**, as were the kernel's. That is why nothing
 * saw it: this module is the check, and both sides of the check were
 * wrong in the same way, which is the LOADMENU ordinal from 16.14 in a
 * different table.
 *
 * They are still written out here rather than shared with the kernel,
 * and that is deliberate now rather than merely how it was: a constant
 * declared twice from two directions is a constant that disagrees
 * loudly. The kernel's copy is checked against the vendor's own Win16
 * header at boot by `ctlmsg_check`, and this copy is checked by the
 * dialog failing if it differs. With the kernel corrected and this left
 * alone, the first pass answered 4095 instead of 32767.
 */
#define EM_GETSEL     0x0400
#define EM_SETSEL     0x0401
#define EM_GETMODIFY  0x0408
#define EM_LINELENGTH 0x0411
#define EM_REPLACESEL 0x0412

/*
 * **THE DIALOG PROCEDURE, AND WHY IT ANSWERS FROM WM_INITDIALOG.**
 *
 * A modal dialog that waited for a click could not be part of a boot
 * self-check: nobody is there to press anything. So this one does all
 * its work the moment it is told it exists and then ends itself, and the
 * VALUE it ends with is what DialogBoxParam returns - which makes the
 * whole path, from a template parsed out of this module's own resources
 * to a result carried back out of a message loop, one number.
 *
 * Fifteen things have to be true for that number to be 32767, and none
 * of them can be true by accident: a control that was not created
 * answers zero to GetDlgItem, and a template read one byte out of step
 * gives every control an id from the middle of a string.
 */
int __far __pascal ApiTestDlgProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;

        /* The three controls the template asked for. */
        if (GETDLGITEM(hdlg, IDD_LABEL)) score += 1;
        if (GETDLGITEM(hdlg, IDD_CHECK)) score += 2;
        if (GETDLGITEM(hdlg, IDD_OK))    score += 4;

        /* And the id comes back out of the window it went into. */
        if (GETDLGCTRLID(GETDLGITEM(hdlg, IDD_CHECK)) == IDD_CHECK)
            score += 8;

        /* A check box remembers, and can be cleared again. */
        CHECKDLGBUTTON(hdlg, IDD_CHECK, 1);
        if (ISDLGBUTTONCHECKED(hdlg, IDD_CHECK) == 1) score += 16;
        CHECKDLGBUTTON(hdlg, IDD_CHECK, 0);
        if (ISDLGBUTTONCHECKED(hdlg, IDD_CHECK) == 0) score += 32;

        /* Text in and text out. */
        SETDLGITEMTEXT(hdlg, IDD_LABEL, changed);
        GETDLGITEMTEXT(hdlg, IDD_LABEL, strbuf, sizeof(strbuf));
        if (same(strbuf, changed)) score += 64;

        /* A number in and the same number out, which is a different
           path: there is no numeric control, only digits. */
        SETDLGITEMINT(hdlg, IDD_LABEL, 4321, 0);
        if (GETDLGITEMINT(hdlg, IDD_LABEL, (int __far *)0, 0) == 4321)
            score += 128;

        /* The caller's own value, carried through untouched - a long,
           pushed as two words, which is the argument most easily got
           backwards. */
        if (lp == 0x12345678L) score += 256;

        /* WM_INITDIALOG carries the first TABSTOP in wParam, which the
           template says is the check box and not the label. */
        if (wp == GETDLGITEM(hdlg, IDD_CHECK)) score += 512;

        /* ---- the edit control, milestone 16.9 ------------------- */

        if (GETDLGITEM(hdlg, IDD_EDIT)) score += 1024;

        /*
         * **TEXT IN AND TEXT OUT THROUGH THE GENERAL CALLS.** An edit
         * control keeps its contents where every window keeps its text,
         * which is the whole reason SetDlgItemText works on one - so
         * this is the same pair of calls the label was checked with,
         * against a completely different control.
         */
        SETDLGITEMTEXT(hdlg, IDD_EDIT, typed);
        GETDLGITEMTEXT(hdlg, IDD_EDIT, strbuf, sizeof(strbuf));
        if (same(strbuf, typed)) score += 2048;

        /* And the control agrees about how long that is. */
        if (SENDDLGITEMMESSAGE(hdlg, IDD_EDIT, EM_LINELENGTH, 0, 0L) == 5)
            score += 4096;

        /*
         * A selection put in and read back. EM_GETSEL returns both ends
         * packed into one long, low word first, which is the kind of
         * thing that comes back plausible and swapped.
         */
        SENDDLGITEMMESSAGE(hdlg, IDD_EDIT, EM_SETSEL, 0,
                           (LONG)1 | ((LONG)3 << 16));
        if (SENDDLGITEMMESSAGE(hdlg, IDD_EDIT, EM_GETSEL, 0, 0L)
            == ((LONG)1 | ((LONG)3 << 16)))
            score += 8192;

        /*
         * **THE SELECTION IS REPLACED, NOT APPENDED.** "hello" with
         * characters 1 to 3 replaced by "IP" is "hIPlo", which no
         * off-by-one and no append can produce by accident.
         */
        SENDDLGITEMMESSAGE(hdlg, IDD_EDIT, EM_REPLACESEL, 0,
                           (LONG)(const char __far *)replacement);
        GETDLGITEMTEXT(hdlg, IDD_EDIT, strbuf, sizeof(strbuf));
        if (same(strbuf, expected)) score += 16384;

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/*
 * **A FOURTH PASS: THE DIB READER, AND THE HEADER FORM NOBODY EXPECTS.**
 *
 * Milestone 16.14. A device-independent bitmap is the only way a picture a
 * program owns reaches the screen, and it is a format with four separate
 * ways to be plausibly wrong: the rows run bottom to top, each row is
 * padded to four bytes on its own, the high nibble of a byte is the LEFT
 * pixel, and a colour table entry is blue first. Every one of those
 * produces something that still looks like a picture.
 *
 * **AND THERE ARE TWO HEADER FORMS.** The twelve-byte BITMAPCOREHEADER
 * is not an antique: measured across the 3.11 distribution it is 345 of
 * the 684 bitmap resources, and among the twenty-four applications it is
 * SOL.EXE's entire deck of cards. So the picture below is emitted TWICE,
 * once in each form, and the check that matters is that they decode to
 * the same pixels - which is the only thing a reader handling only the
 * modern form cannot do.
 *
 * The artwork is six pixels wide on purpose: three bytes of nibbles per
 * row, padded to four, so a reader that packs the rows together slips
 * two pixels per line and is showing the wrong row by the fourth.
 */
int __far __pascal ApiTestDibProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        WORD wdc = GETDC(hdlg);
        WORD hdc = 0, mbm = 0, mold = 0;

        (void)wp; (void)lp;

        /*
         * **INTO A MEMORY DC, NOT ONTO THE DIALOG.** A dialog answered
         * from WM_INITDIALOG is never shown (16.30), and a hidden window
         * has an empty visible region - so drawing through its own DC
         * and reading the pixels back passed only while hidden windows
         * here drew on the screen, which 17.9 stopped. Every other
         * pixel check in this file already draws into a bitmap.
         */
        if (wdc) {
            hdc = CREATECOMPATIBLEDC(wdc);
            mbm = CREATECOMPATIBLEBITMAP(wdc, DIBART_W, DIBART_H);
            if (hdc && mbm) mold = SELECTOBJECT(hdc, mbm);
            if (!mold) { if (hdc) DELETEDC(hdc); hdc = 0; }
        }

        if (hdc) {
            DWORD got[DIBART_H][DIBART_W];
            DWORD core[DIBART_H][DIBART_W];
            int x, y, same = 1;
            WORD bm;

            /* ---- the info header, pixel by pixel ----------------- */

            if (SETDIBITSTODEVICE(hdc, 0, 0, DIBART_W, DIBART_H, 0, 0,
                                  0, DIBART_H,
                                  dib4_info + DIB4_INFO_BITS,
                                  dib4_info, DIB_RGB_COLORS) == DIBART_H)
                score += 1;

            for (y = 0; y < DIBART_H; y++)
                for (x = 0; x < DIBART_W; x++)
                    got[y][x] = GETPIXEL(hdc, x, y);

            /*
             * The top left corner, which is the whole of the row order:
             * stored first is the BOTTOM row, so a reader that takes the
             * rows in the order it finds them puts yellow here.
             */
            if (got[0][0] == DIBART_C1) score += 2;

            /*
             * Two pixels sharing one byte, so the high nibble has to be
             * the left one. Swapped, these two exchange and nothing else
             * in the picture moves.
             */
            if (got[0][4] == DIBART_C2 && got[0][5] == DIBART_C3) score += 4;
            if (got[2][2] == DIBART_C5 && got[2][3] == DIBART_C6) score += 8;

            /*
             * The bottom row, which is where a wrong stride arrives: one
             * byte of padding per row is two pixels, so by the fourth row
             * the picture has slipped a whole line.
             */
            if (got[3][0] == DIBART_C7 && got[3][5] == DIBART_C8) score += 16;

            /* ---- the same picture, the older header -------------- */

            if (SETDIBITSTODEVICE(hdc, 0, 0, DIBART_W, DIBART_H, 0, 0,
                                  0, DIBART_H,
                                  dib4_core + DIB4_CORE_BITS,
                                  dib4_core, DIB_RGB_COLORS) == DIBART_H)
                score += 32;

            for (y = 0; y < DIBART_H; y++)
                for (x = 0; x < DIBART_W; x++) {
                    core[y][x] = GETPIXEL(hdc, x, y);
                    if (core[y][x] != got[y][x]) same = 0;
                }

            /*
             * **TWENTY-FOUR PIXELS, AND EVERY ONE THE SAME.** A core
             * header has sixteen-bit dimensions and a THREE-byte colour
             * table entry where an info header has thirty-two and four,
             * so a reader that muddles them reads the picture through a
             * palette shifted by a byte per entry - which comes back as
             * a picture in the wrong colours rather than as an error.
             */
            if (same) score += 64;

            /* ---- one bit per pixel, which is what a mask is ------ */

            if (SETDIBITSTODEVICE(hdc, 0, 0, DIBART_W, DIBART_H, 0, 0,
                                  0, DIBART_H,
                                  dib1_info + DIB1_INFO_BITS,
                                  dib1_info, DIB_RGB_COLORS) == DIBART_H
                && GETPIXEL(hdc, 0, 0) == DIBART_C1
                && GETPIXEL(hdc, 1, 0) == DIBART_C0
                && GETPIXEL(hdc, 5, 3) == DIBART_C1
                && GETPIXEL(hdc, 0, 3) == DIBART_C1) score += 128;

            /* ---- a buffer holding only some of the scan lines ---- */

            /*
             * **uStartScan AND cScanLines ARE WHY WINMINE WORKS AT ALL.**
             * Its digit strip is one resource holding eleven digits, and
             * it draws one of them by pointing the bits at the middle of
             * that resource and asking for twenty-three scan lines. So a
             * reader that computes the bits from the header instead of
             * taking the pointer it was given draws the same digit every
             * time.
             *
             * Here: the bottom two scan lines only, into the top two
             * rows of the destination. Scan lines count from the BOTTOM,
             * so those are the last two rows of the picture.
             */
            PATBLT(hdc, 0, 0, DIBART_W, DIBART_H, 0x00FF0062L);  /* white */
            if (SETDIBITSTODEVICE(hdc, 0, 0, DIBART_W, 2, 0, 0,
                                  0, 2,
                                  dib4_info + DIB4_INFO_BITS,
                                  dib4_info, DIB_RGB_COLORS) == 2
                && GETPIXEL(hdc, 0, 1) == DIBART_C7      /* the bottom row */
                && GETPIXEL(hdc, 5, 1) == DIBART_C8
                && GETPIXEL(hdc, 2, 0) == DIBART_C5      /* the one above */
                && GETPIXEL(hdc, 3, 0) == DIBART_C6) score += 256;

            /* ---- and the source origin -------------------------- */

            PATBLT(hdc, 0, 0, DIBART_W, DIBART_H, 0x00FF0062L);
            if (SETDIBITSTODEVICE(hdc, 0, 0, 2, DIBART_H, 4, 0,
                                  0, DIBART_H,
                                  dib4_info + DIB4_INFO_BITS,
                                  dib4_info, DIB_RGB_COLORS) == DIBART_H
                && GETPIXEL(hdc, 0, 0) == DIBART_C2
                && GETPIXEL(hdc, 1, 0) == DIBART_C3) score += 512;

            /* ---- the refusals ----------------------------------- */

            /*
             * A DIB arrives from a file somebody else wrote, so what a
             * reader does with a header it cannot make sense of matters
             * as much as what it does with one it can. A zero header
             * size is not a header; DIB_PAL_COLORS wants a logical
             * palette this kernel does not have and would otherwise read
             * sixteen-bit indices as four-byte colours.
             */
            {
                static const unsigned char rubbish[16] = { 0 };

                if (SETDIBITSTODEVICE(hdc, 0, 0, DIBART_W, DIBART_H, 0, 0,
                                      0, DIBART_H, rubbish, rubbish,
                                      DIB_RGB_COLORS) == 0) score += 1024;

                if (SETDIBITSTODEVICE(hdc, 0, 0, DIBART_W, DIBART_H, 0, 0,
                                      0, DIBART_H,
                                      dib4_info + DIB4_INFO_BITS,
                                      dib4_info, DIB_PAL_COLORS) == 0)
                    score += 2048;
            }

            /* ---- CreateDIBitmap, and what it decoded ------------ */

            /*
             * The other entry point, and the one that makes a lasting
             * object rather than painting once. Reading it back needs a
             * memory DC, because an HBITMAP is not a surface anybody can
             * look at until something selects it into one.
             */
            bm = CREATEDIBITMAP(hdc, dib4_core, CBM_INIT,
                                dib4_core + DIB4_CORE_BITS,
                                dib4_core, DIB_RGB_COLORS);
            if (bm) {
                WORD mem = CREATECOMPATIBLEDC(hdc);

                score += 4096;
                if (mem) {
                    WORD old = SELECTOBJECT(mem, bm);

                    if (GETPIXEL(mem, 0, 0) == DIBART_C1
                        && GETPIXEL(mem, 4, 0) == DIBART_C2
                        && GETPIXEL(mem, 5, 0) == DIBART_C3
                        && GETPIXEL(mem, 0, 3) == DIBART_C7
                        && GETPIXEL(mem, 5, 3) == DIBART_C8) score += 8192;

                    SELECTOBJECT(mem, old);
                    DELETEDC(mem);
                }
                if (DELETEOBJECT(bm)) score += 16384;
            }

            SELECTOBJECT(hdc, mold);
            DELETEDC(hdc);
        }
        if (mbm) DELETEOBJECT(mbm);
        if (wdc) RELEASEDC(hdlg, wdc);

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/*
 * **A FIFTH PASS: THE TERNARY RASTER OPERATIONS, AS ARITHMETIC.**
 *
 * The middle byte of a ROP code is a truth table over pattern, source
 * and destination, so what a raster operation does to one pixel is a
 * boolean expression that can be WRITTEN DOWN rather than looked at -
 * which is the only way to check one, because every one of these draws
 * something plausible when it is wrong. A picture that comes out nearly
 * right is exactly how SOL.EXE's cards failed.
 *
 * So each check sets a known source pixel and a known destination pixel,
 * blits one pixel, and compares what came back against the expression.
 * The colours are chosen to have different bits set in every channel: a
 * pair like black and white satisfies half of these operations by
 * accident, and the chrome's own palette is nothing but such pairs.
 *
 * The first bit is not a raster operation at all. It is the thing SOL
 * actually tripped over: **SelectObject on a fresh memory DC has to hand
 * back a real bitmap**, because a caller reads NULL as failure - and
 * Solitaire, told that, put up "not enough memory to display card faces"
 * having been given every byte it asked for.
 */
static DWORD rop_try(WORD ddc, WORD sdc, DWORD s, DWORD d, DWORD rop)
{
    SETPIXEL(sdc, 0, 0, s);
    SETPIXEL(ddc, 0, 0, d);
    BITBLT(ddc, 0, 0, 1, 1, sdc, 0, 0, rop);
    return GETPIXEL(ddc, 0, 0);
}

static DWORD pat_try(WORD ddc, DWORD d, DWORD rop)
{
    SETPIXEL(ddc, 0, 0, d);
    PATBLT(ddc, 0, 0, 1, 1, rop);
    return GETPIXEL(ddc, 0, 0);
}

/*
 * **A SIXTH PASS: THE LIST BOX, THROUGH ITS OWN MESSAGES.**
 *
 * Everything here goes through SendDlgItemMessage rather than through a
 * call, because that IS the list box interface - there is no
 * `AddListBoxString` in the API and never was. So what this checks is
 * not only the control but the far pointer every string crosses on: an
 * LPARAM is thirty-two bits and a pointer inside the kernel is
 * sixty-four, and a conversion missed anywhere here reads somebody
 * else's memory and puts it in the list.
 *
 * The strings are chosen so that sorted order is not insertion order and
 * not ASCII order either: "apple" must come before "Banana", which it
 * does only if the comparison ignores case. A list that happened to be
 * inserted in order would pass a sort check that does nothing.
 */
int __far __pascal ApiTestListProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        char buf[32];

        (void)wp; (void)lp;

        /* Inserted out of order, and out of ASCII order too. */
        SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_ADDSTRING, 0,
                           (LONG)(char __far *)"cherry");
        SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_ADDSTRING, 0,
                           (LONG)(char __far *)"apple");
        SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_ADDSTRING, 0,
                           (LONG)(char __far *)"Banana");

        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETCOUNT, 0, 0L) == 3)
            score += 1;

        /* LBS_SORT, and case-insensitively: a for apple, B for Banana,
           c for cherry. Compared with ASCII, B would sort first. */
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETTEXT, 0,
                               (LONG)(char __far *)buf) == 5
            && buf[0] == 'a' && buf[4] == 'e') score += 2;

        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETTEXT, 1,
                               (LONG)(char __far *)buf) == 6
            && buf[0] == 'B') score += 4;

        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETTEXTLEN, 2, 0L) == 6)
            score += 8;

        /* An index past the end is LB_ERR rather than a clamp, which is
           what lets a caller tell "no such item" from "the last one". */
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETTEXTLEN, 9, 0L)
            == LB_ERR) score += 16;

        /* Nothing is selected until something selects it. */
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETCURSEL, 0, 0L)
            == LB_ERR) score += 32;

        SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_SETCURSEL, 1, 0L);
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETCURSEL, 0, 0L) == 1)
            score += 64;

        /* A prefix search, which is what typing a letter in a list does.
           It starts AFTER the index given, so -1 means from the top. */
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_FINDSTRING, (WORD)-1,
                               (LONG)(char __far *)"ch") == 2) score += 128;

        /* And an exact search does not match a prefix. */
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_FINDSTRINGEXACT, (WORD)-1,
                               (LONG)(char __far *)"ch") == LB_ERR)
            score += 256;

        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_SELECTSTRING, (WORD)-1,
                               (LONG)(char __far *)"apple") == 0
            && SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETCURSEL, 0, 0L) == 0)
            score += 512;

        /* A long beside each item, which is how a program keeps what the
           string stands for - a file's attributes, a font's handle. */
        SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_SETITEMDATA, 2, 0x12345678L);
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETITEMDATA, 2, 0L)
            == 0x12345678L) score += 1024;

        /*
         * **INSERTING ABOVE THE SELECTION MOVES IT.** The selection is
         * an index, so a list that does not adjust it selects a
         * different line as soon as anything is added above - which is
         * the bug a file list hits the moment it is refreshed.
         */
        SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_SETCURSEL, 2, 0L);
        SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_INSERTSTRING, 0,
                           (LONG)(char __far *)"zeroth");
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETCURSEL, 0, 0L) == 3)
            score += 2048;

        /* LB_INSERTSTRING ignores LBS_SORT, which is the whole point of
           having both: it puts the string exactly where it was told. */
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETTEXT, 0,
                               (LONG)(char __far *)buf) == 6
            && buf[0] == 'z') score += 4096;

        /* And deleting below the selection moves it back. */
        SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_DELETESTRING, 0, 0L);
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETCURSEL, 0, 0L) == 2
            && SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETCOUNT, 0, 0L) == 3)
            score += 8192;

        SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_RESETCONTENT, 0, 0L);
        if (SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETCOUNT, 0, 0L) == 0
            && SENDDLGITEMMESSAGE(hdlg, IDD_LIST, LB_GETCURSEL, 0, 0L)
               == LB_ERR) score += 16384;

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/*
 * **A COMBO BOX IS A LIST BOX WITH A WINDOW ROUND IT**, so most of what
 * is checked here is that the CB_ message reached the list inside it and
 * came back with the list's answer. What is NOT the list's is the last
 * three bits: the text the closed field shows, which for a drop-down
 * list is the selected item and lives nowhere else, and the dropped
 * state, which is the only thing a combo box has that a list box does
 * not.
 */
/*
 * **A DIALOG WHOSE CLASS IS THE APPLICATION'S, WHICH IS TWO HALVES AND
 * BOTH HAVE TO BE RIGHT.**
 *
 * This is the class's WINDOW procedure. It handles nothing and passes
 * everything to DefDlgProc, which is what a program with a custom dialog
 * class does - and DefDlgProc is what calls the DIALOG procedure below.
 * A kernel whose DefDlgProc is only DefWindowProc builds this dialog
 * perfectly and never calls the program about anything, which is
 * precisely the failure CHARMAP.EXE had here.
 *
 * The counter is the evidence that this ran: the dialog procedure reads
 * it, so the bit cannot be scored unless the message actually came
 * through this function.
 */
static WORD clsdlg_seen;

/*
 * **THE MODULE'S OWN INSTANCE, KEPT SO THAT A DIALOG CAN BE ASKED ABOUT
 * IT.** `apitest_main` reads it off the selector of a far pointer to one
 * of its own statics - it has no C runtime, so it never called InitTask
 * to be told - and a dialog procedure is entered with no argument that
 * carries it. Comparing this against `GetWindowWord(GWW_HINSTANCE)` is
 * what says a window knows which module it belongs to, which nothing in
 * this kernel recorded before 16.27.
 */
static WORD self_inst;

LONG __far __pascal ApiTestClsWndProc(WORD hwnd, WORD msg, WORD wp, LONG lp)
{
    clsdlg_seen++;
    return DEFDLGPROC(hwnd, msg, wp, lp);
}

/*
 * **WHAT CAN BE CHECKED OF A DIALOG NOBODY IS THERE TO ANSWER.**
 *
 * GetOpenFileName does not return until somebody presses a button, so
 * it is not here - the same reason MessageBox has never been, and the
 * same reason 12.10 settled that a sound check has to ask the card rather
 * than assume. What IS here is everything COMMDLG and SHELL gave this
 * kernel that has an answer without a person: the path arithmetic the
 * file dialog writes back with, the error nobody set, the flag drag and
 * drop turns on, and the two entry points that got PIFEDIT.EXE off the
 * ground.
 */
/*
 * **THE MAPPING MODES, CHECKED BY ARITHMETIC AGAINST KNOWN VALUES.**
 *
 * This is the kind of check 16.3 asked for and 16.11 delivered for the
 * coprocessor: the answers are not "something plausible appeared", they
 * are numbers that follow from the display's own DPI and can be worked
 * out on paper. A 96 DPI display makes one inch 96 pixels, so a hundred
 * units of MM_LOENGLISH, a thousand of MM_HIENGLISH, 1440 of MM_TWIPS,
 * 254 of MM_LOMETRIC and 2540 of MM_HIMETRIC all have to come out as
 * exactly 96 - and they are five different divisors, so a transform
 * that is wrong in the arithmetic rather than in one constant cannot
 * pass them all.
 *
 * **AND THE SIGN OF Y IS ITS OWN CHECK**, because four of the five fixed
 * modes describe PAPER: a larger y is further UP, so the device y comes
 * back negative. A version that left the inversion out draws a page
 * upside down and looks entirely reasonable while doing it.
 */
/*
 * **WHAT A BOOT CHECK CAN AND CANNOT SAY ABOUT A HOOK.**
 *
 * The chain, the refusal and DefHookProc's indirection are all
 * arithmetic and are checked below. **That the modal loop actually
 * CONSULTS the filter is not**, and the reason is structural rather
 * than an omission: this module runs with a quit already posted - which
 * is what stops a program with a message loop owning the machine - and
 * PeekMessage answers a pending quit before anything else. So no dialog
 * here ever pumps a message, and a WH_MSGFILTER filter can never be
 * reached from a self-check.
 *
 * That is the same shape as the drag in 16.17, where nothing at boot
 * drags anything, and it is recorded rather than papered over: the call
 * site is in dlg_loop, one line, and what exercises it is a program
 * that installs a hook and opens a dialog with somebody there to use
 * it. CONTROL.EXE installs the hook on every run, which is what makes
 * the INSTALL path live even here.
 */

static DWORD chain_next;        /* what DefHookProc is told to call */
static int   inner_ran;

LONG __far __pascal ApiTestInner(int code, WORD wp, LONG lp)
{
    (void)code; (void)wp; (void)lp;
    inner_ran++;
    return 42L;
}

LONG __far __pascal ApiTestFilter(int code, WORD wp, LONG lp)
{
    /*
     * **THE LAST ARGUMENT IS THE ADDRESS OF THE VARIABLE**, not the
     * procedure - which is the one thing about DefHookProc that cannot
     * be guessed from its name and is what this checks. Passing the
     * value instead calls whatever is at the address of a data word.
     */
    return DEFHOOKPROC(code, wp, lp, &chain_next);
}

/*
 * ---- the journal and keyboard hooks -------------------------------
 *
 * **AND THIS IS THE ONE HOOK A BOOT CHECK CAN EXERCISE END TO END**,
 * which is worth stating beside the paragraph above saying a
 * WH_MSGFILTER filter cannot be reached from here. The reason is the
 * direction: a filter has to be CONSULTED by something a person is
 * driving, and a journal playback hook is ASKED for input - so the check
 * can be the thing that supplies the keystroke and the thing that
 * receives it, with nobody present at all.
 *
 * That also makes it the sharpest kind of check available: what it
 * asserts is that a message this module invented arrived through
 * PeekMessage with every field intact, which cannot happen by accident.
 */
typedef struct {
    WORD  message;
    WORD  paramL;
    WORD  paramH;
    DWORD time;
} EVENTMSG16;

/*
 * The evidence is per-message rather than a count, so that a real
 * keystroke arriving from the hardware could not be mistaken for one of
 * these. Nothing types during a boot check, which is exactly the sort of
 * thing that is true until it is not.
 */
static int   jr_key_q, jr_key_z, jr_move;
static WORD  jr_q_ph;                   /* the scan code half of 'Q' */

static int   jp_get, jp_skip, jp_n;     /* what the playback was asked */
static WORD  jp_x, jp_y;                /* the position to play a move to */

static int   kb_key_q, kb_key_z;
static LONG  kb_q_lp;

LONG __far __pascal ApiTestRecord(int code, WORD wp, LONG lp)
{
    EVENTMSG16 __far *e = (EVENTMSG16 __far *)lp;

    (void)wp;
    if (code != 0 /* HC_ACTION */) return 0;
    if (!e) return 0;

    if (e->message == WM_KEYDOWN && e->paramL == 'Q') {
        jr_key_q++;
        jr_q_ph = e->paramH;
    } else if (e->message == WM_KEYDOWN && e->paramL == 'Z') {
        jr_key_z++;
    } else if (e->message == WM_MOUSEMOVE &&
               e->paramL == jp_x && e->paramH == jp_y) {
        jr_move++;
    }
    return 0;
}

/*
 * **A PLAYBACK HOOK WRITES INTO THE STRUCTURE IT IS HANDED**, which is
 * the opposite direction from every other far pointer this module
 * receives - so it is also the only one where getting the block's
 * ownership wrong would show up as the system reading back whatever was
 * there before rather than as a fault.
 *
 * It supplies three things and then stops: a key, a mouse move to
 * exactly where the pointer already is, and a zero message meaning
 * "nothing more". The move goes to the current position on purpose,
 * because a played-back move MOVES THE POINTER - and a boot check that
 * left the pointer somewhere else would change what every screenshot
 * taken afterwards looks like.
 */
LONG __far __pascal ApiTestPlay(int code, WORD wp, LONG lp)
{
    EVENTMSG16 __far *e = (EVENTMSG16 __far *)lp;

    (void)wp;

    if (code == 1 /* HC_GETNEXT */) {
        jp_get++;
        if (!e) return 0;
        e->time = 0;
        if (jp_n == 0) {
            e->message = WM_KEYDOWN;
            e->paramL  = 'Q';
            e->paramH  = 0x1E;      /* a scan code, in the half that has one */
        } else if (jp_n == 1) {
            e->message = WM_KEYDOWN;
            e->paramL  = 'Z';       /* which the keyboard filter eats */
            e->paramH  = 0x2C;
        } else if (jp_n == 2) {
            e->message = WM_MOUSEMOVE;
            e->paramL  = jp_x;
            e->paramH  = jp_y;
        } else {
            e->message = 0;
        }
        return 0;                   /* no delay: due now */
    }

    if (code == 2 /* HC_SKIP */) {
        jp_skip++;
        jp_n++;
    }
    return 0;
}

LONG __far __pascal ApiTestKbd(int code, WORD wp, LONG lp)
{
    if (code != 0 /* HC_ACTION */ && code != 3 /* HC_NOREMOVE */)
        return 0;

    if (wp == 'Q') { kb_key_q++; kb_q_lp = lp; }
    if (wp == 'Z') { kb_key_z++; }

    /*
     * **'Z' IS SWALLOWED AND NOTHING ELSE IS**, which is what makes the
     * swallow checkable at all: a filter that ate every key would pass a
     * check that only counted what arrived, and one that ate none would
     * pass a check that only counted what the filter saw. The pass needs
     * both halves of that and this is why there are two keys.
     */
    return (wp == 'Z') ? 1L : 0L;
}

/*
 * **THE PASS, AND WHAT MAKES IT DIFFERENT FROM EVERY OTHER ONE HERE.**
 *
 * It CONSUMES THE POSTED QUIT and puts it back. A module run as a boot
 * check has one posted at it before it starts - which is what stops a
 * program with a message loop owning the machine - and PeekMessage
 * answers a pending quit before it looks at anything else. So the only
 * way to reach the input path at all is to take that quit first, and the
 * only honest thing to do afterwards is to post another one.
 *
 * Nothing here waits for it: this module's own loop is the dialog chain
 * in apitest_main, which returns rather than pumping. The quit is
 * restored because the boot loop's bound on a program that ignores one
 * is the deadline 16.26 added, and a check that quietly disarmed the
 * convention for every pass after it would be changing what those passes
 * run under.
 */
int __far __pascal ApiTestJrnProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    long score = 0;

    (void)wp;
    if (msg != WM_INITDIALOG) return 0;
    if (lp != 28L) { ENDDIALOG(hdlg, 0); return 1; }

    {
        MSG16 m;
        short pt[2];
        DWORD prevr, prevp, prevk;
        LONG  q_lp = 0;
        int i, got_q = 0, got_z = 0, quits = 0;

        /* Where the pointer is, so that the played-back mouse move is to
           exactly there and moves it nowhere. See ApiTestPlay. */
        pt[0] = pt[1] = 0;
        GETCURSORPOS(pt);
        jp_x = (WORD)pt[0];
        jp_y = (WORD)pt[1];

        jr_key_q = jr_key_z = jr_move = 0;
        jp_get = jp_skip = jp_n = 0;
        kb_key_q = kb_key_z = 0;

        /*
         * All three install, where 16.19 refused all three - and what
         * says so is not the value they answer with. **SetWindowsHook
         * returns the procedure installed BEFORE it, so zero means both
         * "you are the first" and "refused"**, which makes a check on it
         * a check that cannot fail. The chain is what can be asserted,
         * and that is bit 0 at the end of the pass: an unhook answers
         * TRUE only if the chain held that procedure.
         */
        prevr = SETWINDOWSHOOK(0 /* WH_JOURNALRECORD */,
                               (void __far *)ApiTestRecord);
        prevk = SETWINDOWSHOOK(2 /* WH_KEYBOARD */,
                               (void __far *)ApiTestKbd);
        prevp = SETWINDOWSHOOK(1 /* WH_JOURNALPLAYBACK */,
                               (void __far *)ApiTestPlay);
        (void)prevr; (void)prevk; (void)prevp;

        /*
         * 2. **THE POSTED QUIT IS IN FRONT OF THE INPUT PATH**, so it
         *    has to come out before anything else can. Asserting that it
         *    is a WM_QUIT rather than simply discarding it is what says
         *    the convention is still what this check believes.
         *
         *    **AND IT HAS TO COME OUT HERE RATHER THAN IN THE PUMP**,
         *    which is where it used to - see bit 13, which could not
         *    fail while it was.
         */
        if (PEEKMESSAGE(&m, 0, 0, 0, 1 /* PM_REMOVE */)
            && m.message == WM_QUIT)
            score |= 1L << 1;

        /*
         * 13. **A LOOK MUST NOT MAKE THE PLAYBACK HOOK ADVANCE.**
         *     HC_SKIP is what tells a WH_JOURNALPLAYBACK filter that the
         *     event it supplied has been used, and a `PM_NOREMOVE` peek
         *     has not used it - so a kernel that skipped there would
         *     report a keystroke the caller never receives. 16.40 made
         *     HC_SKIP a separate call from HC_GETNEXT for exactly this
         *     reason one level in; 16.49 is where the same argument
         *     reached the call above it.
         *
         *     Two looks in a row have to report the SAME message, and
         *     the pump below has to still find everything - so this bit
         *     and the nine after it check each other.
         *
         *     **IT TOOK THREE READINGS TO SAY WHAT THIS TESTS AND TWO OF
         *     THEM WERE WRONG**, which is worth leaving here because
         *     both were plausible and both were killed by running the
         *     fault rather than by reading the code:
         *
         *     - it is NOT the hardware queue's PM_NOREMOVE, which is
         *       what the first version claimed, because **a playback
         *       hook suppresses the real queue entirely** - that is the
         *       hook's whole purpose, so from inside this pass the
         *       queue is unreachable;
         *     - and it was NOT the hook's either, until this moved,
         *       because **the pending quit is in front of both** and
         *       PeekMessage answers one before it looks at anything.
         *       Two looks therefore both returned the same WM_QUIT and
         *       the bit passed whatever the hook did.
         *
         *     With the quit taken above, a look reaches the hook and
         *     this is the hook's `remove_it`. What checks the queue's is
         *     `event_peek_selftest`, and what checks that PeekMessage
         *     calls it is a photograph - event.c says so.
         */
        {
            MSG16 a, b;

            if (PEEKMESSAGE(&a, 0, 0, 0, 0 /* PM_NOREMOVE */)
                && PEEKMESSAGE(&b, 0, 0, 0, 0)
                && a.message == b.message && a.wParam == b.wParam)
                score |= 1L << 12;
        }

        /*
         * **A PEEK THAT ANSWERS FALSE IS NOT THE END OF THE EVENTS.**
         * The keyboard filter swallows one of the three, and a swallowed
         * key is not a message - so that peek comes back with nothing
         * while the hook still has an event to supply. Breaking there
         * loses everything after the swallow, which is what the first
         * version of this did: it scored eleven of twelve and the one it
         * missed was the event AFTER the swallowed one.
         */
        for (i = 0; i < 8; i++) {
            if (!PEEKMESSAGE(&m, 0, 0, 0, 1 /* PM_REMOVE */)) continue;
            if (m.message == WM_QUIT) { quits++; continue; }
            if (m.message == WM_KEYDOWN && m.wParam == 'Q') {
                got_q = 1;
                q_lp = m.lParam;    /* kept, because a later peek
                                       overwrites the structure */
            }
            if (m.message == WM_KEYDOWN && m.wParam == 'Z') got_z = 1;
        }

        /*
         * And no SECOND quit turned up behind the first, which is what
         * the pump would see if taking one had not cleared it. Bit 1 is
         * already scored above, so this can only take it away.
         */
        if (quits) score &= ~(1L << 1);

        /* 3. The playback hook was ASKED, which is the direction no
         *    other hook here has: the system wanted an event from it. */
        if (jp_get > 0) score |= 1L << 2;

        /* 4. And told to advance once per event it supplied. */
        if (jp_skip > 0 && jp_skip <= jp_get) score |= 1L << 3;

        /* 5. 'Q' ARRIVED AS A MESSAGE, which is the whole milestone:
         *    an event this module invented reached PeekMessage. */
        if (got_q) score |= 1L << 4;

        /* 6. And its lParam carries the scan code the hook put in
         *    paramH, in the half a key message keeps one in. */
        if (got_q && ((q_lp >> 16) & 0xFF) != 0) score |= 1L << 5;

        /* 7. 'Z' DID NOT, because the keyboard filter swallowed it -
         *    and the filter SAW it, which is bit 8. Both halves are
         *    needed: a filter that ate everything would pass one. */
        if (!got_z) score |= 1L << 6;

        /* 8. The recorder was handed the key. */
        if (jr_key_q > 0) score |= 1L << 7;

        /* 9. And the swallowed one too, because a journal records what
         *    happened rather than what a program was allowed to see. */
        if (jr_key_z > 0 && kb_key_z > 0) score |= 1L << 8;

        /* 10. The scan code survived the round trip through the
         *     structure - written by the playback hook, read back by
         *     the kernel, handed to the recorder. */
        if (jr_q_ph == 0x1E) score |= 1L << 9;

        /* 11. The mouse move too, at the position it was given, which
         *     is the path a key message does not take. */
        if (jr_move > 0) score |= 1L << 10;

        /* 12. The keyboard filter saw 'Q' and did not swallow it. */
        if (kb_key_q > 0) score |= 1L << 11;

        /* 1. The chain held all three, and does not hold one twice:
         *    the second unhook of the same procedure has to be refused,
         *    which is the half that says the first one did something. */
        if (UNHOOKWINDOWSHOOK(1, (void __far *)ApiTestPlay)
            && UNHOOKWINDOWSHOOK(2, (void __far *)ApiTestKbd)
            && UNHOOKWINDOWSHOOK(0, (void __far *)ApiTestRecord)
            && !UNHOOKWINDOWSHOOK(1, (void __far *)ApiTestPlay))
            score |= 1L << 0;

        /* And put the convention back, as the header above says. */
        POSTQUITMESSAGE(0);
    }

    ENDDIALOG(hdlg, (int)score);
    return 1;
}

/*
 * **A MULTI-LINE EDIT, CHECKED BY ARITHMETIC ON KNOWN TEXT.**
 *
 * "one\r\ntwo\r\nthree" is fifteen characters and every answer below can
 * be worked out on paper from it: line 1 begins at 5, line 2 at 10,
 * character 5 is on line 1, and line 1 is three characters long because
 * the CRLF is not part of it. A control that counted the line break as
 * text, or that split on the CR as well as the LF, gets a different
 * number for every one of them.
 *
 * The control is made with CreateWindow rather than put in the template,
 * because that is how an application makes one: NOTEPAD's editing area
 * is a child of its own window and no dialog is involved. Five of the
 * 187 EDIT controls in the shipped desktop's dialogs are multi-line -
 * which is what 16.16's measurement says and would be an argument for not
 * bothering, if the ones that matter were in dialogs at all.
 */
int __far __pascal ApiTestMultiProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        long score = 0;
        WORD ed;
        char buf[64];

        (void)wp; (void)lp;

        ed = CREATEWINDOW(editclass, (const char __far *)0,
                          0x40000000L | 0x00000004L | 0x00000080L,
                          0, 0, 100, 60, hdlg, 4242, 0,
                          (void __far *)0);
        if (!ed) { ENDDIALOG(hdlg, 0); return 1; }
        score += 1;

        SETWINDOWTEXT(ed, threelines);

        /* Three lines, because there are two line breaks in it. */
        if (SENDMESSAGE(ed, EM_GETLINECOUNT, 0, 0L) == 3) score += 2;

        /* Where each one begins. A control that counted a CRLF as one
           character answers 4 and 8 here. */
        if (SENDMESSAGE(ed, EM_LINEINDEX, 1, 0L) == 5
            && SENDMESSAGE(ed, EM_LINEINDEX, 2, 0L) == 10) score += 4;

        /* And the way back. */
        if (SENDMESSAGE(ed, EM_LINEFROMCHAR, 5, 0L) == 1
            && SENDMESSAGE(ed, EM_LINEFROMCHAR, 12, 0L) == 2) score += 8;

        /* **THE LINE BREAK IS NOT PART OF THE LINE**, so line 1 is three
           characters rather than five. */
        if (SENDMESSAGE(ed, EM_LINELENGTH, 5, 0L) == 3
            && SENDMESSAGE(ed, EM_LINELENGTH, 10, 0L) == 5) score += 16;

        /*
         * **THE FIRST WORD OF THE BUFFER IS HOW MUCH ROOM THERE IS**,
         * which is the one thing about EM_GETLINE nobody guesses: the
         * caller writes the size into the buffer it hands over, and what
         * comes back is not NUL-terminated.
         */
        buf[0] = (char)sizeof(buf);
        buf[1] = 0;
        if (SENDMESSAGE(ed, EM_GETLINE, 1, (LONG)(char __far *)buf) == 3
            && buf[0] == 't' && buf[1] == 'w' && buf[2] == 'o') score += 32;

        /*
         * **THE TEXT OF AN EDIT CONTROL IS ITS WINDOW TEXT**, which is
         * 16.9's rule and does not stop being true because there are
         * several lines of it - so the whole thing comes back through
         * the general call, line breaks and all.
         */
        buf[0] = 0;
        if (GETWINDOWTEXT(ed, buf, sizeof(buf)) == 15
            && buf[3] == '\r' && buf[4] == '\n' && buf[14] == 'e') score += 64;

        /*
         * **AND THE BUFFER CAN BE HANDED OVER**, which is how NOTEPAD
         * loads a file: it allocates a block in its own local heap,
         * reads the file into it, and gives the control the handle. The
         * block has to be one the PROGRAM can lock, which is why the
         * answer is a local handle rather than an address.
         */
        {
            WORD got = (WORD)SENDMESSAGE(ed, EM_GETHANDLE, 0, 0L);
            const char *p = got ? (const char *)got : (const char *)0;

            if (p && p[0] == 'o' && p[5] == 't' && p[14] == 'e')
                score += 128;
            if (got) LOCALFREE(got);
        }

        {
            WORD h = LOCALALLOC(0, 8);
            char *p = h ? (char *)h : (char *)0;

            if (p) {
                p[0] = 'a'; p[1] = '\r'; p[2] = '\n'; p[3] = 'b';
                p[4] = 0;
                SENDMESSAGE(ed, EM_SETHANDLE, h, 0L);
                if (SENDMESSAGE(ed, EM_GETLINECOUNT, 0, 0L) == 2
                    && GETWINDOWTEXT(ed, buf, sizeof(buf)) == 4)
                    score += 256;
                LOCALFREE(h);
            }
        }

        /*
         * **SUBCLASSING ONE OF THIS KERNEL'S OWN CONTROLS AND CALLING
         * BACK HAS TO REACH THE CONTROL**, which until 16.49 it did not:
         * `GetWindowLong(GWL_WNDPROC)` hands a program the marker
         * `WNDPROC_NATIVE`, because a 64-bit function pointer does not
         * fit in a LONG - and `CallWindowProc` turned that marker into
         * **DefWindowProc**, on the recorded grounds that it "is what
         * USER did for a class it owned".
         *
         * That was wrong for every class USER owns: EDIT, BUTTON,
         * LISTBOX, COMBOBOX and STATIC each have a procedure of their
         * own. A program that subclassed one and passed a message back -
         * which is the ONLY reason to subclass anything - sent it to
         * DefWindowProc, so the control never saw it. CARDFILE
         * subclasses its card's edit and passes every key through, which
         * is why not one keystroke had ever reached a card.
         *
         * **THE MESSAGE HAS TO BE ONE ONLY THE EDIT ANSWERS**, which the
         * first version of this bit got wrong: it used WM_GETTEXTLENGTH,
         * and DefWindowProc answers that from the window text too - so
         * the broken version would have scored it. EM_GETLINECOUNT is
         * the discriminating one: the control says three and
         * DefWindowProc says nothing at all.
         */
        {
            long prev;

            SETWINDOWTEXT(ed, threelines);
            prev = GETWINDOWLONG(ed, -4 /* GWL_WNDPROC */);
            if (prev
                && CALLWINDOWPROC(prev, ed, EM_GETLINECOUNT, 0, 0L) == 3)
                score += 512;
        }

        DESTROYWINDOW(ed);

        ENDDIALOG(hdlg, (int)score);
        return 1;
    }

    return 0;
}

static long temp_name_check(void);

/*
 * **PROPERTIES, THE WINDOW LIST, AND THE DIRECTORY LISTING**, milestone
 * 16.21. Nine bits, and every answer below is arithmetic on a state this
 * pass sets up itself - there is no disk in it, deliberately: what
 * DlgDirSelect reads is whatever is selected in the list box, and a
 * check that put real filenames there would be checking the volume the
 * machine happened to boot with.
 */
int __far __pascal ApiTestPropProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        long score = 0;
        WORD lb;
        char buf[80];

        (void)wp; (void)lp;

        /* ---- properties ---------------------------------------- */

        if (SETPROP(hdlg, propone, 0x1234)
            && SETPROP(hdlg, proptwo, 0x5678)) score += 1;

        if (GETPROP(hdlg, propone) == 0x1234
            && GETPROP(hdlg, proptwo) == 0x5678) score += 2;

        /*
         * **A PROPERTY NAME IS CASE-INSENSITIVE**, which is not
         * decoration: a program that sets "Buffer" and reads "BUFFER"
         * is doing what the documentation allows, and a comparison that
         * is exact answers zero and looks like a missing property.
         */
        if (GETPROP(hdlg, propshout) == 0x1234) score += 4;

        /* Setting the same name again replaces rather than adding. */
        if (SETPROP(hdlg, propone, 0x4321)
            && GETPROP(hdlg, propone) == 0x4321) score += 8;

        /*
         * **RemoveProp RETURNS THE HANDLE**, because the system never
         * owned what the property pointed at and the program has to get
         * it back in order to free it. And it is gone afterwards.
         */
        if (REMOVEPROP(hdlg, propone) == 0x4321
            && GETPROP(hdlg, propone) == 0
            && REMOVEPROP(hdlg, propone) == 0) score += 16;

        /* ---- the window list ------------------------------------ */

        /*
         * **GW_CHILD IS A WINDOW AND GW_OWNER OF A CHILD IS NOT.** A
         * dialog is full of controls, so GW_CHILD must find one; a
         * control has a PARENT rather than an owner, and Windows kept
         * both in one field and told them apart by WS_CHILD.
         */
        {
            WORD kid = GETWINDOW(hdlg, GW_CHILD);
            WORD nxt = kid ? GETWINDOW(kid, GW_HWNDNEXT) : 0;

            if (kid && nxt && nxt != kid) score += 32;
            if (kid && GETWINDOW(kid, GW_OWNER) == 0
                && GETWINDOW(kid, GW_HWNDPREV) == 0) score += 64;
        }

        /* ---- the directory listing ------------------------------ */

        /*
         * **THE PATH SPECIFICATION IS MODIFIED IN PLACE**, and that is
         * the call's only output besides the list box: the directory is
         * consumed and what comes back is the file specification alone.
         * A caller uses it to know what the box is now showing.
         */
        {
            in_windir(buf, sizeof buf, "\\*.INI");

            if (DLGDIRLIST(hdlg, buf, IDD_LIST, 0, 0)
                && buf[0] == '*' && buf[1] == '.' && buf[2] == 'I'
                && buf[3] == 'N' && buf[4] == 'I' && buf[5] == 0)
                score += 128;
        }

        /*
         * **DlgDirSelect's ANSWER SAYS WHICH KIND OF THING WAS
         * SELECTED, NOT WHETHER IT WORKED**: TRUE for a directory or a
         * drive, and what it writes then ends in a backslash or a colon
         * ready to hand straight back to DlgDirList; FALSE for a plain
         * filename. A program that reads it as success opens the
         * directory it just double-clicked as a file.
         *
         * The entries are put there by this pass rather than read off a
         * disk, so the answer does not depend on what the machine
         * booted with.
         */
        lb = GETDLGITEM(hdlg, IDD_LIST);
        if (lb) {
            SENDMESSAGE(lb, LB_RESETCONTENT, 0, 0L);
            SENDMESSAGE(lb, LB_ADDSTRING, 0, (LONG)(const char __far *)brdir);
            SENDMESSAGE(lb, LB_ADDSTRING, 0, (LONG)(const char __far *)brdrv);
            SENDMESSAGE(lb, LB_ADDSTRING, 0, (LONG)(const char __far *)plain);

            /*
             * **AND THE INDEX IS LOOKED UP RATHER THAN ASSUMED**,
             * which cost a run: this list box has LBS_SORT, because
             * 47 of the shipped desktop's 59 do, so the three
             * entries are not in the order they were added -
             * "README.TXT" sorts before either bracket. A check that
             * selects index 0 is checking the sort.
             */
            buf[0] = 0;
            SENDMESSAGE(lb, LB_SETCURSEL,
                        (WORD)SENDMESSAGE(lb, LB_FINDSTRINGEXACT, 0xFFFF,
                                          (LONG)(const char __far *)brdir),
                        0L);
            if (DLGDIRSELECT(hdlg, buf, IDD_LIST)
                && buf[0] == 'S' && buf[1] == 'U' && buf[2] == 'B'
                && buf[3] == '\\' && buf[4] == 0) score += 256;

            buf[0] = 0;
            SENDMESSAGE(lb, LB_SETCURSEL,
                        (WORD)SENDMESSAGE(lb, LB_FINDSTRINGEXACT, 0xFFFF,
                                          (LONG)(const char __far *)brdrv),
                        0L);
            if (DLGDIRSELECT(hdlg, buf, IDD_LIST)
                && buf[0] == 'c' && buf[1] == ':' && buf[2] == 0) {
                buf[0] = 0;
                SENDMESSAGE(lb, LB_SETCURSEL,
                            (WORD)SENDMESSAGE(lb, LB_FINDSTRINGEXACT,
                                              0xFFFF,
                                              (LONG)(const char __far *)plain),
                            0L);
                if (!DLGDIRSELECT(hdlg, buf, IDD_LIST)
                    && buf[0] == 'R' && buf[6] == '.') score += 512;
            }
        }

        score += temp_name_check() << 10;

        ENDDIALOG(hdlg, (int)score);
        return 1;
    }

    return 0;
}

/*
 * **GetTempFileName, AND uUnique IS THE WHOLE CALL.** Anything but zero
 * says "build me the name for this number and create nothing", which is
 * what makes it safe to ask for from inside a boot self-check: a zero
 * would put a file on whatever disk the machine has.
 *
 * Seven of the twenty-four import it, which is the most of any single
 * entry point this kernel did not answer before 16.21.
 */
static long temp_name_check(void)
{
    char buf[80];
    long score = 0;
    int n;

    buf[0] = 0;
    n = GETTEMPFILENAME('C', tmpprefix, 0x0ABC, buf);

    /* The number it used is the number it was given. */
    if (n == 0x0ABC) score += 1;

    /* "C:\syd0ABC.TMP" - the drive, the prefix, the number in four hex
       digits, and the extension. **THE PREFIX IS USED AS GIVEN** -
       not uppercased, because that is what the documentation says and
       there is no capture here that says otherwise. At most three
       characters of it, which is what a caller sizes its buffer for. */
    if (buf[0] == 'C' && buf[1] == ':' && buf[2] == '\\'
        && buf[3] == 's' && buf[4] == 'y' && buf[5] == 'd'
        && buf[6] == '0' && buf[7] == 'A' && buf[8] == 'B' && buf[9] == 'C'
        && buf[10] == '.' && buf[11] == 'T' && buf[12] == 'M'
        && buf[13] == 'P' && buf[14] == 0) score += 2;

    return score;
}


/*
 * **REGIONS, FROM SIXTEEN-BIT CODE**, milestone 16.22. Fifteen bits.
 *
 * The algebra is checked in the kernel against a brute-force pixel grid
 * - see rgntest.c - so what this pass exists for is everything that
 * only a 1993 caller can reach: a RECT written back into the caller's
 * own memory, an array of POINTs read out of it, and a clip that
 * actually stops a pixel.
 *
 * The last of those is the one worth having. `SelectClipRgn` is the
 * only call here whose effect is invisible except by drawing, and the
 * check is a memory DC with two pixels in it: one inside the clip and
 * one outside, filled in a single PatBlt. A clip that is ignored paints
 * both; one that is off by the viewport origin paints neither.
 */
/*
 * Pass 15, milestone 16.23: the registration database, and the two calls
 * REGEDIT.EXE wanted beside it.
 *
 * **WHAT THIS REGISTERS IS TRUE**, which is the whole reason it is
 * shaped like this rather than like a scratch tree. A program that runs
 * on this machine registers itself and the file type it opens, exactly
 * as PBRUSH and SOUNDREC do at startup - so what REGEDIT.EXE lists
 * afterwards is a real association put there by a real program, rather
 * than data invented to make a screenshot. The branch is the shape read
 * out of PBRUSH's own data segment:
 *
 *      .API                          -> ApiTest
 *      ApiTest                       -> API test document
 *      ApiTest\shell\open\command    -> apitest.exe %1
 *
 * The scratch branch that is created and deleted is separate, and is
 * named so that it cannot be confused with the registration above.
 */
/*
 * Pass 16, milestone 16.24: a companion library, and the window questions
 * that came with it.
 *
 * **EVERY ONE OF THESE FOUR CALLS IS EVIDENCE THE LOADER DID ITS WORK**,
 * because they are STATIC imports: this module could not have started
 * at all unless `build/apidll.dll` was found, loaded, relocated, had its
 * entry point run and had four ordinals resolved against its entry
 * table. A check that merely called them would be checking arithmetic;
 * what makes them worth calling is which of the loader's steps each one
 * fails without.
 */
int __far __pascal ApiTestDllProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        long score = 0;
        char buf[32];
        WORD n0, n1;

        (void)wp; (void)lp;

        /* ---- the library ----------------------------------------- */

        /* An ordinal resolved against another module's entry table, and
           a call that went somewhere able to do arithmetic. */
        if (APIDLLADD(1000, 24) == 1024) score += 1;

        /*
         * **A STATIC IN THE LIBRARY, WHICH IS THE ONE THAT SAYS DS WAS
         * RIGHT.** Its entry point zeroes this counter and every call
         * increments it, so a library entered with a null data segment
         * faults before it can and one entered with somebody else's
         * writes into their memory. The COUNT is what makes it a check
         * rather than a read: it has to have moved by exactly one.
         */
        n0 = APIDLLCOUNT();
        APIDLLADD(1, 1);
        n1 = APIDLLCOUNT();
        if (n1 == (WORD)(n0 + 1)) score += 2;

        /*
         * **AND IT IS ONE INSTANCE, SHARED.** SINGLEDATA is the whole
         * difference between a library and an application, so the
         * instance the entry point was handed must be the library's own
         * DGROUP - not this program's, which is what a loader that
         * passed the caller's would give.
         */
        /*
         * **AND THE CHECK IS AGAINST THIS MODULE'S OWN DGROUP**, which
         * it was not until 16.27: it compared against
         * `GETMODULEHANDLE(NULL16)`, and Win16's GetModuleHandle reads a
         * far pointer whose high word is zero as an INSTANCE handle - so
         * a null one asks about instance zero and correctly answers
         * zero. The inequality was therefore satisfied by the library
         * having any instance at all, where what it means to say is that
         * the library's is not the CALLER'S. Twelfth time in this
         * project that the failing thing was the check.
         */
        if (APIDLLINST() && APIDLLINST() != self_inst) score += 4;

        /* A block out of the library's own local heap, which is what
           LocalInit had to exist for. */
        if (APIDLLHEAP()) score += 8;

        /*
         * **AND THE ONE CHECK ABOVE THAT COULD SEE A WRONG DATA
         * SEGMENT**, which is new in 16.33 because none of the others
         * could. Every check so far reads a static the library WROTE -
         * the call count, the instance, the heap - and a write and a
         * read that both go to the wrong segment agree with each other
         * perfectly. They all passed while this library's six exported
         * entries, and RECORDER.DLL's sixteen, were running with the
         * CALLER's data segment.
         *
         * `g_magic` is different because nothing writes it: it is in the
         * library's own DGROUP image, so reading it through anybody
         * else's data segment gives whatever that program keeps at the
         * same offset. See the prologue patch in neload.c, which is what
         * makes it 0x5A5A.
         */
        if (APIDLLMAGIC() == 0x5A5A) score += 4096;

        /* ---- what one window is to another ------------------------ */

        /* A control IS a descendant of the dialog, and the dialog is
           NOT a descendant of itself. */
        if (ISCHILD(hdlg, GETDLGITEM(hdlg, 101))) score += 16;
        if (!ISCHILD(hdlg, hdlg)) score += 32;

        /*
         * The class name, whose count EXCLUDES the terminator - the
         * opposite of what RegQueryValue answers with, which is why the
         * two are worth checking side by side.
         */
        buf[0] = 0;
        if (GETCLASSNAME(GETDLGITEM(hdlg, 101), buf, sizeof(buf)) == 6
            && buf[0] == 'B' && buf[6] == 0) score += 64;

        /* Truncated rather than refused, because that is what the
           caller has room for. */
        if (GETCLASSNAME(GETDLGITEM(hdlg, 101), buf, 4) == 3
            && buf[3] == 0) score += 128;

        /*
         * FlashWindow answers what the state WAS, which is how a
         * program that flashes until it is answered knows to stop.
         */
        if (!FLASHWINDOW(hdlg, 1) && FLASHWINDOW(hdlg, 0)) score += 256;

        /* And the double-click time is the number the shell itself
           hit-tests with - one measurement, one home. */
        if (GETDOUBLECLICKTIME() == 500) score += 512;
        SETDOUBLECLICKTIME(400);
        if (GETDOUBLECLICKTIME() == 400) score += 1024;
        SETDOUBLECLICKTIME(0);          /* zero puts the default back */
        if (GETDOUBLECLICKTIME() == 500) score += 2048;

        ENDDIALOG(hdlg, (int)score);
        return 1;
    }
    return 0;
}

int __far __pascal ApiTestRegProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        long score = 0;
        long hkey = 0, hsub = 0;
        long cb;
        char buf[64];

        (void)wp; (void)lp;

        /* ---- the real registration ------------------------------- */
        if (REGSETVALUE(HKEY_CLASSES_ROOT16, ".API", REG_SZ16,
                        "ApiTest", 7) == ERROR_SUCCESS16) score += 1;
        REGSETVALUE(HKEY_CLASSES_ROOT16, "ApiTest", REG_SZ16,
                    "API test document", 17);
        if (REGSETVALUE(HKEY_CLASSES_ROOT16, "ApiTest\\shell\\open\\command",
                        REG_SZ16, "apitest.exe %1", 14) == ERROR_SUCCESS16)
            score += 2;

        /*
         * **A KEY IS FOUND THROUGH A HANDLE OR THROUGH A PATH, AND THE
         * TWO HAVE TO AGREE.** Reading the association the long way -
         * open the class, then query a path under the handle - has to
         * give what the short way gives, or a program that keeps a
         * handle open across several queries reads somebody else's key.
         */
        cb = sizeof buf;
        buf[0] = 0;
        if (REGQUERYVALUE(HKEY_CLASSES_ROOT16, ".API", buf, &cb)
                == ERROR_SUCCESS16
            && cb == 8 && buf[0] == 'A' && buf[6] == 't' && buf[7] == 0)
            score += 4;     /* and the length COUNTS THE TERMINATOR */

        if (REGOPENKEY(HKEY_CLASSES_ROOT16, "ApiTest", &hkey)
                == ERROR_SUCCESS16 && hkey) score += 8;

        cb = sizeof buf;
        buf[0] = 0;
        if (REGQUERYVALUE(hkey, "shell\\open\\command", buf, &cb)
                == ERROR_SUCCESS16 && cb == 15 && buf[0] == 'a')
            score += 16;

        /* The ancestors the API never mentioned are there, which is
           what makes REGEDIT's tree have a middle. */
        if (REGOPENKEY(hkey, "shell", &hsub) == ERROR_SUCCESS16 && hsub)
            score += 32;
        REGCLOSEKEY(hsub);

        /* And a key nobody registered is refused rather than empty. */
        hsub = 0;
        if (REGOPENKEY(hkey, "print", &hsub) != ERROR_SUCCESS16 && !hsub)
            score += 64;

        /* Enumeration is IMMEDIATE children: `shell`, and not
           `shell\open`. */
        buf[0] = 0;
        if (REGENUMKEY(hkey, 0, buf, sizeof buf) == ERROR_SUCCESS16
            && buf[0] == 's' && buf[5] == 0) score += 128;
        if (REGENUMKEY(hkey, 1, buf, sizeof buf) != ERROR_SUCCESS16)
            score += 256;

        REGCLOSEKEY(hkey);

        /* ---- the scratch branch, created and taken away ----------- */
        hkey = 0;
        if (REGCREATEKEY(HKEY_CLASSES_ROOT16, "ApiScratch\\a\\b", &hkey)
                == ERROR_SUCCESS16 && hkey) score += 512;
        REGCLOSEKEY(hkey);

        if (REGSETVALUE(HKEY_CLASSES_ROOT16, "ApiScratch\\a", REG_SZ16,
                        "value", 5) == ERROR_SUCCESS16) score += 1024;

        /* **A 16-BIT DELETE TAKES THE SUBKEYS WITH IT**, where NT's
           refuses a key that has any. */
        if (REGDELETEKEY(HKEY_CLASSES_ROOT16, "ApiScratch")
                == ERROR_SUCCESS16) score += 2048;
        hkey = 0;
        if (REGOPENKEY(HKEY_CLASSES_ROOT16, "ApiScratch\\a\\b", &hkey)
                != ERROR_SUCCESS16) score += 4096;

        /* ---- the two REGEDIT wanted beside the seven ------------- */

        /*
         * wvsprintf's argument block is laid out exactly as wsprintf's
         * stack is: a WORD per %d, a far pointer per %s, in order. This
         * is how the applications that want it build a key path -
         * `%s\protocol\StdFileEditing\verb\%d` - which is why the call
         * that formats the path and the ones that look it up arrived in
         * one milestone.
         */
        {
            struct { const char __far *cls; int n; } args;
            char out[64];

            args.cls = "ApiTest";
            args.n   = 1;
            out[0] = 0;
            if (WVSPRINTF(out, "%s\\protocol\\StdFileEditing\\verb\\%d",
                          &args) == 38
                && out[0] == 'A' && out[37] == '1') score += 8192;
        }

        {
            WORD dc = GETDC(hdlg);

            /* Put back what was there, which is what a program reads it
               for - so the check is that it round-trips rather than that
               it is any particular colour. */
            if (dc) {
                long was = GETTEXTCOLOR(dc);
                SETTEXTCOLOR(dc, 0x00123456L);
                if (GETTEXTCOLOR(dc) == 0x00123456L) score += 16384;
                SETTEXTCOLOR(dc, was);
                RELEASEDC(hdlg, dc);
            }
        }

        ENDDIALOG(hdlg, (int)score);
        return 1;
    }
    return 0;
}

int __far __pascal ApiTestRgnProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        long score = 0;
        WORD a, b, c;
        struct rect16 box;

        (void)wp; (void)lp;

        /* ---- the handle, and a box written into our memory -------- */
        a = CREATERECTRGN(10, 20, 40, 60);
        if (a) score += 1;

        box.left = box.top = box.right = box.bottom = 0;
        if (GETRGNBOX(a, &box) == SIMPLEREGION16
            && box.left == 10 && box.top == 20
            && box.right == 40 && box.bottom == 60) score += 2;

        /* ---- the operators, through the API ---------------------- */
        b = CREATERECTRGN(30, 40, 80, 90);
        c = CREATERECTRGN(0, 0, 1, 1);
        if (b && c) score += 4;

        if (COMBINERGN(c, a, b, RGN_AND16) == SIMPLEREGION16
            && GETRGNBOX(c, &box) == SIMPLEREGION16
            && box.left == 30 && box.top == 40
            && box.right == 40 && box.bottom == 60) score += 8;

        /* Two rectangles that do not touch are a COMPLEX region, which
           is how a caller knows there is more than one piece. */
        SETRECTRGN(b, 100, 100, 110, 110);
        if (COMBINERGN(c, a, b, RGN_OR16) == COMPLEXREGION16) score += 16;

        /* ---- the questions --------------------------------------- */
        if (PTINREGION(a, 20, 30) && !PTINREGION(a, 5, 30)
            && !PTINREGION(a, 40, 30)) score += 32;   /* right edge is out */

        box.left = 35; box.top = 50; box.right = 100; box.bottom = 100;
        if (RECTINREGION(a, &box)) {
            box.left = 60; box.right = 100;
            if (!RECTINREGION(a, &box)) score += 64;
        }

        SETRECTRGN(b, 10, 20, 40, 60);
        if (EQUALRGN(a, b)) {
            OFFSETRGN(b, 1, 0);
            if (!EQUALRGN(a, b)) score += 128;
        }

        /* SetRectRgn replaces in place: the handle is the same one. */
        if (SETRECTRGN(a, 0, 0, 5, 5) && GETRGNBOX(a, &box) == SIMPLEREGION16
            && box.right == 5) score += 256;

        /* ---- a polygon read out of the caller's own array --------- */
        {
            struct point16 tri[3];
            WORD t;

            tri[0].x = 0;  tri[0].y = 0;
            tri[1].x = 20; tri[1].y = 0;
            tri[2].x = 0;  tri[2].y = 20;

            t = CREATEPOLYGONRGN(tri, 3, ALTERNATE16);
            if (t) {
                /* Inside the triangle and outside it, on the same row -
                   which is what says the scan conversion ran rather than
                   the bounding box being filled in. */
                if (PTINREGION(t, 2, 15) && !PTINREGION(t, 15, 15))
                    score += 512;
                if (GETRGNBOX(t, &box) != RGN_ERROR16
                    && box.right == 20 && box.bottom == 20) score += 1024;
                DELETEOBJECT(t);
            }
        }

        /* ---- the clip, which is only visible by drawing ----------- */
        {
            WORD hdc = GETDC(hdlg);

            if (hdc) {
                WORD mdc = CREATECOMPATIBLEDC(hdc);
                WORD bm  = CREATECOMPATIBLEBITMAP(hdc, 4, 1);

                if (mdc && bm && SELECTOBJECT(mdc, bm)) {
                    WORD clip = CREATERECTRGN(0, 0, 2, 1);

                    score += 2048;

                    /* Everything white, then black over the whole row
                       with only the left half clipped in. */
                    PATBLT(mdc, 0, 0, 4, 1, WHITENESS);
                    SELECTCLIPRGN(mdc, clip);
                    PATBLT(mdc, 0, 0, 4, 1, BLACKNESS);

                    if (GETPIXEL(mdc, 0, 0) == 0L) score += 4096;

                    /*
                     * **GetPixel HONOURS THE CLIP AND ANSWERS
                     * CLR_INVALID**, which is right and is not what this
                     * check first asked for: it read pixel 3 expecting
                     * white and got -1, so the pass reported 24575 and
                     * the failing bit was the one bit that was working.
                     * Reading a clipped pixel reads the REFUSAL, not the
                     * colour - so the refusal is what to check while the
                     * clip is on, and the colour once it is off.
                     */
                    if (GETPIXEL(mdc, 3, 0) == -1L) score += 8192;

                    /* **A NULL REGION TAKES THE CLIP AWAY**, which is
                       how every caller puts one back - and the pixel
                       underneath is still white, because the clip is
                       what stopped BLACKNESS reaching it. */
                    SELECTCLIPRGN(mdc, 0);
                    if (GETPIXEL(mdc, 3, 0) == RGB16(255, 255, 255))
                        score += 16384;

                    if (clip) DELETEOBJECT(clip);
                    DELETEOBJECT(bm);
                    DELETEDC(mdc);
                }
                RELEASEDC(hdlg, hdc);
            }
        }

        if (a) DELETEOBJECT(a);
        if (b) DELETEOBJECT(b);
        if (c) DELETEOBJECT(c);

        ENDDIALOG(hdlg, (int)score);
        return 1;
    }

    return 0;
}

int __far __pascal ApiTestHookProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        long score = 0;
        char buf[32];
        WORD lib, menu;

        (void)wp; (void)lp;

        /* ---- the chain ------------------------------------------- */

        /*
         * **SetWindowsHook ANSWERS WITH WHAT WAS THERE BEFORE IT**, and
         * that value is how the chain is walked rather than a courtesy:
         * a filter is already installed, so a second install has to
         * hand the first one back.
         */
        {
            DWORD prev = SETWINDOWSHOOK(-1, (void __far *)ApiTestInner);

            if (prev == (DWORD)(void __far *)ApiTestFilter) score += 1;
            if (UNHOOKWINDOWSHOOK(-1, (void __far *)ApiTestInner))
                score += 2;
        }

        /* A hook this kernel does not implement is REFUSED rather than
           recorded and never called, which is what a program tests.
           WH_CBT was the example until Excel's Quick Preview needed it. */
        if (SETWINDOWSHOOK(10 /* WH_SHELL */,
                           (void __far *)ApiTestInner) == 0) score += 4;

        /* And DefHookProc reaches the next one THROUGH the pointer. */
        chain_next = (DWORD)(void __far *)ApiTestInner;
        inner_ran = 0;
        if (ApiTestFilter(0, 0, 0L) == 42L && inner_ran == 1) score += 8;

        /* With nothing below it, the answer is "not handled" rather
           than a call to address zero. */
        chain_next = 0;
        if (ApiTestFilter(0, 0, 0L) == 0L) score += 16;

        /* ---- loadable libraries ---------------------------------- */

        /*
         * COMMDLG is a module this kernel provides rather than a file
         * on a disk, and a module is what the distribution asks
         * LoadLibrary for. A handle below 32 is an error, which is what
         * every caller of the era tested.
         */
        lib = LOADLIBRARY(commdlgdll);
        if (lib >= 32) score += 32;
        if (GETPROCADDRESS(lib, opennamestr)) score += 64;

        /*
         * **THE HANDLE NAMES THE MODULE.** MessageBox is perfectly
         * findable - it is in USER - and must not be found through
         * COMMDLG's handle, or the handle is decoration.
         */
        if (GETPROCADDRESS(lib, msgboxstr) == 0) score += 128;
        FREELIBRARY(lib);

        /* A file that is not there is not there. */
        if (LOADLIBRARY(nosuchdll) < 32) score += 256;

        /* GetModuleHandle names something that is already there, and
           answers zero for something that never was. */
        if (GETMODULEHANDLE(userdll) && !GETMODULEHANDLE(nosuchdll))
            score += 512;

        /* ---- InsertMenu, which is about WHERE an item goes ------- */

        menu = CREATEMENU();
        if (menu) {
            /*
             * Append two and put one BETWEEN them. A version that
             * appended instead would answer TRUE and leave three items
             * as well, so the check has to be where the item landed -
             * which is what deleting by position afterwards says.
             */
            APPENDMENU(menu, 0, 101, first);
            APPENDMENU(menu, 0, 103, third);
            if (INSERTMENU(menu, 1, 0x0400 /* MF_BYPOSITION */, 102, second)
                && GETMENUITEMCOUNT(menu) == 3) score += 1024;

            if (DELETEMENU(menu, 1, 0x0400) && GETMENUITEMCOUNT(menu) == 2)
                score += 2048;
            DESTROYMENU(menu);
        }

        /* ---- where the system is --------------------------------- */

        buf[0] = 0;
        if (GETWINDOWSDIRECTORY(buf, sizeof(buf)) > 3
            && buf[1] == ':' && buf[2] == 92 /* backslash */) score += 4096;

        /* SetErrorMode answers the mode that was in force, which is the
           value a caller puts back afterwards. */
        SETERRORMODE(1);
        if (SETERRORMODE(0) == 1) score += 8192;

        ENDDIALOG(hdlg, (int)score);
        return 1;
    }

    return 0;
}

int __far __pascal ApiTestMapProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        long score = 0;
        WORD hdc;

        (void)wp; (void)lp;

        hdc = GETDC(hdlg);
        if (!hdc) { ENDDIALOG(hdlg, 0); return 1; }

        /* A fresh DC is MM_TEXT, one logical unit to the pixel. */
        if (GETMAPMODE(hdc) == 1) score += 1;

        /*
         * **EVERYTHING BELOW MEASURES A DIFFERENCE RATHER THAN A
         * POSITION**, and that is not tidiness: `GetDC(hwnd)` has
         * carried the window's client corner as its viewport origin
         * since 16.14, so a check written against absolute device
         * coordinates would be checking where this dialog happens to
         * be. Converting the origin and the test point together and
         * subtracting removes it - and removes any viewport origin a
         * later change might introduce.
         */
        {
            static const int mode[5] = { 4, 5, 6, 2, 3 };
            static const int inch[5] = { 100, 1000, 1440, 254, 2540 };
            int i, ok = 1, sign = 1;

            for (i = 0; i < 5; i++) {
                SETMAPMODE(hdc, mode[i]);
                pts[0] = 0;              pts[1] = 0;
                pts[2] = (short)inch[i]; pts[3] = (short)inch[i];
                if (!LPTODP(hdc, pts, 2)) { ok = 0; break; }
                if (pts[2] - pts[0] != 96) ok = 0;
                if (pts[3] - pts[1] != -96) sign = 0;   /* +y is UP */
            }
            if (ok) score += 2;
            if (sign) score += 4;
        }

        /* SetMapMode answers the mode that was in force, which is how a
           program puts one back. */
        SETMAPMODE(hdc, 1);
        if (SETMAPMODE(hdc, 6) == 1 && SETMAPMODE(hdc, 1) == 6) score += 8;

        /*
         * **A FIXED MODE IGNORES THE EXTENTS**, which is not an
         * omission: it is what makes MM_TWIPS mean twips. A version
         * that honoured them would let a program silently rescale a
         * mode whose whole purpose is a fixed scale.
         */
        SETMAPMODE(hdc, 6);
        SETWINDOWEXT(hdc, 7, 7);
        pts[0] = 0; pts[1] = 0; pts[2] = 1440; pts[3] = 0;
        LPTODP(hdc, pts, 2);
        if (pts[2] - pts[0] == 96) score += 16;

        /* MM_ANISOTROPIC is the one four of the six shipped users set,
           and it is the one where the program's own numbers decide. */
        SETMAPMODE(hdc, 8);
        SETWINDOWEXT(hdc, 1000, 1000);
        SETVIEWPORTEXT(hdc, 100, 50);
        pts[0] = 0; pts[1] = 0; pts[2] = 500; pts[3] = 500;
        LPTODP(hdc, pts, 2);
        if (pts[2] - pts[0] == 50 && pts[3] - pts[1] == 25) score += 32;

        /* And it comes home again, which is what says the two
           directions are inverses rather than merely both plausible. */
        if (DPTOLP(hdc, pts, 2) && pts[2] == 500 && pts[3] == 500
            && pts[0] == 0 && pts[1] == 0) score += 64;

        /*
         * **MM_ISOTROPIC EQUALISES THE TWO AXES AND THE SMALLER WINS.**
         * Asked for 100 across and 50 down over a 1000 by 1000 window,
         * both become 50 - so a circle stays a circle. A version that
         * let the larger win would make the picture too big for the
         * space it was given, which is the other thing this mode exists
         * to prevent.
         */
        SETMAPMODE(hdc, 7);
        SETWINDOWEXT(hdc, 1000, 1000);
        SETVIEWPORTEXT(hdc, 100, 50);
        pts[0] = 0; pts[1] = 0; pts[2] = 1000; pts[3] = 1000;
        LPTODP(hdc, pts, 2);
        if (pts[2] - pts[0] == 50 && pts[3] - pts[1] == 50) score += 128;

        /*
         * **THE WINDOW ORIGIN MATTERS IN MM_TEXT TOO.** MM_TEXT fixes
         * the extents at one apiece and says nothing about the origins,
         * so a program may scroll its own coordinate space with
         * SetWindowOrg without leaving the mode. The first version of
         * the transform here read `x + viewport` and was right only
         * because nothing in this kernel sets one - which is the shape
         * of every comment 16.14 had to correct.
         *
         * Checked by MOVING it: converting the same point before and
         * after has to differ by exactly what the origin moved.
         */
        SETMAPMODE(hdc, 1);
        SETWINDOWORG(hdc, 0, 0);
        pts[0] = 30; pts[1] = 50;
        LPTODP(hdc, pts, 1);
        SETWINDOWORG(hdc, 10, 20);
        pts[2] = 30; pts[3] = 50;
        /* **pts + 2, NOT pts + 1.** These are shorts and a POINT is
           two of them, so the second point starts at index 2 -
           `pts + 1` converts pts[1] and pts[2] as one point, which
           is a check that reads a plausible wrong number. */
        LPTODP(hdc, pts + 2, 1);
        if (pts[2] - pts[0] == -10 && pts[3] - pts[1] == -20) score += 256;
        SETWINDOWORG(hdc, 0, 0);

        /* The extents read back as they were set. */
        SETMAPMODE(hdc, 8);
        SETWINDOWEXT(hdc, 321, 654);
        if (GETWINDOWEXT(hdc) == 0x028E0141L) score += 512;
        SETVIEWPORTEXT(hdc, 12, 34);
        if (GETVIEWPORTEXT(hdc) == 0x0022000CL) score += 1024;

        /*
         * **SaveDC HAS TO CARRY THE MAPPING**, or a program that saves,
         * changes mode to draw one thing and restores comes back
         * drawing at the wrong scale - and comes back silently, which
         * is the failure shape this project keeps meeting.
         */
        {
            int saved = SAVEDC(hdc);

            SETMAPMODE(hdc, 6);
            RESTOREDC(hdc, saved);
            if (GETMAPMODE(hdc) == 8 && GETWINDOWEXT(hdc) == 0x028E0141L)
                score += 2048;
        }

        /* MulDiv rounds to nearest rather than truncating, which is the
           difference between a page that comes home and one that drifts
           half a pixel towards the origin at every conversion. */
        if (MULDIV(10, 3, 4) == 8 && MULDIV(-10, 3, 4) == -8) score += 4096;

        /* And a zero divisor answers what the documentation says rather
           than faulting, because a program asks it that. */
        if (MULDIV(1, 1, 0) == -32768) score += 8192;

        RELEASEDC(hdlg, hdc);

        ENDDIALOG(hdlg, (int)score);
        return 1;
    }

    return 0;
}

int __far __pascal ApiTestShellProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        char buf[64];
        WORD menu, ic;

        (void)wp; (void)lp;

        /* ---- GetFileTitle --------------------------------------- */

        buf[0] = 0;
        if (GETFILETITLE(longpath, buf, sizeof(buf)) == 0
            && buf[0] == 'F' && buf[4] == '.' && buf[7] == 'T')
            score += 1;

        /*
         * **A DRIVE LETTER IS A SEPARATOR TOO.** "D:README" has no
         * backslash in it at all and the title is still README, which a
         * version looking only for a backslash gets wrong by two
         * characters - and gets wrong in a way that still returns a
         * plausible string.
         */
        buf[0] = 0;
        if (GETFILETITLE(barepath, buf, sizeof(buf)) == 0
            && buf[0] == 'R' && buf[5] == 'E' && buf[6] == 0)
            score += 2;

        /* Too small a buffer reports what it NEEDED rather than
           truncating, which is how a caller sizes one. */
        if (GETFILETITLE(longpath, buf, 3) == 9) score += 4;

        /* Nobody has failed, so the error is zero - which is also what
           the user pressing Cancel leaves behind, and is not an error. */
        if (COMMDLGEXTENDEDERROR() == 0) score += 8;

        /* ---- drag and drop, as far as it goes with nobody here --- */

        /*
         * DragAcceptFiles is a flag on a window and answers nothing, so
         * what is checked is that both directions of it leave the
         * window intact. Reading a drop is checked in the kernel - see
         * the note in apitest.lnk.
         */
        DRAGACCEPTFILES(hdlg, 1);
        DRAGACCEPTFILES(hdlg, 0);
        if (ISWINDOW(hdlg)) score += 16;

        /* ---- ChangeMenu, the Windows 2.x call ------------------- */

        menu = CREATEMENU();
        if (menu) {
            score += 32;

            /* MF_APPEND is 0x100, and the count is what says it
               landed - a call that answered TRUE and did nothing would
               pass a check that only read the return value. */
            if (CHANGEMENU(menu, 0, added, 1234, 0x0100)
                && GETMENUITEMCOUNT(menu) == 1) score += 64;

            /* MF_DELETE is 0x200, naming the item by its id. */
            if (CHANGEMENU(menu, 1234, (const char __far *)0, 0, 0x0200)
                && GETMENUITEMCOUNT(menu) == 0) score += 128;

            /*
             * **MF_INSERT IS ZERO, SO NAMING NO ACTION MEANS INSERT**,
             * and 16.19 is where that stopped being a refusal: this
             * checked that ChangeMenu REFUSED an insert, because doing
             * one as an append puts the item in the wrong place. With
             * InsertMenu underneath it the answer changed, and a check
             * that asserts the old behaviour has to change with it -
             * which is 12.19's rule, that a failing check may be the
             * thing that is wrong.
             */
            if (CHANGEMENU(menu, 0, added, 1235, 0x0400)
                && GETMENUITEMCOUNT(menu) == 1) score += 256;

            DESTROYMENU(menu);
        }

        /* ---- CreateIC ------------------------------------------- */

        /*
         * An information context is a DC to ask rather than to draw on,
         * so what is checked is that it ANSWERS: a program asks one how
         * wide its text will be, and zero is what it must not get.
         */
        ic = CREATEIC(display, (const char __far *)0,
                      (const char __far *)0, (const void __far *)0);
        if (ic) {
            score += 512;
            if (GETDEVICECAPS(ic, 8) > 0        /* HORZRES  */
                && GETDEVICECAPS(ic, 12) > 0)   /* BITSPIXEL */
                score += 1024;
            DELETEDC(ic);
        }

        /*
         * **ELEVEN BITS, AND THE PASS ANSWERS ELEVEN BITS.** Its
         * neighbours answer 32767 because they have fifteen things to
         * say; padding this one up to match would be a number it did
         * not earn, which is the one thing a check must never report.
         * The class dialog already answers 255 for the same reason.
         */
        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/* ---- icons that are objects, milestone 16.27 ------------------------
 *
 * **WHAT THIS CHECKS THAT THE KERNEL CANNOT** is that a 1993 program's
 * LoadIcon reaches its own module's resources. `APITESTICON` was built
 * from a .ICO this project generates into a GROUP DIRECTORY and two
 * images by Open Watcom's own resource compiler, so the two-level walk
 * is done over bytes nobody here arranged - which is 16.4's argument for
 * using the vendor's tools wherever the FORMAT is the thing being read,
 * and the opposite of the one 16.14 made for `mkdib.py`, where what was
 * being checked was a header form a resource compiler is free to
 * normalise away.
 *
 * Every answer below can be worked out on paper from `tools/mkico.py`:
 * four navy pixels in the top-left corner, one green in the top-right,
 * one dark red in the bottom-left, a two-by-two INVERT block in the
 * middle, and transparent everywhere else.
 *
 * **THE THREE COLOURED MARKS ARE SINGLE PIXELS IN THREE DIFFERENT
 * CORNERS ON PURPOSE.** A reader one row or one column out loses one of
 * them and keeps the others; a reader that undid the bottom-up storage
 * of the colours and not of the mask, or the other way round, keeps all
 * three and puts them in the wrong places. A solid block in the middle
 * would hide every one of those.
 */

/* The three, as a COLORREF - 0x00bbggrr, which is the trap the
   milestone 4 gotchas record and the reason these are written out
   rather than built with RGB(). */
#define ICO_NAVY   0x00800000L    /* RGB(0x00, 0x00, 0x80) */
#define ICO_GREEN  0x00008000L    /* RGB(0x00, 0x80, 0x00) */
#define ICO_RED    0x00000080L    /* RGB(0x80, 0x00, 0x00) */

/*
 * What the surface holds before the icon goes on it, and its inverse.
 * Chosen to have DIFFERENT bits in every channel, which is the rule 16.15
 * recorded for the raster operations and which matters here for the
 * same reason: a fill of black or white makes the transparent and the
 * invert checks agree with each other by accident.
 */
#define ICO_BACK   0x00123456L
#define ICO_FLIP   0x00EDCBA9L

static const char iconname[] = "APITESTICON";
static const char noicon[]   = "NOSUCHICON";

/* Hoisted here from the paint pass, which is where they were first
   needed and is now not the first place. */
#define WS_CHILD16      0x40000000L
#define WS_VISIBLE16    0x10000000L

/* ------------------------------------------------------------------ */
/* Milestone 16.34: the cursor a class names.                          */
/* ------------------------------------------------------------------ */

static const char curname[]  = "APITESTCUR";
static const char curcls[]   = "ApiTestCurCls";
static const char curchild[] = "ApiTestCurKid";

/*
 * Two classes, one with a cursor and one without, so that the CHILD
 * pass means something: a child whose class names no cursor has to end
 * up with its PARENT's, which is how one shape on a dialog covers every
 * control in it.
 */
static WORD cur_loaded;         /* what LoadCursor gave us             */

/*
 * **A PARENT CLAIMS WM_SETCURSOR BY HANDLING IT**, which is the whole
 * point of DefWindowProc forwarding one up the chain: it is how a
 * program puts a wait cursor over a window and everything in it
 * without registering the shape on each child's class. The flag is off
 * for every check but the last, so that the same two windows serve
 * both halves.
 */
static WORD cur_claim;

long __far __pascal ApiTestCurWndProc(WORD hwnd, WORD msg, WORD wp, LONG lp)
{
    if (msg == 0x0020 /* WM_SETCURSOR */ && cur_claim && hwnd == cur_claim) {
        SETCURSOR(cur_loaded);
        return 1;
    }
    return DEFWINDOWPROC(hwnd, msg, wp, lp);
}

#define WM_SETCURSOR16  0x0020
#define HTCLIENT16      1
#define HTCAPTION16     2
#define GCW_HCURSOR16   (-12)
#define IDC_ARROW16     32512L

/* MAKELONG(hit test, the message that prompted it), which is what the
   system puts in WM_SETCURSOR's lParam. */
#define SETCUR_LP(ht)   (((LONG)0x0200 << 16) | (WORD)(ht))

int __far __pascal ApiTestCurProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        long score = 0;
        WORD inst = GETWINDOWWORD(hdlg, GWW_HINSTANCE);
        WORD arrow, mine, parent, kid;

        (void)wp; (void)lp;

        /*
         * 1. A PREDEFINED cursor still answers, which is what every
         *    WNDCLASS in the world asks for and what must not have
         *    broken on the way to reading a resource.
         */
        arrow = LOADCURSOR(0, IDC_ARROW16);
        if (arrow) score += 1;

        /*
         * 2. **THE MODULE'S OWN, BY NAME, AND IT IS NOT THE ARROW** -
         *    which is the bit that says a RESOURCE was read rather than
         *    the fallback handed back, and it is the trap the generated
         *    .CUR exists for: `wrc` puts the hotspot in two words in
         *    FRONT of the DIB, so a reader that does not step over them
         *    parses a header size of 5, refuses, and lands here with
         *    the arrow.
         */
        mine = LOADCURSOR(inst, (DWORD)(const char __far *)curname);
        cur_loaded = mine;
        if (mine && mine != arrow) score += 2;

        /*
         * 3. A name that is not there FALLS BACK rather than failing.
         *    A program handed zero has no pointer at all, and the
         *    system arrow is what its class would have got anyway.
         */
        if (LOADCURSOR(inst, (DWORD)(const char __far *)noicon) == arrow)
            score += 4;

        if (!mine) { ENDDIALOG(hdlg, (int)score); return 1; }

        /*
         * 4 and 5. **SetCursor ANSWERS WITH WHAT IT REPLACED**, which
         *    is how a WM_SETCURSOR handler puts back what it found.
         *    Checked in both directions, because a version returning
         *    the NEW shape is self-consistent and would pass one.
         */
        if (SETCURSOR(mine) == arrow) score += 8;
        if (SETCURSOR(arrow) == mine) score += 16;

        /*
         * 6 and 7. **ShowCursor IS A COUNT AND NOT A FLAG**: hiding
         *    twice needs showing twice, and the count is what a program
         *    reads to find out where it stands. Left at zero, which is
         *    where it was found.
         */
        if (SHOWCURSOR(0) == -1 && SHOWCURSOR(0) == -2) score += 32;
        if (SHOWCURSOR(1) == -1 && SHOWCURSOR(1) == 0)  score += 64;

        /* Two classes: one naming the cursor, one naming none. */
        wc.style         = 0;
        wc.lpfnWndProc   = (void __far *)ApiTestCurWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = 0;
        wc.hIcon         = 0;
        wc.hCursor       = mine;
        wc.hbrBackground = 0;
        wc.lpszMenuName  = (const char __far *)NULL16;
        wc.lpszClassName = curcls;
        REGISTERCLASS(&wc);

        wc.hCursor       = 0;
        wc.lpszClassName = curchild;
        REGISTERCLASS(&wc);

        parent = CREATEWINDOW(curcls, (const char __far *)0,
                              WS_CHILD16 | WS_VISIBLE16, 4, 4, 120, 60,
                              hdlg, 4601, 0, NULL16);
        kid = parent ? CREATEWINDOW(curchild, (const char __far *)0,
                                    WS_CHILD16 | WS_VISIBLE16,
                                    0, 0, 40, 20,
                                    parent, 4602, 0, NULL16) : 0;
        if (!parent || !kid) { ENDDIALOG(hdlg, (int)score); return 1; }

        /*
         * 8. **THE CLASS KEEPS THE CURSOR**, which `window.c` has done
         *    since 16.1 under a comment saying nothing read it. Reading
         *    it back is what a program that sets one and asks for it
         *    later does, and it is the same pairing 16.27 made for the
         *    class ICON one field along.
         */
        if ((WORD)GETCLASSWORD(parent, GCW_HCURSOR16) == mine) score += 128;

        /* 9. And the child's class really names none, so bit 11 below
              is the parent's doing rather than the child's. */
        if (GETCLASSWORD(kid, GCW_HCURSOR16) == 0) score += 256;

        /*
         * 10. **WM_SETCURSOR IS WHAT PUTS IT ON THE SCREEN.** The
         *     system sends it before every mouse message and
         *     DefWindowProc answers with the class's own - so sending
         *     one by hand and asking SetCursor what it replaced is the
         *     whole of that path, checked without anybody to move a
         *     mouse. 16.19 recorded that a boot check cannot reach a
         *     modal loop's filter; this one CAN be reached, because the
         *     message is the interface rather than the mouse.
         */
        SETCURSOR(arrow);
        SENDMESSAGE(parent, WM_SETCURSOR16, parent, SETCUR_LP(HTCLIENT16));
        if (SETCURSOR(arrow) == mine) score += 512;

        /*
         * 11. **ONLY THE CLIENT AREA IS THE PROGRAM'S.** A caption, a
         *     border or a scroll bar belongs to the system and gets the
         *     system arrow - which is what stops a paint program's
         *     crosshair appearing over its own title bar.
         */
        SETCURSOR(mine);
        SENDMESSAGE(parent, WM_SETCURSOR16, parent, SETCUR_LP(HTCAPTION16));
        if (SETCURSOR(arrow) == arrow) score += 1024;

        /*
         * 12. **AND A PARENT THAT HANDLES IT WINS.** With the window
         *     procedure above claiming the message for `parent`, the
         *     child's own class is never consulted - which is the only
         *     thing the forwarding is FOR, now that the default answer
         *     comes from wParam and reaches the right class whatever
         *     the message walked through.
         *
         *     Without it the child's class names no cursor and the
         *     answer would be the arrow, so this bit cannot be true by
         *     accident.
         */
        cur_claim = parent;
        SETCURSOR(arrow);
        SENDMESSAGE(kid, WM_SETCURSOR16, kid, SETCUR_LP(HTCLIENT16));
        if (SETCURSOR(arrow) == mine) score += 2048;
        cur_claim = 0;

        DESTROYWINDOW(kid);
        DESTROYWINDOW(parent);

        ENDDIALOG(hdlg, (int)score);
        return 1;
    }
    return 0;
}

int __far __pascal ApiTestIconProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        long score = 0;
        WORD inst = GETWINDOWWORD(hdlg, GWW_HINSTANCE);
        WORD ico, copy, stock;
        WORD hdc, mem, bm, old, br;
        struct rect16 rc;

        (void)wp; (void)lp;

        /*
         * **THE INSTANCE IS THE DIALOG'S OWN**, and a window did not
         * know its module until 16.27. It is what makes the resource
         * findable at all, so every check below rests on this one.
         */
        if (inst && inst == self_inst) score += 1;

        /* A PREDEFINED icon still answers, which is what a WNDCLASS
           asks for and what must not have broken. */
        stock = LOADICON(0, 32512L /* IDI_APPLICATION */);
        if (stock) score += 2;

        /* The module's own, BY NAME - and it is NOT the stock one,
           which is the bit that says a resource was read rather than
           the fallback handed back. */
        ico = LOADICON(inst, (DWORD)(const char __far *)iconname);
        if (ico && ico != stock) score += 4;

        /*
         * A name that is not there FALLS BACK rather than failing. A
         * program handed zero draws nothing at all, and a plain icon is
         * better than a hole in somebody's desktop.
         */
        if (LOADICON(inst, (DWORD)(const char __far *)noicon) == stock)
            score += 8;

        if (!ico) { ENDDIALOG(hdlg, (int)score); return 1; }

        /* CopyIcon is a second object rather than a second name for the
           first, which is the whole of what it promises. */
        copy = COPYICON(inst, ico);
        if (copy && copy != ico) score += 16;

        hdc = GETDC(hdlg);
        mem = hdc ? CREATECOMPATIBLEDC(hdc) : 0;
        bm  = hdc ? CREATECOMPATIBLEBITMAP(hdc, 32, 32) : 0;
        old = (mem && bm) ? SELECTOBJECT(mem, bm) : 0;
        br  = CREATESOLIDBRUSH(ICO_BACK);

        if (!old) {
            if (hdc) RELEASEDC(hdlg, hdc);
            ENDDIALOG(hdlg, (int)score);
            return 1;
        }

        /*
         * **A DESTROYED HANDLE IS GONE, AND A STOCK ONE IS NOT.**
         * DestroyIcon answers TRUE for a stock icon the way DeleteObject
         * does for a stock brush - reporting a failure for something the
         * program did correctly would be the wrong answer - so the only
         * way to tell the two apart is to USE them afterwards. The copy
         * must stop drawing and the stock one must not.
         */
        if (copy && DESTROYICON(copy) && !DRAWICON(mem, 0, 0, copy))
            score += 32;
        if (DESTROYICON(stock) && DRAWICON(mem, 0, 0, stock)) score += 64;

        SETRECT(&rc, 0, 0, 32, 32);
        FILLRECT(mem, &rc, br);
        DRAWICON(mem, 0, 0, ico);

        /* The block, and the two pixels just outside it - which is what
           says it is four wide and four tall rather than five. */
        if (GETPIXEL(mem, 0, 0) == ICO_NAVY
            && GETPIXEL(mem, 3, 3) == ICO_NAVY
            && GETPIXEL(mem, 4, 0) == ICO_BACK
            && GETPIXEL(mem, 0, 4) == ICO_BACK) score += 128;

        /* The two opposite corners, in two different colours: the rows
           and the columns are each right way up, and independently. */
        if (GETPIXEL(mem, 31, 0) == ICO_GREEN
            && GETPIXEL(mem, 0, 31) == ICO_RED) score += 256;

        /* Transparent leaves what was underneath. A reader that took
           the mask the other way round would have this at black. */
        if (GETPIXEL(mem, 16, 8) == ICO_BACK) score += 512;

        /*
         * **AND THE THIRD STATE**: mask set with a non-zero colour
         * INVERTS what is under it, which is how a hollow cursor stays
         * visible over anything. Twelve icons in the whole 3.11
         * distribution use it, and a reader that treated it as
         * transparent would leave the fill here.
         */
        if (GETPIXEL(mem, 14, 14) == ICO_FLIP
            && GETPIXEL(mem, 15, 15) == ICO_FLIP) score += 1024;

        /*
         * **AND THE COLOURS ARE WHAT SAY THE DEEPER IMAGE WAS TAKEN.**
         * The file holds a black-and-white version FIRST and a
         * sixteen-colour one second, so a chooser that took the first
         * entry rather than comparing depths would have drawn every one
         * of those pixels white. Several checks above would fail; this
         * bit is the one that names the reason.
         */
        if (GETPIXEL(mem, 0, 0) != 0x00FFFFFFL) score += 2048;

        SELECTOBJECT(mem, old);
        DELETEOBJECT(bm);
        DELETEOBJECT(br);
        DELETEDC(mem);
        RELEASEDC(hdlg, hdc);

        DESTROYICON(ico);

        ENDDIALOG(hdlg, (int)score);
        return 1;
    }

    return 0;
}

/* ---- the waveform output device, milestone 16.28 --------------------
 *
 * Fourteen bits, and every one of them is true whether or not this
 * machine has a sound card - which is not a dodge, it is a stronger
 * statement than either branch alone. **THE DEVICE HAS TO BEHAVE
 * CONSISTENTLY WITH THE CENSUS IT PUBLISHED**: a machine that says it
 * has no output device and then opens one, or says it has one and then
 * refuses, fails this pass. `waveOutGetNumDevs` is what five of the
 * seven binaries that import it ask and nothing else, so what it
 * answers had better mean something.
 *
 * What is NOT here is the completion, and the reason is structural
 * rather than an omission: a buffer is handed back from the MESSAGE
 * LOOP, and a dialog procedure runs inside `WM_INITDIALOG` with nothing
 * pumping. So this pass sees a device that has finished with a buffer
 * and has not been able to say so - which is the same split wave.c's
 * own check proves from the other side, and check 12 is that.
 */

static TWAVEHDR   whdr;
static TPCMWAVEFORMAT wfmt;
static TWAVEOUTCAPS   wcaps;
static TMMTIME        wmmt;
static char           wtext[64];
static unsigned char  wdata[256];

int __far __pascal ApiTestWaveProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        int have;
        WORD h = 0;
        WORD want;
        int i;

        (void)wp; (void)lp;

        /*
         * 1. **THE STRUCTURES ARE THE SIZES BOTH SIDES THINK THEY ARE.**
         *    A compile-time assertion cannot be made here without
         *    changing what this module is, so it is checked at runtime -
         *    and everything after it would pass for the wrong reason if
         *    this failed. PCMWAVEFORMAT is the one that catches a
         *    compiler that padded: it is WAVEFORMAT's fourteen bytes and
         *    one more word, which lands on an odd boundary.
         */
        if (sizeof(TWAVEHDR) == 32 && sizeof(TWAVEFORMAT) == 14
            && sizeof(TPCMWAVEFORMAT) == 16 && sizeof(TWAVEOUTCAPS) == 48)
            score += 1;

        have = WAVEOUTGETNUMDEVS() != 0;

        /*
         * 2. The census. At most one waveform output device, and a MIDI
         *    synthesiser exactly when there is one - it plays through the
         *    same card (milestone 29). No capture path and no auxiliary
         *    line: an input device that answered one would be a Record
         *    button that does nothing.
         */
        if (WAVEOUTGETNUMDEVS() <= 1 && WAVEINGETNUMDEVS() == 0
            && MIDIOUTGETNUMDEVS() == WAVEOUTGETNUMDEVS()
            && MIDIINGETNUMDEVS() == 0
            && AUXGETNUMDEVS() == 0 && MMSYSTEMGETVERSION() == 0x030A)
            score += 2;

        /*
         * 3. **timeGetTime AND GetTickCount ARE ONE CLOCK.** Both are
         *    milliseconds since the system started, so two numbers for
         *    one measurement is how the one nobody reads drifts - the
         *    rule GetSystemMetrics has followed since 16.6. They are
         *    read as close together as two calls can be and have to
         *    agree to within a tick.
         */
        {
            DWORD a = GETTICKCOUNT();
            DWORD b = TIMEGETTIME();
            DWORD d = (b > a) ? b - a : a - b;

            if (a != 0 && d <= 20) score += 4;
        }

        /*
         * 4. The capabilities, if there is a device to have any: every
         *    format, because snd.c resamples and the eight-bit case is
         *    converted, and a name the driver chose rather than an
         *    empty string. And a device that is not there is refused
         *    whether or not a card is present.
         */
        wcaps.wChannels = 0;
        wcaps.dwFormats = 0;
        wcaps.szPname[0] = 0;
        want = have ? MMSYSERR_NOERROR : MMSYSERR_NODRIVER;
        if (WAVEOUTGETDEVCAPS(0, &wcaps, sizeof(wcaps)) == want
            && (!have || (wcaps.wChannels == 2
                          && wcaps.dwFormats == WAVE_FORMAT_ALL
                          && wcaps.szPname[0] != 0
                          && wcaps.dwSupport == 0))
            && WAVEOUTGETDEVCAPS(7, &wcaps, sizeof(wcaps))
               == MMSYSERR_BADDEVICEID)
            score += 8;

        /*
         * 5. The error text a program shows the user. A defined code
         *    answers, and one nobody defined is refused rather than
         *    given an invented sentence.
         */
        wtext[0] = 0;
        if (WAVEOUTGETERRORTEXT(WAVERR_UNPREPARED, wtext, sizeof(wtext))
            == MMSYSERR_NOERROR && wtext[0] == 'T'
            && WAVEOUTGETERRORTEXT(99, wtext, sizeof(wtext))
               == MMSYSERR_BADERRNUM)
            score += 16;

        /*
         * 6. **waveIn IS A REFUSAL AND SAYS WHICH KIND.** ac97.c is
         *    playback only, so there is no device to open - and a
         *    waveIn that opened and delivered silence would be a
         *    recording that looks like it worked.
         */
        if (WAVEINOPEN(&h, 0, &wfmt, 0, 0, 0) == MMSYSERR_NODRIVER
            && WAVEINGETDEVCAPS(0, &wcaps, sizeof(wcaps))
               == MMSYSERR_BADDEVICEID
            && WAVEINCLOSE(1) == MMSYSERR_INVALHANDLE)
            score += 32;

        /* Eight-bit mono, which is also the case that needs
           converting on the way to the mixer. */
        wfmt.wf.wFormatTag      = WAVE_FORMAT_PCM;
        wfmt.wf.nChannels       = 1;
        wfmt.wf.nSamplesPerSec  = 11025;
        wfmt.wf.nAvgBytesPerSec = 11025;
        wfmt.wf.nBlockAlign     = 1;
        wfmt.wBitsPerSample     = 8;

        /*
         * 7. **WAVE_FORMAT_QUERY OPENS NOTHING**, which is how a
         *    program asks "could you play this" without committing.
         *    The handle is left alone, so it is still zero afterwards -
         *    a query that allocated a device would leak one per
         *    question.
         */
        h = 0;
        want = have ? MMSYSERR_NOERROR : MMSYSERR_NODRIVER;
        if (WAVEOUTOPEN(&h, WAVE_MAPPER, &wfmt, 0, 0, WAVE_FORMAT_QUERY)
            == want && h == 0)
            score += 64;

        /*
         * 8. A format that cannot be played is refused as
         *    WAVERR_BADFORMAT rather than generically, because that is
         *    the number waveOutGetErrorText turns into a sentence.
         *    Three ways to be wrong, and a device id that is not there
         *    is a fourth and different one.
         */
        {
            int bad = 0;

            want = have ? WAVERR_BADFORMAT : MMSYSERR_NODRIVER;

            wfmt.wf.wFormatTag = 2;
            bad |= WAVEOUTOPEN(0, 0, &wfmt, 0, 0, WAVE_FORMAT_QUERY)
                   != want;
            wfmt.wf.wFormatTag = WAVE_FORMAT_PCM;

            wfmt.wBitsPerSample = 24;
            bad |= WAVEOUTOPEN(0, 0, &wfmt, 0, 0, WAVE_FORMAT_QUERY)
                   != want;
            wfmt.wBitsPerSample = 8;

            wfmt.wf.nSamplesPerSec = 200000L;
            bad |= WAVEOUTOPEN(0, 0, &wfmt, 0, 0, WAVE_FORMAT_QUERY)
                   != want;
            wfmt.wf.nSamplesPerSec = 11025;

            bad |= WAVEOUTOPEN(0, 7, &wfmt, 0, 0, WAVE_FORMAT_QUERY)
                   != MMSYSERR_BADDEVICEID;

            if (!bad) score += 128;
        }

        /*
         * 9. Opening for real, and **THE HANDLE COMES BACK THROUGH THE
         *    CALLER'S OWN FAR POINTER** rather than as a return value,
         *    which is the shape every waveOut call that answers with
         *    something bigger than a code has.
         */
        h = 0;
        want = have ? MMSYSERR_NOERROR : MMSYSERR_NODRIVER;
        if (WAVEOUTOPEN(&h, WAVE_MAPPER, &wfmt, 0, 0, 0) == want
            && (have ? (h != 0) : (h == 0)))
            score += 256;

        /*
         * **AND WITH NO CARD THE PASS STOPS AT 511 RATHER THAN BEING
         * PADDED UP TO 16383.** The five bits below need a device to be
         * open and there is not one, so they are not earned - and a
         * number a check did not earn is the one thing it must never
         * report, which is the rule 16.17 wrote when GetOpenFileName
         * could not be called from a boot check either. `apitest_main`
         * asks the same census and expects the number that goes with
         * the answer.
         */
        if (!have) {
            ENDDIALOG(hdlg, score);
            return 1;
        }

        for (i = 0; i < (int)sizeof(wdata); i++)
            wdata[i] = (unsigned char)i;

        whdr.lpData         = (DWORD)(unsigned char __far *)wdata;
        whdr.dwBufferLength = sizeof(wdata);
        whdr.dwFlags        = 0;

        /*
         * 10. **AN UNPREPARED BUFFER IS REFUSED**, which is all that is
         *     left of prepare on a system where nothing moves - and a
         *     device that accepted one would work here and fail on a
         *     real machine. Then prepare sets WHDR_PREPARED IN THIS
         *     MODULE'S OWN STRUCTURE, at offset 16, which is the layout
         *     check that matters most: the kernel wrote that flag
         *     through a far pointer into memory Open Watcom laid out.
         */
        if (WAVEOUTWRITE(h, &whdr, sizeof(whdr)) == WAVERR_UNPREPARED
            && WAVEOUTPREPAREHEADER(h, &whdr, sizeof(whdr))
               == MMSYSERR_NOERROR
            && (whdr.dwFlags & WHDR_PREPARED))
            score += 512;

        /*
         * 11. Written, and the device owns it: INQUEUE and not DONE, it
         *     cannot be unprepared, it cannot be written again, and the
         *     device cannot be closed round it. The last of those is
         *     the one that matters - a close that succeeded would leave
         *     this module about to reuse memory the timer is reading.
         */
        if (WAVEOUTWRITE(h, &whdr, sizeof(whdr)) == MMSYSERR_NOERROR
            && (whdr.dwFlags & WHDR_INQUEUE)
            && !(whdr.dwFlags & WHDR_DONE)
            && WAVEOUTUNPREPAREHEADER(h, &whdr, sizeof(whdr))
               == WAVERR_STILLPLAYING
            && WAVEOUTCLOSE(h) == WAVERR_STILLPLAYING)
            score += 1024;

        /*
         * 12. **AND RESET DOES NOT HAND IT BACK, IT ONLY STOPS.** The
         *     buffer is finished with the moment reset returns, and
         *     this module has not been told - because being told writes
         *     into this module's memory and posts it a message, and
         *     neither of those happens in the timer interrupt that
         *     decided. Nothing is pumping messages inside a
         *     WM_INITDIALOG, so what is visible from here is exactly
         *     the gap between the two halves.
         */
        if (WAVEOUTRESET(h) == MMSYSERR_NOERROR
            && (whdr.dwFlags & WHDR_INQUEUE)
            && WAVEOUTCLOSE(h) == WAVERR_STILLPLAYING)
            score += 2048;

        /*
         * 13. Pause and restart are accepted, the id of a one-device
         *     system is zero, and the position is in THIS module's own
         *     bytes rather than the mixer's - a transport bar divides
         *     it by nAvgBytesPerSec. A kind nobody answers comes back
         *     as TIME_BYTES with wType CHANGED to say so, which is why
         *     that field is in-out.
         */
        {
            WORD  id  = 0xFFFF;
            DWORD vol = 0;

            wmmt.wType = MM_TIME_SMPTE;
            wmmt.val   = 0xFFFFFFFFul;

            if (WAVEOUTPAUSE(h) == MMSYSERR_NOERROR
                && WAVEOUTRESTART(h) == MMSYSERR_NOERROR
                && WAVEOUTGETID(h, &id) == MMSYSERR_NOERROR && id == 0
                && WAVEOUTGETPOSITION(h, &wmmt, 8) == MMSYSERR_NOERROR
                && wmmt.wType == MM_TIME_BYTES
                && wmmt.val <= sizeof(wdata)
                && WAVEOUTGETVOLUME(0, &vol) == MMSYSERR_NOTSUPPORTED)
                score += 4096;
        }

        /*
         * 14. **A DEVICE THAT WAS NEVER WRITTEN TO CLOSES**, and
         *     afterwards its handle names nothing - which is what says
         *     it was really given back rather than merely forgotten,
         *     the countdown rule checked rather than asserted. The
         *     first device is left to `wave_task_ended`, which is the
         *     bracket every other table here has and is exercised on
         *     the way out of this module.
         */
        {
            WORD h2 = 0;

            if (WAVEOUTOPEN(&h2, 0, &wfmt, 0, 0, 0) == MMSYSERR_NOERROR
                && h2 != 0 && h2 != h
                && WAVEOUTCLOSE(h2) == MMSYSERR_NOERROR
                && WAVEOUTCLOSE(h2) == MMSYSERR_INVALHANDLE)
                score += 8192;
        }

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}


/* ---- MCI, milestone 16.29 -------------------------------------------
 *
 * Eleven bits, and like the wave pass in 16.28 every one of them is true
 * whether or not this machine can play anything. **A DEVICE THAT CANNOT
 * BE OPENED IS NOT THE SAME AS ONE THAT ANSWERS WRONG**, so the bits
 * that need an open device are earned separately and the pass says
 * which number goes with which machine - the rule 16.17 wrote, that a
 * number a check did not earn is the one thing it must never report.
 *
 * The file it opens is `CHECK.WAV` in the Windows directory - asked of
 * GetWindowsDirectory, since milestone 22 moved it - generated by
 * tools/mkwav.py because the four the distribution ships are
 * Microsoft's. With no sound card, or on a machine booted without the
 * test volumes, there is nothing to open and the pass stops at 127.
 */

static char mci_file[80];     /* <windir>\CHECK.WAV, built below */

static const char mci_type[]  = "waveaudio";
static const char mci_bad[]   = "cdaudio";
static const char mci_alias[] = "apicheck";
static const char mci_smode[] = "status apicheck mode";
static const char mci_slen[]  = "status apicheck length";
static const char mci_swib[]  = "wibble apicheck mode";
static char mci_buf[64];

/* ------------------------------------------------------------------ */
/* The AVIVideo device, by sentences (milestone 32)                    */
/*                                                                    */
/* CHECK.AVI is tools/mkavi.py's: 32 by 24, six frames at ten a second, */
/* each frame one colour from its number, with sound. Every sentence    */
/* here is one a program of the era sent, and the picture is read back */
/* out of a memory DC MCI_UPDATE drew into, so a decoder that drew the  */
/* wrong colour, or the right one in the wrong place, is a bit lost.    */
/* ------------------------------------------------------------------ */

static char vid_file[80];
static char vid_cmd[128];
static char vid_buf[64];

static void vid_cat(const char *a, const char *b)
{
    int i = 0, j = 0;

    while (a[i] && i < (int)sizeof vid_cmd - 1) { vid_cmd[i] = a[i]; i++; }
    while (b && b[j] && i < (int)sizeof vid_cmd - 1) vid_cmd[i++] = b[j++];
    vid_cmd[i] = 0;
}

static void vid_num(char *out, unsigned v)
{
    char rev[8];
    int i = 0, j = 0;

    do { rev[i++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (i) out[j++] = rev[--i];
    out[j] = 0;
}

static int vid_same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static DWORD vid_say(const char *cmd)
{
    vid_buf[0] = 0;
    return MCISENDSTRING(cmd, vid_buf, sizeof vid_buf, 0);
}

/* Five bits a channel widened to eight by repeating its top bits, the
   way the decoder widens them, from the colour mkavi.py gave frame k. */
static unsigned long vid_colour(int k)
{
    unsigned r = 5 * k, g = 31 - 4 * k, b = 3 * k + 2;

    r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
    return (unsigned long)r | ((unsigned long)g << 8)
           | ((unsigned long)b << 16);
}

int __far __pascal ApiTestVideoProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        char num[8];
        DWORD err;

        (void)wp; (void)lp;
        in_windir(vid_file, sizeof vid_file, "\\CHECK.AVI");

        /* 1. Opened by its extension, which WIN.INI maps to AVIVideo. */
        vid_cat("open ", vid_file);
        vid_cat(vid_cmd, " alias vid");
        err = vid_say(vid_cmd);
        /* No test volume: no file, or - with no WIN.INI either - no
           device named for .AVI. Both are 2, which the chain accepts
           only when the MCI pass found no element as well. */
        if (err == MCIERR_FILE_NOT_FOUND ||
            err == MCIERR_DEVICE_TYPE_REQUIRED) { ENDDIALOG(hdlg, 2); return 1; }
        if (err) { ENDDIALOG(hdlg, 0); return 1; }
        score |= 1;

        /* 2. Six frames, which is the default time format's answer. */
        if (vid_say("status vid length") == 0 && vid_same(vid_buf, "6"))
            score |= 2;

        /* 3. And 600 in milliseconds, and frames again. */
        if (vid_say("set vid time format ms") == 0
            && vid_say("status vid length") == 0 && vid_same(vid_buf, "600")
            && vid_say("set vid time format frames") == 0)
            score |= 4;

        /* 4. A destination put is the destination asked for: left, top,
              WIDTH and height, which is what MCI_PUT's rectangle holds. */
        if (vid_say("put vid destination at 4 6 16 12") == 0
            && vid_say("where vid destination") == 0
            && vid_same(vid_buf, "4 6 16 12"))
            score |= 8;

        /* 5. The source is the whole frame, as the file sized it. */
        if (vid_say("where vid source") == 0 && vid_same(vid_buf, "0 0 32 24"))
            score |= 16;

        /* 6. A window of the program's, and the device says it has it. */
        vid_num(num, hdlg);
        vid_cat("window vid handle ", num);
        if (vid_say(vid_cmd) == 0
            && vid_say("status vid window handle") == 0
            && vid_same(vid_buf, num))
            score |= 32;

        /* 7. Played with wait: the call returns when frame 4 is reached,
              stopped there. Needs a sound card, its sound the clock. */
        if (WAVEOUTGETNUMDEVS()
            && vid_say("play vid from 1 to 4 wait") == 0
            && vid_say("status vid position") == 0 && vid_same(vid_buf, "4")
            && vid_say("status vid mode") == 0
            && vid_same(vid_buf, "stopped"))
            score |= 64;

        /* 8. A seek and two steps, forward and back. */
        if (vid_say("seek vid to 2") == 0 && vid_say("step vid by 2") == 0
            && vid_say("status vid position") == 0 && vid_same(vid_buf, "4")
            && vid_say("step vid reverse by 3") == 0
            && vid_say("status vid position") == 0 && vid_same(vid_buf, "1"))
            score |= 128;

        /* 9. Frame 3 drawn by update into a DC of the program's: inside
              the destination it is frame 3's colour, at both corners. */
        {
            WORD dc = GETDC(hdlg), mem = CREATECOMPATIBLEDC(dc);
            WORD bm = CREATECOMPATIBLEBITMAP(dc, 32, 24), old;

            old = SELECTOBJECT(mem, bm);
            vid_num(num, mem);
            vid_cat("update vid hdc ", num);
            if (vid_say("seek vid to 3") == 0 && vid_say(vid_cmd) == 0
                && GETPIXEL(mem, 4, 6) == vid_colour(3)
                && GETPIXEL(mem, 19, 17) == vid_colour(3)
                && GETPIXEL(mem, 12, 12) == vid_colour(3))
                score |= 256;
            SELECTOBJECT(mem, old);
            DELETEOBJECT(bm);
            DELETEDC(mem);
            RELEASEDC(hdlg, dc);
        }

        /* 10. Ten frames a second is 10000 frames a thousand seconds. */
        if (vid_say("status vid frame rate") == 0
            && vid_same(vid_buf, "10000"))
            score |= 512;

        /* 11. Two wrong sentences, refused with their own errors: a put
               with no rectangle, and a time format that is not one. */
        if (vid_say("put vid destination") == 273
            && vid_say("set vid time format furlongs") == 293)
            score |= 1024;

        /* 12. Closed, the alias names nothing. */
        if (vid_say("close vid") == 0
            && vid_say("status vid mode") == MCIERR_INVALID_DEVICE_NAME)
            score |= 2048;

        ENDDIALOG(hdlg, score);
        return 1;
    }
    return 0;
}

int __far __pascal ApiTestMciProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        TMCI_OPEN op;
        TMCI_STATUS st;
        TMCI_CAPS cp;
        TMCI_SET sp;
        TMCI_INFO ip;
        TMCI_SYSINFO yp;
        TMCI_PLAY pp;
        WORD id;

        (void)wp; (void)lp;
        in_windir(mci_file, sizeof mci_file, "\\CHECK.WAV");

        /*
         * 1. **THE STRUCTURES ARE THE SIZES BOTH SIDES THINK THEY ARE.**
         *    MCI_OPEN_PARMS is the one that catches a compiler that did
         *    not pad by hand where the 1993 header does: twenty bytes
         *    rather than eighteen, because of a reserved word nobody
         *    reads.
         */
        if (sizeof(TMCI_OPEN) == 20 && sizeof(TMCI_PLAY) == 12
            && sizeof(TMCI_STATUS) == 16 && sizeof(TMCI_CAPS) == 12
            && sizeof(TMCI_SET) == 12 && sizeof(TMCI_INFO) == 12
            && sizeof(TMCI_SYSINFO) == 20)
            score += 1;

        /*
         * 2. **A COMMAND TO A DEVICE NOBODY OPENED IS REFUSED BY
         *    NUMBER**, and so is one nothing implements. Both are
         *    documented codes a program turns into a sentence.
         */
        if (MCISENDCOMMAND(99, MCI_STATUS, MCI_STATUS_ITEM, (void __far *)0)
            == MCIERR_INVALID_DEVICE_ID)
            score += 2;

        /*
         * 3. SYSINFO is asked of the SYSTEM rather than of a device,
         *    which is why it is the one command here that goes to no
         *    device id at all. The first is the waveform driver, and
         *    the sequencer is installed beside it exactly when there is
         *    a card to play it on (milestone 29), and AVIVideo is always
         *    there (milestone 32), its sound falling silent without one.
         */
        yp.dwCallback = 0;
        yp.lpstrReturn = mci_buf;
        yp.dwRetSize = sizeof(mci_buf);
        yp.dwNumber = 1;
        yp.wDeviceType = 0;
        yp.wReserved0 = 0;
        mci_buf[0] = 0;
        if (MCISENDCOMMAND(0, MCI_SYSINFO, MCI_SYSINFO_QUANTITY, &yp) == 0
            && yp.dwNumber == 2 + (DWORD)MIDIOUTGETNUMDEVS()
            && (yp.dwNumber = 1) != 0
            && MCISENDCOMMAND(0, MCI_SYSINFO, MCI_SYSINFO_NAME, &yp) == 0
            && mci_buf[0] == 'w' && mci_buf[4] == 'a')
            score += 4;

        /*
         * 4. mciGetErrorString turns a code into what a program puts in
         *    front of somebody, and refuses one nobody defined rather
         *    than inventing wording.
         */
        mci_buf[0] = 0;
        if (MCIGETERRORSTRING(MCIERR_FILE_NOT_FOUND, mci_buf,
                              sizeof(mci_buf))
            && mci_buf[0] == 'T'
            && !MCIGETERRORSTRING(4321L, mci_buf, sizeof(mci_buf)))
            score += 8;

        /*
         * 5. **A DEVICE TYPE NOBODY HAS A DRIVER FOR IS A DIFFERENT
         *    REFUSAL FROM A FILE THAT IS NOT THERE.** `cdaudio` is a
         *    type MCI defines and this kernel has no driver for; the
         *    other is a name nothing can open.
         */
        op.dwCallback = 0;
        op.wDeviceID = 0;
        op.wReserved0 = 0;
        op.lpstrDeviceType = mci_bad;
        op.lpstrElementName = mci_file;
        op.lpstrAlias = mci_alias;
        if (MCISENDCOMMAND(0, MCI_OPEN,
                           MCI_OPEN_TYPE | MCI_OPEN_ELEMENT, &op)
            == MCIERR_DEVICE_NOT_INSTALLED)
            score += 16;

        /*
         * 6. **AN ALIAS NOBODY OPENED IS A DEVICE NAME ERROR**, and it
         *    is answered before the command is even looked at - which
         *    is the right order, because "there is no such device" is
         *    what a program checks to decide whether it has to open
         *    one first. Both of these name a device that does not
         *    exist yet, and neither writes anything into the answer.
         */
        mci_buf[0] = 0;
        if (MCISENDSTRING(mci_swib, mci_buf, sizeof(mci_buf), 0)
            == MCIERR_INVALID_DEVICE_NAME
            && MCISENDSTRING(mci_smode, mci_buf, sizeof(mci_buf), 0)
               == MCIERR_INVALID_DEVICE_NAME
            && mci_buf[0] == 0)
            score += 32;

        /*
         * 7. **A NULL PARAMETER BLOCK IS A REFUSAL RATHER THAN A
         *    DEFAULT**, which is the difference between a program being
         *    told it forgot something and a program losing its place.
         */
        if (MCISENDCOMMAND(0, MCI_OPEN, MCI_OPEN_ELEMENT, (void __far *)0)
            == MCIERR_NULL_PARAMETER_BLOCK)
            score += 64;

        /*
         * **AND THE REST NEEDS AN ELEMENT TO OPEN.** With no sound card
         * or no test volume there is nothing to open, so the four bits
         * below are not earned and are not claimed: the pass answers
         * 127 and `apitest_main` expects that when the open fails.
         */
        op.dwCallback = 0;
        op.wDeviceID = 0;
        op.wReserved0 = 0;
        op.lpstrDeviceType = mci_type;
        op.lpstrElementName = mci_file;
        op.lpstrAlias = mci_alias;
        if (MCISENDCOMMAND(0, MCI_OPEN,
                           MCI_OPEN_TYPE | MCI_OPEN_ELEMENT | MCI_OPEN_ALIAS,
                           &op) != 0 || op.wDeviceID == 0) {
            ENDDIALOG(hdlg, score);
            return 1;
        }
        id = op.wDeviceID;
        score += 128;

        /*
         * 8. **THE DEVICE ID CAME BACK THROUGH THE CALLER'S OWN
         *    STRUCTURE**, at offset 4, written there by gcc through a
         *    far pointer into memory Open Watcom laid out - which is
         *    the layout check that matters most in this pass. Then the
         *    length in milliseconds, which for a one-second file is
         *    1000 and in bytes is 11025.
         */
        st.dwCallback = 0;
        st.dwTrack = 0;
        st.dwItem = MCI_STATUS_LENGTH;
        sp.dwCallback = 0;
        sp.dwAudio = 0;
        if (MCISENDCOMMAND(id, MCI_STATUS, MCI_STATUS_ITEM, &st) == 0
            && st.dwReturn == 1000L) {
            sp.dwTimeFormat = MCI_FORMAT_BYTES;
            if (MCISENDCOMMAND(id, MCI_SET, MCI_SET_TIME_FORMAT, &sp) == 0
                && MCISENDCOMMAND(id, MCI_STATUS, MCI_STATUS_ITEM, &st) == 0
                && st.dwReturn == 11025L)
                score += 256;
            sp.dwTimeFormat = MCI_FORMAT_MILLISECONDS;
            MCISENDCOMMAND(id, MCI_SET, MCI_SET_TIME_FORMAT, &sp);
        }

        /*
         * 9. The capabilities, and the one that matters is CAN_RECORD:
         *    ac97.c has no capture path, so a device saying yes would
         *    put a Record button on a machine that cannot use one.
         */
        cp.dwCallback = 0;
        cp.dwItem = MCI_GETDEVCAPS_CAN_PLAY;
        if (MCISENDCOMMAND(id, MCI_GETDEVCAPS, MCI_GETDEVCAPS_ITEM, &cp) == 0
            && cp.dwReturn == 1L) {
            cp.dwItem = MCI_GETDEVCAPS_CAN_RECORD;
            if (MCISENDCOMMAND(id, MCI_GETDEVCAPS, MCI_GETDEVCAPS_ITEM, &cp)
                == 0 && cp.dwReturn == 0L) {
                cp.dwItem = MCI_GETDEVCAPS_DEVICE_TYPE;
                if (MCISENDCOMMAND(id, MCI_GETDEVCAPS, MCI_GETDEVCAPS_ITEM,
                                   &cp) == 0
                    && cp.dwReturn == MCI_DEVTYPE_WAVEFORM_AUDIO)
                    score += 512;
            }
        }

        /*
         * 10. **MCI_INFO ANSWERS INTO THE CALLER'S OWN BUFFER**, which
         *     is the far pointer at offset 4 of a twelve-byte block -
         *     and what comes back for MCI_INFO_FILE is the element this
         *     device was opened with.
         */
        ip.dwCallback = 0;
        ip.lpstrReturn = mci_buf;
        ip.dwRetSize = sizeof(mci_buf);
        mci_buf[0] = 0;
        if (MCISENDCOMMAND(id, MCI_INFO, MCI_INFO_FILE, &ip) == 0
            && mci_buf[0] == 'C' && mci_buf[1] == ':')
            score += 1024;

        /*
         * 11. **AND THE STRING INTERFACE FINDS THE SAME DEVICE BY ITS
         *     ALIAS**, which is the only place the two halves are
         *     checked to agree about one thing. `status <alias> mode`
         *     is the one sentence MPLAYER.EXE sends, and what it
         *     expects back is a WORD rather than the digits of
         *     MCI_MODE_STOP.
         */
        mci_buf[0] = 0;
        if (MCISENDSTRING(mci_smode, mci_buf, sizeof(mci_buf), 0) == 0
            && mci_buf[0] == 's' && mci_buf[1] == 't' && mci_buf[6] == 'd') {
            mci_buf[0] = 0;
            if (MCISENDSTRING(mci_slen, mci_buf, sizeof(mci_buf), 0) == 0
                && mci_buf[0] == '1' && mci_buf[1] == '0'
                && mci_buf[4] == 0
                /*
                 * And NOW a command nobody parses is an unrecognised
                 * COMMAND rather than an unknown device, because the
                 * device is open. The two refusals are different and
                 * the order they are tried in is what tells them apart.
                 */
                && MCISENDSTRING(mci_swib, mci_buf, sizeof(mci_buf), 0)
                   == MCIERR_UNRECOGNIZED_COMMAND)
                score += 2048;
        }

        /* And it closes, after which the id names nothing. */
        pp.dwCallback = 0;
        MCISENDCOMMAND(id, MCI_CLOSE, 0, &pp);

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/* ---- what a repaint reaches, milestone 16.30 -------------------------
 *
 * **A WINDOW THAT IS NOT ON THE SCREEN HAS NOTHING ABOVE IT.**
 * Invalidating one has to mark that window and nothing else, because
 * nothing is standing in front of pixels that are not being drawn.
 *
 * The kernel had it the other way round and could not say so: a hidden
 * window is not in the paint order at all, the search for its place in
 * that order came back "not found", and the loop that marks what is
 * above it started at the very back instead. So invalidating a hidden
 * control marked every window on the desktop that overlapped it -
 * which, for a control inside an application's main window, is all of
 * them - and MPLAYER.EXE, which hides its "Scale" label and invalidates
 * it once per pass of its message loop, put the whole screen into a
 * repaint that never finished.
 *
 * **The second check is what makes the first one mean anything.** It is
 * the same call on the same two windows, and the only difference is
 * whether the invalidated one is on the screen: hidden, the window
 * above it must stay clean; shown, it must not.
 */
extern int __far __pascal SHOWWINDOW(WORD hwnd, int cmd);
extern int __far __pascal ISWINDOWVISIBLE(WORD hwnd);
extern int __far __pascal INVALIDATERECT(WORD hwnd,
                                         const struct rect16 __far *r,
                                         WORD erase);
extern int __far __pascal VALIDATERECT(WORD hwnd,
                                       const struct rect16 __far *r);
extern int __far __pascal GETUPDATERECT(WORD hwnd,
                                        struct rect16 __far *r, int erase);

#define SW_SHOW16       5

static const char staticclass[] = "STATIC";

int __far __pascal ApiTestPaintProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        WORD hid, above, away;
        struct rect16 rc;

        (void)wp; (void)lp;

        /*
         * **THE DIALOG HAS TO BE SHOWN FIRST, AND IT IS NOT SHOWN
         * YET.** `dlg_start` shows it after WM_INITDIALOG has returned,
         * and a dialog answered from inside WM_INITDIALOG - which every
         * pass in this file is - is never shown at all. The paint order
         * is the VISIBLE windows, so an invisible dialog's children are
         * not in it either, and a check about what is above what would
         * have passed because the answer to every question was "nothing
         * is anywhere". Two of the seven bits below failed outright
         * that way, which is how this was noticed rather than reasoned
         * about; the other five had passed for no reason.
         */
        SHOWWINDOW(hdlg, SW_SHOW16);

        /*
         * Three children of the dialog, created in this order so that
         * the z order is known: a child made later goes BENEATH the ones
         * made before it, as a dialog's controls do in Windows, so
         * `away` is made first and is on top of both and overlaps
         * neither, `above` next and overlaps `hid`, and `hid` last, at
         * the bottom. The first version made them the other way round,
         * on the belief that a later child went on top.
         */
        away = CREATEWINDOW(staticclass, (const char __far *)0,
                            WS_CHILD16 | WS_VISIBLE16, 10, 90, 120, 20,
                            hdlg, 4403, 0, NULL16);
        above = CREATEWINDOW(staticclass, (const char __far *)0,
                             WS_CHILD16 | WS_VISIBLE16, 30, 20, 120, 40,
                             hdlg, 4402, 0, NULL16);
        hid = CREATEWINDOW(staticclass, (const char __far *)0,
                           WS_CHILD16, 10, 10, 120, 40,
                           hdlg, 4401, 0, NULL16);
        if (!hid || !above || !away) { ENDDIALOG(hdlg, 0); return 1; }

        /* 1. A window created without WS_VISIBLE is not visible, and one
              created with it is - which is the whole premise. */
        if (!ISWINDOWVISIBLE(hid) && ISWINDOWVISIBLE(above)
            && ISWINDOWVISIBLE(away))
            score += 1;

        VALIDATERECT(hid, (const struct rect16 __far *)0);
        VALIDATERECT(above, (const struct rect16 __far *)0);
        VALIDATERECT(away, (const struct rect16 __far *)0);
        INVALIDATERECT(hid, (const struct rect16 __far *)0, 1);

        /* 2. A hidden window still ACCUMULATES an update region, because
              it will be painted when it is shown. */
        if (GETUPDATERECT(hid, &rc, 0)) score += 2;

        /* 3. And nothing else is touched. */
        if (!GETUPDATERECT(above, &rc, 0) && !GETUPDATERECT(away, &rc, 0))
            score += 4;

        /* 4. **THE CONTROL.** Shown, the same call marks the one
              standing on top of it, because a paint of `hid` reaches
              it: sibling controls draw over each other in 3.1 unless
              they ask for WS_CLIPSIBLINGS, which these do not. December
              2026 asserted the opposite for a month, when a DC began to
              keep out of the windows in front, and Andromeda's 3-D
              filter is what said siblings were never meant: what keeps
              a DC out is a window of ANOTHER top-level window. So black
              through `hid`'s own DC turns a pixel of `hid` black and the
              one under `above` too, read through the dialog's - at y 34,
              between the template's label and its check box. */
        SHOWWINDOW(hid, SW_SHOW16);
        VALIDATERECT(hid, (const struct rect16 __far *)0);
        VALIDATERECT(above, (const struct rect16 __far *)0);
        VALIDATERECT(away, (const struct rect16 __far *)0);
        INVALIDATERECT(hid, (const struct rect16 __far *)0, 1);
        if (GETUPDATERECT(above, &rc, 0)) {
            WORD ddc = GETDC(hdlg), hdc = GETDC(hid);

            if (ddc && hdc) {
                PATBLT(hdc, 0, 0, 120, 40, 0x00000042L);   /* BLACKNESS */
                if (GETPIXEL(ddc, 40, 34) == 0L
                    && GETPIXEL(ddc, 20, 34) == 0L)
                    score += 8;
            }
            if (hdc) RELEASEDC(hid, hdc);
            if (ddc) RELEASEDC(hdlg, ddc);
        }

        /* 5. And still not one it does not overlap, whoever is on top.
              Painting is clipped to a rectangle, so what has to be
              repainted is what that rectangle could have covered. */
        if (!GETUPDATERECT(away, &rc, 0)) score += 16;

        /* 6. A validated window answers with an EMPTY rectangle rather
              than the last one it was given, which is what a caller
              reading the rectangle without the return value sees. */
        VALIDATERECT(above, (const struct rect16 __far *)0);
        rc.left = rc.top = rc.right = rc.bottom = 99;
        if (!GETUPDATERECT(above, &rc, 0)
            && rc.left == 0 && rc.top == 0
            && rc.right == 0 && rc.bottom == 0)
            score += 32;

        /* 7. A window's own children are painted after it and would be
              erased by it, so invalidating a parent invalidates them -
              which is the other half of the same rule and is why the
              dialog's controls repaint when the dialog does. */
        VALIDATERECT(hid, (const struct rect16 __far *)0);
        VALIDATERECT(above, (const struct rect16 __far *)0);
        VALIDATERECT(away, (const struct rect16 __far *)0);
        INVALIDATERECT(hdlg, (const struct rect16 __far *)0, 1);
        if (GETUPDATERECT(hid, &rc, 0) && GETUPDATERECT(above, &rc, 0)
            && GETUPDATERECT(away, &rc, 0))
            score += 64;

        DESTROYWINDOW(away);
        DESTROYWINDOW(above);
        DESTROYWINDOW(hid);

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/* ---- MMIO and the OLE server, milestone 16.31 ------------------------
 *
 * **THE POINT OF CHECKING THIS FROM SIXTEEN-BIT CODE IS MMIOINFO.**
 * mmio.c has a check of its own and it can prove everything about the
 * chunk walk, the pad byte and the buffer that moves. What it cannot
 * prove is that a 1993 program's MMIOINFO is the same sixty-six bytes
 * as the kernel's, because on that side of the boundary there is only
 * one declaration. Here there are two - this file's, compiled by Open
 * Watcom for Win16, and mmio.h's, compiled by gcc for x86-64 - and a
 * field read at the wrong offset is what this pass is looking for.
 *
 * It is declared here field for field rather than included from
 * <mmsystem.h>, for the reason apitest declares everything it uses:
 * what is being checked is the LAYOUT, and taking it from the same
 * header the kernel's was measured against would make the two agree by
 * construction.
 *
 * **And the memory file is the whole reason MMIO is here at all.** The
 * buffer below is this program's own GlobalAlloc, locked, handed to
 * mmioOpen through a structure - which is what SOUNDREC.EXE does at
 * four of its eight call sites.
 */

#pragma pack(push, 1)
typedef struct {
    DWORD dwFlags;
    DWORD fccIOProc;
    DWORD pIOProc;
    WORD  wErrorRet;
    WORD  htask;
    LONG  cchBuffer;
    DWORD pchBuffer;
    DWORD pchNext;
    DWORD pchEndRead;
    DWORD pchEndWrite;
    LONG  lBufOffset;
    LONG  lDiskOffset;
    DWORD adwInfo[3];
    DWORD dwReserved1;
    DWORD dwReserved2;
    WORD  hmmio;
} TMMIOINFO;

typedef struct {
    DWORD ckid;
    DWORD cksize;
    DWORD fccType;
    DWORD dwDataOffset;
    DWORD dwFlags;
} TMMCKINFO;
#pragma pack(pop)

extern WORD  __far __pascal MMIOOPEN(const char __far *name,
                                     TMMIOINFO __far *info, DWORD flags);
extern WORD  __far __pascal MMIOCLOSE(WORD h, WORD flags);
extern LONG  __far __pascal MMIOREAD(WORD h, void __far *buf, LONG n);
extern LONG  __far __pascal MMIOWRITE(WORD h, const void __far *buf, LONG n);
extern LONG  __far __pascal MMIOSEEK(WORD h, LONG off, int origin);
extern WORD  __far __pascal MMIOGETINFO(WORD h, TMMIOINFO __far *info,
                                        WORD flags);
extern WORD  __far __pascal MMIODESCEND(WORD h, TMMCKINFO __far *ck,
                                        const TMMCKINFO __far *parent,
                                        WORD flags);
extern WORD  __far __pascal MMIOASCEND(WORD h, TMMCKINFO __far *ck,
                                       WORD flags);
extern WORD  __far __pascal MMIOCREATECHUNK(WORD h, TMMCKINFO __far *ck,
                                            WORD flags);
extern DWORD __far __pascal MMIOSTRINGTOFOURCC(const char __far *s,
                                               WORD flags);

extern int __far __pascal OLEREGISTERSERVER(const char __far *cls,
                                            void __far *srvr,
                                            LONG __far *lph,
                                            WORD inst, WORD use);
extern int __far __pascal OLEREVOKESERVER(LONG h);
extern int __far __pascal OLEREGISTERSERVERDOC(LONG h,
                                               const char __far *name,
                                               void __far *doc,
                                               LONG __far *lphdoc);
extern int __far __pascal OLEREVOKESERVERDOC(LONG hdoc);
extern int __far __pascal OLERENAMESERVERDOC(LONG hdoc,
                                             const char __far *name);
extern int __far __pascal OLESAVEDSERVERDOC(LONG hdoc);

#define MMIO_READWRITE16  0x00000002L
#define MMIO_CREATERIFF16 0x0020
#define MMIO_FINDCHUNK16  0x0010
#define MMIO_FINDRIFF16   0x0020
#define MMIOERR_CHUNKNOTFOUND16 265
#define OLE_OK16          0
#define OLE_ERROR_HANDLE16 18

#define FCC16(a, b, c, d) \
    ((DWORD)(unsigned char)(a) | ((DWORD)(unsigned char)(b) << 8) | \
     ((DWORD)(unsigned char)(c) << 16) | ((DWORD)(unsigned char)(d) << 24))

static const char oleclass[] = "ApiTest.Document";
static const char oledoc1[]  = "first.api";
static const char oledoc2[]  = "second.api";
static const char fourcc[]   = "wa";
static char mmvtbl[16];

int __far __pascal ApiTestMmioProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int   score = 0;
        WORD  block, h;
        DWORD buf;
        TMMIOINFO info;
        TMMCKINFO riff, data, none;
        LONG  hsrv = 0, hdoc = 0;
        int   i;

        (void)wp; (void)lp;

        /*
         * 1. **THE STRUCTURES ARE THE SIZES BOTH SIDES THINK THEY ARE.**
         *    MMIOINFO is the one that catches a compiler which aligned
         *    where the 1993 header did not: sixty-six bytes, because a
         *    UINT and an HTASK sit between two DWORDs at offset 12.
         */
        if (sizeof(TMMIOINFO) == 66 && sizeof(TMMCKINFO) == 20)
            score += 1;

        block = GLOBALALLOC(0x0002 | 0x0040, 64L);
        if (!block) { ENDDIALOG(hdlg, score); return 1; }
        buf = GLOBALLOCK(block);
        if (!buf) { GLOBALFREE(block); ENDDIALOG(hdlg, score); return 1; }

        /*
         * 2. A MEMORY file, opened on a block this program allocated and
         *    locked - which is SOUNDREC's shape and is why 'MEM ' had to
         *    exist at all.
         */
        for (i = 0; i < (int)sizeof(info); i++) ((char __far *)&info)[i] = 0;
        info.fccIOProc  = FCC16('M', 'E', 'M', ' ');
        info.pchBuffer  = buf;
        info.cchBuffer  = 64;
        info.adwInfo[0] = 32;
        h = MMIOOPEN((const char __far *)0, &info, MMIO_READWRITE16);
        if (h) score += 2;
        if (!h) { GLOBALFREE(block); ENDDIALOG(hdlg, score); return 1; }

        /* 3. A RIFF written through far pointers from sixteen-bit code. */
        riff.ckid = 0;
        riff.cksize = 0;
        riff.fccType = FCC16('W', 'A', 'V', 'E');
        riff.dwDataOffset = 0;
        riff.dwFlags = 0;
        if (MMIOCREATECHUNK(h, &riff, MMIO_CREATERIFF16) == 0
            && riff.dwDataOffset == 12)
            score += 4;

        data.ckid = FCC16('d', 'a', 't', 'a');
        data.cksize = 0;
        data.fccType = 0;
        data.dwDataOffset = 0;
        data.dwFlags = 0;
        MMIOCREATECHUNK(h, &data, 0);
        if (MMIOWRITE(h, sample, 3L) == 3
            && MMIOASCEND(h, &data, 0) == 0
            && data.cksize == 3)
            score += 8;
        MMIOASCEND(h, &riff, 0);

        /* 4. And read back, which is the half a player uses. */
        MMIOSEEK(h, 0L, 0);
        riff.fccType = FCC16('W', 'A', 'V', 'E');
        if (MMIODESCEND(h, &riff, (const TMMCKINFO __far *)0,
                        MMIO_FINDRIFF16) == 0
            && riff.dwDataOffset == 12)
            score += 16;

        data.ckid = FCC16('d', 'a', 't', 'a');
        if (MMIODESCEND(h, &data, &riff, MMIO_FINDCHUNK16) == 0
            && data.cksize == 3)
            score += 32;

        /* 5. A chunk that is not there is refused by number rather than
              answered with the next one along. */
        none.ckid = FCC16('n', 'o', 'p', 'e');
        none.cksize = 0; none.fccType = 0;
        none.dwDataOffset = 0; none.dwFlags = 0;
        MMIOSEEK(h, (LONG)riff.dwDataOffset, 0);
        if (MMIODESCEND(h, &none, &riff, MMIO_FINDCHUNK16)
            == MMIOERR_CHUNKNOTFOUND16)
            score += 64;

        /*
         * 6. **AND THE BUFFER IT REPORTS IS THIS PROGRAM'S OWN**, which
         *    is the field SOUNDREC reads and the reason mmioGetInfo is
         *    imported by it and by nothing else. Offset 20 of a
         *    structure the kernel filled in, read by a compiler that
         *    laid it out separately.
         */
        for (i = 0; i < (int)sizeof(info); i++) ((char __far *)&info)[i] = 0;
        if (MMIOGETINFO(h, &info, 0) == 0
            && info.pchBuffer == buf
            && info.cchBuffer == 64
            && info.fccIOProc == FCC16('M', 'E', 'M', ' '))
            score += 128;

        MMIOCLOSE(h, 0);
        GLOBALFREE(block);

        /* 7. A FOURCC is four bytes of a string, padded with blanks. */
        if (MMIOSTRINGTOFOURCC(fourcc, 0) == FCC16('w', 'a', ' ', ' '))
            score += 256;

        /*
         * 8. **THE OLE SERVER REGISTERS, AND THE HANDLES ARE REAL.**
         *    Nothing in this distribution can ask it for an object, so
         *    what is checkable is exactly what a caller checks: OLE_OK,
         *    a handle it can use afterwards, and a refusal for one it
         *    was never given.
         */
        for (i = 0; i < (int)sizeof(mmvtbl); i++) mmvtbl[i] = 0;
        if (OLEREGISTERSERVER(oleclass, mmvtbl, &hsrv, 0, 0) == OLE_OK16
            && hsrv != 0)
            score += 512;

        if (OLEREGISTERSERVERDOC(hsrv, oledoc1, mmvtbl, &hdoc) == OLE_OK16
            && hdoc != 0
            && OLERENAMESERVERDOC(hdoc, oledoc2) == OLE_OK16
            && OLESAVEDSERVERDOC(hdoc) == OLE_OK16)
            score += 1024;

        if (OLESAVEDSERVERDOC(hdoc + 4242) == OLE_ERROR_HANDLE16
            && OLEREVOKESERVERDOC(hdoc) == OLE_OK16
            && OLESAVEDSERVERDOC(hdoc) == OLE_ERROR_HANDLE16
            && OLEREVOKESERVER(hsrv) == OLE_OK16)
            score += 2048;

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/* ---- the serial port, milestone 16.26 --------------------------------
 *
 * **THE POINT OF CHECKING THIS FROM SIXTEEN-BIT CODE IS THE DCB.**
 * comm.c has a check of its own and it can prove everything about the
 * driver; what it cannot prove is that a 1993 program's DCB is the
 * same twenty-five bytes as the kernel's, because on that side of the
 * boundary there is only one declaration. Here there are two - this
 * file's, compiled by Open Watcom for Win16, and comm.h's, compiled by
 * gcc for x86-64 - and a field read at the wrong offset is what the
 * pass is looking for.
 *
 * It is deliberately declared here field for field rather than
 * included from <windows.h>, for the reason apitest declares
 * everything it uses: what is being checked is the LAYOUT, and taking
 * it from the same header the kernel's was measured against would make
 * the two agree by construction.
 *
 * There is no loopback from here - the bit is in the modem control
 * register and a program cannot reach one - so nothing in this pass
 * moves a byte. That half is comm.c's.
 */

/* 25 bytes, packed, and the compiler is told so. */
#pragma pack(push, 1)
typedef struct {
    unsigned char  Id;
    WORD           BaudRate;
    unsigned char  ByteSize;
    unsigned char  Parity;
    unsigned char  StopBits;
    WORD           RlsTimeout;
    WORD           CtsTimeout;
    WORD           DsrTimeout;
    unsigned char  Flags1;
    unsigned char  Flags2;
    char           XonChar;
    char           XoffChar;
    WORD           XonLim;
    WORD           XoffLim;
    char           PeChar;
    char           EofChar;
    char           EvtChar;
    WORD           TxDelay;
} TDCB;

typedef struct {
    unsigned char  status;
    WORD           cbInQue;
    WORD           cbOutQue;
} TCOMSTAT;
#pragma pack(pop)

static const char comport[]  = "COM2";
static const char comport2[] = "COM2:";
static const char lptport[]  = "LPT1";
static const char logport[]  = "COM1";
static const char badport[]  = "NOPE";
static const char dcbdef[]   = "COM2:96,e,7,2";

int __far __pascal ApiTestCommProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        TDCB dcb;
        TCOMSTAT st;
        int id;

        (void)wp; (void)lp;

        /*
         * 1. The structure is the size both sides think it is. A
         *    compile-time assertion cannot be made here without
         *    changing what this module is, so it is checked at runtime
         *    - and everything after it would pass for the wrong reason
         *    if this failed.
         */
        if (sizeof(TDCB) == 25 && sizeof(TCOMSTAT) == 5) score += 1;

        /* 2. A name that is not a device, and one whose digit is out of
              range: the two ways a name can be wrong. */
        if (OPENCOMM(badport, 64, 64) == -1
            && OPENCOMM("COM0", 64, 64) == -1) score += 2;

        /* 3. LPT1 is refused as hardware that is not here, which is the
              non-goal rather than a gap. */
        if (OPENCOMM(lptport, 64, 64) == -10) score += 4;

        /* 4. And COM1 is refused because it is the kernel's log. */
        if (OPENCOMM(logport, 64, 64) == -10) score += 8;

        id = OPENCOMM(comport2, 256, 256);
        if (id >= 0) {
            score += 16;

            /* 5. A second open of the same port is IE_OPEN. */
            if (OPENCOMM(comport, 64, 64) == -2) score += 32;

            /*
             * 6. **THE DEFAULT DCB, READ INTO A STRUCTURE THIS MODULE
             *    ALLOCATED.** Every field here is at an offset Open
             *    Watcom chose, and the kernel filled them in at offsets
             *    gcc chose. BaudRate at 1 is the one that catches a
             *    compiler that aligned it to 2.
             */
            dcb.BaudRate = 0;
            dcb.ByteSize = 0;
            if (GETCOMMSTATE(id, &dcb) == 0
                && dcb.BaudRate == 9600 && dcb.ByteSize == 8
                && dcb.Parity == 0 && dcb.StopBits == 0
                && dcb.Id == (unsigned char)id) score += 64;

            /*
             * 7. **AND SetCommState TAKES NO DEVICE ID**, because it is
             *    in the structure. Changing the rate through a DCB that
             *    names this port has to stick.
             */
            dcb.BaudRate = 19200;
            dcb.ByteSize = 7;
            dcb.Parity   = 2;               /* EVENPARITY */
            if (SETCOMMSTATE(&dcb) == 0) {
                dcb.BaudRate = 0;
                if (GETCOMMSTATE(id, &dcb) == 0 && dcb.BaudRate == 19200
                    && dcb.ByteSize == 7 && dcb.Parity == 2) score += 128;
            }

            /*
             * 8. And a DCB naming a port that is not open is refused,
             *    which is what says the Id is being READ rather than
             *    ignored - a kernel using the last port opened would
             *    pass check 7 and fail this one.
             */
            dcb.Id = 3;
            if (SETCOMMSTATE(&dcb) == -3) score += 256;

            /*
             * 9. GetCommError fills in a COMSTAT, and an idle port has
             *    nothing in either queue. The struct is five bytes with
             *    two WORDs on ODD offsets, which is the shape a
             *    compiler pads if it is not told not to.
             */
            st.cbInQue = 0xFFFF;
            st.cbOutQue = 0xFFFF;
            if (GETCOMMERROR(id, &st) == 0
                && st.cbInQue == 0 && st.cbOutQue == 0) score += 512;

            /*
             * 10. **GETMAXCOM NAMES A PORT THAT EXISTS AND GETMAXLPT
             *     ANSWERS -1**, and neither needs a port open - they
             *     are asked of the system. A program builds its
             *     settings list from the first.
             */
            if (ESCAPECOMMFUNCTION(id, 9) >= 1L
                && ESCAPECOMMFUNCTION(id, 8) == -1L) score += 1024;

            /* 11. Flushing either queue is accepted and a third is not. */
            if (FLUSHCOMM(id, 0) == 0 && FLUSHCOMM(id, 1) == 0
                && FLUSHCOMM(id, 7) == -1) score += 2048;

            /* 12. A break is a line state rather than a character, so
                   setting and clearing it both succeed. */
            if (SETCOMMBREAK(id) == 0 && CLEARCOMMBREAK(id) == 0)
                score += 4096;

            CLOSECOMM(id);

            /* 13. And afterwards the handle names nothing. */
            if (GETCOMMSTATE(id, &dcb) == -3) score += 8192;
        }

        /*
         * 14. **BuildCommDCB, AND THE ABBREVIATION NOBODY GUESSES**: a
         *     baud rate under 110 is short for one of the standard
         *     rates, so 96 means 9600. It needs no port open, which is
         *     the other thing about it worth checking.
         */
        dcb.BaudRate = 0;
        dcb.Flags1 = 0;
        if (BUILDCOMMDCB(dcbdef, &dcb) == 0
            && dcb.BaudRate == 9600 && dcb.Parity == 2
            && dcb.ByteSize == 7 && dcb.StopBits == 2
            && dcb.Id == 1 && (dcb.Flags1 & 0x04)) score += 16384;

        ENDDIALOG(hdlg, score);
        return 1;
    }
    return 0;
}

int __far __pascal ApiTestClsDlgProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;

        (void)wp;

        /* Reached at all, which is the whole point of the pass. */
        score += 1;

        /* The caller's own long, carried through CreateDialog, the
           class's window procedure and DefDlgProc. */
        if (lp == 8L) score += 2;

        if (GETDLGITEM(hdlg, IDD_LABEL)) score += 4;
        if (GETDLGITEM(hdlg, IDD_OK))    score += 8;

        if (GETDLGCTRLID(GETDLGITEM(hdlg, IDD_OK)) == IDD_OK) score += 16;

        SETDLGITEMTEXT(hdlg, IDD_LABEL, changed);
        GETDLGITEMTEXT(hdlg, IDD_LABEL, strbuf, sizeof(strbuf));
        if (strbuf[0] == 'c' && strbuf[6] == 'd') score += 32;

        /*
         * **THE MESSAGE CAME THROUGH THE APPLICATION'S OWN WINDOW
         * PROCEDURE.** Several messages reach it before this one - at
         * least WM_CREATE - so any non-zero count says the window really
         * is of this module's class rather than of `#32770`.
         */
        if (clsdlg_seen > 0) score += 64;

        if (ISWINDOW(hdlg)) score += 128;

        /*
         * **AND THE TEMPLATE'S MENU IS ON THE WINDOW**, which is the
         * field immediately before the class and was read and thrown
         * away for exactly as long as the class was. Two, because
         * APITESTMENU has a File popup and a Help popup - a count says
         * the menu that arrived is the one the template named rather
         * than some menu.
         */
        if (GETMENUITEMCOUNT(GETMENU(hdlg)) == 2) score += 256;

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

int __far __pascal ApiTestComboProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        char buf[32];

        (void)wp; (void)lp;

        if (GETDLGITEM(hdlg, IDD_COMBO)) score += 1;

        /* The same three strings the list box pass uses, and for the
           same reason: sorted order is neither insertion order nor
           ASCII order, so a sort that does nothing fails. */
        SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_ADDSTRING, 0,
                           (LONG)(char __far *)"cherry");
        SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_ADDSTRING, 0,
                           (LONG)(char __far *)"apple");
        SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_ADDSTRING, 0,
                           (LONG)(char __far *)"Banana");

        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETCOUNT, 0, 0L) == 3)
            score += 2;

        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETLBTEXT, 0,
                               (LONG)(char __far *)buf) == 5
            && buf[0] == 'a') score += 4;

        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETLBTEXTLEN, 1, 0L) == 6)
            score += 8;

        /* Nothing is selected until something selects it. */
        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETCURSEL, 0, 0L)
            == CB_ERR) score += 16;

        SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_SETCURSEL, 2, 0L);
        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETCURSEL, 0, 0L) == 2)
            score += 32;

        /*
         * **THE FIELD SHOWS THE SELECTED ITEM, AND IT IS THE WINDOW'S
         * OWN TEXT.** That is what makes GetDlgItemText work on a combo
         * box without knowing what one is - the same property an edit
         * control has - and for a drop-down list it is the only place
         * that text exists, because there is no edit control in it.
         */
        buf[0] = 0;
        GETDLGITEMTEXT(hdlg, IDD_COMBO, buf, sizeof(buf));
        if (buf[0] == 'c' && buf[5] == 'y') score += 64;

        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_FINDSTRING, (WORD)-1,
                               (LONG)(char __far *)"Ba") == 1) score += 128;

        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_FINDSTRINGEXACT, (WORD)-1,
                               (LONG)(char __far *)"Ba") == CB_ERR)
            score += 256;

        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_SELECTSTRING, (WORD)-1,
                               (LONG)(char __far *)"apple") == 0
            && SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETCURSEL, 0, 0L) == 0)
            score += 512;

        SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_SETITEMDATA, 1, 0x0BADF00DL);
        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETITEMDATA, 1, 0L)
            == 0x0BADF00DL) score += 1024;

        /* CBS_SORT is honoured by CB_ADDSTRING; CB_INSERTSTRING is not,
           which is the whole point of having both. */
        SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_INSERTSTRING, 0,
                           (LONG)(char __far *)"zeroth");
        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETLBTEXT, 0,
                               (LONG)(char __far *)buf) == 6
            && buf[0] == 'z') score += 2048;

        SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_DELETESTRING, 0, 0L);
        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETCOUNT, 0, 0L) == 3)
            score += 4096;

        /* The one thing a list box does not have. */
        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETDROPPEDSTATE, 0, 0L)
            == 0) {
            SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_SHOWDROPDOWN, 1, 0L);
            if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETDROPPEDSTATE,
                                   0, 0L) != 0) {
                SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_SHOWDROPDOWN, 0, 0L);
                if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETDROPPEDSTATE,
                                       0, 0L) == 0) score += 8192;
            }
        }

        SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_RESETCONTENT, 0, 0L);
        if (SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETCOUNT, 0, 0L) == 0
            && SENDDLGITEMMESSAGE(hdlg, IDD_COMBO, CB_GETCURSEL, 0, 0L)
               == CB_ERR) score += 16384;

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

int __far __pascal ApiTestRopProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        WORD hdc = GETDC(hdlg);

        (void)wp; (void)lp;

        if (hdc) {
            WORD sdc = CREATECOMPATIBLEDC(hdc);
            WORD ddc = CREATECOMPATIBLEDC(hdc);
            WORD sbm = CREATECOMPATIBLEBITMAP(hdc, 2, 1);
            WORD dbm = CREATECOMPATIBLEBITMAP(hdc, 2, 1);

            if (sdc && ddc && sbm && dbm) {
                DWORD s = RGB16(0xF0, 0x0F, 0xCC);
                DWORD d = RGB16(0x3C, 0xFF, 0x55);
                DWORD p = RGB16(0x12, 0x34, 0x56);
                WORD  br = CREATESOLIDBRUSH(p);
                WORD  sold = SELECTOBJECT(sdc, sbm);
                WORD  dold = SELECTOBJECT(ddc, dbm);

                /* The SOL bug, and the only one of these that is about a
                   handle rather than about arithmetic. */
                if (sold && dold) score += 1;

                if (rop_try(ddc, sdc, s, d, SRCCOPY)  == s)      score += 2;
                if (rop_try(ddc, sdc, s, d, SRCAND)   == (s & d)) score += 4;
                if (rop_try(ddc, sdc, s, d, SRCPAINT) == (s | d)) score += 8;
                if (rop_try(ddc, sdc, s, d, SRCINVERT) == (s ^ d)) score += 16;

                if (rop_try(ddc, sdc, s, d, SRCERASE)
                    == (s & ~d & 0xFFFFFFL))                     score += 32;
                if (rop_try(ddc, sdc, s, d, NOTSRCCOPY)
                    == (~s & 0xFFFFFFL))                         score += 64;
                if (rop_try(ddc, sdc, s, d, NOTSRCERASE)
                    == (~(s | d) & 0xFFFFFFL))                   score += 128;
                if (rop_try(ddc, sdc, s, d, MERGEPAINT)
                    == (((~s) | d) & 0xFFFFFFL))                 score += 256;

                /* The pattern half, which needs a brush of a colour no
                   stock object has. */
                if (br) {
                    WORD obr = SELECTOBJECT(ddc, br);

                    if (pat_try(ddc, d, PATCOPY)   == p)         score += 512;
                    if (pat_try(ddc, d, PATINVERT) == (p ^ d))   score += 1024;
                    SELECTOBJECT(ddc, obr);
                }

                if (pat_try(ddc, d, DSTINVERT) == (~d & 0xFFFFFFL))
                    score += 2048;
                if (pat_try(ddc, d, BLACKNESS) == 0L)            score += 4096;
                if (pat_try(ddc, d, WHITENESS) == 0xFFFFFFL)     score += 8192;

                /*
                 * And the same engine through StretchBlt, because three
                 * functions read the table and a fix applied to one of
                 * them is a fix applied to one of them.
                 */
                SETPIXEL(sdc, 0, 0, s);
                SETPIXEL(ddc, 0, 0, d);
                SETPIXEL(ddc, 1, 0, d);   /* BOTH, or the second pixel's
                                             destination is whatever the
                                             bitmap was allocated over */
                STRETCHBLT(ddc, 0, 0, 2, 1, sdc, 0, 0, 1, 1, SRCAND);
                if (GETPIXEL(ddc, 1, 0) == (s & d))              score += 16384;

                if (br) DELETEOBJECT(br);
                SELECTOBJECT(sdc, sold);
                SELECTOBJECT(ddc, dold);
            }

            if (sbm) DELETEOBJECT(sbm);
            if (dbm) DELETEOBJECT(dbm);
            if (sdc) DELETEDC(sdc);
            if (ddc) DELETEDC(ddc);
            RELEASEDC(hdlg, hdc);
        }

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/*
 * **A THIRD PASS, FOR THE ENTRY POINTS MEASUREMENT CHOSE.**
 *
 * Milestone 16.13 did not pick what to implement by taste: it asked the
 * twenty-four shipped applications what they wanted and did not get, and
 * took the answers from the top. So what is checked here is the
 * rectangle family and the handful of questions a program asks about a
 * window - and every one of them is arithmetic, which is the only kind
 * of check worth writing for arithmetic.
 *
 * The edge cases are the point rather than the calls. A rectangle's
 * right and bottom are OUTSIDE it, an empty rectangle is not the same
 * thing as a zero one, IntersectRect writes its result even when it
 * answers FALSE, and UnionRect with one empty operand is the other one
 * rather than a box stretched to the origin. Every one of those was
 * written from the specification and could just as easily have been
 * written from memory and been wrong.
 */
int __far __pascal ApiTestRectProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        struct rect16 a, b, c, d;

        (void)wp; (void)lp;

        /* ---- the basics ------------------------------------------ */

        SETRECT(&a, 10, 20, 30, 40);
        if (a.left == 10 && a.top == 20 && a.right == 30 && a.bottom == 40)
            score += 1;

        COPYRECT(&b, &a);
        if (EQUALRECT(&a, &b)) score += 2;

        b.right = 31;
        if (!EQUALRECT(&a, &b)) score += 4;

        SETRECTEMPTY(&b);
        if (ISRECTEMPTY(&b) && b.left == 0 && b.right == 0) score += 8;

        /*
         * **EMPTY IS NOT ZERO.** A rectangle with real numbers in it
         * whose right edge is left of its left edge encloses nothing,
         * and a version that only looked for zeroes would miss it.
         */
        SETRECT(&b, 50, 50, 40, 60);
        if (ISRECTEMPTY(&b)) score += 16;
        if (!ISRECTEMPTY(&a)) score += 32;

        /* ---- the edges, which are the half nobody remembers ------- */

        /*
         * One bit for four conditions, because they are one property:
         * the left and top edges are INSIDE and the right and bottom are
         * OUT. Getting that backwards is the classic mistake and it
         * makes two rectangles sharing an edge overlap by a pixel.
         */
        if (PTINRECT(&a, PT16(10, 20))          /* top left, in */
            && !PTINRECT(&a, PT16(30, 40))      /* bottom right, out */
            && PTINRECT(&a, PT16(29, 39))       /* the last one in */
            && !PTINRECT(&a, PT16(9, 20)))      /* one short, out */
            score += 64;

        /* ---- what a program asks about a window ------------------ */

        /*
         * A control's parent is the dialog it was created from, which is
         * the one relationship every program walks: a WM_COMMAND arrives
         * at the dialog and the control that sent it is found from its
         * handle.
         */
        {
            WORD ctl = GETDLGITEM(hdlg, IDD_LABEL);

            if (ctl && GETPARENT(ctl) == hdlg) score += 128;

            /*
             * The label is given known text first, so its length is a
             * number rather than "something non-zero" - and it is the
             * same string the first pass round-trips through
             * GetDlgItemText, so the two agree about the same control.
             */
            SETDLGITEMTEXT(hdlg, IDD_LABEL, changed);
            if (ctl && GETWINDOWTEXTLENGTH(ctl) == (int)sizeof(changed) - 1)
                score += 256;
        }

        /*
         * **THE DESKTOP IS NOT A WINDOW HERE AND ANSWERS ZERO**, which
         * is checked rather than assumed because a program that gets a
         * handle it cannot use is worse off than one told there is
         * none. The dialog is enabled, and it can be FOUND by its own
         * class - which is exactly how a program asks whether it is
         * already running - while a class nobody registered finds
         * nothing. The refusal is half the check: a FindWindow that
         * returned the first window whatever it was asked would pass
         * the first half perfectly.
         *
         * Not apitest's OWN class, which was the first version of this
         * and was wrong: the program destroys its main window before it
         * runs these dialogs, so there is nothing of that class left to
         * find. The check was wrong rather than the code, which is the
         * fourth time this file has had to say so.
         */
        if (GETDESKTOPWINDOW() == 0
            && ISWINDOWENABLED(hdlg)
            && FINDWINDOW(dlgclass, (const char __far *)0) == hdlg
            && FINDWINDOW(nosuchcls, (const char __far *)0) == 0)
            score += 512;

        /* ---- intersection and union ------------------------------ */

        SETRECT(&a, 0, 0, 20, 20);
        SETRECT(&b, 10, 10, 30, 30);
        if (INTERSECTRECT(&c, &a, &b)
            && c.left == 10 && c.top == 10
            && c.right == 20 && c.bottom == 20) score += 1024;

        /* Disjoint: FALSE, and it still writes an empty result rather
           than leaving whatever the caller had there. */
        SETRECT(&b, 40, 40, 50, 50);
        c.left = 1; c.top = 2; c.right = 3; c.bottom = 4;
        if (!INTERSECTRECT(&c, &a, &b) && ISRECTEMPTY(&c)) score += 2048;

        if (UNIONRECT(&d, &a, &b)
            && d.left == 0 && d.top == 0
            && d.right == 50 && d.bottom == 50) score += 4096;

        /* An empty operand contributes nothing rather than dragging a
           corner to the origin, which is what a blind minimum would do. */
        SETRECT(&b, 5, 5, 5, 5);
        if (UNIONRECT(&d, &a, &b) && EQUALRECT(&d, &a)) score += 8192;

        /* ---- and the rest ---------------------------------------- */

        if (LSTRCMPI("Win311", "WIN311") == 0
            && LSTRCMPI("abc", "ABD") < 0
            && LSTRCMPI("b", "A") > 0) score += 16384;

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/*
 * **A SECOND PASS, SELECTED BY lParam.** The dialog manager's own checks
 * fill all fifteen bits an EndDialog result can carry, so the entry
 * points 16.10 added get their own run through the same machinery rather
 * than a looser check somewhere else - and the value still has to come
 * back through a modal loop to be seen at all.
 */
int __far __pascal ApiTestApiProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        struct textmetric16 tm;
        WORD hdc, block, got;
        DWORD units;

        (void)wp; (void)lp;

        /* ---- the metrics an application lays itself out against -- */

        hdc = GETDC(0);
        if (hdc && GETTEXTMETRICS(hdc, &tm)) {
            score += 1;

            if (tm.tmHeight == 13 && tm.tmAscent + tm.tmDescent == 13)
                score += 2;

            /*
             * **THE SAME NUMBER TWO CALLS HAVE TO AGREE ABOUT.**
             * tmAveCharWidth is what a program lays text out with and
             * the low word of GetDialogBaseUnits is what a template is
             * measured in. They come from one place in font.c, and this
             * is what says so: two sources for one measurement is how
             * the copy nobody draws with drifts.
             */
            units = GETDIALOGBASEUNITS();
            if (tm.tmAveCharWidth == (short)(units & 0xFFFF)) score += 4;

            /* The covered range, which is printable ASCII and says so. */
            if (tm.tmFirstChar == 0x20 && tm.tmLastChar == 0x7E) score += 8;
        }
        if (hdc) RELEASEDC(0, hdc);

        /* ---- AnsiUpper, both of the two things it takes ---------- */

        /*
         * A FAR POINTER uppercases a string in place. The same argument
         * with a ZERO SELECTOR is a single character in the low byte -
         * one call, two meanings, told apart by the segment.
         */
        for (block = 0; mixed[block]; block++) strbuf[block] = mixed[block];
        strbuf[block] = 0;
        ANSIUPPER((DWORD)(char __far *)strbuf);
        if (same(strbuf, upper)) score += 16;

        if (ANSIUPPER((DWORD)(WORD)'a') == (DWORD)(WORD)'A') score += 32;

        /* ---- the clipboard --------------------------------------- */

        if (OPENCLIPBOARD(hdlg)) {
            score += 64;

            /* A second open must be REFUSED, even to the same window. */
            if (!OPENCLIPBOARD(hdlg)) score += 128;

            EMPTYCLIPBOARD();

            block = GLOBALALLOC(0x0002, 32L);
            if (block && SETCLIPBOARDDATA(CF_TEXT, block) == block) {
                score += 256;

                got = GETCLIPBOARDDATA(CF_TEXT);
                if (got == block) score += 512;
            }

            CLOSECLIPBOARD();
        }

        /*
         * **AVAILABILITY IS READABLE WITH THE CLIPBOARD CLOSED**, which
         * is not an oversight: it is how a program decides whether to
         * grey its Paste item, from inside WM_INITMENU where opening
         * the clipboard would be wrong.
         */
        if (ISCLIPBOARDFORMATAVAILABLE(CF_TEXT)) score += 1024;

        /*
         * Registering the same NAME twice gives the same number, which
         * is the whole mechanism - neither program has to have run
         * first - and a counter that went up each time would pass a
         * check that only asked for non-zero.
         */
        if (REGISTERCLIPBOARDFORMAT(fmtname)
            == REGISTERCLIPBOARDFORMAT(fmtname)) score += 2048;

        /*
         * Not scored, because nobody inside the machine can hear it -
         * 12.10 settled that a sound check has to ask the CARD whether it
         * moved. It is CALLED so the path runs on every boot: a fault
         * in it would otherwise wait for the first program that beeps.
         */
        MESSAGEBEEP(0);

        /* ---- the coprocessor, milestone 16.11 ---------------------- */

        /*
         * **THIS IS COMPILED FLOATING POINT, NOT HAND-WRITTEN.** The
         * loader's own check lives in `hello.S`, where the instructions
         * are laid down by hand behind OS fixup records; this is the
         * other half, and it asks a different question: does the x87
         * still work when the code using it was emitted by a 1993
         * compiler and is interrupted by API calls?
         *
         * That matters because the FPU is per-thread state the scheduler
         * saves and restores. Between the two halves of this sum the
         * program crosses into ring 0 and back twice, and a kernel that
         * saved the registers and not the x87 would produce arithmetic
         * that is right in a straight line and wrong when anything else
         * happens - the worst shape of all, because it only appears
         * under load.
         *
         * The value is one only real division can reach: 355/113 to four
         * decimal places is 3.1416, and integer arithmetic gives 3.
         */
        {
            double a = 355.0, b = 113.0, q;
            int n;

            q = a / b;

            /* An API call in the middle, on purpose: the x87 stack is
               live across it and has to survive the trip to ring 0. */
            RELEASEDC(0, GETDC(0));

            q = q * 10000.0;
            n = (int)(q + 0.5);
            if (n == 31416) score += 4096;

            /*
             * And a value that is NOT representable, which is what
             * catches a control word left at single precision: a tenth
             * is a recurring binary fraction, so ten of them summed in
             * 64-bit double come to something a hair under one, and
             * comparing for equality has to FAIL. A check that only
             * asserted things are equal would pass on a machine doing
             * the arithmetic in any precision at all.
             */
            {
                double s = 0.0;
                int i;

                for (i = 0; i < 10; i++) s = s + 0.1;
                if (s != 1.0 && s > 0.9999999 && s < 1.0000001)
                    score += 8192;
            }
        }

        /* ---- a pen draws the colour it was given ----------------- */

        /*
         * **A COLORREF IS NOT A DEVICE PIXEL, AND THIS IS WHAT SAYS SO.**
         *
         * Blue is chosen and red is what is looked for, because those
         * two are the ONLY way to see the mistake: `RGB(r,g,b)` puts red
         * in the low byte and the framebuffer wants it in the high one,
         * so a value that is symmetric under that swap cannot reveal
         * anything. Black, white and the button face all are, which is
         * why every colour this system's own chrome uses is blind to it
         * - and why the bug this checks for sat in RoundRect from 16.10
         * until CALC.EXE drew a blue button in 16.12.
         *
         * RoundRect specifically, because its corners were the part that
         * went wrong: the straight edges went through the one function
         * that converts and the arcs did not.
         */
        {
            /* Into a bitmap, on the DIB pass's terms: this dialog is
               never shown and a hidden window draws nothing. */
            WORD wdc2 = GETDC(hdlg);
            WORD hdc2 = wdc2 ? CREATECOMPATIBLEDC(wdc2) : 0;
            WORD bm2 = wdc2 ? CREATECOMPATIBLEBITMAP(wdc2, 44, 32) : 0;
            WORD bmold2 = (hdc2 && bm2) ? SELECTOBJECT(hdc2, bm2) : 0;

            if (hdc2 && bmold2) {
                WORD pen = CREATEPEN(0, 1, RGB16(0, 0, 255));
                WORD old = SELECTOBJECT(hdc2, pen);
                int x, y, blue = 0, swapped = 0;

                ROUNDRECT(hdc2, 4, 4, 40, 28, 10, 10);

                for (y = 4; y < 28; y++) {
                    for (x = 4; x < 40; x++) {
                        DWORD p = GETPIXEL(hdc2, x, y);

                        if (p == RGB16(0, 0, 255)) blue++;
                        if (p == RGB16(255, 0, 0)) swapped++;
                    }
                }

                /* Something was drawn, and NONE of it came back red. */
                if (blue > 0 && swapped == 0) score += 16384;

                SELECTOBJECT(hdc2, old);
                DELETEOBJECT(pen);
                SELECTOBJECT(hdc2, bmold2);
            }
            if (hdc2) DELETEDC(hdc2);
            if (bm2) DELETEOBJECT(bm2);
            if (wdc2) RELEASEDC(hdlg, wdc2);
        }

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/* ---- the SCROLLBAR control, milestone 16.32 -------------------------
 *
 * **WHAT THIS PASS IS FOR IS SB_CTL AND THE ALIGNMENT STYLES.**
 * scroll.c has a check of its own and it proves the thumb arithmetic -
 * where the thumb sits, which position a drag names, and that the two
 * directions are inverses. What it cannot prove is anything a PROGRAM
 * sees: that there is a class called SCROLLBAR, that passing SB_CTL
 * where SB_VERT would go reaches the control's own bar rather than a
 * window's, that SBS_TOPALIGN makes the control the height the system
 * says a bar is, and that GetScrollRange's two out-parameters survive
 * being sixteen bits here and thirty-two on the other side.
 *
 * That last one is not marshalling in the ordinary sense. 16.1 recorded
 * GetScrollRange as the ONE entry point of the ninety that is a real
 * copy in and copy out, because RECT and POINT are declared field for
 * field and an `int *` cannot be.
 */
extern int  __far __pascal SETSCROLLRANGE(WORD hwnd, int bar,
                                          int min, int max, WORD redraw);
extern void __far __pascal GETSCROLLRANGE(WORD hwnd, int bar,
                                          int __far *min, int __far *max);
extern int  __far __pascal SETSCROLLPOS(WORD hwnd, int bar, int pos,
                                        WORD redraw);
extern int  __far __pascal GETSCROLLPOS(WORD hwnd, int bar);
extern int  __far __pascal SHOWSCROLLBAR(WORD hwnd, int bar, WORD show);
extern int  __far __pascal GETWINDOWRECT(WORD hwnd,
                                         struct rect16 __far *r);
extern int  __far __pascal GETSYSTEMMETRICS(int index);

#define SB_HORZ16       0
#define SB_VERT16       1
#define SB_CTL16        2
/* ---- milestone 16.35: the OLE client ------------------------------ */

/*
 * **THIS IS THE HALF THE KERNEL'S OWN CHECK CANNOT REACH.**
 * `olecli_selftest` does the arithmetic - the documents, the object
 * table, the clipboard path, the draw and the refusals - and none of it
 * can touch the two places where OLE calls OUT: a stream is the
 * PROGRAM'S own `Get` and `Put`, and a notification is its own
 * `CallBack`. Only a 16-bit module can supply a vtable, so this is
 * where those are checked, and it is 16.32's pairing for the third
 * time: neither half can see the other's failure.
 *
 * The structures below are declared by THIS compiler, which is the same
 * argument the DCB made in 16.26 and MMIOINFO in 16.31: on the kernel's
 * side of the boundary there is one declaration of an OLESTREAM and
 * here there is another, and a layout they disagree about is one this
 * side can catch and olecli.c's own check never could.
 */
#define OLE_OK16                 0
#define OLE_ERROR_STREAM16       5
#define OLE_ERROR_STATIC16       6
#define OLE_ERROR_OBJECT16      13
#define OLE_ERROR_LAUNCH16      35
#define OT_STATIC16              3L
#define olerender_draw16         1
#define OLE_RELEASE16            5
#define CF_DIB16                 8

typedef struct {
    DWORD (__far __pascal *Get)(void __far *s, void __far *buf, DWORD n);
    DWORD (__far __pascal *Put)(void __far *s, const void __far *buf,
                                DWORD n);
} TOLESTREAMVTBL;

typedef struct { TOLESTREAMVTBL __far *lpstbl; } TOLESTREAM;

typedef struct {
    int (__far __pascal *CallBack)(void __far *c, WORD note,
                                   void __far *obj);
} TOLECLIENTVTBL;

typedef struct { TOLECLIENTVTBL __far *lpvtbl; } TOLECLIENT;

extern int __far __pascal OLEREGISTERCLIENTDOC(const char __far *cls,
                                               const char __far *doc,
                                               LONG reserved,
                                               LONG __far *lph);
extern int __far __pascal OLEREVOKECLIENTDOC(LONG h);
extern int __far __pascal OLECREATEFROMCLIP(const char __far *proto,
                                            void __far *client,
                                            LONG hdoc,
                                            const char __far *name,
                                            void __far * __far *obj,
                                            WORD render, WORD fmt);
extern int __far __pascal OLESAVETOSTREAM(void __far *obj,
                                          void __far *stream);
extern int __far __pascal OLELOADFROMSTREAM(void __far *stream,
                                            const char __far *proto,
                                            void __far *client,
                                            LONG hdoc,
                                            const char __far *name,
                                            void __far * __far *obj);
extern int __far __pascal OLEQUERYTYPE(void __far *obj, LONG __far *type);
extern int __far __pascal OLEQUERYSIZE(void __far *obj, DWORD __far *size);
extern int __far __pascal OLEGETDATA(void __far *obj, WORD fmt,
                                     WORD __far *lph);
extern int __far __pascal OLEDELETE(void __far *obj);
extern int __far __pascal OLEACTIVATE(void __far *obj, WORD verb,
                                      int show, int focus, WORD hwnd,
                                      const struct rect16 __far *rc);
extern int __far __pascal OLECOPYTOCLIPBOARD(void __far *obj);
extern DWORD __far __pascal OLEQUERYCLIENTVERSION(void);

/*
 * The stream is a buffer in this program's own automatic data segment
 * and a position in it, which is what a 1993 client's stream actually
 * was: a wrapper round the file it was already writing.
 */
static char    ole_stream_buf[512];
static WORD    ole_stream_pos;
static WORD    ole_stream_len;
static int     ole_stream_puts;
static int     ole_stream_gets;
static WORD    ole_notified;
static int     ole_notify_count;

static DWORD __far __pascal ApiTestStreamGet(void __far *s,
                                             void __far *buf, DWORD n)
{
    char __far *d = (char __far *)buf;
    WORD i;

    (void)s;
    ole_stream_gets++;
    if (ole_stream_pos + (WORD)n > ole_stream_len) return 0;
    for (i = 0; i < (WORD)n; i++) d[i] = ole_stream_buf[ole_stream_pos + i];
    ole_stream_pos = ole_stream_pos + (WORD)n;
    return n;
}

static DWORD __far __pascal ApiTestStreamPut(void __far *s,
                                             const void __far *buf, DWORD n)
{
    const char __far *d = (const char __far *)buf;
    WORD i;

    (void)s;
    ole_stream_puts++;
    if (ole_stream_pos + (WORD)n > sizeof(ole_stream_buf)) return 0;
    for (i = 0; i < (WORD)n; i++) ole_stream_buf[ole_stream_pos + i] = d[i];
    ole_stream_pos = ole_stream_pos + (WORD)n;
    if (ole_stream_pos > ole_stream_len) ole_stream_len = ole_stream_pos;
    return n;
}

static int __far __pascal ApiTestOleCallBack(void __far *c, WORD note,
                                             void __far *obj)
{
    (void)c; (void)obj;
    ole_notified = note;
    ole_notify_count++;
    return 1;
}

static TOLESTREAMVTBL ole_stbl;
static TOLESTREAM     ole_stream;
static TOLECLIENTVTBL ole_cvtbl;
static TOLECLIENT     ole_client;

/* ---- the ten singles, milestone 16.36 -------------------------------
 *
 * **THIS PASS IS THE HALF THE KERNEL CANNOT SEE**, which is the division
 * 16.32 drew for the scroll bar and 16.35 drew for the OLE client: the
 * arithmetic checks in shape.c and blt.c can see a justified space that
 * is a pixel out or an update rectangle a row short, and cannot see a
 * structure whose fields this side of the boundary puts somewhere else.
 *
 * Run in the wrong direction, a TextOut that ignores the justification
 * costs `just` its bit 5 and costs this pass nothing at all; the
 * fourteen bits below are the ones that go the other way.
 */
extern int  __far __pascal SETTEXTJUSTIFICATION(WORD hdc, int extra,
                                               int count);
extern WORD __far __pascal CREATEBITMAPINDIRECT(const void __far *bm);
extern int  __far __pascal HILITEMENUITEM(WORD hwnd, WORD menu, WORD item,
                                          WORD flags);
extern int  __far __pascal INSENDMESSAGE(void);
extern int  __far __pascal SCROLLDC(WORD hdc, int dx, int dy,
                                    const void __far *scroll,
                                    const void __far *clip, WORD hrgn,
                                    void __far *update);
extern WORD __far __pascal SHELLEXECUTE(WORD hwnd, const char __far *op,
                                        const char __far *file,
                                        const char __far *params,
                                        const char __far *dir, int show);
extern WORD __far __pascal FINDEXECUTABLE(const char __far *file,
                                          const char __far *dir,
                                          char __far *result);
extern WORD __far __pascal EXTRACTICON(WORD inst, const char __far *file,
                                       WORD index);
extern int  __far __pascal NOTIFYREGISTER(WORD htask, void __far *fn,
                                          WORD flags);
extern int  __far __pascal NOTIFYUNREGISTER(WORD htask);

#define MF_HILITE16      0x0080
#define MF_UNHILITE16    0x0000
#define MF_BYCOMMAND16   0x0000
#define MF_MOUSESELECT16 0x8000
#define NF_NORMAL16      0
#define SE_ERR_NOASSOC16 31

/*
 * **A BITMAP IS FOURTEEN BYTES AND TWO OF ITS FIELDS ARE BYTES IN THE
 * MIDDLE OF IT**, which is exactly the shape a compiler lays out
 * differently from what anybody remembers: bmPlanes at 8 and bmBitsPixel
 * at 9 put the far pointer at 10, which is even and is not a multiple of
 * four. Declared here rather than included, because this side of the
 * boundary is a different compiler with different defaults - which is
 * the whole reason the pass exists.
 */
struct sing_bitmap {
    int         bmType;
    int         bmWidth;
    int         bmHeight;
    int         bmWidthBytes;
    char        bmPlanes;
    char        bmBitsPixel;
    void __far *bmBits;
};

/*
 * **INSIDE A SendMessage IS WHAT WM_INITDIALOG IS**, because that is how
 * the dialog manager delivers it - so the interesting question is not
 * whether the answer is TRUE there but whether it is a COUNT. A private
 * message sent to the dialog reaches this same procedure one level
 * deeper; when that returns, the outer level is still inside its own
 * SendMessage, and a flag cleared by the inner call would say otherwise.
 */
#define SING_PRIV (0x0400 + 0x37)
static int sing_depth2;
static int sing_notified;
static int sing_insend_at_start = 1;    /* set in apitest_main */

static int __far __pascal ApiTestNotifyCB(WORD id, DWORD data)
{
    (void)data;
    sing_notified = (int)id;
    return 0;                   /* FALSE: pass it on, as one should */
}

/*
 * MILESTONE 16.38 - the local handle table.
 *
 * **WHAT A 1993 PROGRAM CAN OBSERVE IS THE WHOLE POINT HERE**, which is
 * why this is a pass in the module rather than a kernel-side self-check:
 * the claim 16.2 made and 16.38 withdrew was that "a program cannot
 * tell", so the check has to be the telling.
 *
 * A moveable local handle is the address of a table entry holding the
 * block's offset, and `*handle` is the DOCUMENTED way to read that
 * offset without calling LocalLock. WRITE.EXE does exactly that and
 * nothing else - `mov bx,ds:0x26e8` then `add ax,[bx]` - so the bit that
 * matters most below is the one that dereferences the handle by hand.
 *
 * In the small model a near pointer IS a DGROUP offset, so `*(WORD *)h`
 * is that read spelled in C.
 */
#define LMEM_MOVEABLE16 0x0002
#define LMEM_ZEROINIT16 0x0040

int __far __pascal ApiTestHeapProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    long score = 0;

    (void)wp;
    if (msg != WM_INITDIALOG) return 0;
    if (lp != 27L) { ENDDIALOG(hdlg, 0); return 1; }

    {
        WORD mh, fh, wedge, data, data2;
        char *p;
        WORD was, now;
        int i, kept;

        /* ---- a FIXED block is unchanged, which is the regression ---- */

        /*
         * 1. **THE HANDLE OF A FIXED BLOCK IS STILL THE BLOCK.** That is
         *    what Windows did too, and it is what 27 of the 102
         *    LocalAlloc sites in the distribution ask for - so if the
         *    indirection reached them, this is the bit that says so.
         */
        fh = LOCALALLOC(LMEM_ZEROINIT16, 32);
        if (fh && LOCALLOCK(fh) == fh && LOCALSIZE(fh) >= 32)
            score |= 1L << 0;

        /* ---- and a MOVEABLE one is not ------------------------------ */

        mh = LOCALALLOC(LMEM_MOVEABLE16 | LMEM_ZEROINIT16, 64);
        if (mh) score |= 1L << 1;

        /*
         * 2. **`*handle` IS THE BLOCK'S OFFSET, AND IT IS NOT THE
         *    HANDLE.** This is the bit Write needed and the one that
         *    could not pass before 16.38: the handle was the block, so
         *    `*handle` read the block's own first word, which
         *    LMEM_ZEROINIT had just zeroed.
         */
        data = mh ? *(WORD *)mh : 0;
        if (data && data != mh) score |= 1L << 2;

        /* 3. And LocalLock answers the same thing, because it IS this
         *    dereference rather than a second opinion about it. */
        if (mh && LOCALLOCK(mh) == data) score |= 1L << 3;

        /* 4. The block is zeroed where it actually IS, not where the
         *    handle is - a zero-init applied to the entry instead would
         *    pass bit 2 and fail this. */
        if (data) {
            p = (char *)data;
            if (p[0] == 0 && p[63] == 0) score |= 1L << 4;
        }

        /* 5. And it is writable through that offset, which says it
         *    points into our own segment rather than merely being a
         *    number nobody refused. */
        if (data) {
            p = (char *)data;
            p[0]  = 'm';
            p[63] = '!';
            if (p[0] == 'm' && p[63] == '!') score |= 1L << 5;
        }

        /* 6. LocalSize follows the indirection, so it is the BLOCK's
         *    size and not the entry's two bytes. */
        if (mh && LOCALSIZE(mh) >= 64) score |= 1L << 6;

        /* 7. LocalHandle runs it backwards: the offset in the entry
         *    comes back as the handle that names it. */
        if (data && LOCALHANDLE(data) == mh) score |= 1L << 7;

        /* ---- growing it keeps the HANDLE, wherever the block goes --- */

        /*
         * **WHAT IS PROMISED IS THE HANDLE, NOT THE ADDRESS**, and the
         * first version of this pass asserted the address twice and was
         * wrong both times - which is the nineteenth time in this project
         * that the failing thing was the check.
         *
         * It required a moveable block to grow IN PLACE, and one cannot:
         * its entry is carved immediately after it, so its neighbour is
         * always in use. Then it allocated a wedge to FORCE a move, and
         * first-fit put the wedge in the hole the previous move had left
         * rather than after the block, so that realloc grew in place
         * after all. Both are statements about where the allocator
         * happens to put things, which is not what a program can rely on
         * - Windows moved these freely too.
         *
         * So every bit below is a property: the same handle back, the
         * size grown, the bytes intact, and `*handle` still an offset
         * that can be read and written.
         */
        if (data) {
            p = (char *)data;
            for (i = 0; i < 64; i++) p[i] = (char)('A' + (i & 15));
        }

        /* 8. Grown, with the handle and the contents surviving it. */
        if (mh && LOCALREALLOC(mh, 96, LMEM_MOVEABLE16) == mh
                && LOCALSIZE(mh) >= 96) {
            data2 = *(WORD *)mh;
            kept = data2 != 0;
            if (kept) {
                p = (char *)data2;
                for (i = 0; i < 64; i++)
                    if (p[i] != (char)('A' + (i & 15))) kept = 0;
            }
            if (kept) score |= 1L << 8;
        }

        /*
         * And again with something allocated in the middle of it, which
         * is the case a FIXED block cannot survive: for that one the
         * handle changes and the kernel says so in the log, and for this
         * one nothing about it is observable.
         */
        wedge = LOCALALLOC(0, 16);
        if (mh && wedge && LOCALREALLOC(mh, 4096, LMEM_MOVEABLE16) == mh)
            score |= 1L << 9;           /* 9. the same handle came back */

        data2 = mh ? *(WORD *)mh : 0;

        /* 10. with what was in it, which is what makes moving it safe
         *     rather than merely quiet. */
        if (data2) {
            p = (char *)data2;
            kept = 1;
            for (i = 0; i < 64; i++)
                if (p[i] != (char)('A' + (i & 15))) kept = 0;
            if (kept && LOCALSIZE(mh) >= 4096) score |= 1L << 10;
        }

        /* 11. and the offset it now holds is one we can still write, at
         *     the far end of what was asked for rather than the near. */
        if (data2 && LOCALSIZE(mh) >= 4096) {
            p = (char *)data2;
            p[4095] = 'z';
            if (p[4095] == 'z' && p[0] == 'A') score |= 1L << 11;
        }

        /* 12. LocalHandleDelta hands back what it was set to, which is
         *     what Write reads before multiplying it by five. It is a
         *     round trip rather than a batch size: an entry is carved per
         *     allocation, so there is no run of spare ones to size. */
        was = LOCALHANDLEDELTA(0);
        now = LOCALHANDLEDELTA(64);
        if (was && now == was && LOCALHANDLEDELTA(was) == 64)
            score |= 1L << 12;

        /* 13. Freeing a moveable handle takes its block with it, so the
         *     heap gives the room back - asked for as a block far larger
         *     than anything free before it, which cannot be answered
         *     unless the 4096 came back. */
        if (wedge) LOCALFREE(wedge);
        if (fh) LOCALFREE(fh);
        if (mh && LOCALFREE(mh) == 0) {
            WORD big = LOCALALLOC(LMEM_MOVEABLE16, 4000);

            if (big && *(WORD *)big) {
                score |= 1L << 13;
                LOCALFREE(big);
            }
        }
    }

    ENDDIALOG(hdlg, (int)score);
    return 1;
}

int __far __pascal ApiTestSingProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    long score = 0;

    (void)wp;

    /*
     * The private message arrives at depth two, from the SendMessage
     * below. Nothing is scored here: what is recorded is what the API
     * answered one level in.
     */
    if (msg == SING_PRIV) {
        sing_depth2 = INSENDMESSAGE();
        return 1;
    }

    if (msg != WM_INITDIALOG) return 0;
    if (lp != 26L) { ENDDIALOG(hdlg, 0); return 1; }

    {
        WORD hdc, bm, oldbm, menu;
        struct sing_bitmap b;
        struct rect16 upd;
        static char pattern[4 * 4];
        char exe[128];
        int plain, three, two;

        /* ---- InSendMessage -------------------------------------- */

        /*
         * 1. **FALSE OUTSIDE ANY SendMessage.** WinMain recorded it
         *    before any dialog ran, which is the only place in this
         *    module that is reached by neither a sent nor a dispatched
         *    message - so it is the control, and without it every bit
         *    below would pass on a function that answered TRUE always.
         */
        if (!sing_insend_at_start) score |= 1L << 0;

        /* 2. And TRUE here, because WM_INITDIALOG was sent. */
        if (INSENDMESSAGE()) score |= 1L << 1;

        /*
         * 3. **A COUNT RATHER THAN A FLAG.** One level deeper it is
         *    still TRUE, and when that level returns this one is still
         *    inside its own - which is what a flag cleared by the inner
         *    call would get wrong.
         */
        sing_depth2 = -1;
        SENDMESSAGE(hdlg, SING_PRIV, 0, 0L);
        if (sing_depth2 == 1 && INSENDMESSAGE()) score |= 1L << 2;

        /* ---- SetTextJustification ------------------------------- */

        hdc = CREATECOMPATIBLEDC(0);
        bm  = CREATECOMPATIBLEBITMAP(hdc, 64, 16);
        if (hdc && bm) {
            oldbm = SELECTOBJECT(hdc, bm);

            plain = (int)(GETTEXTEXTENT(hdc, "a b c d", 7) & 0xFFFF);
            two   = (int)(GETTEXTEXTENT(hdc, "a b c", 5) & 0xFFFF);

            /*
             * 4. **THE TOTAL IS EXACTLY WHAT WAS ASKED FOR**, which is
             *    what a word processor lays the next line out against.
             *    Seven over three breaks is three then two then two.
             */
            SETTEXTJUSTIFICATION(hdc, 7, 3);
            three = (int)(GETTEXTEXTENT(hdc, "a b c d", 7) & 0xFFFF);
            if (plain > 0 && three == plain + 7) score |= 1L << 3;

            /*
             * 5. And a run with FEWER breaks than the count gets only
             *    its own share - three then two, which is five rather
             *    than seven, because the third break is where the last
             *    two pixels would have gone. A program drawing a line in
             *    pieces relies on that.
             *
             *    **THE PLAIN WIDTH IS MEASURED BEFORE THE STATE IS SET**,
             *    which is not fussiness: the first version measured
             *    " " as a component afterwards and a single space IS a
             *    break, so it came back three pixels wider and the check
             *    was wrong rather than the code. Sixteenth time in this
             *    project.
             */
            if ((int)(GETTEXTEXTENT(hdc, "a b c", 5) & 0xFFFF) == two + 5)
                score |= 1L << 4;

            /* 6. (0, 0) is the documented reset. */
            SETTEXTJUSTIFICATION(hdc, 0, 0);
            if ((int)(GETTEXTEXTENT(hdc, "a b c d", 7) & 0xFFFF) == plain)
                score |= 1L << 5;

            /* ---- ScrollDC through the far pointers -------------- */

            /*
             * 7 and 8. **THE UPDATE RECTANGLE IS THE ARGUMENT A CALLER
             *    CANNOT DO WITHOUT**, so what matters here is that it
             *    arrives: four rows off the top of a 64 by 16 surface
             *    means rows 0 to 3, and the marker pixel has moved.
             */
            SETPIXEL(hdc, 5, 2, 0x000000FFL);
            upd.left = upd.top = upd.right = upd.bottom = -1;
            if (SCROLLDC(hdc, 0, 4, 0, 0, 0, &upd)
                    && upd.left == 0 && upd.top == 0
                    && upd.right == 64 && upd.bottom == 4)
                score |= 1L << 6;
            if (GETPIXEL(hdc, 5, 6) == 0x000000FFL) score |= 1L << 7;

            SELECTOBJECT(hdc, oldbm);
            DELETEOBJECT(bm);
        }

        /* ---- CreateBitmapIndirect ------------------------------- */

        /*
         * 9. **A FOURTEEN-BYTE STRUCTURE READ FROM THE OTHER SIDE**, and
         *    the pattern is what says so: four rows of four pixels, the
         *    high bit of a byte being the LEFTMOST, so 0x90 is a pixel
         *    at each end of the row. A structure read one field out gets
         *    a width of nothing or a stride from the wrong place.
         */
        pattern[0] = (char)0x90;
        pattern[2] = (char)0x60;
        pattern[4] = (char)0x60;
        pattern[6] = (char)0x90;
        b.bmType       = 0;
        b.bmWidth      = 4;
        b.bmHeight     = 4;
        b.bmWidthBytes = 2;
        b.bmPlanes     = 1;
        b.bmBitsPixel  = 1;
        b.bmBits       = pattern;

        bm = CREATEBITMAPINDIRECT(&b);
        if (bm && hdc) {
            oldbm = SELECTOBJECT(hdc, bm);
            if (GETPIXEL(hdc, 0, 0) == 0x00FFFFFFL
                    && GETPIXEL(hdc, 1, 0) == 0L
                    && GETPIXEL(hdc, 3, 0) == 0x00FFFFFFL
                    && GETPIXEL(hdc, 1, 1) == 0x00FFFFFFL
                    && GETPIXEL(hdc, 0, 1) == 0L)
                score |= 1L << 8;
            SELECTOBJECT(hdc, oldbm);
            DELETEOBJECT(bm);
        }

        /* 10. bmType is zero for a bitmap and has never been anything
               else, so a non-zero one is a structure nobody filled in. */
        b.bmType = 1;
        if (!CREATEBITMAPINDIRECT(&b)) score |= 1L << 9;

        if (hdc) DELETEDC(hdc);

        /* ---- HiliteMenuItem ------------------------------------- */

        /*
         * 11. **MF_UNHILITE IS ZERO**, so the pair WRITE sends is
         *     MF_HILITE|MF_MOUSESELECT and MF_MOUSESELECT alone - and an
         *     item that is not there is FALSE rather than a silent
         *     success, which is what says the id was resolved at all.
         */
        menu = CREATEMENU();
        if (menu) {
            APPENDMENU(menu, 0, 0x191, "&Singles");
            if (HILITEMENUITEM(hdlg, menu, 0x191,
                               MF_HILITE16 | MF_MOUSESELECT16)
                    && HILITEMENUITEM(hdlg, menu, 0x191,
                                      MF_UNHILITE16 | MF_MOUSESELECT16)
                    && !HILITEMENUITEM(hdlg, menu, 0x999,
                                       MF_HILITE16 | MF_BYCOMMAND16))
                score |= 1L << 10;
            DESTROYMENU(menu);
        }

        /* ---- ShellExecute and FindExecutable -------------------- */

        /*
         * 12. **31 IS THE ONE FAILURE A 1993 PROGRAM DISTINGUISHED**,
         *     and it is exactly what an unregistered extension gives:
         *     PACKAGER compares the result against 32 and then tests for
         *     31 specifically. The other half is a name that IS a
         *     program and is not there, which goes straight to WinExec
         *     and comes back 2 - so both branches are exercised.
         *
         *     **NEITHER OF THEM MAY SUCCEED, AND THAT IS THE POINT.**
         *     ShellExecute on a registered association RUNS THE PROGRAM,
         *     and the program running here is this one - the first
         *     version of this check asked it to find the `.API`
         *     association and started apitest.exe inside itself. That is
         *     16.17's rule for GetOpenFileName in a different shape: a
         *     boot check cannot call something whose success is a person
         *     or a program. The lookup is checked by FindExecutable
         *     below, which finds the same command and starts nothing.
         */
        if (SHELLEXECUTE(hdlg, 0, "nosuch.zzz", 0, 0, 1)
                    == SE_ERR_NOASSOC16
                && SHELLEXECUTE(hdlg, 0, "nosuch.exe", 0, 0, 1) == 2)
            score |= 1L << 11;

        /*
         * 13. And the same lookup without the second half: the command
         *     registered for `.API` is "apitest.exe %1", so what comes
         *     back is the program alone.
         */
        exe[0] = 0;
        if (FINDEXECUTABLE("thing.api", 0, exe) > 32
                && exe[0] == 'a' && exe[1] == 'p' && exe[2] == 'i'
                && exe[3] == 't' && exe[4] == 'e' && exe[5] == 's'
                && exe[6] == 't' && exe[7] == '.' && exe[8] == 'e'
                && exe[9] == 'x' && exe[10] == 'e' && exe[11] == 0)
            score |= 1L << 12;

        /*
         * 14. **AND THE NOTIFICATION PAIR.** A registration that took is
         *     TRUE, unregistering it is TRUE, and doing that twice is
         *     FALSE - which is what a program checks and is the only
         *     half of TOOLHELP reachable from inside a boot check: the
         *     notifications fire from WinExec, and nothing here starts a
         *     program.
         */
        if (NOTIFYREGISTER(0, (void __far *)ApiTestNotifyCB, NF_NORMAL16)
                && NOTIFYUNREGISTER(0)
                && !NOTIFYUNREGISTER(0))
            score |= 1L << 13;

        /* An icon out of a file that is not there, which has to be zero
           rather than a handle - not scored, because what it exercises
           is the refusal and the bit above it is already the boundary. */
        (void)EXTRACTICON(0, "nosuch.exe", 0xFFFF);
        (void)sing_notified;
    }

    ENDDIALOG(hdlg, (int)score);
    return 1;
}

int __far __pascal ApiTestOleProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    int score = 0;

    (void)wp;
    if (msg != WM_INITDIALOG) return 0;
    if (lp != 25L) { ENDDIALOG(hdlg, 0); return 1; }

    {
        LONG  hdoc = 0;
        LONG  type = 0;
        DWORD size = 0;
        WORD  data = 0, data2 = 0;
        WORD  dib;
        void __far *obj = 0;
        void __far *obj2 = 0;
        DWORD ver;
        struct rect16 rc;

        ole_stbl.Get  = ApiTestStreamGet;
        ole_stbl.Put  = ApiTestStreamPut;
        ole_stream.lpstbl = &ole_stbl;
        ole_cvtbl.CallBack = ApiTestOleCallBack;
        ole_client.lpvtbl = &ole_cvtbl;
        ole_stream_pos = ole_stream_len = 0;
        ole_stream_puts = ole_stream_gets = 0;
        ole_notified = 0xFFFF;
        ole_notify_count = 0;

        /* 1. A document of this program's own. */
        if (OLEREGISTERCLIENTDOC("ApiTest", "apitest.doc", 0L, &hdoc)
                == OLE_OK16 && hdoc)
            score += 1;

        /*
         * 2. A picture on the clipboard, which is the only creation
         *    path that needs no server - and the DIB is the artwork
         *    16.14 already generates, so nothing new is being trusted.
         */
        dib = GLOBALALLOC(0x0002, (DWORD)sizeof(dib4_info));
        if (dib) {
            char __far *p = (char __far *)GLOBALLOCK(dib);
            WORD i;

            for (i = 0; i < sizeof(dib4_info); i++) p[i] = dib4_info[i];

            /* **UNLOCK BEFORE HANDING IT OVER**, which is 16.31's rule
               and matters here because SetClipboardData takes ownership:
               a block still locked when the clipboard frees it is what
               the kernel then says so about. */
            GLOBALUNLOCK(dib);
        }
        if (dib && OPENCLIPBOARD(hdlg)) {
            EMPTYCLIPBOARD();
            SETCLIPBOARDDATA(CF_DIB16, dib);
            if (OLECREATEFROMCLIP("StdFileEditing", &ole_client, hdoc,
                                  "Picture", &obj, olerender_draw16, 0)
                    == OLE_OK16 && obj)
                score += 2;
            CLOSECLIPBOARD();
        }

        /* 3. It is static, which is the whole claim. */
        if (OLEQUERYTYPE(obj, &type) == OLE_OK16 && type == OT_STATIC16)
            score += 4;

        /*
         * 4. **AND IT SAVES THROUGH THIS PROGRAM'S OWN vtable.** The
         *    kernel has to read `lpstbl`, then `Put` out of the table it
         *    names, and far-call it on this task's stack with this
         *    task's DS - which is 16.19's rule, and is what the counter
         *    below can only see if all three were right.
         */
        if (OLESAVETOSTREAM(obj, &ole_stream) == OLE_OK16
            && ole_stream_puts > 0 && ole_stream_len > 0)
            score += 8;

        /* 5. And the bytes it wrote are the size it said they would be,
              which is what a client asks before it writes a file. */
        if (OLEQUERYSIZE(obj, &size) == OLE_OK16
            && size == (DWORD)ole_stream_len)
            score += 16;

        /* 6. Read it back from the same buffer: a second object, out of
              nothing but bytes this program handed over. */
        ole_stream_pos = 0;
        if (OLELOADFROMSTREAM(&ole_stream, "StdFileEditing", &ole_client,
                              hdoc, "Picture 2", &obj2) == OLE_OK16
            && obj2 && obj2 != obj && ole_stream_gets > 0)
            score += 32;

        /* 7. And it is the same picture - the presentation survived the
              round trip rather than the object merely existing. */
        if (OLEGETDATA(obj, CF_DIB16, &data) == OLE_OK16
            && OLEGETDATA(obj2, CF_DIB16, &data2) == OLE_OK16
            && data && data2 && data != data2
            && GLOBALSIZE(data) == GLOBALSIZE(data2)
            && GLOBALSIZE(data) == (DWORD)sizeof(dib4_info))
            score += 64;

        /*
         * 8. **A STREAM THIS KERNEL DID NOT WRITE IS REFUSED**, which
         *    is the whole reason the format carries a signature: read as
         *    the wrong format it would be an object made of the right
         *    bytes from the wrong places. 16.23's REGISTRY.TXT argument,
         *    one subsystem along.
         */
        ole_stream_buf[0] ^= 0xFF;
        ole_stream_pos = 0;
        if (OLELOADFROMSTREAM(&ole_stream, "StdFileEditing", &ole_client,
                              hdoc, "Picture 3", &obj2)
                == OLE_ERROR_STREAM16)
            score += 128;
        ole_stream_buf[0] ^= 0xFF;

        /* 9. A truncated stream is refused too, and by the same code -
              a Get that answers short is a file that ended early. */
        ole_stream_len = 8;
        ole_stream_pos = 0;
        if (OLELOADFROMSTREAM(&ole_stream, "StdFileEditing", &ole_client,
                              hdoc, "Picture 4", &obj2)
                == OLE_ERROR_STREAM16)
            score += 256;

        /* 10. The refusal a static object has of its own: there is no
               server behind it and there never was one. */
        rc.left = rc.top = 0; rc.right = rc.bottom = 10;
        if (OLEACTIVATE(obj, 0, 1, 1, hdlg, &rc) == OLE_ERROR_STATIC16)
            score += 512;

        /*
         * 11. **AND THE CLIENT'S OWN CallBack IS CALLED**, which is the
         *     other direction and the one nothing on the kernel's side
         *     of the boundary could check. Deleting an object notifies
         *     the client that it is going, which is what a client frees
         *     its own bookkeeping on.
         */
        if (OLEDELETE(obj) == OLE_OK16
            && ole_notify_count == 1
            && ole_notified == OLE_RELEASE16
            && OLEQUERYTYPE(obj, &type) == OLE_ERROR_OBJECT16)
            score += 1024;

        /* 12. The version a client compares against its own, and the
               document going takes what is left with it. */
        ver = OLEQUERYCLIENTVERSION();
        if ((ver >> 16) == 0x0101L
            && OLEREVOKECLIENTDOC(hdoc) == OLE_OK16)
            score += 2048;

        if (OPENCLIPBOARD(hdlg)) { EMPTYCLIPBOARD(); CLOSECLIPBOARD(); }
    }

    ENDDIALOG(hdlg, score);
    return 1;
}

#define SBS_VERT16      0x0001L
#define SBS_TOPALIGN16  0x0002L
#define SBS_LEFTALIGN16 0x0002L
#define SM_CXVSCROLL16  2
#define SM_CYHSCROLL16  3

static const char sbclass[] = "SCROLLBAR";
/* What GetClassName answers: Windows' own spelling of the class, which a
   program compares case-sensitively - Office 4.2's setup does - where
   CreateWindow finds it whatever the case. */
static const char sbname[] = "ScrollBar";

int __far __pascal ApiTestScrollProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        WORD plain, aligned, vert;
        struct rect16 rc;
        char buf[16];
        int lo, hi;

        (void)wp; (void)lp;

        /*
         * Three controls: one with no alignment style, one horizontal
         * with SBS_TOPALIGN, and one vertical with SBS_LEFTALIGN. All
         * three are asked for FORTY pixels in the thickness direction,
         * which is nothing like the metric - so a style that is honoured
         * and a style that is ignored cannot answer the same number.
         */
        plain = CREATEWINDOW(sbclass, (const char __far *)0,
                             WS_CHILD16 | WS_VISIBLE16,
                             10, 10, 120, 40, hdlg, 4501, 0, NULL16);
        aligned = CREATEWINDOW(sbclass, (const char __far *)0,
                               WS_CHILD16 | WS_VISIBLE16 | SBS_TOPALIGN16,
                               10, 60, 120, 40, hdlg, 4502, 0, NULL16);
        vert = CREATEWINDOW(sbclass, (const char __far *)0,
                            WS_CHILD16 | WS_VISIBLE16 | SBS_VERT16
                            | SBS_LEFTALIGN16,
                            150, 10, 40, 90, hdlg, 4503, 0, NULL16);
        if (!plain || !aligned || !vert) { ENDDIALOG(hdlg, 0); return 1; }

        /* 1. There is a class of that name, and a control of it is a
              child of the dialog that asked for it. */
        if (GETCLASSNAME(plain, buf, sizeof(buf)) == 9
            && same(buf, sbname) && GETPARENT(plain) == hdlg)
            score += 1;

        /* 2. Without an alignment style the size asked for is the size
              given, which is what says the next check is measuring the
              style rather than a control that is always sixteen. */
        if (GETWINDOWRECT(plain, &rc)
            && (int)(rc.bottom - rc.top) == 40) score += 2;

        /* 3. **SBS_TOPALIGN IS A RESIZE.** It means "at the top of the
              rectangle I gave you, and the standard thickness", which is
              how a program asks for a bar of the right height without
              knowing the height. SOUNDREC.EXE's position slider is one
              of the two controls in the whole distribution that set it,
              and its template asks for a height our own dialog base
              units make fourteen. */
        if (GETWINDOWRECT(aligned, &rc)
            && (int)(rc.bottom - rc.top) == GETSYSTEMMETRICS(SM_CYHSCROLL16))
            score += 4;

        /* 4. And on a vertical bar the same bit is SBS_LEFTALIGN and
              sets the WIDTH - six names over three values, because what
              2 and 4 mean depends on which way the bar runs. */
        if (GETWINDOWRECT(vert, &rc)
            && (int)(rc.right - rc.left) == GETSYSTEMMETRICS(SM_CXVSCROLL16)
            && (int)(rc.bottom - rc.top) == 90)
            score += 8;

        /* 5. **SB_CTL SAYS THE HANDLE IS THE BAR.** A range set through
              it comes back through it, and GetScrollRange's two
              out-parameters are the only real marshalling in the API. */
        lo = hi = -1;
        SETSCROLLRANGE(plain, SB_CTL16, -30, 70, 0);
        GETSCROLLRANGE(plain, SB_CTL16, &lo, &hi);
        if (lo == -30 && hi == 70) score += 16;

        /* 6. SetScrollPos answers with the PREVIOUS position, which is
              the whole of how a caller finds out whether it moved. */
        SETSCROLLPOS(plain, SB_CTL16, 0, 0);
        if (SETSCROLLPOS(plain, SB_CTL16, 25, 0) == 0
            && GETSCROLLPOS(plain, SB_CTL16) == 25)
            score += 32;

        /* 7. A position outside the range is clamped rather than kept,
              at both ends. */
        SETSCROLLPOS(plain, SB_CTL16, 5000, 0);
        if (GETSCROLLPOS(plain, SB_CTL16) == 70) {
            SETSCROLLPOS(plain, SB_CTL16, -5000, 0);
            if (GETSCROLLPOS(plain, SB_CTL16) == -30) score += 64;
        }

        /* 8. And a NEW range narrower than the position pulls it in,
              which is what a program that shrinks its document depends
              on: the position it reads back afterwards has to be one the
              bar can actually show. */
        SETSCROLLPOS(plain, SB_CTL16, 70, 0);
        SETSCROLLRANGE(plain, SB_CTL16, 0, 10, 0);
        if (GETSCROLLPOS(plain, SB_CTL16) == 10) score += 128;

        /* 9. A control nobody gave a range to has none, and answers its
              minimum rather than something left over. */
        lo = hi = -1;
        GETSCROLLRANGE(vert, SB_CTL16, &lo, &hi);
        if (lo == 0 && hi == 0 && GETSCROLLPOS(vert, SB_CTL16) == 0)
            score += 256;

        /* 10. A WINDOW's two bars are two bars. They share a slot in
               USER's table and must not share a number. */
        SETSCROLLRANGE(hdlg, SB_VERT16, 0, 100, 0);
        SETSCROLLRANGE(hdlg, SB_HORZ16, 0, 200, 0);
        SETSCROLLPOS(hdlg, SB_VERT16, 40, 0);
        SETSCROLLPOS(hdlg, SB_HORZ16, 150, 0);
        if (GETSCROLLPOS(hdlg, SB_VERT16) == 40
            && GETSCROLLPOS(hdlg, SB_HORZ16) == 150)
            score += 512;

        /* 11. **AND A CONTROL'S BAR IS NOT THE DIALOG'S.** The one that
               would be missed by a table keyed only by handle: the
               control has its own window, so its own state. */
        if (GETSCROLLPOS(plain, SB_CTL16) == 10) score += 1024;

        /* 12. ShowScrollBar with SB_CTL hides the CONTROL, because a
               control is a window - where on a window's own bar it
               rewrites the style and gives the client area its sixteen
               pixels back. */
        SHOWSCROLLBAR(plain, SB_CTL16, 0);
        if (!ISWINDOWVISIBLE(plain)) {
            SHOWSCROLLBAR(plain, SB_CTL16, 1);
            if (ISWINDOWVISIBLE(plain)) score += 2048;
        }

        DESTROYWINDOW(vert);
        DESTROYWINDOW(aligned);
        DESTROYWINDOW(plain);

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/* ------------------------------------------------------------------ */

extern int   __far __pascal ISZOOMED(WORD hwnd);
extern int   __far __pascal ISICONIC(WORD hwnd);

#define WS_THICKFRAME16    0x00040000L
#define WS_CAPTION16       0x00C00000L
#define SW_SHOWMINIMIZED16 2
#define SW_SHOWMAXIMIZED16 3
#define SW_RESTORE16       9
#define WM_SIZE16          0x0005
#define WM_NCHITTEST16     0x0084
#define SIZENORMAL16       0
#define SIZEICONIC16       1
#define SIZEFULLSCREEN16   2
#define HTBORDER16         18

static const char zoomcls[] = "ApiTestZoom";

/*
 * **WHY A SIZE CHANGED IS AS MUCH USE AS THE SIZE.** wParam is what tells
 * a program whether it was maximised, minimised or merely resized, and a
 * program that lays itself out differently in each reads it rather than
 * asking. So the flags are recorded here as they arrive, which is the
 * only way to find out whether they are the right ones: a size that
 * happens and says SIZENORMAL is indistinguishable from a correct one to
 * anything that only measures rectangles.
 */
static int  zsize[8];
static int  nzsize;

long __far __pascal ApiTestZoomWndProc(WORD hwnd, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_SIZE16 && nzsize < 8) zsize[nzsize++] = (int)wp;
    return DEFWINDOWPROC(hwnd, msg, wp, lp);
}

/*
 * **THE THREE STATES ARE NOT TWO, AND THAT IS THE WHOLE OF THIS PASS.**
 * A window is normal, minimised or maximised, and the transitions between
 * them are six rather than two: a maximised window that is minimised is
 * STILL MAXIMISED, so restoring it brings back the maximised size and
 * restoring it again brings back the size it had before either. One
 * `restore` rectangle serves all of that only if nothing overwrites it on
 * the way through the middle state - and if something does, what is lost
 * is the size the user chose, irrecoverably, with no error anywhere.
 *
 * Nothing else here can see that. `IsZoomed` is imported by five of the
 * twenty-four and answers a question about one state; the sequence is
 * what the other five transitions are.
 *
 * Fifteen bits, 32767 when every one holds.
 */
int __far __pascal ApiTestZoomProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        WORD kid;
        struct rect16 orig, r, pc;
        int ow, oh;

        (void)wp; (void)lp;

        nzsize = 0;

        wc.style         = 0;
        wc.lpfnWndProc   = (void __far *)ApiTestZoomWndProc;
        wc.cbClsExtra    = 0;
        wc.cbWndExtra    = 0;
        wc.hInstance     = 0;
        wc.hIcon         = 0;
        wc.hCursor       = 0;
        wc.hbrBackground = 0;
        wc.lpszMenuName  = (const char __far *)NULL16;
        wc.lpszClassName = zoomcls;
        REGISTERCLASS(&wc);

        /*
         * A child with a caption and a sizing border, which is the shape
         * every sizeable window on this desktop has - nineteen of them
         * in a boot, and this one is the twentieth. It is a CHILD so
         * that the size it maximises to is a number this program can
         * compute - the dialog's own client area - rather than the
         * screen's, which it would have to be told.
         */
        kid = CREATEWINDOW(zoomcls, (const char __far *)0,
                           WS_CHILD16 | WS_VISIBLE16
                           | WS_CAPTION16 | WS_THICKFRAME16,
                           10, 10, 120, 60, hdlg, 4701, 0, NULL16);
        if (!kid) { ENDDIALOG(hdlg, 0); return 1; }

        if (!GETWINDOWRECT(kid, &orig)) { ENDDIALOG(hdlg, 0); return 1; }
        ow = (int)(orig.right - orig.left);
        oh = (int)(orig.bottom - orig.top);

        /* 1. A window nobody has maximised is not maximised - which is
              also the only thing that says the entry point resolved to
              something that looks at the window rather than a constant. */
        if (!ISZOOMED(kid) && !ISICONIC(kid)) score += 1;

        /* 2. And after SW_SHOWMAXIMIZED it is. */
        SHOWWINDOW(kid, SW_SHOWMAXIMIZED16);
        if (ISZOOMED(kid)) score += 2;

        /*
         * 3. **A MAXIMISED CHILD FILLS ITS PARENT'S CLIENT AREA**, to the
         *    pixel, which is what makes this checkable from inside a
         *    program at all: the parent's client size is something the
         *    program can ask for, so a maximise that went to the screen,
         *    or to the parent's WINDOW rectangle, or to a remembered
         *    size, all answer differently.
         */
        if (GETCLIENTRECT(hdlg, &pc) && GETWINDOWRECT(kid, &r)
            && (int)(r.right - r.left) == (int)(pc.right - pc.left)
            && (int)(r.bottom - r.top) == (int)(pc.bottom - pc.top))
            score += 4;

        /* 4. A maximised window is not iconic, which is what says the two
              states are separate bits rather than one field. */
        if (!ISICONIC(kid)) score += 8;

        /*
         * 5. **AND IT HAS NO SIZING BORDER ANY MORE**, which is the one
         *    bit this pass shares with the kernel's own arithmetic check
         *    - deliberately, because the two reach `frame_hit` by
         *    different roads. Here it goes through WM_NCHITTEST and the
         *    window's own procedure; there it is called directly. A
         *    disagreement between them is the routing.
         */
        if (GETWINDOWRECT(kid, &r)
            && SENDMESSAGE(kid, WM_NCHITTEST16, 0,
                           ((LONG)(WORD)(r.top + 40) << 16)
                           | (WORD)(r.left + 1)) == HTBORDER16)
            score += 16;

        /* 6. Restoring clears it. */
        SHOWWINDOW(kid, SW_RESTORE16);
        if (!ISZOOMED(kid)) score += 32;

        /*
         * 7. **AND PUTS BACK THE RECTANGLE IT HAD**, all four edges. A
         *    restore that reinstated a size without a position, or a
         *    position without a size, is a window that has moved for no
         *    reason the user can see.
         */
        if (GETWINDOWRECT(kid, &r)
            && r.left == orig.left && r.top == orig.top
            && r.right == orig.right && r.bottom == orig.bottom)
            score += 64;

        /*
         * 8. **MAXIMISED AND THEN MINIMISED IS STILL MAXIMISED.** That is
         *    not a quirk: it is what a window has to remember in order to
         *    come back where it was, and it is why one `restore`
         *    rectangle is enough rather than two.
         */
        SHOWWINDOW(kid, SW_SHOWMAXIMIZED16);
        SHOWWINDOW(kid, SW_SHOWMINIMIZED16);
        if (ISICONIC(kid) && ISZOOMED(kid)) score += 128;

        /* 9. Restoring from there comes back MAXIMISED rather than to the
              size it had before any of this. */
        SHOWWINDOW(kid, SW_RESTORE16);
        if (!ISICONIC(kid) && ISZOOMED(kid)
            && GETCLIENTRECT(hdlg, &pc) && GETWINDOWRECT(kid, &r)
            && (int)(r.right - r.left) == (int)(pc.right - pc.left))
            score += 256;

        /*
         * 10. **AND THE SECOND RESTORE FINDS THE ORIGINAL STILL THERE**,
         *     which is the bit that fails if minimising a maximised
         *     window overwrites what it is holding. Everything above
         *     passes either way; this is the only thing that says the
         *     size the user chose survived the round trip.
         */
        SHOWWINDOW(kid, SW_RESTORE16);
        if (!ISZOOMED(kid) && GETWINDOWRECT(kid, &r)
            && (int)(r.right - r.left) == ow
            && (int)(r.bottom - r.top) == oh
            && r.left == orig.left && r.top == orig.top)
            score += 512;

        /*
         * 11. **AND THE PROGRAM WAS TOLD WHY, EVERY TIME.** The flags
         *     recorded by the class procedure above have to run
         *     FULLSCREEN, NORMAL, FULLSCREEN, ICONIC, FULLSCREEN, NORMAL
         *     - which is the six transitions in order. A kernel that sent
         *     SIZENORMAL throughout would pass every check above it.
         */
        if (nzsize >= 7
            && zsize[1] == SIZEFULLSCREEN16
            && zsize[2] == SIZENORMAL16
            && zsize[3] == SIZEFULLSCREEN16
            && zsize[4] == SIZEICONIC16
            && zsize[5] == SIZEFULLSCREEN16
            && zsize[6] == SIZENORMAL16)
            score += 1024;

        /* 12. And the first one was the show, which is where 16.15
               settled that a window is sized: not at CreateWindow, so
               that a program may finish its setup in between. */
        if (nzsize >= 1 && zsize[0] == SIZENORMAL16) score += 2048;

        DESTROYWINDOW(kid);
        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/* ------------------------------------------------------------------ */

extern WORD __far __pascal GETSYSTEMMENU(WORD hwnd, WORD revert);
extern WORD __far __pascal CREATEPOPUPMENU(void);
extern DWORD __far __pascal CHECKMENUITEM(WORD menu, WORD item, WORD flags);
extern int  __far __pascal ENABLEMENUITEM(WORD menu, WORD item, WORD flags);
extern WORD __far __pascal GETMENUSTATE(WORD menu, WORD item, WORD flags);
extern int  __far __pascal GETMENUSTRING(WORD menu, WORD item,
                                         char __far *buf, int max, WORD flags);

#define MF_BYCOMMAND16   0x0000
#define MF_BYPOSITION16  0x0400
#define MF_STRING16      0x0000
#define MF_CHECKED16     0x0008
#define MF_GRAYED16      0x0001
#define MF_POPUP16       0x0010
#define SC_CLOSE16       0xF060
#define SC_MINIMIZE16    0xF020

/*
 * **THE TWO THINGS A MENU DID NOT DO**, from the side a 1993 program
 * sees them.
 *
 * `GetSystemMenu` returned zero, so everything a program hung on its
 * system menu went nowhere - and CLOCK.EXE's "Always on Top" is hung
 * there and nowhere else, which is why the idiom checked here is
 * CLOCK's own: get the menu, append a separator, append an item, tick
 * it.
 *
 * And `CheckMenuItem` by command searched only the top level of the
 * menu it was given. A menu BAR holds nothing but popups, so every
 * application's calls found nothing - nineteen of the twenty-four
 * import `EnableMenuItem` and eighteen `CheckMenuItem`.
 *
 * Fifteen bits, 32767 when every one holds.
 */
int __far __pascal ApiTestMenuProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        WORD sys, sys2, bar, sub;
        char buf[32];

        (void)wp; (void)lp;

        /* 1. There is a system menu at all, which is the whole of what
              returning zero denied. */
        sys = GETSYSTEMMENU(hdlg, 0);
        if (sys) score += 1;

        /* 2. And it is the WINDOW'S, so asking twice gives the same one
              rather than building a fresh one each time - which a
              program that keeps the handle depends on. */
        sys2 = GETSYSTEMMENU(hdlg, 0);
        if (sys && sys2 == sys) score += 2;

        /* 3. The six standard items, two separators and Switch To. */
        if (GETMENUITEMCOUNT(sys) == 9) score += 4;

        /*
         * 4. **THE IDS ARE THE SC_ VALUES**, which is what makes this a
         *    menu rather than a special case - and the text is the
         *    era's, with its ampersand AND its accelerator, because that
         *    is what GetMenuString answers.
         *
         *    All thirteen characters are measured out of USER.EXE's own
         *    MENU resource rather than remembered: 16.43 wrote "&Close"
         *    from the SDK and 16.44 read the resource, which agreed
         *    about the label and supplied the column. This bit is what
         *    says the whole string survives - it answered 6 until the
         *    tab was there to carry.
         */
        if (GETMENUSTRING(sys, SC_CLOSE16, buf, sizeof(buf), MF_BYCOMMAND16)
              == 13
            && same(buf, "&Close\tAlt+F4")) score += 8;

        /*
         * 5. **CLOCK'S OWN IDIOM**: a separator and an item appended to
         *    the system menu. Against a handle of zero both calls
         *    answered FALSE and the item did not exist.
         */
        if (APPENDMENU(sys, 0x0800 /* MF_SEPARATOR */, 0, (const char __far *)0)
            && APPENDMENU(sys, MF_STRING16, 0x1234, "Always on &Top")
            && GETMENUITEMCOUNT(sys) == 11)
            score += 16;

        /* 6. And it can be ticked, which is what a toggle on a system
              menu is for. */
        if (CHECKMENUITEM(sys, 0x1234, MF_CHECKED16) == 0
            && (GETMENUSTATE(sys, 0x1234, MF_BYCOMMAND16) & MF_CHECKED16))
            score += 32;

        /*
         * 7. **REVERT THROWS THE PROGRAM'S CHANGES AWAY**, which is what
         *    it is for: the next plain call builds the default again and
         *    the appended item is gone.
         */
        GETSYSTEMMENU(hdlg, 1);
        sys2 = GETSYSTEMMENU(hdlg, 0);
        if (sys2 && GETMENUITEMCOUNT(sys2) == 9
            && GETMENUSTATE(sys2, 0x1234, MF_BYCOMMAND16) == 0xFFFF)
            score += 64;

        /*
         * 8-12. **AND THE SEARCH GOES INTO THE POPUPS**, which is the
         *    half every application depends on. The tree is the shape a
         *    real menu bar has: a bar holding one popup, and the item
         *    two levels from where the program asks.
         */
        bar = CREATEMENU();
        sub = CREATEPOPUPMENU();
        if (bar && sub
            && APPENDMENU(sub, MF_STRING16, 501, "&Seconds")
            && APPENDMENU(sub, MF_STRING16, 502, "Da&te")
            && APPENDMENU(bar, MF_POPUP16, sub, "&Settings")) {

            /* 8. Ticked from the BAR, with the item in the popup. */
            if (CHECKMENUITEM(bar, 501, MF_CHECKED16) == 0
                && (GETMENUSTATE(bar, 501, MF_BYCOMMAND16) & MF_CHECKED16))
                score += 128;

            /* 9. Greyed the same way, without losing the tick. */
            if (ENABLEMENUITEM(bar, 501, MF_GRAYED16)
                && (GETMENUSTATE(bar, 501, MF_BYCOMMAND16) & MF_GRAYED16)
                && (GETMENUSTATE(bar, 501, MF_BYCOMMAND16) & MF_CHECKED16))
                score += 256;

            /* 10. A string read from inside the popup. */
            if (GETMENUSTRING(bar, 502, buf, sizeof(buf), MF_BYCOMMAND16) == 5
                && same(buf, "Da&te"))
                score += 512;

            /* 11. And BY POSITION does not recurse: position 0 of the
                   bar is the popup itself. */
            if (GETMENUSTATE(bar, 0, MF_BYPOSITION16) & MF_POPUP16)
                score += 1024;

            /* 12. An id that is nowhere is still refused. */
            if (GETMENUSTATE(bar, 999, MF_BYCOMMAND16) == 0xFFFF
                && CHECKMENUITEM(bar, 999, MF_CHECKED16) == 0xFFFFFFFFL)
                score += 2048;
        }

        if (sub) DESTROYMENU(sub);
        if (bar) DESTROYMENU(bar);

        /*
         * 13-15. **AND WHAT A RESOURCE ACTUALLY CONTAINS**, which is why
         *    these go through LOADMENU rather than APPENDMENU: the bytes
         *    were laid out by Open Watcom's own resource compiler, and a
         *    format this project generates itself is one it can be
         *    consistently wrong about. 16.4's argument.
         *
         *    A separator in a resource carries **no flags at all** - of
         *    the 198 the shipped desktop contains, not one has
         *    MF_SEPARATOR, because that is a flag a program passes to
         *    AppendMenu and not one the format has. So every separator
         *    in every menu here was a full-height blank row with no rule
         *    in it, and a CLICKABLE one: `popup_item_at` refuses a
         *    separator and saw none, so clicking the gap between two
         *    groups of items sent the program WM_COMMAND with an id of
         *    zero.
         *
         *    APITESTMENU has carried a MENUITEM SEPARATOR since 16.4 and
         *    nothing had ever asked what it was.
         */
        {
            WORD inst = GETWINDOWWORD(hdlg, GWW_HINSTANCE);
            WORD rm   = inst ? LOADMENU(inst, "APITESTMENU") : 0;
            WORD file = rm ? GETSUBMENU(rm, 0) : 0;

            if (file && GETMENUITEMCOUNT(file) == 4) {
                /* 13. The separator IS one, and says so by position. */
                if ((GETMENUSTATE(file, 2, MF_BYPOSITION16) & 0x0800)
                    && GETMENUSTRING(file, 2, buf, sizeof(buf),
                                     MF_BYPOSITION16) == 0)
                    score += 4096;

                /* 14. And an ordinary item is NOT one, which is what
                       says the test is "there is nothing in it" rather
                       than a position somebody counted. */
                if (!(GETMENUSTATE(file, 0, MF_BYPOSITION16) & 0x0800)
                    && !(GETMENUSTATE(file, 3, MF_BYPOSITION16) & 0x0800))
                    score += 8192;

                /*
                 * 15. **THE ACCELERATOR TEXT IS PART OF THE ITEM'S
                 *     STRING**, separated from the label by a TAB - 165
                 *     of the shipped desktop's 1028 named items carry
                 *     one - and it comes back verbatim. The label and
                 *     the column are split where the menu is DRAWN and
                 *     nowhere else, so a program that stored the string
                 *     and asked for it again gets what it gave.
                 */
                if (GETMENUSTRING(file, 100, buf, sizeof(buf),
                                  MF_BYCOMMAND16) == 12
                    && same(buf, "&Open\tCtrl+O"))
                    score += 16384;
            }
            if (rm) DESTROYMENU(rm);
        }

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/*
 * **SystemParametersInfo, WHICH IS A SECOND DOOR ONTO NUMBERS THE
 * KERNEL ALREADY HAS** - the icon grid, the icon title font, the double
 * click time and the mouse button swap. 16.48 measured that four of the
 * twenty-four import it and that the three which run here ask for
 * SPI_GETICONTITLELOGFONT, SPI_GETBORDER and SPI_SETBORDER.
 *
 * **This is the half the kernel cannot check**, on 16.26's terms: on
 * its side of the boundary there is one declaration of a LOGFONT and
 * here there are two, and a fifty-byte structure with four shorts, eight
 * bytes and a thirty-two byte array is exactly the shape a compiler lays
 * out differently from what anybody remembers.
 *
 * Twelve bits, 4095 when every one holds.
 */
/*
 * **USER'S OWN BITMAPS, AND WHAT A PROGRAM CAN SEE OF THEM.**
 *
 * Milestone 16.50. The kernel's own check has the geometry - that a
 * seven by seven arrow landed inside a fifteen-pixel interior rather
 * than off its edge - and this has the two things no arithmetic can
 * reach: that the handle crosses the boundary as a real GDI object, and
 * that `GetObject` fills in fourteen bytes laid out by a different
 * compiler.
 *
 * **THE ID IS A NUMBER AND THE INSTANCE IS ZERO**, which together are
 * the whole of how a predefined bitmap is asked for - and a module
 * handle here would be asking for a resource instead, which is a
 * different refusal and has its own bit.
 *
 * Nine bits, 511 when every one holds.
 */
int __far __pascal ApiTestObmProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        WORD bm, mem, old, hdc;
        BITMAP16 info;

        (void)wp;
        if (lp != 32L) { ENDDIALOG(hdlg, 0); return 1; }

        /* 0-1. OBM_UPARROW comes back, and GetObject says what the
                display driver's own copy says: seventeen square. */
        bm = LOADBITMAP(0, 32753L);
        if (bm) score |= 1 << 0;
        if (bm && GETOBJECT(bm, sizeof info, &info) == (int)sizeof info
            && info.bmWidth == 17 && info.bmHeight == 17) score |= 1 << 1;

        /* 2. A device-dependent bitmap's depth is the DEVICE's, which
              16.33 settled: GetObject has reported 32 bits since 16.15
              because that is what this kernel's surfaces are. */
        if (bm && info.bmBitsPixel == 32 && info.bmPlanes == 1)
            score |= 1 << 2;

        /*
         * 3-5. Selected into a memory DC it reads back as a BUTTON
         *      rather than a glyph - a black rule all the way round, a
         *      white bevel inside it, and the arrow's apex on the
         *      centre line. **That is the thing the name does not say**
         *      and the thing a program blitting it depends on.
         */
        hdc = GETDC(0);
        mem = CREATECOMPATIBLEDC(hdc);
        RELEASEDC(0, hdc);
        if (bm && mem) {
            old = SELECTOBJECT(mem, bm);
            if (GETPIXEL(mem, 0, 0) == 0L && GETPIXEL(mem, 16, 16) == 0L)
                score |= 1 << 3;
            if (GETPIXEL(mem, 1, 1) == 0x00FFFFFFL) score |= 1 << 4;
            if (GETPIXEL(mem, 8, 5) == 0L && GETPIXEL(mem, 8, 11) == 0L)
                score |= 1 << 5;
            SELECTOBJECT(mem, old);
            DELETEDC(mem);
        }

        /* 6. And the caller owns it, which is what LoadBitmap promises. */
        if (bm && DELETEOBJECT(bm)) score |= 1 << 6;

        /*
         * 7-8. **A REFUSAL IS NOT A BLANK BITMAP.** One the driver
         *      carries and this project has not drawn answers zero, and
         *      so does a number that is not USER's at all - which are
         *      different lines in the log and the same answer here.
         */
        if (!LOADBITMAP(0, 32767L)) score |= 1 << 7;   /* OBM_OLD_CLOSE */
        if (!LOADBITMAP(0, 1234L))  score |= 1 << 8;

        ENDDIALOG(hdlg, score);
        return 1;
    }
    return 0;
}

/*
 * ----------------------------------------------------------------------
 * THE DOS DIRECTORY SEARCH, 17.6
 * ----------------------------------------------------------------------
 * `INT 21h` 1Ah, 4Eh and 4Fh, which 11.7 flagged as the second of the
 * two places that could break the long-name guarantee and 16.19 named
 * as where CONTROL.EXE stops. **This is the right side of the boundary
 * for it**: the DTA is the caller's own memory, so a kernel-side check
 * would have to fabricate a Win16 block and a selector to have one at
 * all - 16.31's "a kernel static has no far pointer".
 *
 * What is asserted is arithmetic against the volume `mkdisk.sh` builds,
 * which is the same standard `vfstest.c` holds itself to: a known file
 * of a known length rather than "something came back".
 */
/*
 * **THE THREE SERVICES GO IN THROUGH `#pragma aux`, BECAUSE THIS MODULE
 * HAS NO C RUNTIME.** Open Watcom's `_dos_findfirst` is what
 * `control.c` uses and is the right thing there - the point of an
 * application is that the vendor chooses the sequence. Here there is no
 * runtime to call, so the INT is declared instead: the register
 * convention is still Watcom's rather than this file's, and the carry
 * flag becomes a zero or a one through `sbb ax,ax / inc ax`, which is
 * the idiom for it.
 *
 * DS already names DGROUP in a small-model Win16 program, so a DTA that
 * is a local needs only its offset in DX.
 */
WORD dos_setdta(WORD dta_off);
#pragma aux dos_setdta =        \
    "mov ah, 0x1A"              \
    "int 0x21"                  \
    parm [dx] value [ax];

WORD dos_findfirst(WORD pat_off, WORD attr);
#pragma aux dos_findfirst =     \
    "mov ah, 0x4E"              \
    "int 0x21"                  \
    "sbb ax, ax"                \
    "inc ax"                    \
    parm [dx] [cx] value [ax];

WORD dos_findnext(void);
#pragma aux dos_findnext =      \
    "mov ah, 0x4F"              \
    "int 0x21"                  \
    "sbb ax, ax"                \
    "inc ax"                    \
    value [ax];

/*
 * **DOS3Call, WHICH IS INT 21h AS A FAR CALL** - and whose AX is the
 * request. Declared with its register convention, because that is what
 * it is: the function in AH, the answer in AX, and nothing on the stack.
 * See the fourteenth bit of the directory pass for why it is here.
 */
extern WORD DOS3CALL(WORD ax);
#pragma aux DOS3CALL "DOS3CALL" far parm [ax] value [ax] modify [bx cx dx];

/*
 * Forty-three bytes in this module's own DGROUP. The last thirteen are
 * the name - 8.3 plus a dot plus a terminator, which is the field the
 * long-name guarantee rests on.
 */
struct apidta {
    char           reserved[21];
    unsigned char  attr;
    WORD  time;
    WORD  date;
    DWORD size;
    char  name[13];
};

#define A_NORMAL 0x00
#define A_SUBDIR 0x10

static struct apidta g_dta;
static char g_pat[40];

/* A pattern into DGROUP, so that DS:DX names it. */
static WORD pat(const char *s)
{
    int i = 0;

    while (s[i] && i < (int)sizeof(g_pat) - 1) { g_pat[i] = s[i]; i++; }
    g_pat[i] = 0;
    dos_setdta((WORD)(DWORD)(void __near *)&g_dta);
    return (WORD)(DWORD)(void __near *)g_pat;
}

static int find_first(const char *spec, WORD attr)
{
    return dos_findfirst(pat(spec), attr) != 0;
}

static int find_next(void)
{
    /* The DTA is set again before each call, which is what CONTROL.EXE
       does and what dosint.c's search record is keyed by. */
    dos_setdta((WORD)(DWORD)(void __near *)&g_dta);
    return dos_findnext() != 0;
}

/*
 * **AND THE PASS TAKES A CENSUS FIRST**, which is 16.28's rule for the
 * waveform device arriving where the hardware is a disk: eight of these
 * ten bits are arithmetic against the volume `mkdisk.sh` builds, and
 * `make test-input` attaches no disks at all. A pass that demanded them
 * there would be reporting a number it had not earned - or, worse,
 * failing the whole module for a fixture that is absent on purpose.
 *
 * So `GetDriveType(2)` is asked, the answer is 1023 with a volume and
 * 768 without, and `apitest_main` asks the same question to know which
 * to expect. The two that survive are wsprintf's, which need no disk.
 *
 * **AND THE REFUSAL BITS GO WITH THE OTHERS RATHER THAN STAYING**, even
 * though a search of a drive that is not there is refused just as
 * firmly: a bit that would be scored for the wrong reason is exactly
 * the thing a census exists to stop.
 */
/* ------------------------------------------------------------------ */
/*
 * **PASS 34: WINSOCK**, Windows Sockets 1.1 for 16-bit programs, over the
 * kernel's own sockets (winsock.c). The imports carry a W in front of the
 * names a C runtime would also define - socket, bind, send - because this
 * module declares its own, and Watcom's PASCAL names are upper case; the
 * link script maps each to the specification's ordinal.
 *
 * Everything over loopback: a listening socket, a client connecting to
 * it with a BLOCKING connect - which is the default blocking hook pumping
 * messages rather than the task waiting in the kernel - an accept, a
 * send, select and recv, then the same socket non-blocking and empty,
 * then the database and the byte order.
 */
#pragma pack(1)
typedef struct {
    WORD  wVersion, wHighVersion;
    char  desc[257], status[129];
    WORD  maxsock, maxdg;
    DWORD vendor;
} WSKDATA;
typedef struct { short fam; WORD port; DWORD addr; char zero[8]; } WSKADDR;
typedef struct { WORD count; WORD s[64]; } WSKSET;
typedef struct { long sec, usec; } WSKTIME;
typedef struct {
    char __far *name; char __far * __far *aliases; short type, len;
    char __far * __far *addrs;
} WSKHOST;
typedef struct {
    char __far *name; char __far * __far *aliases; short port;
    char __far *proto;
} WSKSERV;
#pragma pack()

extern int   __far __pascal WSASTARTUP(WORD v, WSKDATA __far *d);
extern int   __far __pascal WSACLEANUP(void);
extern int   __far __pascal WSAGETLASTERROR(void);
extern WORD  __far __pascal WSOCKET(int af, int type, int proto);
extern int   __far __pascal WBIND(WORD s, WSKADDR __far *a, int len);
extern int   __far __pascal WLISTEN(WORD s, int n);
extern WORD  __far __pascal WACCEPT(WORD s, WSKADDR __far *a, int __far *len);
extern int   __far __pascal WCONNECT(WORD s, WSKADDR __far *a, int len);
extern int   __far __pascal WSEND(WORD s, const char __far *b, int n, int f);
extern int   __far __pascal WRECV(WORD s, char __far *b, int n, int f);
extern int   __far __pascal WSELECT(int n, WSKSET __far *r, WSKSET __far *w,
                                    WSKSET __far *e, WSKTIME __far *t);
extern int   __far __pascal WCLOSESOCKET(WORD s);
extern int   __far __pascal WGETSOCKNAME(WORD s, WSKADDR __far *a,
                                         int __far *len);
extern int   __far __pascal WIOCTLSOCKET(WORD s, long cmd, DWORD __far *arg);
extern DWORD __far __pascal WINET_ADDR(const char __far *s);
extern char __far * __far __pascal WINET_NTOA(DWORD in);
extern WSKHOST __far * __far __pascal WGETHOSTBYNAME(const char __far *n);
extern WSKSERV __far * __far __pascal WGETSERVBYNAME(const char __far *n,
                                                     const char __far *p);
extern WORD  __far __pascal WHTONS(WORD v);
extern int   __far __pascal WWSAFDISSET(WORD s, WSKSET __far *set);

int __far __pascal ApiTestWskProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    static WSKDATA data;
    static WSKADDR a, b;
    static WSKSET rd;
    static WSKTIME tv;
    static char buf[16];
    static DWORD arg;
    static int len;
    WSKHOST __far *h;
    WSKSERV __far *sv;
    char __far *ip;
    WORD ls, cs, as;
    int score = 0;

    (void)wp; (void)lp;
    if (msg != WM_INITDIALOG) return 0;

    /* 1. Started, at the version this stack is */
    if (WSASTARTUP(0x0101, &data) == 0 && data.wVersion == 0x0101) score += 1;

    /* 2. A stream socket, listening on loopback at a port of the
          kernel's choosing, which getsockname then names */
    ls = WSOCKET(2, 1, 0);
    a.fam = 2; a.port = 0; a.addr = 0x0100007FL;
    len = sizeof b;
    if (ls != 0xFFFF && WBIND(ls, &a, sizeof a) == 0 && WLISTEN(ls, 2) == 0
        && WGETSOCKNAME(ls, &b, &len) == 0 && b.port != 0)
        score += 2;

    /* 3. A blocking connect to it */
    cs = WSOCKET(2, 1, 0);
    a.port = b.port;
    if (cs != 0xFFFF && WCONNECT(cs, &a, sizeof a) == 0) score += 4;

    /* 4. Accepted */
    len = sizeof b;
    as = WACCEPT(ls, &b, &len);
    if (as != 0xFFFF && len == 16 && b.addr == 0x0100007FL) score += 8;

    /* 5. Five bytes sent */
    if (WSEND(cs, "hello", 5, 0) == 5) score += 16;

    /* 6. select says the accepted socket is readable, and FD_ISSET agrees */
    rd.count = 1; rd.s[0] = as;
    tv.sec = 2; tv.usec = 0;
    if (WSELECT(0, &rd, 0, 0, &tv) == 1 && WWSAFDISSET(as, &rd)) score += 32;

    /* 7. Received */
    buf[0] = 0;
    if (WRECV(as, buf, sizeof buf, 0) == 5 && buf[0] == 'h' && buf[4] == 'o')
        score += 64;

    /* 8. Non-blocking and empty: WSAEWOULDBLOCK, not a wait */
    arg = 1;
    if (WIOCTLSOCKET(as, 0x8004667EL, &arg) == 0
        && WRECV(as, buf, sizeof buf, 0) == -1
        && WSAGETLASTERROR() == 10035)
        score += 128;

    /* 9. inet_addr, and inet_ntoa back */
    ip = WINET_NTOA(WINET_ADDR("127.0.0.1"));
    if (WINET_ADDR("127.0.0.1") == 0x0100007FL && ip && ip[0] == '1'
        && ip[3] == '.' && ip[8] == '1' && ip[9] == 0)
        score += 256;

    /* 10. gethostbyname of localhost, in a structure of the task's own */
    h = WGETHOSTBYNAME("localhost");
    if (h && h->len == 4 && h->type == 2 && h->addrs && h->addrs[0]
        && *(DWORD __far *)h->addrs[0] == 0x0100007FL)
        score += 512;

    /* 11. A service by name, its port in network order */
    sv = WGETSERVBYNAME("http", "tcp");
    if (sv && sv->port == (short)WHTONS(80) && sv->proto && sv->proto[0] == 't')
        score += 1024;

    /* 12. The byte order itself */
    if (WHTONS(0x1234) == 0x3412) score += 2048;

    /* 13. Closed, and cleaned up */
    if (WCLOSESOCKET(as) == 0 && WCLOSESOCKET(cs) == 0
        && WCLOSESOCKET(ls) == 0 && WCLOSESOCKET(ls) == -1
        && WSAGETLASTERROR() == 10038 && WSACLEANUP() == 0)
        score += 4096;

    /* 14. And after the cleanup, refused as not started */
    if (WSOCKET(2, 1, 0) == 0xFFFF && WSAGETLASTERROR() == 10093)
        score += 8192;

    ENDDIALOG(hdlg, score);
    return 1;
}

/* ------------------------------------------------------------------ */
/*
 * **PASS 35: DDEML**, the DDE Management Library, which is a module the
 * kernel is (ddeml.c). Two instances in this one task, a server and a
 * client, and one callback serving both - the module's own 16-bit code,
 * called with the 28-byte frame the library's callback takes. A whole
 * conversation: the service registered, a connect, a request, an execute,
 * a poke, an advise loop, the conversation's state, a disconnect the
 * server is told about, and the refusals.
 */
extern WORD  __far __pascal DDEINITIALIZE(DWORD __far *id, void __far *cb,
                                          DWORD cmd, DWORD res);
extern int   __far __pascal DDEUNINITIALIZE(DWORD id);
extern DWORD __far __pascal DDECONNECT(DWORD id, DWORD svc, DWORD topic,
                                       void __far *cc);
extern int   __far __pascal DDEDISCONNECT(DWORD conv);
extern WORD  __far __pascal DDEQUERYCONVINFO(DWORD conv, DWORD xact,
                                             void __far *info);
extern DWORD __far __pascal DDECLIENTTRANSACTION(void __far *data, DWORD cb,
                                                 DWORD conv, DWORD item,
                                                 WORD fmt, WORD type,
                                                 DWORD timeout,
                                                 DWORD __far *result);
extern int   __far __pascal DDEPOSTADVISE(DWORD id, DWORD topic, DWORD item);
extern DWORD __far __pascal DDECREATEDATAHANDLE(DWORD id, void __far *src,
                                                DWORD cb, DWORD off,
                                                DWORD item, WORD fmt,
                                                WORD flags);
extern DWORD __far __pascal DDEGETDATA(DWORD h, void __far *dst, DWORD max,
                                       DWORD off);
extern int   __far __pascal DDEFREEDATAHANDLE(DWORD h);
extern WORD  __far __pascal DDEGETLASTERROR(DWORD id);
extern DWORD __far __pascal DDECREATESTRINGHANDLE(DWORD id,
                                                  const char __far *s,
                                                  int cp);
extern int   __far __pascal DDEFREESTRINGHANDLE(DWORD id, DWORD hsz);
extern DWORD __far __pascal DDEQUERYSTRING(DWORD id, DWORD hsz,
                                           char __far *buf, DWORD max,
                                           int cp);
extern DWORD __far __pascal DDENAMESERVICE(DWORD id, DWORD h1, DWORD h2,
                                           WORD cmd);
extern int   __far __pascal DDECMPSTRINGHANDLES(DWORD a, DWORD b);

static DWORD dde_srv, dde_cli, dde_topic, dde_item;
static int   dde_seen;          /* what the callback was told, a bit each */
static char  dde_buf[16];

static int dde_eq(const char __far *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

DWORD __far __pascal ApiTestDdeCb(WORD type, WORD fmt, DWORD conv,
                                  DWORD hsz1, DWORD hsz2, DWORD data,
                                  DWORD d1, DWORD d2)
{
    (void)conv; (void)d1; (void)d2;
    switch (type) {
    case 0x1062:                                    /* XTYP_CONNECT */
        if (hsz1 == dde_topic) { dde_seen |= 1; return 1; }
        return 0;
    case 0x20B0:                                    /* XTYP_REQUEST */
        if (hsz2 == dde_item && fmt == 1)
            return DDECREATEDATAHANDLE(dde_srv, "hello", 6, 0, hsz2, 1, 0);
        return 0;
    case 0x4050:                                    /* XTYP_EXECUTE */
        dde_buf[0] = 0;
        DDEGETDATA(data, dde_buf, sizeof dde_buf, 0);
        if (dde_eq(dde_buf, "[go]")) { dde_seen |= 2; return 0x8000; }
        return 0;
    case 0x4090:                                    /* XTYP_POKE */
        dde_buf[0] = 0;
        DDEGETDATA(data, dde_buf, sizeof dde_buf, 0);
        if (hsz2 == dde_item && dde_eq(dde_buf, "xyz")) {
            dde_seen |= 4;
            return 0x8000;
        }
        return 0;
    case 0x1030:                                    /* XTYP_ADVSTART */
        return hsz2 == dde_item;
    case 0x2022:                                    /* XTYP_ADVREQ */
        return DDECREATEDATAHANDLE(dde_srv, "advise", 7, 0, hsz2, 1, 0);
    case 0x4010:                                    /* XTYP_ADVDATA */
        dde_buf[0] = 0;
        DDEGETDATA(data, dde_buf, sizeof dde_buf, 0);
        if (dde_eq(dde_buf, "advise")) dde_seen |= 8;
        return 0x8000;
    case 0x80C2:                                    /* XTYP_DISCONNECT */
        dde_seen |= 16;
        return 0;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/*
 * **PASS 37: DPMI, AS A WIN16 PROGRAM ASKS FOR IT.** 386 enhanced Windows
 * was a DPMI host to every program, and a library could call INT 31h
 * for what KERNEL's selector calls did not offer - MSVIDEO.DLL reads its
 * own code descriptor and sets the D bit on it. Until December 2026 this
 * kernel took every INT 31h from 16-bit code as a callback coming back,
 * so the first one unwound its caller. Each answer is checked against
 * KERNEL's own selector calls, which reach the LDT by another road; and
 * the two refusals are what keep a program inside ring 3.
 */
extern DWORD __far __pascal GETSELECTORBASE(WORD sel);
extern DWORD __far __pascal GETSELECTORLIMIT(WORD sel);

/* AX after INT 31h, or 0xFFFF when the carry said it failed. */
WORD dpmi_call(WORD ax, WORD bx, WORD cx, WORD dx);
#pragma aux dpmi_call =         \
    "int 0x31"                  \
    "sbb cx, cx"                \
    "or ax, cx"                 \
    parm [ax] [bx] [cx] [dx] value [ax] modify [cx dx];

WORD dpmi_cx(WORD ax, WORD bx);
#pragma aux dpmi_cx =           \
    "int 0x31"                  \
    parm [ax] [bx] value [cx] modify [ax dx];

WORD dpmi_dx(WORD ax, WORD bx);
#pragma aux dpmi_dx =           \
    "int 0x31"                  \
    parm [ax] [bx] value [dx] modify [ax cx];

/* 000Bh and 000Ch with ES:DI on a buffer in DGROUP; the carry, as 1 or 0. */
WORD dpmi_desc(WORD ax, WORD sel, WORD di);
#pragma aux dpmi_desc =         \
    "push es"                   \
    "push ds"                   \
    "pop es"                    \
    "int 0x31"                  \
    "pop es"                    \
    "sbb ax, ax"                \
    "neg ax"                    \
    parm [ax] [bx] [di] value [ax];

WORD dpmi_ds(void);
#pragma aux dpmi_ds = "mov ax, ds" value [ax];

/* A byte through a selector, at offset nought. */
unsigned char peek0(WORD sel);
#pragma aux peek0 =             \
    "push ds"                   \
    "mov ds, ax"                \
    "mov al, ds:[0]"            \
    "pop ds"                    \
    parm [ax] value [al];

static unsigned char g_desc[8], g_desc2[8];
static unsigned char g_peek = 0xA5;

int __far __pascal ApiTestDpmiProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    WORD ds = dpmi_ds(), sel;
    DWORD base, lim;
    int score = 0, i;

    (void)wp; (void)lp;
    if (msg != WM_INITDIALOG) return 0;

    /* 1. The version: 0.90, and the carry clear. */
    if (dpmi_call(0x0400, 0, 0, 0) == 0x005A) score += 1;

    /* 2. DGROUP's base, which GetSelectorBase also answers. */
    base = (DWORD)dpmi_cx(0x0006, ds) << 16 | dpmi_dx(0x0006, ds);
    if (base == GETSELECTORBASE(ds)) score += 2;

    /* 3. Its descriptor's eight bytes, the limit in the first two and the
          base in bytes 2, 3, 4 and 7. */
    lim = GETSELECTORLIMIT(ds);
    if (dpmi_desc(0x000B, ds, (WORD)(DWORD)(void __near *)g_desc) == 0
        && (g_desc[0] | (WORD)g_desc[1] << 8) == (WORD)lim
        && ((DWORD)g_desc[2] | (DWORD)g_desc[3] << 8
            | (DWORD)g_desc[4] << 16 | (DWORD)g_desc[7] << 24) == base)
        score += 4;

    /* 4. A descriptor of its own, aimed at DGROUP with 0007h and 0008h:
          the byte it reads is the one DGROUP holds. */
    sel = dpmi_call(0x0000, 0, 1, 0);
    if (sel != 0xFFFF && sel
        && dpmi_call(0x0007, sel, (WORD)(base >> 16), (WORD)base) != 0xFFFF
        && dpmi_call(0x0008, sel, 0, 0xFFFF) != 0xFFFF) {
        WORD off = (WORD)(DWORD)(void __near *)&g_peek;

        if (dpmi_call(0x0007, sel, (WORD)((base + off) >> 16),
                      (WORD)(base + off)) != 0xFFFF
            && peek0(sel) == 0xA5)
            score += 8;
    }

    /* 5. Written back with 000Ch and read again, unchanged - the D bit
          set as MSVIDEO sets it on its own. */
    if (sel && sel != 0xFFFF
        && dpmi_desc(0x000B, sel, (WORD)(DWORD)(void __near *)g_desc2) == 0) {
        g_desc2[6] |= 0x40;
        if (dpmi_desc(0x000C, sel, (WORD)(DWORD)(void __near *)g_desc2) == 0
            && dpmi_desc(0x000B, sel, (WORD)(DWORD)(void __near *)g_desc) == 0) {
            for (i = 0; i < 8 && g_desc[i] == g_desc2[i]; i++) ;
            if (i == 8) score += 16;
        }
    }

    /* 6. **A SYSTEM DESCRIPTOR IS REFUSED**: the S bit cleared makes the
          eight bytes an LDT or a gate, which would reach past ring 3. */
    if (sel && sel != 0xFFFF) {
        g_desc2[5] &= (unsigned char)~0x10;
        if (dpmi_desc(0x000C, sel, (WORD)(DWORD)(void __near *)g_desc2) == 1)
            score += 32;
        g_desc2[5] |= 0x10;
        g_desc2[5] &= (unsigned char)~0x60;     /* and ring 0 */
        if (dpmi_desc(0x000C, sel, (WORD)(DWORD)(void __near *)g_desc2) == 1)
            score += 64;
    }

    /* 7. Freed, and a function this host does not have refused with
          8001h rather than unwinding anything. */
    if (sel && sel != 0xFFFF && dpmi_call(0x0001, sel, 0, 0) != 0xFFFF
        && dpmi_call(0x0300, 0, 0, 0) == 0xFFFF)
        score += 128;

    ENDDIALOG(hdlg, score);
    return 1;
}

int __far __pascal ApiTestDdeProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    static char buf[16];
    static unsigned char info[60];
    static DWORD res;
    DWORD svc, other, conv, h;
    int score = 0;

    (void)wp; (void)lp;
    if (msg != WM_INITDIALOG) return 0;
    dde_srv = dde_cli = 0;
    dde_seen = 0;

    /* 1. Two instances, a server and a client */
    if (DDEINITIALIZE(&dde_srv, (void __far *)ApiTestDdeCb, 0, 0) == 0
        && DDEINITIALIZE(&dde_cli, (void __far *)ApiTestDdeCb, 0x10, 0) == 0
        && dde_srv && dde_cli && dde_srv != dde_cli)
        score += 1;

    /* 2. String handles: one string, two spellings, one handle */
    svc = DDECREATESTRINGHANDLE(dde_srv, "ApiTestDde", 1004);
    dde_topic = DDECREATESTRINGHANDLE(dde_srv, "Topic", 1004);
    dde_item = DDECREATESTRINGHANDLE(dde_srv, "Item", 1004);
    other = DDECREATESTRINGHANDLE(dde_cli, "APITESTDDE", 1004);
    if (svc && svc == other && DDECMPSTRINGHANDLES(svc, dde_topic) != 0
        && DDEQUERYSTRING(dde_cli, dde_item, buf, sizeof buf, 1004) == 4
        && dde_eq(buf, "Item"))
        score += 2;

    /* 3. The service registered, and a client connected to it, the
          server having been asked about the topic */
    conv = 0;
    if (DDENAMESERVICE(dde_srv, svc, 0, 1)) {
        conv = DDECONNECT(dde_cli, svc, dde_topic, 0);
        if (conv && (dde_seen & 1)) score += 4;
    }

    /* 4. A request answers the server's data */
    h = DDECLIENTTRANSACTION(0, 0, conv, dde_item, 1, 0x20B0, 5000, &res);
    buf[0] = 0;
    if (h && DDEGETDATA(h, buf, sizeof buf, 0) == 6 && dde_eq(buf, "hello"))
        score += 8;
    if (h) DDEFREEDATAHANDLE(h);

    /* 5. An execute reaches the server, which acknowledges it */
    if (DDECLIENTTRANSACTION("[go]", 5, conv, 0, 0, 0x4050, 5000, &res) == 1
        && (dde_seen & 2) && (res & 0x8000))
        score += 16;

    /* 6. A poke, with its item */
    if (DDECLIENTTRANSACTION("xyz", 4, conv, dde_item, 1, 0x4090, 5000, &res)
        == 1 && (dde_seen & 4))
        score += 32;

    /* 7. An advise loop: started, and the data the server posts reaches
          the client's callback */
    if (DDECLIENTTRANSACTION(0, 0, conv, dde_item, 1, 0x1030, 5000, &res) == 1
        && DDEPOSTADVISE(dde_srv, dde_topic, dde_item) && (dde_seen & 8))
        score += 64;

    /* 8. The conversation's state: connected, a client, local, advising */
    info[0] = 60; info[1] = 0;
    if (DDEQUERYCONVINFO(conv, 0xFFFFFFFFL, info) == 60
        && (*(WORD *)(info + 32) & 0x17) == 0x17
        && *(DWORD *)(info + 20) == dde_topic)
        score += 128;

    /* 9. A data handle the program makes, read back at an offset */
    h = DDECREATEDATAHANDLE(dde_cli, "abcdef", 7, 2, 0, 1, 0);
    buf[0] = 0;
    if (h && DDEGETDATA(h, 0, 0, 0) == 9 && DDEGETDATA(h, buf, 3, 2) == 3
        && buf[0] == 'a' && buf[2] == 'c' && DDEFREEDATAHANDLE(h)
        && !DDEFREEDATAHANDLE(h))
        score += 256;

    /* 10. Disconnected, and the server is told */
    if (DDEDISCONNECT(conv) && (dde_seen & 16)) score += 512;

    /* 11. Nothing more on a conversation that has ended */
    if (DDECLIENTTRANSACTION(0, 0, conv, dde_item, 1, 0x20B0, 1000, &res)
        == 0)
        score += 1024;

    /* 12. Nobody serves a name nobody registered, and the error says so */
    if (DDECONNECT(dde_cli, dde_item, dde_topic, 0) == 0
        && DDEGETLASTERROR(dde_cli) == 0x400A && DDEGETLASTERROR(dde_cli) == 0)
        score += 2048;

    /* 13. The strings given back */
    if (DDEFREESTRINGHANDLE(dde_cli, other)
        && DDEFREESTRINGHANDLE(dde_srv, svc)
        && DDEFREESTRINGHANDLE(dde_srv, dde_topic)
        && DDEFREESTRINGHANDLE(dde_srv, dde_item))
        score += 4096;

    /* 14. Both instances ended, and an ended one is not there any more */
    if (DDEUNINITIALIZE(dde_srv) && DDEUNINITIALIZE(dde_cli)
        && !DDEUNINITIALIZE(dde_cli))
        score += 8192;

    ENDDIALOG(hdlg, score);
    return 1;
}

int __far __pascal ApiTestFindProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        int n, i;

        (void)wp; (void)lp;

        if (GETDRIVETYPE(2) == 0) goto no_volume;

        /*
         * 1. A pattern that matches exactly one file. `HELLO.TXT` is on
         *    every volume this project builds and `vfstest.c` knows its
         *    length, so the SIZE is what makes this a check rather than
         *    a sighting.
         */
        if (find_first("C:\\HELLO.TXT", A_NORMAL))
            score += 1;

        /*
         * 2. The name comes back as 8.3 and NUL-terminated - and the
         *    field is thirteen bytes, which is where the long-name
         *    guarantee is kept. A long name has no route into it.
         */
        if (g_dta.name[0] == 'H' && g_dta.name[1] == 'E' &&
            g_dta.name[5] == '.' && g_dta.name[8] == 'T' &&
            g_dta.name[9] == 0)
            score += 2;

        /* 3. And there is exactly one of it. */
        if (!find_next())
            score += 4;

        /*
         * 4-5. A WILDCARD matches the name and the extension
         *      SEPARATELY, which 16.17 recorded for the file dialog's
         *      own glob: `*.TXT` on a volume holding HELLO.TXT,
         *      README.TXT and a long name has to find the two short
         *      ones and no more. Counting is the check; which order
         *      they arrive in is the directory's business.
         */
        n = 0;
        if (find_first("C:\\*.TXT", A_NORMAL)) {
            n = 1;
            while (find_next() && n < 50) n++;
        }
        if (n >= 2) score += 8;

        /*
         * And `*.DAT` finds FEWER, which is what says the extension was
         * matched rather than ignored: a glob that answered `*.*` would
         * count every one of the volume's fourteen entries for both.
         *
         * **THE TEST IS `i < n` RATHER THAN `i == 1`**, and the first
         * version was the second. Two `.DAT` files turn up on this
         * volume - `BIG.DAT`, which `mkdisk.sh` always writes, and
         * `WINTUTOR.DAT`, which it copies only if whoever is building
         * this holds a copy. So an exact count is a fixture that
         * depends on somebody's install media, which is the thing
         * 16.24 wrote down about a milestone whose only check needs
         * one. The RELATION is what the glob is being asked about and
         * it holds either way.
         */
        i = 0;
        if (find_first("C:\\*.DAT", A_NORMAL)) {
            i = 1;
            while (find_next() && i < 50) i++;
        }
        if (i >= 1 && i < n) score += 16;

        /*
         * 6. **A SEARCH THAT MATCHES NOTHING IS A REFUSAL, NOT AN EMPTY
         *    SUCCESS.** A caller that got zero back would walk a DTA
         *    holding whatever was in it before.
         */
        if (!find_first("C:\\NOSUCH.ZZZ", A_NORMAL))
            score += 32;

        /*
         * 7. And a FindNext with no search behind it refuses too, which
         *    is what a caller gets if it reads a DTA this kernel has no
         *    record of - 17.6 keys the search on the DTA's address, so
         *    an unknown one has nothing to advance.
         */
        {
            static struct apidta other;

            for (i = 0; i < (int)sizeof(other); i++)
                ((char *)&other)[i] = 0;
            dos_setdta((WORD)(DWORD)(void __near *)&other);
            if (dos_findnext() == 0) score += 64;
        }

        /*
         * 8. A DIRECTORY is found only when the mask asks for one,
         *    which is the documented rule: READONLY and ARCHIVE never
         *    exclude anything and the other three bits do. `SUB` is on
         *    every volume `mkdisk.sh` builds.
         */
        if (find_first("C:\\SUB", A_SUBDIR) &&
            (g_dta.attr & A_SUBDIR) &&
            !find_first("C:\\SUB", A_NORMAL))
            score += 128;

no_volume:
        /*
         * **AND wsprintf's RETURN, WHICH IS WHAT 17.6's APPLET WAS
         * READING.** It is documented to answer the number of
         * characters written, and an applet that accumulated
         * `n += wsprintf(buf + n, ...)` produced one preview where
         * there should have been two and an empty one where there
         * should have been a date - while a single call whose return
         * nobody read came out perfect.
         *
         * **THIS IS WHERE THE QUESTION CAN BE ASKED CLEANLY.** A `.CPL`
         * is a library, so SS and DS are different segments in it and a
         * far pointer built from an auto is a second suspect; this
         * module is an APPLICATION, where they are one. Fourth instance
         * of "a value a caller COMPUTES with rather than tests", after
         * NUMCOLORS, NUMPENS and `INT 21h AH=47h`'s AL - and the first
         * of the four that is a LENGTH.
         */
        {
            static char out[40];
            int got;

            out[0] = 0;
            got = WSPRINTF(out, "%d-%s-%02d", 5, (const char __far *)"ab",
                           7);
            if (out[0] == '5' && out[1] == '-' && out[2] == 'a' &&
                out[3] == 'b' && out[4] == '-' && out[5] == '0' &&
                out[6] == '7' && out[7] == 0)
                score += 256;
            if (got == 7) score += 512;
        }

        /*
         * **AND THE CENSUS ITSELF IS CHECKED**, because an entry point
         * a pass branches on is one the pass has to be right about. 0
         * is A: and there is none here; 25 is Z: and there is none of
         * that either; a number past the alphabet is refused rather
         * than indexed. Those three need no volume, so they are scored
         * whichever side of the census this run is.
         *
         * **THE CONVENTION IS WHAT THIS CATCHES.** The DOS spelling
         * had been applied to the Windows entry point since 11.6, so
         * `GETDRIVETYPE(2)` answered about B: - and a program asking
         * about its own drive was told that drive does not exist. See
         * `Win16GetDriveType`.
         */
        if (GETDRIVETYPE(0) == 0)  score += 1024;   /* A:, absent */
        if (GETDRIVETYPE(25) == 0) score += 2048;   /* Z:, absent */
        if (GETDRIVETYPE(99) == 0) score += 4096;   /* not a letter */

        /*
         * 14. **DOS3Call CARRIES ITS FUNCTION IN AH**, and until 17.9 the
         *     thunk's own index overwrote it - so every caller asked for
         *     function 00, which is TERMINATE, and was answered as
         *     though that had worked. CARDFILE.EXE writes its cards
         *     through it and never got a byte out. GetVersion is asked
         *     because its answer is known and is not zero: the major
         *     version in AL, the minor in AH.
         */
        if ((DOS3CALL(0x3000) & 0xFF) == 6) score += 8192;

        ENDDIALOG(hdlg, score);
        return 1;
    }
    return 0;
}

int __far __pascal ApiTestSpiProc(WORD hdlg, WORD msg, WORD wp, LONG lp)
{
    if (msg == WM_INITDIALOG) {
        int score = 0;
        WORD w = 0, hdc;
        struct rect16 wa;
        struct logfont16 lf;
        int i;

        (void)wp; (void)lp;

        hdc = GETDC(0);

        /* 1-2. **THE ICON GRID IS THE ONE THE SHELL DRAWS ON**, 75
                across and 72 down, measured in 9.4 off the 640x480
                capture. A second copy inside the handler would answer
                these two and disagree with the screen. */
        w = 0;
        if (SYSTEMPARAMETERSINFO(13 /* ICONHORIZONTALSPACING */, 0, &w, 0)
            && w == 75)
            score += 1;
        w = 0;
        if (SYSTEMPARAMETERSINFO(24 /* ICONVERTICALSPACING */, 0, &w, 0)
            && w == 72)
            score += 2;

        /* 3. The working area is the whole screen, because nothing here
              reserves any - which is true and is what 3.11 answered. */
        wa.left = wa.top = wa.right = wa.bottom = -1;
        if (SYSTEMPARAMETERSINFO(48 /* GETWORKAREA */, 0, &wa, 0)
            && wa.left == 0 && wa.top == 0
            && wa.right == GETSYSTEMMETRICS(0 /* SM_CXSCREEN */)
            && wa.bottom == GETSYSTEMMETRICS(1 /* SM_CYSCREEN */))
            score += 4;

        /* 4-7. **THE ICON TITLE FONT IS THE ONE FONT THERE IS**, and
                every field of it has to agree with what GDI answers
                through its own entry points - which is the whole point
                of asking here rather than inside the kernel. */
        for (i = 0; i < (int)sizeof lf; i++) ((char __far *)&lf)[i] = 0x7F;
        if (SYSTEMPARAMETERSINFO(31 /* GETICONTITLELOGFONT */, 0, &lf, 0)) {
            struct textmetric16 tm;
            char face[32];

            score += 8;

            if (GETTEXTMETRICS(hdc, &tm)
                && lf.lfHeight == tm.tmHeight)
                score += 16;

            /* The face name, which 16.48 gave one home after finding
               three copies of the string in this kernel. */
            face[0] = 0;
            GETTEXTFACE(hdc, (int)sizeof face, face);
            if (same(lf.lfFaceName, face)) score += 32;

            /* And the fields a zeroed structure would also have: a
               weight that is not zero says the structure was filled
               rather than merely cleared. */
            if (lf.lfWeight == 400 && lf.lfItalic == 0
                && lf.lfEscapement == 0)
                score += 64;
        }

        /* 8. **AN INDEX NOBODY ANSWERS IS REFUSED**, which is what stops
              a program laying itself out against a stale buffer. 2 is
              SPI_SETBEEP's neighbour SPI_GETMOUSE, which this does not
              answer. */
        if (!SYSTEMPARAMETERSINFO(3 /* GETMOUSE */, 0, &w, 0)) score += 128;

        /* 9. And so is a GET with nowhere to put the answer, which is
              the other way a caller gets nothing back. */
        if (!SYSTEMPARAMETERSINFO(13, 0, (void __far *)NULL16, 0))
            score += 256;

        /* 10-11. **THE DOUBLE CLICK TIME AND THE BUTTON SWAP ALREADY
                  HAVE ONE HOME APIECE**, so this is a second door onto
                  them rather than a second copy - which is checked by
                  setting through this call and reading back through the
                  entry point that owns the value. Put back afterwards,
                  because 500 ms is what every later check runs under. */
        SYSTEMPARAMETERSINFO(32 /* SETDOUBLECLICKTIME */, 650, 0L, 0);
        if (GETDOUBLECLICKTIME() == 650) score += 512;
        SYSTEMPARAMETERSINFO(32, 500, 0L, 0);
        if (GETDOUBLECLICKTIME() == 500) score += 1024;

        /* 12. The border width, which lives in WIN.INI because that is
               where 3.x kept it - and `mkdisk.sh` writes a 3. A machine
               with no writable volume still answers, because the default
               is the same number. */
        w = 0;
        if (SYSTEMPARAMETERSINFO(5 /* GETBORDER */, 0, &w, 0)
            && w >= 1 && w <= 50)
            score += 2048;

        ENDDIALOG(hdlg, score);
        return 1;
    }

    return 0;
}

/*
 * Twenty checks rather than sixteen, so the result no longer fits in a
 * word: DX:AX carries it and a full pass is 0x000FFFFF. The four that
 * were added are the local heap, which milestone 16.2 built and which
 * nothing had called until now.
 */
DWORD __far __pascal apitest_main(void)
{
    DWORD total = 0;
    WORD hdc, brush, stock, menu, hwnd;
    WORD block, again;
    WORD inst;
    WORD gh;
    char *p;
    char __far *fp;
    DWORD prev;
    LONG sent;

    /*
     * **THE ONE PLACE IN THIS MODULE THAT IS INSIDE NO MESSAGE AT ALL**,
     * which is what makes it the control for InSendMessage: WinMain is
     * reached by the loader entering the module rather than by anything
     * sending or dispatching, so the answer here has to be FALSE. Every
     * other bit of the 16.36 pass would pass on a function that answered
     * TRUE always; this is the one that would not.
     */
    sing_insend_at_start = INSENDMESSAGE();

    /* ---- objects ---------------------------------------------- */

    stock = GETSTOCKOBJECT(0);            /* WHITE_BRUSH */
    if (stock) total += 1;

    brush = CREATESOLIDBRUSH(0x000000FFul);
    if (brush) total += 2;
    if (brush && DELETEOBJECT(brush)) total += 4;

    menu = CREATEMENU();
    if (menu) total += 8;
    if (menu && DESTROYMENU(menu)) total += 16;

    /* A refusal, which is what says the call reached real code: handle
       zero is not a window and must come back false. */
    if (!ISWINDOW(0)) total += 32;

    /* ---- a device context, and the sign of a coordinate -------- */

    hdc = GETDC(0);
    if (hdc) {
        total += 64;

        /* A DWORD out and the previous one back, in DX:AX. */
        SETBKCOLOR(hdc, 0x00112233ul);
        prev = SETBKCOLOR(hdc, 0x00445566ul);
        if (prev == 0x00112233ul) total += 128;

        /*
         * THE SIGN CHECK. MoveTo returns where the pen was, so setting a
         * negative position and reading it back is a round trip through
         * the 16-to-32 widening and the 32-to-16 narrowing at once. If
         * the argument were read unsigned the answer would be 0xFFFD
         * rather than -3 on the way in, and the value that came back
         * would not match.
         */
        MOVETO(hdc, -3, -4);
        prev = MOVETO(hdc, 0, 0);
        if (prev == 0xFFFCFFFDul) total += 256;

        if (SELECTOBJECT(hdc, stock)) total += 512;

        /* A far pointer into DGROUP, measured and then drawn. */
        if ((GETTEXTEXTENT(hdc, sample, 3) & 0xFFFF) > 0)
            total += 1024;
        if (TEXTOUT(hdc, 0, 0, sample, 3)) total += 2048;

        RELEASEDC(0, hdc);
    }

    /* ---- the class, the window, and the way back --------------- */

    wc.style         = 0;
    wc.lpfnWndProc   = (void __far *)ApiTestProc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = 0;
    wc.hCursor       = 0;
    wc.hbrBackground = stock;
    wc.lpszMenuName  = (const char __far *)NULL16;
    wc.lpszClassName = classname;

    if (REGISTERCLASS(&wc)) {
        total += 4096;

        hwnd = CREATEWINDOW(classname, title, 0x00C00000ul,
                            10, 10, 120, 80, 0, 0, 0, NULL16);
        if (hwnd) {
            total += 8192;

            /* WM_CREATE reached this module's own procedure while
               CreateWindow was still running. */
            if (created) total += 16384;

            /* And again, on demand, with every argument folded in:
               0x0007 + 0x00020000 + 1 = 0x00020008. */
            sent = SENDMESSAGE(hwnd, WM_USER, 7, 0x00020000L);
            if (sent == 0x00020008L) total += 32768u;

            GETCLIENTRECT(hwnd, rect);
            DESTROYWINDOW(hwnd);
        }
    }

    /* ---- the local heap, milestone 16.2 -------------------------- */

    /*
     * The heap lives inside THIS MODULE'S automatic data segment, out of
     * the space its own link script asked for - which is why LocalAlloc
     * takes no heap argument and why the handle is a near pointer into
     * DS. That is the whole reason a plain `char *` works here: in the
     * small model a near pointer IS a DGROUP offset, and a local handle
     * is exactly that.
     */
    block = LOCALALLOC(0x0040, 64);       /* LMEM_ZEROINIT */
    if (block) total += 0x00010000L;

    if (block) {
        p = (char *)block;

        /* Zeroed on request, then written and read back - which is what
           says the offset really points into our own segment rather than
           at something that merely accepted the call. */
        if (p[0] == 0 && p[63] == 0) {
            p[0]  = 'w';
            p[63] = '!';
            if (p[0] == 'w' && p[63] == '!') total += 0x00020000L;
        }

        if (LOCALSIZE(block) >= 64 && LOCALLOCK(block) == block)
            total += 0x00040000L;

        /*
         * Zero means it worked, which is LocalFree's convention and the
         * opposite of most of the API. Then the same size is asked for
         * again: it has to come back, because a heap that never reuses
         * what it freed passes every test until it runs out.
         */
        if (LOCALFREE(block) == 0) {
            again = LOCALALLOC(0, 64);
            if (again) total += 0x00080000L;
        }
    }

    /* ---- resources, milestone 16.4 ------------------------------ */

    /*
     * An HINSTANCE is a DGROUP selector, which this module can read off
     * a far pointer to any of its own statics - it has no C runtime and
     * therefore never called InitTask to be told.
     */
    inst = (WORD)((DWORD)(const void __far *)menuname >> 16);
    self_inst = inst;

    if (LOADSTRING(inst, 1, strbuf, sizeof(strbuf)) == 5
        && same(strbuf, "first"))
        total += 0x00100000L;

    /*
     * THE BLOCK BOUNDARY. String 20 is not in the resource that holds 1
     * and 2: strings are stored sixteen at a time, so it lives in block
     * 2 as the fourth entry. A reader that treats the id as a resource
     * number finds the first two and misses this one.
     */
    if (LOADSTRING(inst, 20, strbuf, sizeof(strbuf)) == 23
        && same(strbuf, "across a block boundary"))
        total += 0x00200000L;

    /*
     * A menu built from the resource, and then reached into: the popup
     * behind the first bar item has to exist, which it cannot if the
     * tree was walked as a flat list.
     */
    menu = LOADMENU(inst, menuname);
    if (menu) {
        total += 0x00400000L;
        if (GETSUBMENU(menu, 0) && GETSUBMENU(menu, 1)
            && !GETSUBMENU(menu, 2))
            total += 0x00800000L;
    }

    if (LOADACCELERATORS(inst, accelname)) total += 0x01000000L;

    /* ---- the global heap, milestone 16.5 ------------------------- */

    /*
     * GMEM_MOVEABLE | GMEM_ZEROINIT. Moveable is asked for on purpose:
     * nothing here moves, so the only way a program could tell is if a
     * moveable allocation behaved differently from a fixed one, and it
     * must not.
     */
    gh = GLOBALALLOC(0x0002 | 0x0040, 4096L);
    if (gh) total += 0x02000000L;

    if (gh) {
        fp = (char __far *)GLOBALLOCK(gh);

        /*
         * **THIS IS THE CHECK THAT MATTERS.** A global block is its own
         * SEGMENT, so what comes back is a far pointer at offset zero
         * into memory this module has no other way to reach - not an
         * offset into DGROUP, which is what LocalAlloc gives. Writing
         * the last byte of four kilobytes and reading it back says the
         * selector really describes the whole block: a limit set wrong
         * faults here rather than quietly working.
         */
        if (fp) {
            total += 0x04000000L;

            if (fp[0] == 0 && fp[4095] == 0) {
                fp[0]    = 'G';
                fp[4095] = 'X';
                if (fp[0] == 'G' && fp[4095] == 'X')
                    total += 0x08000000L;
            }
        }

        if (GLOBALSIZE(gh) == 4096L && GLOBALHANDLE(gh) == gh)
            total += 0x10000000L;

        /*
         * Unlocking reports zero when the block is fully unlocked, and
         * freeing a LOCKED block has to be refused - so this does them
         * in the wrong order first, on purpose.
         */
        if (GLOBALFREE(gh) == gh) total += 0x20000000L;

        GLOBALUNLOCK(gh);
        if (GLOBALFREE(gh) == 0) total += 0x40000000L;
    }

    /* ---- the dialog manager, milestone 16.8 --------------------- */

    /*
     * **MakeProcInstance FIRST**, which is what a 1993 program had to do
     * before handing any callback to Windows: it produced a thunk that
     * loaded the instance's data segment. It is a pass-through on this
     * kernel - see win16kernel.c - and calling it anyway is the point,
     * because a program that skips it is not the program being tested.
     */
    {
        void __far *dp = MAKEPROCINSTANCE((void __far *)ApiTestDlgProc,
                                          inst);

        if (dp) {
            void __far *ap = MAKEPROCINSTANCE((void __far *)ApiTestApiProc,
                                              inst);

            void __far *rp = MAKEPROCINSTANCE((void __far *)ApiTestRectProc,
                                              inst);
            void __far *bp = MAKEPROCINSTANCE((void __far *)ApiTestDibProc,
                                              inst);
            void __far *op = MAKEPROCINSTANCE((void __far *)ApiTestRopProc,
                                              inst);
            void __far *lp2 = MAKEPROCINSTANCE((void __far *)ApiTestListProc,
                                               inst);
            void __far *cp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestComboProc, inst);
            void __far *xp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestClsDlgProc, inst);
            void __far *sp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestShellProc, inst);
            void __far *mp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestMapProc, inst);
            void __far *hp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestHookProc, inst);
            void __far *ep = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestMultiProc, inst);
            void __far *pp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestPropProc, inst);
            void __far *gp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestRgnProc, inst);
            void __far *kp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestRegProc, inst);
            void __far *dp2 = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestDllProc, inst);
            void __far *tp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestCommProc, inst);
            void __far *np = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestIconProc, inst);
            void __far *vp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestWaveProc, inst);
            void __far *yp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestMciProc, inst);
            void __far *avp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestVideoProc, inst);
            void __far *qp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestPaintProc, inst);
            void __far *zp = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestMmioProc, inst);
            void __far *bp2 = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestScrollProc, inst);
            void __far *cp2 = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestCurProc, inst);
            void __far *ep2 = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestOleProc, inst);
            void __far *fp2 = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestSingProc, inst);
            void __far *gp2 = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestHeapProc, inst);
            void __far *hk2 = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestJrnProc, inst);
            void __far *zm = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestZoomProc, inst);
            void __far *mn = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestMenuProc, inst);
            void __far *si = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestSpiProc, inst);
            void __far *ob = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestObmProc, inst);
            void __far *fd = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestFindProc, inst);
            void __far *ws = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestWskProc, inst);
            void __far *dd = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestDdeProc, inst);
            void __far *dm = MAKEPROCINSTANCE(
                                 (void __far *)ApiTestDpmiProc, inst);

            /*
             * **WHAT THE WAVE PASS ANSWERS DEPENDS ON THE MACHINE**, and
             * that is the honest construction rather than a dodge: five
             * of its fourteen bits need a device to be open, so on a
             * machine with no sound card they are not earned and are not
             * claimed. The same census the pass asks is asked here.
             */
            int wavewant = WAVEOUTGETNUMDEVS() ? 16383 : 511;
            /*
             * **AND THE SAME CONSTRUCTION FOR THE DIRECTORY SEARCH**,
             * where the hardware is a disk: eight of pass 33's thirteen
             * bits are arithmetic against the volume `mkdisk.sh` builds
             * and `make test-input` attaches no disks at all. The pass
             * asks this same question and so does this.
             */
            int findwant = GETDRIVETYPE(2) ? 16383 : 16128;
            int mciscore = 0;
            int vscore = 0;

            /*
             * **ALL OF THEM, OR NONE.** One bit is left in the word and
             * every pass has to be true under it: the dialog manager
             * from 16.8, the entry points 16.10 and 16.11 added on top of it,
             * the ones measurement chose in 16.13, the DIB reader from
             * 16.14, the raster operations from 16.15, and the list box and
             * the combo box from 16.16, and everything since. Any of them
             * failing loses the bit, and the value each dialog answered
             * with says which check inside it went wrong.
             */
            /*
             * The custom-class dialog needs its class first, and answers
             * 255 rather than 32767 because eight things are true of it
             * rather than fifteen - the number is what the pass adds up
             * to, not a shape chosen to match its neighbours.
             */
            wc.style         = 0;
            wc.lpfnWndProc   = (void __far *)ApiTestClsWndProc;
            wc.cbClsExtra    = 0;
            wc.cbWndExtra    = 0;
            wc.hInstance     = 0;
            wc.hIcon         = 0;
            wc.hCursor       = 0;
            wc.hbrBackground = stock;
            wc.lpszMenuName  = (const char __far *)NULL16;
            wc.lpszClassName = clsdlgcls;
            REGISTERCLASS(&wc);

            /*
             * The hook has to be installed BEFORE the dialog it is
             * meant to filter, because what is being checked is that
             * the modal loop consults it - so this one is set up out
             * here rather than inside the dialog procedure.
             */
            SETWINDOWSHOOK(-1, (void __far *)ApiTestFilter);

            if (DIALOGBOXPARAM(inst, dlgname, 0, dp, 0x12345678L) == 32767
                && qp
                && DIALOGBOXPARAM(inst, dlgname, 0, qp, 21L) == 127
                && zp
                && DIALOGBOXPARAM(inst, dlgname, 0, zp, 22L) == 4095
                && bp2
                && DIALOGBOXPARAM(inst, dlgname, 0, bp2, 23L) == 4095
                && DIALOGBOXPARAM(inst, dlgname, 0, cp2, 24L) == 4095
                && ep2
                && DIALOGBOXPARAM(inst, dlgname, 0, ep2, 25L) == 4095
                && yp
                /*
                 * **TWO ANSWERS, AND WHICH ONE DEPENDS ON THE MACHINE.**
                 * Four of the MCI pass's eleven bits need an element to
                 * open, and there is none without a sound card and the
                 * test volume - so it stops at 127 rather than being
                 * padded up, which is 16.17's rule. Run ONCE and
                 * compared twice: a second DIALOGBOXPARAM would open the
                 * device a second time.
                 */
                && ((mciscore = DIALOGBOXPARAM(inst, dlgname, 0, yp, 20L))
                    == 4095 || mciscore == 127)
                /*
                 * The video pass after it, and on the same census: its
                 * play needs a sound card, so 4031 without one, and with
                 * no test volume there is no CHECK.AVI to open - which
                 * it answers 2 for, accepted only when the MCI pass
                 * found no element either.
                 */
                && avp
                && ((vscore = DIALOGBOXPARAM(inst, dlgname, 0, avp, 36L))
                    == (WAVEOUTGETNUMDEVS() ? 4095 : 4031)
                    || (vscore == 2 && mciscore != 4095))
                && vp
                && DIALOGBOXPARAM(inst, dlgname, 0, vp, 19L) == wavewant
                && np
                && DIALOGBOXPARAM(inst, dlgname, 0, np, 18L) == 4095
                && tp
                && DIALOGBOXPARAM(inst, dlgname, 0, tp, 17L) == 32767
                && dp2
                && DIALOGBOXPARAM(inst, dlgname, 0, dp2, 16L) == 8191
                && kp
                && DIALOGBOXPARAM(inst, dlgname, 0, kp, 15L) == 32767
                /*
                 * **THE SINGLES PASS RUNS AFTER THE REGISTRY PASS AND
                 * HAS TO.** `&&` is left to right, so position in this
                 * chain is order of execution - and one of the singles
                 * is ShellExecute finding the `.API` association that
                 * `kp` above is what registers. Put earlier it reports
                 * "nothing is associated", which is a true statement
                 * about a machine that has not run the other pass yet
                 * and a wrong answer about this one.
                 *
                 * **AND THE VARIABLE NAME IS NOT THE PASS**, which cost
                 * two runs: `dp2` is the LIBRARY pass and `kp` is the
                 * registry one, so putting this after `dp2` looked like
                 * putting it after the registration and was not.
                 */
                && fp2
                && DIALOGBOXPARAM(inst, dlgname, 0, fp2, 26L) == 16383
                && gp2
                && DIALOGBOXPARAM(inst, dlgname, 0, gp2, 27L) == 16383
                && hk2
                && DIALOGBOXPARAM(inst, dlgname, 0, hk2, 28L) == 8191
                && zm
                && DIALOGBOXPARAM(inst, dlgname, 0, zm, 29L) == 4095
                && mn
                && DIALOGBOXPARAM(inst, dlgname, 0, mn, 30L) == 32767
                && ob
                && DIALOGBOXPARAM(inst, dlgname, 0, ob, 32L) == 511
                && fd
                && DIALOGBOXPARAM(inst, dlgname, 0, fd, 33L) == findwant
                && ws
                && DIALOGBOXPARAM(inst, dlgname, 0, ws, 34L) == 16383
                && dd
                && DIALOGBOXPARAM(inst, dlgname, 0, dd, 35L) == 16383
                && dm
                && DIALOGBOXPARAM(inst, dlgname, 0, dm, 37L) == 255
                && si
                && DIALOGBOXPARAM(inst, dlgname, 0, si, 31L) == 4095
                && gp
                && DIALOGBOXPARAM(inst, dlgname, 0, gp, 14L) == 32767
                && pp
                && DIALOGBOXPARAM(inst, dlgname, 0, pp, 13L) == 4095
                && ep
                && DIALOGBOXPARAM(inst, dlgname, 0, ep, 12L) == 1023
                && hp
                && DIALOGBOXPARAM(inst, dlgname, 0, hp, 11L) == 16383
                && mp
                && DIALOGBOXPARAM(inst, dlgname, 0, mp, 10L) == 16383
                && sp
                && DIALOGBOXPARAM(inst, dlgname, 0, sp, 9L) == 2047
                && xp
                && DIALOGBOXPARAM(inst, clsdlgname, 0, xp, 8L) == 511
                && cp
                && DIALOGBOXPARAM(inst, dlgname, 0, cp, 7L) == 32767
                && lp2
                && DIALOGBOXPARAM(inst, dlgname, 0, lp2, 6L) == 32767
                && op
                && DIALOGBOXPARAM(inst, dlgname, 0, op, 5L) == 32767
                && bp
                && DIALOGBOXPARAM(inst, dlgname, 0, bp, 4L) == 32767
                && rp
                && DIALOGBOXPARAM(inst, dlgname, 0, rp, 3L) == 32767
                && ap
                && DIALOGBOXPARAM(inst, dlgname, 0, ap, 2L) == 32767)
                total += 0x80000000L;

            UNHOOKWINDOWSHOOK(-1, (void __far *)ApiTestFilter);
            if (dd) FREEPROCINSTANCE(dd);
            if (ob) FREEPROCINSTANCE(ob);
            if (mn) FREEPROCINSTANCE(mn);
            if (zm) FREEPROCINSTANCE(zm);
            if (ep2) FREEPROCINSTANCE(ep2);
            if (gp2) FREEPROCINSTANCE(gp2);
            if (yp) FREEPROCINSTANCE(yp);
            if (vp) FREEPROCINSTANCE(vp);
            if (np) FREEPROCINSTANCE(np);
            if (tp) FREEPROCINSTANCE(tp);
            if (dp2) FREEPROCINSTANCE(dp2);
            if (kp) FREEPROCINSTANCE(kp);
            if (gp) FREEPROCINSTANCE(gp);
            if (pp) FREEPROCINSTANCE(pp);
            if (ep) FREEPROCINSTANCE(ep);
            if (hp) FREEPROCINSTANCE(hp);
            if (mp) FREEPROCINSTANCE(mp);
            if (sp) FREEPROCINSTANCE(sp);
            if (xp) FREEPROCINSTANCE(xp);
            if (cp) FREEPROCINSTANCE(cp);
            if (lp2) FREEPROCINSTANCE(lp2);
            if (op) FREEPROCINSTANCE(op);
            if (bp) FREEPROCINSTANCE(bp);
            if (rp) FREEPROCINSTANCE(rp);
            if (ap) FREEPROCINSTANCE(ap);
            FREEPROCINSTANCE(dp);
        }
    }

    return total;
}
