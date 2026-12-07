# ipp.spec - IPP, the driver of a printer on the network (19.3). WIN.INI
# names IPP as such a printer's driver, and a 3.1 program loads IPP.DRV by
# that name and asks it for the same four entry points as any driver, at
# the ordinals PSCRIPT.DRV exports them by. They are PDF's: every one is
# asked about a device by name, which says which printer. See prdlg.c.

13  DEVICEMODE          wwpp      void   W16PdfDeviceMode
90  EXTDEVICEMODE       wwpppppw  int    W16PdfExtDeviceMode
91  DEVICECAPABILITIES  ppwpp     dword  W16PdfDeviceCapabilities
93  ADVANCEDSETUPDIALOG wwpp      long   W16PdfAdvancedSetUpDialog
