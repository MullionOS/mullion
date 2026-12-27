# pwrstat.spec - the PWRSTAT module, this project's own, milestone 40:
# what the Power applet in Control Panel asks about the battery, the AC
# adapter and the lid (power.h). 3.1's POWER.DRV asked the APM BIOS
# through its own driver; the ordinals are ours.

1   POWERSTATUS      -     dword  W16PowerStatus
