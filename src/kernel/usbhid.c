/*
 * usbhid.c - a USB keyboard and mouse, in the boot protocol, turned
 * into the keystrokes and movements ps2.c already knows what to do with.
 *
 * Milestone 14.4. A desktop machine's keyboard is USB, and the firmware
 * emulation that made one look like an 8042 is gone after
 * ExitBootServices - so on the target machine, without this, there is
 * no keyboard at all.
 *
 * **THE BOOT PROTOCOL, AND NOTHING ELSE.** The USB HID specification
 * defines it so that a BIOS could drive a keyboard without parsing a
 * report descriptor: eight bytes for a keyboard - modifiers, a reserved
 * byte, six key usages - and three for a mouse - buttons, then x and y
 * as signed bytes. Every boot-class keyboard and mouse must answer it,
 * so it reaches every device this needs to without a descriptor parser.
 *
 * **A REPORT IS A STATE, NOT AN EVENT**, which is the one thing that
 * makes this different from PS/2: the keyboard says which keys are down
 * now, and the press and the release are the DIFFERENCE between two
 * reports. And a USB keyboard does not repeat; holding a key sends one
 * report, so the typematic repeat a PS/2 keyboard did in its own
 * firmware is done here, at the 8042's defaults.
 *
 * What comes out is a set 1 scancode per key, fed to ps2.c's own key
 * path - one layout, one key state, one translation to characters - and
 * a movement fed to its pointer, which is one position rather than two.
 */

#include "usbhid.h"
#include "ps2.h"
#include "timer.h"
#include "serial.h"

/*
 * HID usage (page 7) to set 1 scancode, with 0x80 set for the E0
 * prefix. The usage numbers are the USB HID Usage Tables'; the
 * scancodes are the PC's. Zero is a usage with no PC key, which is
 * dropped by name rather than guessed at.
 */
#define E0 0x80

static const uint8_t g_usage_sc[0x66] = {
    /* 00 */ 0, 0, 0, 0,
    /* 04 a-z */
    0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25,
    0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F,
    0x11, 0x2D, 0x15, 0x2C,
    /* 1E 1-9, 0 */
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,
    /* 28 Enter Esc Backspace Tab Space - = [ ] \ #(non-US) ; ' ` , . / */
    0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B,
    0x27, 0x28, 0x29, 0x33, 0x34, 0x35,
    /* 39 Caps Lock, F1-F12 */
    0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44,
    0x57, 0x58,
    /* 46 PrtSc ScrLk Pause Ins Home PgUp Del End PgDn Right Left Down
          Up. Pause is no scancode at all on a PC - it is six bytes
          beginning E1, with no break - and is dropped by name. */
    E0 | 0x37, 0x46, 0, E0 | 0x52, E0 | 0x47, E0 | 0x49, E0 | 0x53,
    E0 | 0x4F, E0 | 0x51, E0 | 0x4D, E0 | 0x4B, E0 | 0x50, E0 | 0x48,
    /* 53 NumLock, keypad / * - + Enter 1-9 0 . */
    0x45, E0 | 0x35, 0x37, 0x4A, 0x4E, E0 | 0x1C, 0x4F, 0x50, 0x51,
    0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53,
    /* 64 non-US \, Application */
    0x56, E0 | 0x5D,
};

/* The modifier byte's eight bits, in order: left Ctrl, Shift, Alt, GUI,
   then the right-hand four. */
static const uint8_t g_mod_sc[8] = {
    0x1D, 0x2A, 0x38, E0 | 0x5B, E0 | 0x1D, 0x36, E0 | 0x38, E0 | 0x5C,
};

int usbhid_usage_scancode(uint8_t usage)
{
    if (usage >= sizeof g_usage_sc) return 0;
    return g_usage_sc[usage];
}

/* ------------------------------------------------------------------ */

/* Which wire a key came on is the one thing ps2.c's own log line cannot
   say, so it is said here first. */
static void emit_real(uint8_t sc, int up)
{
    kprintf("usb: key %s sc=%s0x%02x\n", up ? "up  " : "down",
            (sc & E0) ? "e0 " : "", (uint32_t)(sc & 0x7F));
    input_key((uint8_t)(sc & 0x7F), (sc & E0) != 0, up);
}

static void (*g_emit)(uint8_t sc, int up) = emit_real;

static uint8_t g_prev[8];       /* the last keyboard report */
static uint8_t g_repeat_sc;     /* the key that repeats, or 0 */
static DWORD   g_repeat_at;     /* when it next repeats, in ms */

/* The 8042's power-on typematic setting: 500ms, then about 30 a second. */
#define REPEAT_DELAY  500
#define REPEAT_EVERY  33

static int in_report(const uint8_t *r, uint8_t usage)
{
    int i;
    for (i = 2; i < 8; i++) if (r[i] == usage) return 1;
    return 0;
}

/*
 * The difference between two reports, as key events: modifiers first,
 * because a report that presses Shift and 'a' together means a capital,
 * releases before presses, and the newest key pressed becomes the one
 * that repeats - which is what holding two keys on a PS/2 keyboard did.
 */
void usbhid_keyboard_report(const uint8_t *r, int len)
{
    int i;
    uint8_t changed;

    if (len < 8) return;

    /* Phantom state: every key slot says ErrorRollOver. The previous
       report still stands. */
    if (r[2] == 0x01) return;

    changed = (uint8_t)(r[0] ^ g_prev[0]);
    for (i = 0; i < 8; i++)
        if ((changed & (1u << i)) && !(r[0] & (1u << i)))
            g_emit(g_mod_sc[i], 1);

    for (i = 2; i < 8; i++) {
        uint8_t u = g_prev[i];
        if (u > 3 && !in_report(r, u)) {
            int sc = usbhid_usage_scancode(u);
            if (sc) g_emit((uint8_t)sc, 1);
            if (sc && sc == g_repeat_sc) g_repeat_sc = 0;
        }
    }

    for (i = 0; i < 8; i++)
        if ((changed & (1u << i)) && (r[0] & (1u << i)))
            g_emit(g_mod_sc[i], 0);

    for (i = 2; i < 8; i++) {
        uint8_t u = r[i];
        if (u > 3 && !in_report(g_prev, u)) {
            int sc = usbhid_usage_scancode(u);
            if (sc) {
                g_emit((uint8_t)sc, 0);
                g_repeat_sc = (uint8_t)sc;
                g_repeat_at = timer_ms() + REPEAT_DELAY;
            } else {
                kprintf("usb: key usage 0x%02x has no PC key\n", (uint32_t)u);
            }
        }
    }

    for (i = 0; i < 8; i++) g_prev[i] = r[i];
}

/* From the timer: a held key repeats as a PS/2 keyboard's did, as
   further key-downs with the previous-state bit set. */
void usbhid_tick(void)
{
    DWORD now;

    if (!g_repeat_sc) return;
    now = timer_ms();
    if ((int32_t)(now - g_repeat_at) < 0) return;
    g_emit(g_repeat_sc, 0);
    g_repeat_at = now + REPEAT_EVERY;
}

/* Buttons, then x and y as signed bytes, y counting down the screen -
   and a wheel in the fourth, which the boot protocol leaves undefined
   and almost every mouse sends anyway, as Linux's boot-protocol driver
   reads it: away from the hand is up, three lines a notch. */
void usbhid_mouse_report(const uint8_t *r, int len)
{
    int wheel;

    if (len < 3) return;
    input_mouse((int)(int8_t)r[1], (int)(int8_t)r[2], r[0] & 0x07);
    if (len >= 4 && (wheel = (int)(int8_t)r[3]) != 0) {
        input_scroll(1, -3 * wheel);
        input_scroll(1, 0);
    }
}

/* ------------------------------------------------------------------ */

/*
 * **THE DIFFING IS ARITHMETIC, SO IT IS CHECKED AS ARITHMETIC**: a
 * sequence of reports goes in, the key events are captured rather than
 * typed, and the sequence is compared with one worked out by hand. No
 * device is needed, so it runs on every boot - including the ones
 * where nothing is plugged in, which is every boot under `make
 * test-input`.
 */
static uint8_t g_cap[32];
static int     g_ncap;

static void emit_capture(uint8_t sc, int up)
{
    if (g_ncap + 2 > (int)sizeof g_cap) return;
    g_cap[g_ncap++] = sc;
    g_cap[g_ncap++] = (uint8_t)up;
}

void usbhid_selftest(void)
{
    static const uint8_t r1[8] = { 0x02, 0, 0x04, 0, 0, 0, 0, 0 };
    static const uint8_t r2[8] = { 0x02, 0, 0x04, 0x05, 0, 0, 0, 0 };
    static const uint8_t r3[8] = { 0x00, 0, 0x05, 0, 0, 0, 0, 0 };
    static const uint8_t r4[8] = { 0x00, 0, 0x01, 0x01, 0x01, 0x01, 0x01,
                                   0x01 };
    static const uint8_t r5[8] = { 0x00, 0, 0x05, 0, 0, 0, 0, 0 };
    static const uint8_t r6[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    /* sc, up pairs. Shift+a; then b added; then Shift and a released
       together (releases come first, the modifier before the key); the
       rollover report changes nothing; b is still held in the report
       after it, so a rollover that had been read as "nothing down"
       would show as b released and pressed again; then b released. */
    static const uint8_t want[] = {
        0x2A, 0,  0x1E, 0,
        0x30, 0,
        0x2A, 1,  0x1E, 1,
        0x30, 1,
    };
    unsigned pass = 0, total = 0;
    int i, ok;

    g_emit = emit_capture;
    g_ncap = 0;
    for (i = 0; i < 8; i++) g_prev[i] = 0;
    usbhid_keyboard_report(r1, 8);
    usbhid_keyboard_report(r2, 8);
    usbhid_keyboard_report(r3, 8);
    usbhid_keyboard_report(r4, 8);
    usbhid_keyboard_report(r5, 8);
    usbhid_keyboard_report(r6, 8);

    total++;
    ok = g_ncap == (int)sizeof want;
    for (i = 0; ok && i < g_ncap; i++) if (g_cap[i] != want[i]) ok = 0;
    if (ok) pass++;
    else {
        kprintf("usb: selftest: the report diff gave");
        for (i = 0; i < g_ncap; i += 2)
            kprintf(" %02x%s", (uint32_t)g_cap[i], g_cap[i + 1] ? "u" : "d");
        kprintf("\n");
    }

    /* The table, at the places a transcription slips: the alphabet's
       ends, the digits' wrap from 9 to 0, an E0 key, and the keypad. */
    total++;
    if (usbhid_usage_scancode(0x04) == 0x1E && usbhid_usage_scancode(0x1D) == 0x2C &&
        usbhid_usage_scancode(0x26) == 0x0A && usbhid_usage_scancode(0x27) == 0x0B &&
        usbhid_usage_scancode(0x52) == (E0 | 0x48) &&
        usbhid_usage_scancode(0x58) == (E0 | 0x1C) &&
        usbhid_usage_scancode(0x62) == 0x52 && usbhid_usage_scancode(0x45) == 0x58)
        pass++;

    /* And the repeat, which a released key must stop. */
    total++;
    if (g_repeat_sc == 0) pass++;

    for (i = 0; i < 8; i++) g_prev[i] = 0;
    g_repeat_sc = 0;
    g_emit = emit_real;

    kprintf("usb: hid selftest %s, %u of %u\n",
            pass == total ? "OK" : "WRONG", pass, total);
}
