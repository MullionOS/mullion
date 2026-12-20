# comdlg32.spec - Win32 COMDLG32 over the Win16 common dialogs, Win32s
# stage 3, in w32misc.c. See user32.spec for the format.
module COMDLG32

GetOpenFileNameA     4  W32GetOpenFileNameA
GetSaveFileNameA     4  W32GetSaveFileNameA
ChooseColorA         4  W32ChooseColorA
PrintDlgA            4  W32PrintDlgA
CommDlgExtendedError 0  W32CommDlgExtendedError

# ---- Photoshop's plug-ins, stage 5
GetFileTitleA       12  W32GetFileTitleA
