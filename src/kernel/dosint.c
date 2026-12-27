/*
 * dosint.c - DOS services for Win16 code, INT 21h.
 *
 * A Win16 program is 16-bit protected-mode code running natively here,
 * so when its C runtime executes INT 21h the interrupt arrives in this
 * kernel like any other. CLAUDE.md has called this "tier 1" since the
 * DOS section was written, and described it as "a vector, a dispatch
 * table, and the calls already written".
 *
 * **THE VECTOR IS THE PROBLEM, AND IT WAS NOT NOTICED UNTIL SOMETHING
 * TRIED IT.** The PICs are remapped to 0x20 and 0x28, which is what
 * every modern kernel does because vectors below 32 are the processor's
 * own exceptions. That puts IRQ1 - the keyboard - on vector 0x21, which
 * is precisely where DOS lives. The two cannot both have it.
 *
 * Three ways out, and the one taken is the third:
 *
 *  1. Move the PICs somewhere DOS never used, 0x50 say. Correct, and it
 *     is what a system meaning to host DOS properly should do - DOS owns
 *     0x20 to 0x2F by specification and putting hardware there is a
 *     convention that assumes no DOS. It also means forty more stubs and
 *     re-testing every driver in the machine.
 *  2. Tell the two apart at the vector by asking the PIC whether IRQ1 is
 *     really in service. It works and it is horrible.
 *  3. **LET IT FAULT, AND READ THE FAULT.** An `INT n` whose gate has a
 *     DPL below the caller's is a general protection fault whose error
 *     code is `(n << 3) | 2` - the vector, with the bit that says "this
 *     refers to an IDT entry". So the processor has already told us
 *     which interrupt was attempted, and the handler can service it and
 *     step over the two bytes of the instruction.
 *
 * The third is not a trick. It is what a protected-mode DOS extender did
 * with the same problem, and it generalises: any DOS vector a program
 * reaches for arrives here identified, without a gate of its own and
 * without taking one away from the hardware.
 */

#include "dosint.h"
#include "idt.h"
#include "seg.h"
#include "win16.h"
#include "rtc.h"
#include "ldt.h"
#include "vfs.h"
#include "blk.h"
#include "dosfs.h"
#include "kalloc.h"
#include "serial.h"
#include "task.h"

/*
 * There is no DOS under this and there never will be - see the non-goals
 * - so a version number here is a claim rather than a reading. **6.22,
 * because that is the MS-DOS that shipped alongside Windows 3.11**, and
 * because a program that asks is deciding which services it may use: an
 * honest-looking zero would be read as DOS 1.x and send a 1993 runtime
 * down a path nothing has taken in thirty years.
 */
#define DOS_MAJOR  6
#define DOS_MINOR  22

/* Named rather than numbered, the way sysname.c names a system call. */
static const char *dos_name(int fn)
{
    switch (fn) {
    case 0x25: return "SetInterruptVector";
    case 0x2A: return "GetDate";
    case 0x2B: return "SetDate";
    case 0x2C: return "GetTime";
    case 0x2D: return "SetTime";
    case 0x30: return "GetVersion";
    case 0x35: return "GetInterruptVector";
    case 0x3C: return "Create";
    case 0x3D: return "Open";
    case 0x3E: return "Close";
    case 0x3F: return "Read";
    case 0x40: return "Write";
    case 0x42: return "Seek";
    case 0x43: return "GetSetFileAttributes";
    case 0x44: return "IoctlDeviceInfo";
    case 0x0E: return "SelectDrive";
    case 0x3B: return "ChDir";
    case 0x39: return "MkDir";
    case 0x3A: return "RmDir";
    case 0x36: return "GetDiskFree";
    case 0x19: return "GetCurrentDrive";
    case 0x47: return "GetCurrentDirectory";
    case 0x57: return "GetSetFileDate";
    case 0x4C: return "Exit";
    case 0x1A: return "SetDTA";
    case 0x2F: return "GetDTA";
    case 0x4E: return "FindFirst";
    case 0x4F: return "FindNext";
    case 0x68: return "CommitFile";
    default:   return NULL;
    }
}

#define UNSEEN_MAX 16
static uint8_t g_seen[UNSEEN_MAX];
static int     g_nseen;

static void report_once(int fn)
{
    int i;

    for (i = 0; i < g_nseen; i++)
        if (g_seen[i] == (uint8_t)fn) return;

    if (g_nseen < UNSEEN_MAX) g_seen[g_nseen++] = (uint8_t)fn;

    if (dos_name(fn))
        kprintf("dos: INT 21h AH=%02x (%s) is not implemented\n",
                (uint32_t)fn, dos_name(fn));
    else
        kprintf("dos: INT 21h AH=%02x is not implemented\n", (uint32_t)fn);
}

/*
 * The carry flag is how DOS says a call failed, and a program that does
 * not get told is a program that carries on with a value it never
 * received. So an unimplemented function sets carry and reports an
 * invalid-function error rather than returning quietly.
 */
#define FLAG_CARRY 0x0001

/*
 * ----------------------------------------------------------------------
 * THE DISK TRANSFER AREA, AND THE SEARCH BEHIND ONE
 * ----------------------------------------------------------------------
 * A DTA is 43 bytes in the caller's own memory. The last thirteen are
 * the name, and the twenty-one in front of them are where DOS kept its
 * search state - a drive, an eleven-byte template, an index and a
 * directory cluster. Twenty-one bytes will not hold a path here, so the
 * state is kept in this file and the DTA's linear address is the key.
 *
 * **THAT IS SAFE ONLY BECAUSE THE CALLER SETS THE DTA AGAIN BEFORE EVERY
 * CALL**, which is measured rather than assumed - see case 0x1A. A
 * program that set it once and then interleaved two searches would get
 * one search, and DOS would have given it two; the record says so in
 * the log rather than answering wrongly.
 */
#define DTA_ATTR       0x15     /* the attribute byte of the match */
#define DTA_TIME       0x16
#define DTA_DATE       0x18
#define DTA_SIZE       0x1A
#define DTA_NAME       0x1E     /* thirteen bytes: 8.3, a dot, a NUL */

/*
 * **AND DOS HAS NO FindClose**, so a program never says it has finished
 * with a search: the state lived in its own DTA and an abandoned search
 * cost nothing. A table here therefore cannot wait to be told - when it is
 * full the search used least recently gives way, which is what DOS's
 * amounted to. Office 4.3's ACMSETUP abandons searches by the dozen, in
 * DTAs at different places on its stack, and with eight slots and a
 * refusal it was handed failures it then followed into garbage pointers.
 */
#define DTA_SEARCHES   32

struct dta_search {
    uint64_t dta;                   /* the linear address; 0 is free */
    char     dir[128];              /* where to look, drive and all */
    char     pat[VFS_NAME_LEN];     /* the 8.3 pattern, uppercased */
    uint8_t  attr;                  /* the mask CX carried */
    int      next;                  /* the index `vfs_readdir` wants */
    uint32_t used;                  /* when it was last asked, for eviction */
    int      task;                  /* whose, given back when it ends */
};

static uint32_t g_search_clock;

static struct dta_search g_search[DTA_SEARCHES];
static int               g_search_peak;
static uint64_t          g_dta;
static DWORD             g_dta_far;     /* the same, as the program spelled it */

static struct dta_search *search_find(uint64_t dta)
{
    int i;

    if (!dta) return NULL;
    for (i = 0; i < DTA_SEARCHES; i++)
        if (g_search[i].dta == dta) {
            g_search[i].used = ++g_search_clock;
            return &g_search[i];
        }
    return NULL;
}

static void search_end(struct dta_search *s)
{
    s->dta = 0;
}

/* How many have been open at once, and how many there are. Both, because
   a peak means nothing without the ceiling it is approaching. */
int dos_search_peak(void)  { return g_search_peak; }
int dos_search_count(void) { return DTA_SEARCHES; }

/*
 * **A FINISHED TASK GIVES ITS SEARCHES BACK**, which is the rule
 * CLAUDE.md records nine times over - and the sweep is written here
 * beside the table rather than after the bug, on the terms 16.23 set for
 * an open registry key. A leaked search cannot be called through, so the
 * symptom would only ever be a table that fills; that is an argument for
 * writing the sweep now rather than against it.
 */
/*
 * **A TASK THAT NEVER SETS A DTA STILL HAS ONE.** DOS's was PSP:0080h; the
 * real File Manager asks for it with 2Fh and searches with it, never
 * calling 1Ah, and found "No files" until this. The PSP here is shared
 * and its 80h is the command line, so the default is a block of its own,
 * made the first time it is wanted.
 */
static void dta_default(void)
{
    static uint16_t sel;
    static uint8_t *mem;

    if (g_dta) return;
    if (!sel) {
        mem = (uint8_t *)kalloc_low(128);
        if (!mem) return;
        sel = ldt_alloc(seg_linear(mem), 128, 0);
        if (!sel) return;
    }
    g_dta = ldt_flat(sel, 0);
    g_dta_far = (DWORD)sel << 16;
}

void dos_dta_get(uint64_t *dta, DWORD *far)
{
    *dta = g_dta;
    *far = g_dta_far;
}

void dos_dta_set(uint64_t dta, DWORD far)
{
    g_dta = dta;
    g_dta_far = far;
}

void dos_task_ended(int task)
{
    int i;

    /* Only that task's: tasks run side by side, and Office's Setup
       bootstrap waits while the program it started searches. */
    for (i = 0; i < DTA_SEARCHES; i++)
        if (g_search[i].task == task) g_search[i].dta = 0;
    g_dta = 0;
    g_dta_far = 0;
}

/*
 * Split a pattern into the directory to walk and the 8.3 template to
 * match against, resolving a relative path the way every other DOS
 * service here does.
 */
static struct dta_search *search_begin(const char *pat, uint8_t attr)
{
    char full[128];
    const char *p;
    struct dta_search *s;
    int i, cut = -1, n = 0, live = 0;

    p = dos_resolve(pat, full, (int)sizeof(full));
    if (!p) return NULL;

    for (i = 0; p[i]; i++)
        if (p[i] == '\\' || p[i] == '/' || p[i] == ':') cut = i;
    if (cut < 0) return NULL;        /* `dos_resolve` always gives one */

    /* An existing record for this DTA is restarted rather than doubled. */
    s = search_find(g_dta);
    if (!s) {
        for (i = 0; i < DTA_SEARCHES; i++)
            if (!g_search[i].dta) { s = &g_search[i]; break; }
        if (!s) {
            static int said;

            s = &g_search[0];
            for (i = 1; i < DTA_SEARCHES; i++)
                if (g_search[i].used < s->used) s = &g_search[i];
            if (!said++)
                kprintf("dos: all %d directory searches are open; the "
                        "oldest gives way, as an abandoned one did in "
                        "DOS\n", DTA_SEARCHES);
        }
    }

    /* Keep the separator when it is the drive's colon, drop a slash. */
    for (i = 0; i <= cut && n < (int)sizeof(s->dir) - 1; i++)
        s->dir[n++] = p[i];
    if (n > 1 && s->dir[n - 1] != ':') n--;
    s->dir[n] = 0;

    n = 0;
    for (i = cut + 1; p[i] && n < VFS_NAME_LEN - 1; i++) {
        char c = p[i];

        s->pat[n++] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
    }
    s->pat[n] = 0;

    s->dta  = g_dta;
    s->attr = attr;
    s->next = 0;
    s->used = ++g_search_clock;
    s->task = task_cur();

    for (i = 0; i < DTA_SEARCHES; i++) if (g_search[i].dta) live++;
    if (live > g_search_peak) g_search_peak = live;
    return s;
}

/*
 * Advance to the next match and write it into the caller's DTA. Zero
 * when one was found.
 */
static int search_step(struct dta_search *s)
{
    struct vfs_dirent e;
    uint8_t *dta = (uint8_t *)seg_pointer(s->dta);
    int i;

    if (!dta) return -1;

    /*
     * **A SEARCH FOR THE VOLUME LABEL ALONE FINDS THE LABEL AND NOTHING
     * ELSE**, which is DOS 3's rule for an attribute of exactly 08h.
     * Excel's Save As reads its Drives box this way, and was handed
     * the first temporary file in the root as the volume's name. The
     * label comes back as an 8.3 name, a dot after its eighth
     * character, because that is how the directory entry reads.
     */
    if ((s->attr & ~(VFS_ATTR_READONLY | VFS_ATTR_ARCHIVE))
        == VFS_ATTR_VOLUME) {
        char letter = s->dir[0] && s->dir[1] == ':' ? s->dir[0]
                                                     : dos_curdir()[0];
        struct vfs_mount *m;
        int n = 0;

        if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 32);
        m = vfs_by_letter(letter);
        static const char noname[] = "NO NAME";

        if (s->next++ || !m || !m->label[0]) return -1;
        for (i = 0; noname[i] && m->label[i] == noname[i]; i++)
            ;
        if (!noname[i] && !m->label[i]) return -1;  /* the boot sector's */
        for (i = 0; i < 0x15; i++) dta[i] = 0;
        dta[DTA_ATTR] = VFS_ATTR_VOLUME;
        for (i = 0; m->label[i] && i < 11; i++) {
            if (i == 8) dta[DTA_NAME + n++] = '.';
            dta[DTA_NAME + n++] = (uint8_t)m->label[i];
        }
        dta[DTA_NAME + n] = 0;
        return 0;
    }

    while (vfs_readdir(s->dir, s->next++, &e) == 0) {
        uint16_t date = 0, time = 0;

        if (e.attr & VFS_ATTR_VOLUME) continue;

        /*
         * **READONLY AND ARCHIVE NEVER EXCLUDE ANYTHING.** The mask
         * admits hidden, system and directory entries; the other two
         * bits are ignored on the way in, which is the documented rule
         * rather than a simplification of it. A mask of zero therefore
         * still finds ordinary files, which is what every caller that
         * passes zero expects.
         */
        if ((e.attr & (VFS_ATTR_HIDDEN | VFS_ATTR_SYSTEM |
                       VFS_ATTR_DIRECTORY)) & ~s->attr)
            continue;

        if (!vfs_match_dos(s->pat, e.name)) continue;

        for (i = 0; i < 0x15; i++) dta[i] = 0;
        dta[DTA_ATTR] = e.attr;

        rtc_fat_pack(e.mtime, &date, &time);
        dta[DTA_TIME]     = (uint8_t)(time & 0xFF);
        dta[DTA_TIME + 1] = (uint8_t)(time >> 8);
        dta[DTA_DATE]     = (uint8_t)(date & 0xFF);
        dta[DTA_DATE + 1] = (uint8_t)(date >> 8);

        for (i = 0; i < 4; i++)
            dta[DTA_SIZE + i] = (uint8_t)(vfs_size32(e.size) >> (8 * i));

        /*
         * Thirteen bytes, and `e.name` is the 8.3 one. See the comment
         * on case 0x4E: this is where the guarantee is kept.
         */
        for (i = 0; i < VFS_NAME_LEN - 1 && e.name[i]; i++)
            dta[DTA_NAME + i] = (uint8_t)e.name[i];
        dta[DTA_NAME + i] = 0;
        return 0;
    }
    return -1;
}

static uint16_t g_dos_last_err;     /* what AH=59h reports */

static void dos_fail(struct regs *r, uint16_t err)
{
    g_dos_last_err = err;
    r->rflags |= FLAG_CARRY;
    r->rax = (r->rax & ~0xFFFFull) | err;
}

static void dos_ok(struct regs *r)
{
    r->rflags &= ~(uint64_t)FLAG_CARRY;
}

static int dos_int21_do(struct regs *r);

/*
 * A drive's geometry in sixteen-bit DOS terms, shared by 36h and the
 * FCB-era 1Bh and 1Ch. DL is ONE-based with nought the current drive.
 *
 * **THE ANSWER HAS TO FIT IN SIXTEEN BITS**, which a modern volume does
 * not, so the cluster is reported larger until the counts fit, up to
 * the 32K DOS's own largest cluster was, and then the counts are capped.
 */
static int disk_geometry(int dl, uint32_t *spc_out, uint32_t *total_out,
                         uint32_t *avail_out)
{
    uint32_t cb, total, avail, spc;
    char letter;

    if (dl == 0) {
        const char *cd = dos_curdir();
        letter = (cd[0] && cd[1] == ':') ? cd[0] : 'C';
    } else {
        letter = (char)('A' + dl - 1);
    }
    if (vfs_space(letter, &cb, &total, &avail) != 0) return -1;
    spc = cb / 512;
    if (!spc) spc = 1;
    while ((total > 0xFFFF || avail > 0xFFFF) && spc < 64) {
        spc *= 2; total /= 2; avail /= 2;
    }
    if (total > 0xFFFF) total = 0xFFFF;
    if (avail > 0xFFFF) avail = 0xFFFF;
    *spc_out = spc; *total_out = total; *avail_out = avail;
    return 0;
}

/*
 * **AND INT 21h IS IN THE TRACE, BECAUSE A 1993 PROGRAM ASKS DOS FOR ITS
 * FILES.** CLAUDE.md has recorded that three times - WINHELP in 16.25,
 * TERMINAL in 16.26, and the note that `_lopen` and `AH=3Dh` are two
 * spellings of one thing - and the trace covered only the thunked API,
 * so a program that opened a file went silent for the one call that
 * mattered. Found by using it: Write's last traced act was building a
 * temporary filename, and what it did with the name was invisible.
 *
 * The registers rather than named arguments, for the reason the API
 * trace prints raw words: naming them means a table per service, and
 * DX:DS or the handle in BX is what the caller actually set.
 */
int dos_int21(struct regs *r)
{
    int fn = (int)((r->rax >> 8) & 0xFF);
    int rc;

    if (g_trace && trace_call_wanted("DOS"))
        kprintf("w16trace: DOS AH=%02x from %04x:%04x al=%02x bx=%04x "
                "cx=%04x dx=%04x si=%04x di=%04x ds=%04x es=%04x\n",
                (uint32_t)fn, (uint32_t)(r->cs & 0xFFFF),
                (uint32_t)(r->rip & 0xFFFF), (uint32_t)(r->rax & 0xFF),
                (uint32_t)(r->rbx & 0xFFFF), (uint32_t)(r->rcx & 0xFFFF),
                (uint32_t)(r->rdx & 0xFFFF), (uint32_t)(r->rsi & 0xFFFF),
                (uint32_t)(r->rdi & 0xFFFF), (uint32_t)(r->ds & 0xFFFF),
                (uint32_t)(r->es & 0xFFFF));

    rc = dos_int21_do(r);

    if (g_trace && trace_call_wanted("DOS"))
        kprintf("w16trace:   DOS AH=%02x -> ax=%04x %s%s\n",
                (uint32_t)fn, (uint32_t)(r->rax & 0xFFFF),
                (r->rflags & 1) ? "CARRY - failed" : "ok",
                rc ? "" : ", and not implemented");

    return rc;
}

static int dos_int21_do(struct regs *r)
{
    int fn = (int)((r->rax >> 8) & 0xFF);

    switch (fn) {
    case 0x30:
        /*
         * Get version: AL is the major and AH the minor, and BH:BL is an
         * OEM number and serial that every caller of the era ignored.
         */
        r->rax = (r->rax & ~0xFFFFull)
               | ((uint64_t)DOS_MINOR << 8) | DOS_MAJOR;
        r->rbx = 0;
        r->rcx = 0;
        dos_ok(r);
        return 1;

    case 0x2A: {
        /*
         * Get date: CX the full year, DH the month, DL the day, AL the
         * day of the week with Sunday as zero.
         *
         * The day of the week is COMPUTED rather than read. The CMOS
         * clock has a register for it and it is the one part of the
         * PC/AT clock nothing agrees about - plenty of firmware never
         * sets it at all. Zeller's congruence over a date that is known
         * beats a byte that might be.
         */
        struct rtc_time t;
        int y, m, k, j, dow;

        rtc_now(&t);
        if (!t.valid) { dos_fail(r, 0x0001); return 1; }

        y = (int)t.year; m = (int)t.month;
        if (m < 3) { m += 12; y--; }
        k = y % 100;
        j = y / 100;
        dow = (t.day + (13 * (m + 1)) / 5 + k + k / 4 + j / 4 + 5 * j) % 7;
        dow = (dow + 6) % 7;            /* Zeller counts Saturday as zero */

        r->rax = (r->rax & ~0xFFull) | (uint64_t)dow;
        r->rcx = t.year;
        r->rdx = ((uint64_t)t.month << 8) | t.day;
        dos_ok(r);
        return 1;
    }

    /*
     * **SET THE DATE AND SET THE TIME, WHICH ARE WHAT A DATE/TIME
     * APPLET IS.** 17.6, and the pair that had been missing beside the
     * two getters since 16.6 wrote those - nothing had asked, because
     * nothing could edit a setting until there was a Control Panel.
     *
     * AL is zero on success and 0xFF when the value is not a date, and
     * **THAT IS NOT A CARRY-FLAG FAILURE**: these two are among the
     * handful of DOS services that report in AL rather than through the
     * flag, so a caller testing carry sees success either way and has
     * to read AL. Answering with carry instead would be the plausible
     * wrong answer.
     *
     * The clock itself is `rtc_set`, which refuses an impossible date -
     * so the refusal is one rule in one place, read by this and by
     * anything later that sets a clock.
     */
    case 0x2B: {
        struct rtc_time t;

        rtc_now(&t);                      /* keep the time of day */
        if (!t.valid) { t.hour = t.minute = t.second = 0; }

        t.year   = (uint16_t)(r->rcx & 0xFFFF);
        t.month  = (uint8_t)((r->rdx >> 8) & 0xFF);
        t.day    = (uint8_t)(r->rdx & 0xFF);

        r->rax = (r->rax & ~0xFFull) | (rtc_set(&t) == 0 ? 0x00 : 0xFF);
        dos_ok(r);
        return 1;
    }

    case 0x2D: {
        struct rtc_time t;

        rtc_now(&t);                      /* keep the date */
        if (!t.valid) { dos_fail(r, 0x0001); return 1; }

        t.hour   = (uint8_t)((r->rcx >> 8) & 0xFF);
        t.minute = (uint8_t)(r->rcx & 0xFF);
        t.second = (uint8_t)((r->rdx >> 8) & 0xFF);
        /* DL is hundredths, which this clock has no register for and
           which is therefore dropped rather than rounded into a
           second: a clock set to 12:00:00.99 reading 12:00:01 is a
           second nobody asked for. */

        r->rax = (r->rax & ~0xFFull) | (rtc_set(&t) == 0 ? 0x00 : 0xFF);
        dos_ok(r);
        return 1;
    }

    case 0x2C: {
        /*
         * Get time: CH the hour, CL the minute, DH the second, DL
         * hundredths - which the CMOS clock does not have, so it reports
         * zero rather than a number that would look like precision.
         *
         * **A CLOCK IS THE PROGRAM THAT NEEDS THIS**, and CLOCK.EXE asks
         * before it draws anything. It is also why the answer has to be
         * right rather than merely present: a wrong hour is a clock
         * showing the wrong time, which is the one fault its user is
         * guaranteed to notice.
         */
        struct rtc_time t;

        rtc_now(&t);
        if (!t.valid) { dos_fail(r, 0x0001); return 1; }

        r->rcx = ((uint64_t)t.hour << 8) | t.minute;
        r->rdx = ((uint64_t)t.second << 8);
        dos_ok(r);
        return 1;
    }

    case 0x00:
        /*
         * **TERMINATE, THE 1.x SPELLING OF EXIT.** A C runtime of the
         * era still emitted it on some paths, and it carries no exit
         * code at all - which is what makes it zero rather than
         * whatever AL happened to hold.
         */
        r->rax = 0;
        /* fall through */

    case 0x4C:
        /*
         * **EXIT, AND IT IS HOW A WIN16 PROGRAM ENDS.** WinMain returns
         * to the C runtime and the C runtime calls this; nothing returns
         * from a Windows application the way a function returns.
         *
         * So there is no resuming from here, and no value to hand back
         * through the flags either - the task has to STOP. What makes
         * that cheap is that a way out of ring 3 already exists and is
         * the one the loader uses: the far return stub, which executes
         * INT 31h and unwinds to whoever called into 16-bit code. So the
         * program is pointed at it rather than resumed, and the ordinary
         * path does the rest.
         *
         * AL carries the exit code, and AX is what the unwind reports,
         * so AL is promoted into it. **A DOS exit code is one byte**:
         * a program returning more than that from WinMain loses the top
         * of it here, and loses it exactly the same way on MS-DOS.
         */
        {
            DWORD ret = win16_return_thunk();

            r->rax = r->rax & 0xFF;
            r->rdx = 0;
            win16_end_code((uint16_t)r->rax);
            r->cs  = (ret >> 16) & 0xFFFF;
            r->rip = ret & 0xFFFF;
        }
        return 2;                       /* handled, and RIP is already set */

    case 0x43: {
        /*
         * **GET AND SET FILE ATTRIBUTES, WHICH IS HOW A PROGRAM ASKS
         * WHETHER A FILE IS THERE WITHOUT OPENING IT.**
         *
         * WINHELP.EXE is what needed it and the failure was worth the
         * note: it registers ten window classes, builds its frame and
         * its three child windows, and only then asks this about the
         * file it was given. Told the call did not exist, it put up
         * **"Cannot open Help file."** for a file that was sitting on
         * the volume - which is as plausible a wrong answer as this
         * project keeps meeting, because the message names the one
         * thing that was not wrong.
         *
         * AL is 0 to get and 1 to set. DS:DX names the file; CX carries
         * the attributes either way.
         *
         * **SETTING IS ACCEPTED AND DOES NOTHING**, and saying so is
         * better than refusing: the FAT driver has no way to change an
         * attribute byte, and a program that is told the call failed
         * treats a file it has just written as one it could not. What
         * it would take is a directory-entry write, which is real work
         * and which nothing has asked for beyond this.
         */
        char joined[VFS_MAX_PATH];
        const char *path = (const char *)seg_pointer(
                               ldt_flat((uint16_t)r->ds,
                                        (uint16_t)(r->rdx & 0xFFFF)));
        struct vfs_dirent e;
        WORD al = (WORD)(r->rax & 0xFF);
        WORD attr;
        int root;

        if (!path) { dos_fail(r, 0x0002); return 1; }
        path = dos_resolve(path, joined, (int)sizeof(joined));

        /*
         * **A DIRECTORY HAS ATTRIBUTES TOO**, 0x10, and asking for them
         * is how a program checks that a directory is there before it
         * writes into it. This opened the path as a FILE, which a
         * directory cannot be, so every directory read as missing:
         * TERMINAL.EXE asks about the one it is saving a .TRM into and
         * said "Cannot find the specified drive or directory" about the
         * root of C: (17.9). A drive's root has no directory entry of
         * its own to stat, so it is answered here.
         */
        root = path[0] && path[1] == ':'
            && (!path[2] || (path[2] == '\\' && !path[3]))
            && vfs_by_letter(path[0]);
        if (root) {
            attr = VFS_ATTR_DIRECTORY;
        } else if (vfs_stat(path, &e) == 0) {
            attr = (WORD)(e.attr & (VFS_ATTR_READONLY | VFS_ATTR_HIDDEN
                                    | VFS_ATTR_SYSTEM | VFS_ATTR_DIRECTORY
                                    | VFS_ATTR_ARCHIVE));
        } else {
            kprintf("dos: attributes of \"%s\": not found\n", path);
            dos_fail(r, 0x0002);        /* file not found */
            return 1;
        }

        /*
         * **AND SETTING THEM IS REAL NOW**, where it was accepted and did
         * nothing. Word 6 hides the owner file it keeps beside an open
         * template - ~$RESENT.DOT for PRESENT.DOT - and then scans the
         * STARTUP directory for templates, which a search without the
         * hidden bit is meant not to find. Left visible, Word loaded its
         * own lock file as a template and put up Convert File for it.
         */
        if (al == 1) {
            if (vfs_setattr(path, (uint8_t)(r->rcx & 0x27)) != 0) {
                kprintf("dos: attributes of \"%s\" could not be set\n", path);
                dos_fail(r, 0x0005);    /* access denied */
                return 1;
            }
            dos_ok(r);
            return 1;
        }

        r->rcx = (r->rcx & ~0xFFFFull) | attr;
        dos_ok(r);
        return 1;
    }

    case 0x39:
    case 0x3A: {
        /*
         * **MAKE AND REMOVE A DIRECTORY**, DS:DX the path. Office 4.2's
         * SETUP.EXE makes the directory it unpacks itself into and
         * removes it afterwards. Through the VFS, so the volume gate
         * applies; vfs_unlink removes an empty directory and refuses a
         * full one, which is DOS's rule too.
         */
        char jp[VFS_MAX_PATH];
        const char *p = (const char *)seg_pointer(
                            ldt_flat((uint16_t)r->ds,
                                     (uint16_t)(r->rdx & 0xFFFF)));
        int rc;

        if (!p) { dos_fail(r, 0x0003); return 1; }
        p = dos_resolve(p, jp, (int)sizeof(jp));
        rc = fn == 0x39 ? vfs_mkdir(p) : vfs_unlink(p);
        kprintf("dos: %s \"%s\" %s\n", fn == 0x39 ? "mkdir" : "rmdir", p,
                rc ? "refused" : "done");
        /* 5 is "access denied", which DOS answered for both. */
        if (rc) { dos_fail(r, 0x0005); return 1; }
        dos_ok(r);
        return 1;
    }

    case 0x41:
    case 0x56: {
        /*
         * **DELETE AND RENAME**, DS:DX the file and for a rename ES:DI
         * the new name. Recorder's Save is a temporary file, a delete of
         * the target and a rename of the temporary over it (17.9), and
         * both were "not implemented". They go through the VFS, so the
         * volume-label gate that keeps a stranger's disk read-only keeps
         * it so here too.
         */
        char ja[VFS_MAX_PATH], jb[VFS_MAX_PATH];
        const char *a = (const char *)seg_pointer(
                            ldt_flat((uint16_t)r->ds,
                                     (uint16_t)(r->rdx & 0xFFFF)));
        int rc;

        if (!a) { dos_fail(r, 0x0002); return 1; }
        a = dos_resolve(a, ja, (int)sizeof(ja));
        if (fn == 0x41) {
            rc = vfs_unlink(a);
            kprintf("dos: delete \"%s\" %s\n", a, rc ? "refused" : "done");
            if (rc) { dos_fail(r, 0x0002); return 1; }
        } else {
            const char *b = (const char *)seg_pointer(
                                ldt_flat((uint16_t)r->es,
                                         (uint16_t)(r->rdi & 0xFFFF)));

            if (!b) { dos_fail(r, 0x0003); return 1; }
            b = dos_resolve(b, jb, (int)sizeof(jb));
            rc = vfs_rename(a, b);
            kprintf("dos: rename \"%s\" to \"%s\" %s\n", a, b,
                    rc ? "refused" : "done");
            /* 0x11 is "not same device", 0x05 access denied. */
            if (rc) { dos_fail(r, rc == -2 ? 0x0011 : 0x0005); return 1; }
        }
        dos_ok(r);
        return 1;
    }

    case 0x44: {
        /*
         * **IOCTL, AND ONLY THE QUESTION IT IS ASKED: IS THIS HANDLE A
         * FILE OR A DEVICE?**
         *
         * AL=0 answers with a device-information word, and bit 7 is the
         * whole of it: set means a character device - a console, a
         * printer, NUL - and clear means a file on a drive, whose
         * number is in the low bits. DOS put every handle through one
         * interface, so a program that has just opened something and
         * means to seek in it asks this first.
         *
         * WINHELP.EXE asks it about the help file it has just opened,
         * and told the call did not exist it reported **"Cannot open
         * Help file."** for a file it HAD opened, twenty bytes earlier
         * in the same log. The message names the one thing that was not
         * wrong, which is the failure shape this project keeps meeting.
         *
         * Everything else AL can be is a device asking to be configured
         * - a block size, a retry count, a media check - and there are
         * no DOS devices here to configure, so those are refused rather
         * than answered.
         */
        WORD al = (WORD)(r->rax & 0xFF);
        WORD bx = (WORD)(r->rbx & 0xFFFF);
        int drive;

        /*
         * **AND TWO QUESTIONS ABOUT A DRIVE**, which the real File
         * Manager asks of each it lists: AL=08h, is it removable - AX
         * nought if so, one if fixed - and AL=09h, is it remote - DX bit
         * 12. BL names the drive, nought the current one. Every volume
         * here is answered fixed, which is what a 3.1 machine saw of a
         * hard disk, and local but a network share (milestone 42); one
         * that is not mounted is drive fifteen, invalid.
         */
        if (al == 8 || al == 9) {
            int bl = (int)(bx & 0xFF);
            char letter;

            if (bl == 0) {
                const char *cd = dos_curdir();
                letter = (cd[0] && cd[1] == ':') ? cd[0] : 'C';
            } else {
                letter = (char)('A' + bl - 1);
            }
            if (!vfs_by_letter(letter)) { dos_fail(r, 0x000F); return 1; }
            if (al == 8)
                r->rax = (r->rax & ~0xFFFFull) | 1;
            else
                r->rdx = (r->rdx & ~0xFFFFull)
                         | (vfs_by_letter(letter)->kind == VFS_KIND_NET
                            ? 0x1000 : 0);
            dos_ok(r);
            return 1;
        }

        /*
         * **AND ONE ABOUT A HANDLE: AL=0Ah, IS IT ON A NETWORK DRIVE?**
         * DX bit 15 set means remote: a file on a network share, and
         * nothing else (milestone 42). Acrobat 2.0's
         * installer asks it of the SETUP.EXE it has just opened, and
         * refused, it took its own source disk for one that was not
         * there and asked for "Installer - Disk 1" at the path it was
         * reading from.
         */
        if (al == 0x0A) {
            int d = dos_handle_drive(bx);
            struct vfs_mount *hm = d >= 0 ? vfs_by_letter((char)('A' + d))
                                          : NULL;

            if (d < 0 && bx >= 5) {
                dos_fail(r, 0x0006);            /* invalid handle */
                return 1;
            }
            r->rdx = (r->rdx & ~0xFFFFull)
                     | (hm && hm->kind == VFS_KIND_NET ? 0x8000 : 0);
            dos_ok(r);
            return 1;
        }

        if (al != 0) {
            kprintf("dos: IOCTL AL=%02xh refused - there is no device to "
                    "configure\n", al);
            report_once(fn);
            dos_fail(r, 0x0001);
            return 1;
        }

        drive = dos_handle_drive(bx);
        if (drive < 0) {
            /*
             * Not one of ours. Handles 0 to 4 were stdin, stdout,
             * stderr, aux and prn, which every DOS program could count
             * on - so those are the character devices, and bit 7 says
             * so rather than the call failing.
             */
            if (bx < 5) {
                r->rdx = (r->rdx & ~0xFFFFull) | 0x0080;
                dos_ok(r);
                return 1;
            }
            dos_fail(r, 0x0006);         /* invalid handle */
            return 1;
        }

        r->rdx = (r->rdx & ~0xFFFFull) | (uint16_t)drive;
        dos_ok(r);
        return 1;
    }

    case 0x42: {
        /*
         * **SEEK, AND IT IS THE SAME SEEK `_llseek` IS.** WINHELP.EXE
         * reads its .HLP file through DOS handles rather than through
         * the Windows file API - which is ordinary for a program of the
         * era, because the two were the same handles and INT 21h was
         * there first.
         *
         * CX:DX is a SIGNED thirty-two bit offset, high word in CX, and
         * DX:AX is the new position. AL is the origin: 0 from the
         * start, 1 from here, 2 from the end - which is how a program
         * asks how long a file is without being told.
         */
        WORD bx = (WORD)(r->rbx & 0xFFFF);
        DWORD off = ((DWORD)(r->rcx & 0xFFFF) << 16)
                  | (DWORD)(r->rdx & 0xFFFF);
        WORD al = (WORD)(r->rax & 0xFF);
        DWORD at;

        if (al > 2) { dos_fail(r, 0x0001); return 1; }

        at = Win16LSeek(bx, off, al);
        if (at == 0xFFFFFFFFul) { dos_fail(r, 0x0006); return 1; }

        r->rax = (r->rax & ~0xFFFFull) | (at & 0xFFFF);
        r->rdx = (r->rdx & ~0xFFFFull) | ((at >> 16) & 0xFFFF);
        dos_ok(r);
        return 1;
    }

    case 0x3C:
    case 0x3D: {
        /*
         * **OPEN AND CREATE, AND THEY ARE THE SAME CALL WITH DIFFERENT
         * ARGUMENTS** - DS:DX names the file in both, AL is the access
         * mode for 0x3D and CX the attributes for 0x3C. They go
         * straight onto `_lopen` and `_lcreat`, which is the whole
         * point: this kernel has had these operations since 11.6 under
         * their WINDOWS spelling, and a 1993 program reaching for the
         * DOS one is asking for the same thing.
         *
         * That is the 16.25 finding arriving for the fourth time, and it
         * is the reason to keep adding these one at a time rather than
         * writing a DOS: each is a line, and which ones are wanted is a
         * fact about the binaries rather than a guess.
         */
        WORD ah = (WORD)((r->rax >> 8) & 0xFF);
        DWORD fp = ((DWORD)(WORD)r->ds << 16) | (WORD)(r->rdx & 0xFFFF);
        WORD h;

        if (ah == 0x3D) {
            /* AL's low two bits are the access: 0 read, 1 write, 2
               both. Everything above them is a sharing mode, which
               means nothing on a machine running one task. */
            WORD mode = (WORD)(r->rax & 0x03);
            h = Win16LOpen(fp, mode);
        } else {
            h = Win16LCreat(fp, (WORD)(r->rcx & 0xFFFF));
        }

        if (h == 0xFFFF) { dos_fail(r, 0x0002); return 1; }
        r->rax = (r->rax & ~0xFFFFull) | h;
        dos_ok(r);
        return 1;
    }

    case 0x3E: {
        WORD h = (WORD)(r->rbx & 0xFFFF);

        if (Win16LClose(h) == 0xFFFF) { dos_fail(r, 0x0006); return 1; }
        dos_ok(r);
        return 1;
    }

    case 0x68:
    case 0x6A: {
        /*
         * **COMMIT FILE, WHICH EXCEL ASKS BEFORE IT TRUSTS A SAVE.**
         * Refused, Excel 5 put up "Disk is full." over a workbook it
         * had just written. The data and the FAT have reached the
         * device by the time a write returns; what a commit adds is
         * the directory entry - the file's new size - which close would
         * otherwise be the first to write. 6Ah is DOS 4's spelling of
         * the same call.
         */
        WORD h = (WORD)(r->rbx & 0xFFFF);

        if (dos_commit(h) < 0) {
            dos_fail(r, 0x0006);
            return 1;
        }
        dos_ok(r);
        return 1;
    }

    case 0x3F: {
        /*
         * **A SHORT READ IS SUCCESS, NOT AN ERROR** - AX comes back
         * holding how many bytes actually arrived and the carry flag
         * stays clear, and zero means end of file. A program reads
         * until it gets less than it asked for, so reporting a failure
         * here would make every last block of every file look like a
         * broken disk.
         */
        WORD h = (WORD)(r->rbx & 0xFFFF);
        WORD n = (WORD)(r->rcx & 0xFFFF);
        DWORD fp = ((DWORD)(WORD)r->ds << 16) | (WORD)(r->rdx & 0xFFFF);
        WORD got = Win16LRead(h, fp, n);

        if (got == 0xFFFF) { dos_fail(r, 0x0006); return 1; }
        r->rax = (r->rax & ~0xFFFFull) | got;
        dos_ok(r);
        return 1;
    }

    case 0x40: {
        WORD h = (WORD)(r->rbx & 0xFFFF);
        WORD n = (WORD)(r->rcx & 0xFFFF);
        DWORD fp = ((DWORD)(WORD)r->ds << 16) | (WORD)(r->rdx & 0xFFFF);
        WORD put;

        /* A count of zero is TRUNCATE at the current position, which
           `_lwrite` refuses by name rather than doing nothing. Passing
           it through keeps the two answers the same. */
        put = Win16LWrite(h, fp, n);
        if (put == 0xFFFF) { dos_fail(r, 0x0005); return 1; }
        r->rax = (r->rax & ~0xFFFFull) | put;
        dos_ok(r);
        return 1;
    }

    case 0x0D:
        /*
         * **DISK RESET**: write back what DOS held in its buffers. Every
         * write here has already reached the volume by the time it
         * returned, so there is nothing to do - and OptLink's loader
         * calls it in the middle of loading a module and gives up with
         * "Error loading module" if the carry comes back set.
         */
        dos_ok(r);
        return 1;

    case 0x0E: {
        /*
         * **SELECT A DRIVE, AND THE ANSWER IS HOW MANY THERE ARE** -
         * AL comes back holding the number of logical drives rather
         * than a status, and there is no error return at all. DOS
         * answered at least five whatever was fitted, because the
         * count really meant "how many letters may appear" rather than
         * how many disks exist; a program sizing a drive list from it
         * would otherwise be told there is nowhere to go.
         */
        WORD want = (WORD)(r->rdx & 0xFF);
        char letter = (char)('A' + want);
        int n = 0, i;

        for (i = 0; i < 26; i++)
            if (vfs_by_letter((char)('A' + i))) n++;
        if (n < 5) n = 5;

        /* Back to where that drive was left - and the drive already
           current is no change, which Excel's Quick Preview depends on:
           it selects C: from inside C:\MSOFFICE\EXCEL\EXCELCBT and then
           reads the directory back. */
        if (vfs_by_letter(letter)) dos_select_drive(letter);

        r->rax = (r->rax & ~0xFFull) | (WORD)n;
        return 1;
    }

    case 0x3B: {
        /*
         * **CHANGE DIRECTORY, AND IT HAS TO BE CHECKED BEFORE IT IS
         * TAKEN.** DOS refused a path that was not a directory, and a
         * version that simply stored the string would leave every
         * later relative open resolving against somewhere that is not
         * there - a failure that surfaces in whatever the program does
         * NEXT rather than here.
         *
         * 16.21 wrote `dos_curdir` and named this call as one of its
         * callers-to-come. This is it.
         */
        const char *path = (const char *)seg_pointer(
                               ldt_flat((uint16_t)r->ds,
                                        (uint16_t)(r->rdx & 0xFFFF)));
        char joined[VFS_MAX_PATH];
        struct vfs_dirent de;
        const char *full;

        /* dos_resolve hands back the path ITSELF when it is already
           absolute, and only fills `joined` for a relative one - so the
           answer is what it returns. Reading `joined` instead took an
           absolute CD to whatever was on the stack, which nothing had
           done until Office 4.2's SETUP.EXE changed into its own
           temporary directory. */
        if (!path) { dos_fail(r, 0x0003); return 1; }
        full = dos_resolve(path, joined, sizeof joined);
        if (!full || vfs_stat(full, &de) < 0 ||
            !(de.attr & VFS_ATTR_DIRECTORY)) {
            dos_fail(r, 0x0003);
            return 1;
        }
        dos_chdir(full);
        dos_ok(r);
        return 1;
    }

    case 0x36: {
        /*
         * **FREE DISK SPACE**, which an installer asks before it unpacks
         * anything: Office 4.2's SETUP.EXE refused with "insufficient
         * disk space" for want of it. DL is the drive, ONE-based with
         * zero meaning the current one; AX comes back as sectors per
         * cluster, BX the free clusters, CX the bytes per sector and DX
         * the total clusters - or AX FFFFh for a drive that is not there.
         *
         * **THE ANSWER HAS TO FIT IN SIXTEEN BITS**, which a modern
         * volume does not: a gigabyte FAT32 volume has a quarter of a
         * million clusters. So the cluster is reported larger until the
         * counts fit, up to the 32K DOS's own largest cluster was, and
         * then the counts are capped - which is what later DOS versions
         * did, and a volume with more than two gigabytes free reads as
         * two. Nobody in 1993 had a disk that asked the question.
         */
        uint32_t total, avail, spc;

        if (disk_geometry((int)(r->rdx & 0xFF), &spc, &total, &avail) != 0) {
            r->rax = (r->rax & ~0xFFFFull) | 0xFFFF;
            return 1;
        }
        r->rax = (r->rax & ~0xFFFFull) | spc;
        r->rbx = (r->rbx & ~0xFFFFull) | avail;
        r->rcx = (r->rcx & ~0xFFFFull) | 512;
        r->rdx = (r->rdx & ~0xFFFFull) | total;
        return 1;
    }

    case 0x1B:
    case 0x1C: {
        /*
         * **ALLOCATION INFORMATION**, the FCB-era form of the same
         * question: AL sectors per cluster, CX bytes per sector, DX total
         * clusters and DS:BX the media descriptor byte. 1Bh is the
         * current drive and 1Ch names one in DL as 36h does. Word 6 asks
         * it at startup. The media byte is F8h, a fixed disk.
         */
        static uint16_t media_sel;
        uint32_t total, avail, spc;
        int dl = fn == 0x1B ? 0 : (int)(r->rdx & 0xFF);

        if (!media_sel) {
            uint8_t *mem = (uint8_t *)kalloc_low(16);

            if (mem) {
                mem[0] = 0xF8;
                media_sel = ldt_alloc(seg_linear(mem), 16, 0);
            }
        }
        if (disk_geometry(dl, &spc, &total, &avail) != 0 || !media_sel) {
            r->rax = (r->rax & ~0xFFull) | 0xFF;
            return 1;
        }
        r->rax = (r->rax & ~0xFFull) | (spc & 0xFF);
        r->rcx = (r->rcx & ~0xFFFFull) | 512;
        r->rdx = (r->rdx & ~0xFFFFull) | total;
        r->ds  = media_sel;
        r->rbx = r->rbx & ~0xFFFFull;
        return 1;
    }

    case 0xDC:
        /* NetWare's "connection number", which is how a program asks
           whether it is on a NetWare network: AL nought is no. The
           invalid-function answer set AL to 1, which reads as yes. */
        r->rax &= ~0xFFull;
        return 1;

    case 0x25:
    case 0x35: {
        /*
         * **SET AND GET AN INTERRUPT VECTOR**, which a C runtime of the
         * era does at startup to catch a divide by zero and puts back at
         * exit. Under Windows' DOS extender the vector is a PROTECTED-
         * mode one, and nothing a Win16 program sets here could be
         * called: a fault in 16-bit code ends the task, which is
         * win16.c's business. So the vector a program sets is KEPT and
         * handed back when asked, which is all a runtime does with it -
         * save the old, set its own, restore the old.
         */
        static DWORD vec[256];
        int n = (int)(r->rax & 0xFF);

        if (fn == 0x25) {
            vec[n] = ((DWORD)(r->ds & 0xFFFF) << 16) | (r->rdx & 0xFFFF);
        } else {
            r->es  = (r->es & ~0xFFFFull) | (vec[n] >> 16);
            r->rbx = (r->rbx & ~0xFFFFull) | (vec[n] & 0xFFFF);
        }
        return 1;
    }

    case 0x19: {
        /*
         * **GET THE CURRENT DRIVE, WHICH IS A NUMBER RATHER THAN A
         * LETTER** - zero is A:, so C: is 2. It has no error return at
         * all: there is always a current drive, so AL is the answer and
         * the carry flag is not touched.
         *
         * `dos_curdir` has held the answer since 16.21, where it went in
         * for DlgDirList and this file was named as its second caller.
         */
        WORD drive = 2;
        const char *cd = dos_curdir();

        if (cd[0] && cd[1] == ':') {
            char c = cd[0];
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            if (c >= 'A' && c <= 'Z') drive = (WORD)(c - 'A');
        }
        r->rax = (r->rax & ~0xFFull) | drive;
        return 1;
    }

    case 0x47: {
        /*
         * **GET THE CURRENT DIRECTORY, AND WHAT IT WRITES HAS NO DRIVE
         * AND NO LEADING BACKSLASH.** DS:SI names a 64-byte buffer and
         * what goes in it is the path FROM the root - so the root
         * itself is an empty string rather than "\", and "C:\WIN311\"
         * is "WIN311". A version that copied what `dos_curdir` holds
         * would hand back a drive letter the caller then prefixes with
         * its own, and the path would come out as "C:\C:\WIN311".
         *
         * DL is the drive, with zero meaning the current one; another
         * drive answers with where it was left, as DOS kept one
         * directory per drive.
         */
        const char *cd = dos_curdir();
        WORD dl = (WORD)(r->rdx & 0xFF);
        char *out = (char *)seg_pointer(
                        ldt_flat((uint16_t)r->ds,
                                 (uint16_t)(r->rsi & 0xFFFF)));
        int i = 0, j = 0;

        if (!out) { dos_fail(r, 0x000F); return 1; }

        if (dl) {
            char want = (char)('A' + dl - 1);

            if (dl > 26 || !vfs_by_letter(want)) {
                dos_fail(r, 0x000F);
                return 1;
            }
            cd = dos_drive_curdir(want);
        }

        if (cd[0] && cd[1] == ':') i = 2;
        if (cd[i] == '\\') i++;
        while (cd[i] && j < 63) out[j++] = cd[i++];
        /* And no trailing backslash either, for the same reason. */
        while (j && out[j - 1] == '\\') j--;
        out[j] = 0;

        /*
         * **AND AX IS DESTROYED, WHICH IS PART OF THE INTERFACE RATHER
         * THAN A LICENCE TO LEAVE IT ALONE.** The documentation for this
         * service says AX is destroyed on success and MS-DOS returns
         * 0100h; leaving the caller's AX as it found it is the plausible
         * wrong answer, and WRITE.EXE is what it is wrong for.
         *
         * Its own `getcwd` writes "C:\" into the buffer, calls this to
         * append the rest, and then **SCANS THE BUFFER FOR THE BYTE IN
         * AL** to find the end of the string - so the idiom only works
         * because AL comes back zero. With AL left as the drive letter
         * the scan stops on the first character, the byte BEFORE the
         * buffer is read as the one preceding the terminator, and the
         * path Write builds from there is "\" - after which it gives up
         * and reports "Not enough memory for Write to complete this
         * operation", which names neither the call nor the cause.
         *
         * Third instance of this class in two milestones, after
         * NUMPENS answering zero and NUMCOLORS answering -1: a value a
         * caller COMPUTES with rather than tests.
         */
        r->rax = (r->rax & ~0xFFFFull) | 0x0100;

        dos_ok(r);
        return 1;
    }

    /*
     * ------------------------------------------------------------------
     * THE DIRECTORY SEARCH: 1Ah, 4Eh AND 4Fh
     * ------------------------------------------------------------------
     * Flagged in 11.7 as the second of the two places that could break
     * the long-name guarantee, and named by 16.19 as where CONTROL.EXE
     * stops. That milestone added "it would change nothing about what
     * CONTROL finds", which was true then and is not now: with a `.CPL`
     * of our own on the disk there is something for the scan to find.
     *
     * **THE THREE GO TOGETHER BECAUSE A PROGRAM USES THEM THAT WAY**,
     * which was measured off CONTROL.EXE's own call sites rather than
     * taken from the documentation: it sets the DTA with 1Ah
     * IMMEDIATELY before each of 4Eh and 4Fh, every time, so a FindNext
     * is always told again where to put its answer. That removes what
     * looked like the hard part - DOS kept its search state in the
     * DTA's own reserved bytes, and twenty-one of them will not hold a
     * path - because the caller hands the same DTA back and the record
     * can be kept here, keyed by it.
     *
     * **AND THE LONG-NAME GUARANTEE IS KEPT BY ARITHMETIC RATHER THAN
     * BY CARE.** The DTA's name field is thirteen bytes, and
     * `VFS_NAME_LEN` is thirteen, because both are 8.3 plus a dot plus
     * a terminator. What is copied is `vfs_dirent.name`; `long_name` is
     * a different field of a different length that this code does not
     * mention. So a 16-bit program still cannot obtain a long name,
     * which is the structural claim "Storage and filesystems" makes.
     */
    case 0x1A: {
        /*
         * Set the disk transfer area. It is where the next search will
         * write its answer, and it is per-task - saved and restored
         * around `ne_run` the way the current directory is, on 16.22's
         * finding that tasks run one AFTER another.
         */
        g_dta = ldt_flat((uint16_t)r->ds, (uint16_t)(r->rdx & 0xFFFF));
        g_dta_far = ((DWORD)(r->ds & 0xFFFF) << 16) | (DWORD)(r->rdx & 0xFFFF);

        /* No return value at all, and no error: DOS could not fail it. */
        dos_ok(r);
        return 1;
    }

    case 0x2F:
        /*
         * **GET THE DTA**, ES:BX, which is how a careful program saves the
         * one it was using before it points DOS at its own for a search
         * and puts it back afterwards - Office 4.2's MSSETUP.DLL does,
         * every time it asks whether a file exists. Handed back exactly as
         * 1Ah was given it.
         */
        dta_default();
        r->es  = (r->es & ~0xFFFFull) | (g_dta_far >> 16);
        r->rbx = (r->rbx & ~0xFFFFull) | (g_dta_far & 0xFFFF);
        return 1;

    case 0x4E: {
        /*
         * Find the first match. DS:DX is the pattern, which may carry a
         * drive and a path, and CX is the attribute mask - a file whose
         * attributes include a bit the caller did not ask for is
         * skipped, except that READONLY and ARCHIVE never exclude
         * anything, which is the documented rule and not an
         * approximation of it.
         */
        const char *pat = (const char *)seg_pointer(
                              ldt_flat((uint16_t)r->ds,
                                       (uint16_t)(r->rdx & 0xFFFF)));
        struct dta_search *s;

        if (!pat) { dos_fail(r, 0x0002); return 1; }

        dta_default();
        s = search_begin(pat, (uint8_t)(r->rcx & 0xFF));
        if (!s) { dos_fail(r, 0x0012); return 1; }   /* ERROR_NO_MORE_FILES */

        if (search_step(s) != 0) {
            search_end(s);
            dos_fail(r, 0x0012);
            return 1;
        }
        dos_ok(r);
        return 1;
    }

    case 0x11:
    case 0x12: {
        /*
         * **THE FCB SEARCH, FOR THE ONE THING ANYTHING STILL USED IT
         * FOR: THE VOLUME LABEL.** An extended FCB - FFh, five reserved
         * bytes, the attribute at +6 and the drive at +7, nought the
         * current - with attribute 08h finds the label, and the answer
         * is an extended FCB in the DTA with the eleven-character name
         * at +8. AL nought found, FFh not. The real File Manager reads
         * its drives' labels this way. Any other FCB search is answered
         * "not found": a program of this era that wants files uses 4Eh.
         */
        const uint8_t *fcb = (const uint8_t *)seg_pointer(
                                 ldt_flat((uint16_t)r->ds,
                                          (uint16_t)(r->rdx & 0xFFFF)));
        uint8_t *dta;
        struct vfs_mount *m = 0;
        char letter;
        int i;

        dta_default();
        dta = (uint8_t *)seg_pointer(g_dta);
        r->rax = (r->rax & ~0xFFull) | 0xFF;
        if (fn == 0x12 || !fcb || !dta || fcb[0] != 0xFF
            || !(fcb[6] & VFS_ATTR_VOLUME))
            return 1;
        if (fcb[7]) {
            letter = (char)('A' + fcb[7] - 1);
        } else {
            const char *cd = dos_curdir();
            letter = (cd[0] && cd[1] == ':') ? cd[0] : 'C';
        }
        m = vfs_by_letter(letter);
        if (!m || !m->label[0]) return 1;
        for (i = 0; i < 0x25; i++) dta[i] = 0;
        dta[0] = 0xFF;
        dta[6] = VFS_ATTR_VOLUME;
        dta[7] = (uint8_t)(letter - 'A' + 1);
        {
            int end = 0;

            for (i = 0; i < 11; i++) {
                if (i >= (int)sizeof(m->label) || !m->label[i]) end = 1;
                dta[8 + i] = (uint8_t)(end ? ' ' : m->label[i]);
            }
        }
        r->rax &= ~0xFFull;
        return 1;
    }

    case 0x4F: {
        /*
         * Find the next. There are no arguments: everything is the DTA,
         * which the caller has just set again.
         */
        struct dta_search *s = search_find(g_dta);

        if (!s || search_step(s) != 0) {
            if (s) search_end(s);
            dos_fail(r, 0x0012);
            return 1;
        }
        dos_ok(r);
        return 1;
    }

    case 0x45:
    case 0x46: {
        /* Duplicate a handle, AH=45h into a fresh number and AH=46h into
           CX's - see dos_dup for what sharing one means. */
        int h = dos_dup((WORD)(r->rbx & 0xFFFF),
                        fn == 0x46 ? (int)(r->rcx & 0xFFFF) : -1);

        if (h < 0) { dos_fail(r, 0x0006); return 1; }     /* bad handle */
        if (fn == 0x45) r->rax = (r->rax & ~0xFFFFull) | (uint16_t)h;
        dos_ok(r);
        return 1;
    }

    case 0x5C:
        /*
         * **LOCKING A RANGE OF A FILE SUCCEEDS, BECAUSE NOBODY ELSE CAN
         * HOLD IT.** This is SHARE.EXE's service, and Word 6 calls it
         * once at startup as the test for SHARE: refused, it says "You
         * must exit Windows and load SHARE.EXE in order to run Word." One
         * task runs at a time here, so there is no second opener a lock
         * could exclude, and granting it is the true answer.
         */
        dos_ok(r);
        return 1;

    case 0x59:
        /*
         * Get Extended Error, BX=0: the code of the last call that
         * failed, with a class, an action and a locus beside it. Those
         * three are not kept, so they say "unknown" and "retry later
         * is not going to help" - which is what an application of the
         * era did with an error it could not place anyway.
         */
        r->rax = (r->rax & ~0xFFFFull) | g_dos_last_err;
        r->rbx = (r->rbx & ~0xFFFFull) | 0x0D04;   /* BH class, BL action */
        r->rcx = (r->rcx & ~0xFF00ull) | 0x0100;   /* CH locus: unknown */
        dos_ok(r);
        return 1;

    case 0x57: {
        /*
         * **THE DATE AND TIME ON A FILE, IN THE FAT DIRECTORY ENTRY'S
         * OWN PACKING** - which is what makes this a question about the
         * filesystem rather than about the clock: CX is the time in two
         * second units and DX the date from 1980, exactly as the entry
         * holds them.
         *
         * Getting answers the time the entry had when the file was
         * opened, or the one set since; zero, which displays as
         * 1980-00-00, is a driver that does not know. Setting puts a
         * time on the file for its close, which is what a copying
         * program does to keep a date - since milestone 20's leftovers,
         * when the VFS learned to carry one.
         */
        WORD al = (WORD)(r->rax & 0xFF);
        struct vfs_file *f = dos_handle_file((WORD)(r->rbx & 0xFFFF));

        if (!f) {
            dos_fail(r, 0x0006);
            return 1;
        }
        if (al > 1) { dos_fail(r, 0x0001); return 1; }

        if (al == 0) {
            uint16_t d = 0, t = 0;
            int64_t when = f->stamp ? f->stamp : f->mtime;

            if (when) rtc_fat_pack(when, &d, &t);
            r->rcx = (r->rcx & ~0xFFFFull) | t;
            r->rdx = (r->rdx & ~0xFFFFull) | d;
        } else {
            int64_t when = rtc_from_fat((uint16_t)(r->rdx & 0xFFFF),
                                        (uint16_t)(r->rcx & 0xFFFF));

            /* A handle opened to read accepts it and keeps nothing, which
               is what this answered for every handle before. */
            if (when) vfs_set_mtime(f, when);
        }
        dos_ok(r);
        return 1;
    }

    default:
        report_once(fn);
        dos_fail(r, 0x0001);            /* invalid function */
        return 1;
    }
}

/*
 * **INT 2Fh, THE MULTIPLEX INTERRUPT**, and only one function of it:
 * AX=1600h, which is how a program asks whether it is running under
 * Windows 386 enhanced mode. PIFEDIT.EXE asks it before it does
 * anything else, which is reasonable of a program whose whole subject
 * is how DOS applications are run.
 *
 * **THE ANSWER IS ZERO AND IT IS THE TRUE ONE.** AL=0 means "not under
 * enhanced mode", and there is no enhanced mode here: enhanced mode
 * virtualised DOS in V86 and gave each DOS box a virtual machine, and
 * long mode has no V86 at all. CLAUDE.md's "DOS programs" section
 * records that as tier 3 and blocked. Answering 3 would tell PIFEDIT it
 * can edit the enhanced-mode half of a PIF - memory, EMS, XMS,
 * multitasking priorities - all of which describe machinery that is not
 * here.
 *
 * It is worth being clear that this is not the same question as "is
 * this system LIKE enhanced mode". Architecturally it is much closer to
 * enhanced mode than to the DOS shell Real and Standard mode were: it
 * takes the machine over and runs as a protected-mode operating system.
 * What AX=1600h asks is narrower and is about DOS boxes.
 */
static int dos_int2f(struct regs *r)
{
    WORD ax = (WORD)(r->rax & 0xFFFF);
    static int told;

    /*
     * **A MULTIPLEX SERVICE NOBODY INSTALLED LEAVES THE REGISTERS AS THEY
     * WERE**, which is what DOS's own INT 2Fh handler did with nothing
     * hooked onto it - and for an installation check, AL=00, an
     * unchanged AL is "not installed". Office 4.2's MSSETUP.DLL asks
     * AX=B700h, whether APPEND is loaded, and took a fault for want of
     * the answer. One line per function, the first time it is asked.
     */
    if ((ax >> 8) != 0x16) {
        static WORD seen[16];
        static int nseen;
        int i;

        for (i = 0; i < nseen && seen[i] != ax; i++) ;
        if (i == nseen && nseen < 16) {
            seen[nseen++] = ax;
            kprintf("dos: INT 2Fh AX=%04x - no such service here, "
                    "answered as DOS answers with nothing installed\n",
                    (unsigned)ax);
        }
        return 1;
    }

    if ((ax & 0xFF) == 0x00) {
        if (!told) {
            told = 1;
            kprintf("dos: INT 2Fh/1600h - no enhanced mode here, "
                    "there is no V86 in long mode\n");
        }
        r->rax = (r->rax & ~0xFFFFull) | 0x0000;   /* AL = 0, AH = 0 */
        return 1;
    }

    /*
     * **AX=1686h, DPMI'S "WHICH MODE IS THE CALLER IN"**, answered AX=0
     * for protected mode, which a Win16 program always is here.
     * NETAPI.DLL's start-up asks it, and left unanswered it read its own
     * AX back as "real mode", did segment arithmetic on a selector and
     * faulted - in every WfW program that loads it, ten of them in the
     * December 2026 smoke run.
     */
    if (ax == 0x1686) {
        r->rax &= ~0xFFFFull;
        return 1;
    }

    /*
     * **AX=1684h, A VxD's API ENTRY POINT**, BX naming the device. There
     * are no VxDs - nothing here is enhanced mode - so the answer is the
     * documented "no such device", ES:DI of nought. WINMETER asks it for
     * device 32h; unanswered, the INT itself was the fault, which is why
     * the "selector refused" was 017Ah, the gate's own number.
     */
    if (ax == 0x1684) {
        r->rdi &= ~0xFFFFull;
        r->es = 0;
        return 1;
    }

    kprintf("dos: INT 2Fh AX=0x%04x not implemented\n", (unsigned)ax);
    return 0;
}

/*
 * **INT 25h, ABSOLUTE DISK READ**: AL the drive counting A: as nought, CX
 * the sectors, DX the first, DS:BX the buffer. The real File Manager reads
 * a drive's boot sector this way to ask its media byte. A partition is a
 * block device of its own here, so sector nought is the volume's boot
 * sector as DOS numbered it.
 *
 * **IT LEAVES THE FLAGS ON THE STACK**, which is the one thing about it
 * that is not a register: the caller's `int 25h; lahf; popf` pops a word
 * DOS left behind. CX of FFFFh, the packet form for a large volume, and
 * INT 26h, the write, are refused - a write to a raw sector is not a
 * thing anything here should do on a program's say-so.
 */
static int dos_int25(struct regs *r, int write)
{
    int drive = (int)(r->rax & 0xFF);
    uint32_t count = (uint32_t)(r->rcx & 0xFFFF);
    uint32_t first = (uint32_t)(r->rdx & 0xFFFF);
    struct vfs_mount *m = vfs_by_letter((char)('A' + drive));
    uint16_t *sp = (uint16_t *)seg_pointer(
        ldt_flat((uint16_t)r->ss3, (uint16_t)(r->rsp3 - 2)));
    uint8_t *buf = (uint8_t *)seg_pointer(
        ldt_flat((uint16_t)r->ds, (uint16_t)r->rbx));
    int ok = 0;

    if (!sp) return 0;
    *sp = (uint16_t)r->rflags;
    r->rsp3 = (r->rsp3 & ~0xFFFFull) | ((r->rsp3 - 2) & 0xFFFF);

    if (!write && m && m->dev && buf && count && count != 0xFFFF
        && count <= 128 && (r->rbx & 0xFFFF) + count * 512 <= 0x10000)
        ok = blk_read(m->dev, first, count, buf) == 0;

    if (ok) {
        r->rflags &= ~1ull;
    } else {
        r->rflags |= 1;
        r->rax = (r->rax & ~0xFFFFull) | (write ? 0x0300 : 0x8002);
    }
    return 1;
}

/*
 * Called from the fault path. Returns non-zero when the fault was an
 * attempted software interrupt this can service, in which case RIP has
 * been stepped past the instruction and the caller must simply return.
 *
 * `INT n` is always two bytes, CD followed by n, so the step is not a
 * guess: there is no prefixed or long form of it to get wrong.
 */
int dos_from_gp(struct regs *r)
{
    /*
     * Bit 1 of a #GP error code says the selector it names is an IDT
     * entry rather than a descriptor table one, and the rest is the
     * vector shifted up three. That is the processor telling us exactly
     * which interrupt the program reached for.
     */
    int vector;

    if (!(r->err_code & 2)) return 0;
    vector = (int)(r->err_code >> 3);

    if ((r->cs & 3) != 3) return 0;
    /* The floating-point emulator's: rewritten once and run again, so the
       address is not stepped. See win87em.c. */
    if (vector >= 0x34 && vector <= 0x3D)
        return win87_int(r, vector);
    if (vector != 0x21 && vector != 0x2F && vector != 0x25
        && vector != 0x26) return 0;

    {
        int handled = vector == 0x2F ? dos_int2f(r)
                    : vector == 0x21 ? dos_int21(r)
                    : dos_int25(r, vector == 0x26);

        if (!handled) return 0;

        /*
         * 2 means the handler redirected execution rather than servicing
         * a call - DOS Exit does that - so stepping over the instruction
         * would undo it.
         */
        if (handled == 1)
            r->rip = (r->rip + 2) & 0xFFFF;   /* past the CD 21 */
    }
    win16_ending_redirect(r);
    return 1;
}
