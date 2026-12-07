# pdf.spec - PDF, the PDF Printer's driver. WIN.INI names PDF as the
# printer's driver, and a 3.1 program loads PDF.DRV by that name and asks
# it for these four by name - at the ordinals PSCRIPT.DRV exports them by.
# See prdlg.c.

13  DEVICEMODE          wwpp      void   W16PdfDeviceMode
90  EXTDEVICEMODE       wwpppppw  int    W16PdfExtDeviceMode
91  DEVICECAPABILITIES  ppwpp     dword  W16PdfDeviceCapabilities
93  ADVANCEDSETUPDIALOG wwpp      long   W16PdfAdvancedSetUpDialog
