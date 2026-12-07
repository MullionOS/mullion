# commdlg.spec - the common dialogs.
#
# COMMDLG was a separate module in 3.x and is a separate one here, so a
# program importing from it resolves against the right name. What is in
# it is a REFUSAL rather than an implementation: every one of these is a
# modal dialog, which is milestone 16.8.
#
# **Returning FALSE is what the user pressing Cancel looks like**, and
# every caller of the era handled that - it is the ordinary outcome of
# offering somebody a font chooser. So a program runs and simply does
# not get a new font, rather than not running at all.
#
# **THE FILE DIALOG IS THE MOST-WANTED ENTRY POINT THIS KERNEL LACKED**:
# thirteen of the twenty-four shipped applications import
# GetOpenFileName and ten import GetSaveFileName. It is real rather than
# refused as of 16.17 - see commdlg.c - and it reads the actual VFS.
#
1   GETOPENFILENAME p     bool   W16GetOpenFileName
2   GETSAVEFILENAME p     bool   W16GetSaveFileName
26  COMMDLGEXTENDEDERROR -  dword  W16CommDlgExtendedError
27  GETFILETITLE    ppw   int    W16GetFileTitle

15  CHOOSEFONT      p     bool   W16ChooseFont

# Two more refusals, and they refuse different things: PrintDlg is
# printing, which is a non-goal; FindText is a modeless dialog that
# posts back to its owner, which is machinery nobody has written. Both
# answer the way Cancel answers. See win16shell.c.
11  FINDTEXT        p     word   W16FindText
20  PRINTDLG        p     bool   W16PrintDlg
