#ifndef VK_H
#define VK_H

/*
 * Virtual key codes, SDK spellings and values. Only the ones the PS/2
 * layer can currently produce are listed; the rest get added as the need
 * for them appears rather than transcribing the whole table up front.
 */

#define VK_CANCEL      0x03    /* Ctrl+Break, E0 46 */
#define VK_BACK        0x08
#define VK_TAB         0x09
#define VK_RETURN      0x0D
#define VK_SHIFT       0x10
#define VK_CONTROL     0x11
#define VK_MENU        0x12     /* Alt */
#define VK_PAUSE       0x13
#define VK_CAPITAL     0x14
#define VK_ESCAPE      0x1B
#define VK_SPACE       0x20
#define VK_PRIOR       0x21     /* Page Up   */
#define VK_NEXT        0x22     /* Page Down */
#define VK_END         0x23
#define VK_HOME        0x24
#define VK_LEFT        0x25
#define VK_UP          0x26
#define VK_RIGHT       0x27
#define VK_DOWN        0x28
#define VK_SNAPSHOT    0x2C     /* Print Screen */
#define VK_INSERT      0x2D
#define VK_DELETE      0x2E

/* 0x30-0x39 are '0'-'9' and 0x41-0x5A are 'A'-'Z', unchanged from ASCII. */

#define VK_NUMPAD0     0x60
#define VK_NUMPAD1     0x61
#define VK_NUMPAD2     0x62
#define VK_NUMPAD3     0x63
#define VK_NUMPAD4     0x64
#define VK_NUMPAD5     0x65
#define VK_NUMPAD6     0x66
#define VK_NUMPAD7     0x67
#define VK_NUMPAD8     0x68
#define VK_NUMPAD9     0x69
#define VK_MULTIPLY    0x6A
#define VK_ADD         0x6B
#define VK_SUBTRACT    0x6D
#define VK_DECIMAL     0x6E
#define VK_DIVIDE      0x6F

#define VK_F1          0x70
#define VK_F2          0x71
#define VK_F3          0x72
#define VK_F4          0x73
#define VK_F5          0x74
#define VK_F6          0x75
#define VK_F7          0x76
#define VK_F8          0x77
#define VK_F9          0x78
#define VK_F10         0x79
#define VK_F11         0x7A
#define VK_F12         0x7B

#define VK_NUMLOCK     0x90
#define VK_SCROLL      0x91

/* Layout-dependent keys. US values; the punctuation they carry is in the
   ASCII tables in ps2.c, not implied by the code itself. */
#define VK_OEM_1       0xBA     /* ; : */
#define VK_OEM_PLUS    0xBB     /* = + */
#define VK_OEM_COMMA   0xBC     /* , < */
#define VK_OEM_MINUS   0xBD     /* - _ */
#define VK_OEM_PERIOD  0xBE     /* . > */
#define VK_OEM_2       0xBF     /* / ? */
#define VK_OEM_3       0xC0     /* ` ~ */
#define VK_OEM_4       0xDB     /* [ { */
#define VK_OEM_5       0xDC     /* \ | */
#define VK_OEM_6       0xDD     /* ] } */
#define VK_OEM_7       0xDE     /* ' " */

#endif
