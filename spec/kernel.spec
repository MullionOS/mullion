# kernel.spec - the KERNEL entry points, milestone 16.2.
#
# This is the startup path. A program's own code has not run when these
# are called: it is the C runtime's prologue, which every compiler of
# the era emitted and every one of them emitted the same way, so a
# kernel that cannot answer them cannot start ANY shipped application
# whatever else it implements.
#
# Ordinals are Windows' own, out of the vendor's import library; see
# the note in spec/gdi.spec for why that is not a detail.

# ---- the local heap -------------------------------------------------
#
# LocalAlloc takes no heap argument because the heap is whichever one DS
# names - it lives inside the program's own automatic data segment, put
# there by the loader out of the size the NE header asked for. See
# win16kernel.c; that is also why a local handle is sixteen bits.
5   LOCALALLOC       ww    word   W16LocalAlloc
6   LOCALREALLOC     www   word   W16LocalReAlloc
7   LOCALFREE        w     word   W16LocalFree
8   LOCALLOCK        w     word   W16LocalLock
9   LOCALUNLOCK      w     bool   W16LocalUnlock
10  LOCALSIZE        w     word   W16LocalSize

# ---- starting, and yielding -----------------------------------------
3   GETVERSION       -     dword  Win16KernelGetVersion
30  WAITEVENT        w     void   Win16WaitEvent
49  GETMODULEFILENAME wpi  int    W16GetModuleFileName

# THE ONE ENTRY POINT THAT RETURNS SIX VALUES, which is what the `regs`
# return convention exists for: AX, CX, DX, ES:BX, SI and DI all carry
# something a C runtime immediately reads apart. See win16kernel.c.
91  INITTASK         -     regs   Win16InitTask

# ---- segments, milestone 16.3 ----------------------------------------
#
# Locking something that cannot move is a lock that has already
# succeeded: nothing here is ever discarded, because discarding bought
# room on a machine with a megabyte and the floor is now four gigabytes.
# See win16kernel.c - these are true answers rather than stubs.
23  LOCKSEGMENT      w     word   W16LockSegment
24  UNLOCKSEGMENT    w     word   W16UnlockSegment

# ---- the global heap, milestone 16.5 ---------------------------------
#
# A global allocation is its OWN SEGMENT, which is the whole difference
# from the local heap above: LocalAlloc carves a piece out of DGROUP and
# returns an offset, GlobalAlloc allocates memory the program has no
# selector for and has to make one. That is why GlobalLock returns a far
# pointer where LocalLock returns something already reachable.
#
# The handle IS the selector here. Windows made a moveable handle
# something else because it MOVED blocks; nothing here moves. See
# win16kernel.c.
15  GLOBALALLOC      wd    word   W16GlobalAlloc
16  GLOBALREALLOC    wdw   word   W16GlobalReAlloc
17  GLOBALFREE       w     word   W16GlobalFree
18  GLOBALLOCK       w     dword  W16GlobalLock
19  GLOBALUNLOCK     w     bool   W16GlobalUnlock
20  GLOBALSIZE       w     dword  W16GlobalSize
21  GLOBALHANDLE     w     dword  W16GlobalHandle
22  GLOBALFLAGS      w     word   W16GlobalFlags
25  GLOBALCOMPACT    d     dword  W16GlobalCompact

# ---- the rest of CLOCK's list, milestone 16.6 ------------------------
50  GETPROCADDRESS  wp    dword  W16GetProcAddress

# ---- a callback's data segment, milestone 16.8 -----------------------
#
# What a dialog procedure has to be passed through before it can be
# handed to DialogBox. See win16kernel.c: this is a PASS-THROUGH here,
# and the reason is structural rather than a shortcut.
51  MAKEPROCINSTANCE pw   dword  W16MakeProcInstance
52  FREEPROCINSTANCE p    void   W16FreeProcInstance
54  GETINSTANCEDATA www   word   W16GetInstanceData
57  GETPROFILEINT   ppi   word   W16GetProfileInt
58  GETPROFILESTRING ppppi int   W16GetProfileString
59  WRITEPROFILESTRING ppp bool  W16WriteProfileString
60  FINDRESOURCE    wpp   word   W16FindResource
61  LOADRESOURCE    ww    word   W16LoadResource
62  LOCKRESOURCE    w     dword  W16LockResource
63  FREERESOURCE    w     bool   W16FreeResource
88  LSTRCPY         pp    dword  W16lstrcpy
89  LSTRCAT         pp    dword  W16lstrcat
90  LSTRLEN         p     int    W16lstrlen
102 DOS3CALL        -     regs   Win16Dos3Call
127 GETPRIVATEPROFILEINT ppip word W16GetPrivateProfileInt
128 GETPRIVATEPROFILESTRING ppppip int W16GetPrivateProfileString
129 WRITEPRIVATEPROFILESTRING pppp bool W16WritePrivateProfileString
132 GETWINFLAGS     -     dword  W16GetWinFlags
131 GETDOSENVIRONMENT -   dword  W16GetDOSEnvironment
65  SIZEOFRESOURCE  ww    dword  W16SizeofResource

# ---- what a program says when it gives up, milestone 16.10 ------------
#
# **THE TWO FATAL ONES TAKE NO ARGUMENTS HERE AND DO IN REALITY.** They
# use the `regs` convention because ending a Win16 task means pointing
# CS:IP at the return stub, which needs the interrupt frame - and a
# `regs` handler is passed the frame instead of its arguments, so it
# reads them off the caller's stack itself, exactly as wsprintf does.
#
# That makes the generated `retf` zero where PASCAL would clean two
# bytes for FatalExit and six for FatalAppExit. It does not matter and
# it is worth saying why rather than leaving it to be noticed: the retf
# never executes, because the task has already been sent somewhere else.
1   FATALEXIT       -     regs   Win16FatalExit
115 OUTPUTDEBUGSTRING p   void   W16OutputDebugString
137 FATALAPPEXIT    -     regs   Win16FatalAppExit

# ---- THE FILE API, AT ITS REAL ORDINALS, milestone 16.13 --------------
#
# **THESE ARE NOT NEW.** Every one has been implemented in `dosfs.c`
# since milestone 11.6, and every one was reachable only through the
# WIN311 module - a module that exists nowhere outside this repository.
# So the whole Win16 file API has been invisible to every program
# Microsoft shipped, for the same reason and in the same way that the
# thirteen entry points "Measuring the Win16 API" found were: exposed
# under a name nobody asks for.
#
# 16.1 moved USER and GDI onto the vendor's ordinals and this was left
# behind, and nothing noticed because CLOCK, WINVER and CALC between
# them do not open a file. **OpenFile is the single most wanted entry
# point this kernel does not answer: seventeen of the twenty-four
# applications import it.** _lclose twelve, _lread and _llseek eleven,
# _lwrite ten, _lopen six.
#
# Not one line of new code - which is the measurement's real finding
# rather than a convenience. See "The file API nobody could reach".
74  OPENFILE        ppw   word    Win16OpenFile
81  _LCLOSE         w     word    Win16LClose
82  _LREAD          wpw   word    Win16LRead
83  _LCREAT         pw    word    Win16LCreat
84  _LLSEEK         wdw   dword   Win16LSeek
85  _LOPEN          pw    word    Win16LOpen
86  _LWRITE         wpw   word    Win16LWrite
136 GETDRIVETYPE    w     word    Win16GetDriveType

# ---- milestone 16.18 --------------------------------------------------

# No byte here is a lead byte, and that is a fact about the font rather
# than a simplification: the system font covers printable ASCII and
# nothing is two bytes. See win16kernel.c.
207 ISDBCSLEADBYTE  w     bool   W16IsDBCSLeadByte

# ---- milestone 16.19 --------------------------------------------------

# LoadLibrary answers for the modules this kernel already provides, and
# refuses the files that are not there - which is what the distribution
# actually asks it for. See win16kernel.c for the measurement.
95  LOADLIBRARY     p     word   W16LoadLibrary
96  FREELIBRARY     w     void   W16FreeLibrary
47  GETMODULEHANDLE p     word   W16GetModuleHandle

# Where the system is, which is a decision rather than a fact: nothing
# has ever installed this.
134 GETWINDOWSDIRECTORY pw word   W16GetWindowsDirectory
135 GETSYSTEMDIRECTORY  pw word   W16GetSystemDirectory

# A promise not to put up a dialog, kept by never having had one.
107 SETERRORMODE    w     word   W16SetErrorMode

# The most-wanted single entry point this kernel did not answer - seven
# of the twenty-four. A uUnique of zero asks for a free name AND creates
# the file; anything else builds a name and creates nothing.
97  GETTEMPFILENAME wpwp  int    W16GetTempFileName

# **NATIVE AND UNEXPOSED, WHICH COSTS A SPEC LINE.** WinExec has started
# programs from Program Manager since 16.7 and four of the twenty-four
# import it and could not reach it - the same finding 16.13 made about the
# whole file API, two milestones later and one entry point wide.
166 WINEXEC         pw    word   W16WinExec

# ---- what a library asks for, milestone 16.24 --------------------------
#
# LocalInit is how a DLL gets a heap, because the loader sets one up for
# an application and a library's is not necessarily its own DGROUP.
# GlobalWire is GlobalLock on a system where nothing moves - the same
# true answer LockSegment is, for the reason 16.3 records. And a TASK is
# not an INSTANCE, which is what GetCurrentTask exists to say.
4   LOCALINIT       www   bool  W16LocalInit
111 GLOBALWIRE      w     dword W16GlobalWire
112 GLOBALUNWIRE    w     bool  W16GlobalUnWire
36  GETCURRENTTASK  -     word  W16GetCurrentTask

# ---- the KERNEL tail, milestone 16.25 ----------------------------------
#
# Every one of these is a true answer rather than a stub, and most of
# them are true BECAUSE of a decision this project already took:
# nothing moves, nothing is discarded, and a local handle is its own
# offset. See win16kernel.c, where each says which decision it inherits.
11  LOCALHANDLE      w     word  W16LocalHandle
121 LOCALSHRINK      ww    word  W16LocalShrink
13  LOCALCOMPACT     w     word  W16LocalCompact
164 GLOBALLRUNEWEST  w     word  W16GlobalLRUNewest
163 GLOBALLRUOLDEST  w     word  W16GlobalLRUOldest
169 GETFREESPACE     w     dword W16GetFreeSpace
152 GETNUMTASKS      -     word  W16GetNumTasks

# A resource read off the disk, which there is no file handle for: a
# boot module has no file and a loaded one is already entirely in
# memory. Refusing is what makes the caller take FindResource, which
# works.
64  ACCESSRESOURCE   ww    int   W16AccessResource
168 DIRECTRESALLOC   www   word  W16DirectResAlloc

# The count INCLUDES the terminator, so lstrcpyn with a count of one
# produces an empty string. A version that copied n characters and then
# terminated would write one byte past the caller's buffer every time.
353 LSTRCPYN         ppi   dword W16lstrcpyn

# The LOCAL atom table. The global half is USER's, and the split is not
# filing: a global atom outlives the task that made it.
70  ADDATOM          p     word  W16AddAtom
71  DELETEATOM       w     word  W16DeleteAtom
72  GETATOMNAME      wpi   word  W16GetAtomName
69  FINDATOM         p     word  W16FindAtom

# A request for a swap area over a system that never swaps has already
# succeeded, which is the answer 16.3 gave LockSegment for the same
# reason. See win16kernel.c.
106 SETSWAPAREASIZE  w   dword  Win16SetSwapAreaSize

# ---- what Paintbrush asks KERNEL, milestone 16.33 -------------------
#
# GlobalNotify is a promise over something that cannot happen - nothing
# here discards, which 16.3 settled - so it is recorded and never
# called. GetModuleUsage is the reference count LoadLibrary keeps.
# GetTempDrive answers a LETTER rather than a path, which is the whole
# of its interface.
154 GLOBALNOTIFY        p     void   W16GlobalNotify
48  GETMODULEUSAGE      w     word   W16GetModuleUsage
133 GETEXEPTR           w     word   W16GetExePtr
92  GETTEMPDRIVE        w     word   W16GetTempDrive

# ---- what Write asks KERNEL, milestone 16.37 ------------------------
#
# LocalHandleDelta is a knob over a handle table that does not exist
# here, because 16.2 settled that a local handle IS its offset - so it
# remembers the number and reports it, which is the answer 16.3 gave
# LockSegment and 16.26 gave SetSwapAreaSize. WRITE.EXE reaches it
# through GetProcAddress BY ORDINAL and calls the result without
# testing it, so a refusal is a far call to nothing.
310 LOCALHANDLEDELTA    w     word   W16LocalHandleDelta

# **17.9: DDEML's AND COMMCTRL's.** Yield has nobody to yield to under
# cooperative scheduling with one task; _DebugOutput is cdecl like
# wsprintf, so it is `regs` and its handler reads the caller's stack.
29  YIELD               -     void   W16Yield
328 _DEBUGOUTPUT        -     regs   Win16DebugOutput

# ---- for Office 4.2: Word 6 and OLE 2 ------------------------------
#
# Measured by neimports.py over the installed binaries; the handlers are
# in win16misc.c. The IsBad*Ptr family asks the descriptor and answers
# TRUE for BAD.
334 ISBADREADPTR        pw    bool   W16IsBadReadPtr
335 ISBADWRITEPTR       pw    bool   W16IsBadWritePtr
336 ISBADCODEPTR        p     bool   W16IsBadCodePtr
337 ISBADSTRINGPTR      pw    bool   W16IsBadStringPtr
346 ISBADHUGEREADPTR    pd    bool   W16IsBadHugeReadPtr
347 ISBADHUGEWRITEPTR   pd    bool   W16IsBadHugeWritePtr
348 HMEMCPY             ppl   void   W16hmemcpy
349 _HREAD              wpl   long   W16_hread
350 _HWRITE             wpl   long   W16_hwrite
320 ISTASK              w     bool   W16IsTask
150 DIRECTEDYIELD       w     void   W16DirectedYield
37  GETCURRENTPDB       -     word   W16GetCurrentPDB
103 NETBIOSCALL         -     regs   Win16NetBIOSCall
45  LOADMODULE          pp    word   W16LoadModule
199 SETHANDLECOUNT      w     word   W16SetHandleCount
46  FREEMODULE          w     bool   W16FreeModule
93  GETCODEHANDLE       p     word   W16GetCodeHandle

# ---- for Excel 5 and VBA --------------------------------------------
55  CATCH               p     regs   Win16Catch
56  THROW               pi    regs   Win16Throw
177 PRESTOCHANGOSELECTOR ww   word   W16PrestoChangoSelector
# A self-loading module's loader calls both: see selfload.c, where what
# they take was read off its own call sites.
110 PATCHCODEHANDLE     w     word   W16PatchCodeHandle
196 SELECTORACCESSRIGHTS www  word   W16SelectorAccessRights

# ---- the real File Manager, run as an instrument ---------------------
# See win16misc.c. __ROMBIOS is data, exported at init.
175 ALLOCSELECTOR       w     word   W16AllocSelector
176 FREESELECTOR        w     word   W16FreeSelector
170 ALLOCCSTODSALIAS    w     word   W16AllocCStoDSAlias
171 ALLOCDSTOCSALIAS    w     word   W16AllocDStoCSAlias
186 GETSELECTORBASE     w     dword  W16GetSelectorBase
187 SETSELECTORBASE     wd    word   W16SetSelectorBase
188 GETSELECTORLIMIT    w     dword  W16GetSelectorLimit
189 SETSELECTORLIMIT    wd    word   W16SetSelectorLimit
180 LONGPTRADD          dd    void   W16LongPtrAdd
184 GLOBALDOSALLOC      d     dword  W16GlobalDosAlloc
185 GLOBALDOSFREE       w     word   W16GlobalDosFree
130 FILECDR             p     bool   W16FileCDR

# ---- installers: the generic thunks a 1994 Setup probes for ----------
#
# Office 4.3's MSSETUP.DLL imports these four from KERNEL, BY NAME, to
# find out whether it runs under Windows NT's WOW or Windows 95, where a
# 16-bit program could call a 32-bit DLL. 3.1 had none of them, so this
# kernel refused the DLL as one import short and the Setup that loads it
# said "insufficient memory". The answer here is 3.1's in substance: no
# 32-bit library loads. The numbers only have to be unique - nothing on
# hand imports them by ordinal - and are where Windows 95 kept them, as
# recalled rather than measured. See win16misc.c.
513 LOADLIBRARYEX32W    pdd   dword  W16LoadLibraryEx32W
514 FREELIBRARY32W      d     dword  W16FreeLibrary32W
515 GETPROCADDRESS32W   dp    dword  W16GetProcAddress32W
516 GETVDMPOINTER32W    pw    dword  W16GetVDMPointer32W
517 CALLPROC32W         ddd   dword  W16CallProc32W

# ---- the real Print Manager, run as an instrument --------------------
76  DELETEPATHNAME      p     word   W16DeletePathname

# ---- the Visual Basic 3 runtime, December 2026 ----------------------
197 GLOBALFIX           w     void   W16GlobalFix
198 GLOBALUNFIX         w     bool   W16GlobalUnfix
