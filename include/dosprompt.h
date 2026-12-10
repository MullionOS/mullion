#ifndef WIN311_DOSPROMPT_H
#define WIN311_DOSPROMPT_H

/*
 * The MS-DOS Prompt - milestone 18.1. A console window over the VFS with
 * a command interpreter written here; no processor work, no real mode.
 * See dosprompt.c.
 */

/* At boot: the window class, made outside any task. */
void dosprompt_init(void);

/* Program Manager's item: a new prompt window. */
void dosprompt_open(void);

/*
 * A DOS program run in a window of its own, as 3.1's WinExec ran one:
 * PATH with ARGS, from DIR (X:\..., or NULL for C:'s root), the window
 * titled TITLE and closed when the program ends if CLOSE_AFTER. Returns
 * at once; the program runs from the window's message loop. 0, or -1
 * when every prompt is already open.
 */
int dosprompt_run(const char *path, const char *args, const char *dir,
                  const char *title, int close_after);

/* How many prompts are open. */
int dosprompt_open_count(void);

#endif
