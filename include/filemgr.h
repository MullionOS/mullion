#ifndef FILEMGR_H
#define FILEMGR_H

/* File Manager. Opened from Program Manager's Main group, the way it
   was, rather than created at boot. */
void filemgr_open(void);

/* A drive came or went: its windows closed if it went, and the drive
   box and bar filled again. */
void filemgr_drives_changed(void);

#endif
