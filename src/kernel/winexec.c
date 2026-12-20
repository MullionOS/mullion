/*
 * winexec.c - starting a Win16 program from the shell.
 *
 * Milestone 16.7. Everything before this ran a program from the boot
 * module list, with a quit posted at it so the rest of the checks could
 * be reached - which proves the loader and proves nothing about the
 * system. A program a person starts is a different claim: it runs when
 * somebody asks, it keeps running until they close it, and the shell is
 * still there afterwards.
 *
 * **UNTIL OFFICE 4.2 THE PROGRAM OWNED THE MACHINE WHILE IT RAN**:
 * WinExec did not return until it exited, and its message loop was the
 * system's pump. That was enough for a program somebody starts and
 * closes, and not for Office Manager, whose purpose is to start Word and
 * then still be there for Excel.
 *
 * So a program started here gets a CONTEXT of its own - see task.h - and
 * WinExec returns once it first gives the processor up, which is what
 * 3.1's did: the caller learns the program started, and the two then
 * take turns at GetMessage. A boot module's WinExec is still the old
 * shape, the child run to completion inside the call, because the boot
 * checks are a sequence and a child left running behind one would be
 * running under the next.
 */

#include "win32.h"
#include "registry.h"
#include "winexec.h"
#include "nedll.h"
#include "neload.h"
#include "user.h"
#include "win16.h"
#include "win16name.h"
#include "win16kernel.h"
#include "toolhelp.h"
#include "serial.h"
#include "vfs.h"
#include "dosfs.h"
#include "kalloc.h"
#include "task.h"
#include "blk.h"
#include "timer.h"
#include "profile.h"
#include "dosprompt.h"

/*
 * **ONE MODULE PER TASK, AND NOT ON THE STACK.** A module carries a
 * table of NE_MAX_SEGMENTS, which Office 4.2 took to 512 - WINWORD.EXE
 * has 235 segments and EXCEL.EXE 245 - and twenty kilobytes is more than
 * a frame may have under the gate in the Makefile. So it is allocated
 * with the task and given back when the task is.
 */
struct job {
    struct ne_module mod;
    uint8_t *owned;
    int      task;
    char     file[VFS_MAX_PATH];
};

/*
 * **A PROGRAM ON A DISK**, which until Office 4.2 nothing had needed:
 * every program this had started was a boot module, so a name that was
 * not one was "no module called". An installer runs from wherever its
 * files are and starts the next stage from a directory it just made.
 *
 * The search is the documented one for a name with no path: the current
 * directory, then the Windows directory, then the system directory. A
 * name with no extension is an .EXE. A path is used as it is.
 */
static int exec_find(const char *name, char *out, int max)
{
    char want[VFS_MAX_PATH], tmp[VFS_MAX_PATH];
    const char *dirs[2];
    struct vfs_dirent e;
    int i, n = 0, ext = 0, path = 0, d;

    for (i = 0; name[i] && n < (int)sizeof(want) - 5; i++) {
        char c = name[i];
        if (c == '.') ext = 1;
        if (c == '\\' || c == '/' || c == ':') { ext = 0; path = 1; }
        want[n++] = c;
    }
    if (!ext) { want[n++] = '.'; want[n++] = 'E'; want[n++] = 'X'; want[n++] = 'E'; }
    want[n] = 0;

    {
        const char *r = dos_resolve(want, tmp, (int)sizeof(tmp));
        if (vfs_stat(r, &e) == 0 && !(e.attr & 0x10)) {
            for (i = 0; r[i] && i < max - 1; i++) out[i] = r[i];
            out[i] = 0;
            return 1;
        }
    }
    if (path) return 0;

    dirs[0] = w16_windows_dir();
    dirs[1] = w16_system_dir();
    for (d = 0; d < 2; d++) {
        int j = 0;
        for (i = 0; dirs[d][i] && j < max - 2; i++) out[j++] = dirs[d][i];
        out[j++] = '\\';
        for (i = 0; want[i] && j < max - 1; i++) out[j++] = want[i];
        out[j] = 0;
        if (vfs_stat(out, &e) == 0 && !(e.attr & 0x10)) return 1;
    }

    /*
     * **AND THE DIRECTORY OF THE PROGRAM ASKING**, which 3.1 searched
     * fourth. PowerPoint 4's POWERPNT.EXE is a loader that puts up a
     * splash and runs WinExec("PowerPnt.dll") - the real program,
     * beside it - and with the current directory elsewhere that was
     * "cannot locate one of its components".
     */
    {
        struct win16_ctx c;
        const char *mp;
        int j = 0, slash = -1;

        if (win16_context(&c) && c.ds && (mp = w16_module_path(c.ds))[0]) {
            for (i = 0; mp[i]; i++) if (mp[i] == '\\') slash = i;
            if (slash > 0) {
                for (i = 0; i <= slash && j < max - 1; i++) out[j++] = mp[i];
                for (i = 0; want[i] && j < max - 1; i++) out[j++] = want[i];
                out[j] = 0;
                if (vfs_stat(out, &e) == 0 && !(e.attr & 0x10)) return 1;
            }
        }
    }
    return 0;
}

static int ext_is(const char *path, const char *ext)
{
    int n = 0, i;

    while (path[n]) n++;
    if (n < 4 || path[n - 4] != '.') return 0;
    for (i = 1; i < 4; i++) {
        char a = path[n - 4 + i];
        if (a >= 'a' && a <= 'z') a = (char)(a - 32);
        if (a != ext[i - 1]) return 0;
    }
    return 1;
}

/* A field of a .PIF: fixed width, space or NUL padded. */
static void pif_field(const uint8_t *p, int at, int len, char *out, int max)
{
    int n = 0, i;

    for (i = 0; i < len && n < max - 1 && p[at + i]; i++) out[n++] = (char)p[at + i];
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}

/*
 * **A DOS PROGRAM GOES TO A DOS BOX**, which is what 3.1's WinExec did
 * with one: a .BAT, a .COM, an .EXE whose header has no Windows part
 * after it, and a .PIF, which names one. Each runs in an MS-DOS Prompt
 * window of its own (dosprompt_run), from its own directory - a game
 * reads its data from beside itself - and the window closes when it
 * ends, as _DEFAULT.PIF's "Close Window on Exit" said, or as the .PIF
 * says. Answers what WinExec answers, or -1 for "not a DOS program".
 */
static int dos_program(const char *path, const char *args,
                       const uint8_t *image, uint32_t size)
{
    char prog[VFS_MAX_PATH], dir[VFS_MAX_PATH], title[40], parms[80];
    const char *name = path;
    int i, close_after = 1;

    for (i = 0; path[i]; i++) if (path[i] == '\\' || path[i] == ':') name = path + i + 1;

    if (ext_is(path, "PIF")) {
        /* the DOS header's own fields - see pifedit.c, which writes them */
        if (size < 0x171) return 11;
        pif_field(image, 0x24, 63, prog, (int)sizeof(prog));
        pif_field(image, 0x65, 64, dir, (int)sizeof(dir));
        pif_field(image, 0xA5, 64, parms, (int)sizeof(parms));
        pif_field(image, 0x02, 30, title, (int)sizeof(title));
        close_after = (image[0x63] & 0x10) != 0;
        if (!prog[0]) return 2;
        {
            /* the program as WinExec would find it, so a bare name works */
            char found[VFS_MAX_PATH], tmp[VFS_MAX_PATH];
            const char *r = dos_resolve(prog, tmp, (int)sizeof(tmp));
            struct vfs_dirent e;

            if (vfs_stat(r, &e) != 0 && !exec_find(prog, found, (int)sizeof(found)))
                return 2;
            if (vfs_stat(r, &e) == 0) {
                for (i = 0; r[i] && i < (int)sizeof(prog) - 1; i++) prog[i] = r[i];
                prog[i] = 0;
            } else {
                for (i = 0; found[i] && i < (int)sizeof(prog) - 1; i++) prog[i] = found[i];
                prog[i] = 0;
            }
        }
        if (args && args[0]) {
            for (i = 0; args[i] && i < (int)sizeof(parms) - 1; i++) parms[i] = args[i];
            parms[i] = 0;
        }
        if (!dir[0]) {
            int slash = -1;
            for (i = 0; prog[i]; i++) if (prog[i] == '\\') slash = i;
            for (i = 0; i < slash; i++) dir[i] = prog[i];
            dir[slash > 0 ? slash : 0] = 0;
        }
        if (!title[0]) {
            for (i = 0; name[i] && i < (int)sizeof(title) - 1; i++) title[i] = name[i];
            title[i] = 0;
        }
        kprintf("exec: %s is a PIF for %s\n", path, prog);
        return dosprompt_run(prog, parms, dir, title, close_after) == 0 ? 33 : 8;
    }

    if (ext_is(path, "EXE")) {
        uint32_t ne;

        if (size < 64 || image[0] != 'M' || image[1] != 'Z') return -1;
        ne = (uint32_t)image[0x3C] | ((uint32_t)image[0x3D] << 8)
           | ((uint32_t)image[0x3E] << 16) | ((uint32_t)image[0x3F] << 24);
        /* a new-style header is announced by a relocation table at 40h or
           beyond; a Windows one says NE there, Win32 PE - both not ours */
        if (image[0x18] >= 0x40 && ne + 2 <= size
            && ((image[ne] == 'N' && image[ne + 1] == 'E')
                || (image[ne] == 'P' && image[ne + 1] == 'E')))
            return -1;
    } else if (!ext_is(path, "COM") && !ext_is(path, "BAT"))
        return -1;

    for (i = 0; path[i] && i < (int)sizeof(dir) - 1; i++) dir[i] = path[i];
    dir[name - path > 0 ? (int)(name - path) - 1 : 0] = 0;
    if (dir[0] && dir[1] == ':' && !dir[2]) { dir[2] = '\\'; dir[3] = 0; }
    for (i = 0; name[i] && i < (int)sizeof(title) - 1; i++)
        title[i] = (name[i] >= 'a' && name[i] <= 'z') ? (char)(name[i] - 32) : name[i];
    title[i] = 0;
    kprintf("exec: %s is a DOS program, run in a DOS box\n", path);
    return dosprompt_run(path, args, dir, title, close_after) == 0 ? 33 : 8;
}

/* The whole file, which the loader keeps for as long as the module runs:
   its resources are read out of the image rather than off the disk. */
static uint8_t *exec_read(const char *path, uint32_t *size)
{
    return vfs_read_all(path, 16u * 1024 * 1024, size, 1);
}

/*
 * **WinExec TAKES A COMMAND LINE, NOT A FILENAME**, and that is the
 * whole of how a program is told which file to open: `notepad.exe
 * README.TXT` starts NOTEPAD with README.TXT as its argument, and the
 * argument reaches it through the PSP that InitTask hands back. It had
 * been read here as a filename since 16.7, which was enough while every
 * program this could start took none.
 *
 * The split is at the first space, and what is in front of it is the
 * module. Quoting is not handled because DOS did not handle it either -
 * a path with a space in it could not be typed at a command line in
 * 1993 and cannot be typed at this one.
 */
/*
 * The task is over, so everything it owned goes - its windows, its
 * classes and its timers. Without this the shell goes on routing
 * messages to a window procedure in a module that has stopped, which is
 * the leak 16.4 found and fixed for the boot path. Run on the task's own
 * context, while it still holds the processor, because destroying a
 * window sends it messages and its procedure has to run somewhere.
 */
static void finish(struct job *j, DWORD r)
{
    toolhelp_notify(NFY_EXITTASK, r & 0xFFu);
    win_task_ended(j->task);
    toolhelp_task_ended(j->task);
    ne_unload(&j->mod);
    profile_flush();                /* what it wrote, on the disk */
    if (j->owned) kfree(j->owned);
    kprintf("exec: \"%s\" exited with %u\n", j->file, (uint32_t)(r & 0xFFFF));
    task_free(j->task);
    kfree(j);
}

/* What a context of its own runs: the program, and then its ending. */
static void body(void *arg)
{
    struct job *j = (struct job *)arg;

    finish(j, ne_run(&j->mod, j->task));
}

/*
 * **A WIN32 PROGRAM GETS A CONTEXT OF ITS OWN TOO**, which Win32s gave it
 * as a 16-bit task: its message loop hands the processor over at
 * GetMessage like any other program's, and the shell that started it goes
 * on answering its own windows meanwhile. See win32.c.
 */
struct pe_job {
    const uint8_t *image;
    uint8_t *owned;
    uint32_t size;
    int      task;
    char     file[VFS_MAX_PATH], path[VFS_MAX_PATH], args[128];
};

static void pe_body(void *arg)
{
    struct pe_job *j = (struct pe_job *)arg;
    uint32_t code = 0;

    win32_set_path(j->path[0] ? j->path : 0);
    if (win32_run(j->image, j->size, j->file, j->args, &code) != 0)
        code = 0xFFFFFFFFu;
    win32_set_path(0);
    win_task_ended(j->task);
    profile_flush();
    kprintf("exec: \"%s\" exited with %08x\n", j->file, code);
    task_free(j->task);
    if (j->owned) kfree(j->owned);
    kfree(j);
}

static int pe_start(const char *file, const char *path, const char *args,
                    const uint8_t *image, uint8_t *owned, uint32_t size)
{
    struct pe_job *j = (struct pe_job *)kalloc(sizeof(*j));
    int tid = j ? task_alloc(file) : 0, c, n;

    if (!tid) {
        if (j) kfree(j);
        if (owned) kfree(owned);
        return 8;                       /* not enough memory */
    }
    j->image = image;
    j->owned = owned;
    j->size = size;
    j->task = tid;
    for (n = 0; file[n] && n < (int)sizeof(j->file) - 1; n++) j->file[n] = file[n];
    j->file[n] = 0;
    for (n = 0; path[n] && n < (int)sizeof(j->path) - 1; n++) j->path[n] = path[n];
    j->path[n] = 0;
    for (n = 0; args[n] && n < (int)sizeof(j->args) - 1; n++) j->args[n] = args[n];
    j->args[n] = 0;
    kprintf("exec: starting Win32 program \"%s\" as task %d\n", file, tid);
    c = ctx_spawn(tid, j->args, pe_body, j);
    if (c < 0) {
        task_free(tid);
        if (owned) kfree(owned);
        kfree(j);
        return 8;
    }
    ctx_run(c);
    return 33;
}

/*
 * A boot module by its own name, or by the name a person types: any
 * case, and with the .EXE left off - which is how File - Run finds a
 * program on a disk too. "WCONTROL" is wcontrol.exe.
 */
static const uint8_t *boot_module(const char *file, uint32_t *size)
{
    const uint8_t *image = mod_image(file, size);
    char low[VFS_MAX_PATH];
    int k, ext = 0, sep = 0;

    if (image) return image;
    for (k = 0; file[k] && k < (int)sizeof(low) - 5; k++) {
        char ch = file[k];
        if (ch == '.') ext = 1;
        if (ch == '\\' || ch == ':' || ch == '/') sep = 1;
        low[k] = (ch >= 'A' && ch <= 'Z') ? (char)(ch + 32) : ch;
    }
    low[k] = 0;
    if (sep) return 0;
    if (!ext) { low[k++] = '.'; low[k++] = 'e'; low[k++] = 'x'; low[k++] = 'e'; low[k] = 0; }
    return mod_image(low, size);
}

int winexec_exists(const char *cmdline)
{
    char file[VFS_MAX_PATH], path[VFS_MAX_PATH];
    uint32_t size;
    int n = 0;

    if (!cmdline) return 0;
    while (cmdline[n] && cmdline[n] != ' ' && n < (int)sizeof(file) - 1) {
        file[n] = cmdline[n];
        n++;
    }
    file[n] = 0;
    if (!file[0]) return 0;
    return boot_module(file, &size) || exec_find(file, path, (int)sizeof(path));
}

/* A file name against NAME, without regard to case. */
static int name_is(const char *a, const char *name)
{
    while (*a && *name) {
        char x = *a++, y = *name++;

        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (x != y) return 0;
    }
    return !*a && !*name;
}

int WinExec(const char *cmdline, int show)
{
    const uint8_t *image;
    uint8_t *owned = NULL;
    uint32_t size;
    struct job *j;
    char file[VFS_MAX_PATH], path[VFS_MAX_PATH], saved[VFS_MAX_PATH];
    int bad, tid, told, sync, c;
    const char *args = "";
    int n = 0;
    WORD inst = 0;
    uint32_t t0 = timer_ms(), cmds0, ms0, cmds1, ms1;

    (void)show;
    blk_stats(&cmds0, NULL, &ms0);

    if (!cmdline) return 2;

    while (cmdline[n] && cmdline[n] != ' ' && n < (int)sizeof(file) - 1) {
        file[n] = cmdline[n];
        n++;
    }
    file[n] = 0;

    args = cmdline + n;
    while (*args == ' ') args++;

    /*
     * **A BOOT MODULE'S CHILD RUNS INSIDE THE CALL**, which is the only
     * case that still does: a boot module is a check, run on the shell's
     * context with a quit posted at it, and a child left running behind
     * it would be running under the next check. Everything else - the
     * shell, a program - gets the child beside it.
     */
    sync = ctx_cur() == 0 && task_cur() != 0;

    /*
     * **`regedit [/s] FILE.REG` IS THE REGISTRY'S OWN JOB**, as it is
     * the kernel's own database: a setup program runs it to merge its
     * file associations, and REGEDIT.EXE is a program no public image
     * carries. Anything else asked of REGEDIT goes to a REGEDIT there is.
     */
    {
        const char *b = file, *p;

        for (p = file; *p; p++)
            if (*p == '\\' || *p == ':' || *p == '/') b = p + 1;
        if (name_is(b, "REGEDIT") || name_is(b, "REGEDIT.EXE")) {
            const char *a = args;
            char reg[VFS_MAX_PATH];
            int k = 0;

            while ((a[0] == '/' || a[0] == '-') && a[1]) {
                a += 2;
                while (*a == ' ') a++;
            }
            while (a[k] && a[k] != ' ' && k < (int)sizeof(reg) - 1) {
                reg[k] = a[k];
                k++;
            }
            reg[k] = 0;
            if (k && reg_merge_file(reg) >= 0) return 33;
        }
    }

    path[0] = 0;
    image = boot_module(file, &size);
    if (!image && exec_find(file, path, (int)sizeof(path)))
        image = owned = exec_read(path, &size);
    if (!image) {
        kprintf("exec: no module called \"%s\"\n", file);
        return 2;                       /* ERROR_FILE_NOT_FOUND */
    }
    if (owned) kprintf("exec: \"%s\" from %s, %u bytes\n", file, path, size);
    if (owned) {
        int r = dos_program(path, args, image, size);

        if (r >= 0) {
            kfree(owned);
            return r;
        }
    }
    if (args[0]) kprintf("exec: \"%s\" with arguments \"%s\"\n", file, args);

    /* A Win32 program is Win32s's rather than the NE loader's. */
    if (win32_is_pe(image, size) && !sync)
        return pe_start(file, path, args, image, owned, size);

    j = (struct job *)kalloc(sizeof(*j));
    tid = j ? task_alloc(file) : 0;
    if (tid) task_time_from(tid, t0, cmds0, ms0);
    if (!tid) {
        if (j) kfree(j);
        if (owned) kfree(owned);
        return 8;                       /* not enough memory */
    }
    {
        uint8_t *z = (uint8_t *)j;
        uint32_t k;

        for (k = 0; k < sizeof(*j); k++) z[k] = 0;
    }
    j->owned = owned;
    j->task = tid;
    for (n = 0; file[n] && n < (int)sizeof(j->file) - 1; n++) j->file[n] = file[n];
    j->file[n] = 0;

    /*
     * Set BEFORE the module runs, because InitTask is the first thing
     * its runtime calls and the command line is one of the six values
     * that call answers with. A context of its own carries its own,
     * which is put back each time it is handed the processor.
     */
    if (sync) w16_set_cmdline(args);

    win16_reset_missing();

    /* Its libraries are looked for beside it as well - see nedll.c - and
       recorded as the new task's, which is why the task is current. */
    told = task_set(tid);
    ne_dll_task_dir(path[0] ? path : NULL, saved, (int)sizeof(saved));
    bad = ne_load(&j->mod, image, size) != 0;
    ne_dll_task_dir(saved[0] ? saved : NULL, NULL, 0);
    task_set(told);

    if (bad) {
        win16_report(file);
        ne_dll_task_ended(tid);
        task_free(tid);
        if (owned) kfree(owned);
        kfree(j);
        return 11;                      /* ERROR_BAD_FORMAT */
    }

    if (j->mod.dgroup >= 1 && j->mod.dgroup <= j->mod.nsegments)
        inst = j->mod.seg[j->mod.dgroup - 1].sel;

    /* A program off a disk is told where it is, which an installer
       needs: SETUP.EXE finds SETUP.LST beside itself that way. */
    if (owned && inst) w16_module_name(inst, path);

    if (win16_missing_count()) {
        /*
         * Surveyed and refused, for the reason the boot loop refuses:
         * a segment with an unwritten fixup in it is a far call to
         * nothing, and the report is worth more than the crash.
         */
        win16_report(file);
        kprintf("exec: \"%s\" not started, %d entry points short\n",
                file, win16_missing_count());
        ne_unload(&j->mod);
        ne_dll_task_ended(tid);
        task_free(tid);
        if (owned) kfree(owned);
        kfree(j);
        return 11;
    }

    blk_stats(&cmds1, NULL, &ms1);
    kprintf("exec: starting \"%s\" as task %d%s, loaded in %u ms, of "
            "which %u in %u disk commands\n", file, tid,
            sync ? ", inside the call" : "", (uint32_t)(timer_ms() - t0),
            ms1 - ms0, cmds1 - cmds0);

    /*
     * **THE TOOLHELP START NOTIFICATION HAS ITS MOMENT HERE**, and it
     * matters that it is here rather than anywhere inside the loader:
     * the live 16-bit context is still the CALLER's, because the child
     * has not started yet. A notification callback is 16-bit code that
     * needs a stack and its own data segment, and the caller's are the
     * only ones available. See toolhelp.c. The documented dwData is the
     * CS:IP the new task will begin at.
     */
    toolhelp_notify(NFY_STARTTASK, ((DWORD)j->mod.cs << 16) | j->mod.ip);

    if (sync) {
        finish(j, ne_run(&j->mod, tid));
        w16_set_cmdline("");
        return 33;
    }

    c = ctx_spawn(tid, args, body, j);
    if (c < 0) {
        ne_unload(&j->mod);
        ne_dll_task_ended(tid);
        task_free(tid);
        if (owned) kfree(owned);
        kfree(j);
        return 8;
    }

    /*
     * And it runs until it first gives the processor up - which is when
     * 3.1's WinExec returned, so a caller that goes on to look for the
     * child's window finds one.
     */
    ctx_run(c);

    /*
     * Above 31 means it started, which is the whole of what WinExec's
     * return value says; 3.1 answered the instance, and so does this.
     */
    return inst >= 32 ? inst : 33;
}
