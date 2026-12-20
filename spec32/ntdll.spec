# ntdll.spec - the one NTDLL call a Win32s program's C runtime imports:
# RtlUnwind, the other half of a structured exception's dispatch. See
# user32.spec for the format.
module NTDLL

RtlUnwind                   16  W32RtlUnwind
