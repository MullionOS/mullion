#ifndef TYPES_H
#define TYPES_H

typedef unsigned char      uint8_t;
typedef signed char        int8_t;
typedef unsigned short     uint16_t;
typedef signed short       int16_t;
typedef unsigned int       uint32_t;
typedef signed int         int32_t;
typedef unsigned long long uint64_t;
typedef signed long long   int64_t;
typedef unsigned int       size_t;

#define NULL ((void *)0)

/* Win16 types, kept with their original spellings so that code ported from
   the SDK headers reads the same way it did in 1993. */
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef uint8_t  BYTE;
typedef int16_t  INT16;
typedef uint16_t HANDLE16;
typedef uint32_t COLORREF;

/*
 * Win16 widths, which are not Win32's and matter: BOOL and UINT are 16 bits
 * here, WPARAM is a WORD and LPARAM a LONG. Code ported from the SDK that
 * quietly assumes 32-bit WPARAM will lose the high half of everything once
 * the thunks are real, so the narrow types are used from the start.
 */
typedef int16_t  BOOL;
typedef uint16_t UINT;
typedef int32_t  LONG;
typedef uint16_t WPARAM;
typedef int32_t  LPARAM;
typedef int32_t  LRESULT;
typedef uint16_t ATOM;

typedef char       *LPSTR;
typedef const char *LPCSTR;

typedef HANDLE16 HINSTANCE;
typedef HANDLE16 HMENU;
typedef HANDLE16 HICON;
typedef HANDLE16 HCURSOR;

#define TRUE  1
#define FALSE 0

typedef struct { int16_t x, y; } POINT;
typedef struct { int16_t left, top, right, bottom; } RECT;

/* The SDK's word-packing macros. Win16 returns pairs of values in a DWORD
   constantly: MoveTo's previous position, GetTextExtent's size, a mouse
   message's coordinates. */
#define MAKELONG(lo, hi) \
    ((DWORD)((WORD)(lo)) | ((DWORD)((WORD)(hi)) << 16))
#define LOWORD(l)  ((WORD)((DWORD)(l) & 0xFFFF))
#define HIWORD(l)  ((WORD)(((DWORD)(l) >> 16) & 0xFFFF))

#endif
