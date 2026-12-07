# shell.spec - SHELL.DLL.
#
# ShellAbout is the standard "About" box, which is a dialog and
# therefore 16.8. It is logged and reported as shown: a program calls it
# from a menu item and does nothing with the result.
#
# **DRAG AND DROP, WHICH LOOKED LIKE A SUBSYSTEM AND IS THREE SMALL
# FUNCTIONS.** These are SHELL.@9, @11 and @12 - three of the six
# entry points the most of the twenty-four want and could not get - and
# they read as numbers until 16.17, because the name table was generated
# out of windows.lib and SHELL is not in it.
#
9   DRAGACCEPTFILES wb    void   W16DragAcceptFiles
11  DRAGQUERYFILE   wwpw  word   W16DragQueryFile
12  DRAGFINISH      w     void   W16DragFinish
13  DRAGQUERYPOINT  wp    bool   W16DragQueryPoint

22  SHELLABOUT      wppw  int    W16ShellAbout

# ------------------------------------------------------------------
# THE REGISTRATION DATABASE, milestone 16.23.
#
# **THE REGISTRY IS SHELL.DLL'S FIRST SEVEN ORDINALS**, in the order
# below, which says what the library was built around: drag and drop
# arrived later at 9 to 13. Seven calls, one root, one unnamed string
# per key, and REG_SZ is the only type there is.
#
# An HKEY is a DWORD, so it is `d` rather than `w` - and the three
# calls that hand one back take a far pointer to write it through,
# which is why they are `ddp` rather than returning it.
# ------------------------------------------------------------------
1   REGOPENKEY      dpp    long  W16RegOpenKey
2   REGCREATEKEY    dpp    long  W16RegCreateKey
3   REGCLOSEKEY     d      long  W16RegCloseKey
4   REGDELETEKEY    dp     long  W16RegDeleteKey
5   REGSETVALUE     dpdpd  long  W16RegSetValue
6   REGQUERYVALUE   dppp   long  W16RegQueryValue
7   REGENUMKEY      ddpl   long  W16RegEnumKey

# ------------------------------------------------------------------
# **ShellExecute, WHICH WAS THE MOST-WANTED ENTRY POINT THIS KERNEL DID
# NOT ANSWER**, milestone 16.36. Six of the 245 binaries in the
# distribution import it and three of those are among the twenty-four;
# PROGMAN and WINFILE are two of the three, so this is a capability this
# project's own shell will want as well.
#
# It is 16.23's registry plus 16.7's WinExec, and the return value is
# SHARED with WinExec rather than merely similar: above 32 means it
# started, and the codes at or below it are WinExec's own. The vendor's
# 3.x shellapi.h adds only six of its own, numbered 26 to 31, which is
# what says the rest were meant to be read that way.
#
# **31 IS THE ONE THAT MATTERS.** PACKAGER's call site compares the
# result against 32 and then tests for 31 specifically, putting up a
# different message - so SE_ERR_NOASSOC is the one failure a 1993
# program distinguished, and it is exactly what an empty registry gives.
# ------------------------------------------------------------------
20  SHELLEXECUTE          wppppi word W16ShellExecute
21  FINDEXECUTABLE        ppp    word W16FindExecutable

# An icon out of a file that is not loaded and never will be, which is
# why 16.36 had to give neres.c an image-based finder. **An index of -1
# asks HOW MANY icons the file has** - the one thing about the call that
# cannot be guessed from its arguments, and exactly how PACKAGER uses it
# before looping over them.
34  EXTRACTICON           wpw    word W16ExtractIcon

# And the one the era's own SDK header does not declare at all: its shape
# was settled from PACKAGER's own pushes and the NT-era declaration,
# which agree. **BOTH OF ITS POINTERS ARE IN AND OUT** - given a document
# it finds the program that opens it and rewrites the caller's buffer.
36  EXTRACTASSOCIATEDICON wpp    word W16ExtractAssociatedIcon

# A variable's value out of the environment block, for the real File
# Manager run as an instrument.
38  FINDENVIRONMENTSTRING p      dword W16FindEnvironmentString
