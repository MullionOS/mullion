/*
 * progman.c - Program Manager.
 *
 * The shell: one window holding a group window per group, each group
 * holding program items laid out on a grid. It is an ordinary application
 * as far as USER is concerned - it registers two classes, creates windows
 * and answers messages, and uses nothing a Win16 program could not.
 *
 * The grid is measured rather than invented. From a 640x480 3.11 capture:
 * item centres are 75 px apart, rows 72 px apart, the first icon starts
 * 2 px below the top of the client area, and a caption too wide for its
 * cell breaks onto a second line, which is why the row pitch leaves room
 * for two. Those numbers live in icon.h next to the drawing that uses
 * them.
 *
 * A group with more items than fit scrolls, as of November 2026 - see
 * group_scroll_update. Until then this said there were no scroll bars
 * because there were no controls, while every group drew two that did
 * nothing.
 *
 * **Starting a program works**, as of 16.7. An item with a module behind
 * it loads and runs it, and the shell does not come back until the
 * program exits - which is what cooperative scheduling means rather
 * than a shortcut. See winexec.c.
 */

#include "taskman.h"
#include "winsetup.h"
#include "install.h"
#include "dbwin.h"
#include "printman.h"
#include "netview.h"
#include "seg.h"
#include "window.h"
#include "user.h"
#include "winhelp.h"
#include "dosprompt.h"
#include "gdi.h"
#include "font.h"
#include "icon.h"
#include "filemgr.h"
#include "winexec.h"
#include "dialog.h"
#include "commdlg.h"
#include "control.h"
#include "keyboard.h"
#include "vk.h"
#include "progman.h"
#include "shellexec.h"
#include "profile.h"
#include "win16kernel.h"
#include "serial.h"
#include "sysexit.h"
#include "atom.h"
#include "win16.h"
#include "win16seg.h"
#include "scroll.h"
#include "ipp.h"
#include "vfs.h"
#include "dosfs.h"
#include "update.h"
#include "errrep.h"
#include "netuse.h"
#include "acpi.h"
#include "power.h"
#include "wintimer.h"

/*
 * MAX_ITEMS is measured rather than chosen, which is the rule this file
 * keeps having to relearn: 3.11's own Accessories group shipped twelve
 * items, and Accessories here holds those of them that have a module
 * plus this project's own skeleton. Sixteen leaves room for the next one
 * without leaving the array exactly full - a group's count is explicit,
 * so an item past the end is a compile-time overflow rather than a
 * refusal, which is the one shape of this that says nothing at all.
 */
#define MAX_ITEMS   32
#define MAX_GROUPS  12          /* room for an installer's group, and the next one's */

/* The group window keeps its index in the one extra word its class asks
   for, which is what cbWndExtra is for and what replaced a table keyed
   by handle. */
#define GWW_GROUP   0

/* Menu command ids. */
#define IDM_NEW        100
#define IDM_OPEN       101
#define IDM_MOVE       102
#define IDM_COPY       103
#define IDM_DELETE     104
#define IDM_PROPS      105
#define IDM_RUN        106
#define IDM_EXIT       107      /* the Exit dialog, now Close only */
#define IDM_RESTART    108
#define IDM_SHUTDOWN   109

#define IDM_AUTOARR    120
#define IDM_MINUSE     121
#define IDM_SAVESET    122

#define IDM_CASCADE    140
#define IDM_TILE       141
#define IDM_ARRANGE    142
#define IDM_WINDOW0    150      /* plus the group's index */

#define IDM_HELPIDX    160
#define IDM_HELPSRCH   161
#define IDM_HELPUSE    162
#define IDM_TUTOR      163
#define IDM_ABOUT      164
#define IDM_TASKLIST   165      /* not on a menu: taskman_request's */

/*
 * **THE FIELDS ARE BUFFERS RATHER THAN POINTERS, AND THAT IS WHAT 16.51
 * COST BEFORE IT ADDED ANYTHING.** Every one of these was a `const char
 * *` into a string literal until the File menu's dialogs went in, which
 * made the group table READ-ONLY BY CONSTRUCTION - a Properties dialog
 * that edits a description has nowhere to put the result, and an item
 * somebody creates has no literal to point at. The initialiser is
 * unchanged, because a char array takes a string literal exactly as a
 * pointer did; what changed is that the table can now be written.
 *
 * The sizes are 3.x's own. A description is what fits on a program
 * item's caption, a command line and a working directory are paths, and
 * the Properties dialog's own EDIT controls are 105 dialog units wide -
 * which shows about a third of what the field holds, the same as it did
 * in 1993.
 */
struct progitem {
    char        name[64];
    HICON       icon;

    /*
     * The module this item starts, or empty when nothing is behind it
     * yet. A program item in 3.x was a caption, an icon and a COMMAND
     * LINE, and the third is what made it a program item rather than a
     * picture - so this is the field the group was always missing.
     */
    char        file[128];

    /*
     * And the two fields Program Item Properties has that nothing here
     * had: the directory a program starts in, and whether it starts
     * minimised. The second is honoured by `launch`; the first is
     * stored and **not** honoured, because `dos_curdir` is set around a
     * task by `ne_run` and a per-item working directory would be a
     * second answer to the question 16.22 gave one.
     */
    char        dir[128];
    int         minimised;

    /*
     * Which layout of the built-in groups this item arrived in, nought
     * for those there from the start - see `pm_offer`. Never written to
     * PROGMAN.INI: it is a fact about this table, not about the item.
     */
    int         since;

    /*
     * **WHERE THE ICON CAME FROM, WHICH IS NOT THE SAME AS THE ICON**,
     * milestone 16.53. An HICON is an entry in a table this kernel
     * rebuilds every boot, so it is not a thing that can be written to
     * a file - the FILE and the INDEX are, and the handle above is
     * derived from them at load. An empty name means one of the two
     * this project draws, which is what `iconindex` then selects.
     *
     * 16.52's own write-up predicted this field: "the icon is not in
     * the format either, because every item in this shell carries
     * IDI_APP - which stops being true the day Change Icon is
     * written".
     */
    char        iconfile[128];
    int         iconindex;
};

struct proggroup {
    char             name[64];
    HWND             hwnd;
    int              count;
    int              sel;
    int              scroll_y;  /* pixels of the item grid above the top */
    struct progitem  items[MAX_ITEMS];
};

/*
 * The default groups. An item here names the drawn application icon,
 * and `pm_own_icons` swaps in its program's own where the program
 * carries one.
 */
static struct proggroup g_groups[MAX_GROUPS] = {
    { .name = "Main", .count = 12, .items = {
        { .name = "File Manager", .icon = IDI_APP },
        /*
         * **WRITTEN HERE SINCE 17.6**, so the item names ours rather
         * than Microsoft's - which is what the five before it did and
         * is the only thing decision 9 permits a distribution to
         * contain. `control.exe` off somebody's own media still runs
         * and still finds `wmain.cpl`, which is the interesting half:
         * the applet interface is the real one's.
         */
        { .name = "Control Panel", .icon = IDI_APP,
          .file = "wcontrol.exe" },
        /*
         * **NATIVE SINCE DECEMBER 2026**, measured off WfW's PRINTMAN.EXE
         * running here - see printman.c.
         */
        { .name = "Print Manager", .icon = IDI_PRINTER },
        /*
         * **NOT A 3.11 ITEM**: 3.1 opened its Task List only from the
         * keyboard, the desktop and Switch To. Asked for in December
         * 2026 beside the system's other tools; layout 1, so an install
         * that saved its groups before it is offered it once.
         */
        { .name = "Task List", .icon = IDI_TASKLIST, .since = 1 },
        /*
         * **NOT A 3.11 ITEM EITHER**: the computers on the network and
         * what each shares, milestone 46, asked for in December 2026 -
         * 3.1 had no Network Neighborhood, so this is 3.1's own parts
         * rather than Windows 95's window. Layout 2.
         */
        { .name = "Network", .icon = IDI_NETWORK, .since = 2 },
        /*
         * ClipBook Viewer rather than the Clipboard this had: the name
         * is SETUP.INF's own, in the [group3] that installs Main, and
         * the same section lists "Clipboard" and "Clipboard Viewer" as
         * items to REMOVE from an older install. Measured in 17.9.
         */
        { .name = "ClipBook Viewer", .icon = IDI_APP,
          .file = "wclipbrd.exe" },
        { .name = "MS-DOS Prompt", .icon = IDI_DOS },
        { .name = "Mullion Setup", .icon = IDI_APP },
        /*
         * **NOT A 3.11 ITEM**: the system on the stick written onto a
         * disk, milestone 25 - see install.c. Beside Setup, which is
         * where 3.1 kept what put Windows on a machine.
         */
        { .name = "Install Mullion", .icon = IDI_APP },
        /*
         * **OURS AS OF 17.9**, on Control Panel's terms just above. The
         * real PIFEDIT.EXE off somebody's own media is what measured
         * it, and still runs if they name it.
         */
        { .name = "PIF Editor", .icon = IDI_APP,
          .file = "wpifedit.exe" },
        /*
         * **NOT A 3.11 ITEM**: the settings program for the Wi-Fi stack,
         * written here, beside Control Panel where a 1993 user would
         * have looked for anything that set the machine up.
         */
        { .name = "Wireless Networks", .icon = IDI_APP,
          .file = "wwifi.exe" },
        /*
         * **NOT A 3.11 ITEM EITHER**: the system's log, live, after the
         * SDK's DBWIN.EXE - see dbwin.c. Native, so it has no module.
         */
        { .name = "Debug Messages", .icon = IDI_APP } } },
    { .name = "Accessories", .count = 12, .items = {
        /*
         * **OURS AS OF 17.8**, on the terms Paintbrush records below:
         * `wwrite.exe` is written here and ships. Microsoft's has had a
         * module behind it since 16.36 - what it was waiting on was five
         * singles, SetTextJustification the one worth naming - and
         * somebody who lawfully holds it can still start it from File -
         * Run.
         */
        { .name = "Write", .icon = IDI_APP, .file = "wwrite.exe" },
        /*
         * **OURS AS OF 17.7**, on the terms the Clock and Notepad
         * record below and above: `wpbrush.exe` is written here and
         * ships, where `pbrush.exe` is Microsoft's and never can.
         *
         * Microsoft's has had a module behind it since 16.33 - the
         * largest of the twenty-four by import count, and the first to
         * need Get and SetBitmapBits, which its companion library the
         * "Virtual bitmap manager" uses to move a picture larger than
         * one bitmap between bands - and somebody who lawfully holds it
         * can still start it from File - Run.
         */
        { .name = "Paintbrush", .icon = IDI_APP,
          .file = "wpbrush.exe" },
        /*
         * Ours as of 17.9. Microsoft's ran from File - Run since 16.26,
         * talking to COM2; its settings file is the real one's, read
         * off forty-seven .TRM files that one saved here.
         */
        { .name = "Terminal", .icon = IDI_APP, .file = "wterm.exe" },
        /* Ours as of 17.2, on the terms the Clock records above. */
        { .name = "Notepad", .icon = IDI_APP, .file = "wnotepad.exe" },
        /*
         * Ours as of 17.9, where 3.11 put it, between Notepad and
         * Cardfile. Its library is wrecdll.dll, found beside it the way
         * RECORDER.DLL is found beside RECORDER.EXE.
         */
        { .name = "Recorder", .icon = IDI_APP, .file = "wrecord.exe" },
        /*
         * Ours as of 17.9. Microsoft's had started here since 16.35,
         * which is what made it the OLE client's caller; its card is a
         * rule over the system font's metrics, read out of its code,
         * and that rule is what this one draws.
         */
        { .name = "Cardfile", .icon = IDI_APP, .file = "wcardfil.exe" },
        /*
         * The items with a module behind them. These are boot modules
         * rather than files on a disk, which is the one thing about
         * starting a program here that is not yet what 3.x did - see
         * "A program somebody started" - but everything after the
         * loading is.
         */
        /*
         * **THIS ONE IS OURS AS OF 17.1**, which is what milestone 17
         * is for: `wclock.exe` is written here and ships, where
         * `clock.exe` is Microsoft's and never can. Somebody who
         * lawfully holds theirs can still start it from File - Run,
         * which is the distinction "A desktop with nothing on it"
         * draws - what the DISTRIBUTION contains is this project's
         * business and what anybody runs is not.
         */
        { .name = "Clock", .icon = IDI_APP, .file = "wclock.exe" },
        /* 17.3's, and ours, on exactly the terms the Clock's is. */
        { .name = "Calculator", .icon = IDI_APP, .file = "wcalc.exe" },
        /* 17.9's, and ours: the grid is the real one's arithmetic, read
           out of its code, and the dialog its own template. */
        { .name = "Character Map", .icon = IDI_APP, .file = "wcharmap.exe" },
        /*
         * Media Player was in 3.11's own Accessories group, and as of
         * 16.29 it has a device to find: MCI over the waveform device
         * 16.28 built. Like every other item here it starts whatever
         * `mplayer.exe` is on the machine and does nothing at all when
         * there is none, which is what decision 9 leaves it as.
         */
        { .name = "Media Player", .icon = IDI_APP, .file = "mplayer.exe" },
        /*
         * And Sound Recorder beside it, which 3.11 also had in
         * Accessories. As of 16.31 it has MMSYSTEM's chunked I/O to
         * read a .WAV with and an OLE server registration to make - and
         * it will PLAY and will not RECORD, because `ac97.c` has no
         * capture path and 16.28 refused `waveIn` by name rather than
         * delivering silence that looks like a recording.
         */
        { .name = "Sound Recorder", .icon = IDI_APP, .file = "soundrec.exe" },
        /*
         * And Object Packager, which 3.11 also had in Accessories. Its
         * five were ShellExecute and the two icon extractors in SHELL,
         * and the whole of TOOLHELP - the notification pair, which it
         * uses to notice the server it launched going away.
         */
        /*
         * **NOT "Mullion Skeleton"**, which stood here: winapp.exe, the
         * SDK skeleton milestone 16 measured the API with, is a check
         * rather than an accessory, and it left the group in December
         * 2026. It is still a boot module, and File - Run still starts
         * it by name.
         */
        { .name = "Object Packager", .icon = IDI_APP, .file = "packager.exe" } } },
    { .name = "Games", .count = 2, .items = {
        /* 17.5's, and ours, on the terms the other four are. */
        { .name = "Solitaire", .icon = IDI_APP, .file = "wsol.exe" },
        /* 17.4's, and ours, on the Clock's and Calculator's terms. */
        { .name = "Minesweeper", .icon = IDI_APP,
          .file = "wwinmine.exe" } } },
};

/*
 * **HOW MANY GROUPS THERE ARE IS NOW A COUNT RATHER THAN A CONSTANT**,
 * because File - New offers a Program Group and this shell had no way to
 * have a fourth. MAX_GROUPS is still the bound - a table of a fixed size
 * with a count in front of it, which is the shape every other table in
 * this kernel has and the one that cannot run off the end.
 */
static int g_group_count = 3;

#define GROUP_COUNT g_group_count

static HWND g_progman;

/* The Task List is opened here, in the shell's own context, whoever
   asked for it - see taskman.h. */
void taskman_request(void)
{
    if (g_progman && !taskman_is_open())
        PostMessage(g_progman, WM_COMMAND, IDM_TASKLIST, 0);
}

/*
 * The group the frame considers current. An MDI frame tracks its own
 * active child rather than asking who holds the keyboard, which is what
 * lets Cascade and Tile leave the right window on top.
 */
static int  g_current;

/* Restart or Shut Down is asking: the power button and the menu item
   share one box, and a press while it is up is the same question. */
static int  g_shutdown_asking;

/*
 * Options - Minimize on Use. Off to start with, which is what 3.x
 * shipped, and the only one of the three Options settings this shell can
 * honour: see build_menu for why the other two are what they are.
 */
static int  g_minuse;

/*
 * Options - Save Settings. **Off to start with**, which is both what
 * 3.x shipped and the only safe default: this is the box that opts into
 * writing anything to a disk at all, and a shell that saved by default
 * would create a file on a volume nobody asked it to touch.
 *
 * `pm_save` is where the whole format and every reason behind it is
 * written down.
 */
#define PM_INI       "PROGMAN.INI"
#define PM_SECTION   "Settings"      /* measured */
#define PM_OWN       "Mullion"       /* ours, and visibly so */

/*
 * The layout of the built-in groups: one more each time a release adds
 * an item to them. PROGMAN.INI's [Mullion] Layout= says which the saved
 * groups have been offered, and `pm_offer` adds what is newer once.
 */
#define PM_LAYOUT    2
#define PM_OLD_OWN   "win311"        /* what it was before milestone 22 */

/* Which of those two the group sections are read under: the old one
   only while a PROGMAN.INI saved before milestone 22 is being read. */
static const char *g_own = PM_OWN;

/*
 * A line has to fit in profile.c's own LINE_MAX of 256, with room for
 * the `Item12=` in front of it - and the three buffers an item carries
 * add up to more than that, so a long one has to be REFUSED rather than
 * truncated. A truncated path is a program item that points at nothing
 * and says it worked.
 */
#define PM_LINE_MAX  200

static int  g_saveset;          /* Save Settings, which is the box that
                                   opts into any of this */
static int  g_saved_current = -1;   /* what Current= on the disk says */

/* ------------------------------------------------------------------ */

static struct proggroup *group_of(HWND hwnd)
{
    int i = (int)GetWindowWord(hwnd, GWW_GROUP);

    if (i < 0 || i >= GROUP_COUNT) return NULL;
    return &g_groups[i];
}

/* How many whole cells fit across a client area. At least one, so that a
   group squeezed narrower than a single item still lays out. */
static int columns_in(int cw)
{
    int n = cw / ICON_CELL_CX;
    return n < 1 ? 1 : n;
}

/* The centre and top of item i's cell, in client coordinates. */
static void item_origin(int i, int cw, int *cx, int *top)
{
    int cols = columns_in(cw);

    *cx  = (i % cols) * ICON_CELL_CX + (ICON_CELL_CX + 1) / 2;
    *top = ICON_CELL_TOP + (i / cols) * ICON_CELL_CY;
}

/*
 * Which item a click landed on. The whole cell counts, not just the
 * inked pixels: 3.x wanted the icon or its caption, which is very nearly
 * the same thing at this grid size and much less fiddly to be sure of.
 */
static int item_at(const struct proggroup *g, int cw, int x, int y)
{
    int cols = columns_in(cw);
    int col, row, i;

    y += g->scroll_y;               /* client to grid */
    if (x < 0 || y < ICON_CELL_TOP) return -1;

    col = x / ICON_CELL_CX;
    row = (y - ICON_CELL_TOP) / ICON_CELL_CY;
    if (col >= cols) return -1;

    i = row * cols + col;
    return i < g->count ? i : -1;
}

/*
 * **A GROUP SCROLLS WHEN ITS ITEMS DO NOT FIT**, which this file said for
 * fourteen milestones it could not do, "because there are no controls" -
 * while every group carried WS_VSCROLL and drew both bars, whose arrows
 * did nothing. Found on the ProBook, with Accessories too small for its
 * own items.
 *
 * 3.1 showed a group's bar only when the items overflowed, and that is
 * what an empty range does here: SetScrollRange with min == max removes
 * a window's bar and a real range gives it back (17.9). So the range is
 * the height of the grid less the client area, recomputed whenever
 * either changes. The horizontal bar never has one: the grid is laid out
 * by the client width, so it is never wider than the window.
 *
 * Adding or removing a bar changes the client width, which can change
 * the number of columns and so the height - so this goes round until the
 * answer stops changing, and the WM_SIZE that each change sends back is
 * ignored while it does.
 */
static void group_scroll_update(HWND hwnd)
{
    static int busy;
    struct proggroup *g = group_of(hwnd);
    RECT client;
    int pass;

    if (!g || busy || IsIconic(hwnd)) return;
    busy = 1;
    SetScrollRange(hwnd, SB_HORZ, 0, 0, TRUE);
    for (pass = 0; pass < 3; pass++) {
        int cols, rows, range;
        int had = GetWindowLong(hwnd, GWL_STYLE) & WS_VSCROLL ? 1 : 0;

        GetClientRect(hwnd, &client);
        cols  = columns_in(client.right);
        rows  = (g->count + cols - 1) / cols;
        range = ICON_CELL_TOP + rows * ICON_CELL_CY - client.bottom;
        if (range < 0) range = 0;
        if (g->scroll_y > range) g->scroll_y = range;
        SetScrollRange(hwnd, SB_VERT, 0, range, TRUE);
        if (range) SetScrollPos(hwnd, SB_VERT, g->scroll_y, TRUE);
        if ((GetWindowLong(hwnd, GWL_STYLE) & WS_VSCROLL ? 1 : 0) == had)
            break;
    }
    busy = 0;
}

/* Scroll to `y` in the grid, clamped, and repaint if it moved. */
static void group_scroll_to(HWND hwnd, int y)
{
    struct proggroup *g = group_of(hwnd);
    int lo, hi;

    if (!g) return;
    GetScrollRange(hwnd, SB_VERT, &lo, &hi);
    if (y > hi) y = hi;
    if (y < 0) y = 0;
    if (y == g->scroll_y) return;
    g->scroll_y = y;
    SetScrollPos(hwnd, SB_VERT, y, TRUE);
    InvalidateRect(hwnd, NULL, TRUE);
}

/* The selected item scrolled into view, which the arrow keys need. */
static void group_show_selection(HWND hwnd)
{
    struct proggroup *g = group_of(hwnd);
    RECT client;
    int cx, top;

    if (!g || g->sel < 0 || g->sel >= g->count) return;
    GetClientRect(hwnd, &client);
    item_origin(g->sel, client.right, &cx, &top);
    if (top - ICON_CELL_TOP < g->scroll_y)
        group_scroll_to(hwnd, top - ICON_CELL_TOP);
    else if (top + ICON_CELL_CY > g->scroll_y + client.bottom)
        group_scroll_to(hwnd, top + ICON_CELL_CY - client.bottom);
}

/* What every change to a group's items calls: the range, then the paint. */
static void group_refresh(struct proggroup *g)
{
    if (!g || !g->hwnd) return;
    group_scroll_update(g->hwnd);
    InvalidateRect(g->hwnd, NULL, TRUE);
}

static int name_is(const char *a, const char *b)
{
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == *b;
}

/*
 * **A PROGRAM STARTS IN ITS WORKING DIRECTORY, OR IN ITS OWN.** 3.1's
 * Program Item Properties says so: the working directory when one is
 * given, and the directory holding the program file when it is not.
 * This stored the field and honoured neither, so a program started in
 * whatever directory Program Manager had - and Acrobat Search opens
 * VDK103.DLL by its bare name, from beside Acrobat Exchange, and said a
 * component was missing. File - Run goes the same way, the program's own
 * directory being the only one it has; that half is chosen, 3.1's Run
 * not being documented on it.
 *
 * The task inherits the directory it starts with; Program Manager's own
 * is put back once WinExec returns.
 */
static UINT exec_in(const char *cmd, const char *dir, int show)
{
    char saved[VFS_MAX_PATH], want[VFS_MAX_PATH];
    UINT rc;
    int i, end = 0;

    for (i = 0; dos_curdir()[i] && i < (int)sizeof(saved) - 1; i++)
        saved[i] = dos_curdir()[i];
    saved[i] = 0;

    want[0] = 0;
    if (dir && dir[0]) {
        for (i = 0; dir[i] && i < (int)sizeof(want) - 1; i++) want[i] = dir[i];
        want[i] = 0;
    } else {
        /* The command's first word, up to its last backslash. */
        for (i = 0; cmd[i] && cmd[i] != ' ' && i < (int)sizeof(want) - 1; i++) {
            want[i] = cmd[i];
            if (cmd[i] == '\\') end = i;
        }
        want[end > 2 ? end : (end == 2 ? 3 : 0)] = 0;
    }
    if (want[0] && want[1] == ':') {
        struct vfs_dirent st;

        if (vfs_stat(want, &st) == 0 && (st.attr & VFS_ATTR_DIRECTORY))
            dos_set_curdir(want);
    }

    rc = WinExec(cmd, show);
    dos_set_curdir(saved);
    return rc;
}

static void launch(const struct progitem *item)
{
    /*
     * File Manager is ours and lives in the kernel, so it starts the way
     * 3.x started it: by being double clicked in Main.
     */
    if (name_is(item->name, "File Manager")) {
        kprintf("pm: start \"%s\"\n", item->name);
        filemgr_open();
        return;
    }

    /*
     * And so is the MS-DOS Prompt, as of 18.1 - a console over the VFS
     * with a command interpreter written here. Native for the reason Help
     * is: WinExec does not return until its program exits.
     */
    if (name_is(item->name, "MS-DOS Prompt") && !item->file[0]) {
        kprintf("pm: start \"%s\"\n", item->name);
        dosprompt_open();
        return;
    }

    /* And Network, milestone 46 - see netview.c. */
    if (name_is(item->name, "Network") && !item->file[0]) {
        kprintf("pm: start \"%s\"\n", item->name);
        netview_open();
        return;
    }

    /* And the Task List, milestone 41 - see taskman.c. */
    if (name_is(item->name, "Task List") && !item->file[0]) {
        kprintf("pm: start \"%s\"\n", item->name);
        taskman_open();
        return;
    }

    /* And Print Manager, the printers and their queue - see printman.c. */
    if (name_is(item->name, "Print Manager") && !item->file[0]) {
        kprintf("pm: start \"%s\"\n", item->name);
        printman_open();
        return;
    }

    /* And Debug Messages, the log as it is written - see dbwin.c. */
    if (name_is(item->name, "Debug Messages") && !item->file[0]) {
        kprintf("pm: start \"%s\"\n", item->name);
        dbwin_open();
        return;
    }

    /* And Mullion Setup, which shows what this machine is running -
       "Windows Setup" in a PROGMAN.INI saved before milestone 22. */
    if ((name_is(item->name, "Mullion Setup") ||
         name_is(item->name, "Windows Setup")) && !item->file[0]) {
        kprintf("pm: start \"%s\"\n", item->name);
        winsetup_open();
        return;
    }

    /* And Install Mullion - see install.c. */
    if (name_is(item->name, "Install Mullion") && !item->file[0]) {
        kprintf("pm: start \"%s\"\n", item->name);
        install_open();
        return;
    }

    /*
     * **AND THIS IS WHERE THE SHELL HANDS THE MACHINE OVER.** WinExec
     * does not return until the program exits, because a cooperatively
     * scheduled task runs until it asks for a message - so from here to
     * the next line is the whole lifetime of somebody else's program,
     * and Program Manager is repainted by ITS message loop in the
     * meantime.
     *
     * Nothing has to be done to make that work, which is the part worth
     * noticing: there is one message queue and DispatchMessage routes by
     * window handle, so a program pumping messages pumps everybody's.
     */
    if (item->file[0]) {
        kprintf("pm: start \"%s\" (%s)\n", item->name, item->file);

        /*
         * **AND Minimize on Use IS HONOURED HERE**, which is the one
         * place it can be: WinExec does not return until the program
         * exits, so the restore below happens when it has gone. That is
         * exactly what 3.x did and exactly why the setting existed - a
         * shell that stayed full-screen behind every program it started
         * was in the way.
         */
        if (g_minuse && g_progman) ShowWindow(g_progman, SW_MINIMIZE);
        /*
         * **AND Run Minimized IS THE ITEM'S OWN**, which is a different
         * setting from Minimize on Use above and is what Program Item
         * Properties sets: one is about the SHELL getting out of the
         * way and the other about the PROGRAM starting as an icon.
         */
        exec_in(item->file, item->dir,
                item->minimised ? SW_SHOWMINIMIZED : SW_SHOWNORMAL);
        if (g_minuse && g_progman) ShowWindow(g_progman, SW_RESTORE);
        return;
    }

    /*
     * An item whose file is not there. 3.x said so in a message box
     * rather than doing nothing, and saying so is both more useful and
     * the first thing in this shell to need a dialog - which is what
     * milestone 9.6 greyed everything out for want of.
     */
    {
        char msg[96];
        int n = 0, i;
        const char *a = "Cannot find the file for ";

        for (i = 0; a[i] && n < (int)sizeof(msg) - 2; i++) msg[n++] = a[i];
        for (i = 0; item->name[i] && n < (int)sizeof(msg) - 2; i++)
            msg[n++] = item->name[i];
        msg[n++] = '.';
        msg[n] = 0;

        kprintf("pm: start \"%s\" - no module behind this item yet\n",
                item->name);
        MessageBox(0, msg, "Program Manager", MB_OK);
    }
}

/* ------------------------------------------------------------------ */

/* Program Manager's client origin in screen coordinates, which is what
   MoveWindow wants for a child. */
static void workspace(RECT *r, POINT *org)
{
    org->x = 0;
    org->y = 0;
    ClientToScreen(g_progman, org);
    GetClientRect(g_progman, r);
}

/*
 * Minimised groups line up along the bottom of the workspace, left to
 * right, which is where 3.x put them and what "Arrange Icons" does.
 */
static void arrange_icons(void)
{
    RECT ws;
    POINT org;
    int i, slot = 0;

    if (!g_progman) return;
    workspace(&ws, &org);

    for (i = 0; i < GROUP_COUNT; i++) {
        HWND h = g_groups[i].hwnd;

        if (!h || !IsIconic(h)) continue;

        win_move_screen(h,
                   org.x + slot * ICON_CELL_CX,
                   org.y + ws.bottom - icon_item_height(),
                   ICON_CELL_CX, icon_item_height(), TRUE);
        slot++;
    }
}

/* Whatever was current ends up on top and keeps the activation, which is
   what 3.x's Cascade and Tile did. */
static void raise_current(void)
{
    HWND h = g_groups[g_current].hwnd;

    if (!h || IsIconic(h)) return;
    BringWindowToTop(h);
    SetActiveWindow(h);
}

/* Open groups stacked down and right, each showing its caption. */
static void cascade(void)
{
    RECT ws;
    POINT org;
    int i, step = 0;
    int w, h;

    if (!g_progman) return;
    workspace(&ws, &org);

    w = (ws.right - ws.left) * 3 / 4;
    h = (ws.bottom - ws.top) * 3 / 4;

    /*
     * The current group is cascaded last, so it ends up both furthest down
     * the stair and in front. Putting it first would leave it on top but
     * covering every caption behind it, which is not what a cascade is
     * for: the point is that each window's caption stays visible.
     */
    for (i = 0; i <= GROUP_COUNT; i++) {
        int at = (i == GROUP_COUNT) ? g_current : i;
        HWND hwnd;

        if (i < GROUP_COUNT && at == g_current) continue;
        hwnd = g_groups[at].hwnd;

        if (!hwnd || IsIconic(hwnd)) continue;
        win_move_screen(hwnd, org.x + step * 20, org.y + step * 20, w, h,
                        TRUE);
        BringWindowToTop(hwnd);
        step++;
    }
    raise_current();
}

/* Open groups side by side, sharing the workspace. */
static void tile(void)
{
    RECT ws;
    POINT org;
    int i, n = 0, at = 0, w;

    if (!g_progman) return;
    workspace(&ws, &org);

    for (i = 0; i < GROUP_COUNT; i++)
        if (g_groups[i].hwnd && !IsIconic(g_groups[i].hwnd)) n++;
    if (!n) return;

    w = (ws.right - ws.left) / n;

    for (i = 0; i < GROUP_COUNT; i++) {
        HWND hwnd = g_groups[i].hwnd;

        if (!hwnd || IsIconic(hwnd)) continue;
        win_move_screen(hwnd, org.x + at * w, org.y,
                   w, ws.bottom - ws.top, TRUE);
        at++;
    }
    raise_current();
}

/* Selecting a group from the Window menu opens it if it is an icon and
   brings it forward either way. */
static void activate_group(int i)
{
    HWND h;

    if (i < 0 || i >= GROUP_COUNT) return;
    h = g_groups[i].hwnd;
    if (!h) return;

    g_current = i;
    if (IsIconic(h)) {
        ShowWindow(h, SW_RESTORE);
        arrange_icons();
    }
    BringWindowToTop(h);
    SetActiveWindow(h);
}

/*
 * Where the groups sit, which is ours rather than measured - and it is
 * sized to MAX_GROUPS rather than to the count, because the count is a
 * variable now and a fourth group created by File - New needs somewhere
 * to go.
 */
static const struct { int x, y, w, h; } g_place[MAX_GROUPS] = {
    {   4,   4, 340, 180 },
    {  40,  56, 340, 245 },
    {  76, 108, 260, 130 },
    { 112, 160, 260, 130 },
};

static HMENU build_menu(void);
static void  pm_rebuild_menu(void);

/*
 * Saving is reached from every command that changes something, which is
 * most of this file, so it is declared here and defined with the rest
 * of the format near the bottom.
 */
static void  pm_save(void);
static void  pm_offer_selftest(void);
static void  pm_save_current(void);
static void  pm_ini_path(char *out, int cap);
static void  pm_write_int(const char *path, const char *sec,
                          const char *key, int v);

/*
 * The window a group is shown in. **TWO CALLERS, WHICH IS WHY IT IS A
 * FUNCTION**: the boot makes three and File - New makes a fourth, and a
 * group created at run time has to come out the same shape as one
 * created at boot or it is a different kind of window that happens to
 * look similar.
 */
static void open_group(int i)
{
    if (i < 0 || i >= MAX_GROUPS) return;

    g_groups[i].hwnd =
        CreateWindow("PMGroup", g_groups[i].name,
                     WS_CHILD | WS_VISIBLE | WS_CAPTION | WS_SYSMENU
                     | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX
                     | WS_VSCROLL | WS_HSCROLL,
                     g_place[i].x, g_place[i].y,
                     g_place[i].w, g_place[i].h,
                     g_progman, 0, 0, seg_pointer((uint32_t)i));
    /* A group is an MDI child in all but its parent, so it has that
       system menu: Close Ctrl+F4 and Next Ctrl+F6. And it comes up in
       front of the groups made before it, as WM_MDICREATE brought a new
       child to the top - a child made by CreateWindow alone goes
       beneath its siblings. */
    menu_sys_mdi(g_groups[i].hwnd);
    BringWindowToTop(g_groups[i].hwnd);
    group_refresh(&g_groups[i]);
}

/* ------------------------------------------------------------------ */
/* Laying one out, which five of them now need                        */
/* ------------------------------------------------------------------ */

/*
 * **A DIALOG AS A TABLE, BECAUSE THAT IS THE SHAPE THE MEASUREMENT CAME
 * IN.** PROGMAN.EXE's own File menu is seven DIALOG resources, and
 * 16.51 read all of them out of it the way 16.45 read its menu - so the
 * layouts here are tables of controls in the same order, with the same
 * captions and the same ampersands, because that is what the resource
 * says. Filling an array field by field, which is what `run_dialog` did
 * when it was the only one, is five times that and reads nothing like
 * the thing it is copying.
 *
 * **WHAT IS NOT COPIED IS THE DIALOG UNITS**, and that is deliberate.
 * A template is laid out in units of a quarter of the average character
 * width, our base unit is 5 where 3.11's system font gave 8, and
 * "Fidelity: still unverified" records what that does to a 1993
 * template: the controls shrink and the glyphs do not, which is what
 * clips PIFEDIT's labels. For a dialog this project writes itself that
 * would be a defect rather than a recorded deviation, so the STRUCTURE
 * is the measured one and the SIZES are this font's.
 */
/*
 * **THE CLASS AND THE STYLE ARE ADJACENT BECAUSE THEY GO TOGETHER.**
 * "a STATIC that is left-aligned" and "an EDIT that scrolls and has a
 * border" are each one fact about a control, so PM_LBL and PM_FLD below
 * are one token apiece - and that only works if nothing sits between
 * the two fields they fill in.
 */
struct pmctl {
    const char *cls;
    DWORD       style;
    const char *text;
    int         x, y, w, h;
    int         id;
};

static HWND pm_dialog(const char *cap, int cw, int ch, HWND owner,
                      DLGPROC proc, const struct pmctl *c, int n)
{
    HWND dlg = dlg_open(cap, cw, ch, owner, proc);
    int  i;

    if (!dlg) return 0;

    for (i = 0; i < n; i++)
        CreateWindow(c[i].cls, c[i].text,
                     c[i].style | WS_CHILD | WS_VISIBLE,
                     c[i].x, c[i].y, c[i].w, c[i].h,
                     dlg, (HMENU)(UINT)c[i].id, 0, NULL);
    return dlg;
}

/* The three shapes every one of these is built out of. */
#define PM_LBL   "STATIC",  SS_LEFT
#define PM_FLD   "EDIT",    ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP
#define PM_BTN   "BUTTON",  BS_PUSHBUTTON | WS_TABSTOP

#define PM_ROW   22             /* a label-and-field row            */
#define PM_FLDH  (FONT_HEIGHT + 6)
#define PM_BTNW  60
#define PM_BTNH  24
#define PM_PAD   12

/* ------------------------------------------------------------------ */
/* File - Run..., which 3.1 had and which was greyed until 16.9       */
/* ------------------------------------------------------------------ */

/*
 * **THE FIRST THING IN THIS SHELL THAT NEEDED A DIALOG.** Everything on
 * Program Manager's menus that wanted one has been greyed since 9.6, on
 * the grounds that a greyed item tells the truth and an enabled one that
 * does nothing does not. Run is the first to come back, because 16.8
 * built the dialog and 16.9 built the field it needs.
 *
 * Built by hand rather than from a template, the way MessageBox is:
 * Program Manager is native code with no resources of its own to hold
 * one. It uses the same machinery either way - dlg_alloc, DefDlgProc
 * and dlg_loop do not care where the controls came from.
 */

#define IDC_RUN_CMD   100
#define IDC_RUN_MIN   101
#define IDC_RUN_BROWSE 102

static char g_run_cmd[128];
static int  g_run_minimised;

static BOOL run_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        /* The field starts with whatever was typed last time, which is
           what 3.1 did and what makes a mistyped name cheap to fix. */
        SetDlgItemText(dlg, IDC_RUN_CMD, g_run_cmd);
        CheckDlgButton(dlg, IDC_RUN_MIN, g_run_minimised ? 1 : 0);
        SetFocus(GetDlgItem(dlg, IDC_RUN_CMD));
        /* and selected, so that typing replaces it: a SetFocus of our
           own goes round dlg_focus, which is what selects a field */
        SendMessage(GetDlgItem(dlg, IDC_RUN_CMD), EM_SETSEL, 0,
                    MAKELONG(0, 0xFFFF));
        return FALSE;           /* the focus is where I put it */

    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, IDC_RUN_CMD, g_run_cmd,
                           (int)sizeof(g_run_cmd));
            g_run_minimised = IsDlgButtonChecked(dlg, IDC_RUN_MIN) ? 1 : 0;
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        if ((int)wp == IDC_RUN_BROWSE) {
            /*
             * **THE SECOND ITEM ON THIS SHELL'S MENUS TO COME BACK FROM
             * BEING GREYED**, after File - Run itself in 16.9. It was
             * disabled with a comment saying it needed a file dialog and
             * there was none; 16.17 is that dialog, and the comment
             * collected itself.
             *
             * The field is seeded with what is already typed, so Browse
             * starts where the person was rather than at the root of the
             * first volume.
             */
            char pick[128];

            GetDlgItemText(dlg, IDC_RUN_CMD, pick, (int)sizeof(pick));
            if (file_dialog(dlg, "Browse",
                            "Programs (*.EXE)\0*.EXE\0"
                            "All Files (*.*)\0*.*\0",
                            pick, (int)sizeof(pick), 0))
                SetDlgItemText(dlg, IDC_RUN_CMD, pick);
            return TRUE;
        }
        return FALSE;
    }

    return FALSE;
}

/* The layout, in pixels rather than dialog units, because nothing here
   is read from a template. Chosen, like every other dialog metric. */
#define RUN_W      300
#define RUN_MARGIN  12
#define RUN_BTN_W   60
#define RUN_BTN_H   24

static void run_dialog(HWND owner)
{
    struct dlg_build {
        const char *cls, *text;
        DWORD style;
        int x, y, w, h, id;
    } item[6];
    HWND dlg;
    int y, bx, i, n = 0, answer;

    y = RUN_MARGIN;

    item[n].cls = "STATIC"; item[n].text = "&Command Line:";
    item[n].style = SS_LEFT;
    item[n].x = RUN_MARGIN; item[n].y = y;
    item[n].w = RUN_W - RUN_MARGIN * 2; item[n].h = FONT_HEIGHT;
    item[n].id = 0; n++;
    y += FONT_HEIGHT + 4;

    item[n].cls = "EDIT"; item[n].text = "";
    item[n].style = ES_AUTOHSCROLL | WS_BORDER | WS_TABSTOP;
    item[n].x = RUN_MARGIN; item[n].y = y;
    item[n].w = RUN_W - RUN_MARGIN * 2; item[n].h = FONT_HEIGHT + 6;
    item[n].id = IDC_RUN_CMD; n++;
    y += FONT_HEIGHT + 6 + RUN_MARGIN;

    item[n].cls = "BUTTON"; item[n].text = "Run &Minimized";
    item[n].style = BS_AUTOCHECKBOX | WS_TABSTOP | WS_GROUP;
    item[n].x = RUN_MARGIN; item[n].y = y;
    item[n].w = 140; item[n].h = 16;
    item[n].id = IDC_RUN_MIN; n++;
    y += 16 + RUN_MARGIN;

    bx = RUN_W - RUN_MARGIN - RUN_BTN_W * 3 - 16;
    item[n].cls = "BUTTON"; item[n].text = "OK";
    item[n].style = BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP;
    item[n].x = bx; item[n].y = y;
    item[n].w = RUN_BTN_W; item[n].h = RUN_BTN_H;
    item[n].id = IDOK; n++;
    bx += RUN_BTN_W + 8;

    item[n].cls = "BUTTON"; item[n].text = "Cancel";
    item[n].style = BS_PUSHBUTTON | WS_TABSTOP;
    item[n].x = bx; item[n].y = y;
    item[n].w = RUN_BTN_W; item[n].h = RUN_BTN_H;
    item[n].id = IDCANCEL; n++;
    bx += RUN_BTN_W + 8;

    /*
     * Browse was DISABLED from 9.6 to 16.17, with a note saying it needed a
     * file dialog and there was none. There is one now - see commdlg.c,
     * which is the entry point the most of the twenty-four shipped
     * applications were waiting on as well.
     */
    item[n].cls = "BUTTON"; item[n].text = "&Browse...";
    item[n].style = BS_PUSHBUTTON | WS_TABSTOP;
    item[n].x = bx; item[n].y = y;
    item[n].w = RUN_BTN_W; item[n].h = RUN_BTN_H;
    item[n].id = IDC_RUN_BROWSE; n++;
    y += RUN_BTN_H + RUN_MARGIN;

    dlg = dlg_open("Run", RUN_W, y, owner, run_proc);
    if (!dlg) return;

    for (i = 0; i < n; i++)
        CreateWindow(item[i].cls, item[i].text,
                     item[i].style | WS_CHILD | WS_VISIBLE,
                     item[i].x, item[i].y, item[i].w, item[i].h,
                     dlg, (HMENU)(UINT)item[i].id, 0, NULL);

    answer = dlg_run(dlg, 0);

    if (answer != IDOK || !g_run_cmd[0]) return;

    kprintf("pm: Run \"%s\"%s\n", g_run_cmd,
            g_run_minimised ? " minimised" : "");

    if (exec_in(g_run_cmd, NULL,
                g_run_minimised ? SW_SHOWMINIMIZED : SW_SHOW) < 32) {
        char msg[192];
        int i2 = 0, j = 0;
        const char *pre = "There is no program called ";

        while (pre[i2]) msg[j++] = pre[i2++];
        for (i2 = 0; g_run_cmd[i2] && j < (int)sizeof(msg) - 3; i2++)
            msg[j++] = g_run_cmd[i2];
        msg[j++] = '.';
        msg[j] = 0;

        MessageBox(owner, msg, "Program Manager", MB_OK);
    }
}

/* ------------------------------------------------------------------ */

/*
 * The selected item of the group that is current, which is what File -
 * Open and File - Delete both act on and what Enter and Del reach from
 * the keyboard. NULL when there is no group, no items, or nothing in it
 * selected - which is what greys those two.
 */
static struct proggroup *current_group(void)
{
    if (g_current < 0 || g_current >= GROUP_COUNT) return NULL;
    return &g_groups[g_current];
}

static struct progitem *current_item(void)
{
    struct proggroup *g = current_group();

    if (!g || g->count <= 0) return NULL;
    if (g->sel < 0 || g->sel >= g->count) return NULL;
    return &g->items[g->sel];
}

/*
 * **DELETING A PROGRAM ITEM ASKS FIRST**, which is what 3.x did and what
 * this shell could not do until there were dialogs: MessageBox with
 * MB_YESNO is the whole of it, and 16.2's note about a stub answering
 * IDOK to a destructive question is exactly the hazard it removes.
 *
 * The item goes from the group in memory and nowhere else, which is also
 * what 3.x did - the groups were written to PROGMAN.INI on exit or on
 * Save Settings, and there is neither here. So a deleted item is back on
 * the next boot, and **Save Settings on Exit is greyed because that is
 * the thing that would have kept it.**
 */
static void delete_item(HWND hwnd)
{
    struct proggroup *g = current_group();
    struct progitem  *it = current_item();
    char msg[128];
    int  n = 0, i;
    const char *a = "Delete '";

    if (!g || !it) return;

    for (i = 0; a[i] && n < (int)sizeof(msg) - 4; i++) msg[n++] = a[i];
    for (i = 0; it->name[i] && n < (int)sizeof(msg) - 4; i++)
        msg[n++] = it->name[i];
    msg[n++] = '\'';
    msg[n++] = '?';
    msg[n] = 0;

    if (MessageBox(hwnd, msg, "Program Manager", MB_YESNO) != IDYES) {
        kprintf("pm: delete \"%s\" - answered no\n", it->name);
        return;
    }

    kprintf("pm: delete \"%s\" from \"%s\"\n", it->name, g->name);
    for (i = g->sel; i + 1 < g->count; i++) g->items[i] = g->items[i + 1];
    g->count--;
    if (g->sel >= g->count) g->sel = g->count - 1;
    group_refresh(g);
    pm_save();
}

/* ------------------------------------------------------------------ */
/* File - New, Properties, Move and Copy                              */
/* ------------------------------------------------------------------ */

/*
 * **THE FOUR ITEMS THAT HAVE BEEN GREYED SINCE 9.6.** Each of them is a
 * dialog, which is what 9.6 recorded and 16.45 moved to where the menu
 * is built - and what it did not say is that PROGMAN.EXE carries all of
 * them in its own resources, so the shapes are measurable rather than
 * inventable. Seven DIALOG templates, of which Run went in at 16.9 and
 * Exit Windows went in last, when the first real machine needed a way
 * off - see exit_windows.
 *
 * **AND THE MEASUREMENT ANSWERED A QUESTION IT WAS NOT ASKED: COPY AND
 * MOVE ARE ONE DIALOG.** There is a `Move Program Item` template and
 * there is no Copy one, and the string table carries "Copy Program
 * Item:" - which is why the label that says which it is carries an id
 * of its own where every other label in that template is 99. One
 * template, two commands, relabelled at run time.
 */

#define IDC_P_DESC   200        /* &Description                      */
#define IDC_P_CMD    201        /* &Command Line                     */
#define IDC_P_DIR    202        /* &Working Directory                */
#define IDC_P_KEY    203        /* &Shortcut Key - disabled, see below */
#define IDC_P_MIN    204        /* &Run Minimized                    */
#define IDC_P_BROWSE 205
#define IDC_P_ICON   206        /* Change &Icon... - 16.53             */
#define IDC_P_FILE   207        /* &Group File - disabled            */

#define IDC_N_GROUP  210        /* Program &Group                    */
#define IDC_N_ITEM   211        /* Program &Item                     */

#define IDC_M_TO     220        /* &To Group                         */

/*
 * **THE BUTTON COLUMN IS A FIFTH OF THE WIDTH, WHICH IS THE MEASURED
 * PROPORTION.** PROGMAN's own Program Item Properties is 251 dialog
 * units across with 55-unit buttons; the first cut here made them 68 of
 * 430 and clipped "Change Icon..." - which is the dialog-unit
 * consequence "Fidelity: still unverified" records, arriving in a
 * dialog this project writes itself, where it is a defect rather than a
 * recorded deviation.
 */
#define PROPS_W      480
#define PROPS_LBLW   124
#define PROPS_FLDX   142
#define PROPS_FLDW   210
#define PROPS_BTNX   366
#define PROPS_BTNW   102

/*
 * What the dialog is editing. A copy rather than the item itself,
 * because Cancel has to leave the group alone and a dialog procedure
 * that wrote through to the table would have nothing to cancel.
 */
static struct progitem g_props;
static char            g_props_group[64];
static int             g_props_isgroup;

static void str_copy(char *dst, int cap, const char *src)
{
    int i = 0;

    while (src[i] && i < cap - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static BOOL str_eq(const char *a, const char *b)
{
    int i = 0;

    while (a[i] && a[i] == b[i]) i++;
    return a[i] == b[i];
}

/* ------------------------------------------------------------------ */
/* File - Properties - Change Icon, milestone 16.53                   */
/* ------------------------------------------------------------------ */

/*
 * **THE FIRST CALLER OF AN OWNER-DRAWN LIST BOX IN THIS PROJECT**, and
 * 16.52's own write-up named it a milestone early: "the icon is not in
 * the format either, because every item in this shell carries IDI_APP -
 * which stops being true the day Change Icon is written".
 *
 * **The shape is PROGMAN.EXE's own**, read out of its resource the way
 * 16.45 read its menu and 16.51 read the other six templates. Eight
 * controls:
 *
 *      STATIC   id=99     5,7    43x10   &File Name:
 *      EDIT     id=100   50,6   120x12
 *      STATIC   id=99     5,22   79x10   &Current Icon:
 *      LISTBOX  id=102   50,34  120x41   style 0x50911311
 *      BUTTON   id=1    178,6    40x14   OK, the default
 *      BUTTON   id=2    178,23   40x14   Cancel
 *      BUTTON   id=112  178,43   40x14   &Browse...
 *      BUTTON   id=126  178,60   40x14   &Help
 *
 * and **that one style is the whole measurement**: LBS_NOTIFY |
 * LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT | LBS_MULTICOLUMN |
 * LBS_DISABLENOSCROLL | WS_TABSTOP | WS_HSCROLL | WS_BORDER. A
 * horizontally scrolling, owner-drawn strip of pictures - which is what
 * the resource says rather than what anybody remembers, and it is why
 * 16.53 implemented the two styles 16.16 degraded.
 *
 * **&Help is present and disabled**, which is 16.45's rule arriving in a
 * dialog rather than on a menu: Program Manager's own Help items are
 * greyed where the menu is BUILT because this shell has no .HLP to show,
 * and a button that put up nothing would be the enabled-and-does-nothing
 * answer that rule exists to refuse. The Shortcut Key field two dialogs
 * up is disabled for the same reason.
 *
 * **AND AN EMPTY FILE NAME MEANS THIS SHELL'S OWN ICONS**, which is not
 * a convenience: the real Change Icon defaulted to PROGMAN.EXE, because
 * PROGMAN.EXE *was* the icon library - 46 groups of them, which is what
 * the measurement found and far more than any other binary in the
 * distribution. Decision 9 means this project ships no library, so what
 * it has instead is the two icons `tools/mkicon.py` draws. Somebody
 * holding PROGMAN.EXE types its name and gets 46; a machine with no
 * media still has a working dialog, which is 16.24's argument for
 * apidll.c one subsystem along.
 */

#define IDC_CI_FILE  230
#define IDC_CI_LIST  231
#define IDC_CI_HELP  232

/*
 * The measured template is 222 dialog units across with a 40-unit
 * button column, which is 18 per cent of it; the Properties dialog two
 * up is 21. **The structure is the measured one and the sizes are this
 * font's**, which is the rule 16.51 had to write after copying a
 * template's own dialog units clipped "Change Icon..." - our base unit
 * is 5 where 3.11's was 8, so a 1993 template shrinks the controls and
 * not the glyphs.
 */
#define CI_W      420
#define CI_LBLW   120
#define CI_FLDX   140
#define CI_FLDW   182
#define CI_BTNX   336
#define CI_BTNW   72

/*
 * One cell of the strip: a 32 by 32 icon with three pixels round it,
 * which is the only number here that is not a proportion of the
 * template. It is ICON_W rather than a literal, because the picture's
 * size is already a measurement this project holds.
 */
#define CI_CELL   (ICON_W + 6)
#define CI_ROWH   (ICON_H + 2)

/*
 * What the list is filled from and what the dialog answered. `g_ci_file`
 * empty means the drawn pair; `g_ci_count` is what the source offered,
 * which is 0 for a file with no icons in it and is why OK can refuse.
 */
static char g_ci_file[128];
static int  g_ci_count;
static int  g_ci_chosen;

/*
 * **THE DIALOG HOLDS THE FILE AND THE LIST HOLDS INDICES.** `itemData`
 * is the icon's index in its source rather than a handle, because a
 * handle per cell is one of the 64 icon objects per cell - and
 * PROGMAN.EXE offers 46. See `iconfile_open` in shellexec.c.
 */
static void ci_fill(HWND dlg, const char *file)
{
    HWND lb = GetDlgItem(dlg, IDC_CI_LIST);
    int i;

    if (!lb) return;

    listbox_reset(lb);
    iconfile_close();
    str_copy(g_ci_file, (int)sizeof g_ci_file, file ? file : "");

    g_ci_count = g_ci_file[0] ? iconfile_open(g_ci_file) : ICON_COUNT;

    for (i = 0; i < g_ci_count; i++) {
        listbox_add(lb, "");
        SendMessage(lb, LB_SETITEMDATA, (WPARAM)i, (LPARAM)i);
    }

    /* The two numbers the style cannot work out for itself: how wide a
       picture the parent means to draw, and how tall. */
    SendMessage(lb, LB_SETCOLUMNWIDTH, (WPARAM)CI_CELL, 0);
    SendMessage(lb, LB_SETITEMHEIGHT, 0, (LPARAM)CI_ROWH);

    if (g_ci_count > 0) listbox_select(lb, 0);

    if (!g_ci_count)
        kprintf("pm: no icons in \"%s\"\n", g_ci_file);
    else
        kprintf("pm: %d icon%s to choose from in \"%s\"\n", g_ci_count,
                g_ci_count == 1 ? "" : "s",
                g_ci_file[0] ? g_ci_file : "this shell's own");
}

static BOOL change_icon_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INITDIALOG:
        SetDlgItemText(dlg, IDC_CI_FILE, g_ci_file);
        ci_fill(dlg, g_ci_file);
        SetFocus(GetDlgItem(dlg, IDC_CI_LIST));
        return FALSE;           /* the focus is where I put it */

    /*
     * **THE PARENT OWNS EVERY PIXEL OF THE ROW**, highlight included:
     * ODA_SELECT asks for the selected state to be drawn rather than
     * promising the control has already filled it in.
     *
     * The pointer is a FLAT address here and a far one for a 16-bit
     * parent, which is the split 16.18 settled for CREATESTRUCT - an
     * LPARAM is thirty-two bits, so there is no one value that reaches
     * both. `seg_pointer` is what MDICLIENT has used since 16.21.
     */
    case WM_DRAWITEM: {
        const DRAWITEMSTRUCT *d =
            (const DRAWITEMSTRUCT *)seg_pointer((uint32_t)lp);
        HICON ic;
        int idx;
        RECT r;
        HBRUSH b;

        if (!d || d->CtlID != IDC_CI_LIST) return FALSE;

        r   = d->rcItem;
        idx = (int)d->itemData;
        b   = CreateSolidBrush(wm_syscolor((d->itemState & ODS_SELECTED)
                                           ? COLOR_HIGHLIGHT
                                           : COLOR_WINDOW));
        if (b) { FillRect(d->hDC, &r, b); DeleteObject(b); }

        /*
         * **DECODED, DRAWN AND GIVEN BACK**, which is what keeps one
         * icon object alive whatever the file holds. The drawn pair are
         * stock and are not destroyed - DestroyIcon refuses a stock one
         * and succeeds, so the call below is right either way and the
         * condition is there to say which case this is rather than to
         * make it work.
         */
        ic = g_ci_file[0] ? iconfile_icon(idx)
                          : (HICON)(H_ICON_TAG | (unsigned)idx);
        if (ic) {
            DrawIcon(d->hDC, r.left + (CI_CELL - ICON_W) / 2,
                     r.top + 1, ic);
            if (g_ci_file[0]) DestroyIcon(ic);
        }

        if (d->itemState & ODS_FOCUS) DrawFocusRect(d->hDC, &r);
        return TRUE;
    }

    /*
     * **CHOOSING WITH THE MOUSE IS A DOUBLE CLICK, WHICH IS THE OK
     * BUTTON.** A single click selects, which the list does for itself;
     * the double click is what 16.16 recorded as how a list box is
     * actually used, and a dialog turns it into its default button.
     */
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_CI_LIST && HIWORD(lp) == LBN_DBLCLK)
            wp = (WPARAM)IDOK;

        if ((int)wp == IDOK) {
            char typed[128];

            GetDlgItemText(dlg, IDC_CI_FILE, typed, (int)sizeof typed);

            /*
             * **A NAME THAT CHANGED IS A REQUEST TO LOOK, NOT TO
             * ACCEPT.** Typing a file name and pressing Enter re-reads
             * the strip rather than choosing out of the previous file's
             * - which is what the real one does and is the only
             * sensible reading: there is nothing in the new file
             * selected yet.
             */
            if (!str_eq(typed, g_ci_file)) {
                ci_fill(dlg, typed);
                return TRUE;
            }

            g_ci_chosen = listbox_cursel(GetDlgItem(dlg, IDC_CI_LIST));
            if (g_ci_chosen < 0) return TRUE;   /* nothing to accept */
            EndDialog(dlg, IDOK);
            return TRUE;
        }

        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }

        if ((int)wp == IDC_P_BROWSE) {
            char pick[128];

            GetDlgItemText(dlg, IDC_CI_FILE, pick, (int)sizeof pick);
            if (file_dialog(dlg, "Browse",
                            "Programs (*.EXE)\0*.EXE\0"
                            "All Files (*.*)\0*.*\0",
                            pick, (int)sizeof pick, 0)) {
                SetDlgItemText(dlg, IDC_CI_FILE, pick);
                ci_fill(dlg, pick);
            }
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/*
 * The dialog, and the two values it is about. `file` is in-out: a
 * dialog that answered only an index would be answering about a file
 * the caller has to remember separately, which is two answers to one
 * question - 16.21's rule, and the shape `FindExecutableA` already has.
 */
static int change_icon_dialog(HWND owner, char *file, int cap, int *index)
{
    static const struct pmctl c[] = {
        { PM_LBL, "&File Name:",    PM_PAD,   15, CI_LBLW, FONT_HEIGHT, 0 },
        { PM_FLD, "",               CI_FLDX,  12, CI_FLDW, PM_FLDH,
          IDC_CI_FILE },
        { PM_LBL, "&Current Icon:", PM_PAD,   44, CI_LBLW, FONT_HEIGHT, 0 },
        { "LISTBOX",
          LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT
          | LBS_MULTICOLUMN | LBS_DISABLENOSCROLL
          | WS_TABSTOP | WS_HSCROLL | WS_BORDER,
          "",                       CI_FLDX,  41, CI_FLDW, 58, IDC_CI_LIST },

        { "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP,
          "OK",                     CI_BTNX,  12, CI_BTNW, PM_BTNH, IDOK },
        { PM_BTN, "Cancel",         CI_BTNX,  42, CI_BTNW, PM_BTNH, IDCANCEL },
        { PM_BTN, "&Browse...",     CI_BTNX,  76, CI_BTNW, PM_BTNH,
          IDC_P_BROWSE },
        { "BUTTON", BS_PUSHBUTTON | WS_DISABLED,
          "&Help",                  CI_BTNX, 106, CI_BTNW, PM_BTNH,
          IDC_CI_HELP },
    };
    HWND dlg;
    int r;

    str_copy(g_ci_file, (int)sizeof g_ci_file, file);
    g_ci_chosen = *index;

    dlg = pm_dialog("Change Icon", CI_W, 140, owner, change_icon_proc,
                    c, (int)(sizeof(c) / sizeof(c[0])));
    r = dlg ? dlg_run(dlg, 0) : IDCANCEL;

    /* The file is closed whichever way the dialog ended, because the
       buffer it holds is a megabyte at worst and the dialog is the only
       thing that wanted it. */
    iconfile_close();

    if (r == IDOK) {
        str_copy(file, cap, g_ci_file);
        *index = g_ci_chosen;
    }
    return r;
}

/*
 * **THE HANDLE IS DERIVED, THE SOURCE IS STORED.** Both, in one place,
 * because an item whose `icon` and whose `iconfile` disagreed would draw
 * one picture and save another.
 */
static void item_set_icon(struct progitem *it, const char *file, int index)
{
    HICON h;

    if (!file || !file[0]) {
        if (index < 0 || index >= ICON_COUNT) index = 1;
        it->iconfile[0] = 0;
        it->iconindex   = index;
        it->icon        = (HICON)(H_ICON_TAG | (unsigned)index);
        return;
    }

    h = ExtractIconA(file, index);
    if (h <= (HICON)1) {
        /*
         * Nothing there, and the item keeps what it had. Said out loud
         * rather than silently, because a Change Icon that appeared to
         * work and changed nothing is the plausible wrong answer.
         */
        kprintf("pm: no icon %d in \"%s\", the item keeps the one it had\n",
                index, file);
        return;
    }

    DestroyIcon(it->icon);              /* refuses a stock one and says so */
    str_copy(it->iconfile, (int)sizeof it->iconfile, file);
    it->iconindex = index;
    it->icon      = h;
}

static BOOL props_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        if (g_props_isgroup) {
            SetDlgItemText(dlg, IDC_P_DESC, g_props_group);
            SetFocus(GetDlgItem(dlg, IDC_P_DESC));
            return FALSE;
        }
        SetDlgItemText(dlg, IDC_P_DESC, g_props.name);
        SetDlgItemText(dlg, IDC_P_CMD,  g_props.file);
        SetDlgItemText(dlg, IDC_P_DIR,  g_props.dir);
        CheckDlgButton(dlg, IDC_P_MIN, g_props.minimised ? 1 : 0);
        SetFocus(GetDlgItem(dlg, IDC_P_DESC));
        return FALSE;

    case WM_COMMAND:
        if ((int)wp == IDOK) {
            if (g_props_isgroup) {
                GetDlgItemText(dlg, IDC_P_DESC, g_props_group,
                               (int)sizeof(g_props_group));
            } else {
                GetDlgItemText(dlg, IDC_P_DESC, g_props.name,
                               (int)sizeof(g_props.name));
                GetDlgItemText(dlg, IDC_P_CMD, g_props.file,
                               (int)sizeof(g_props.file));
                GetDlgItemText(dlg, IDC_P_DIR, g_props.dir,
                               (int)sizeof(g_props.dir));
                g_props.minimised =
                    IsDlgButtonChecked(dlg, IDC_P_MIN) ? 1 : 0;
            }
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }

        if ((int)wp == IDC_P_BROWSE) {
            char pick[128];

            GetDlgItemText(dlg, IDC_P_CMD, pick, (int)sizeof(pick));
            if (file_dialog(dlg, "Browse",
                            "Programs (*.EXE)\0*.EXE\0"
                            "All Files (*.*)\0*.*\0",
                            pick, (int)sizeof(pick), 0))
                SetDlgItemText(dlg, IDC_P_CMD, pick);
            return TRUE;
        }

        /*
         * **CHANGE ICON, WHICH HAS BEEN GREYED SINCE 9.6.** It edits
         * the copy the dialog is working on rather than the item, for
         * the reason `g_props` is a copy at all: Cancel on the
         * Properties dialog has to leave the group alone, and an icon
         * applied straight through would be a change that outlived the
         * Cancel that refused it.
         */
        if ((int)wp == IDC_P_ICON) {
            char file[128];
            int index = g_props.iconindex;

            str_copy(file, (int)sizeof file, g_props.iconfile);
            if (change_icon_dialog(dlg, file, (int)sizeof file, &index)
                == IDOK)
                item_set_icon(&g_props, file, index);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/*
 * Program Item Properties, measured: a description, a command line, a
 * working directory, a shortcut key and Run Minimized down the left,
 * with OK, Cancel, Browse and Change Icon down the right.
 *
 * **TWO OF THOSE ARE DRAWN AND REFUSED, AND BOTH SAY SO BY BEING
 * DISABLED RATHER THAN BY BEING ABSENT.** 3.x's own dialog has a
 * `pmhotkey` control of its own window class in the shortcut key row,
 * and what it set was a system-wide hotkey this kernel has no mechanism
 * for; Change Icon is a chooser over the icons in a file, which 16.36's
 * `ExtractIcon` makes reachable and which is a fourth template. A
 * disabled control is the honest shape for both - the layout is the
 * measured one and a greyed field cannot be typed into and then
 * ignored, which is the plausible wrong answer this project keeps
 * meeting.
 *
 * The working directory IS stored and is not honoured either, for a
 * reason of its own: `ne_run` sets the current directory around a task,
 * which is the one answer 16.22 gave that question.
 */
static int item_props_dialog(HWND owner, const char *cap)
{
    static const struct pmctl c[] = {
        { PM_LBL, "&Description:",       PM_PAD,     15, PROPS_LBLW, FONT_HEIGHT, 0 },
        { PM_FLD, "",                    PROPS_FLDX, 12, PROPS_FLDW, PM_FLDH, IDC_P_DESC },
        { PM_LBL, "&Command Line:",      PM_PAD,     37, PROPS_LBLW, FONT_HEIGHT, 0 },
        { PM_FLD, "",                    PROPS_FLDX, 34, PROPS_FLDW, PM_FLDH, IDC_P_CMD },
        { PM_LBL, "&Working Directory:", PM_PAD,     59, PROPS_LBLW, FONT_HEIGHT, 0 },
        { PM_FLD, "",                    PROPS_FLDX, 56, PROPS_FLDW, PM_FLDH, IDC_P_DIR },
        { PM_LBL, "&Shortcut Key:",      PM_PAD,     81, PROPS_LBLW, FONT_HEIGHT, 0 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_DISABLED | ES_READONLY,
          "None",                        PROPS_FLDX, 78, PROPS_FLDW, PM_FLDH, IDC_P_KEY },
        { "BUTTON", BS_AUTOCHECKBOX | WS_TABSTOP | WS_GROUP,
          "&Run Minimized",              PROPS_FLDX, 104, 140, 18, IDC_P_MIN },

        { "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP,
          "OK",                          PROPS_BTNX, 12, PROPS_BTNW, PM_BTNH, IDOK },
        { PM_BTN, "Cancel",              PROPS_BTNX, 42, PROPS_BTNW, PM_BTNH, IDCANCEL },
        { PM_BTN, "&Browse...",          PROPS_BTNX, 76, PROPS_BTNW, PM_BTNH, IDC_P_BROWSE },
        { PM_BTN, "Change &Icon...",     PROPS_BTNX, 106, PROPS_BTNW, PM_BTNH, IDC_P_ICON },
    };
    HWND dlg;

    g_props_isgroup = 0;
    dlg = pm_dialog(cap, PROPS_W, 140, owner, props_proc,
                    c, (int)(sizeof(c) / sizeof(c[0])));
    return dlg ? dlg_run(dlg, 0) : IDCANCEL;
}

/*
 * Program Group Properties: a description and a group file.
 *
 * **THE GROUP FILE IS DISABLED, AND THAT IS WHAT THIS SHELL IS.** In
 * 3.x a group WAS a .GRP file and the field named it; the groups here
 * are a table in memory, so there is no file to name and an editable
 * field would be one that accepted a path and did nothing with it.
 */
static int group_props_dialog(HWND owner, const char *cap)
{
    static const struct pmctl c[] = {
        { PM_LBL, "&Description:", PM_PAD, 15, 90,  FONT_HEIGHT, 0 },
        { PM_FLD, "",              108,    12, 200, PM_FLDH, IDC_P_DESC },
        { PM_LBL, "&Group File:",  PM_PAD, 37, 90,  FONT_HEIGHT, 0 },
        { "EDIT", ES_AUTOHSCROLL | WS_BORDER | WS_DISABLED | ES_READONLY,
          "",                      108,    34, 200, PM_FLDH, IDC_P_FILE },
        { "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP,
          "OK",                    322,    12, PROPS_BTNW, PM_BTNH, IDOK },
        { PM_BTN, "Cancel",        322,    42, PROPS_BTNW, PM_BTNH, IDCANCEL },
    };
    HWND dlg;

    g_props_isgroup = 1;
    dlg = pm_dialog(cap, 402, 70, owner, props_proc,
                    c, (int)(sizeof(c) / sizeof(c[0])));
    return dlg ? dlg_run(dlg, 0) : IDCANCEL;
}

static void props_dialog(HWND owner)
{
    struct proggroup *g  = current_group();
    struct progitem  *it = current_item();

    if (!g) return;

    /*
     * **WHICH PROPERTIES DIALOG YOU GET IS WHICH THING IS SELECTED**,
     * which is what 3.x did: an item if one is selected, and the group
     * itself otherwise. Both are reachable here because a group with no
     * items is reachable - File - New makes one.
     */
    if (!it) {
        str_copy(g_props_group, (int)sizeof(g_props_group), g->name);
        if (group_props_dialog(owner, "Program Group Properties") != IDOK)
            return;
        if (!g_props_group[0]) return;
        kprintf("pm: group \"%s\" renamed \"%s\"\n", g->name, g_props_group);
        str_copy(g->name, (int)sizeof(g->name), g_props_group);
        if (g->hwnd) SetWindowText(g->hwnd, g->name);
        pm_rebuild_menu();
        pm_save();
        return;
    }

    g_props = *it;
    if (item_props_dialog(owner, "Program Item Properties") != IDOK) return;
    if (!g_props.name[0]) return;

    kprintf("pm: \"%s\" is now \"%s\" (%s)%s\n", it->name, g_props.name,
            g_props.file[0] ? g_props.file : "nothing",
            g_props.minimised ? " minimised" : "");
    *it = g_props;
    group_refresh(g);
    pm_save();
}

/* ---- File - New --------------------------------------------------- */

static BOOL new_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        /* An item is what somebody almost always wants, so it is the
           one that starts chosen - which is what 3.x did too. */
        CheckRadioButton(dlg, IDC_N_GROUP, IDC_N_ITEM, IDC_N_ITEM);
        SetFocus(GetDlgItem(dlg, IDC_N_ITEM));
        return FALSE;

    case WM_COMMAND:
        if ((int)wp == IDOK) {
            EndDialog(dlg, IsDlgButtonChecked(dlg, IDC_N_GROUP)
                           ? IDC_N_GROUP : IDC_N_ITEM);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

static void new_dialog(HWND owner)
{
    static const struct pmctl c[] = {
        { "BUTTON", BS_GROUPBOX, "New",     PM_PAD, 10, 190, 76, 0 },
        { "BUTTON", BS_AUTORADIOBUTTON | WS_TABSTOP | WS_GROUP,
          "Program &Group",                 24,     28, 160, 18, IDC_N_GROUP },
        { "BUTTON", BS_AUTORADIOBUTTON,
          "Program &Item",                  24,     52, 160, 18, IDC_N_ITEM },
        { "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP,
          "OK",                             218,    12, PROPS_BTNW, PM_BTNH, IDOK },
        { PM_BTN, "Cancel",                 218,    42, PROPS_BTNW, PM_BTNH, IDCANCEL },
    };
    struct proggroup *g;
    HWND dlg;
    int  kind;

    dlg = pm_dialog("New Program Object", 298, 96, owner, new_proc,
                    c, (int)(sizeof(c) / sizeof(c[0])));
    if (!dlg) return;
    kind = dlg_run(dlg, 0);

    if (kind == IDC_N_GROUP) {
        if (GROUP_COUNT >= MAX_GROUPS) {
            MessageBox(owner,
                       "There is no room for another program group.",
                       "Program Manager", MB_OK);
            return;
        }
        g_props_group[0] = 0;
        if (group_props_dialog(owner, "Program Group Properties") != IDOK)
            return;
        if (!g_props_group[0]) return;

        g = &g_groups[GROUP_COUNT];
        str_copy(g->name, (int)sizeof(g->name), g_props_group);
        g->count = 0;
        g->sel   = 0;
        g->hwnd  = 0;
        g_group_count++;
        kprintf("pm: new group \"%s\"\n", g->name);
        open_group(g_group_count - 1);
        pm_rebuild_menu();
        pm_save();
        return;
    }

    if (kind != IDC_N_ITEM) return;

    g = current_group();
    if (!g) return;
    if (g->count >= MAX_ITEMS) {
        MessageBox(owner, "There is no room for another program item "
                          "in this group.", "Program Manager", MB_OK);
        return;
    }

    g_props.name[0] = g_props.file[0] = g_props.dir[0] = 0;
    g_props.minimised = 0;
    /* The drawn program icon, which is index 1 of this shell's own pair
       - and `iconfile` empty is what says it is one of those rather
       than something out of a file. */
    g_props.iconfile[0] = 0;
    g_props.iconindex = 1;
    g_props.icon = IDI_APP;
    if (item_props_dialog(owner, "Program Item Properties") != IDOK) return;
    if (!g_props.name[0]) return;

    g->items[g->count] = g_props;
    g->sel = g->count;
    g->count++;
    kprintf("pm: new item \"%s\" (%s) in \"%s\"\n", g_props.name,
            g_props.file[0] ? g_props.file : "nothing", g->name);
    group_refresh(g);
    pm_save();
}

/* ---- File - Move and File - Copy ---------------------------------- */

static int g_move_to;

static BOOL move_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG: {
        HWND cb = GetDlgItem(dlg, IDC_M_TO);
        int  i, at = 0;

        /*
         * Every group except the one the item is in, because moving
         * something to where it already is is not a move - and the
         * index the combo reports has to map back to a group, which is
         * the loop after `dlg_run` is for.
         */
        for (i = 0; i < GROUP_COUNT; i++) {
            if (i == g_current) continue;
            /*
             * **`combo_add` RATHER THAN CB_ADDSTRING, WHICH IS NOT A
             * PREFERENCE.** An LPARAM is thirty-two bits and a pointer
             * here is sixty-four, which milestone 10 settled by
             * refusing to widen the Win16 types - so this kernel's own
             * code CANNOT fill a combo box by sending it a message, and
             * 16.16 wrote these doors for exactly this caller.
             */
            combo_add(cb, g_groups[i].name);
            at++;
        }
        if (at) combo_select(cb, 0);
        SetFocus(cb);
        return FALSE;
    }

    case WM_COMMAND:
        if ((int)wp == IDOK) {
            g_move_to = combo_cursel(GetDlgItem(dlg, IDC_M_TO));
            EndDialog(dlg, IDOK);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) { EndDialog(dlg, IDCANCEL); return TRUE; }
        break;
    }
    return FALSE;
}

/*
 * **ONE DIALOG FOR BOTH COMMANDS, WHICH IS WHAT THE RESOURCE SAYS.**
 * PROGMAN.EXE has a `Move Program Item` template and no Copy one, and
 * its string table carries "Copy Program Item:" - so the caption and
 * the first label are what differ and the dialog is the same.
 */
static void move_dialog(HWND owner, int copy)
{
    struct proggroup *g  = current_group();
    struct progitem  *it = current_item();
    struct pmctl      c[9];
    HWND dlg;
    int  i, n = 0, at, to = -1;

    if (!g || !it) return;

    c[n].cls = "STATIC"; c[n].style = SS_LEFT;
    c[n].text = copy ? "Copy Program Item:" : "Move Program Item:";
    c[n].x = PM_PAD; c[n].y = 12; c[n].w = 140; c[n].h = FONT_HEIGHT;
    c[n].id = 0; n++;

    c[n].cls = "STATIC"; c[n].style = SS_LEFT; c[n].text = it->name;
    c[n].x = 160; c[n].y = 12; c[n].w = 150; c[n].h = FONT_HEIGHT;
    c[n].id = 0; n++;

    c[n].cls = "STATIC"; c[n].style = SS_LEFT;
    c[n].text = "From Program Group:";
    c[n].x = PM_PAD; c[n].y = 32; c[n].w = 140; c[n].h = FONT_HEIGHT;
    c[n].id = 0; n++;

    c[n].cls = "STATIC"; c[n].style = SS_LEFT; c[n].text = g->name;
    c[n].x = 160; c[n].y = 32; c[n].w = 150; c[n].h = FONT_HEIGHT;
    c[n].id = 0; n++;

    c[n].cls = "STATIC"; c[n].style = SS_LEFT; c[n].text = "&To Group:";
    c[n].x = PM_PAD; c[n].y = 56; c[n].w = 90; c[n].h = FONT_HEIGHT;
    c[n].id = 0; n++;

    c[n].cls = "COMBOBOX"; c[n].text = "";
    c[n].style = CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP | WS_GROUP;
    c[n].x = PM_PAD; c[n].y = 74; c[n].w = 240; c[n].h = 100;
    c[n].id = IDC_M_TO; n++;

    c[n].cls = "BUTTON"; c[n].text = "OK";
    c[n].style = BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP;
    c[n].x = 322; c[n].y = 12; c[n].w = PROPS_BTNW; c[n].h = PM_BTNH;
    c[n].id = IDOK; n++;

    c[n].cls = "BUTTON"; c[n].text = "Cancel";
    c[n].style = BS_PUSHBUTTON | WS_TABSTOP;
    c[n].x = 322; c[n].y = 42; c[n].w = PROPS_BTNW; c[n].h = PM_BTNH;
    c[n].id = IDCANCEL; n++;

    if (GROUP_COUNT < 2) {
        MessageBox(owner, "There is only one program group.",
                   "Program Manager", MB_OK);
        return;
    }

    g_move_to = -1;
    dlg = pm_dialog(copy ? "Copy Program Item" : "Move Program Item",
                    402, 110, owner, move_proc, c, n);
    if (!dlg) return;
    if (dlg_run(dlg, 0) != IDOK || g_move_to < 0) return;

    /* The combo left out the group the item is in, so its index counts
       the others - which is the map back. */
    for (i = 0, at = 0; i < GROUP_COUNT; i++) {
        if (i == g_current) continue;
        if (at == g_move_to) { to = i; break; }
        at++;
    }
    if (to < 0) return;

    if (g_groups[to].count >= MAX_ITEMS) {
        MessageBox(owner, "There is no room for another program item "
                          "in that group.", "Program Manager", MB_OK);
        return;
    }

    kprintf("pm: %s \"%s\" from \"%s\" to \"%s\"\n",
            copy ? "copy" : "move", it->name, g->name, g_groups[to].name);

    g_groups[to].items[g_groups[to].count] = *it;
    g_groups[to].sel = g_groups[to].count;
    g_groups[to].count++;
    group_refresh(&g_groups[to]);

    if (!copy) {
        for (i = g->sel; i + 1 < g->count; i++) g->items[i] = g->items[i + 1];
        g->count--;
        if (g->sel >= g->count) g->sel = g->count - 1;
        group_refresh(g);
    }
    pm_save();
}

/*
 * About Program Manager.
 *
 * **IT SAYS WHAT THIS IS RATHER THAN WHAT IT LOOKS LIKE**, which is the
 * one thing an About box here must get right: the chrome is a carbon
 * copy on purpose and the box that names the program is the single place
 * where saying "Windows" would be a claim rather than a likeness. 3.x's
 * own put the version, the licensee and the free memory in a dialog with
 * its logo; this is a message box with the two facts that are true.
 */
static void about_box(HWND hwnd)
{
    MessageBox(hwnd,
               "Mullion Program Manager\r\n"
               "A clean-room desktop for 16-bit programs.",
               "About Program Manager", MB_OK);
}

/*
 * Moving the selection with the arrow keys, which is how somebody
 * reaches an item to press Enter on.
 *
 * **THE GRID IS THE PAINTER'S**, not a second copy: how many columns a
 * group has depends on how wide it is, and `columns_in` is what both the
 * layout and the hit test already ask - so the keyboard cannot come to
 * disagree with the pointer about where an item is. Up and down are a
 * column apart, left and right are one item, which is what makes Right
 * at the end of a row wrap to the start of the next rather than stop.
 */
static void move_sel(struct proggroup *g, int dx, int dy)
{
    RECT client;
    int  to;

    if (!g || !g->hwnd || g->count <= 0) return;

    GetClientRect(g->hwnd, &client);

    to = g->sel + dx + dy * columns_in(client.right);
    if (to < 0 || to >= g->count) return;
    if (to == g->sel) return;

    g->sel = to;
    InvalidateRect(g->hwnd, NULL, TRUE);
    group_show_selection(g->hwnd);
}

static LRESULT group_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    struct proggroup *g;
    RECT client;

    switch (msg) {
    case WM_CREATE:
        SetWindowWord(hwnd, GWW_GROUP, (WORD)lp);
        return 0;

    /* Sized, restored or maximised: the grid may fit now, or not. */
    case WM_SIZE:
        group_scroll_update(hwnd);
        return 0;

    /*
     * **A LINE IS A QUARTER OF A ROW**, which is chosen: no capture on
     * hand shows how far 3.1's group arrow moved, and 18 pixels lets a
     * caption be read on its way past. A page is the client height, and
     * the thumb follows the drag (Win16's shape: the code in wParam, the
     * position in the low word of lParam).
     */
    case WM_VSCROLL: {
        int y;

        g = group_of(hwnd);
        if (!g) return 0;
        GetClientRect(hwnd, &client);
        y = g->scroll_y;
        switch (wp) {
        case SB_LINEUP:        y -= ICON_CELL_CY / 4;            break;
        case SB_LINEDOWN:      y += ICON_CELL_CY / 4;            break;
        case SB_PAGEUP:        y -= client.bottom;               break;
        case SB_PAGEDOWN:      y += client.bottom;               break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: y = (int)(int16_t)LOWORD(lp);     break;
        case SB_TOP:           y = 0;                            break;
        case SB_BOTTOM:        y = 0x7fff;                       break;
        default:               return 0;
        }
        group_scroll_to(hwnd, y);
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc;
        int i;

        g = group_of(hwnd);
        hdc = BeginPaint(hwnd, &ps);
        if (!hdc || !g) { if (hdc) EndPaint(hwnd, &ps); return 0; }

        GetClientRect(hwnd, &client);

        /*
         * A minimised group is the group icon with its name under it,
         * filling the window: there is no frame and no caption, so this
         * is the whole of what it looks like.
         */
        if (IsIconic(hwnd)) {
            icon_draw_item(hdc, client.right / 2, 0, IDI_GROUP,
                           g->name, FALSE, ICON_CELL_CX - 4);
            EndPaint(hwnd, &ps);
            return 0;
        }

        for (i = 0; i < g->count; i++) {
            int cx, top;

            item_origin(i, client.right, &cx, &top);
            top -= g->scroll_y;
            if (top >= client.bottom || top + ICON_CELL_CY <= 0) continue;
            icon_draw_item(hdc, cx, top, g->items[i].icon,
                           g->items[i].name, (BOOL)(i == g->sel),
                           ICON_CELL_CX - 4);
        }

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        int item;

        BringWindowToTop(hwnd);
        SetActiveWindow(hwnd);

        g = group_of(hwnd);
        if (!g) return 0;
        g_current = (int)GetWindowWord(hwnd, GWW_GROUP);
        pm_save_current();
        if (IsIconic(hwnd)) return 0;

        GetClientRect(hwnd, &client);
        item = item_at(g, client.right,
                       (int)(int16_t)LOWORD(lp), (int)(int16_t)HIWORD(lp));
        if (item >= 0 && item != g->sel) {
            g->sel = item;
            InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        int item;

        g = group_of(hwnd);
        if (!g) return 0;

        /* Double clicking a group icon opens it, which is the only way
           back once it has been minimised. */
        if (IsIconic(hwnd)) {
            activate_group((int)GetWindowWord(hwnd, GWW_GROUP));
            return 0;
        }

        GetClientRect(hwnd, &client);
        item = item_at(g, client.right,
                       (int)(int16_t)LOWORD(lp), (int)(int16_t)HIWORD(lp));
        if (item >= 0) {
            g->sel = item;
            InvalidateRect(hwnd, NULL, TRUE);
            launch(&g->items[item]);
        }
        return 0;
    }

    /*
     * **THE GROUP WINDOW ANSWERS THE KEYBOARD**, which is the other half
     * of what Program Manager's own menu resource promises: Open carries
     * Enter and Delete carries Del, and neither key did anything here.
     * 16.44 made the menus answer; this is the workspace underneath
     * them, and without it the two accelerators the File menu now draws
     * would be drawn and dead - the exact thing this milestone is about.
     *
     * The arrow keys are not on the menu and are how somebody reaches an
     * item to press Enter on. A group that is iconic has no selection to
     * move and Enter on one opens it, which is what double clicking one
     * does.
     */
    case WM_KEYDOWN:
        g = group_of(hwnd);
        if (!g) return 0;

        if (IsIconic(hwnd)) {
            if (wp == VK_RETURN)
                activate_group((int)GetWindowWord(hwnd, GWW_GROUP));
            return 0;
        }

        switch (wp) {
        case VK_LEFT:   move_sel(g, -1,  0); return 0;
        case VK_RIGHT:  move_sel(g, +1,  0); return 0;
        case VK_UP:     move_sel(g,  0, -1); return 0;
        case VK_DOWN:   move_sel(g,  0, +1); return 0;

        case VK_RETURN:
            if (g->count > 0 && g->sel >= 0 && g->sel < g->count)
                launch(&g->items[g->sel]);
            return 0;

        case VK_DELETE:
            delete_item(hwnd);
            return 0;

        /*
         * **THE FORWARDING THE FRAME'S COMMENT DESCRIBES**, which it
         * described from 16.45 on while nothing here did it: Shift+F4
         * and Shift+F5 worked only when the frame itself held the
         * focus, and a group almost always does. Found in 17.9 by a
         * Recorder macro, whose played-back Shift+F4 was routed to the
         * focused group and went no further.
         */
        case VK_F4:
            /* Ctrl+F4 is the group's own Close, which minimises it. */
            if (GetKeyState(VK_CONTROL) < 0) {
                SendMessage(hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
                return 0;
            }
            if (g_progman) SendMessage(g_progman, WM_KEYDOWN, wp, lp);
            return 0;
        case VK_F5:
            if (g_progman) SendMessage(g_progman, WM_KEYDOWN, wp, lp);
            return 0;
        case VK_F6:
            /* Ctrl+F6 is the group menu's Next. */
            if (GetKeyState(VK_CONTROL) < 0)
                SendMessage(hwnd, WM_SYSCOMMAND, SC_NEXTWINDOW, 0);
            return 0;
        }
        return 0;

    /*
     * **CLOSING A GROUP MINIMISES IT**, which is what 3.1's Program
     * Manager did: a group is removed by File - Delete and nothing
     * else, so its system menu's Close and Ctrl+F4 put it at the bottom
     * of the workspace as an icon. Left to DefWindowProc the window was
     * destroyed, and the group went with it until the next boot.
     */
    case WM_CLOSE:
        if (!IsIconic(hwnd)) {
            ShowWindow(hwnd, SW_MINIMIZE);
            arrange_icons();
        }
        return 0;

    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_MINIMIZE || (wp & 0xFFF0) == SC_CLOSE) {
            if (!IsIconic(hwnd)) {
                ShowWindow(hwnd, SW_MINIMIZE);
                arrange_icons();
            }
            return 0;
        }
        /* Next: the following group, round to the first, icons
           included - activating one opens it, as the Window menu does. */
        if ((wp & 0xFFF0) == SC_NEXTWINDOW) {
            int i = (int)GetWindowWord(hwnd, GWW_GROUP), n;

            for (n = 1; n < GROUP_COUNT; n++) {
                int j = (i + n) % GROUP_COUNT;

                if (g_groups[j].hwnd) {
                    activate_group(j);
                    break;
                }
            }
            return 0;
        }
        return DefWindowProc(hwnd, msg, wp, lp);

    default:
        return DefWindowProc(hwnd, msg, wp, lp);
    }
}


/* ------------------------------------------------------------------ */
/* File - Exit Windows, greyed from 9.6 until the first real machine  */
/* ------------------------------------------------------------------ */

/*
 * **PROGMAN.EXE's SEVENTH TEMPLATE**, and the last: "Exit Windows",
 * 160 by 50 dialog units, an icon, "This will end your Windows
 * session.", and OK and Cancel side by side under the text - four
 * controls, measured out of its own resources like the other six. The
 * structure is the template's and the sizes are this font's, on the
 * terms the comment above pm_dialog sets.
 *
 * **THE ICON IS LEFT OUT, AND THAT IS A GAP RATHER THAN A CHOICE.** The
 * template's static names `#32516`, which is IDI_ASTERISK, and none of
 * the four predefined message icons is drawn here - MessageBox draws
 * none either. They are the display driver's, the way 16.47 found the
 * cursors were, so drawing them is a measurement and some artwork; an
 * empty slot where it goes says so more honestly than a guessed one.
 *
 * What OK does is ExitWindows, and what that does here is switch the
 * machine off, since there is no DOS to go back to. See sysexit.c.
 */
static BOOL exit_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    (void)lp;

    switch (msg) {
    case WM_INITDIALOG:
        SetFocus(GetDlgItem(dlg, IDOK));
        return FALSE;

    case WM_COMMAND:
        if ((int)wp == IDOK || (int)wp == IDCANCEL) {
            EndDialog(dlg, (int)wp);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static void exit_windows(HWND owner)
{
    static const struct pmctl c[] = {
        { PM_LBL, "You are about to leave Mullion.",
          60, 20, 250, FONT_HEIGHT, 0 },
        { "BUTTON", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP,
          "OK",     60, 56, PM_BTNW, PM_BTNH, IDOK },
        { PM_BTN, "Cancel", 180, 56, PM_BTNW, PM_BTNH, IDCANCEL },
    };
    HWND dlg = pm_dialog("Exit Mullion", 320, 92, owner, exit_proc,
                         c, (int)(sizeof(c) / sizeof(c[0])));

    if (!dlg || dlg_run(dlg, 0) != IDOK) return;

    /* Save Settings on Exit finally has an exit to save on. It writes
       through on every change already, so there is nothing left over -
       but the moment is real now, and the shell says so. */
    kprintf("pm: Exit Mullion\n");
    if (!ExitWindows(0, 0))
        kprintf("pm: a program would not let the session end\n");
}

/* ---- DDE: what an installer talks to ------------------------------ */

/*
 * **PROGRAM MANAGER'S DDE INTERFACE**, which every installer of the era
 * used to make its group and its icons - and which this shell did not
 * answer, so Office 4.2's setup reported "Unable to start DDE
 * communication with Program Manager". The interface is the SDK's: the
 * application and topic are both PROGMAN, WM_DDE_EXECUTE carries
 * bracketed commands, and WM_DDE_REQUEST with the item PROGMAN answers
 * the group names, one to a line.
 *
 * What is implemented is what a 1993 setup sends: CreateGroup, ShowGroup,
 * AddItem, DeleteItem and ReplaceItem, with Reload and ExitProgman
 * acknowledged and not acted on. **DeleteGroup is refused**, with a
 * negative acknowledgement: a group window keeps its group's INDEX, and
 * taking one out of the middle would move every window's group under it.
 *
 * The conversation is the plain one, not DDEML's: atoms out of the global
 * table, the commands and the answers in global blocks the receiver
 * frees, acknowledgements posted.
 */
#define WM_DDE_INITIATE   0x03E0
#define WM_DDE_TERMINATE  0x03E1
#define WM_DDE_ACK        0x03E4
#define WM_DDE_DATA       0x03E5
#define WM_DDE_REQUEST    0x03E6
#define WM_DDE_EXECUTE    0x03E8

static int g_dde_group = -1;            /* where AddItem puts an item */

static int cmd_is(const char *a, const char *b)
{
    while (*a && *b) {
        int x = *a++, y = *b++;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
    }
    return !*a && !*b;
}

static int dde_int(const char *s)
{
    int v = 0, neg = 0;

    if (*s == '-') { neg = 1; s++; }
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return neg ? -v : v;
}


static int dde_is(WORD atom, const char *want)
{
    char b[64];
    int i;

    if (!atom) return 1;                /* a null atom is "anybody" */
    if (!atom_name(1, atom, b, (int)sizeof(b))) return 0;
    for (i = 0; b[i] && want[i]; i++) {
        int x = b[i], y = want[i];
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
    }
    return !b[i] && !want[i];
}

static int group_named(const char *name)
{
    int i;

    for (i = 0; i < GROUP_COUNT; i++) {
        const char *a = g_groups[i].name, *b = name;
        while (*a && *b) {
            int x = *a++, y = *b++;
            if (x >= 'a' && x <= 'z') x -= 32;
            if (y >= 'a' && y <= 'z') y -= 32;
            if (x != y) break;
        }
        if (!*a && !*b) return i;
    }
    return -1;
}

/* The arguments of one command, split at the commas that are not inside
   quotes, each with its quotes and its outer spaces taken off. */
#define DDE_ARGS 10
static int dde_split(char *s, char *arg[DDE_ARGS])
{
    int n = 0, q = 0;
    char *p = s, *start = s;

    for (;; p++) {
        if (*p == '"') q = !q;
        if ((*p == ',' && !q) || !*p) {
            char end = *p, *a = start, *z = p;
            *p = 0;
            while (*a == ' ') a++;
            while (z > a && z[-1] == ' ') z--;
            *z = 0;
            if (*a == '"') { a++; if (z > a && z[-1] == '"') z[-1] = 0; }
            if (n < DDE_ARGS) arg[n++] = a;
            if (!end) break;
            start = p + 1;
        }
    }
    return n;
}

static int dde_create_group(const char *name)
{
    int i = group_named(name);
    struct proggroup *g;

    if (i >= 0) { g_dde_group = i; activate_group(i); return 1; }
    if (GROUP_COUNT >= MAX_GROUPS) {
        kprintf("pm: DDE CreateGroup(\"%s\") - no room for another group\n",
                name);
        return 0;
    }
    g = &g_groups[GROUP_COUNT];
    str_copy(g->name, (int)sizeof(g->name), name);
    g->count = 0;
    g->sel   = 0;
    g->hwnd  = 0;
    g_group_count++;
    kprintf("pm: DDE CreateGroup(\"%s\")\n", g->name);
    open_group(g_group_count - 1);
    pm_rebuild_menu();
    pm_save();
    g_dde_group = g_group_count - 1;
    return 1;
}

static int dde_add_item(char *arg[], int n)
{
    struct proggroup *g;
    struct progitem *it;
    const char *cmd = n > 0 ? arg[0] : "";
    const char *name = n > 1 && arg[1][0] ? arg[1] : NULL;
    const char *icon = n > 2 && arg[2][0] ? arg[2] : NULL;
    int index = n > 3 && arg[3][0] ? dde_int(arg[3]) : 0;
    char base[64];

    if (g_dde_group < 0 || g_dde_group >= GROUP_COUNT) g_dde_group = g_current;
    if (g_dde_group < 0 || g_dde_group >= GROUP_COUNT) return 0;
    g = &g_groups[g_dde_group];
    if (g->count >= MAX_ITEMS) {
        kprintf("pm: DDE AddItem - group \"%s\" is full\n", g->name);
        return 0;
    }

    /* With no name the item is called after its program, as 3.1 did:
       the file's own name without its directory or extension. */
    if (!name) {
        const char *b = cmd, *p;
        int k = 0;

        for (p = cmd; *p && *p != ' '; p++)
            if (*p == '\\' || *p == ':') b = p + 1;
        while (b[k] && b[k] != '.' && b[k] != ' ' && k < (int)sizeof(base) - 1) {
            base[k] = b[k];
            k++;
        }
        base[k] = 0;
        name = base;
    }

    it = &g->items[g->count];
    {
        int k;
        for (k = 0; k < (int)sizeof(*it); k++) ((uint8_t *)it)[k] = 0;
    }
    str_copy(it->name, (int)sizeof(it->name), name);
    str_copy(it->file, (int)sizeof(it->file), cmd);
    it->minimised = n > 8 && arg[8][0] == '1';
    if (n > 6) str_copy(it->dir, (int)sizeof(it->dir), arg[6]);

    /* The icon is the program's own unless another file was named. */
    {
        char exe[128];
        int k;

        for (k = 0; cmd[k] && cmd[k] != ' ' && k < (int)sizeof(exe) - 1; k++)
            exe[k] = cmd[k];
        exe[k] = 0;
        item_set_icon(it, icon ? icon : exe, index);
    }

    g->sel = g->count;
    g->count++;
    kprintf("pm: DDE AddItem(\"%s\", %s) in \"%s\"\n", it->name, it->file,
            g->name);
    group_refresh(g);
    pm_save();
    return 1;
}

static int dde_delete_item(const char *name)
{
    struct proggroup *g;
    int i, k;

    if (g_dde_group < 0 || g_dde_group >= GROUP_COUNT) return 0;
    g = &g_groups[g_dde_group];
    for (i = 0; i < g->count; i++) {
        const char *a = g->items[i].name, *b = name;
        while (*a && *b) {
            int x = *a++, y = *b++;
            if (x >= 'a' && x <= 'z') x -= 32;
            if (y >= 'a' && y <= 'z') y -= 32;
            if (x != y) break;
        }
        if (*a || *b) continue;
        /* By hand: a structure assignment this size is a call to memcpy,
           which this kernel does not have. */
        for (k = i; k < g->count - 1; k++) {
            uint8_t *d = (uint8_t *)&g->items[k];
            const uint8_t *f = (const uint8_t *)&g->items[k + 1];
            unsigned z;
            for (z = 0; z < sizeof(g->items[k]); z++) d[z] = f[z];
        }
        g->count--;
        if (g->sel >= g->count) g->sel = g->count ? g->count - 1 : 0;
        group_refresh(g);
        pm_save();
        return 1;
    }
    return 0;
}

/* One command, its name before the parenthesis and its arguments in it. */
static int dde_command(char *c)
{
    char *open = c, *close, *arg[DDE_ARGS];
    int n;

    while (*open && *open != '(') open++;
    if (!*open) { arg[0] = (char *)""; n = 0; }
    else {
        *open++ = 0;
        close = open;
        { int q = 0; while (*close && (q || *close != ')')) { if (*close == '"') q = !q; close++; } }
        *close = 0;
        n = dde_split(open, arg);
    }

    kprintf("pm: DDE %s\n", c);
    if (cmd_is(c, "CreateGroup")) return n ? dde_create_group(arg[0]) : 0;
    if (cmd_is(c, "ShowGroup")) {
        int i = n ? group_named(arg[0]) : -1;
        if (i < 0) return 0;
        g_dde_group = i;
        activate_group(i);
        return 1;
    }
    if (cmd_is(c, "AddItem")) return dde_add_item(arg, n);
    if (cmd_is(c, "DeleteItem") || cmd_is(c, "ReplaceItem"))
        return n ? dde_delete_item(arg[0]) || cmd_is(c, "ReplaceItem") : 0;
    if (cmd_is(c, "Reload") || cmd_is(c, "ExitProgman")) return 1;
    if (cmd_is(c, "DeleteGroup")) {
        kprintf("pm: DDE DeleteGroup refused - a group window keeps its "
                "group's index\n");
        return 0;
    }
    return 0;
}

/* Every [command] in an execute string; the answer is whether all of them
   worked, which is what the acknowledgement's fAck says. */
static int dde_execute(char *s)
{
    int ok = 1;

    while (*s) {
        char *b, *e;
        int q = 0;

        while (*s && *s != '[') s++;
        if (!*s) break;
        b = ++s;
        for (e = b; *e && (q || *e != ']'); e++) if (*e == '"') q = !q;
        if (!*e) break;
        *e = 0;
        if (!dde_command(b)) ok = 0;
        s = e + 1;
    }
    return ok;
}

static LRESULT pm_dde(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND client = (HWND)wp;

    switch (msg) {
    case WM_DDE_INITIATE:
        if (!dde_is(LOWORD(lp), "PROGMAN") || !dde_is(HIWORD(lp), "PROGMAN"))
            return 0;
        kprintf("pm: DDE conversation with window %u\n", (unsigned)client);
        g_dde_group = g_current;
        SendMessage(client, WM_DDE_ACK, (WPARAM)hwnd,
                    MAKELONG(atom_add(1, "PROGMAN"), atom_add(1, "PROGMAN")));
        return 0;

    case WM_DDE_EXECUTE: {
        WORD hcmd = HIWORD(lp);
        char *s = (char *)w16_ptr(W16GlobalLock(hcmd));
        static char buf[2048];
        int i, ok = 0;

        if (s) {
            for (i = 0; s[i] && i < (int)sizeof(buf) - 1; i++) buf[i] = s[i];
            buf[i] = 0;
            ok = dde_execute(buf);
        }
        W16GlobalUnlock(hcmd);
        PostMessage(client, WM_DDE_ACK, (WPARAM)hwnd,
                    MAKELONG(ok ? 0x8000 : 0, hcmd));
        return 0;
    }

    case WM_DDE_REQUEST: {
        /* The group names, a line each, as CF_TEXT in a DDEDATA block:
           the flags word says fResponse and fRelease, so the client
           frees it, then the format, then the text. */
        WORD item = HIWORD(lp);
        char text[MAX_GROUPS * 66 + 4];
        int n = 0, i, k;
        WORD h;
        uint8_t *p;

        {
            char nm[64];

            if (!atom_name(1, item, nm, (int)sizeof nm)) nm[0] = 0;
            kprintf("pm: DDE request for \"%s\", format %u\n", nm,
                    (uint32_t)LOWORD(lp));
        }
        if (!dde_is(item, "PROGMAN") && !dde_is(item, "Groups")) {
            PostMessage(client, WM_DDE_ACK, (WPARAM)hwnd, MAKELONG(0, item));
            return 0;
        }
        for (i = 0; i < GROUP_COUNT; i++) {
            for (k = 0; g_groups[i].name[k] && n < (int)sizeof(text) - 3; k++)
                text[n++] = g_groups[i].name[k];
            text[n++] = '\r';
            text[n++] = '\n';
        }
        text[n] = 0;
        h = W16GlobalAlloc(0x2002 /* GMEM_MOVEABLE | GMEM_DDESHARE */,
                           (DWORD)(n + 5));
        p = h ? (uint8_t *)w16_ptr(W16GlobalLock(h)) : NULL;
        if (!p) {
            PostMessage(client, WM_DDE_ACK, (WPARAM)hwnd, MAKELONG(0, item));
            return 0;
        }
        p[0] = 0x00; p[1] = 0x30;          /* fResponse | fRelease */
        p[2] = 1;    p[3] = 0;             /* CF_TEXT */
        for (i = 0; i <= n; i++) p[4 + i] = (uint8_t)text[i];
        W16GlobalUnlock(h);
        PostMessage(client, WM_DDE_DATA, (WPARAM)hwnd, MAKELONG(h, item));
        return 0;
    }

    case WM_DDE_TERMINATE:
        PostMessage(client, WM_DDE_TERMINATE, (WPARAM)hwnd, 0);
        return 0;

    case WM_DDE_ACK:
        return 0;
    }
    return 0;
}

#define PM_PRINT_TIMER 0x5050

static LRESULT progman_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_DDE_INITIATE:
    case WM_DDE_EXECUTE:
    case WM_DDE_REQUEST:
    case WM_DDE_TERMINATE:
    case WM_DDE_ACK:
        return pm_dde(hwnd, msg, wp, lp);

    case WM_CREATE:
        kprintf("pm: Program Manager created\n");
        win_set_timer(hwnd, PM_PRINT_TIMER, 1000, 0);
        return 0;

    /*
     * **A PRINT JOB THAT FAILED ON ITS WAY TO THE PRINTER IS SAID HERE**,
     * because the program that printed it has gone back to work and the
     * shell is the one thing always running - under the name Print
     * Manager, which is where 3.1 said it. See ipp.h.
     */
    case WM_TIMER:
        if (wp == PM_PRINT_TIMER) {
            char text[256];

            /*
             * **AND PRINT MANAGER IS STARTED WHEN A DOCUMENT IS WAITING**,
             * as an icon, the way 3.1 started it for a program that
             * printed; once it is running, what the spooler says is its
             * to say.
             */
            /* **THE POWER BUTTON ASKS WHAT THE FILE MENU ASKS**, decided
               December 2026: a press heard by ACPICA puts up Shut Down,
               and OK ends the session as the menu item does. Asked here
               because a box cannot go up from the interrupt that heard
               it; presses while the box is up are the one question. */
            if (acpi_power_button_take()) {
                if (!g_shutdown_asking)
                    SendMessage(hwnd, WM_COMMAND, IDM_SHUTDOWN, 0);
                return 0;
            }
            /* **AND THE BATTERY, WHEN IT RUNS LOW**, which 3.1's
               POWER.DRV said in a box of its own titled Low Battery:
               once, on the fall to critical on battery (power.c), and
               not at all with the Power applet's Power Management set
               to Off. The sentence is this project's own. */
            if (power_take_warning()) {
                char mode[16];

                profile_get(w16_win_ini(), "Power", "Mode", "Advanced",
                            mode, sizeof mode);
                if (mode[0] != 'O' && mode[0] != 'o')
                    MessageBox(hwnd, "The battery is nearly empty. Plug the "
                               "computer in, or save your work and shut "
                               "it down.", "Low Battery", MB_OK);
                return 0;
            }
            /* a boot that stopped, asked about once (errrep.c) */
            if (errrep_poll(hwnd)) return 0;
            /* the network drives kept from the last session (netuse.c) */
            if (netuse_poll(hwnd)) return 0;
            /* and the updater's one sentence (24.5), said the same way */
            if (update_take_alert(text, sizeof text)) {
                MessageBox(hwnd, text, "Updates", MB_OK);
                return 0;
            }
            if (printman_is_open()) return 0;
            if (ipp_pending()) {
                printman_open_auto();
                return 0;
            }
            if (ipp_take_alert(text, sizeof text))
                MessageBox(hwnd, text, "Print Manager", MB_OK);
            return 0;
        }
        return DefWindowProc(hwnd, msg, wp, lp);

    /*
     * **THE ACTIVE GROUP IS TICKED IN THE WINDOW MENU**, which is what
     * 3.x did and what this could not do until 16.43 drew a check mark
     * at all - `CheckMenuItem` stored the flag and the item looked
     * exactly like every other one.
     *
     * WM_INITMENU is the moment for it because the answer changes: the
     * menu is built once and which group is current is a question about
     * now. That is the same reason the system menu greys its items when
     * it is about to be shown rather than when it is made.
     */
    case WM_INITMENU: {
        HMENU bar = (HMENU)wp;
        int i, have = current_item() != NULL;

        for (i = 0; i < GROUP_COUNT; i++)
            menu_set_state(bar, (UINT)(IDM_WINDOW0 + i),
                           (UINT)(i == g_current ? MF_CHECKED : MF_UNCHECKED),
                           MF_CHECKED);

        /*
         * **AND OPEN AND DELETE GREY WHEN THERE IS NOTHING TO OPEN OR
         * DELETE**, which is the same rule the system menu's items
         * follow and for the same reason: the answer is a question about
         * now, and WM_INITMENU is the moment it can be asked. A group
         * that has been minimised has a selection and cannot show it, so
         * it counts as nothing selected.
         */
        menu_set_state(bar, IDM_OPEN,
                       (UINT)(have ? MF_ENABLED : MF_GRAYED),
                       MF_GRAYED | MF_DISABLED);
        menu_set_state(bar, IDM_DELETE,
                       (UINT)(have ? MF_ENABLED : MF_GRAYED),
                       MF_GRAYED | MF_DISABLED);

        /*
         * **MOVE AND COPY WANT AN ITEM AND A SECOND GROUP TO PUT IT
         * IN**, which is two questions rather than one: a shell with a
         * single group can select an item and has nowhere to move it.
         */
        menu_set_state(bar, IDM_MOVE,
                       (UINT)(have && GROUP_COUNT > 1
                              ? MF_ENABLED : MF_GRAYED),
                       MF_GRAYED | MF_DISABLED);
        menu_set_state(bar, IDM_COPY,
                       (UINT)(have && GROUP_COUNT > 1
                              ? MF_ENABLED : MF_GRAYED),
                       MF_GRAYED | MF_DISABLED);

        /*
         * **AND PROPERTIES NEEDS ONLY A GROUP**, because the group
         * itself is what it edits when nothing in it is selected -
         * which is what 3.x did and what makes a group created by File
         * - New, with nothing in it yet, renameable.
         */
        menu_set_state(bar, IDM_PROPS,
                       (UINT)(current_group() ? MF_ENABLED : MF_GRAYED),
                       MF_GRAYED | MF_DISABLED);

        menu_set_state(bar, IDM_MINUSE,
                       (UINT)(g_minuse ? MF_CHECKED : MF_UNCHECKED),
                       MF_CHECKED);
        menu_set_state(bar, IDM_SAVESET,
                       (UINT)(g_saveset ? MF_CHECKED : MF_UNCHECKED),
                       MF_CHECKED);
        return 0;
    }

    /*
     * Shift+F5 and Shift+F4, which are what the Window menu now draws
     * against Cascade and Tile. They arrive here rather than at a group
     * because the frame is what is active when no group is - and when
     * one IS active `group_proc` passes what it does not handle to
     * DefWindowProc, which is not this. So the frame gets them only
     * sometimes, which is why the group forwards them.
     *
     * **GetKeyState IS THE RIGHT QUESTION AND GetAsyncKeyState IS
     * NOT.** The first answers about the keystroke being handled and the
     * second about the keyboard now, and under a cooperative scheduler
     * with one queue they agree almost always - which is exactly why
     * using the wrong one looks correct. 16.15.
     */
    case WM_KEYDOWN:
        if (GetKeyState(VK_SHIFT) < 0) {
            if (wp == VK_F5) { cascade(); return 0; }
            if (wp == VK_F4) { tile();    return 0; }
        }
        return 0;

    case WM_COMMAND:
        if (wp == IDM_RUN) { run_dialog(hwnd); return 0; }
        if (wp >= IDM_WINDOW0 && wp < IDM_WINDOW0 + GROUP_COUNT) {
            activate_group((int)wp - IDM_WINDOW0);
            return 0;
        }
        switch (wp) {
        case IDM_CASCADE: cascade();       return 0;
        case IDM_TILE:    tile();          return 0;
        case IDM_ARRANGE: arrange_icons(); return 0;

        /*
         * **OPEN IS WHAT DOUBLE CLICKING ALREADY DOES**, and it has been
         * greyed since 9.6 behind a comment saying it needed a dialog.
         * It needs `launch`, which has been three lines away since the
         * same milestone - the greying was a rule applied to a menu
         * rather than to the items on it.
         */
        case IDM_OPEN: {
            struct progitem *it = current_item();
            if (it) launch(it);
            return 0;
        }

        case IDM_DELETE:  delete_item(hwnd); return 0;
        case IDM_NEW:     new_dialog(hwnd);  return 0;
        case IDM_PROPS:   props_dialog(hwnd); return 0;
        case IDM_MOVE:    move_dialog(hwnd, 0); return 0;
        case IDM_COPY:    move_dialog(hwnd, 1); return 0;
        case IDM_ABOUT:   about_box(hwnd);   return 0;

        /*
         * **MINIMIZE ON USE IS A REAL TOGGLE**, and it is the one
         * Options item that can be: it costs `launch` two calls, where
         * Auto Arrange describes a layout this shell has no other
         * way to do - and Save Settings described a file it did not
         * write until 16.52, which is the case below this one.
         */
        case IDM_MINUSE:
            g_minuse = !g_minuse;
            kprintf("pm: Minimize on Use is %s\n", g_minuse ? "on" : "off");
            pm_save();
            return 0;

        /*
         * **TICKING IT SAVES AT ONCE AND UNTICKING IT WRITES THE
         * UNTICK**, which is the one write that has to happen with the
         * box off: a file saying `SaveSettings=1` would otherwise turn
         * itself back on at the next boot. So this is not `pm_save`
         * with the flag set - it is the flag, and then the one key.
         */
        case IDM_SAVESET: {
            char path[64];

            g_saveset = !g_saveset;
            kprintf("pm: Save Settings is %s\n", g_saveset ? "on" : "off");
            if (g_saveset) {
                pm_save();
            } else {
                pm_ini_path(path, (int)sizeof(path));
                pm_write_int(path, PM_SECTION, "SaveSettings", 0);
            }
            return 0;
        }
        /*
         * And this hands the machine over exactly as double clicking a
         * program item does - see `launch`, where the same sentence is
         * written at length. A machine with no WINTUTOR.EXE on it gets
         * WinExec's own refusal in the log and nothing else, which is
         * what decision 9 leaves every one of these as.
         */
        case IDM_TUTOR:
            kprintf("pm: start the Tutorial (wintutor.exe)\n");
            WinExec("wintutor.exe", SW_SHOWNORMAL);
            return 0;

        case IDM_EXIT:
            exit_windows(hwnd);
            return 0;
        case IDM_TASKLIST:
            taskman_open();
            return 0;
        case IDM_RESTART:
        case IDM_SHUTDOWN: {
            int ok;

            if (g_shutdown_asking) return 0;     /* the box is already up */
            g_shutdown_asking = 1;
            ok = MessageBox(hwnd, wp == IDM_RESTART ? "Restart the computer?"
                                                    : "Shut down the computer?",
                            wp == IDM_RESTART ? "Restart" : "Shut Down",
                            MB_OKCANCEL) == IDOK;
            g_shutdown_asking = 0;
            if (!ok) return 0;
            kprintf("pm: %s\n", wp == IDM_RESTART ? "Restart" : "Shut Down");
            if (!ExitWindows(wp == IDM_RESTART ? EW_REBOOTSYSTEM : 0, 0))
                kprintf("pm: a program would not let the session end\n");
            return 0;
        }

        /* The three Help items, over 17.10's viewer and PROGMAN.HLP,
           which is written here as every application's help is. */
        case IDM_HELPIDX:
            winhelp_request("PROGMAN.HLP", HELP_INDEX, 0, NULL);
            return 0;
        case IDM_HELPSRCH:
            winhelp_request("PROGMAN.HLP", HELP_PARTIALKEY, 0, "");
            return 0;
        case IDM_HELPUSE:
            winhelp_request("PROGMAN.HLP", HELP_HELPONHELP, 0, NULL);
            return 0;
        default:
            kprintf("pm: command %u is greyed and says why\n", (uint32_t)wp);
            return 0;
        }

    /*
     * **CLOSING PROGRAM MANAGER IS EXIT WINDOWS**, which is what 3.x did:
     * the shell's own Close asks the same question as the File menu, and
     * Program Manager goes away only when the session does. It used to
     * destroy itself and end the shell's loop, leaving a machine with a
     * desktop and nothing on it.
     */
    case WM_CLOSE:
        exit_windows(hwnd);
        return 0;

    case WM_DESTROY:
        kprintf("pm: Program Manager destroyed\n");
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProc(hwnd, msg, wp, lp);
    }
}

/* ------------------------------------------------------------------ */

/*
 * **PROGRAM MANAGER'S MENU, MEASURED OUT OF PROGRAM MANAGER'S OWN
 * RESOURCE** rather than remembered - PROGMAN.EXE's MENU 5, read the way
 * 16.44 read USER.EXE's system menu. Every string here is that
 * resource's, including the accelerator after the tab, and so is the
 * order and every separator.
 *
 * What it corrected: **seven items were missing their accelerator** -
 * Open, Move, Copy, Delete, Properties, Cascade and Tile all carry one -
 * and the Help menu's two separators were in one place rather than two.
 * This shell had drawn its own approximation of a menu it could have
 * read since the distribution was first expanded.
 *
 * **AN ACCELERATOR ON AN ENABLED ITEM IS A PROMISE AND ONE ON A GREYED
 * ITEM IS NOT**, which is 16.44's rule for Ctrl+Esc against the greyed
 * Switch To: the grey IS the statement, so F7 and F8 may be drawn beside
 * Move and Copy without being keys that do anything. Enter, Del,
 * Shift+F5 and Shift+F4 are on items that work, and they work.
 *
 * The ids are this shell's own and deliberately not Microsoft's. They
 * are internal to a native program, nothing outside reads one, and
 * changing them would buy nothing; what has to match is what a person
 * sees.
 */

/* ------------------------------------------------------------------ */
/* Save Settings, which three milestones named and none did            */
/* ------------------------------------------------------------------ */

/*
 * **PROGMAN.EXE NAMES ITS OWN KEYS, SO MOST OF THIS IS MEASURED.** Its
 * string table carries `PROGMAN.INI`, a `[Settings]` section with
 * `AutoArrange`, `MinOnRun`, `SaveSettings`, `Window` and `Order`, and
 * a `[Groups]` section - 16.45's method pointed at the other thing a
 * shell keeps, and it settles the filename, the section and the key
 * names without a guess.
 *
 * **WHAT IT CANNOT SETTLE IS `[Groups]`, BECAUSE THE DISTRIBUTION
 * SHIPS NO .GRP AT ALL.** Zero, across the whole expanded media: a
 * group file is something SETUP writes at install time, so there is no
 * binary group format on the disks to measure and "Visual fidelity"
 * forbids inventing one. A `[Groups] Group1=C:\MULLION\MAIN.GRP`
 * written here would name a file that does not exist and cannot.
 *
 * So the measured keys are written with their measured meanings and
 * the groups go in sections of this project's own, named so that
 * nothing could mistake one for 3.x's. That is 16.23's argument for
 * REGISTRY.TXT and it holds for the same reason: nothing but this
 * shell reads them.
 *
 * **AND `[Groups]` IS NEVER WRITTEN**, which is the other half of the
 * same rule - a file we cannot read is one we must not overwrite. It
 * costs nothing to honour, because `profile_write` rewrites ONE key and
 * preserves the rest of the file: this shell can keep its settings in
 * somebody else's PROGMAN.INI without destroying anything in it.
 *
 * Three of the five measured keys are deliberately left out, each for
 * its own reason rather than for one:
 *
 * - **`AutoArrange`**, because this shell's is ticked AND greyed -
 *   16.45's exact statement for a setting that cannot be turned off,
 *   a group's items being laid out from its client width every time it
 *   paints. Writing it would store a value nothing can read back, which
 *   is the test that keeps WINFILE.INI out of this milestone as well.
 * - **`Order`**, which orders the entries of the `[Groups]` section
 *   that is not written.
 * - **`Window`**, and that one is a refusal rather than a non-cost.
 *   PROGMAN's format string for it is `%d %d %d %d %d` - five integers,
 *   space-separated where WINFILE's are comma-separated - so the FIELD
 *   COUNT is measured and **which five fields they are is not**. Nor is
 *   there a moment to write one: a window's rectangle changes on every
 *   WM_MOUSEMOVE of a drag, and the moment 3.x saved it at was Exit,
 *   which cannot happen here. So a group that is moved stays where it
 *   was put until the shell is restarted, and that is stated rather
 *   than approximated.
 */

/*
 * **ONE ITEM IS ONE LINE AND THE DESCRIPTION COMES LAST.** A comma
 * separates the fields and a description may contain one - "Notepad,
 * old" is a thing somebody may type into Properties - so the field that
 * can hold a comma is the one with nothing after it, and the parser
 * takes everything past the third separator.
 *
 * That is sound rather than lucky: the two fields in front of it are
 * PATHS, and a comma is one of the characters a DOS filename may not
 * contain. No field before the last can hold the separator.
 *
 * `item_format` and `item_parse` are a pair, and they know nothing
 * about a filesystem - which is what lets the format be checked against
 * arithmetic on a fabricated line with no disk at all. That is the
 * shape `region.c` has for its set algebra and `riff.c` for its chunks.
 */
static BOOL item_format(const struct progitem *it, char *out, int cap)
{
    int fl = 0, dl = 0, nl = 0, n = 0, i;

    while (it->file[fl]) fl++;
    while (it->dir[dl])  dl++;
    while (it->name[nl]) nl++;

    if (!nl) return FALSE;                  /* no description, no item */
    if (fl + dl + nl + 4 > cap) return FALSE;

    for (i = 0; i < fl; i++) out[n++] = it->file[i];
    out[n++] = ',';
    for (i = 0; i < dl; i++) out[n++] = it->dir[i];
    out[n++] = ',';
    out[n++] = it->minimised ? '1' : '0';
    out[n++] = ',';
    for (i = 0; i < nl; i++) out[n++] = it->name[i];
    out[n] = 0;
    return TRUE;
}

static BOOL item_parse(const char *line, struct progitem *it)
{
    int at = 0, n, field;

    it->name[0] = it->file[0] = it->dir[0] = 0;
    it->minimised = 0;
    it->icon = IDI_APP;

    for (field = 0; field < 3; field++) {
        char *dst = field == 0 ? it->file : (field == 1 ? it->dir : NULL);
        int   cap = field == 0 ? (int)sizeof(it->file)
                               : (int)sizeof(it->dir);

        n = 0;
        while (line[at] && line[at] != ',') {
            if (field == 2) {
                if (n == 0) it->minimised = line[at] == '1';
            } else if (n < cap - 1) {
                dst[n] = line[at];
            } else {
                return FALSE;               /* refuse, never truncate */
            }
            n++; at++;
        }
        if (field < 2) dst[n] = 0;
        /*
         * **AND NO INPUT DISTINGUISHES THIS REFUSAL FROM THE ONE AT THE
         * END**, which a wrong-direction run said and reading would
         * not: with a separator missing, the three greedy field reads
         * consume everything there is, so the description is empty and
         * the line is refused there instead. Removing this line costs
         * the check NOTHING - measured, 255 of 255. It stays because it
         * is the direct statement of the rule and because it refuses
         * before anything has been read into the caller's structure;
         * what it is not is a thing the check can see.
         */
        if (line[at] != ',') return FALSE;  /* a line with too few */
        at++;
    }

    /* And the rest is the description, commas and all. */
    for (n = 0; line[at]; n++, at++) {
        if (n >= (int)sizeof(it->name) - 1) return FALSE;
        it->name[n] = line[at];
    }
    it->name[n] = 0;
    return it->name[0] != 0;
}

static void pm_ini_path(char *out, int cap)
{
    const char *dir = w16_windows_dir();
    int n = 0, i;

    for (i = 0; dir[i] && n < cap - (int)sizeof(PM_INI) - 1; i++)
        out[n++] = dir[i];
    out[n++] = '\\';
    for (i = 0; PM_INI[i]; i++) out[n++] = PM_INI[i];
    out[n] = 0;
}

/* `Mullion.Group3`, which is the section one group's items live in. */
static void pm_group_section(int i, char *out, int cap)
{
    int n = 0, j;

    for (j = 0; g_own[j] && n < cap - 10; j++) out[n++] = g_own[j];
    out[n++] = '.';
    for (j = 0; "Group"[j]; j++) out[n++] = "Group"[j];
    if (i + 1 >= 10) out[n++] = (char)('0' + (i + 1) / 10);
    out[n++] = (char)('0' + (i + 1) % 10);
    out[n] = 0;
}

static void pm_num(int v, char *out)
{
    int n = 0;

    if (v < 0) { out[n++] = '-'; v = -v; }
    if (v >= 100) out[n++] = (char)('0' + v / 100 % 10);
    if (v >= 10)  out[n++] = (char)('0' + v / 10 % 10);
    out[n++] = (char)('0' + v % 10);
    out[n] = 0;
}

/*
 * **THE ICON IS A KEY OF ITS OWN, WHICH IS THE ADDITIVE ANSWER.**
 * 16.52's item line is three paths and a description and is already on
 * disks this project has written; adding a fifth field to it would make
 * every existing line mean something slightly different, and 16.23's
 * rule is that a file we did not write is one we must not reinterpret.
 * So the icon goes in `IconN` beside `ItemN` and an old line still
 * means what it meant.
 *
 * `index,path`, and the path may be absent - which is the built-in
 * case, this shell's own drawn pair. **Neither field can contain the
 * separator**: an index is digits and a comma is not valid in a DOS
 * filename, which is the same argument that put the description last in
 * the item line rather than a coincidence.
 */
static BOOL icon_format(const struct progitem *it, char *out, int cap)
{
    int n = 0, k;

    if (cap < 24) return FALSE;
    pm_num(it->iconindex, out);
    while (out[n]) n++;
    if (it->iconfile[0]) {
        out[n++] = ',';
        for (k = 0; it->iconfile[k]; k++) {
            if (n >= cap - 1) return FALSE;     /* refuse, never truncate */
            out[n++] = it->iconfile[k];
        }
    }
    out[n] = 0;
    return TRUE;
}

/*
 * And back. **A line with no digits at all is refused**, because an
 * index that defaulted to zero would silently move every item in a
 * damaged file to the first icon rather than leaving it the one it had.
 */
static BOOL icon_parse(const char *line, char *file, int cap, int *index)
{
    int at = 0, n = 0, v = 0;

    file[0] = 0;
    *index = 0;
    while (line[at] >= '0' && line[at] <= '9') {
        v = v * 10 + (line[at] - '0');
        at++; n++;
        if (n > 4) return FALSE;                /* not an index */
    }
    if (!n) return FALSE;
    *index = v;

    if (!line[at]) return TRUE;                 /* the built-in pair */
    if (line[at] != ',') return FALSE;
    at++;
    for (n = 0; line[at]; n++, at++) {
        if (n >= cap - 1) return FALSE;
        file[n] = line[at];
    }
    file[n] = 0;
    return TRUE;
}


static void pm_write_int(const char *path, const char *sec,
                         const char *key, int v)
{
    char num[8];

    pm_num(v, num);
    profile_write(path, sec, key, num);
}

/*
 * **THE BOX MEANS "KEEP MY SETTINGS" AND THE SHELL WRITES THROUGH ON
 * CHANGE**, where 3.x deferred the whole write to Exit. That is a
 * deviation and it was forced rather than chosen: Exit Windows was
 * greyed until the first real machine, so a tick that only ever saved
 * at exit would have been a tick that never saved - and writing through
 * is kept now there is an exit, because a session can still end at the
 * power button.
 *
 * What 3.x was buying by deferring was one disk write instead of many
 * on a machine with a floppy and four megabytes. "The hardware this has
 * to run on" sets the floor here at four GIGABYTES and a SATA disk, so
 * that argument does not reach this kernel; decision 10's test is
 * whether somebody looking at the screen in 1993 would have noticed,
 * and the answer for a write that happens a moment earlier is no.
 *
 * It saves only the things whose moment is DISCRETE - an item created
 * or edited, a group made, a group selected, Minimize on Use toggled.
 * See above for why a window's rectangle is not one of them.
 */
static void pm_save(void)
{
    char path[64], sec[32], line[PM_LINE_MAX], key[16];
    int  i, j;

    if (!g_saveset) return;

    pm_ini_path(path, (int)sizeof(path));

    /* The two measured keys this shell can both write and read back. */
    pm_write_int(path, PM_SECTION, "MinOnRun", g_minuse ? 1 : 0);
    pm_write_int(path, PM_SECTION, "SaveSettings", 1);

    pm_write_int(path, PM_OWN, "Groups", GROUP_COUNT);
    pm_write_int(path, PM_OWN, "Layout", PM_LAYOUT);
    pm_write_int(path, PM_OWN, "Current", g_current);

    for (i = 0; i < GROUP_COUNT; i++) {
        struct proggroup *g = &g_groups[i];

        pm_group_section(i, sec, (int)sizeof(sec));
        profile_write(path, sec, "Name", g->name);
        pm_write_int(path, sec, "Items", g->count);
        for (j = 0; j < g->count; j++) {
            int n = 0, k;

            for (k = 0; "Item"[k]; k++) key[n++] = "Item"[k];
            pm_num(j + 1, key + n);
            if (!item_format(&g->items[j], line, (int)sizeof(line))) {
                kprintf("pm: \"%s\" will not fit on one line, not saved\n",
                        g->items[j].name);
                continue;
            }
            profile_write(path, sec, key, line);

            /*
             * **AND THE ICON, ALWAYS RATHER THAN ONLY WHEN IT DIFFERS
             * FROM THE DRAWN PAIR.** A key written only sometimes
             * leaves a stale one behind when an item is set back, and a
             * stale key is worse than a redundant one: it tells the
             * next boot to go looking for a file the item no longer
             * uses. One more rewrite per item, which costs nothing on
             * the hardware this has to run on - `inisim.py` is what
             * settled that the write path is cheap rather than an
             * argument about it.
             */
            n = 0;
            for (k = 0; "Icon"[k]; k++) key[n++] = "Icon"[k];
            pm_num(j + 1, key + n);
            if (icon_format(&g->items[j], line, (int)sizeof(line)))
                profile_write(path, sec, key, line);
        }
    }
    g_saved_current = g_current;
    kprintf("pm: settings saved to %s\n", path);
}

/*
 * **WHICH GROUP IS CURRENT IS A CHANGE AND IT IS ONE KEY**, so it
 * writes one rather than all of them. `profile_write` reads the whole
 * file and writes it back for each key it changes, which costs nothing
 * on the hardware this has to run on - and twenty-five of them for a
 * click that moved no icon and renamed nothing would still be silly.
 *
 * And it is reached from WM_LBUTTONDOWN, which is every click INSIDE a
 * group and not only the clicks that change which one - so what is
 * already on the disk is remembered and a click that changes nothing
 * writes nothing.
 */
static void pm_save_current(void)
{
    char path[64];

    if (!g_saveset || g_current == g_saved_current) return;
    pm_ini_path(path, (int)sizeof(path));
    pm_write_int(path, PM_OWN, "Current", g_current);
    g_saved_current = g_current;
}

/*
 * And the read, which happens before the group windows are made because
 * what it decides is how many there are.
 *
 * **A SETTING THAT IS NOT THERE IS THE DEFAULT, NOT AN ERROR**, which
 * is profile.c's own rule from 16.6: a machine with no PROGMAN.INI
 * behaves exactly like a fresh installation. So the table compiled into
 * this file IS the fallback, and it is replaced only when a saved file
 * describes at least one group with at least one item in it - a file
 * that says zero groups would otherwise be a desktop with nothing on
 * it, which is this project's own joke and not a thing to do to
 * somebody by accident.
 */
/*
 * **AN ITEM NOBODY GAVE AN ICON SHOWS ITS PROGRAM'S OWN**, which is
 * what 3.1's Program Manager did with every program it was handed. The
 * programs written here are boot modules rather than files, so the
 * picture comes out of the image (`module_icon`); a program that is
 * neither, or carries no icon, keeps the drawn one. The source is not
 * stored - `iconfile` stays empty - because it is the default rather
 * than a choice, and is derived again every boot.
 */
static void pm_own_icons(void)
{
    int i, j;

    for (i = 0; i < GROUP_COUNT; i++) {
        struct proggroup *g = &g_groups[i];

        for (j = 0; j < g->count; j++) {
            struct progitem *it = &g->items[j];
            HICON h;

            /* A built-in item names its drawn icon by handle alone, and
               the index is what Save Settings writes: a nought there
               would come back as the group icon. */
            /* An item read back from PROGMAN.INI names a native program
               by its name alone: it gets the picture drawn for it. */
            if (!it->iconfile[0] && !it->file[0] && it->icon == IDI_APP) {
                if (name_is(it->name, "Print Manager")) it->icon = IDI_PRINTER;
                else if (name_is(it->name, "MS-DOS Prompt")) it->icon = IDI_DOS;
                else if (name_is(it->name, "Task List")) it->icon = IDI_TASKLIST;
                else if (name_is(it->name, "Network")) it->icon = IDI_NETWORK;
            }
            if (!it->iconfile[0]
                && ((unsigned)it->icon & 0xFF00u) == H_ICON_TAG)
                it->iconindex = (int)((unsigned)it->icon & 0xFFu);
            if (it->iconfile[0] || it->icon != IDI_APP) continue;
            h = module_icon(it->file);
            if (h) it->icon = h;
        }
    }
}

/*
 * **AN ITEM WHOSE PROGRAM IS NOT ON THE MACHINE IS NOT SHOWN**, December
 * 2026, asked for by the person whose project this is. Media Player,
 * Sound Recorder and Object Packager are Microsoft's own programs, which
 * a builder's image carries and a public one does not - and there they
 * were three dead icons. The test is WinExec's own search
 * (winexec_exists), so an item is shown exactly when a double click
 * would start something.
 *
 * Only an item that names its program by a BARE name: one with a drive
 * or a folder in it is somebody's choice, perhaps on a disk that is not
 * attached today, and dropping it would let Save Settings delete it.
 */
static void pm_drop_absent(void)
{
    int i, j, k;

    for (i = 0; i < GROUP_COUNT; i++) {
        struct proggroup *g = &g_groups[i];

        for (j = 0; j < g->count; ) {
            struct progitem *it = &g->items[j];
            int bare = it->file[0] != 0;

            for (k = 0; it->file[k] && it->file[k] != ' '; k++)
                if (it->file[k] == ':' || it->file[k] == '\\'
                    || it->file[k] == '/') bare = 0;
            if (!bare || winexec_exists(it->file)) { j++; continue; }
            kprintf("pm: \"%s\" hidden, %s is not on this machine\n",
                    it->name, it->file);
            for (k = j; k + 1 < g->count; k++) g->items[k] = g->items[k + 1];
            g->count--;
        }
        if (g->sel >= g->count) g->sel = g->count ? g->count - 1 : 0;
    }
}

/*
 * **A NEW BUILT-IN ITEM IS OFFERED ONCE**, the way 3.1's Setup added new
 * programs to the groups an older install already had. Saved groups
 * replace the built-in table, so without this an item added in a release
 * would never reach a machine that had saved its settings. Each item of
 * a layout newer than LAYOUT is appended to the saved group of the same
 * name, unless that group holds one of the same name or command already
 * or is full; a group the person deleted is not made again for it. Then
 * Layout= moves on at the next save, so an item they delete stays
 * deleted.
 * Nothing is reordered, renamed or moved. How many were added.
 */
static int pm_same(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;

        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
    }
    return *a == *b;
}

static int pm_offer(const struct proggroup *builtin, int nb,
                    struct proggroup *loaded, int n, int layout)
{
    int gi, ii, k, j, added = 0;

    for (gi = 0; gi < nb; gi++) {
        const struct proggroup *b = &builtin[gi];

        for (ii = 0; ii < b->count; ii++) {
            const struct progitem *it = &b->items[ii];
            struct proggroup *g = NULL;
            int have = 0;

            if (it->since <= layout) continue;
            for (k = 0; k < n; k++)
                if (pm_same(loaded[k].name, b->name)) { g = &loaded[k]; break; }
            if (!g || g->count >= MAX_ITEMS) continue;
            for (j = 0; j < g->count; j++)
                if (pm_same(g->items[j].name, it->name)
                    || (it->file[0] && pm_same(g->items[j].file, it->file)))
                    have = 1;
            if (have) continue;
            {
                uint8_t *d = (uint8_t *)&g->items[g->count];
                const uint8_t *f = (const uint8_t *)it;
                unsigned z;

                for (z = 0; z < sizeof(*it); z++) d[z] = f[z];
            }
            g->count++;
            added++;
            kprintf("pm: \"%s\" offered to \"%s\", new in layout %d\n",
                    it->name, g->name, it->since);
        }
    }
    return added;
}

static void pm_load(void)
{
    char path[64], sec[32], line[PM_LINE_MAX], key[16];
    /*
     * **STATIC, BECAUSE THE WHOLE GROUP TABLE DOES NOT GO ON A 16KB
     * STACK.** Four groups of sixteen items is 30,208 bytes as a local,
     * and thread 0's boot stack is sixteen kilobytes - so this
     * overflowed it by about fourteen, straight into `boot_pd_dm`,
     * which `.bss` places immediately below `stack_bottom`. The symptom
     * was a page fault in `as_create` tens of thousands of instructions
     * later, when the frame allocator handed out a page whose 2MB
     * direct-map entry the overflow had overwritten. See "The stack
     * that ran into the page tables".
     *
     * It was over the stack before 16.53 as well, at about twenty-one
     * kilobytes; adding `iconfile` to a program item took it to thirty
     * and made it reach far enough to be noticed. Being read ONCE at
     * startup is what kept it from being noticed sooner, and is also
     * why static costs nothing here.
     */
    static struct proggroup loaded[MAX_GROUPS];
    int  n, i, j, items, cur, offered;

    pm_ini_path(path, (int)sizeof(path));

    g_minuse = profile_get_int(path, PM_SECTION, "MinOnRun", 0) != 0;
    g_saveset = profile_get_int(path, PM_SECTION, "SaveSettings", 0) != 0;

    /* Saved before milestone 22, the sections are [win311]'s: read
       them under that name and write them under the new one. */
    g_own = PM_OWN;
    n = profile_get_int(path, PM_OWN, "Groups", 0);
    if (n < 1 && (n = profile_get_int(path, PM_OLD_OWN, "Groups", 0)) > 0)
        g_own = PM_OLD_OWN;
    if (n < 1) return;                  /* nothing saved: keep the table */
    if (n > MAX_GROUPS) n = MAX_GROUPS;

    for (i = 0; i < n; i++) {
        struct proggroup *g = &loaded[i];

        g->hwnd = 0;
        g->count = 0;
        g->sel = -1;
        pm_group_section(i, sec, (int)sizeof(sec));
        if (!profile_get(path, sec, "Name", "", g->name,
                         (int)sizeof(g->name)) || !g->name[0]) {
            g_own = PM_OWN;
            return;                     /* a group with no name: refuse */
        }

        items = profile_get_int(path, sec, "Items", 0);
        if (items > MAX_ITEMS) items = MAX_ITEMS;
        for (j = 0; j < items; j++) {
            int c = 0, k;

            for (k = 0; "Item"[k]; k++) key[c++] = "Item"[k];
            pm_num(j + 1, key + c);
            if (!profile_get(path, sec, key, "", line, (int)sizeof(line))
                || !line[0]) continue;
            if (!item_parse(line, &g->items[g->count])) {
                kprintf("pm: %s %s is not an item line, skipped\n",
                        sec, key);
                continue;
            }

            /*
             * **THE HANDLE IS REBUILT FROM THE SOURCE**, which is the
             * whole reason the source is what gets written: an HICON is
             * an entry in a table this kernel fills afresh every boot.
             * An item whose file has gone keeps the drawn icon and says
             * so, which `item_set_icon` does rather than this.
             */
            c = 0;
            for (k = 0; "Icon"[k]; k++) key[c++] = "Icon"[k];
            pm_num(j + 1, key + c);
            if (profile_get(path, sec, key, "", line, (int)sizeof(line))
                && line[0]) {
                char f[128];
                int  ix;

                if (icon_parse(line, f, (int)sizeof f, &ix))
                    item_set_icon(&g->items[g->count], f, ix);
                else
                    kprintf("pm: %s %s is not an icon line, skipped\n",
                            sec, key);
            }
            g->count++;
        }
    }

    j = profile_get_int(path, g_own, "Layout", 0);
    offered = j < PM_LAYOUT ? pm_offer(g_groups, GROUP_COUNT, loaded, n, j)
                            : 0;

    /* By hand, for the reason dde_delete_item copies by hand: a group is
       large enough now that an assignment is a call to memcpy. */
    for (i = 0; i < n; i++) {
        uint8_t *d = (uint8_t *)&g_groups[i];
        const uint8_t *f = (const uint8_t *)&loaded[i];
        unsigned z;
        for (z = 0; z < sizeof(g_groups[i]); z++) d[z] = f[z];
    }
    for (i = n; i < MAX_GROUPS; i++) {
        g_groups[i].name[0] = 0;
        g_groups[i].count = 0;
        g_groups[i].hwnd = 0;
        g_groups[i].sel = -1;
    }
    g_group_count = n;

    cur = profile_get_int(path, g_own, "Current", 0);
    g_own = PM_OWN;
    g_current = (cur >= 0 && cur < n) ? cur : 0;
    g_saved_current = cur;
    /* Not saved here: the icons are not resolved yet, and pm_drop_absent
       hides missing programs next, which a save would make permanent. The
       next save writes the item and Layout= together, and until then it
       is offered again at each boot - so one deleted is a save, and
       stays deleted. */
    (void)offered;

    kprintf("pm: %d groups read from %s\n", n, path);
}

/*
 * The check is the FORMAT, on fabricated lines with no disk anywhere
 * near it - which is the only half of this that can be checked from
 * inside a boot at all, the other half being a file on a volume the
 * storage check is the place for.
 *
 * Eight bits, and the one that earns its place is the fourth: a
 * description with a COMMA in it, which is the whole reason the fields
 * are in the order they are.
 */
void pm_format_selftest(void)
{
    struct progitem a, b;
    char line[PM_LINE_MAX];
    int  bits = 0, i;

    /* 1. The ordinary case round-trips. */
    str_copy(a.name, (int)sizeof(a.name), "File Manager");
    str_copy(a.file, (int)sizeof(a.file), "filemgr.exe");
    a.dir[0] = 0;
    a.minimised = 0;
    a.icon = IDI_APP;
    if (item_format(&a, line, (int)sizeof(line))
        && item_parse(line, &b)
        && str_eq(b.name, a.name) && str_eq(b.file, a.file)
        && !b.dir[0] && !b.minimised) bits |= 1;

    /* 2. The line is the one expected, character for character. */
    if (str_eq(line, "filemgr.exe,,0,File Manager")) bits |= 2;

    /* 3. A directory and Run Minimized survive. */
    str_copy(a.dir, (int)sizeof(a.dir), "C:\\MULLION");
    a.minimised = 1;
    if (item_format(&a, line, (int)sizeof(line))
        && str_eq(line, "filemgr.exe,C:\\MULLION,1,File Manager")
        && item_parse(line, &b)
        && str_eq(b.dir, a.dir) && b.minimised) bits |= 4;

    /* 4. **A COMMA IN THE DESCRIPTION**, which is what the field order
          is for: the parser must not stop at it. */
    str_copy(a.name, (int)sizeof(a.name), "Notepad, old");
    if (item_format(&a, line, (int)sizeof(line))
        && item_parse(line, &b) && str_eq(b.name, "Notepad, old")) bits |= 8;

    /* 5. A SHORT LINE IS REFUSED rather than read in part, because a
          partly-read item points somewhere. **What refuses it is the
          empty description and not the separator count**, which is a
          wrong-direction run's finding rather than a reading - see
          `item_parse`, where no input tells the two apart. */
    if (!item_parse("filemgr.exe,,0", &b)
        && !item_parse("filemgr.exe", &b)
        && !item_parse("", &b)) bits |= 16;

    /* 6. And a line with an empty description is not an item. */
    if (!item_parse("filemgr.exe,,0,", &b)) bits |= 32;

    /* 7. A field too long to fit is REFUSED at both ends. */
    for (i = 0; i < (int)sizeof(a.file) - 1; i++) a.file[i] = 'x';
    a.file[i] = 0;
    for (i = 0; i < (int)sizeof(a.dir) - 1; i++) a.dir[i] = 'y';
    a.dir[i] = 0;
    if (!item_format(&a, line, (int)sizeof(line))) bits |= 64;

    /* 8. The section name is the group's number and not its index. */
    {
        char s[32];

        pm_group_section(0, s, (int)sizeof(s));
        if (str_eq(s, "Mullion.Group1")) {
            pm_group_section(9, s, (int)sizeof(s));
            if (str_eq(s, "Mullion.Group10")) bits |= 128;
        }
    }

    /* 9. **THE ICON'S LINE, AGAINST A LITERAL** - because 16.52 found
          that a format checked only by round trip is not checked at
          all: a writer and a reader that are wrong together agree
          perfectly. The built-in case is an index and nothing else. */
    {
        struct progitem c;
        char f[128];
        int  ix;

        str_copy(c.iconfile, (int)sizeof(c.iconfile), "");
        c.iconindex = 1;
        if (icon_format(&c, line, (int)sizeof(line))
            && str_eq(line, "1")
            && icon_parse(line, f, (int)sizeof f, &ix)
            && ix == 1 && !f[0]) bits |= 256;

        str_copy(c.iconfile, (int)sizeof(c.iconfile), "C:\\MULLION\\A.EXE");
        c.iconindex = 12;
        if (icon_format(&c, line, (int)sizeof(line))
            && str_eq(line, "12,C:\\MULLION\\A.EXE")
            && icon_parse(line, f, (int)sizeof f, &ix)
            && ix == 12 && str_eq(f, "C:\\MULLION\\A.EXE")) bits |= 512;
    }

    /* 10. And what is NOT an icon line is refused rather than read as
           index zero, which would silently move every item in a
           damaged file to the first picture. */
    {
        char f[128];
        int  ix;

        if (!icon_parse("", f, (int)sizeof f, &ix)
            && !icon_parse(",C:\\A.EXE", f, (int)sizeof f, &ix)
            && !icon_parse("3;C:\\A.EXE", f, (int)sizeof f, &ix)
            && !icon_parse("99999", f, (int)sizeof f, &ix)) bits |= 1024;
    }

    kprintf("pm: item format selftest %s, %d of 2047\n",
            bits == 2047 ? "OK" : "WRONG", bits);

    pm_offer_selftest();
}

/*
 * The one-time offer, on fabricated groups: a built-in "Main" holding an
 * old item and a layout-1 one, offered to saved groups in five states.
 */
static void pm_offer_selftest(void)
{
    static struct proggroup bi[1], ld[2];
    int bits = 0, k;

    for (k = 0; k < (int)sizeof bi; k++) ((uint8_t *)bi)[k] = 0;
    str_copy(bi[0].name, (int)sizeof bi[0].name, "Main");
    str_copy(bi[0].items[0].name, 64, "Old Tool");
    str_copy(bi[0].items[1].name, 64, "New Tool");
    bi[0].items[1].since = 1;
    bi[0].count = 2;

#define PM_RESET(cnt) do { \
        for (k = 0; k < (int)sizeof ld; k++) ((uint8_t *)ld)[k] = 0; \
        str_copy(ld[0].name, (int)sizeof ld[0].name, "MAIN"); \
        str_copy(ld[1].name, (int)sizeof ld[1].name, "Games"); \
        ld[0].count = (cnt); \
    } while (0)

    /* 1. An install saved before layout 1 is given the new item, at the
          end of its group, and the old one it deleted stays deleted. */
    PM_RESET(1);
    str_copy(ld[0].items[0].name, 64, "Mine");
    if (pm_offer(bi, 1, ld, 2, 0) == 1 && ld[0].count == 2
        && str_eq(ld[0].items[0].name, "Mine")
        && str_eq(ld[0].items[1].name, "New Tool")) bits |= 1;

    /* 2. One saved at layout 1 is offered nothing. */
    PM_RESET(1);
    if (pm_offer(bi, 1, ld, 2, 1) == 0 && ld[0].count == 1) bits |= 2;

    /* 3. A group that has it already, by name, is left alone. */
    PM_RESET(1);
    str_copy(ld[0].items[0].name, 64, "new tool");
    if (pm_offer(bi, 1, ld, 2, 0) == 0 && ld[0].count == 1) bits |= 4;

    /* 4. A group the person deleted is not made again for it. */
    PM_RESET(1);
    str_copy(ld[0].name, (int)sizeof ld[0].name, "Mine");
    if (pm_offer(bi, 1, ld, 2, 0) == 0 && ld[0].count == 1
        && ld[1].count == 0) bits |= 8;

    /* 5. A full group is skipped rather than overrun. */
    PM_RESET(MAX_ITEMS);
    if (pm_offer(bi, 1, ld, 2, 0) == 0 && ld[0].count == MAX_ITEMS)
        bits |= 16;
#undef PM_RESET

    kprintf("pm: offer selftest %s, %d of 31\n", bits == 31 ? "OK" : "WRONG",
            bits);
}

/*
 * **REBUILDING A MENU IS NOT THE SAME AS INSTALLING ONE**, which 16.51
 * got wrong in both of its callers: `build_menu()` RETURNS a bar and
 * both of them discarded it, so a group renamed or created did not
 * appear on the Window menu and the old bar was never given back. One
 * function, because two call sites is where a thing stops being local
 * to the one that had it.
 */
static void pm_rebuild_menu(void)
{
    HMENU old = GetMenu(g_progman);

    if (!g_progman) return;
    SetMenu(g_progman, build_menu());
    if (old) DestroyMenu(old);
}

static HMENU build_menu(void)
{
    HMENU bar  = CreateMenu();
    HMENU file = CreatePopupMenu();
    HMENU opts = CreatePopupMenu();
    HMENU wind = CreatePopupMenu();
    HMENU help = CreatePopupMenu();
    int i;

    /*
     * **FOUR OF THESE STOPPED BEING GREYED HERE IN 16.51.** 16.45 drew
     * the line this file follows: greyed where the menu is BUILT means
     * "this shell cannot do it at all", and greyed in WM_INITMENU means
     * "not just now". New, Move, Copy and Properties were the first
     * kind and are the second now, so they move - and Exit Windows
     * followed when there was somewhere to exit to: off.
     */
    AppendMenu(file, MF_STRING, IDM_NEW,                "&New...");
    AppendMenu(file, MF_STRING, IDM_OPEN,               "&Open\tEnter");
    AppendMenu(file, MF_STRING, IDM_MOVE,               "&Move...\tF7");
    AppendMenu(file, MF_STRING, IDM_COPY,               "&Copy...\tF8");
    AppendMenu(file, MF_STRING, IDM_DELETE,             "&Delete\tDel");
    AppendMenu(file, MF_STRING, IDM_PROPS,
               "&Properties...\tAlt+Enter");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    AppendMenu(file, MF_STRING, IDM_RUN,               "&Run...");
    AppendMenu(file, MF_SEPARATOR, 0, NULL);
    /*
     * **RESTART AND SHUT DOWN WHERE 3.x HAD EXIT WINDOWS**, decided by
     * the person whose project this is in December 2026, knowing it is
     * not 1993: a way off and a way round, each the one thing it says.
     * Each asks once - one click from Run, on a touchpad, is too near
     * to switch a machine off unasked - and then every program is
     * asked, so unsaved work is still offered its prompt. Closing
     * Program Manager keeps 3.x's Exit dialog. The letters are the two
     * the File menu leaves free.
     */
    AppendMenu(file, MF_STRING, IDM_RESTART,            "Res&tart");
    AppendMenu(file, MF_STRING, IDM_SHUTDOWN,           "Sh&ut Down");

    /*
     * **AUTO ARRANGE IS TICKED AND GREYED, AND THAT IS THE EXACT
     * STATEMENT.** A group's items are laid out from its client width
     * every time it paints - `item_at` and the painter share one
     * arithmetic and there are no per-item positions to keep - so they
     * re-flow on every resize whether anybody asks or not. The setting
     * is therefore permanently on, and a menu that offered to turn it
     * off would be offering something this shell cannot do.
     *
     * Greyed alone would say it cannot be done; ticked alone would say
     * it can be turned off. Both together say what is true.
     */
    AppendMenu(opts, MF_STRING | MF_GRAYED | MF_CHECKED, IDM_AUTOARR,
               "&Auto Arrange");
    AppendMenu(opts, MF_STRING, IDM_MINUSE,  "&Minimize on Use");
    /*
     * **AND SAVE SETTINGS IS NO LONGER GREYED**, which is what 16.52
     * is. The caption is still PROGMAN.EXE's own, "on Exit" and all,
     * and the deviation behind those two words is written out at
     * `pm_save`: it writes through on change rather than at exit.
     */
    AppendMenu(opts, MF_STRING, IDM_SAVESET, "&Save Settings on Exit");

    AppendMenu(wind, MF_STRING, IDM_CASCADE, "&Cascade\tShift+F5");
    AppendMenu(wind, MF_STRING, IDM_TILE,    "&Tile\tShift+F4");
    AppendMenu(wind, MF_STRING, IDM_ARRANGE, "&Arrange Icons");
    AppendMenu(wind, MF_SEPARATOR, 0, NULL);
    for (i = 0; i < GROUP_COUNT; i++)
        AppendMenu(wind, MF_STRING, IDM_WINDOW0 + i, g_groups[i].name);

    AppendMenu(help, MF_STRING, IDM_HELPIDX,  "&Contents");
    AppendMenu(help, MF_STRING, IDM_HELPSRCH, "&Search for Help on...");
    AppendMenu(help, MF_SEPARATOR, 0, NULL);
    AppendMenu(help, MF_STRING, IDM_HELPUSE,  "&How to Use Help");
    /*
     * **THE TUTORIAL IS A MENU ITEM AND WAS NEVER A PROGRAM ITEM**,
     * which is why WINTUTOR.EXE had no way to be started from this shell
     * although it has resolved every entry point it imports since 16.22.
     * 3.11's Main group held File Manager, Control Panel, Print Manager,
     * ClipBook Viewer, MS-DOS Prompt, Windows Setup, PIF Editor and
     * Read Me - SETUP.INF's own [group3] - and Windows Tutorial sat here, between How to Use Help and
     * the separator. Putting it in a group would have been the easy
     * thing and the unfaithful one.
     */
    /* Only where the tutorial is: WINTUTOR.EXE is Microsoft's, so a
       public image has none - see pm_drop_absent. */
    if (winexec_exists("wintutor.exe"))
        AppendMenu(help, MF_STRING, IDM_TUTOR, "&Tutorial");
    AppendMenu(help, MF_SEPARATOR, 0, NULL);
    AppendMenu(help, MF_STRING, IDM_ABOUT, "&About Program Manager...");

    AppendMenu(bar, MF_POPUP, (UINT)file, "&File");
    AppendMenu(bar, MF_POPUP, (UINT)opts, "&Options");
    AppendMenu(bar, MF_POPUP, (UINT)wind, "&Window");
    AppendMenu(bar, MF_POPUP, (UINT)help, "&Help");
    return bar;
}

void progman_init(void)
{
    /*
     * Where the groups are cascaded, which is ours rather than measured:
     * 3.x left a group wherever its user last dragged it, and there is
     * no capture of these on hand.
     *
     * **ACCESSORIES IS TALL ENOUGH FOR ITS OWN ITEMS**, which is a rule
     * rather than a taste. Its client area is 332 wide, so the 75 px
     * grid gives four columns; twelve items are three rows, and three
     * rows want 2 + 3 * 72 of client plus the 27 the caption and the
     * frame take. At 180 the last four items were inside the window and
     * under its bottom edge - so they painted nowhere and `item_at`
     * could never be given a point that named one. An item that cannot
     * be clicked is an item that does not work, and a group window that
     * is smaller than its own contents said nothing about it. Groups
     * scroll now (group_scroll_update), so a smaller window would be
     * usable; this size is kept because it is the one that shows them.
     */
    WNDCLASS wc;
    int i;

    wc.style         = 0;
    wc.lpfnWndProc   = progman_proc;
    wc.cbClsExtra    = 0;
    wc.cbWndExtra    = 0;
    wc.hInstance     = 0;
    wc.hIcon         = 0;
    wc.hCursor       = 0;
    /* Measured: Program Manager's workspace is white, the same as a
       group's client area, not the button face behind it. */
    wc.hbrBackground = (HBRUSH)GetStockObject(WHITE_BRUSH);
    wc.lpszMenuName  = NULL;
    /*
     * **"Progman", 3.1's OWN FRAME CLASS**, which a Setup program may
     * look Program Manager up by - MSSETUP.DLL's FindWindow does - where
     * PMApplication was a name of this project's.
     */
    wc.lpszClassName = "Progman";
    if (!RegisterClass(&wc)) return;

    /* The group class asks for double clicks, because a click selects an
       item and a double click starts it, and for one word of extra data
       to remember which group the window is showing. */
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = group_proc;
    wc.cbWndExtra    = 2;
    wc.lpszClassName = "PMGroup";
    if (!RegisterClass(&wc)) return;

    g_progman = CreateWindow("Progman", "Program Manager",
                             WS_OVERLAPPEDWINDOW | WS_VISIBLE
                             | WS_VSCROLL | WS_HSCROLL,
                             40, 40, 560, 400, 0, build_menu(), 0, NULL);
    if (!g_progman) return;

    /*
     * **THE READ COMES BEFORE THE WINDOWS, BECAUSE WHAT IT DECIDES IS
     * HOW MANY THERE ARE** - and after the frame, because `build_menu`
     * lists the groups and the frame has to exist to carry the menu.
     */
    pm_load();
    pm_drop_absent();
    pm_own_icons();
    pm_rebuild_menu();

    for (i = 0; i < GROUP_COUNT; i++) open_group(i);

    /* Games starts minimised, so that a group icon is on screen from the
       first frame rather than only after someone clicks a minimise box. */
    if (g_groups[2].hwnd) {
        ShowWindow(g_groups[2].hwnd, SW_MINIMIZE);
        arrange_icons();
    }

    if (g_groups[0].hwnd) {
        BringWindowToTop(g_groups[0].hwnd);
        SetActiveWindow(g_groups[0].hwnd);
    }
}
