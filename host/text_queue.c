/* (longshot) The Insert menu's and UI's text input (MkwVkHost.take_text, text_compose, text_area, clipboard_put): the
   typed characters' queue the window's thread fills and the menu drains, the input method's composition and where its
   windows go, the text for the system's clipboard. Both ends are by the window: in one process the executable's
   (host/rx_backend.c's vk_host names these), in the renderer's own process its window module's (gpu/proc/rp_window.c
   builds this file a second time, its MkwVkHost answering them there: the render-process plan, 7.2). Moved whole out of
   host/rx_backend.c; nothing in it changed. */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "../gpu/vk/vk_api.h"   /* (HOS_TEXT_*) */

int hos_keyboard_counts(int key);   /* nn_hid.c: shared menu/gameplay keyboard policy */

/* (longshot) typed text for the Insert menu's text fields (MkwVkHost.take_text): the window's thread puts each character and
   editing key in (host/display.c WM_CHAR and WM_KEYDOWN, host/posix/display_sdl.c SDL's text input and key events), the menu
   takes them out at its frames, in order. Nothing is kept while no field has the keyboard, and the window then takes no text
   (SDL's text input stopped: no input method's window over the game) */
void hos_display_paste(void);   /* display.c, posix/display_sdl.c: the clipboard's first line put in, on the window's thread */
void hos_display_text_area(void);   /* (version 66, the same files: the input method's windows placed again, hos_text_area) */
void hos_display_clipboard(void);   /* (version 66: the clipboard written, hos_clipboard_take) */
void hos_display_cursor(uint32_t shape);   /* (version 88, the same files: the cursor's shape, MKW_UI_CURSOR_*) */
enum { TEXT_QUEUE = 256 };
/* Private queue tag, stripped before take_text returns. Clipboard delivery is
   asynchronous: a controller's explicit paste must survive Keyboard Auto/Off. */
#define TEXT_PASTED 0x80000000u
static SRWLOCK text_lock = SRWLOCK_INIT;
static uint32_t text_queue[TEXT_QUEUE];
static unsigned text_first, text_n;
static volatile LONG text_focus;
/* whether a field has the keyboard (the window's thread: whether to take text and editing keys) */
int hos_text_focus(void) { return InterlockedCompareExchange(&text_focus, 0, 0); }
/* a character typed (a Unicode code point) or HOS_TEXT_KEY | an editing key; dropped while no field has the keyboard, or when
   the menu has not taken the last TEXT_QUEUE (it takes them at every frame), or when the keyboard policy refused it AT THIS
   EVENT. The refusal belongs at the event, not at the drain: the policy flips when a controller hot-plugs or unplugs, and
   judging at the drain lost input the player was allowed (text typed before a pad connected, dropped mid-frame) while a
   later unplug replayed presses that had been dropped (an old Enter or Escape). Pasted characters keep their source and
   survive the row whatever it says: the controller's Paste asked for them, not the keyboard. */
/* set by host/rp_game.c with the renderer in its own process: told of each character and composition, so the
   renderer's take_text asks again */
void (*hos_text_note)(void);
void hos_text_put(uint32_t c) {
    if (hos_text_note) hos_text_note();
    if (!hos_text_focus()) return;
    if (!(c & TEXT_PASTED) && !hos_keyboard_counts(0)) return;
    AcquireSRWLockExclusive(&text_lock);
    if (text_n < TEXT_QUEUE) text_queue[(text_first + text_n++) % TEXT_QUEUE] = c;
    ReleaseSRWLockExclusive(&text_lock);
}
/* Clipboard characters keep their source until dequeue; keyboard paste shortcuts
   check the policy before asking for the clipboard, controller paste does not. */
void hos_text_paste(uint32_t c) { hos_text_put(c | TEXT_PASTED); }
/* UTF-8 typed (SDL's text input) or pasted (first_line: up to its first line break), a character at a time; a broken
   sequence is left out */
void hos_text_put_utf8(const char *s, int first_line) {
    while (s && *s) {
        const unsigned char b = (unsigned char)*s++;
        const int more = b < 0x80 ? 0 : (b & 0xe0) == 0xc0 ? 1 : (b & 0xf0) == 0xe0 ? 2 : (b & 0xf8) == 0xf0 ? 3 : -1;
        uint32_t c = more == 0 ? b : more == 1 ? b & 0x1fu : more == 2 ? b & 0x0fu : b & 0x07u;
        int got = 0;   /* (continuation bytes taken; the byte that broke a sequence is read again as a character's first) */
        while (more > 0 && got < more && ((unsigned char)*s & 0xc0) == 0x80) c = c << 6 | ((unsigned char)*s++ & 0x3fu), got++;
        if (more < 0 || got < more) continue;
        if (first_line && (c == '\n' || c == '\r')) break;
        if (first_line) hos_text_paste(c); else hos_text_put(c);
    }
}
/* (version 66) the input method's composition, as the window's thread last had it (UTF-8; its caret in bytes, -1 its end) */
static char text_compose[256];
static int text_compose_n, text_compose_caret = -1;
int host_take_text(int focus, uint32_t *out, int max) {
    InterlockedExchange(&text_focus, focus != HOS_TEXT_OFF);
    if (focus == HOS_TEXT_PASTE) hos_display_paste();
    int n = 0;
    AcquireSRWLockExclusive(&text_lock);
    if (focus == HOS_TEXT_OFF) text_n = 0, text_compose_n = 0, text_compose_caret = -1;
    /* (no policy filter here: what reached the queue was allowed at its own event, and a later flip of the row or a
       controller hot-plug must neither lose it nor replay one that was refused at its event. Pasted characters carry
       TEXT_PASTED through to the menu, which tells keyboard typing from the controller's Paste) */
    for (; n < max && text_n; n++, text_n--, text_first = (text_first + 1) % TEXT_QUEUE)
        out[n] = text_queue[text_first] & ~TEXT_PASTED;
    ReleaseSRWLockExclusive(&text_lock);
    return n;
}
/* the window's thread: the input method's composition now (UTF-8, "" or NULL none), its caret caret_chars characters in (-1
   its end); cut at a character to fit */
void hos_text_compose(const char *utf8, int caret_chars) {
    if (hos_text_note) hos_text_note();
    size_t n = utf8 ? strlen(utf8) : 0;
    if (n >= sizeof text_compose) {
        n = sizeof text_compose - 1;
        while (n && ((unsigned char)utf8[n] & 0xc0) == 0x80) n--;
    }
    int caret = -1;
    if (caret_chars >= 0) {   /* (characters to bytes) */
        size_t at = 0;
        for (int k = 0; k < caret_chars && at < n; k++)
            do at++; while (at < n && ((unsigned char)utf8[at] & 0xc0) == 0x80);
        caret = (int)at;
    }
    AcquireSRWLockExclusive(&text_lock);
    if (hos_text_focus()) {
        if (n) memcpy(text_compose, utf8, n);
        text_compose_n = (int)n, text_compose_caret = caret;
    }
    ReleaseSRWLockExclusive(&text_lock);
}
int host_text_compose(char *out, int max, int *caret) {
    AcquireSRWLockExclusive(&text_lock);
    int n = text_compose_n < max ? text_compose_n : 0;   /* (out of room: none, rather than a piece) */
    if (n && out) memcpy(out, text_compose, (size_t)n);
    if (caret) *caret = n ? text_compose_caret : -1;
    ReleaseSRWLockExclusive(&text_lock);
    return n;
}
/* (version 66) where a field's caret is, as fractions of the window's picture: the window's thread places the input method's
   windows there (hos_text_area) */
static float text_area_at[4];
static LONG text_area_serial, text_area_read;
void host_text_area(const float r[4], uint32_t width, uint32_t height) {
    if (!r || !width || !height) return;
    const float f[4] = {r[0] / (float)width, r[1] / (float)height, r[2] / (float)width, r[3] / (float)height};
    AcquireSRWLockExclusive(&text_lock);
    const int same = !memcmp(f, text_area_at, sizeof f);
    if (!same) memcpy(text_area_at, f, sizeof f), text_area_serial++;
    ReleaseSRWLockExclusive(&text_lock);
    if (!same) hos_display_text_area();
}
/* the window's thread: 1 and the caret's place (fractions of the client area) when it moved since the last call */
int hos_text_area(float out[4]) {
    AcquireSRWLockExclusive(&text_lock);
    const int moved = text_area_read != text_area_serial;
    if (moved) memcpy(out, text_area_at, sizeof text_area_at), text_area_read = text_area_serial;
    ReleaseSRWLockExclusive(&text_lock);
    return moved;
}
/* (version 66) text for the system's clipboard, copied: the window's thread writes it (hos_clipboard_take) */
static char *clipboard_next;
void host_clipboard_put(const char *utf8, size_t len) {
    if (!utf8 || !len || len > (1u << 20)) return;
    char *c = (char *)malloc(len + 1);
    if (!c) return;
    memcpy(c, utf8, len), c[len] = 0;
    AcquireSRWLockExclusive(&text_lock);
    char *old = clipboard_next;
    clipboard_next = c;
    ReleaseSRWLockExclusive(&text_lock);
    free(old);
    hos_display_clipboard();
}
/* the window's thread: the text to put on the clipboard (NUL-terminated UTF-8, the caller's to free), NULL none */
char *hos_clipboard_take(void) {
    AcquireSRWLockExclusive(&text_lock);
    char *c = clipboard_next;
    clipboard_next = NULL;
    ReleaseSRWLockExclusive(&text_lock);
    return c;
}
