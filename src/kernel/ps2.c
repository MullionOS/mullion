/*
 * ps2.c - 8042 controller, keyboard on IRQ1, mouse on IRQ12.
 *
 * Both handlers do the least possible work: decode, then post to the event
 * queue. Nothing here paints, because an interrupt landing in the middle of
 * a repaint is exactly the class of bug that serial logging exists to make
 * visible rather than to debug by eye.
 *
 * The keyboard is left in translated set 1. The controller does the set 2
 * to set 1 conversion in hardware when bit 6 of the config byte is on, and
 * set 1 is what the SDK documentation talks about, so the tables below read
 * the way the documentation does.
 */

#include "ps2.h"
#include "keyboard.h"

#include "gdi.h"
#include "vk.h"
#include "event.h"
#include "idt.h"
#include "io.h"
#include "fb.h"
#include "serial.h"
#include "screenlog.h"
#include "sysexit.h"
#include "dpmi.h"
#include "dosrm.h"
#include "dosmouse.h"
#include "user.h"
#include "scroll.h"

static int translate(WORD vk, DWORD lparam, char *out,
                     int shift, int alt, int ctrl);

#define PS2_DATA        0x60
#define PS2_STAT        0x64
#define PS2_CMD         0x64

#define STAT_OBF        0x01        /* output buffer full: data for us    */
#define STAT_IBF        0x02        /* input buffer full: controller busy */
#define STAT_AUX        0x20        /* the byte came from the mouse       */

#define CMD_READ_CFG    0x20
#define CMD_WRITE_CFG   0x60
#define CMD_DISABLE_AUX 0xA7
#define CMD_ENABLE_AUX  0xA8
#define CMD_TEST_AUX    0xA9
#define CMD_SELF_TEST   0xAA
#define CMD_TEST_KBD    0xAB
#define CMD_DISABLE_KBD 0xAD
#define CMD_ENABLE_KBD  0xAE
#define CMD_WRITE_AUX   0xD4

#define CFG_INT_KBD     0x01
#define CFG_INT_AUX     0x02
#define CFG_CLK_KBD     0x10        /* set = clock disabled */
#define CFG_CLK_AUX     0x20
#define CFG_TRANSLATE   0x40

#define DEV_ACK         0xFA
#define DEV_RESET       0xFF
#define DEV_DEFAULTS    0xF6
#define DEV_ENABLE      0xF4
#define DEV_SELFTEST_OK 0xAA

#define PS2_TIMEOUT     100000

/* Mouse packets arrive faster than 38400 baud can describe them, so after
   the first few the log thins out to one in MOUSE_LOG_EVERY. Packets that
   change a button or overflow are always logged. */
#define MOUSE_LOG_FIRST 16
#define MOUSE_LOG_EVERY 32

/* ------------------------------------------------------------------ */
/* Scancode tables. The index is a set 1 make code.                    */

static const uint8_t g_vk[128] = {
    /* 00 */ 0,             VK_ESCAPE,     '1',           '2',
    /* 04 */ '3',           '4',           '5',           '6',
    /* 08 */ '7',           '8',           '9',           '0',
    /* 0C */ VK_OEM_MINUS,  VK_OEM_PLUS,   VK_BACK,       VK_TAB,
    /* 10 */ 'Q',           'W',           'E',           'R',
    /* 14 */ 'T',           'Y',           'U',           'I',
    /* 18 */ 'O',           'P',           VK_OEM_4,      VK_OEM_6,
    /* 1C */ VK_RETURN,     VK_CONTROL,    'A',           'S',
    /* 20 */ 'D',           'F',           'G',           'H',
    /* 24 */ 'J',           'K',           'L',           VK_OEM_1,
    /* 28 */ VK_OEM_7,      VK_OEM_3,      VK_SHIFT,      VK_OEM_5,
    /* 2C */ 'Z',           'X',           'C',           'V',
    /* 30 */ 'B',           'N',           'M',           VK_OEM_COMMA,
    /* 34 */ VK_OEM_PERIOD, VK_OEM_2,      VK_SHIFT,      VK_MULTIPLY,
    /* 38 */ VK_MENU,       VK_SPACE,      VK_CAPITAL,    VK_F1,
    /* 3C */ VK_F2,         VK_F3,         VK_F4,         VK_F5,
    /* 40 */ VK_F6,         VK_F7,         VK_F8,         VK_F9,
    /* 44 */ VK_F10,        VK_NUMLOCK,    VK_SCROLL,     VK_NUMPAD7,
    /* 48 */ VK_NUMPAD8,    VK_NUMPAD9,    VK_SUBTRACT,   VK_NUMPAD4,
    /* 4C */ VK_NUMPAD5,    VK_NUMPAD6,    VK_ADD,        VK_NUMPAD1,
    /* 50 */ VK_NUMPAD2,    VK_NUMPAD3,    VK_NUMPAD0,    VK_DECIMAL,
    /* 54 */ 0,             0,             0,             VK_F11,
    /* 58 */ VK_F12,        0, 0, 0, 0, 0, 0, 0,
    /* 60 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 68 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 70 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 78 */ 0, 0, 0, 0, 0, 0, 0, 0
};

/* The E0-prefixed subset: the grey navigation block, the right-hand
   modifiers, and the keypad keys that duplicate main-block ones. */
/*
 * **E0 46 IS CTRL+BREAK**, which a PC keyboard sends in place of Pause's
 * six bytes while Ctrl is held, and Windows calls VK_CANCEL. It had no
 * entry here, so the key vanished - and Recorder's "Control+Break
 * Checking" is how a macro being recorded or played is stopped (17.9).
 */
static const uint8_t g_vk_e0[128] = {
    /* 00 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 08 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 10 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 18 */ 0, 0, 0, 0, VK_RETURN, VK_CONTROL, 0, 0,
    /* 20 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 28 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 30 */ 0, 0, 0, 0, 0, VK_DIVIDE, 0, VK_SNAPSHOT,
    /* 38 */ VK_MENU, 0, 0, 0, 0, 0, 0, 0,
    /* 40 */ 0, 0, 0, 0, 0, 0, VK_CANCEL, VK_HOME,
    /* 48 */ VK_UP, VK_PRIOR, 0, VK_LEFT, 0, VK_RIGHT, 0, VK_END,
    /* 50 */ VK_DOWN, VK_NEXT, VK_INSERT, VK_DELETE, 0, 0, 0, 0,
    /* 58 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 60 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 68 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 70 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 78 */ 0, 0, 0, 0, 0, 0, 0, 0
};

static const char g_ascii[128] = {
    /* 00 */ 0,    0x1B, '1',  '2',  '3',  '4',  '5',  '6',
    /* 08 */ '7',  '8',  '9',  '0',  '-',  '=',  '\b', '\t',
    /* 10 */ 'q',  'w',  'e',  'r',  't',  'y',  'u',  'i',
    /* 18 */ 'o',  'p',  '[',  ']',  '\r', 0,    'a',  's',
    /* 20 */ 'd',  'f',  'g',  'h',  'j',  'k',  'l',  ';',
    /* 28 */ '\'', '`',  0,    '\\', 'z',  'x',  'c',  'v',
    /* 30 */ 'b',  'n',  'm',  ',',  '.',  '/',  0,    '*',
    /* 38 */ 0,    ' ',  0,    0,    0,    0,    0,    0,
    /* 40 */ 0,    0,    0,    0,    0,    0,    0,    '7',
    /* 48 */ '8',  '9',  '-',  '4',  '5',  '6',  '+',  '1',
    /* 50 */ '2',  '3',  '0',  '.',  0,    0,    0,    0,
    /* 58 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 60 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 68 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 70 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 78 */ 0, 0, 0, 0, 0, 0, 0, 0
};

static const char g_ascii_shift[128] = {
    /* 00 */ 0,    0x1B, '!',  '@',  '#',  '$',  '%',  '^',
    /* 08 */ '&',  '*',  '(',  ')',  '_',  '+',  '\b', '\t',
    /* 10 */ 'Q',  'W',  'E',  'R',  'T',  'Y',  'U',  'I',
    /* 18 */ 'O',  'P',  '{',  '}',  '\r', 0,    'A',  'S',
    /* 20 */ 'D',  'F',  'G',  'H',  'J',  'K',  'L',  ':',
    /* 28 */ '"',  '~',  0,    '|',  'Z',  'X',  'C',  'V',
    /* 30 */ 'B',  'N',  'M',  '<',  '>',  '?',  0,    '*',
    /* 38 */ 0,    ' ',  0,    0,    0,    0,    0,    0,
    /* 40 */ 0,    0,    0,    0,    0,    0,    0,    '7',
    /* 48 */ '8',  '9',  '-',  '4',  '5',  '6',  '+',  '1',
    /* 50 */ '2',  '3',  '0',  '.',  0,    0,    0,    0,
    /* 58 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 60 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 68 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 70 */ 0, 0, 0, 0, 0, 0, 0, 0,
    /* 78 */ 0, 0, 0, 0, 0, 0, 0, 0
};

/* ------------------------------------------------------------------ */

static uint8_t  g_keystate[256];

/*
 * **AND WHETHER EACH KEY HAS BEEN PRESSED SINCE GetAsyncKeyState LAST
 * ASKED**, which is the low bit of that call's answer in 3.x and was
 * never set here. It is how a program notices a key that went down and
 * up between two looks: Recorder asks for VK_CANCEL once as it starts
 * recording, which is the idiom for clearing it (17.9).
 */
static uint8_t  g_pressed[256];
static int      g_e0;               /* the next make code is E0-prefixed */
static int      g_e1_skip;          /* bytes left in a Pause sequence    */
static int      g_caps, g_num;

static uint8_t  g_pkt[3];
static int      g_pkt_idx;
static int      g_mx, g_my;

/*
 * The rectangle the pointer is confined to, in screen coordinates. Empty
 * means the whole screen, which is what ClipCursor(NULL) restores - and
 * is the state nothing has to set, because a program that confines the
 * pointer and forgets to let it go would otherwise trap it for ever.
 */
static int      g_clip_on;
static RECT     g_clip;

void ps2_clip_cursor(const RECT *r)
{
    if (!r) { g_clip_on = 0; return; }
    if (r->right <= r->left || r->bottom <= r->top) { g_clip_on = 0; return; }
    g_clip = *r;
    g_clip_on = 1;
}

void ps2_get_clip_cursor(RECT *r)
{
    if (!r) return;
    if (g_clip_on) { *r = g_clip; return; }
    r->left = r->top = 0;
    r->right  = (int16_t)fb_width();
    r->bottom = (int16_t)fb_height();
}

static void ps2_clip_point(int *x, int *y)
{
    if (!g_clip_on) return;
    if (*x < g_clip.left)       *x = g_clip.left;
    if (*y < g_clip.top)        *y = g_clip.top;
    if (*x > g_clip.right - 1)  *x = g_clip.right - 1;
    if (*y > g_clip.bottom - 1) *y = g_clip.bottom - 1;
}
static int      g_buttons;

/*
 * **SWAPPING THE BUTTONS IS DONE WHERE THEY ARE READ, NOT WHERE THEY
 * ARRIVE.** The hardware reports physical buttons and the rest of the
 * system wants logical ones, so the exchange belongs at the boundary
 * between the two - here. Doing it in the packet decoder instead would
 * mean the raw log said something the hardware never sent, which is the
 * one thing a driver's log has to be able to be trusted about.
 */
static int      g_swapped;
static uint32_t g_pkt_count;
static int      g_have_mouse;

void ps2_mouse_pos(int *x, int *y)
{
    *x = g_mx;
    *y = g_my;
}

/*
 * **A WARP HAS TO MOVE THE DRIVER'S POSITION TOO**, or the next packet
 * adds its motion to where the mouse was before and the pointer jumps
 * back. SetCursorPos moved only the drawn pointer until 16.55, which the
 * keyboard move is the first thing here to do on purpose.
 */
void ps2_set_mouse_pos(int x, int y)
{
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > (int)fb_width()  - 1) x = (int)fb_width()  - 1;
    if (y > (int)fb_height() - 1) y = (int)fb_height() - 1;
    ps2_clip_point(&x, &y);
    g_mx = x;
    g_my = y;
}

int ps2_key_down(int vk)
{
    if (vk < 0 || vk > 255) return 0;
    return g_keystate[vk] != 0;
}

int ps2_key_pressed_since(int vk)
{
    int was;

    if (vk < 0 || vk > 255) return 0;
    was = g_pressed[vk] != 0;
    g_pressed[vk] = 0;
    return was;
}

/*
 * **THE LAYOUT LIVES HERE AND NOWHERE ELSE**, which is why VkKeyScan and
 * MapVirtualKey in keyboard.c ask rather than keeping a copy: a second
 * table of the same keyboard is a table that eventually disagrees with
 * the one anybody actually types through, and the disagreement is
 * invisible until somebody presses the key the two differ about.
 */
int ps2_vk_of(int sc)
{
    if (sc < 0 || sc > 127) return 0;
    return g_vk[sc];
}

void ps2_chars_of(int sc, char *plain, char *shifted)
{
    if (plain)   *plain   = (sc >= 0 && sc < 128) ? g_ascii[sc] : 0;
    if (shifted) *shifted = (sc >= 0 && sc < 128) ? g_ascii_shift[sc] : 0;
}

/* ------------------------------------------------------------------ */
/* Controller access. Every wait is bounded: a controller that never
   answers must not take the boot down with it.                        */

static int wait_write(void)
{
    int i;
    for (i = 0; i < PS2_TIMEOUT; i++)
        if (!(inb(PS2_STAT) & STAT_IBF)) return 0;
    return -1;
}

static int wait_read(void)
{
    int i;
    for (i = 0; i < PS2_TIMEOUT; i++)
        if (inb(PS2_STAT) & STAT_OBF) return 0;
    return -1;
}

static void ps2_flush(void)
{
    int i;
    for (i = 0; i < 32 && (inb(PS2_STAT) & STAT_OBF); i++)
        (void)inb(PS2_DATA);
}

static int ctl_cmd(uint8_t cmd)
{
    if (wait_write() < 0) return -1;
    outb(PS2_CMD, cmd);
    return 0;
}

static int ctl_cmd_data(uint8_t cmd, uint8_t data)
{
    if (ctl_cmd(cmd) < 0) return -1;
    if (wait_write() < 0) return -1;
    outb(PS2_DATA, data);
    return 0;
}

static int ctl_cmd_reply(uint8_t cmd, uint8_t *out)
{
    if (ctl_cmd(cmd) < 0) return -1;
    if (wait_read() < 0) return -1;
    *out = inb(PS2_DATA);
    return 0;
}

static int dev_read(uint8_t *out)
{
    if (wait_read() < 0) return -1;
    *out = inb(PS2_DATA);
    return 0;
}

/* The same, bounded in milliseconds rather than in loops - each pass is
   about ten microseconds of writes to the POST port, which is how long
   an ISA bus cycle takes whatever the processor's speed. */
static int dev_read_ms(uint8_t *out, uint32_t ms)
{
    uint32_t i, k;

    for (i = 0; i < ms * 100; i++) {
        if (inb(PS2_STAT) & STAT_OBF) {
            *out = inb(PS2_DATA);
            return 0;
        }
        for (k = 0; k < 10; k++) outb(0x80, 0);
    }
    return -1;
}

static int aux_send_ms(uint8_t b, uint32_t ms)
{
    uint8_t r = 0;

    if (ctl_cmd_data(CMD_WRITE_AUX, b) < 0) return -1;
    if (dev_read_ms(&r, ms) < 0) return -1;
    return r == DEV_ACK ? 0 : -1;
}

static int kbd_send(uint8_t b)
{
    uint8_t r;
    if (wait_write() < 0) return -1;
    outb(PS2_DATA, b);
    if (dev_read(&r) < 0) return -1;
    return r == DEV_ACK ? 0 : -1;
}


/* ------------------------------------------------------------------ */
/* Keyboard                                                            */

static DWORD key_lparam(uint8_t sc, int extended, int prev_down, int up)
{
    DWORD l = 1;                            /* repeat count, always 1 here */

    l |= (DWORD)sc << 16;
    if (extended)            l |= 1u << 24;
    if (g_keystate[VK_MENU]) l |= 1u << 29;     /* context code */
    if (prev_down)           l |= 1u << 30;
    if (up)                  l |= (1u << 31) | (1u << 30);
    return l;
}

static void key_event(uint8_t sc, int extended, int up)
{
    uint8_t vk = extended ? g_vk_e0[sc] : g_vk[sc];
    int prev_down, sys;
    char ch = 0;
    DWORD lparam;

    /* E0 2A and E0 36 are the FAKE shifts a keyboard wraps round an
       arrow or the keypad block while Shift or Num Lock is in play, so
       that a set 1 reader without E0 support sees the plain key. They
       carry nothing, and logged they were one line per arrow pressed. */
    if (extended && (sc == 0x2a || sc == 0x36)) return;

    if (vk == 0) {
        kprintf("ps2: unmapped scancode %s0x%02x %s\n",
                extended ? "e0 " : "", (uint32_t)sc, up ? "up" : "down");
        return;
    }

    prev_down = g_keystate[vk] != 0;
    g_keystate[vk] = up ? 0 : 1;
    if (!up) g_pressed[vk] = 1;

    if (!up) {
        if (vk == VK_CAPITAL) g_caps = !g_caps;
        if (vk == VK_NUMLOCK) g_num  = !g_num;
    }

    /*
     * Ctrl+Alt+L shows or hides the log, which is the debug boot entry's
     * way of looking at it without painting over the desktop the whole
     * time. Swallowed here, under both wires, so no program ever sees a
     * key it did not ask for - and a 3.x program asking for this one is
     * a program nobody has met.
     */
    if (!up && vk == 'L' && g_keystate[VK_CONTROL] && g_keystate[VK_MENU]) {
        screenlog_request();
        menu_disarm_alt();
        return;
    }

    /* Ctrl+Alt+Del, under both wires for the same reason - see
       sysexit.c. A key it swallows while Alt is down is one more that
       must not let Alt's release open the menu bar. */
    if (sys_cad_key(vk, up, g_keystate[VK_CONTROL] && g_keystate[VK_MENU])) {
        if (g_keystate[VK_MENU]) menu_disarm_alt();
        return;
    }

    /*
     * **A FULL-SCREEN DOS PROGRAM HAS THE KEYBOARD**, as it did in 3.1:
     * the key goes to it as the scancodes an 8042 would have sent, and
     * to no window - nothing on the desktop is pumping messages while it
     * runs, and a queue of stale keys typed into the prompt afterwards is
     * the alternative. The key state above is still kept, so Ctrl+Alt+Del
     * and the modifiers are right when it ends. See dpmi.c.
     */
    if (g_dpmi_active) {
        dpmi_key(sc, extended, up);
        return;
    }
    if (g_dosrm_active) {
        dosrm_key(sc, extended, up);
        return;
    }

    /* Alt-modified keys are system keys in Win16, and so is Alt itself. */
    sys = g_keystate[VK_MENU] || vk == VK_MENU;
    lparam = key_lparam(sc, extended, prev_down, up);

    event_post(up ? (sys ? WM_SYSKEYUP   : WM_KEYUP)
                  : (sys ? WM_SYSKEYDOWN : WM_KEYDOWN),
               vk, lparam);

    /* The character is TranslateMessage's business now, not the interrupt
       handler's; ps2_translate_key below is what it calls. */
    if (!up) translate(vk, lparam, &ch, g_keystate[VK_SHIFT] != 0,
                       g_keystate[VK_MENU] != 0, g_keystate[VK_CONTROL] != 0);

    kprintf("ps2: key %s sc=%s0x%02x vk=0x%02x char=%c\n",
            up ? "up  " : "down", extended ? "e0 " : "",
            (uint32_t)sc, (uint32_t)vk, ch >= 0x20 ? ch : '.');
}

/*
 * Turn a key-down into a character, if it makes one. The tables and the
 * shift, caps and num lock state are here because this is where the
 * hardware is; the decision to call it belongs to TranslateMessage, so an
 * application that never calls it never sees WM_CHAR, exactly as in Win16.
 *
 * The scancode comes back out of lParam rather than being passed
 * separately, because that is where the SDK puts it and it means a message
 * carries everything needed to translate itself.
 */
/*
 * **THE MODIFIERS AS THEY WERE WHEN THE KEY WENT DOWN**, which is
 * GetKeyState's answer rather than the keyboard's state now. A program
 * translates a key some time after it was pressed, and Shift may be up
 * by then: PowerPoint 4 typed "hello" for Shift+H because the release
 * was already in. 3.1's TranslateMessage read the state that goes with
 * the message. The interrupt's own log line passes the live state.
 */
int ps2_translate_key(WORD vk, DWORD lparam, char *out)
{
    return translate(vk, lparam, out, GetKeyState(VK_SHIFT) < 0,
                     GetKeyState(VK_MENU) < 0, GetKeyState(VK_CONTROL) < 0);
}

static int translate(WORD vk, DWORD lparam, char *out,
                     int shift, int alt, int ctrl)
{
    uint8_t sc    = (uint8_t)((lparam >> 16) & 0xFF);
    int extended  = (lparam & (1ul << 24)) != 0;
    char ch;

    *out = 0;

    /* Alt-modified keys are system keys and produce no character. */
    if (alt || vk == VK_MENU) return 0;
    if (sc >= 128) return 0;

    /*
     * The grey navigation block reuses the keypad's scancodes and is told
     * apart only by the E0 prefix, so an extended key must never be looked
     * up in the ASCII tables: Up would otherwise type '8'. The only two E0
     * keys that carry a character are the keypad's Enter and slash.
     */
    if (extended) {
        if (sc == 0x1C)      ch = '\r';
        else if (sc == 0x35) ch = '/';
        else                 return 0;
    } else if (sc >= 0x47 && sc <= 0x53 && !g_num) {
        /* The keypad only produces digits when Num Lock says so. */
        return 0;
    } else {
        ch = shift ? g_ascii_shift[sc] : g_ascii[sc];
    }

    /* Caps Lock is a letter-only shift, and it cancels against Shift. */
    if (g_caps && ch >= 'a' && ch <= 'z')
        ch = (char)(ch - 'a' + 'A');
    else if (g_caps && shift && ch >= 'A' && ch <= 'Z')
        ch = (char)(ch - 'A' + 'a');

    if (ctrl) {
        if (ch >= 'a' && ch <= 'z')      ch = (char)(ch - 'a' + 1);
        else if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 1);
        else if (ch != 0x1B && ch != '\r' && ch != '\b' && ch != '\t')
            return 0;
    }

    if (!ch) return 0;
    *out = ch;
    return 1;
}

/*
 * Whether an interrupt has ever arrived, and whether the timer is reading
 * the controller instead. See ps2_poll.
 */
static volatile int      g_irq_seen;
static volatile int      g_polling, g_ready;
static int               g_aux_named;
static volatile uint32_t g_poll_ticks, g_obf_ticks;

static void kbd_byte(uint8_t sc);
static void mouse_byte(uint8_t b);

static void kbd_irq(struct regs *r)
{
    (void)r;

    g_irq_seen = 1;
    g_polling = 0;

    /* A byte from the mouse arriving on IRQ1 means the controller and we
       disagree about the wiring. Read it anyway so OBF clears. */
    if (inb(PS2_STAT) & STAT_AUX) {
        (void)inb(PS2_DATA);
        return;
    }
    kbd_byte(inb(PS2_DATA));
}

static void kbd_byte(uint8_t sc)
{
    /*
     * Device protocol replies, not scancodes: a late ACK from init would
     * otherwise decode as a key. These four are safe to drop because no
     * set 1 break code lands on them. 0xAA is deliberately NOT in the list
     * even though it is the self-test reply, because it is also the break
     * code for left shift, and losing shift releases is worse than logging
     * one spurious byte at boot.
     */
    if (sc == 0xFA || sc == 0xFE || sc == 0xEE || sc == 0xFF) {
        kprintf("ps2: keyboard reply 0x%02x ignored\n", (uint32_t)sc);
        return;
    }

    /* Pause is the one key with no break code: E1 1D 45 E1 9D C5. Report it
       on the prefix and swallow the rest. */
    if (g_e1_skip > 0) {
        g_e1_skip--;
        return;
    }
    if (sc == 0xE1) {
        g_e1_skip = 5;
        g_keystate[VK_PAUSE] = 1;
        g_pressed[VK_PAUSE] = 1;
        event_post(WM_KEYDOWN, VK_PAUSE, key_lparam(0x45, 0, 0, 0));
        kprintf("ps2: key down sc=e1    vk=0x%02x char=.\n", (uint32_t)VK_PAUSE);
        return;
    }

    if (sc == 0xE0) {
        g_e0 = 1;
        return;
    }

    key_event((uint8_t)(sc & 0x7F), g_e0, (sc & 0x80) != 0);
    g_e0 = 0;
}

/* ------------------------------------------------------------------ */
/* Mouse                                                               */

static WORD mouse_wparam(void)
{
    WORD w = 0;

    if (g_buttons & (g_swapped ? 0x02 : 0x01)) w |= MK_LBUTTON;
    if (g_buttons & (g_swapped ? 0x01 : 0x02)) w |= MK_RBUTTON;
    if (g_buttons & 0x04) w |= MK_MBUTTON;
    if (g_keystate[VK_SHIFT])   w |= MK_SHIFT;
    if (g_keystate[VK_CONTROL]) w |= MK_CONTROL;
    return w;
}

/*
 * A mouse move where the mouse already is, for when the WINDOW under it
 * changed rather than the pointer - see ReleaseCapture. From thread
 * context, so the queue's one producer is held off while it is posted.
 */
void ps2_post_mouse_here(void)
{
    event_synth_move(mouse_wparam(), g_mx, g_my);
}

/*
 * A movement and a button state, from whichever wire they came on. `dy`
 * is in SCREEN terms - positive is down - because that is the one
 * convention both wires can be converted to without a second sign flip
 * somewhere that has to be remembered. A PS/2 mouse counts up as it
 * moves away from the user, and its packet decoder negates; a USB boot
 * mouse already counts down.
 */
static void mouse_apply(int dx, int dy, int buttons, int overflow,
                        const char *src)
{
    int changed, moved;
    int prev = g_buttons;

    g_buttons = buttons & 0x07;

    /*
     * **A DOS PROGRAM HAS THE MOUSE AS IT HAS THE KEYBOARD**: the motion
     * goes to its INT 33h driver in mickeys and the desktop's pointer
     * stays where it was, so a game played with the mouse does not leave
     * the arrow somewhere else when it ends. See dosmouse.c. The buttons
     * above are still kept, so the desktop's idea of them is right after.
     */
    if (g_dpmi_active || g_dosrm_active) {
        dosmouse_motion(dx, dy, buttons & 0x07);
        return;
    }

    g_mx += dx;
    g_my += dy;

    if (g_mx < 0) g_mx = 0;
    if (g_my < 0) g_my = 0;
    if (g_mx > (int)fb_width()  - 1) g_mx = (int)fb_width()  - 1;
    if (g_my > (int)fb_height() - 1) g_my = (int)fb_height() - 1;

    /*
     * **ClipCursor CONFINES THE POINTER, AND HERE IS WHERE IT HAS TO
     * HAPPEN**: this is the one place a pointer position is produced, so
     * a confinement applied anywhere else would be one a program could
     * move out of between two packets. The screen clamp above is the
     * same rule with the screen as the rectangle; the clip narrows it.
     */
    ps2_clip_point(&g_mx, &g_my);

    moved = (dx != 0 || dy != 0);
    if (moved)
        event_post_mouse(WM_MOUSEMOVE, mouse_wparam(), g_mx, g_my);

    changed = prev ^ g_buttons;
    if (changed & 0x01)
        event_post_mouse((g_buttons & 0x01) ? WM_LBUTTONDOWN : WM_LBUTTONUP,
                         mouse_wparam(), g_mx, g_my);
    if (changed & 0x02)
        event_post_mouse((g_buttons & 0x02) ? WM_RBUTTONDOWN : WM_RBUTTONUP,
                         mouse_wparam(), g_mx, g_my);
    if (changed & 0x04)
        event_post_mouse((g_buttons & 0x04) ? WM_MBUTTONDOWN : WM_MBUTTONUP,
                         mouse_wparam(), g_mx, g_my);

    g_pkt_count++;
    if (changed || overflow ||
        g_pkt_count <= MOUSE_LOG_FIRST ||
        (g_pkt_count % MOUSE_LOG_EVERY) == 0) {
        kprintf("%s: mouse dx=%d dy=%d at %d,%d buttons=%x%s\n",
                src, dx, -dy, g_mx, g_my, (uint32_t)g_buttons,
                overflow ? " (overflow, delta discarded)" : "");
    }
    if (g_pkt_count == MOUSE_LOG_FIRST)
        kprintf("%s: thinning mouse log to 1 in %u from here\n",
                src, (uint32_t)MOUSE_LOG_EVERY);
}

static void mouse_packet(void)
{
    int dx, dy;
    int overflow = (g_pkt[0] & 0xC0) != 0;

    /*
     * The sign lives in byte 0, not in the delta byte: the delta is a
     * 9-bit two's complement value split across the two. Overflow means
     * the counter wrapped and the magnitude is meaningless, so the
     * movement is discarded while the buttons in the same packet are kept.
     */
    if (overflow) {
        dx = dy = 0;
    } else {
        dx = (int)g_pkt[1] - (int)((g_pkt[0] << 4) & 0x100);
        dy = (int)g_pkt[2] - (int)((g_pkt[0] << 3) & 0x100);
    }

    /* The mouse counts up as it moves away from the user; the screen
       counts down. */
    mouse_apply(dx, -dy, g_pkt[0] & 0x07, overflow, "ps2");
}

/*
 * **ANOTHER WIRE, THE SAME KEYBOARD.** A USB keyboard arrives here as
 * the set 1 scancode its key would have produced, so the layout, the
 * key state, the lock keys and the translation to characters stay in
 * one place - which is the rule at the top of this file, and the reason
 * VkKeyScan asks rather than keeping a copy. A second keyboard model
 * would be a second table that eventually disagrees with this one.
 */
void input_key(uint8_t sc, int extended, int up)
{
    key_event(sc, extended, up);
}

/* And the same pointer, which matters more: two position counters
   would put the arrow in two places. `dy` is screen-down. */
void input_mouse(int dx, int dy, int buttons)
{
    mouse_apply(dx, dy, buttons, 0, "usb");
}

/*
 * **A WHEEL, OR TWO FINGERS ON A TOUCHPAD**, which 3.1 had no message
 * for: lines > 0 down or right, < 0 up or left, nought the end of the
 * scroll. Into the input queue as WM_VSCROLL or WM_HSCROLL with no
 * window, which route() in msgq.c gives to the window under the pointer
 * that has that bar - see there. A DOS program that has the mouse gets
 * none of it, there being no wheel in INT 33h's version 6. A burst is
 * capped, as a queue is not a counter.
 */
void input_scroll(int vertical, int lines)
{
    WORD msg = vertical ? WM_VSCROLL : WM_HSCROLL;
    int n = lines < 0 ? -lines : lines;

    if (g_dpmi_active || g_dosrm_active) return;
    if (n > 8) n = 8;
    if (!lines) {
        event_post(msg, SB_ENDSCROLL, 0);
        return;
    }
    while (n--) event_post(msg, lines > 0 ? SB_LINEDOWN : SB_LINEUP, 0);
}

static void mouse_irq(struct regs *r)
{
    (void)r;

    g_irq_seen = 1;
    g_polling = 0;

    if (!(inb(PS2_STAT) & STAT_AUX)) {
        (void)inb(PS2_DATA);
        return;
    }
    mouse_byte(inb(PS2_DATA));
}

/*
 * From the timer, with interrupts off. The first real machine this
 * booted on - an HP notebook of 2011, its keyboard and touchpad behind
 * the embedded controller - reached the desktop with IRQ 1 and IRQ 12
 * counted ZERO times for the whole boot, so nothing typed or pointed
 * ever arrived. Whatever the cause, a byte the controller is holding is
 * readable through the status port whether or not the interrupt that
 * announces it is delivered.
 *
 * So: if no interrupt has EVER come, and a full output buffer has sat
 * there for two ticks running - which a working IRQ 1 would have emptied
 * in microseconds - the timer reads it, and goes on reading every tick.
 * The first interrupt that does arrive turns this off again, so a
 * machine whose interrupts work is never polled, and the two-tick wait
 * is what stops a byte being read twice in the moment between.
 */
void ps2_poll(void)
{
    uint8_t st;
    int i;

    if (g_irq_seen || !g_ready) return;
    g_poll_ticks++;

    st = inb(PS2_STAT);
    if (!g_polling) {
        if (!(st & STAT_OBF)) { g_obf_ticks = 0; return; }
        if (++g_obf_ticks < 2) return;
        g_polling = 1;
        kprintf("ps2: data waiting %u ticks with no interrupt in %u, "
                "status 0x%02x - reading by polling\n",
                g_obf_ticks, g_poll_ticks, (uint32_t)st);
    }

    for (i = 0; i < 16 && (st & STAT_OBF); i++) {
        uint8_t b = inb(PS2_DATA);
        if (st & STAT_AUX) {
            if (g_have_mouse) mouse_byte(b);
            else if (!g_aux_named++)
                kprintf("ps2: the aux port is sending (0x%02x) though no "
                        "mouse answered its reset\n", (uint32_t)b);
        }
        else kbd_byte(b);
        st = inb(PS2_STAT);
    }
}

static void mouse_byte(uint8_t b)
{
    /* Bit 3 of the first byte is always set. If it is not, the stream has
       slipped, and the only cure is to resynchronise on the next byte that
       looks like a first byte. */
    if (g_pkt_idx == 0 && !(b & 0x08)) {
        kprintf("ps2: mouse out of sync on 0x%02x, resyncing\n", (uint32_t)b);
        return;
    }

    g_pkt[g_pkt_idx++] = b;
    if (g_pkt_idx == 3) {
        g_pkt_idx = 0;
        mouse_packet();
    }
}

/* ------------------------------------------------------------------ */

int ps2_init(void)
{
    uint8_t cfg, res;

    g_mx = (int)fb_width() / 2;
    g_my = (int)fb_height() / 2;

    /* Quiet both devices before touching the controller, or a keystroke
       arriving mid-configuration is read as a command reply. */
    ctl_cmd(CMD_DISABLE_KBD);
    ctl_cmd(CMD_DISABLE_AUX);
    ps2_flush();

    if (ctl_cmd_reply(CMD_READ_CFG, &cfg) < 0) {
        kprintf("ps2: controller did not answer, no input\n");
        return -1;
    }

    cfg |=  (uint8_t)(CFG_INT_KBD | CFG_INT_AUX | CFG_TRANSLATE);
    cfg &= (uint8_t)~(CFG_CLK_KBD | CFG_CLK_AUX);
    if (ctl_cmd_data(CMD_WRITE_CFG, cfg) < 0) {
        kprintf("ps2: config write failed\n");
        return -1;
    }

    /* The self test resets the config byte on some controllers, so it gets
       written again afterwards rather than trusted to survive. */
    if (ctl_cmd_reply(CMD_SELF_TEST, &res) == 0 && res != 0x55)
        kprintf("ps2: self test returned 0x%02x, expected 0x55\n", (uint32_t)res);
    ctl_cmd_data(CMD_WRITE_CFG, cfg);

    /* What the controller says it is doing, as against what was asked:
       on an embedded controller the two can differ, and an interrupt
       enable bit that did not stick is exactly a keyboard that never
       interrupts. Asked HERE, with both devices still disabled - asked
       after they are enabled, the reply can arrive behind a device's
       byte and is then read as a key: 0x43 is a perfectly good F9. */
    {
        uint8_t now = 0;
        ps2_flush();
        if (ctl_cmd_reply(CMD_READ_CFG, &now) == 0 && now != cfg)
            kprintf("ps2: config written 0x%02x reads back 0x%02x\n",
                    (uint32_t)cfg, (uint32_t)now);
    }

    if (ctl_cmd_reply(CMD_TEST_KBD, &res) == 0 && res != 0x00)
        kprintf("ps2: keyboard port test 0x%02x\n", (uint32_t)res);
    if (ctl_cmd_reply(CMD_TEST_AUX, &res) == 0 && res != 0x00)
        kprintf("ps2: mouse port test 0x%02x\n", (uint32_t)res);

    ctl_cmd(CMD_ENABLE_KBD);
    ctl_cmd(CMD_ENABLE_AUX);

    /* Keyboard: reset, then enable scanning. The reset answers with an ACK
       and then a self-test result. */
    if (kbd_send(DEV_RESET) == 0) {
        if (dev_read(&res) == 0 && res != DEV_SELFTEST_OK)
            kprintf("ps2: keyboard self test 0x%02x\n", (uint32_t)res);
    } else {
        kprintf("ps2: keyboard did not acknowledge reset\n");
    }
    if (kbd_send(DEV_ENABLE) < 0)
        kprintf("ps2: keyboard did not acknowledge enable\n");

    /*
     * Mouse: reset, defaults, reporting on - with the waits measured in
     * TIME. A laptop touchpad runs a self test of its own after a reset
     * and answers it half a second later or more, where the loop count
     * the keyboard uses is about a tenth of a second: the first real
     * machine's touchpad was taken for absent and everything it sent
     * afterwards thrown away. Twice, because a pad still busy with the
     * firmware's last command can miss the first reset.
     */
    g_have_mouse = 0;
    {
        int attempt;

        for (attempt = 1; attempt <= 2 && !g_have_mouse; attempt++) {
            uint8_t ack = 0, id = 0xFF;

            ps2_flush();
            if (ctl_cmd_data(CMD_WRITE_AUX, DEV_RESET) < 0 ||
                dev_read_ms(&ack, 1500) < 0) {
                kprintf("ps2: mouse reset %d: no answer\n", attempt);
                continue;
            }
            res = 0;
            if (dev_read_ms(&res, 1500) < 0) res = 0;   /* self test */
            dev_read_ms(&id, 300);                      /* device id */
            kprintf("ps2: mouse reset %d: ack 0x%02x, self test 0x%02x, "
                    "id 0x%02x\n", attempt, (uint32_t)ack, (uint32_t)res,
                    (uint32_t)id);
            if (ack != DEV_ACK || res != DEV_SELFTEST_OK) continue;

            if (aux_send_ms(DEV_DEFAULTS, 500) == 0 &&
                aux_send_ms(DEV_ENABLE, 500) == 0)
                g_have_mouse = 1;
            else
                kprintf("ps2: mouse did not take defaults and enable\n");
        }
    }
    if (!g_have_mouse)
        kprintf("ps2: no mouse responding, keyboard only\n");

    ps2_flush();

    irq_install(1, kbd_irq);
    irq_unmask(1);
    if (g_have_mouse) {
        irq_install(12, mouse_irq);
        irq_unmask(12);
    }

    kprintf("ps2: config 0x%02x, translation %s, pointer starts at %d,%d\n",
            (uint32_t)cfg, (cfg & CFG_TRANSLATE) ? "on (set 1)" : "off",
            g_mx, g_my);
    g_ready = 1;
    return 0;
}

BOOL SwapMouseButton(BOOL swap)
{
    BOOL prev = (BOOL)g_swapped;

    g_swapped = swap ? 1 : 0;
    return prev;
}
