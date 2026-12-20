# advapi32.spec - the registry calls a Win32s program makes, over 3.1's
# one-tree database, Win32s stage 3, in w32misc.c. See user32.spec.
module ADVAPI32

RegOpenKeyExA       20  W32RegOpenKeyExA
RegQueryValueExA    24  W32RegQueryValueExA
RegCloseKey          4  W32RegCloseKey
