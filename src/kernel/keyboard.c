/*
 * keyboard.c - the key state a program can ask about, and the KEYBOARD
 * module built on it.
 *
 * Milestone 16.15. `GetKeyState` is wanted by thirteen of the twenty-four
 * shipped applications, which is more than any other entry point this
 * kernel did not answer - and it is also the thing CLAUDE.md has recorded
 * three times as the reason Shift+Tab is missing rather than
 * approximated. One subsystem closes both.
 *
 * **THERE ARE TWO KEYBOARD STATES AND THE DIFFERENCE IS DOCUMENTED
 * BEHAVIOUR RATHER THAN A DETAIL.**
 *
 * `GetAsyncKeyState` asks about the hardware NOW. `GetKeyState` asks
 * about the keyboard as it was when the message being handled was taken
 * out of the queue - which is the question a program actually has. A
 * dialog receiving WM_KEYDOWN for Tab wants to know whether Shift was
 * held WHEN TAB WAS PRESSED; reading the live array instead answers
 * whether Shift is held now, and by the time a window procedure runs the
 * user may have let go of both.
 *
 * So there are two arrays. `ps2.c` owns the live one, because it is the
 * interrupt handler that sees the make and break codes. This file owns
 * the synchronous one, and `msgq.c` advances it as each key message
 * LEAVES the queue - which is exactly where Windows advanced its own,
 * and is why the two answers are allowed to differ.
 *
 * On a cooperatively scheduled system the window between them is small,
 * which is precisely what would have made a live-array implementation
 * look correct for a long time and then be wrong once under somebody's
 * fingers. It costs one array and one call to do it properly.
 *
 * **THE KEYBOARD MODULE IS THE OTHER HALF**, and it is mostly about a
 * code page this system does not have. See OemToAnsi below, where that
 * is a recorded decision rather than an omission.
 */

#include "keyboard.h"
#include "vk.h"
#include "ps2.h"
#include "win16.h"
#include "win16seg.h"
#include "serial.h"

/*
 * The state a message was posted under. Bit 7 is down and bit 0 is the
 * toggle, which is the layout GetKeyboardState hands to a caller - so
 * the array IS what that call returns rather than something converted
 * into it.
 */
static uint8_t g_sync[256];

void kbd_init(void)
{
    int i;

    for (i = 0; i < 256; i++) g_sync[i] = 0;
}

/*
 * **ONLY THE THREE LOCKING KEYS HAVE A TOGGLE**, and the toggle flips on
 * the press rather than on the release - which is what makes a program
 * that reads it during WM_KEYDOWN see the state the keystroke produced
 * rather than the one before it.
 */
static int locking(WORD vk)
{
    return vk == VK_CAPITAL || vk == VK_NUMLOCK || vk == VK_SCROLL;
}

void kbd_sync_key(WORD vk, int down)
{
    if (vk > 255) return;

    if (down) {
        if (locking(vk) && !(g_sync[vk] & 0x80)) g_sync[vk] ^= 0x01;
        g_sync[vk] |= 0x80;
    } else {
        g_sync[vk] &= (uint8_t)~0x80;
    }
}

/* ------------------------------------------------------------------ */

int GetKeyState(int vk)
{
    if (vk < 0 || vk > 255) return 0;

    /*
     * The high bit of a SIGNED SHORT, because that is what a 1993
     * program tests: `if (GetKeyState(VK_SHIFT) < 0)` is the idiom, and
     * it only works if the value comes back with 0x8000 set in sixteen
     * bits. The thunk narrows this to a word, so 0xFF80 would be wrong
     * where 0x8000 is right.
     */
    /*
     * **AND SIGNED HERE, NOT ONLY AT THE THUNK.** 0x8000 in a C int is a
     * positive number, so every NATIVE caller writing the idiom above
     * read "up" for ever: Program Manager's Shift+F4 and Shift+F5 never
     * tiled or cascaded, and the dialog manager's Shift+Tab - recorded
     * as working since 16.15 - always went forwards. Invisible because
     * the boot arrangement is already cascaded and a Tab still moves.
     * Found in 17.9 by a Recorder macro playing Shift+F4 into Program
     * Manager, which received it, focused, and did nothing. The thunk
     * narrows to the same sixteen bits as before.
     */
    return (int)(int16_t)(((g_sync[vk] & 0x80) ? 0x8000 : 0)
                          | (g_sync[vk] & 0x01));
}

/*
 * And this one asks the hardware. It is a different question and it is
 * the one a game asks in its idle loop, because a game does not want to
 * wait for a message to find out that a key is still held.
 */
int GetAsyncKeyState(int vk)
{
    if (vk < 0 || vk > 255) return 0;
    /* High bit down now, low bit pressed since the last time this was
       asked - which asking clears. */
    return (int)(int16_t)((ps2_key_down(vk) ? 0x8000 : 0)
                          | ps2_key_pressed_since(vk));
}

/*
 * The synchronous state against arithmetic, which is what 17.9 found
 * wrong: a key down has to read as NEGATIVE to a native caller and as
 * 0x8000 to a 16-bit one, which are the same sixteen bits and two
 * different C answers. The whole array is put back afterwards, because a
 * boot check must not leave a key held.
 */
void kbd_selftest(void)
{
    uint8_t save[256];
    int bits = 0, i;

    for (i = 0; i < 256; i++) save[i] = g_sync[i];

    /* 1 A key down is negative, which is the idiom. */
    kbd_sync_key(VK_SHIFT, 1);
    if (GetKeyState(VK_SHIFT) < 0) bits |= 1 << 0;
    /* 2 And masks as 0x8000, which is the other idiom. */
    if (GetKeyState(VK_SHIFT) & 0x8000) bits |= 1 << 1;
    /* 3 And narrows to exactly 0x8000, which is what AX carries back. */
    if ((WORD)GetKeyState(VK_SHIFT) == 0x8000) bits |= 1 << 2;
    /* 4 A key up is not negative. */
    kbd_sync_key(VK_SHIFT, 0);
    if (GetKeyState(VK_SHIFT) >= 0) bits |= 1 << 3;
    /* 5 A locking key toggles on its press and only on its press. */
    g_sync[VK_CAPITAL] = 0;
    kbd_sync_key(VK_CAPITAL, 1);
    kbd_sync_key(VK_CAPITAL, 1);        /* a repeat does not toggle */
    kbd_sync_key(VK_CAPITAL, 0);
    if (GetKeyState(VK_CAPITAL) == 1) bits |= 1 << 4;

    for (i = 0; i < 256; i++) g_sync[i] = save[i];

    kprintf("kbd: selftest %s, %d of %d\n",
            bits == 0x1F ? "OK" : "WRONG", bits, 0x1F);
}

int GetKeyboardState(uint8_t *out)
{
    int i;

    if (!out) return 0;
    for (i = 0; i < 256; i++) out[i] = g_sync[i];
    return 1;
}

/*
 * **SETTING THE STATE IS A REAL CALL AND NOT A CURIOSITY.** A program
 * that wants a keystroke to be interpreted as though a modifier were
 * held sets the array, calls TranslateMessage and puts it back - which
 * is how a macro recorder replays a shifted key it never saw pressed.
 * RECORDER.EXE is one of the twenty-four.
 */
int SetKeyboardState(const uint8_t *in)
{
    int i;

    if (!in) return 0;
    for (i = 0; i < 256; i++) g_sync[i] = in[i];
    return 1;
}

/* ------------------------------------------------------------------ */

/*
 * **OemToAnsi AND AnsiToOem ARE THE IDENTITY HERE, AND THAT IS A
 * DECISION ABOUT CODE PAGES RATHER THAN A STUB.**
 *
 * They convert between the OEM code page a DOS program wrote a file in
 * and the ANSI one Windows displayed - which is to say between two
 * eight-bit tables that agree completely below 0x80 and disagree
 * entirely above it. This system's font covers 0x20 to 0x7E and nothing
 * else (see "Fidelity: still unverified"), so there is no character
 * above 0x7F that it can draw, and no table that could be written here
 * would be checkable against anything.
 *
 * So the low half is passed through, which is exact, and the high half
 * is passed through too, which is the honest answer for a system with
 * one code page: a byte that means nothing in either table is not made
 * to mean something else. Twenty-five of the twenty-four applications'
 * uses are filenames and INI text, all of it ASCII.
 *
 * Said once at the first call with a byte above 0x7F in it, so that a
 * program that genuinely relies on the conversion is named rather than
 * quietly given back what it handed over.
 */
static int g_said_high;

static int convert(const char *src, char *dst, int len, const char *what)
{
    int i = 0;

    if (!src || !dst) return 0;

    for (;;) {
        unsigned char c = (unsigned char)src[i];

        if (c > 0x7F && !g_said_high) {
            g_said_high = 1;
            kprintf("kbd: %s of a byte above 0x7f (0x%02x), and this "
                    "system has one code page\n", what, (uint32_t)c);
        }
        dst[i] = (char)c;
        i++;
        if (len < 0) {
            if (!c) break;
        } else if (i >= len) {
            break;
        }
    }
    return i;
}

int OemToAnsi(const char *src, char *dst)
{
    return convert(src, dst, -1, "OemToAnsi");
}

int AnsiToOem(const char *src, char *dst)
{
    return convert(src, dst, -1, "AnsiToOem");
}

int OemToAnsiBuff(const char *src, char *dst, int len)
{
    return convert(src, dst, len ? len : 65536, "OemToAnsiBuff");
}

int AnsiToOemBuff(const char *src, char *dst, int len)
{
    return convert(src, dst, len ? len : 65536, "AnsiToOemBuff");
}

/* ------------------------------------------------------------------ */

/*
 * **VkKeyScan IS THE TRANSLATION RUN BACKWARDS**, which is what makes it
 * worth doing rather than guessing: a program hands over a character and
 * wants the keystroke that would produce it, so the only answer that
 * cannot be wrong is the one the forward table gives.
 *
 * The low byte is the virtual key and the high byte is the shift state -
 * 1 for Shift, 2 for Control, 4 for Alt - and -1 means no key on this
 * layout produces that character. `ps2.c` owns both tables, which is why
 * the search goes through it rather than copying them here: two copies
 * of a layout is how the copy nobody types with drifts.
 */
int VkKeyScan(int ch)
{
    int sc;

    if (ch < 0 || ch > 255) return -1;

    for (sc = 0; sc < 128; sc++) {
        int vk = ps2_vk_of(sc);
        char plain = 0, shifted = 0;

        if (!vk) continue;
        ps2_chars_of(sc, &plain, &shifted);

        if (plain == (char)ch) return vk;
        if (shifted == (char)ch) return vk | 0x0100;
    }
    return -1;
}

/*
 * MapVirtualKey's `how` says which way and which half:
 *
 *   0  a virtual key to a scan code
 *   1  a scan code to a virtual key
 *   2  a virtual key to the unshifted character it produces
 *
 * The third is the one a program uses to build a menu's accelerator
 * text, which is why it is here at all.
 */
UINT MapVirtualKey(UINT code, UINT how)
{
    int sc;

    switch (how) {
    case 0:
        for (sc = 0; sc < 128; sc++)
            if ((UINT)ps2_vk_of(sc) == code) return (UINT)sc;
        return 0;

    case 1:
        return (UINT)ps2_vk_of((int)(code & 0x7F));

    case 2:
        for (sc = 0; sc < 128; sc++) {
            char plain = 0, shifted = 0;

            if ((UINT)ps2_vk_of(sc) != code) continue;
            ps2_chars_of(sc, &plain, &shifted);

            /* The UPPER case, which is what this call answers with: it
               is naming a key rather than describing a keystroke. */
            if (plain >= 'a' && plain <= 'z') return (UINT)(plain - 32);
            return (UINT)(unsigned char)plain;
        }
        return 0;

    default:
        kprintf("kbd: MapVirtualKey with an unknown direction (%u)\n",
                (uint32_t)how);
        return 0;
    }
}

/*
 * **ToAscii IS TranslateMessage AS A QUESTION**: the character a virtual
 * key makes under a 256-byte keyboard state - Shift and Caps Lock from
 * the high and low bits of their entries, Control making the control
 * character of a letter. One character or none; this layout has no dead
 * keys, so there is never a second. Excel 5 asks it. The layout is ps2.c's,
 * for VkKeyScan's reason.
 */
int ToAscii(UINT vk, UINT scan, const uint8_t *state, char *out, UINT flags)
{
    int sc, shift, caps, ctrl;
    char plain = 0, shifted = 0, ch;

    (void)flags;
    if (!out) return 0;
    if (scan & 0x8000) return 0;                /* a release makes nothing */
    sc = (int)(scan & 0x7F);
    if ((UINT)ps2_vk_of(sc) != vk) {
        for (sc = 0; sc < 128 && (UINT)ps2_vk_of(sc) != vk; sc++) ;
        if (sc == 128) return 0;
    }
    ps2_chars_of(sc, &plain, &shifted);

    shift = state && (state[0x10] & 0x80);
    caps  = state && (state[0x14] & 0x01);
    ctrl  = state && (state[0x11] & 0x80);

    ch = shift ? shifted : plain;
    if (caps && plain >= 'a' && plain <= 'z')
        ch = shift ? plain : shifted;
    if (ctrl) {
        if (plain >= 'a' && plain <= 'z') ch = (char)(plain - 'a' + 1);
        else return 0;
    }
    if (!ch) return 0;
    out[0] = ch;
    out[1] = 0;
    return 1;
}

int W16ToAscii(WORD vk, WORD scan, DWORD lpstate, DWORD lpout, WORD flags)
{
    return ToAscii(vk, scan, (const uint8_t *)w16_ptr(lpstate),
                   (char *)w16_ptr(lpout), flags);
}

/*
 * The name of a key, out of the lParam a key message carried - which
 * holds the scan code in bits 16 to 23 and the extended flag in bit 24.
 * A program puts this in a dialog that asks somebody to press a key,
 * which is what PIFEDIT does.
 */
static void put(char *buf, int max, const char *s, int *n)
{
    while (*s && *n < max - 1) buf[(*n)++] = *s++;
    buf[*n] = 0;
}

int GetKeyNameText(LONG lparam, char *buf, int max)
{
    int sc = (int)((lparam >> 16) & 0xFF);
    int extended = (lparam >> 24) & 1;
    int vk = ps2_vk_of(sc);
    int n = 0;
    char plain = 0, shifted = 0;

    if (!buf || max < 2) return 0;
    buf[0] = 0;

    /*
     * A named key first, because the character a key produces is not its
     * name: the Tab key produces a tab and is called "Tab", and a
     * program putting 0x09 in a dialog would be showing a control
     * character where a word belongs.
     */
    switch (vk) {
    case VK_BACK:    put(buf, max, "Backspace", &n); return n;
    case VK_TAB:     put(buf, max, "Tab", &n);       return n;
    case VK_RETURN:  put(buf, max, extended ? "Num Enter" : "Enter", &n);
                     return n;
    case VK_SHIFT:   put(buf, max, "Shift", &n);     return n;
    case VK_CONTROL: put(buf, max, "Ctrl", &n);      return n;
    case VK_MENU:    put(buf, max, "Alt", &n);       return n;
    case VK_CAPITAL: put(buf, max, "Caps Lock", &n); return n;
    case VK_ESCAPE:  put(buf, max, "Esc", &n);       return n;
    case VK_SPACE:   put(buf, max, "Space", &n);     return n;
    case VK_NUMLOCK: put(buf, max, "Num Lock", &n);  return n;
    case VK_SCROLL:  put(buf, max, "Scroll Lock", &n); return n;
    default: break;
    }

    if (vk >= VK_F1 && vk <= VK_F12) {
        char t[4];
        int f = vk - VK_F1 + 1;

        t[0] = 'F';
        if (f < 10) { t[1] = (char)('0' + f); t[2] = 0; }
        else { t[1] = '1'; t[2] = (char)('0' + f - 10); t[3] = 0; }
        put(buf, max, t, &n);
        return n;
    }

    ps2_chars_of(sc, &plain, &shifted);
    if (plain > 0x20 && plain < 0x7F) {
        char t[2];

        t[0] = (plain >= 'a' && plain <= 'z') ? (char)(plain - 32) : plain;
        t[1] = 0;
        put(buf, max, t, &n);
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* The Win16 side: far pointers, and nothing else                     */
/* ------------------------------------------------------------------ */

int W16OemToAnsi(DWORD lpsrc, DWORD lpdst)
{
    const char *s = (const char *)w16_ptr(lpsrc);
    char *d = (char *)w16_ptr(lpdst);

    if (!s || !d) return 0;
    return OemToAnsi(s, d);
}

int W16AnsiToOem(DWORD lpsrc, DWORD lpdst)
{
    const char *s = (const char *)w16_ptr(lpsrc);
    char *d = (char *)w16_ptr(lpdst);

    if (!s || !d) return 0;
    return AnsiToOem(s, d);
}

int W16OemToAnsiBuff(DWORD lpsrc, DWORD lpdst, WORD len)
{
    const char *s = (const char *)w16_ptr(lpsrc);
    char *d = (char *)w16_ptr(lpdst);

    if (!s || !d) return 0;
    return OemToAnsiBuff(s, d, (int)len);
}

int W16AnsiToOemBuff(DWORD lpsrc, DWORD lpdst, WORD len)
{
    const char *s = (const char *)w16_ptr(lpsrc);
    char *d = (char *)w16_ptr(lpdst);

    if (!s || !d) return 0;
    return AnsiToOemBuff(s, d, (int)len);
}

int W16GetKeyNameText(DWORD lparam, DWORD lpbuf, int max)
{
    char *b = (char *)w16_ptr(lpbuf);

    if (!b) return 0;
    return GetKeyNameText((LONG)lparam, b, max);
}

/*
 * **THE STATE ARRAY IS 256 BYTES AND THE CALLER SUPPLIES IT**, which is
 * the one thing worth checking rather than trusting: a program passing a
 * smaller buffer gets its own memory written over, and there is nothing
 * in the interface that lets this find out. It is the shape the SDK
 * defined and every caller of the era sized it correctly; the note is
 * here so that a future caller that does not is a known hazard rather
 * than a mystery.
 */
void W16GetKeyboardState(DWORD lpbuf)
{
    uint8_t *b = (uint8_t *)w16_ptr(lpbuf);

    if (b) GetKeyboardState(b);
}

void W16SetKeyboardState(DWORD lpbuf)
{
    const uint8_t *b = (const uint8_t *)w16_ptr(lpbuf);

    if (b) SetKeyboardState(b);
}

/*
 * **WHICH OEM CODE PAGE THE KEYBOARD DRIVER IS USING**, and the answer
 * here follows from the decision OemToAnsi above already took rather
 * than being a second one: this system has ONE code page, the low half
 * of it is ASCII and the high half is passed through because the font
 * draws nothing up there. 437 is what a US keyboard driver answered and
 * what that passed-through low half agrees with exactly.
 *
 * It is here because an APPLICATION asked. Nothing among the twenty-four
 * imports this entry point, so no survey could have chosen it; the
 * Calculator written in 17.3 wants it the moment the vendor's C runtime
 * has to format a double, which is the second kind of measurement
 * milestone 17 makes - what the SHIPPED desktop needs, and what a
 * program built against that runtime needs, are different sets.
 */
WORD W16GetKBCodePage(void)
{
    return 437;
}
