# keyboard.spec - the KEYBOARD module, milestone 16.15.
#
# CHOSEN BY DEMAND, not by taste: of the entry points the twenty-four
# shipped applications still wanted and did not get, OemToAnsi was in
# thirteen of them and AnsiToOem in twelve - more than anything else in
# any module except USER's GetKeyState, which went in beside these
# because they are the same subsystem.
#
# The module has seventeen exports and these are the five anything
# imports. Inquire, Enable, Disable, ToAscii, SetSpeed and the rest are
# a driver's interface to USER rather than an application's to the
# system, and nothing among the twenty-four names one.
5   ANSITOOEM       pp    int    W16AnsiToOem
6   OEMTOANSI       pp    int    W16OemToAnsi
129 VKKEYSCAN       w     int    VkKeyScan
131 MAPVIRTUALKEY   ww    word   MapVirtualKey
#
# **MILESTONE 17.3 ADDED THIS ONE AND THE APPLICATION CHOSE IT**, which
# is the argument for writing these as Win16 binaries rather than as
# native C: nothing among the twenty-four imports GetKBCodePage, so no
# survey could have asked for it, and the Calculator's own C runtime
# wants it the moment that runtime has to format a double. 16.1's
# measurement answers which entry points the SHIPPED desktop needs; a
# program built here against the vendor's runtime answers which ones
# THAT needs, and the two sets are not the same.
132 GETKBCODEPAGE   -     word   W16GetKBCodePage
133 GETKEYNAMETEXT  dpi   int    W16GetKeyNameText
134 ANSITOOEMBUFF   ppw   int    W16AnsiToOemBuff
135 OEMTOANSIBUFF   ppw   int    W16OemToAnsiBuff
4   TOASCII         wwppw int    W16ToAscii
