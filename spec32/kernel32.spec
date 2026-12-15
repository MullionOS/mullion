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
