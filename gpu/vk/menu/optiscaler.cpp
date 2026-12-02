// (longshot) OptiScaler's rows (github.com/optiscaler/OptiScaler, a mod beside the game as winmm.dll), on Windows:
// - Graphics → OptiScaler, after the Upscaler: Off (the default) or On, saved as optiscaler= with the other rows. The builder
//   reads that line before it starts the game, and puts OptiScaler (shipped with Longshot, unchanged) beside it, or takes
//   out what it put there and renames a player's own aside (winmm.dll.off, back when On): so it applies when the game
//   starts again. Its help names Longshot's own upscalers first and the
//   licences (OptiScaler GPL-3.0, fakenvapi MIT). OptiScaler's own frame generation is off for good: on Vulkan its only kind
//   (Nukem's) made a black picture on Longshot's DLSS FG, and Longshot's own FSR 3.1 FG does what it would; the builder
//   ships no Nukem's DLL and keeps its frame generation lines off, its key too (-1). Longshot's own is in Graphics.
// The others show only while OptiScaler is in the game (foreign_dlls.h):
// - Graphics → Open OptiScaler closes this menu and presses OptiScaler's own menu key for it: OptiScaler's menu chooses its
//   upscaler and frame generation, and Longshot copies none of its settings. The key is in its line, not its value: the
//   Controls tab shows and chooses it.
// - Controls → OptiScaler menu key chooses that key, its line of [Menu] in the OptiScaler.ini beside its DLL, and only that
//   line (foreign_dlls::set_optiscaler_key_at; written beside it and moved
//   over it). Only keys Longshot does not use are offered (foreign_dlls::offered_keys: never Insert, F1, Esc, Home, Page
//   Up, Page Down, End, F10 or F11, foreign_dlls::key_clashes), none bound to one of the game's controls and none another
//   of OptiScaler's keys has. Its FPS overlay's keys have no row: Longshot has its own FPS counter, and the builder turns
//   them off. OptiScaler reads its ini once, at its start: a new key works after a restart, and until then Open
//   OptiScaler presses the one it started with. The builder writes F5 when it places OptiScaler; this row is for
//   a player who wants others, and OptiScaler put there by hand. A game that may not write its own folder (mod-api's
//   sandbox) says so and points to the launcher.
#include "menu_module.h"
#include "foreign_dlls.h"   // (the offered keys; the rest of it only in the game)
#include "menu/optiscaler.h"

#ifndef MENU_LAYOUT_ONLY
#include "upscaler_rows.h"   // (is_dlss: OptiScaler takes NVIDIA DLSS's inputs)
#include "vk_internal.h"     // (logf, host: the controls' keys)

#include <chrono>
#include <climits>
#include <cstdio>
#include <fstream>
#include <sstream>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#endif

#include <string>

namespace mkwvk {
#if defined(_WIN32) && !defined(MENU_LAYOUT_ONLY)
HWND app_window();   // (vk_main.cpp: the game's window)
#endif

namespace {
constexpr int kMenu = 0;   // (its place in foreign_dlls::kOptiScalerKeys)
/// (the Controls rows' values: 0 the ini's own key when it is none of the offered ones, else 1 + its place in
/// foreign_dlls::offered_keys; never saved in longshot_options.ini: the ini is OptiScaler's)
int key_choice[1] = {0};
#ifndef MENU_LAYOUT_ONLY
std::string ini_path() {
    const ForeignDll* d = optiscaler_loaded();
    return d ? d->folder + "\\OptiScaler.ini" : std::string();
}
std::string read_ini_file() {
    std::ifstream ini(ini_path(), std::ios::binary);
    std::stringstream text;
    if (ini) text << ini.rdbuf();
    return text.str();
}
std::chrono::steady_clock::time_point ini_read{};
/// OptiScaler's ini as it is now (read again at most once a second: the player may change a key in OptiScaler's own menu,
/// which saves the ini)
const std::string& ini() {
    static std::string text;
    const auto now = std::chrono::steady_clock::now();
    if (optiscaler_loaded() && (!ini_read.time_since_epoch().count() || now - ini_read >= std::chrono::seconds(1)))
        ini_read = now, text = read_ini_file();
    return text;
}
/// One of OptiScaler's keys as its ini says now (kOptiScalerKeys[which]); its own default for auto, -1 when off
int key_of(int which) { return foreign_dlls::optiscaler_key_at(ini(), which); }
/// (the keys OptiScaler runs with until the game starts again: each the ini's before a row here first changed it)
int started_key[1] = {INT_MIN};
int live_key(int which) { return started_key[which] != INT_MIN ? started_key[which] : key_of(which); }
/// (a change of a key was refused: the game may not write its own folder, as mod-api's sandbox keeps it)
bool write_refused = false;

bool loaded() { return optiscaler_loaded() != nullptr; }
/// (its version as the lines say it: the release's number, short of its build ("0.9.5-final (90d9568)": 0.9.5))
std::string upscale_version(const std::string& v) {
    const std::string n = v.substr(0, v.find_first_of(" -("));
    return n.empty() ? std::string("(version unknown)") : n;
}
std::string name_of(int vk) { return vk < 0 ? std::string("None") : foreign_dlls::key_name(vk); }
/// The game's control that has vk in either keyboard slot (HOS_SW_*/HOS_KEY_*), or -1: one key press would work both
/// that control and OptiScaler's
int bound_control(int vk) {
    if (vk > 0 && host && host->binding)
        for (int b = 0; b < HOS_KEY_N; b++)
            if (host->binding(HOS_BIND_KEY, b, 0) == vk || host->binding(HOS_BIND_KEY, b, 1) == vk) return b;
    return -1;
}
/// (" which Minus uses too" for a key a control has, "" else: a line's warning)
std::string bound_words(int vk) {
    const int b = bound_control(vk);
    if (b < 0) return std::string();
    const char* name = menu_control_name(b);
    return name ? std::string(", which the game's ") + name + " control uses too" : std::string(", which a game control uses too");
}
/// Whether vk is taken for which: one of the game's controls has it (either keyboard slot), or another of OptiScaler's keys
bool taken(int vk, int which) {
    if (bound_control(vk) >= 0) return true;
    for (int k = 0; k < foreign_dlls::kOptiScalerKeyCount; k++)
        if (k != which && key_of(k) == vk) return true;
    return false;
}

// ---- Graphics → OptiScaler ----
bool windows() {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}
/// (On: whether it is in the game now, or comes at the next start; Off while it is in: put there by hand, the builder's is
/// gone at the next start)
const char* switch_line(int v, int variant) {
    if (variant > 0) return nullptr;
    static const char* const off_in = "Off: OptiScaler leaves when the game starts again. A copy you put there yourself is "
                                      "renamed winmm.dll.off until On.";
    if (variant == 0) return off_in;   // (the tallest, for the presenter's height)
    static std::string line;
    const ForeignDll* d = optiscaler_loaded();
    if (v && d)
        line = "On: OptiScaler " + upscale_version(d->version) + " is in the game. Its menu: Open OptiScaler, or " +
               name_of(live_key(kMenu)) + ".";
    else if (v)
        line = "On: OptiScaler comes in when the game starts again (Restart now).";
    else if (d)
        line = off_in;
    else
        line = "Off: Longshot's own upscalers alone.";
    return line.c_str();
}

// ---- Graphics → Open OptiScaler ----
/// (why it can't press OptiScaler's menu key now, or nullptr)
const char* open_locked() {
    const int key = live_key(kMenu);
    if (key < 0) return "OptiScaler's menu key is off: choose one in Controls, OptiScaler menu key, then start the game again.";
    if (foreign_dlls::key_clashes(key)) {
        static std::string line;
        line = "OptiScaler's menu key is " + name_of(key) +
               ", which Longshot uses too: choose another in Controls, OptiScaler menu key, then start the game again.";
        return line.c_str();
    }
    if (bound_control(key) >= 0) {   // (pressed here, it would work that control too)
        static std::string line;
        line = "OptiScaler's menu key is " + name_of(key) + bound_words(key) +
               ": choose another in Controls, OptiScaler menu key, then start the game again.";
        return line.c_str();
    }
    return nullptr;
}
/// (its key, OptiScaler's version and signer, what it gets from the Upscaler row; Longshot's own upscalers first)
const char* about(int, int variant) {
    if (variant > 0) return nullptr;
    if (const char* why = open_locked()) return why;   // (an Action row's locked reason shows nowhere else)
    static std::string line;
    const ForeignDll* d = optiscaler_loaded();
    if (!d) return nullptr;
    // (its key, what it is, then what it gets from the Upscaler row: short, Longshot's own upscalers are in the OptiScaler
    // row's help)
    line = "Key: " + name_of(live_key(kMenu)) + " (Controls). OptiScaler " + upscale_version(d->version) +
           (d->signer.empty() ? ", not signed. " : ", signed by " + d->signer + ". ");
    const bool dlss_here = (upscalers_available() & upscaler_rows::bit(upscaler_rows::DLSS)) != 0;
    if (upscaler_rows::is_dlss(upscaler())) line += "It gets NVIDIA DLSS's inputs.";
    else if (dlss_here) line += "Choose NVIDIA DLSS or DLAA as the Upscaler: OptiScaler takes their inputs.";
    else line += "Turn the NVIDIA DLSS module on in the launcher: OptiScaler takes its inputs.";
    return line.c_str();
}
/// OptiScaler's menu key as its window hook sees it, posted to the game's window: down, then up (it toggles on the up).
/// For closing its open menu, where SendInput would not do: OptiScaler 0.9.5 detours SendInput and drops the game's
/// while its menu is open
void post_menu_key(int key) {
#ifdef _WIN32
    if (const HWND w = app_window()) {
        const UINT scan = MapVirtualKeyW((UINT)key, MAPVK_VK_TO_VSC);
        PostMessageW(w, WM_KEYDOWN, (WPARAM)key, (LPARAM)(1 | (scan << 16)));
        PostMessageW(w, WM_KEYUP, (WPARAM)key, (LPARAM)(1 | (scan << 16) | (1u << 30) | (1u << 31)));
    }
#else
    (void)key;
#endif
}
#ifdef _WIN32
// ---- OptiScaler's menu key kept from it while this menu is open (optiscaler_menu_tick) ----
// OptiScaler 0.9.5 sees its key in the game window's messages (it subclasses the window: post_menu_key reaches it the same
// way). A window procedure of ours, put above OptiScaler's the first time this menu opens, drops that key's messages while
// the menu is open, and while OptiScaler's menu waits to be opened (open_pending): OptiScaler opens its menu only when this
// one has closed, never over it or over the restart question. The menu reads keys by their state (GetAsyncKeyState), which
// the messages do not change: it still sees the key. Left in place after, passing everything on
std::atomic<int> kept_key{0}, kept_live{0};   // (the keys kept from OptiScaler now: its ini's, the one it runs with; 0 none)
std::atomic<int> kept_down{0};                // (a key whose down was kept: its up is too, whenever it comes, or OptiScaler,
                                              // which toggles its menu on the key's release, would open it then)
WNDPROC next_proc = nullptr;
LRESULT CALLBACK keep_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP) {
        const int k = (int)wp;
        const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        if (k > 0 && (k == kept_key.load() || k == kept_live.load())) {
            if (down) kept_down = k;
            else if (kept_down.load() == k) kept_down = 0;
            return 0;
        }
        if (!down && k > 0 && kept_down.load() == k) {
            kept_down = 0;
            return 0;
        }
    }
    return CallWindowProcW(next_proc, w, msg, wp, lp);
}
/// (a key to keep from OptiScaler: its own and not one of Longshot's (Insert, OptiScaler's "auto", stays the menu's))
int keepable(int key) { return key > 0 && !foreign_dlls::key_clashes(key) ? key : 0; }
/// OptiScaler's key kept from it (keep) or given back; our window procedure put in the first time it is kept
void keep_key(bool keep) {
    if (!keep || !loaded()) {
        kept_key = 0, kept_live = 0;
        return;
    }
    static bool placed = false;
    if (!placed) {
        const HWND w = app_window();
        if (!w) return;
        placed = true;
        // (the procedure it calls on set first: a message may come on the window's thread as soon as it is in)
        next_proc = (WNDPROC)GetWindowLongPtrW(w, GWLP_WNDPROC);
        if (!next_proc || !SetWindowLongPtrW(w, GWLP_WNDPROC, (LONG_PTR)keep_proc)) {
            logf("menu: OptiScaler's menu key could not be kept from it while this menu is open (error %lu)", GetLastError());
            next_proc = nullptr;
            return;
        }
        logf("menu: OptiScaler's menu key kept from it while this menu is open");
    }
    if (!next_proc) return;
    kept_key = keepable(key_of(kMenu)), kept_live = keepable(live_key(kMenu));
}
#endif
// ---- OptiScaler's menu opened once this menu has closed (Open OptiScaler, or its key pressed with this menu open) ----
bool open_pending = false;   // (asked: this menu closes first, the restart question answered first when one comes)
int open_frames = 0;         // (frames since it was asked: the close is taken a frame or two later, menu_tick)
/// Close this menu, then open OptiScaler's once it has closed (optiscaler_menu_tick)
void ask_open() {
    open_pending = true, open_frames = 0;
    menu_close();
}
void open() {
    if (open_locked()) return;
    ask_open();
}

// ---- Controls → OptiScaler menu key ----
template <int W> int sync_choice() {
    const int key = key_of(W);
    const auto& keys = foreign_dlls::offered_keys();
    for (size_t i = 0; i < keys.size(); i++)
        if (keys[i] == key) return (int)i + 1;
    return 0;
}
template <int W> std::string key_text(int v) {
    const auto& keys = foreign_dlls::offered_keys();
    return name_of(v >= 1 && v <= (int)keys.size() ? keys[v - 1] : key_of(W));
}
/// (the next offered key in dir that is not taken; the ini's own (0) is never stepped to)
template <int W> int step_key(int v, int dir) {
    const auto& keys = foreign_dlls::offered_keys();
    const int n = (int)keys.size();
    int at = v < 1 ? (dir > 0 ? 0 : n + 1) : v;
    for (int tries = 0; tries < n; tries++) {
        at += dir;
        if (at < 1) at = n;
        if (at > n) at = 1;
        if (!taken(keys[at - 1], W)) return at;
    }
    return v;
}
/// Whether the game may write OptiScaler.ini now (file_writable, foreign_dlls.h: opened for writing and closed, nothing
/// written; asked again at most every 5 seconds). Where it may not (mod-api's sandbox keeps the game from writing its own
/// folder, or a read-only file), the row is locked before a change rather than refused after one: the builder sets the key
bool ini_writable() {
    static bool writable = true;
    static std::chrono::steady_clock::time_point asked{};
    const auto now = std::chrono::steady_clock::now();
    if (!asked.time_since_epoch().count() || now - asked >= std::chrono::seconds(5))
        asked = now, writable = file_writable(ini_path());
    return writable;
}
const char* key_locked() {
    if (ini_writable()) return nullptr;
    static std::string line;
    line = "OptiScaler's menu key is " + name_of(key_of(kMenu)) +
           ". The game may not change OptiScaler.ini here: the launcher's builder sets the key (F5) when it starts the game.";
    return line.c_str();
}
template <int W> const char* key_hint(int v, int variant) {
    if (variant > 0) return nullptr;
    if (const char* why = key_locked()) return why;
    if (write_refused)
        return "OptiScaler.ini could not be changed from the game. The launcher's builder sets the key (F5) when it starts the "
               "game; or change the line under [Menu] in OptiScaler.ini yourself, with the game closed.";
    static std::string line;
    const int key = key_of(W);
    line.clear();
    if (v == 0 && foreign_dlls::key_clashes(key))
        line = "This key is " + name_of(key) + ", which Longshot uses too: choose another. ";
    else if (bound_control(key) >= 0)   // (a key it already had, F5 the builder's, bound to a control since)
        line = "This key is " + name_of(key) + bound_words(key) + ": choose another. ";
    line += std::string("Saved as ") + foreign_dlls::kOptiScalerKeys[W].name +
            " in OptiScaler's own OptiScaler.ini (that line only). Longshot's keys, keys bound to the game's controls and "
            "OptiScaler's other key are not offered, and the game's controls can't be bound to this one.";
    if (started_key[W] != INT_MIN && started_key[W] != key)
        line += " OptiScaler reads it when the game starts: start the game again to use it.";
    return line.c_str();
}
/// The chosen key into OptiScaler's ini (beside it, then moved over it in one step)
template <int W> void key_changed(int v) {
    const auto& keys = foreign_dlls::offered_keys();
    const std::string path = ini_path();
    if (v < 1 || v > (int)keys.size() || path.empty()) return;
    const int before = key_of(W);
    const std::string text = foreign_dlls::set_optiscaler_key_at(read_ini_file(), W, keys[v - 1]);
    const std::string temp = path + ".longshot.tmp";
    bool ok = false;
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << text;
        ok = (bool)out.flush();
    }
#ifdef _WIN32
    ok = ok && MoveFileExA(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileA(temp.c_str());
#else
    ok = ok && std::rename(temp.c_str(), path.c_str()) == 0;
#endif
    ini_read = {};   // (read again: the rows show what the ini says now)
    const char* what = foreign_dlls::kOptiScalerKeys[W].what;
    if (!ok) {
        write_refused = true;
        logf("menu: OptiScaler.ini could not be written: its %s key stays %s", what, name_of(before).c_str());
        return;
    }
    if (started_key[W] == INT_MIN) started_key[W] = before;
    logf("menu: OptiScaler's %s key set to %s in OptiScaler.ini, for its next start", what, name_of(keys[v - 1]).c_str());
}
#endif
}  // namespace

#ifndef MENU_LAYOUT_ONLY
void optiscaler_keys_tick(bool esc_down, bool esc_pressed, bool esc_counts, bool focused) {
    // (from the moment Esc goes down: whether the window's press of it came within 80 ms, the key held or not by then (a
    // quick tap is shorter); its state can come a frame before the press)
    static bool was_down = false, waiting = false, came = false;
    static std::chrono::steady_clock::time_point since{};
    const auto now = std::chrono::steady_clock::now();
    if (!focused || !esc_counts || !loaded()) {
        was_down = waiting = false;
        return;
    }
    if (esc_down && !was_down) waiting = true, came = false, since = now;
    was_down = esc_down;
    if (!waiting) return;
    came = came || esc_pressed;
    if (came) {
        waiting = false;   // (the game had it: OptiScaler's menu was not open)
        return;
    }
    if (now - since < std::chrono::milliseconds(80)) return;
    waiting = false;
    const int key = live_key(kMenu);
    if (key < 0 || foreign_dlls::key_clashes(key)) return;   // (its key is off, or Longshot's: pressing it would do more)
    logf("menu: Esc in OptiScaler's menu: its menu key (%s) given to its window hook to close it", name_of(key).c_str());
    post_menu_key(key);
}
bool optiscaler_key_reserved(int vk) {
    if (vk <= 0 || !loaded()) return false;
    return key_of(kMenu) == vk || live_key(kMenu) == vk;
}
void optiscaler_menu_tick(bool menu_open, bool controls_page, bool asking, bool focused) {
#ifdef _WIN32
    const int key = live_key(kMenu);
    const bool usable = loaded() && key > 0 && !foreign_dlls::key_clashes(key);
    const bool down = usable && (GetAsyncKeyState(key) & 0x8000) != 0;
    // (its key pressed with this menu open, anywhere but the Controls page and the restart question: as Open OptiScaler)
    static bool was_down = false;
    if (focused && down && !was_down && menu_open && !controls_page && !asking && !open_pending) {
        logf("menu: OptiScaler's menu key (%s) pressed: this menu closes, then OptiScaler's opens", name_of(key).c_str());
        ask_open();
    }
    was_down = down;
    if (open_pending) {
        open_frames++;
        if (menu_restarting() || !usable) {
            open_pending = false;   // (Restart now: nor in the game that starts again, which has nothing of this)
            logf("menu: OptiScaler's menu not opened: %s", usable ? "the game restarts" : "its key is off or Longshot's");
        } else if (menu_open && !asking && open_frames > 3) {
            open_pending = false;   // (this menu stayed open, or the question went back to it: not closed)
        } else if (!menu_open && !down) {   // (closed, Later answered, and the key let go: its release was kept)
            open_pending = false;
            keep_key(false);
            post_menu_key(key);
            logf("menu: OptiScaler's menu opened (%s given to its window hook), this menu closed", name_of(key).c_str());
        }
    }
    keep_key(menu_open || open_pending);
#else
    (void)menu_open, (void)controls_page, (void)asking, (void)focused;
#endif
}
#endif

MENU_MODULE(optiscaler) {
    menu::tab("graphics")
        .row({.key = "optiscaler",
              .label = "OptiScaler",
              // (three short paragraphs: what it is, what it needs (Longshot's own upscalers first), the licences)
              .help = "An open-source mod by its own authors, shipped unchanged. It can swap the upscaler, from a menu of its "
                      "own (its frame generation stays off: Longshot's own is below). Applies when the game starts again.\n\n"
                      "Needs NVIDIA DLSS or DLAA as the Upscaler (the DLSS module), and the FSR 4 or XeSS module for those "
                      "inside it. Longshot's own come first: FSR 3.1 is built in; DLSS, FSR 4 and XeSS are modules.\n\n"
                      "OptiScaler: GPL-3.0. fakenvapi: MIT.",
              .kind = menu::Kind::Toggle,
              .value = &opts.optiscaler,
              .lo = 0, .hi = 1,
              .restart = true,
              .preset_exempt = true,
              .shown = MENU_HOOK(windows),
              .hint = MENU_HOOK(switch_line)},
             menu::after("handheld_profile").order(12))
        .row({.key = "optiscaler_menu",
              .label = "Open OptiScaler",
              .help = "Opens OptiScaler's own menu, where its upscaler is chosen. This menu closes first.",
              .kind = menu::Kind::Action,
              .shown = MENU_HOOK(loaded),
              .locked = MENU_HOOK(open_locked),
              .hint = MENU_HOOK(about),
              .on_activate = MENU_HOOK(open)},
             menu::after("handheld_profile").order(13));
    menu::tab("controls")
        .row({.key = "optiscaler_key",
              .label = "OptiScaler menu key",
              .help = "The key that opens OptiScaler's own menu (OptiScaler, a mod added beside the game). Works after the game "
                      "starts again.",
              .value = &key_choice[kMenu],
              .lo = 0, .hi = foreign_dlls::kOfferedKeyCount,
              .preset_exempt = true,
              .shown = MENU_HOOK(loaded),
              .locked = MENU_HOOK(key_locked),
              .text = MENU_HOOK(key_text<kMenu>),
              .hint = MENU_HOOK(key_hint<kMenu>),
              .step_fn = MENU_HOOK(step_key<kMenu>),
              .on_change = MENU_HOOK(key_changed<kMenu>),
              .unsaved = true,
              .sync = MENU_HOOK(sync_choice<kMenu>)},
             menu::after("menu_shortcut").order(1));
}

}  // namespace mkwvk
