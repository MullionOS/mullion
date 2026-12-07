# ver.spec - VER.DLL, written here for Office 4.2's MSSETUP.DLL.
#
# The four MSSETUP imports, which are also the four any installer of the
# era used: how large a file's version resource is, a copy of it, a
# value out of it, and where a new copy of the file should go. The other
# two - GetFileResource and its size -
# are absent rather than stubbed until something asks. See ver.c.

6   GETFILEVERSIONINFOSIZE  pp        dword  W16GetFileVersionInfoSize
7   GETFILEVERSIONINFO      pddp      bool   W16GetFileVersionInfo
8   VERFINDFILE             wppppppp  word   W16VerFindFile
11  VERQUERYVALUE           pppp      bool   W16VerQueryValue
9   VERINSTALLFILE          wppppppp  dword  W16VerInstallFile
10  VERLANGUAGENAME         wpw       word   W16VerLanguageName
