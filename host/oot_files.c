/* (save profiles) Save files as on the N64: File 1, File 2 and File 3, each a player of its own with its own saves.

   The remake keeps one save per console user: its account's save folder, <user>\save\<uid> (the game's autosaves and its
   manual saves, its options). Here each file is a user of its own, uid {N, 0x5a3c9e1f0b7d2468} for File N, so File 1 is the
   one user every earlier build had and its saves stay where they were.

   The renderer's file select (gpu/vk/vk_menu.cpp, "the file select") shows at the renderer's start, before the game's first
   frame, and calls hos_file_chosen. The game's account calls (host/nn_applet.c) wait for that choice: the game's main thread
   holds at its first TryOpenPreselectedUser, before it mounts its save. When no file select can show (no window, no Vulkan,
   an older renderer) display.c calls hos_file_default once the renderer's start returns: the last file played, else File 1.

   HOS_FILE=1, 2 or 3: that file, no file select (test runs). The names and the last file: <user>\save\files.ini. */
#include "hos.h"
#include "../gpu/vk/compat/longshot_env.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

extern const char *hos_user_dir;   /* (host/nn_fs.c) */

static volatile LONG chosen;   /* 1 to 3; 0 while the file select shows */
static HANDLE chosen_event;
static INIT_ONCE event_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK make_event(PINIT_ONCE once, PVOID param, PVOID *context) {
    (void)once, (void)param, (void)context;
    chosen_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    return TRUE;
}
static void event_ready(void) { InitOnceExecuteOnce(&event_once, make_event, NULL, NULL); }

void hos_file_chosen(int file) {
    if (file < 1 || file > 3) file = 1;
    event_ready();
    if (InterlockedCompareExchange(&chosen, file, 0) == 0) hos_log("files: File %d chosen", file);
    SetEvent(chosen_event);
}

/* the last file played, from files.ini's last= (1 when there is none) */
static int last_file(void) {
    char path[MAX_PATH], line[256];
    snprintf(path, sizeof path, "%s\\save\\files.ini", hos_user_dir ? hos_user_dir : "user");
    FILE *f = fopen(path, "r");
    int last = 1;
    if (!f) return last;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "last=", 5)) {
            const int n = atoi(line + 5);
            if (n >= 1 && n <= 3) last = n;
        }
    fclose(f);
    return last;
}

/* (display.c, once the renderer's start has returned) a file when none was chosen: no file select showed */
void hos_file_default(void) {
    if (chosen) return;
    const int file = last_file();
    hos_log("files: no file select showed: File %d, the last one played", file);
    hos_file_chosen(file);
}

/* (the renderer: rx_backend.c's vk_host) the user folder, the saves' and files.ini's */
const char *hos_files_user_dir(void) { return hos_user_dir ? hos_user_dir : "user"; }

/* the chosen file, waited for while the file select shows */
int hos_file_wait(void) {
    if (chosen) return (int)chosen;
    static volatile LONG env_checked;
    if (!InterlockedExchange(&env_checked, 1)) {
        const int e = env_int("HOS_FILE", 0);
        if (e >= 1 && e <= 3) {
            hos_log("files: HOS_FILE=%d", e);
            hos_file_chosen(e);
            return (int)chosen;
        }
    }
    event_ready();
    hos_log("files: the game waits for the file select");
    WaitForSingleObject(chosen_event, INFINITE);
    return (int)chosen;
}

/* ---- (save profiles) the title menu's "Choose Profile" ------------------------------------------------------------------
   The title's layout has a fourth button, Pa_Button_03, that the game never shows. host/oot_menu.c (title_row_tick) puts the
   row under the title's last button: Down there moves the game's focus onto that hidden button (the game's highlight leaves
   the last row), and the overlay (gpu/vk/vk_menu.cpp) draws "Choose Profile" with its highlight. While the row has the focus or
   the profile list is open, the game gets no buttons (hos_profile_input): the host and the overlay take them. A held button
   that the game did not get stays out of the game until it is let go, so the press that leaves the row moves nothing. */
static volatile LONG own_input;    /* 0 the game's, 1 the row has the focus, 2 the profile list is open */
static volatile LONG64 seen_buttons;
static volatile LONG list_asked;
static volatile LONG list_open;

uint64_t hos_profile_input(uint64_t buttons, int32_t stick[4]) {
    static uint64_t after;      /* (buttons held when the host let go of the input: out until released) */
    static int stick_after;
    uint64_t b = buttons;
    if (stick[1] > 16000) b |= 1ULL << 17;    /* (the stick as the Switch's StickL bits: Up 17, Down 19) */
    if (stick[1] < -16000) b |= 1ULL << 19;
    InterlockedExchange64(&seen_buttons, (LONG64)b);
    if (own_input == 1) {   /* (the row has the game's focus: its navigation stays the game's, A is the host's) */
        after |= buttons & 1;
        return buttons & ~after;
    }
    if (own_input) {
        after = buttons, stick_after = 1;
        memset(stick, 0, 4 * sizeof *stick);
        return 0;
    }
    after &= buttons;
    if (stick_after && (stick[1] > 8000 || stick[1] < -8000 || stick[0] > 8000 || stick[0] < -8000)) memset(stick, 0, 2 * sizeof *stick);
    else stick_after = 0;
    return buttons & ~after;
}
uint64_t hos_profile_buttons(void) { return (uint64_t)InterlockedCompareExchange64(&seen_buttons, 0, 0); }
void hos_profile_own(int level) {
    if (list_open) level = 2;
    InterlockedExchange(&own_input, level);
}
void hos_profile_list_ask(void) {
    InterlockedExchange(&list_open, 1);
    InterlockedExchange(&own_input, 2);
    InterlockedExchange(&list_asked, 1);
    hos_log("files: Choose Profile: the profile list opens");
}
int hos_profile_list_is_open(void) { return list_open; }
/* (the overlay, once a present) 1 once after A on the row */
int hos_profile_list_asked(void) { return InterlockedExchange(&list_asked, 0); }
/* (the overlay) the profile list closed: 0 nothing chosen (back to the row), else the file chosen (the overlay restarts the
   game when it is another file) */
void hos_profile_list_closed(int file) {
    InterlockedExchange(&list_open, 0);
    InterlockedExchange(&own_input, 1);
    hos_log("files: the profile list closed (%s%d)", file ? "File " : "", file);
}
int hos_current_file(void) { return (int)chosen; }

/* ---- the row's place, from host/oot_menu.c to the overlay ---- */
static SRWLOCK row_lock = SRWLOCK_INIT;
static float row_x, row_y, row_spacing;
static int row_focused;
static int64_t row_seen_ns;
void hos_title_row_set(float x, float y, float spacing, int focused) {
    AcquireSRWLockExclusive(&row_lock);
    row_x = x, row_y = y, row_spacing = spacing, row_focused = focused, row_seen_ns = hos_now_ns();
    ReleaseSRWLockExclusive(&row_lock);
}
/* 1 while the row shows (placed in the last 150 ms): out {x, y, focused, spacing}, the layout's units */
int hos_title_row(float out[4]) {
    AcquireSRWLockShared(&row_lock);
    const int shown = row_seen_ns && hos_now_ns() - row_seen_ns < 150000000;
    out[0] = row_x, out[1] = row_y, out[2] = (float)row_focused, out[3] = row_spacing;
    ReleaseSRWLockShared(&row_lock);
    return shown;
}

/* ---- the mouse over the profile list (host/oot_menu.c mouse_tick, while the list is open: the game's menus' mouse, as
   display.c gives it them), to the overlay. The overlay points and clicks its own lines with it ---- */
static SRWLOCK ptr_lock = SRWLOCK_INIT;
static int ptr_got, ptr_xywh[4];
static uint32_t ptr_pressed;
static int64_t ptr_ns;
void hos_profile_pointer_put(int got, int x, int y, int w, int h, uint32_t pressed) {
    AcquireSRWLockExclusive(&ptr_lock);
    ptr_got = got, ptr_xywh[0] = x, ptr_xywh[1] = y, ptr_xywh[2] = w, ptr_xywh[3] = h, ptr_pressed |= pressed;
    ptr_ns = hos_now_ns();
    ReleaseSRWLockExclusive(&ptr_lock);
}
/* (the overlay) 1 the cursor shown over the window, 2 hidden (the pad in use), 0 none; xywh: the cursor in the window's
   pixels and the window's size; pressed: the buttons pressed since the last call (HOS_MOUSE_*) */
int hos_profile_pointer(int xywh[4], uint32_t *pressed) {
    AcquireSRWLockExclusive(&ptr_lock);
    const int got = ptr_ns && hos_now_ns() - ptr_ns < 200000000 ? ptr_got : 0;
    memcpy(xywh, ptr_xywh, sizeof ptr_xywh);
    *pressed = got ? ptr_pressed : 0, ptr_pressed = 0;
    ReleaseSRWLockExclusive(&ptr_lock);
    return got;
}
