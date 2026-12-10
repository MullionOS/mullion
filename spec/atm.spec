# atm.spec - ATM, Adobe Type Manager's client interface, answered by this
# kernel rather than by Adobe's ATMSYS.DRV - see atm.c. The functions are
# found by NAME (ACROCORE asks GetProcAddress for each), so the ordinals
# are ours; how many words each takes was read off ACROCORE's call sites.

1   ATMISUP                -                  regs   W16Atm_ATMIsUp
2   ATMADDFONT             wwwwwwwww          regs   W16Atm_ATMAddFont
3   ATMBASEFILLEND         wwwww              regs   W16Atm_ATMBaseFillEnd
4   ATMBBOXBASEXYSHOWTEXT  wwwwwwwwwwwwwwwwww regs   W16Atm_ATMBBoxBaseXYShowText
5   ATMBEGINFONTCHANGE     -                  regs   W16Atm_ATMBeginFontChange
6   ATMCLEARALLFORCE       -                  regs   W16Atm_ATMClearAllForce
7   ATMDBENUMFONTS         wwwwwww            regs   W16Atm_ATMDBEnumFonts
8   ATMDBGETFONTINFO       wwwwwww            regs   W16Atm_ATMDBGetFontInfo
9   ATMFORCEFONTCHANGE     -                  regs   W16Atm_ATMForceFontChange
10  ATMENDFONTCHANGE       -                  regs   W16Atm_ATMEndFontChange
11  ATMENUMFONTS           wwwww              regs   W16Atm_ATMEnumFonts
12  ATMENUMMMFONTS         wwwwwww            regs   W16Atm_ATMEnumMMFonts
13  ATMFILLCLOSEPATH       -                  regs   W16Atm_ATMFillClosePath
14  ATMFILLCURVETO         wwwwww             regs   W16Atm_ATMFillCurveTo
15  ATMFILLEND             wwwww              regs   W16Atm_ATMFillEnd
16  ATMFILLGETCHARBBOX     wwwww              regs   W16Atm_ATMFillGetCharBBox
17  ATMFILLLINETO          ww                 regs   W16Atm_ATMFillLineTo
18  ATMFILLMOVETO          ww                 regs   W16Atm_ATMFillMoveTo
19  ATMFILLSTART           -                  regs   W16Atm_ATMFillStart
20  ATMFONTAVAILABLE       wwwwwwww           regs   W16Atm_ATMFontAvailable
21  ATMFONTSELECTED        w                  regs   W16Atm_ATMFontSelected
22  ATMFORCECREATE         -                  regs   W16Atm_ATMForceCreate
23  ATMFORCEDEFER          -                  regs   W16Atm_ATMForceDefer
24  ATMFORCEEXACTWIDTH     -                  regs   W16Atm_ATMForceExactWidth
25  ATMGETBUILDSTR         ww                 regs   W16Atm_ATMGetBuildStr
26  ATMGETFONTBBOX         www                regs   W16Atm_ATMGetFontBBox
27  ATMGETFONTINFO         wwwwwwwww          regs   W16Atm_ATMGetFontInfo
28  ATMGETFONTPATHS        wwwww              regs   W16Atm_ATMGetFontPaths
29  ATMGETFONTTYPE         wwwwwwww           regs   W16Atm_ATMGetFontType
30  ATMGETGLYPHLIST        wwwwww             regs   W16Atm_ATMGetGlyphList
31  ATMGETMENUNAME         wwwww              regs   W16Atm_ATMGetMenuName
32  ATMGETOUTLINE          wwwwwwwwwwwwww     regs   W16Atm_ATMGetOutline
33  ATMGETPOSTSCRIPTNAME   wwwww              regs   W16Atm_ATMGetPostScriptName
34  ATMGETVERSION          -                  regs   W16Atm_ATMGetVersion
35  ATMINSTALLSUBSTFONT    wwwww              regs   W16Atm_ATMInstallSubstFont
36  ATMMAKEPFM             wwwwwww            regs   W16Atm_ATMMakePFM
37  ATMMAKEPSS             wwwwwww            regs   W16Atm_ATMMakePSS
38  ATMMARKDC              wwwwww             regs   W16Atm_ATMMarkDC
39  ATMREMOVEFONT          wwww               regs   W16Atm_ATMRemoveFont
40  ATMREMOVESUBSTFONT     www                regs   W16Atm_ATMRemoveSubstFont
41  ATMSELECTENCODING      wwww               regs   W16Atm_ATMSelectEncoding
42  ATMSELECTOBJECT        wwwww              regs   W16Atm_ATMSelectObject
43  ATMSETDEFERSTATE       w                  regs   W16Atm_ATMSetDeferState
44  ATMSETFLAGS            ww                 regs   W16Atm_ATMSetFlags
45  ATMSETSUBSTSTATE       w                  regs   W16Atm_ATMSetSubstState
46  ATMXYSHOWTEXT          wwwwwwwwwwwww      regs   W16Atm_ATMXYShowText
47  ATMCLIENT              www                regs   W16Atm_ATMClient
