# kernel32.spec - Win32 KERNEL32 entry points. See user32.spec for the
# format. Stage 2 is what Open Watcom's C runtime asks for before WinMain
# runs, and what the Photoshop disc's own C runtimes ask for; the
# handlers are in w32kernel.c.
module KERNEL32

# ---- the process
ExitProcess                  4  W32ExitProcess
ExitThread                   4  W32ExitThread
GetVersion                   0  W32GetVersion
GetLastError                 0  W32GetLastError
SetLastError                 4  W32SetLastError
GetCurrentProcess            0  W32GetCurrentProcess
GetCurrentThread             0  W32GetCurrentThread
GetCurrentProcessId          0  W32GetCurrentProcessId
GetCurrentThreadId           0  W32GetCurrentThreadId
CreateThread                24  W32CreateThread
ResumeThread                 4  W32ResumeThread
GetCommandLineA              0  W32GetCommandLineA
GetCommandLineW              0  W32GetCommandLineW
SetEnvironmentVariableA      8  W32SetEnvironmentVariableA

# ---- modules
GetModuleHandleA             4  W32GetModuleHandleA
LoadLibraryA                 4  W32LoadLibraryA
FreeLibrary                  4  W32FreeLibrary
GetProcAddress               8  W32GetProcAddress
GetModuleFileNameA          12  W32GetModuleFileNameA
GetModuleFileNameW          12  W32GetModuleFileNameW

# ---- memory
VirtualAlloc                16  W32VirtualAlloc
VirtualFree                 12  W32VirtualFree
VirtualQuery                12  W32VirtualQuery

# ---- thread-local storage and synchronisation
TlsAlloc                     0  W32TlsAlloc
TlsFree                      4  W32TlsFree
TlsGetValue                  4  W32TlsGetValue
TlsSetValue                  8  W32TlsSetValue
InitializeCriticalSection    4  W32InitializeCriticalSection
DeleteCriticalSection        4  W32DeleteCriticalSection
EnterCriticalSection         4  W32EnterCriticalSection
LeaveCriticalSection         4  W32LeaveCriticalSection
CreateEventA                16  W32CreateEventA

# ---- exceptions
SetUnhandledExceptionFilter  4  W32SetUnhandledExceptionFilter
UnhandledExceptionFilter     4  W32UnhandledExceptionFilter

# ---- the console, which Win32s did not have
GetStdHandle                 4  W32GetStdHandle
SetStdHandle                 8  W32SetStdHandle
SetConsoleCtrlHandler        8  W32SetConsoleCtrlHandler
GetConsoleMode               8  W32GetConsoleMode
SetConsoleMode               8  W32SetConsoleMode
ReadConsoleInputA           16  W32ReadConsoleInputA
WriteConsoleA               20  W32WriteConsoleA

# ---- files
CreateFileA                 28  W32CreateFileA
CloseHandle                  4  W32CloseHandle
ReadFile                    20  W32ReadFile
WriteFile                   20  W32WriteFile
SetFilePointer              16  W32SetFilePointer
FlushFileBuffers             4  W32FlushFileBuffers
GetFileType                  4  W32GetFileType
DeleteFileA                  4  W32DeleteFileA

# ---- code pages
GetACP                       0  W32GetACP
GetOEMCP                     0  W32GetOEMCP
GetCPInfo                    8  W32GetCPInfo
MultiByteToWideChar         24  W32MultiByteToWideChar
WideCharToMultiByte         32  W32WideCharToMultiByte

# ---- what the Photoshop disc's MSVCRT10 and CRTDLL ask beyond that,
# ---- in w32kernel2.c
GetProcessHeap               0  W32GetProcessHeap
HeapCreate                  12  W32HeapCreate
HeapDestroy                  4  W32HeapDestroy
HeapAlloc                   12  W32HeapAlloc
HeapFree                    12  W32HeapFree
HeapReAlloc                 16  W32HeapReAlloc
HeapSize                    12  W32HeapSize
GetSystemTime                4  W32GetSystemTime
GetLocalTime                 4  W32GetLocalTime
SetLocalTime                 4  W32SetLocalTime
FileTimeToSystemTime         8  W32FileTimeToSystemTime
SystemTimeToFileTime         8  W32SystemTimeToFileTime
GetTimeZoneInformation       4  W32GetTimeZoneInformation
GetTickCount                 0  W32GetTickCount
Sleep                        4  W32Sleep
GetEnvironmentStrings        0  W32GetEnvironmentStrings
GetStartupInfoA              4  W32GetStartupInfoA
SetErrorMode                 4  W32SetErrorMode
Beep                         8  W32Beep
FatalAppExitA                8  W32FatalAppExitA
CreateProcessA              40  W32CreateProcessA
GetExitCodeProcess           8  W32GetExitCodeProcess
CreatePipe                  16  W32CreatePipe
DuplicateHandle             28  W32DuplicateHandle
WaitForSingleObject          8  W32WaitForSingleObject
GetNumberOfConsoleInputEvents 8 W32GetNumberOfConsoleInputEvents
PeekConsoleInputA           16  W32PeekConsoleInputA
ReadConsoleA                20  W32ReadConsoleA
RaiseException              16  W32RaiseException
GetCurrentDirectoryA         8  W32GetCurrentDirectoryA
SetCurrentDirectoryA         4  W32SetCurrentDirectoryA
GetFullPathNameA            16  W32GetFullPathNameA
CreateDirectoryA             8  W32CreateDirectoryA
RemoveDirectoryA             4  W32RemoveDirectoryA
MoveFileA                    8  W32MoveFileA
CopyFileA                   12  W32CopyFileA
GetFileAttributesA           4  W32GetFileAttributesA
SetFileAttributesA           8  W32SetFileAttributesA
GetDriveTypeA                4  W32GetDriveTypeA
GetLogicalDrives             0  W32GetLogicalDrives
GetDiskFreeSpaceA           20  W32GetDiskFreeSpaceA
FindFirstFileA               8  W32FindFirstFileA
FindNextFileA                8  W32FindNextFileA
FindClose                    4  W32FindClose
GetStringTypeW              16  W32GetStringTypeW
LCMapStringW                24  W32LCMapStringW
CompareStringW              24  W32CompareStringW
IsValidCodePage              4  W32IsValidCodePage
GetUserDefaultLCID           0  W32GetUserDefaultLCID
GetLocaleInfoW              16  W32GetLocaleInfoW
GetFileInformationByHandle   8  W32GetFileInformationByHandle
SetEndOfFile                 4  W32SetEndOfFile
SetFileTime                 16  W32SetFileTime
LockFile                    20  W32LockFile
UnlockFile                  20  W32UnlockFile
# early NT exported it from KERNEL32 as well as NTDLL, and MSVCRT10 takes
# it from here
RtlUnwind                   16  W32RtlUnwind

# ---- what Photoshop 3 and its libraries ask beyond the C runtimes, in
# ---- w32kernel3.c and w32res.c
GlobalAlloc                  8  W32GlobalAlloc
GlobalReAlloc               12  W32GlobalReAlloc
GlobalFree                   4  W32GlobalFree
GlobalLock                   4  W32GlobalLock
GlobalUnlock                 4  W32GlobalUnlock
GlobalHandle                 4  W32GlobalHandle
GlobalSize                   4  W32GlobalSize
GlobalMemoryStatus           4  W32GlobalMemoryStatus
lstrlenA                     4  W32lstrlenA
lstrcpyA                     8  W32lstrcpyA
lstrcatA                     8  W32lstrcatA
lstrcmpA                     8  W32lstrcmpA
lstrcmpiA                    8  W32lstrcmpiA
MulDiv                      12  W32MulDiv
GetWindowsDirectoryA         8  W32GetWindowsDirectoryA
GetTempPathA                 8  W32GetTempPathA
GetPrivateProfileStringA    24  W32GetPrivateProfileStringA
GetProfileStringA           20  W32GetProfileStringA
GetPrivateProfileIntA       16  W32GetPrivateProfileIntA
GetProfileIntA              12  W32GetProfileIntA
WritePrivateProfileStringA  16  W32WritePrivateProfileStringA
WriteProfileStringA         12  W32WriteProfileStringA
_lopen                       8  W32_lopen
_lcreat                      8  W32_lcreat
_lread                      12  W32_lread
_lwrite                     12  W32_lwrite
_llseek                     12  W32_llseek
_lclose                      4  W32_lclose
OpenFile                    12  W32OpenFile
GetFileSize                  8  W32GetFileSize
GetFileTime                 16  W32GetFileTime
CompareFileTime              8  W32CompareFileTime
FileTimeToLocalFileTime      8  W32FileTimeToLocalFileTime
FileTimeToDosDateTime       12  W32FileTimeToDosDateTime
GetVolumeInformationA       32  W32GetVolumeInformationA
SetEvent                     4  W32SetEvent
ResetEvent                   4  W32ResetEvent
TerminateThread              8  W32TerminateThread
DebugBreak                   0  W32DebugBreak
LoadLibraryW                 4  W32LoadLibraryW
FindResourceA               12  W32FindResourceA
LoadResource                 8  W32LoadResource
LockResource                 4  W32LockResource
FreeResource                 4  W32FreeResource
SizeofResource               8  W32SizeofResource
EnumResourceNamesA          16  W32EnumResourceNamesA
UTRegister                  28  W32UTRegister
UTUnRegister                 4  W32UTUnRegister

# ---- Photoshop's plug-ins, stage 5
GetSystemInfo                4  W32GetSystemInfo
OutputDebugStringA           4  W32OutputDebugStringA
WaitForMultipleObjects      16  W32WaitForMultipleObjects
CreateSemaphoreA            16  W32CreateSemaphoreA
ReleaseSemaphore            12  W32ReleaseSemaphore
CreateFileMappingA          24  W32CreateFileMappingA
MapViewOfFile               20  W32MapViewOfFile
UnmapViewOfFile              4  W32UnmapViewOfFile
IsBadReadPtr                 8  W32IsBadReadPtr
IsBadWritePtr                8  W32IsBadWritePtr
IsBadHugeReadPtr             8  W32IsBadReadPtr
IsBadHugeWritePtr            8  W32IsBadWritePtr
IsBadCodePtr                 4  W32IsBadCodePtr
IsBadStringPtrA              8  W32IsBadStringPtrA
InterlockedExchange          8  W32InterlockedExchange
