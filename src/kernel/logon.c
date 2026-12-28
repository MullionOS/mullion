/*
 * logon.c - THE LOGON BOX, and the one that makes a password list.
 *
 * WfW 3.11 asked for a logon name and a password as it started, and the
 * password opened that user's password list. Mullion has one person and
 * no logon name, so the box asks for the password alone; Cancel starts
 * the session with the list shut, as WfW's did, and nothing saved in it
 * is used until something asks for it again.
 *
 * Built by hand rather than from a template, as Program Manager's Run
 * box is: native code has no resource file to keep one in.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#include "logon.h"
#include "pwl.h"
#include "wlan.h"
#include "user.h"
#include "window.h"
#include "dialog.h"
#include "font.h"
#include "serial.h"
#include "fwcfg.h"

#define IDC_INFO    100
#define IDC_PASS    101
#define IDC_CONFIRM 102

#define W           340
#define MARGIN      12
#define BTN_W       64
#define BTN_H       24
#define FIELD_H     (FONT_HEIGHT + 6)
#define LABEL_W     110


static void wipe(char *p, int n)
{
    volatile char *v = p;

    while (n--) *v++ = 0;
}

static void clear(HWND dlg, int id)
{
    SetDlgItemText(dlg, id, "");
    SetFocus(GetDlgItem(dlg, id));
}

/* ------------------------------------------------------------------ */
/* Opening                                                             */

static BOOL unlock_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    char pass[128];
    int r;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SendMessage(GetDlgItem(dlg, IDC_PASS), EM_LIMITTEXT, 120, 0);
        SetFocus(GetDlgItem(dlg, IDC_PASS));
        return FALSE;

    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, IDC_PASS, pass, (int)sizeof pass);
            r = pwl_unlock(pass);
            wipe(pass, (int)sizeof pass);
            clear(dlg, IDC_PASS);
            if (r == 0) {
                EndDialog(dlg, IDOK);
            } else if (r == -1) {
                MessageBox(dlg, "That password does not open the password "
                           "list. Type it again, or choose Cancel to go on "
                           "without your saved passwords.",
                           "Welcome to Mullion", MB_OK);
                SetFocus(GetDlgItem(dlg, IDC_PASS));
            } else {
                MessageBox(dlg, "The password list is damaged and cannot be "
                           "read.", "Welcome to Mullion", MB_OK);
                EndDialog(dlg, IDCANCEL);
            }
            return TRUE;
        }
        if ((int)wp == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

static void field(HWND dlg, int y, const char *label, int id)
{
    CreateWindow("STATIC", label, SS_LEFT | WS_CHILD | WS_VISIBLE,
                 MARGIN, y + 3, LABEL_W, FONT_HEIGHT, dlg, (HMENU)0, 0, NULL);
    CreateWindow("EDIT", "", ES_PASSWORD | ES_AUTOHSCROLL | WS_BORDER
                 | WS_TABSTOP | WS_CHILD | WS_VISIBLE,
                 MARGIN + LABEL_W, y, W - MARGIN * 2 - LABEL_W, FIELD_H, dlg,
                 (HMENU)id, 0, NULL);
}

static void buttons(HWND dlg, int y)
{
    CreateWindow("BUTTON", "OK", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_GROUP
                 | WS_CHILD | WS_VISIBLE,
                 W - MARGIN - BTN_W * 2 - 8, y, BTN_W, BTN_H, dlg,
                 (HMENU)IDOK, 0, NULL);
    CreateWindow("BUTTON", "Cancel", BS_PUSHBUTTON | WS_TABSTOP | WS_CHILD
                 | WS_VISIBLE,
                 W - MARGIN - BTN_W, y, BTN_W, BTN_H, dlg, (HMENU)IDCANCEL,
                 0, NULL);
}

static HWND info_box(const char *caption, const char *text, int lines,
                     int fields, HWND owner, DLGPROC proc, int *y)
{
    int h = MARGIN + lines * FONT_HEIGHT + MARGIN
          + fields * (FIELD_H + 8) + MARGIN / 2 + BTN_H + MARGIN;
    HWND dlg = dlg_open(caption, W, h, owner, proc);

    if (!dlg) return 0;
    *y = MARGIN;
    CreateWindow("STATIC", text, SS_LEFT | WS_CHILD | WS_VISIBLE, MARGIN, *y,
                 W - MARGIN * 2, lines * FONT_HEIGHT + 2, dlg,
                 (HMENU)IDC_INFO, 0, NULL);
    *y += lines * FONT_HEIGHT + MARGIN;
    return dlg;
}

int logon_unlock(HWND owner)
{
    HWND dlg;
    int y;

    if (pwl_unlocked()) return 1;
    if (!pwl_exists()) return 0;
    dlg = info_box("Welcome to Mullion",
                   "Type your password to open your saved passwords.", 1, 1,
                   owner, unlock_proc, &y);
    if (!dlg) return 0;
    field(dlg, y, "&Password:", IDC_PASS);
    y += FIELD_H + 8 + MARGIN / 2;
    buttons(dlg, y);
    if (dlg_run(dlg, 0) != IDOK) {
        kprintf("logon: cancelled, the password list stays shut\n");
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Making one                                                          */

static BOOL create_proc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp)
{
    char a[128], b[128];
    int same, k;

    (void)lp;
    switch (msg) {
    case WM_INITDIALOG:
        SendMessage(GetDlgItem(dlg, IDC_PASS), EM_LIMITTEXT, 120, 0);
        SendMessage(GetDlgItem(dlg, IDC_CONFIRM), EM_LIMITTEXT, 120, 0);
        SetFocus(GetDlgItem(dlg, IDC_PASS));
        return FALSE;

    case WM_COMMAND:
        if ((int)wp == IDOK) {
            GetDlgItemText(dlg, IDC_PASS, a, (int)sizeof a);
            GetDlgItemText(dlg, IDC_CONFIRM, b, (int)sizeof b);
            for (k = 0; a[k] && a[k] == b[k]; k++) { }
            same = a[k] == b[k];
            if (!a[0]) {
                MessageBox(dlg, "A password list needs a password.",
                           "Create Password List", MB_OK);
                clear(dlg, IDC_PASS);
            } else if (!same) {
                MessageBox(dlg, "The two passwords are not the same. Type "
                           "them again.", "Create Password List", MB_OK);
                SetDlgItemText(dlg, IDC_CONFIRM, "");
                clear(dlg, IDC_PASS);
            } else if (pwl_create(a) != 0) {
                MessageBox(dlg, "The password list could not be written to "
                           "the disk.", "Create Password List", MB_OK);
                EndDialog(dlg, IDCANCEL);
            } else {
                EndDialog(dlg, IDOK);
            }
            wipe(a, (int)sizeof a);
            wipe(b, (int)sizeof b);
            return TRUE;
        }
        if ((int)wp == IDCANCEL) {
            EndDialog(dlg, IDCANCEL);
            return TRUE;
        }
        return FALSE;
    }
    return FALSE;
}

int logon_create(HWND owner, int why)
{
    static const char *const text[] = {
        "Saved passwords are kept in a password list, which a password of "
        "your own protects. You will type it each time Mullion starts. If "
        "you forget it, the passwords in the list cannot be recovered.",
        "Your saved Wi-Fi passwords are stored unprotected. Choose a "
        "password to protect them: you will type it each time Mullion "
        "starts, and if you forget it, they cannot be recovered."
    };
    HWND dlg;
    int y;

    dlg = info_box("Create Password List", text[why ? 1 : 0], 4, 2, owner,
                   create_proc, &y);
    if (!dlg) return 0;
    field(dlg, y, "&Password:", IDC_PASS);
    y += FIELD_H + 8;
    field(dlg, y, "&Confirm Password:", IDC_CONFIRM);
    y += FIELD_H + 8 + MARGIN / 2;
    buttons(dlg, y);
    if (dlg_run(dlg, 0) != IDOK) {
        kprintf("logon: no password list made\n");
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* At startup                                                          */

/* Whether the startup box is still up: Program Manager's timer runs
   while it is, and what wants the list waits for the answer. */
static int g_boot_asking;

int logon_pending(void)
{
    return g_boot_asking;
}

void logon_boot(void)
{
    /* tools/pwltest.sh's: a list made with a known password, so that the
       logon box this boot shows can be photographed and answered. Only
       ever set by a harness. */
    if (fwcfg_flag("opt/mullion/pwlmake") && !pwl_exists()
        && pwl_create("mullion") == 0) {
        pwl_set("test:entry", "kept");
        pwl_lock();
    }
    g_boot_asking = 1;
    if (pwl_exists()) {
        if (logon_unlock(0)) wlan_unlocked();
    } else if (wlan_plaintext() && logon_create(0, LOGON_PROTECT)) {
        wlan_unlocked();
    }
    g_boot_asking = 0;
}
