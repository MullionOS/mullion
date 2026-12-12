#ifndef WIN311_WIN16KERNEL_H
#define WIN311_WIN16KERNEL_H

#include "types.h"

/*
 * The KERNEL side of the Win16 API: what a program calls before its own
 * code runs, and the heap it allocates out of afterwards.
 *
 * See win16kernel.c. The one thing worth knowing from outside is that a
 * LOCAL heap belongs to a segment rather than to the kernel - LocalAlloc
 * takes no heap argument because the heap is whichever one DS names -
 * so the loader has to say where each one is.
 */

void w16_kernel_init(void);

/*
 * Where this system lives, and the two files in it a program reads.
 * **ONE ANSWER RATHER THAN A SECOND SPELLING**: 16.21 found what two
 * copies of the Windows directory cost when a program asked for the
 * directory AND read the profile, and these exist so that 16.29's
 * `[MCI Extensions]` lookup opens the same WIN.INI `GetProfileString`
 * does.
 */
const char *w16_windows_dir(void);
const char *w16_system_dir(void);
const char *w16_win_ini(void);
const char *w16_system_ini(void);

/*
 * Told by the loader, which is the only thing that knows where a
 * module's static data ends and the space its header asked for begins.
 * `base` is the offset within the segment and `size` the bytes the NE
 * header reserved.
 */
/* Milestone 16.24: what a library asks for. */
BOOL  W16LocalInit(WORD seg, WORD start, WORD end);
DWORD W16GlobalWire(WORD handle);
BOOL  W16GlobalUnWire(WORD handle);
WORD  W16GetCurrentTask(void);
WORD  w16_task_of(WORD instance);
WORD  w16_instance_of_task(WORD task);

/* MakeProcInstance's thunks for an instance whose task has ended,
   released; how many. */
int   w16_proc_task_ended(WORD inst);
void  W16Yield(void);

int  w16_heap_register(uint16_t dgroup_sel, uint16_t base, uint16_t size,
                       uint16_t top);

/* And give it back, which is what ne_unload does when a task ends. */
void w16_heap_release(uint16_t dgroup_sel);

/*
 * The path a module was loaded from, for GetModuleFileName. A boot
 * module has no path, so this answers with the name the loader knows.
 */
const char *w16_module_path(uint16_t inst);
void        w16_module_name(uint16_t dgroup_sel, const char *name);

/* And the slot back when the module has finished, because the table is
   keyed by a selector and selectors are reused. See win16kernel.c. */
void        w16_module_gone(uint16_t dgroup_sel);

/* What the program about to run was asked to do, as the PASCAL string
   at the PSP's offset 0x80. WinExec splits it off the command line. */
void        w16_set_cmdline(const char *args);

/*
 * A block in the RUNNING TASK's own local heap holding `text`, and the
 * way back from a handle to the bytes. What EM_GETHANDLE and
 * EM_SETHANDLE are: a local handle is an offset into whichever segment
 * DS names, so the block has to be in the program's own DGROUP.
 */
WORD        w16_local_dup(const char *text, int len);
char       *w16_local_ptr(WORD handle);

/* The three loadable-library entry points, which answer for the modules
   this kernel already provides. See win16kernel.c for what the shipped
   desktop actually asks LoadLibrary for. */
WORD        W16LoadLibrary(DWORD lpname);
void        W16FreeLibrary(WORD lib);
WORD        W16GetModuleHandle(DWORD lpname);
WORD        w16_module_handle(const char *name);
WORD        W16PatchCodeHandle(WORD hseg);
WORD        W16SelectorAccessRights(WORD sel, WORD op, WORD rights);
DWORD       W16GetProcAddress(WORD module, DWORD nameref);

/*
 * The global heap, for the callers inside the kernel that own memory a
 * program gave them or have to hand a program memory it can reach.
 *
 * The clipboard was the first: SetClipboardData takes ownership of a
 * handle and EmptyClipboard is what frees it, so clipboard.c has to be
 * able to free a global block it did not allocate. `mmio.c` is the
 * second and wants the other direction - a file's buffer has to BE a
 * Win16 block, because `mmioGetInfo` hands the program a far pointer
 * into it - which is also why it needs the reallocation: a memory file
 * that grows moves, and a new handle is what says so.
 *
 * Nothing else in the kernel should want these.
 */
WORD  W16GlobalAlloc(WORD flags, DWORD bytes);
DWORD W16GlobalLock(WORD handle);
BOOL  W16GlobalUnlock(WORD handle);
void  W16GlobalFix(WORD handle);
uint32_t w16_global_reach(DWORD far);
BOOL  W16GlobalUnfix(WORD handle);
DWORD W16GlobalSize(WORD handle);
WORD  W16GlobalFree(WORD handle);
void  w16_export_rombios(void);

/* The generic thunks a 1994 Setup probes for - see win16misc.c. */
DWORD W16LoadLibraryEx32W(DWORD lpname, DWORD hfile, DWORD flags);
DWORD W16FreeLibrary32W(DWORD hmod);
DWORD W16GetProcAddress32W(DWORD hmod, DWORD lpname);
DWORD W16GetVDMPointer32W(DWORD lp, WORD mode);
DWORD W16CallProc32W(DWORD a, DWORD b, DWORD c);
WORD  W16GlobalReAlloc(WORD handle, DWORD bytes, WORD flags);
WORD  W16GlobalFlags(WORD handle);

/* A grown block keeps its handle - see GlobalReAlloc. */
void  global_selftest(void);

#endif
