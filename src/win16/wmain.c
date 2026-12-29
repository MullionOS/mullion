/*
 * wmain.c - the Control Panel applets, written here. Milestone 17.6.
 *
 * A `.CPL` is a Win16 DLL that exports `CPlApplet` by name, and this is
 * one - built by Open Watcom's own linker with `system windows_dll`,
 * which is the first DLL in this project to carry the vendor runtime
 * and therefore the first that can have a dialog in it. 16.24's
 * `apidll.dll` has no runtime at all.
 *
 * ----------------------------------------------------------------------
 * WHICH APPLETS, AND WHY THESE THREE
 * ----------------------------------------------------------------------
 * The real MAIN.CPL holds nine, named in its own string table at ids 48
 * to 56: Color, Printers, Fonts, International, Ports, Keyboard, Mouse,
 * Date/Time and Desktop. **Measuring which of the nine have anything
 * behind them in this kernel is what sized this milestone**, and the
 * answer is not a matter of effort:
 *
 *   International  `[intl]`, and THREE applications written here read
 *                  it - File Manager's dates, the Clock's time and the
 *                  Calculator's decimal point. Nothing could edit it.
 *   Date/Time      the CMOS clock, which `rtc.c` has read since 12.4
 *                  and could not write until now.
 *   Mouse          the double-click time and the button swap, which
 *                  `SystemParametersInfo` has answered since 16.48.
 *
 *   Color          the palette, and "Fidelity: measured" settles it 1:1
 *                  against a capture of the DEFAULT scheme. A Color
 *                  applet is reachable - `SetSysColors` is answered -
 *                  but every chrome metric in `wm.c` reads a measured
 *                  constant rather than a colour table, so this would
 *                  be threading one through the whole of the chrome.
 *                  Named and deferred rather than attempted, because
 *                  getting it wrong drifts away from the one thing this
 *                  project is for.
 *   Printers       printing is a non-goal.
 *   Fonts          there is one font, drawn here, and it is the chrome.
 *   Ports          `comm.c` and `uart.c` are real and `[ports]` is the
 *                  era's place for this, so this one is a GAP rather
 *                  than a refusal - it wants `SetCommState` over a
 *                  settings dialog and nothing more.
 *   Keyboard       the repeat rate is a command to the 8042 and `ps2.c`
 *                  does not send one. Also a gap.
 *   Desktop        41 controls, of which the wallpaper, the pattern,
 *                  the screen saver and the cursor blink have nothing
 *                  behind them. The icon spacing and the border width
 *                  do, through SPI, which is two controls out of
 *                  forty-one - so it is deferred as mostly empty.
 *
 * ----------------------------------------------------------------------
 * WHAT THE WIN.INI ON OUR OWN DISK TURNED OUT NOT TO SAY
 * ----------------------------------------------------------------------
 * `mkdisk.sh` writes four `[Intl]` keys - sLanguage, iCountry, sTime
 * and sShortDate - and the applications written here read EIGHT.
 * sDecimal, iTime, iTLZero, s1159 and s2359 are not there, so the
 * Calculator, the Clock and File Manager have been falling back to
 * defaults compiled into them.
 *
 * That is 16.48's finding inverted. There the border width was already
 * in our own WIN.INI and the question was whether to read it; here the
 * keys are read and were never written, and nothing could have put
 * them there because there was no Control Panel. All eight are
 * editable below and `mkdisk.sh` now writes all eight.
 */
#include <windows.h>
#include <dos.h>
#include <stdlib.h>
#include <string.h>

/* ---- how an applet is asked, which is CPL.H's own numbering ------- */

#define CPL_INIT        1
#define CPL_GETCOUNT    2
#define CPL_INQUIRE     3
#define CPL_SELECT      4
#define CPL_DBLCLK      5
#define CPL_STOP        6
#define CPL_EXIT        7
#define CPL_NEWINQUIRE  8

typedef struct {
    int  idIcon;
    int  idName;
    int  idInfo;
    LONG lData;
} CPLINFO;

/* ---- our own resource ids ---------------------------------------- */

#define ICO_INTL        10
#define ICO_TIME        11
#define ICO_MOUSE       12

#define STR_INTL_NAME   100
#define STR_INTL_INFO   101
#define STR_TIME_NAME   102
#define STR_TIME_INFO   103
#define STR_MOUSE_NAME  104
#define STR_MOUSE_INFO  105

#define DLG_INTL        200
#define DLG_TIME        201
#define DLG_MOUSE       202

/* International's controls. The real one's ids are its own and its
   dialog is a different shape - see the deviation recorded at
   `intl_proc` - so these are ours. */
#define ID_SHORTDATE    300
#define ID_TIMESEP      301
#define ID_12HOUR       302
#define ID_24HOUR       303
#define ID_TLZERO       304
#define ID_AM           305
#define ID_PM           306
#define ID_DECIMAL      307
#define ID_SAMPLEDATE   308
#define ID_SAMPLETIME   309
#define ID_SAMPLENUM    310

/* Date & Time. **THESE ARE THE REAL ONE'S**, measured out of MAIN.CPL's
   own DIALOG: three edits and a spin for the date at 704, 705, 706 and
   711, three and a spin for the time at 701, 702, 703 and 712, the two
   group boxes at 714 and 715, and OK, Cancel and Help at 1, 2 and 119. */
#define ID_MONTH        704
#define ID_DAY          705
#define ID_YEAR         706
#define ID_HOUR         701
#define ID_MINUTE       702
#define ID_SECOND       703

/* Mouse. The real one's again: the two scroll bars at 531 and 532, the
   TEST box at 529, Swap at 500 and Trails at 509. */
#define ID_DBLSPEED     531
#define ID_TRACKSPEED   532
#define ID_TESTBOX      529
#define ID_SWAP         500
#define ID_TRAILS       509

#define IDHELP          119

/* Updates, 24.5 - ours; there was no 1993 updater to measure. */
#define ICO_UPDATE      13
#define STR_UPD_NAME    106
#define STR_UPD_INFO    107
#define DLG_UPDATE      203
#define ID_U_VERSION    800
#define ID_U_STATUS     801
#define ID_U_AUTO       802
#define ID_U_NOTIFY     803
#define ID_U_OFF        804
#define ID_U_INTERVAL   805
#define ID_U_NOW        806
#define ID_U_RELEASE    807
#define ID_U_TEST       808
#define ID_U_DEV        809
#define ICO_PASSWD      14
#define STR_PW_NAME     108
#define STR_PW_INFO     109
#define DLG_PASSWD      204
#define ID_P_STATUS     820
#define ID_P_OLD        821
#define ID_P_NEW        822
#define ID_P_CONFIRM    823
#define ID_P_CHANGE     824
#define ID_P_DELETE     825

/* Power, milestone 40: POWER.DRV's own applet, 3.1's for an APM laptop,
   at its ids - its two templates POWERDLG1 and POWERDLG2 measured, the
   second for a machine with no battery. */
#define ICO_POWER       15
#define ICO_PWR_AC      16
#define ICO_PWR_BAT     17
#define STR_PWR_NAME    110
#define STR_PWR_INFO    111
#define DLG_POWER       205
#define DLG_POWER2      206
#define ID_W_HELP       101
#define ID_W_GROUP      102
#define ID_W_MODE       103
#define ID_W_OPTGROUP   104
#define ID_W_OPTICON    106
#define ID_W_OPTIONS    107
#define ID_W_BATGROUP   108
#define ID_W_SRCICON    109
#define ID_W_STATUS     110
#define ID_W_LEVEL      111
#define ID_W_GAUGE      112
#define ID_W_CRIT       113
#define ID_W_LOW        114
#define ID_W_HIGH       115

/* Network, December 2026: WfW's own Network applet, the "Microsoft
   Windows Network" dialog in WFWSETUP.DLL, at its ids - Computer Name
   4200, Workgroup 4201, Comment 4202, the logon name 4253. */
#define ICO_NETCFG      18
#define STR_NET_NAME    112
#define STR_NET_INFO    113
#define DLG_NETCFG      207
#define ID_N_NAME       4200
#define ID_N_GROUP      4201
#define ID_N_COMMENT    4202
#define ID_N_STATUS     4251
#define ID_N_LOGOFF     4250
#define ID_N_USER       4253

/* UPDATE, the kernel's own module for this applet (spec/update.spec). */
WORD FAR PASCAL UpdateGetInfo(LPSTR buf, WORD which, WORD max);
void FAR PASCAL UpdateReload(void);
BOOL FAR PASCAL UpdateCheckNow(void);
WORD FAR PASCAL UpdateProgress(void);

/* NETCFG, the kernel's own module for the Network applet (netcfg.spec). */
WORD FAR PASCAL NetCfgGet(LPSTR buf, WORD which, WORD max);
WORD FAR PASCAL NetCfgSet(LPSTR name, LPSTR group, LPSTR comment, LPSTR user);

/* PWLIST, the kernel's own module for the Passwords applet (pwlist.spec). */
WORD FAR PASCAL PwlGetState(void);
WORD FAR PASCAL PwlCount(void);
WORD FAR PASCAL PwlChange(LPSTR old_password, LPSTR new_password);
WORD FAR PASCAL PwlCreate(LPSTR password);
BOOL FAR PASCAL PwlDelete(void);

/*
 * `SystemParametersInfo`, `SPI_SETDOUBLECLICKTIME`,
 * `SPI_SETMOUSEBUTTONSWAP` and `SPIF_UPDATEINIFILE` are all in the
 * vendor's own `win16.h`, which is where this applet gets them -
 * declaring them here produced four errors and a macro redefinition,
 * which is the right way for that mistake to fail. 16.48 generated
 * this kernel's end of the same interface from the same header.
 */

static HINSTANCE g_inst;

/* ---- a few helpers ----------------------------------------------- */

static void get_int(HWND dlg, int id, char *out, int max, const char *def)
{
    out[0] = 0;
    GetDlgItemText(dlg, id, out, max);
    if (!out[0]) lstrcpy(out, (LPSTR)def);
}

static int num_of(HWND dlg, int id)
{
    static char buf[12];       /* static: a library's SS is not its DS */

    buf[0] = 0;
    GetDlgItemText(dlg, id, buf, sizeof(buf));
    return atoi(buf);
}

/*
 * `w` is the minimum number of digits, zero-filled. Every field in the
 * Date & Time dialog but the year wants two of them: a clock reading
 * `11 : 3 : 30` is not a clock, and neither is a date of `10 / 3`. The
 * kernel's own `wvsprintf` has parsed a width and a zero flag since
 * 16.23, so this is the format string rather than arithmetic here.
 */
static void set_num(HWND dlg, int id, int v, int w)
{
    static char buf[12];

    wsprintf(buf, w > 1 ? "%02d" : "%d", v);
    SetDlgItemText(dlg, id, buf);
}

/* ---------------------------------------------------------------------
 * International
 * ------------------------------------------------------------------ */

/*
 * **THE REAL ONE IS ONE DIALOG AND FOUR SUB-DIALOGS AND THIS IS ONE**,
 * which is the deviation in this file and is recorded rather than
 * quietly made. MAIN.CPL's International has 34 controls and four
 * Change buttons onto "Date Format", "Time Format", "Number Format"
 * and "Currency Format", because between them they edit some forty
 * `[intl]` keys. Eight of those keys have a reader here, and four
 * sub-dialogs over eight keys would be a shape copied without its
 * reason.
 *
 * What IS kept from the real one is the thing that makes it usable: a
 * SAMPLE beside each group, redrawn as the fields change. Its statics
 * 209, 210, 214 and 218 show "3/5/90", "Sunday, 5 March, 1990",
 * "9:30:01" and "1,234.4444", and a format string is unreadable
 * without one.
 */
static void intl_samples(HWND dlg)
{
    /*
     * **THE SAMPLES ARE BUILT WITHOUT READING `wsprintf`'s RETURN**,
     * which is the second thing tried here and the one that worked.
     *
     * The first version accumulated `n += wsprintf(buf + n, ...)` and
     * produced a blank date sample and one time where there should be
     * two - while the number sample, which is ONE call whose return
     * nobody reads, came out perfectly. That is a picture right in one
     * place and empty in another, which is the failure shape this
     * project keeps meeting.
     *
     * **AND THE FIRST HYPOTHESIS WAS WRONG, WHICH IS WORTH THE LINE.**
     * A `.CPL` is a SINGLEDATA library and 16.24 measured that a
     * library has no stack of its own - SS names the CALLER's stack
     * where DS names the library's DGROUP, so unlike every application
     * written here the two are different segments, and a far pointer
     * built from an auto is one the compiler has to choose a segment
     * for. Making all six buffers `static` put them in DS and changed
     * NOTHING: the same blank date and the same single time, to the
     * pixel. So the segments were never the question.
     *
     * What is left is the return value, and `apitest.exe` asks that
     * where it can be asked cleanly - in an APPLICATION, where SS and
     * DS are one segment and the library question cannot arise.
     */
    static char fmt[24], sep[8], am[12], pm[12], dec[4], buf[80];
    int h12, lead;

    get_int(dlg, ID_SHORTDATE, fmt, sizeof(fmt), "MM/dd/yy");
    get_int(dlg, ID_TIMESEP, sep, sizeof(sep), ":");
    get_int(dlg, ID_AM, am, sizeof(am), "AM");
    get_int(dlg, ID_PM, pm, sizeof(pm), "PM");
    get_int(dlg, ID_DECIMAL, dec, sizeof(dec), ".");

    h12  = IsDlgButtonChecked(dlg, ID_12HOUR);
    lead = IsDlgButtonChecked(dlg, ID_TLZERO);

    /*
     * The date sample is formatted the way File Manager formats a
     * listing - the ORDER, the separator and the width of the year out
     * of the format string - because a sample that used different code
     * from the thing it previews is a sample that can agree while the
     * listing is wrong. 16.46 measured that rule into filemgr.c; this
     * is the same walk over the same string.
     */
    {
        int i = 0, n = 0;
        static const int val[3] = { 3, 5, 1990 };   /* 5 March 1990 */

        while (fmt[i] && n < 60) {
            char c = fmt[i];

            if (c == 'd' || c == 'M' || c == 'y') {
                int run = 0, v;

                while (fmt[i + run] == c) run++;
                v = (c == 'd') ? val[1] : (c == 'M') ? val[0] : val[2];
                if (c == 'y' && run <= 2) v %= 100;
                /* Two digits of our own rather than a `%02d` whose
                   length has to come back: the walk already knows how
                   wide the field is. */
                if (run >= 2 || c == 'y') {
                    buf[n++] = (char)('0' + (v / 10) % 10);
                    buf[n++] = (char)('0' + v % 10);
                } else {
                    if (v >= 10) buf[n++] = (char)('0' + (v / 10) % 10);
                    buf[n++] = (char)('0' + v % 10);
                }
                i += run;
            } else {
                buf[n++] = c;
                i++;
            }
        }
        buf[n] = 0;
        SetDlgItemText(dlg, ID_SAMPLEDATE, buf);
    }

    /*
     * **TWO TIMES, A MORNING ONE AND AN EVENING ONE**, because a single
     * sample previews only one of the two strings the dialog edits -
     * and an AM string nobody can see is a field whose effect is
     * invisible until the Clock is next looked at. The real one has two
     * DATE samples for the same reason.
     */
    /* ONE call, so there is no length to carry between two. */
    if (h12)
        wsprintf(buf, lead ? "%02d%s30%s01 %s   %02d%s30%s01 %s"
                           : "%d%s30%s01 %s   %d%s30%s01 %s",
                 9, (LPSTR)sep, (LPSTR)sep, (LPSTR)am,
                 9, (LPSTR)sep, (LPSTR)sep, (LPSTR)pm);
    else
        wsprintf(buf, lead ? "%02d%s30%s01   %02d%s30%s01"
                           : "%d%s30%s01   %d%s30%s01",
                 9, (LPSTR)sep, (LPSTR)sep, 21, (LPSTR)sep, (LPSTR)sep);
    SetDlgItemText(dlg, ID_SAMPLETIME, buf);

    wsprintf(buf, "1234%s4444", (LPSTR)dec);
    SetDlgItemText(dlg, ID_SAMPLENUM, buf);
}

static void intl_load(HWND dlg)
{
    static char buf[24];

    GetProfileString("intl", "sShortDate", "MM/dd/yy", buf, sizeof(buf));
    SetDlgItemText(dlg, ID_SHORTDATE, buf);
    GetProfileString("intl", "sTime", ":", buf, sizeof(buf));
    SetDlgItemText(dlg, ID_TIMESEP, buf);
    GetProfileString("intl", "s1159", "AM", buf, sizeof(buf));
    SetDlgItemText(dlg, ID_AM, buf);
    GetProfileString("intl", "s2359", "PM", buf, sizeof(buf));
    SetDlgItemText(dlg, ID_PM, buf);
    GetProfileString("intl", "sDecimal", ".", buf, sizeof(buf));
    SetDlgItemText(dlg, ID_DECIMAL, buf);

    /*
     * `iTime` is 0 for twelve-hour and 1 for twenty-four, which is the
     * key's own sense and is the opposite way round from how it reads:
     * clock.c has `h12 = intl_int("iTime", 0) == 0`, so this has to
     * agree with that file rather than with intuition.
     */
    CheckRadioButton(dlg, ID_12HOUR, ID_24HOUR,
                     GetProfileInt("intl", "iTime", 0) ? ID_24HOUR
                                                       : ID_12HOUR);
    CheckDlgButton(dlg, ID_TLZERO, GetProfileInt("intl", "iTLZero", 0));
    intl_samples(dlg);
}

static void intl_save(HWND dlg)
{
    static char buf[24];

    get_int(dlg, ID_SHORTDATE, buf, sizeof(buf), "MM/dd/yy");
    WriteProfileString("intl", "sShortDate", buf);
    get_int(dlg, ID_TIMESEP, buf, sizeof(buf), ":");
    WriteProfileString("intl", "sTime", buf);
    get_int(dlg, ID_AM, buf, sizeof(buf), "AM");
    WriteProfileString("intl", "s1159", buf);
    get_int(dlg, ID_PM, buf, sizeof(buf), "PM");
    WriteProfileString("intl", "s2359", buf);
    get_int(dlg, ID_DECIMAL, buf, sizeof(buf), ".");
    WriteProfileString("intl", "sDecimal", buf);

    wsprintf(buf, "%d", IsDlgButtonChecked(dlg, ID_24HOUR) ? 1 : 0);
    WriteProfileString("intl", "iTime", buf);
    wsprintf(buf, "%d", IsDlgButtonChecked(dlg, ID_TLZERO) ? 1 : 0);
    WriteProfileString("intl", "iTLZero", buf);

    /*
     * **AND THE PROGRAMS THAT READ THESE ARE ALREADY RUNNING, WHICH IS
     * A NAMED GAP RATHER THAN A SILENCE.** 3.x broadcast
     * WM_WININICHANGE with the section name in the lParam, and that is
     * how the Clock would pick up a new time separator without being
     * restarted. This kernel has no broadcast - `HWND_BROADCAST`
     * appears nowhere in it - so a change takes effect at the reader's
     * next read, which for the Clock is its next WM_TIMER and for File
     * Manager its next listing, and for the Calculator is its next
     * start.
     *
     * It is left undone rather than approximated because a broadcast is
     * a piece of USER rather than a line here, and because what would
     * justify it is a measurement nobody has taken: which of the
     * twenty-four handle the message. That is a question about window
     * procedures, which neither `neimports.py` nor `dlgscan.py` can
     * see - the ninth such thing - so it wants an instrument rather
     * than a guess.
     */
}

BOOL FAR PASCAL _export intl_proc(HWND dlg, WORD msg, WORD wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        intl_load(dlg);
        return TRUE;

    case WM_COMMAND:
        switch (wp) {
        case IDOK:
            intl_save(dlg);
            EndDialog(dlg, 1);
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, 0);
            return TRUE;
        case IDHELP:
            WinHelp(dlg, "CONTROL.HLP", HELP_INDEX, 0L);
            return TRUE;
        default:
            /* Any field or button may change a sample, and working out
               which cannot is a claim about callers - the shape this
               project has had to correct six times. */
            intl_samples(dlg);
            return TRUE;
        }

    default:
        return FALSE;
    }
}

/* ---------------------------------------------------------------------
 * Date & Time
 * ------------------------------------------------------------------ */

/*
 * The one applet here whose dialog is the real one's, control for
 * control: 141 by 66 dialog units, two group boxes, three edit fields
 * each with the separator between them as a static, a spin arrow
 * beside each group, and OK, Cancel and Help down the right.
 *
 * **THE SPIN ARROWS ARE A CLASS MAIN.CPL REGISTERS ITSELF** - its
 * template names `cpArrow`, which is not a predefined control and is
 * not one of 16.16's three. So they are two push buttons here, spelled
 * as the up and down arrows the font has, and that deviation is named
 * where it is made: reproducing the control would mean drawing artwork
 * for a shape no capture on hand shows.
 */
/*
 * **THE FOUR SERVICES ARE ISSUED HERE RATHER THAN THROUGH THE VENDOR'S
 * RUNTIME, AND THAT IS A DEVIATION WITH A REASON.** Everywhere else in
 * this directory the point of the Win16 form is that Open Watcom
 * chooses what gets asked for - see clock.lnk. But `_dos_getdate` on a
 * Windows target filled its structure with values that are not a date:
 * `0 / 39 / 144` against a clock reading 2026-10-13, and the same
 * through `_dos_gettime`. Rather than reverse-engineer what the
 * runtime does there, the applet issues the service the REAL MAIN.CPL
 * issues - INT 21h 2Ah, 2Bh, 2Ch and 2Dh - which is the era's own way
 * to read and set a clock and is what `dosint.c` answers.
 *
 * `#pragma aux` keeps the register convention Watcom's rather than this
 * file's, which is the same reason `apitest.c` uses it for the
 * directory search.
 */
/*
 * **ONE WORD PER CALL, WHICH IS THE SECOND SHAPE THIS TOOK.** The first
 * returned DX:AX from one `int 0x21` - the natural thing, since the
 * service fills both - and the day came back holding the MINUTE: the
 * high half did not survive to the second call, so the date's DX was
 * read as the time's CX. Four calls instead, each answering in AX
 * alone, and nothing has to be held across anything.
 *
 * The cost is that the date's two halves come from two readings of the
 * clock, which could in principle straddle a midnight. Nothing here is
 * worse for that: the fields are independent and a person correcting
 * them sees what they type.
 */
unsigned short dos_date_year(void);
#pragma aux dos_date_year =     \
    "mov ah, 0x2A"              \
    "int 0x21"                  \
    "mov ax, cx"                \
    value [ax] modify [ax bx cx dx];

unsigned short dos_date_md(void);       /* month:day */
#pragma aux dos_date_md =       \
    "mov ah, 0x2A"              \
    "int 0x21"                  \
    "mov ax, dx"                \
    value [ax] modify [ax bx cx dx];

unsigned short dos_time_hm(void);       /* hour:minute */
#pragma aux dos_time_hm =       \
    "mov ah, 0x2C"              \
    "int 0x21"                  \
    "mov ax, cx"                \
    value [ax] modify [ax bx cx dx];

unsigned short dos_time_sh(void);       /* second:hundredths */
#pragma aux dos_time_sh =       \
    "mov ah, 0x2C"              \
    "int 0x21"                  \
    "mov ax, dx"                \
    value [ax] modify [ax bx cx dx];

/* AL is 0 on success and 0xFF when the value is not a date, which is
   how these two report - not through the carry flag, which is why
   `dosint.c` clears it either way. */
unsigned short dos_setdate(unsigned short year, unsigned short monthday);
#pragma aux dos_setdate =       \
    "mov ah, 0x2B"              \
    "int 0x21"                  \
    "xor ah, ah"                \
    parm [cx] [dx] value [ax];

unsigned short dos_settime(unsigned short hourmin, unsigned short sechund);
#pragma aux dos_settime =       \
    "mov ah, 0x2D"              \
    "int 0x21"                  \
    "xor ah, ah"                \
    parm [cx] [dx] value [ax];

static void time_load(HWND dlg)
{
    unsigned short md = dos_date_md();
    unsigned short hm = dos_time_hm();

    set_num(dlg, ID_MONTH, (md >> 8) & 0xFF, 2);
    set_num(dlg, ID_DAY, md & 0xFF, 2);
    set_num(dlg, ID_YEAR, (int)dos_date_year(), 1);
    set_num(dlg, ID_HOUR, (hm >> 8) & 0xFF, 2);
    set_num(dlg, ID_MINUTE, hm & 0xFF, 2);
    set_num(dlg, ID_SECOND, (dos_time_sh() >> 8) & 0xFF, 2);
}

static int time_save(HWND dlg)
{
    unsigned short year = (unsigned short)num_of(dlg, ID_YEAR);
    unsigned short monthday = (unsigned short)
        ((num_of(dlg, ID_MONTH) << 8) | (num_of(dlg, ID_DAY) & 0xFF));
    unsigned short hourmin = (unsigned short)
        ((num_of(dlg, ID_HOUR) << 8) | (num_of(dlg, ID_MINUTE) & 0xFF));
    unsigned short sechund = (unsigned short)
        (num_of(dlg, ID_SECOND) << 8);

    /*
     * **THE REFUSAL IS THE KERNEL'S AND IS NOT DUPLICATED HERE.**
     * `rtc_set` refuses a date that is not one, because a clock holding
     * month 13 goes on counting; so this reports what the service said
     * rather than deciding for itself whether February has thirty days.
     * One rule, in one place - which is the same argument that put the
     * date FORMAT walk in one function above.
     */
    if (dos_setdate(year, monthday) != 0 ||
        dos_settime(hourmin, sechund) != 0) {
        MessageBox(dlg, "No such date or time exists.",
                   "Date & Time", MB_OK);
        return 0;
    }
    return 1;
}

static void spin(HWND dlg, int id, int by, int lo, int hi)
{
    int v = num_of(dlg, id) + by;

    if (v < lo) v = hi;
    if (v > hi) v = lo;
    set_num(dlg, id, v, 2);
}

BOOL FAR PASCAL _export time_proc(HWND dlg, WORD msg, WORD wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        time_load(dlg);
        return TRUE;

    case WM_COMMAND:
        switch (wp) {
        case IDOK:
            if (time_save(dlg)) EndDialog(dlg, 1);
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, 0);
            return TRUE;
        case IDHELP:
            WinHelp(dlg, "CONTROL.HLP", HELP_INDEX, 0L);
            return TRUE;
        case 711:
            spin(dlg, ID_DAY, 1, 1, 31);
            return TRUE;
        case 712:
            spin(dlg, ID_MINUTE, 1, 0, 59);
            return TRUE;
        }
        return FALSE;

    default:
        return FALSE;
    }
}

/* ---------------------------------------------------------------------
 * Mouse
 * ------------------------------------------------------------------ */

/*
 * The real one's layout: a Mouse Tracking Speed group with a scroll
 * bar, a Double Click Speed group with another and a TEST box under
 * it, and Swap Left/Right Buttons and Mouse Trails as check boxes down
 * the right.
 *
 * **TRACKING SPEED AND TRAILS ARE GREYED IN THE RESOURCE**, which is
 * 16.45's split used for the first time by an applet: a control greyed
 * where the dialog is BUILT says "this system cannot do it at all",
 * and a control greyed in WM_INITDIALOG says "not just now". There is
 * no pointer acceleration here and no trail, so both are the first
 * kind. The two that work are the two `SystemParametersInfo` answers.
 *
 * **THE TEST BOX IS WHAT MAKES A DOUBLE-CLICK SPEED MEANINGFUL AT
 * ALL** - a number in milliseconds tells nobody anything - and how it
 * works was measured rather than guessed. The real one's static 529 has
 * style `0x50000007`, which is SS_BLACKFRAME: a box OUTLINE, with the
 * word TEST as a separate label inside it. It is not a control that
 * notifies anybody. A STATIC returns HTTRANSPARENT, so the click goes
 * to the DIALOG, and the dialog hit-tests its own rectangle.
 *
 * That is also what killed the obvious route: `SS_NOTIFY` would be the
 * modern answer, and **not one of the 775 STATIC controls in the
 * shipped desktop and its five .CPL files sets it.** What the mechanism
 * did need was `CS_DBLCLKS` on the `#32770` class, which Windows had
 * and this kernel did not - see dialog.c.
 *
 * The box is DRAWN BY THE DIALOG here rather than being two statics,
 * which is the deviation in this applet and is named where it is made:
 * it inverts when it registers a double click, and recolouring a static
 * needs WM_CTLCOLOR, which this kernel does not send.
 */
#define TEST_X  62
#define TEST_Y  128
#define TEST_W  72
#define TEST_H  32
#define DBL_MIN  200
#define DBL_MAX  900

static int g_test;

/*
 * The box, and the word in it. Black-framed when nothing has happened
 * and navy with white text when a double click was registered, which is
 * how 3.x showed one - and it is a TOGGLE rather than a flash, because
 * a flash on a 100 Hz timer is a thing nobody can see and the point is
 * to be able to tell whether the click counted.
 */
static void test_paint(HWND dlg)
{
    HDC dc = GetDC(dlg);
    RECT r;
    HBRUSH br;

    if (!dc) return;

    r.left = TEST_X; r.top = TEST_Y;
    r.right = TEST_X + TEST_W; r.bottom = TEST_Y + TEST_H;

    br = CreateSolidBrush(g_test ? RGB(0, 0, 128)
                                 : GetSysColor(COLOR_WINDOW));
    FillRect(dc, &r, br);
    DeleteObject(br);
    FrameRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, g_test ? RGB(255, 255, 255)
                            : GetSysColor(COLOR_WINDOWTEXT));
    DrawText(dc, "TEST", -1, &r,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    ReleaseDC(dlg, dc);
}

static void mouse_load(HWND dlg)
{
    int t = GetDoubleClickTime();

    if (t < DBL_MIN) t = DBL_MIN;
    if (t > DBL_MAX) t = DBL_MAX;

    SetScrollRange(GetDlgItem(dlg, ID_DBLSPEED), SB_CTL,
                   DBL_MIN, DBL_MAX, FALSE);
    /* Fast is to the RIGHT, and a long interval is SLOW - so the bar
       runs the other way from the number it carries. */
    SetScrollPos(GetDlgItem(dlg, ID_DBLSPEED), SB_CTL,
                 DBL_MAX - (t - DBL_MIN), TRUE);

    CheckDlgButton(dlg, ID_SWAP,
                   GetProfileInt("windows", "SwapMouseButtons", 0));
    g_test = 0;
}

static int mouse_time(HWND dlg)
{
    int p = GetScrollPos(GetDlgItem(dlg, ID_DBLSPEED), SB_CTL);

    return DBL_MAX - (p - DBL_MIN);
}

static void mouse_save(HWND dlg)
{
    WORD t = (WORD)mouse_time(dlg);
    WORD swap = (WORD)(IsDlgButtonChecked(dlg, ID_SWAP) ? 1 : 0);

    /*
     * `SPIF_UPDATEINIFILE` is what makes a setting survive a boot, and
     * it is the applet's choice rather than the kernel's: 16.48's
     * handler stores the value either way and writes WIN.INI only when
     * asked. A Control Panel always asks - that is what distinguishes
     * it from a program setting something for its own run.
     */
    SystemParametersInfo(SPI_SETDOUBLECLICKTIME, t, NULL,
                         SPIF_UPDATEINIFILE);
    SystemParametersInfo(SPI_SETMOUSEBUTTONSWAP, swap, NULL,
                         SPIF_UPDATEINIFILE);
}

BOOL FAR PASCAL _export mouse_proc(HWND dlg, WORD msg, WORD wp, LONG lp)
{
    switch (msg) {
    case WM_INITDIALOG:
        mouse_load(dlg);
        return TRUE;

    case WM_HSCROLL: {
        /*
         * Win16's shape, which 16.32 measured: wParam is the code and
         * the position is in the LOW WORD of lParam, where Win32 has
         * the two sharing wParam. A handler written from a modern
         * header reads the position as a window handle.
         */
        HWND bar = GetDlgItem(dlg, ID_DBLSPEED);
        int p = GetScrollPos(bar, SB_CTL);

        switch (wp) {
        case SB_LINELEFT:  p -= 50;  break;
        case SB_LINERIGHT: p += 50;  break;
        case SB_PAGELEFT:  p -= 150; break;
        case SB_PAGERIGHT: p += 150; break;
        case SB_THUMBPOSITION:
        case SB_THUMBTRACK:
            p = LOWORD(lp);
            break;
        default:
            return TRUE;
        }
        if (p < DBL_MIN) p = DBL_MIN;
        if (p > DBL_MAX) p = DBL_MAX;
        SetScrollPos(bar, SB_CTL, p, TRUE);

        /*
         * **AND THE TIME TAKES EFFECT AT ONCE**, before OK, because the
         * TEST box is how the setting is judged and judging it against
         * the OLD interval would be a control that tests nothing.
         * Cancel puts it back.
         */
        SystemParametersInfo(SPI_SETDOUBLECLICKTIME,
                             (WORD)mouse_time(dlg), NULL, 0);
        return TRUE;
    }

    case WM_COMMAND:
        switch (wp) {
        case IDOK:
            mouse_save(dlg);
            EndDialog(dlg, 1);
            return TRUE;
        case IDCANCEL:
            /* Put the live double-click time back, since WM_HSCROLL
               has been changing it as the bar moved. */
            SystemParametersInfo(SPI_SETDOUBLECLICKTIME,
                                 (WORD)GetProfileInt("windows",
                                                     "DoubleClickSpeed",
                                                     500),
                                 NULL, 0);
            EndDialog(dlg, 0);
            return TRUE;
        case IDHELP:
            WinHelp(dlg, "CONTROL.HLP", HELP_INDEX, 0L);
            return TRUE;
        }
        return FALSE;

    case WM_LBUTTONDBLCLK: {
        /*
         * The click arrived here rather than at a control because a
         * STATIC is HTTRANSPARENT and because the dialog class has
         * CS_DBLCLKS. Both halves are necessary and only the second was
         * missing - see dialog.c.
         */
        int x = LOWORD(lp), y = HIWORD(lp);

        if (x >= TEST_X && x < TEST_X + TEST_W &&
            y >= TEST_Y && y < TEST_Y + TEST_H) {
            g_test = !g_test;
            test_paint(dlg);
        }
        return TRUE;
    }

    case WM_PAINT: {
        static PAINTSTRUCT ps;  /* static: a library's SS is not its DS */

        BeginPaint(dlg, &ps);
        EndPaint(dlg, &ps);
        test_paint(dlg);
        /* FALSE, so that DefDlgProc still validates and the controls
           get their own WM_PAINTs. */
        return FALSE;
    }

    default:
        return FALSE;
    }
}

/* ---------------------------------------------------------------------
 * Updates - milestone 24.5
 * ------------------------------------------------------------------ */

/*
 * **THE UPDATER'S SETTINGS AND ITS STATE, IN ONE DIALOG.** UPDATE.INI in
 * the Windows directory is the setting, written here through the
 * profile API like any 1993 applet's INI; UPDATE, a module of the
 * kernel's own, is what the updater is doing - asked once a second
 * while the dialog is up, so a check started from Update Now is seen
 * going. On the live image there is nothing to update and it says so,
 * with everything but OK greyed.
 */
#define UPD_TIMER 1

static void upd_ini(char *out)
{
    GetWindowsDirectory(out, 120);
    lstrcat(out, "\\UPDATE.INI");
}

/* The per cent the gauge last drew, 0xFFFF when it is not shown. */
static WORD g_upd_pc = 0xFFFF;

/*
 * The gauge, while an update downloads or writes: 3.1 Setup's, which is
 * what Install Mullion draws too - blue to the left with the figure in
 * white, white to the right with the figure in blue - between the status
 * line and the first group box, which DLG_UPDATE leaves room for.
 */
static void upd_gauge_rect(HWND dlg, RECT FAR *r)
{
    r->left = 6; r->top = 44; r->right = 6 + 164; r->bottom = 44 + 12;
    MapDialogRect(dlg, r);
}

static void upd_gauge(HWND dlg)
{
    static RECT r, f, b;
    static char t[8];
    HDC dc;
    HBRUSH navy;
    DWORD ext;
    int w, n, x, y;

    if (g_upd_pc == 0xFFFF) return;
    upd_gauge_rect(dlg, &r);
    dc = GetDC(dlg);
    navy = CreateSolidBrush(RGB(0, 0, 128));
    FrameRect(dc, &r, GetStockObject(BLACK_BRUSH));
    f = r; f.left++; f.top++; f.right--; f.bottom--;
    w = (int)((long)(f.right - f.left) * g_upd_pc / 100);
    n = wsprintf(t, "%u%%", g_upd_pc);
    ext = GetTextExtent(dc, t, n);
    x = (r.left + r.right) / 2 - (int)LOWORD(ext) / 2;
    y = (r.top + r.bottom) / 2 - (int)HIWORD(ext) / 2;
    SetBkMode(dc, TRANSPARENT);

    SaveDC(dc);
    IntersectClipRect(dc, f.left, f.top, f.left + w, f.bottom);
    b = f; b.right = f.left + w;
    FillRect(dc, &b, navy);
    SetTextColor(dc, RGB(255, 255, 255));
    TextOut(dc, x, y, t, n);
    RestoreDC(dc, -1);
    SaveDC(dc);
    IntersectClipRect(dc, f.left + w, f.top, f.right, f.bottom);
    b = f; b.left = f.left + w;
    FillRect(dc, &b, GetStockObject(WHITE_BRUSH));
    SetTextColor(dc, RGB(0, 0, 128));
    TextOut(dc, x, y, t, n);
    RestoreDC(dc, -1);
    DeleteObject(navy);
    ReleaseDC(dlg, dc);
}

static void upd_refresh(HWND dlg)
{
    static char ver[32], slot[4], status[100], line[120];
    WORD state = UpdateGetInfo(ver, 1, sizeof ver);
    int on = state != 0;

    UpdateGetInfo(slot, 2, sizeof slot);
    UpdateGetInfo(status, 0, sizeof status);
    if (!on)
        lstrcpy(line, "This is the live image, which is not updated.");
    else if (!lstrcmp(ver, "dev"))
        wsprintf(line, "This system: an unnumbered build, in slot %s.", (LPSTR)slot);
    else
        wsprintf(line, "This system: Mullion %s, in slot %s.", (LPSTR)ver,
                 (LPSTR)slot);
    SetDlgItemText(dlg, ID_U_VERSION, line);
    SetDlgItemText(dlg, ID_U_STATUS, on ? status : "");
    EnableWindow(GetDlgItem(dlg, ID_U_NOW), state == 1);

    {
        WORD pc = on ? UpdateProgress() : 0xFFFF;

        if (pc != g_upd_pc) {
            static RECT r;
            WORD was = g_upd_pc;

            g_upd_pc = pc;
            if (pc == 0xFFFF && was != 0xFFFF) {
                /* gone: let the dialog's background cover where it was */
                upd_gauge_rect(dlg, &r);
                InvalidateRect(dlg, &r, TRUE);
            } else {
                upd_gauge(dlg);
            }
        }
    }
}

static void upd_load(HWND dlg)
{
    static char ini[128], mode[16];
    int id, on = UpdateGetInfo(NULL, 0, 0) != 0;

    upd_ini(ini);
    GetPrivateProfileString("Update", "Mode", "Install", mode, sizeof mode, ini);
    id = (mode[0] == 'o' || mode[0] == 'O') ? ID_U_OFF
       : (mode[0] == 'n' || mode[0] == 'N') ? ID_U_NOTIFY : ID_U_AUTO;
    CheckRadioButton(dlg, ID_U_AUTO, ID_U_OFF, id);
    GetPrivateProfileString("Update", "Channel", "Release", mode, sizeof mode,
                            ini);
    CheckRadioButton(dlg, ID_U_RELEASE, ID_U_DEV,
                     (mode[0] == 'd' || mode[0] == 'D') ? ID_U_DEV
                     : (mode[0] == 't' || mode[0] == 'T') ? ID_U_TEST
                                                          : ID_U_RELEASE);
    SetDlgItemInt(dlg, ID_U_INTERVAL,
                  GetPrivateProfileInt("Update", "Interval", 24, ini), FALSE);
    for (id = ID_U_AUTO; id <= ID_U_DEV; id++)
        if (id != ID_U_NOW) EnableWindow(GetDlgItem(dlg, id), on);
    upd_refresh(dlg);
}

/* FALSE, having said why, when the hours are not a number to keep. */
static BOOL upd_save(HWND dlg)
{
    static char ini[128], n[8];
    static BOOL ok;
    WORD h = GetDlgItemInt(dlg, ID_U_INTERVAL, &ok, FALSE);

    if (!UpdateGetInfo(NULL, 0, 0)) return TRUE;
    if (!ok || h < 1 || h > 720) {
        MessageBox(dlg, "Type a number of hours from 1 to 720.", "Updates",
                   MB_OK | MB_ICONEXCLAMATION);
        SetFocus(GetDlgItem(dlg, ID_U_INTERVAL));
        return FALSE;
    }
    upd_ini(ini);
    WritePrivateProfileString("Update", "Mode",
                              IsDlgButtonChecked(dlg, ID_U_OFF) ? "Off"
                              : IsDlgButtonChecked(dlg, ID_U_NOTIFY) ? "Notify"
                              : "Install", ini);
    WritePrivateProfileString("Update", "Channel",
                              IsDlgButtonChecked(dlg, ID_U_DEV) ? "Dev"
                              : IsDlgButtonChecked(dlg, ID_U_TEST) ? "Test"
                              : "Release", ini);
    wsprintf(n, "%u", h);
    WritePrivateProfileString("Update", "Interval", n, ini);
    UpdateReload();
    return TRUE;
}

BOOL FAR PASCAL _export update_proc(HWND dlg, WORD msg, WORD wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        g_upd_pc = 0xFFFF;
        upd_load(dlg);
        SetTimer(dlg, UPD_TIMER, 500, NULL);
        return TRUE;

    case WM_PAINT: {
        static PAINTSTRUCT ps;  /* static: a library's SS is not its DS */

        BeginPaint(dlg, &ps);
        EndPaint(dlg, &ps);
        upd_gauge(dlg);
        return FALSE;
    }

    case WM_TIMER:
        upd_refresh(dlg);
        return TRUE;

    case WM_COMMAND:
        switch (wp) {
        case IDOK:
            if (!upd_save(dlg)) return TRUE;
            KillTimer(dlg, UPD_TIMER);
            EndDialog(dlg, 1);
            return TRUE;
        case IDCANCEL:
            KillTimer(dlg, UPD_TIMER);
            EndDialog(dlg, 0);
            return TRUE;
        case ID_U_NOW:
            /* with the settings on the screen, which OK would keep */
            if (!upd_save(dlg)) return TRUE;
            if (!UpdateCheckNow())
                MessageBox(dlg, "A check cannot start just now.", "Updates",
                           MB_OK);
            upd_refresh(dlg);
            return TRUE;
        case IDHELP:
            WinHelp(dlg, "CONTROL.HLP", HELP_INDEX, 0L);
            return TRUE;
        }
        return FALSE;

    default:
        return FALSE;
    }
}

/* ---------------------------------------------------------------------
 * Passwords - milestone 27
 *
 * The password list the logon box opens (the kernel's pwl.c): its state,
 * a new password for it, one made here, or the list taken away. Every
 * buffer handed to the API is static, for 24.5's reason: in a library SS
 * is the caller's and DS is the library's, so a stack buffer's far
 * pointer names the wrong segment.
 * ------------------------------------------------------------------ */

static char g_pw_old[128], g_pw_new[128], g_pw_conf[128], g_pw_text[160];

static void pw_wipe(char *p, int n)
{
    while (n--) *p++ = 0;
}

static void pw_refresh(HWND dlg)
{
    WORD state = PwlGetState(), n = PwlCount();

    if (state == 0)
        lstrcpy(g_pw_text, "There is no password list yet. One is made the "
                "first time a password is saved, or here: type a password "
                "twice and choose Create.");
    else if (state == 1)
        lstrcpy(g_pw_text, "The password list is shut: it was not opened "
                "when Mullion started. Its password, as the old one, "
                "opens it to change it.");
    else if (n == 1)
        lstrcpy(g_pw_text, "The password list is open and holds one saved "
                "password.");
    else
        wsprintf(g_pw_text, "The password list is open and holds %u saved "
                 "passwords.", n);
    SetDlgItemText(dlg, ID_P_STATUS, g_pw_text);
    SetDlgItemText(dlg, ID_P_CHANGE, state ? "C&hange" : "C&reate");
    EnableWindow(GetDlgItem(dlg, ID_P_OLD), state != 0);
    EnableWindow(GetDlgItem(dlg, ID_P_DELETE), state != 0);
}

static void pw_clear(HWND dlg)
{
    SetDlgItemText(dlg, ID_P_OLD, "");
    SetDlgItemText(dlg, ID_P_NEW, "");
    SetDlgItemText(dlg, ID_P_CONFIRM, "");
    pw_wipe(g_pw_old, sizeof g_pw_old);
    pw_wipe(g_pw_new, sizeof g_pw_new);
    pw_wipe(g_pw_conf, sizeof g_pw_conf);
}

static void pw_change(HWND dlg)
{
    WORD state = PwlGetState(), r;

    GetDlgItemText(dlg, ID_P_OLD, g_pw_old, sizeof g_pw_old);
    GetDlgItemText(dlg, ID_P_NEW, g_pw_new, sizeof g_pw_new);
    GetDlgItemText(dlg, ID_P_CONFIRM, g_pw_conf, sizeof g_pw_conf);
    if (!g_pw_new[0]) {
        MessageBox(dlg, "Type the new password.", "Passwords", MB_OK);
        SetFocus(GetDlgItem(dlg, ID_P_NEW));
    } else if (lstrcmp(g_pw_new, g_pw_conf) != 0) {
        MessageBox(dlg, "The new password and its confirmation are not the "
                   "same. Type them again.", "Passwords", MB_OK);
        SetDlgItemText(dlg, ID_P_NEW, "");
        SetDlgItemText(dlg, ID_P_CONFIRM, "");
        SetFocus(GetDlgItem(dlg, ID_P_NEW));
    } else {
        r = state ? PwlChange(g_pw_old, g_pw_new) : PwlCreate(g_pw_new);
        if (r == 0) {
            MessageBox(dlg, state ? "The password list has its new password."
                                  : "The password list is made.",
                       "Passwords", MB_OK);
            pw_clear(dlg);
        } else if (r == 1) {
            MessageBox(dlg, "The old password is not the password list's.",
                       "Passwords", MB_OK);
            SetDlgItemText(dlg, ID_P_OLD, "");
            SetFocus(GetDlgItem(dlg, ID_P_OLD));
        } else {
            MessageBox(dlg, "The password list could not be written to the "
                       "disk.", "Passwords", MB_OK);
        }
    }
    pw_wipe(g_pw_old, sizeof g_pw_old);
    pw_wipe(g_pw_new, sizeof g_pw_new);
    pw_wipe(g_pw_conf, sizeof g_pw_conf);
    pw_refresh(dlg);
}

BOOL FAR PASCAL _export passwd_proc(HWND dlg, WORD msg, WORD wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        /* The focus placed here and FALSE returned: the default the
           dialog manager offers was worked out before pw_refresh greyed
           the old password's field, and would be that field. */
        pw_refresh(dlg);
        SetFocus(GetDlgItem(dlg, PwlGetState() ? ID_P_OLD : ID_P_NEW));
        return FALSE;

    case WM_COMMAND:
        switch (wp) {
        case IDOK:
        case IDCANCEL:
            pw_clear(dlg);
            EndDialog(dlg, wp == IDOK);
            return TRUE;
        case ID_P_CHANGE:
            pw_change(dlg);
            return TRUE;
        case ID_P_DELETE:
            if (MessageBox(dlg, "Delete the password list? Every password in "
                           "it is lost, and saved Wi-Fi networks will ask for "
                           "their passwords again.", "Passwords",
                           MB_YESNO) == IDYES)
                PwlDelete();
            pw_refresh(dlg);
            return TRUE;
        case IDHELP:
            WinHelp(dlg, "CONTROL.HLP", HELP_INDEX, 0L);
            return TRUE;
        }
        return FALSE;

    default:
        return FALSE;
    }
}

/* ---- Network, December 2026 ------------------------------------- */

/*
 * WfW's Network applet, its "Microsoft Windows Network" dialog: the
 * computer's name, its workgroup and a comment, which this machine is
 * found and listed by, and the logon name a network password box offers
 * first. Its Log Off is greyed - there is no network logon here, a
 * computer asking for a password when it needs one - and its Options
 * row of buttons, a custom control for Event Log and the rest, is left
 * out with what it opened.
 *
 * **Buffers handed to the kernel are static**, a library's SS being its
 * caller's while DS is its own - 24.5's finding in this same file.
 */
static char g_nname[16], g_ngroup[16], g_ncomment[48], g_nuser[32];

static void net_fill(HWND dlg)
{
    NetCfgGet(g_nname, 0, sizeof g_nname);
    NetCfgGet(g_ngroup, 1, sizeof g_ngroup);
    NetCfgGet(g_ncomment, 2, sizeof g_ncomment);
    NetCfgGet(g_nuser, 3, sizeof g_nuser);
    SetDlgItemText(dlg, ID_N_NAME, g_nname);
    SendDlgItemMessage(dlg, ID_N_GROUP, CB_ADDSTRING, 0, (LONG)(LPSTR)g_ngroup);
    if (lstrcmpi(g_ngroup, "WORKGROUP") != 0)
        SendDlgItemMessage(dlg, ID_N_GROUP, CB_ADDSTRING, 0,
                           (LONG)(LPSTR)"WORKGROUP");
    SetDlgItemText(dlg, ID_N_GROUP, g_ngroup);
    SetDlgItemText(dlg, ID_N_COMMENT, g_ncomment);
    SetDlgItemText(dlg, ID_N_USER, g_nuser);
    SendDlgItemMessage(dlg, ID_N_NAME, EM_LIMITTEXT, 15, 0L);
    SendDlgItemMessage(dlg, ID_N_COMMENT, EM_LIMITTEXT, 47, 0L);
    SendDlgItemMessage(dlg, ID_N_USER, EM_LIMITTEXT, 31, 0L);
    EnableWindow(GetDlgItem(dlg, ID_N_LOGOFF), FALSE);
}

static BOOL net_save(HWND dlg)
{
    WORD r;

    GetDlgItemText(dlg, ID_N_NAME, g_nname, sizeof g_nname);
    GetDlgItemText(dlg, ID_N_GROUP, g_ngroup, sizeof g_ngroup);
    GetDlgItemText(dlg, ID_N_COMMENT, g_ncomment, sizeof g_ncomment);
    GetDlgItemText(dlg, ID_N_USER, g_nuser, sizeof g_nuser);
    r = NetCfgSet(g_nname, g_ngroup, g_ncomment, g_nuser);
    if (r == 1) {
        MessageBox(dlg, "A computer name is up to 15 letters, digits, hyphens "
                   "and underscores, and is not only digits.", "Network",
                   MB_OK);
        SetFocus(GetDlgItem(dlg, ID_N_NAME));
        return FALSE;
    }
    if (r == 2) {
        MessageBox(dlg, "A workgroup name is up to 15 letters, digits, "
                   "hyphens, underscores and spaces.", "Network", MB_OK);
        SetFocus(GetDlgItem(dlg, ID_N_GROUP));
        return FALSE;
    }
    return TRUE;
}

BOOL FAR PASCAL _export net_proc(HWND dlg, WORD msg, WORD wp, LONG lp)
{
    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        net_fill(dlg);
        return TRUE;

    case WM_COMMAND:
        switch (wp) {
        case IDOK:
            if (net_save(dlg)) EndDialog(dlg, TRUE);
            return TRUE;
        case IDCANCEL:
            EndDialog(dlg, FALSE);
            return TRUE;
        case IDHELP:
            WinHelp(dlg, "CONTROL.HLP", HELP_INDEX, 0L);
            return TRUE;
        }
        return FALSE;

    default:
        return FALSE;
    }
}

/* ---------------------------------------------------------------------
 * The library
 * ------------------------------------------------------------------ */

/* ---- Power, milestone 40 ---------------------------------------- */

/*
 * POWER.DRV's own applet, which 3.1 showed on an APM laptop: its two
 * dialogs measured control for control, the second for a machine with
 * no battery. What it shows comes from PWRSTAT, the kernel's module over
 * ACPICA (spec/pwrstat.spec), every two seconds while it is open.
 *
 * The status line's sentences are this project's own, as "Visual
 * fidelity" asks of a status line; the labels are the real one's. What
 * the combo's three settings mean here is chosen: 3.1's Advanced and
 * Standard differed in whether Windows itself asked the APM BIOS to
 * idle the processor, which this system always does when idle, so both
 * keep the low-battery warning on and Off turns it off. The setting is
 * [Power] Mode= in WIN.INI.
 */
#define PWR_TIMER 2

DWORD FAR PASCAL PowerStatus(void);

static DWORD g_pwr;

static void pwr_rect(HWND dlg, int id, RECT FAR *r)
{
    HWND h = GetDlgItem(dlg, id);

    GetWindowRect(h, r);
    ScreenToClient(dlg, (POINT FAR *)&r->left);
    ScreenToClient(dlg, (POINT FAR *)&r->right);
}

/* The source's icon over the static that holds its place, and the
   gauge filled in navy to the charge, inside the frame the template
   draws - the fill's colour and its being linear are chosen. */
static void pwr_paint(HWND dlg)
{
    static RECT r;
    HDC dc;
    WORD pc = LOWORD(g_pwr), hi = HIWORD(g_pwr);
    HBRUSH navy;

    if (!GetDlgItem(dlg, ID_W_GAUGE)) return;
    dc = GetDC(dlg);
    pwr_rect(dlg, ID_W_SRCICON, &r);
    FillRect(dc, &r, GetStockObject(WHITE_BRUSH));
    if (hi & 0x02)
        DrawIcon(dc, r.left, r.top,
                 LoadIcon(g_inst, MAKEINTRESOURCE((hi & 0x04) ? ICO_PWR_AC
                                                              : ICO_PWR_BAT)));
    pwr_rect(dlg, ID_W_GAUGE, &r);
    InflateRect(&r, -1, -1);
    FillRect(dc, &r, GetStockObject(WHITE_BRUSH));
    if (pc != 0xFFFF && (hi & 0x08)) {
        navy = CreateSolidBrush(RGB(0, 0, 128));
        r.right = r.left + (int)((long)(r.right - r.left) * pc / 100);
        FillRect(dc, &r, navy);
        DeleteObject(navy);
    }
    ReleaseDC(dlg, dc);
}

static void pwr_refresh(HWND dlg, BOOL force)
{
    static char line[80];
    DWORD now = PowerStatus();
    WORD hi = HIWORD(now), pc = LOWORD(now);

    if (now == g_pwr && !force) return;
    g_pwr = now;
    if (!(hi & 0x02))
        lstrcpy(line, "Power source not known.");
    else if ((hi & 0x04) && (hi & 0x10))
        lstrcpy(line, "Charging.");
    else if (hi & 0x04)
        lstrcpy(line, "On AC power.");
    else
        lstrcpy(line, "On battery power.");
    if (pc != 0xFFFF && (hi & 0x08)) {
        char *e = line + lstrlen(line) - 1;     /* the full stop */

        wsprintf(e, ", %u%%.", pc);
    }
    SetDlgItemText(dlg, ID_W_STATUS, line);
    pwr_paint(dlg);
}

static const char *const PWR_MODES[] = { "Advanced", "Standard", "Off" };

BOOL FAR PASCAL _export power_proc(HWND dlg, WORD msg, WORD wp, LONG lp)
{
    static char mode[16];
    int i;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        for (i = 0; i < 3; i++)
            SendDlgItemMessage(dlg, ID_W_MODE, CB_ADDSTRING, 0,
                               (LONG)(LPSTR)PWR_MODES[i]);
        GetProfileString("Power", "Mode", "Advanced", mode, sizeof mode);
        i = (mode[0] == 'o' || mode[0] == 'O') ? 2
          : (mode[0] == 's' || mode[0] == 'S') ? 1 : 0;
        SendDlgItemMessage(dlg, ID_W_MODE, CB_SETCURSEL, i, 0L);
        g_pwr = 0xFFFFFFFFUL;
        pwr_refresh(dlg, TRUE);
        SetTimer(dlg, PWR_TIMER, 2000, NULL);
        return TRUE;

    case WM_PAINT: {
        static PAINTSTRUCT ps;  /* static: a library's SS is not its DS */

        BeginPaint(dlg, &ps);
        EndPaint(dlg, &ps);
        pwr_paint(dlg);
        return FALSE;
    }

    case WM_TIMER:
        pwr_refresh(dlg, FALSE);
        return TRUE;

    case WM_COMMAND:
        switch (wp) {
        case IDOK:
            i = (int)SendDlgItemMessage(dlg, ID_W_MODE, CB_GETCURSEL, 0, 0L);
            if (i >= 0 && i < 3)
                WriteProfileString("Power", "Mode", (LPSTR)PWR_MODES[i]);
            KillTimer(dlg, PWR_TIMER);
            EndDialog(dlg, 1);
            return TRUE;
        case IDCANCEL:
            KillTimer(dlg, PWR_TIMER);
            EndDialog(dlg, 0);
            return TRUE;
        case ID_W_HELP:
            WinHelp(dlg, "CONTROL.HLP", HELP_INDEX, 0L);
            return TRUE;
        }
        return FALSE;

    default:
        return FALSE;
    }
}

/*
 * One table, so that the count, the inquiry and the double click cannot
 * disagree about what is in this library - which is `lb_cell`'s shape
 * in listbox.c and `caption_boxes`'s in wm.c.
 */
static const struct applet {
    int  icon, name, info, dlg;
    BOOL (FAR PASCAL *proc)(HWND, WORD, WORD, LONG);
} APPLETS[] = {
    { ICO_INTL,  STR_INTL_NAME,  STR_INTL_INFO,  DLG_INTL,  intl_proc  },
    { ICO_TIME,  STR_TIME_NAME,  STR_TIME_INFO,  DLG_TIME,  time_proc  },
    { ICO_MOUSE, STR_MOUSE_NAME, STR_MOUSE_INFO, DLG_MOUSE, mouse_proc },
    { ICO_UPDATE, STR_UPD_NAME,  STR_UPD_INFO,   DLG_UPDATE, update_proc },
    { ICO_PASSWD, STR_PW_NAME,   STR_PW_INFO,    DLG_PASSWD, passwd_proc },
    { ICO_NETCFG, STR_NET_NAME,  STR_NET_INFO,   DLG_NETCFG, net_proc    },
    /* last, so that hiding it on a machine without ACPI is a count */
    { ICO_POWER,  STR_PWR_NAME,  STR_PWR_INFO,   DLG_POWER,  power_proc  },
};

/* Power is offered only where ACPICA reads the machine's power - 3.1
   showed it only where POWER.DRV was installed - so the count is one
   less without it. */
#define NAPPLETS (PowerStatus() & 0x10000UL \
                  ? (int)(sizeof(APPLETS) / sizeof(APPLETS[0])) \
                  : (int)(sizeof(APPLETS) / sizeof(APPLETS[0])) - 1)

int FAR PASCAL LibMain(HINSTANCE h, WORD ds, WORD heap, LPSTR cmd)
{
    (void)ds; (void)heap; (void)cmd;
    g_inst = h;
    return 1;
}

int FAR PASCAL _export WEP(int n)
{
    (void)n;
    return 1;
}

LONG FAR PASCAL _export CPlApplet(HWND hwnd, WORD msg, LPARAM l1, LPARAM l2)
{
    int i = (int)l1;

    switch (msg) {
    case CPL_INIT:
        /*
         * **A QUESTION WHOSE ANSWER MAY BE NO.** An applet that cannot
         * run says so here rather than appearing and then refusing;
         * this one can always run, so the TRUE is honest rather than a
         * placeholder.
         */
        return 1;

    case CPL_GETCOUNT:
        return NAPPLETS;

    case CPL_INQUIRE:
        if (i < 0 || i >= NAPPLETS) return 0;
        {
            CPLINFO FAR *ci = (CPLINFO FAR *)l2;

            ci->idIcon = APPLETS[i].icon;
            ci->idName = APPLETS[i].name;
            ci->idInfo = APPLETS[i].info;
            /*
             * **lData IS THE APPLET'S OWN AND COMES BACK ON DBLCLK**,
             * which is what lets a library with several applets avoid
             * keeping a table of which is which. The index is enough
             * here and is what is put in it, so the two routes agree.
             */
            ci->lData  = (LONG)i;
        }
        return 1;

    case CPL_DBLCLK:
    case CPL_SELECT:
        if (msg == CPL_SELECT) return 0;
        if (i < 0 || i >= NAPPLETS) return 0;
        /* a machine with no battery gets POWER.DRV's second form */
        DialogBox(g_inst, MAKEINTRESOURCE(APPLETS[i].dlg == DLG_POWER &&
                                          !(PowerStatus() & 0x80000UL)
                                          ? DLG_POWER2 : APPLETS[i].dlg),
                  hwnd, APPLETS[i].proc);
        return 0;

    case CPL_STOP:
    case CPL_EXIT:
        return 0;

    case CPL_NEWINQUIRE:
        /*
         * **REFUSED BY NAME RATHER THAN ANSWERED BADLY.** CONTROL.EXE
         * sends both inquiry forms and the two sites are adjacent, so
         * an applet answering one is enough - which was measured off
         * its own call sites rather than assumed. A NEWCPLINFO carries
         * the strings and the icon itself rather than resource ids, so
         * answering it would be a second copy of what CPL_INQUIRE
         * already says.
         */
        return 0;
    }
    return 0;
}
