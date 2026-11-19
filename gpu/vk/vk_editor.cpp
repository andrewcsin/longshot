// (longshot) The map editor's mode, markers and panel (vk_editor.h). The placed objects come from the host as an immutable snapshot
// (MkwVkHost.map_acquire, host/map_editor_data.c); which of them get a dot, and where, is vk_editor_logic.h's and map_editor.h's;
// this file is the state, the input and the drawing.
//
// THREADS. tick() and draw() run on the thread that presents (vk_replay.cpp: menu_tick before, menu_record after, in one present), so
// the panel's state is that thread's alone. The scene's camera comes from the draws, on any recording thread: note_scene_draw keeps
// it under a mutex, and draw() copies it. The mode's flag is an atomic the host's option callback reads from other threads.
//
// DEAR IMGUI. The tree's context has no platform backend, so no input reaches it by itself. In editor mode this file feeds it, each
// frame, from what the tree already reads: the mouse (MkwVkHost.pointer: position, the buttons held and pressed, the wheel) and the
// text the host queues for a text field (MkwVkHost.take_text: typed characters and Left, Right, Home, End, Backspace, Delete,
// Return and Escape). Nothing else: no gamepad, no other keys. While the Insert menu is open the panel gets no input (the menu owns
// the mouse and the text). The present step renders ImGui's whole draw data (vk_imgui.cpp record_to: ImGui::Render, then
// ImGui_ImplVulkan_RenderDrawData), so real windows and widgets draw; the menu's own drawing is on the foreground list, over them.
#include "vk_editor.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <map>
#include <unordered_map>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "imgui.h"
#include "longshot_env.h"
#include "vk_editor_lights.h"   // map editor: the lights, boxes and their windows
#include "vk_editor_fly.h"   // map editor: the flight of the camera to a selected thing
#include "vk_editor_time.h"   // map editor: the time of day, frozen while the editor is on (the host holds it: host/hos_main.c editor_time_tick)
#include "vk_editor_look.h"   // map editor: the right mouse button held turns the free camera (the hold's state machine; host/display.c captures the mouse)
#include "vk_editor_abort.h"       // map editor: a stack to the log when the game aborts
#include "vk_editor_depth.h"       // map editor: the depth pick (a one-texel copy through the recorder, vk_editor_depth.cpp)
#include "vk_editor_depth_logic.h"
#include "vk_editor_commands.h"   // map editor: RX_VK_EDITOR_COMMANDS, a check's file of actions
#include "vk_editor_logic.h"
#include "vk_editor_tags.h"
#include "vk_imgui.h"
#include "vk_internal.h"
#include "vk_menu.h"
#include "vk_texture.h"
#include "../../host/hos_atomic_file.h"   // (a tag file is written whole or not at all)

namespace mkwvk::editor {
namespace {

namespace el = editor_logic;
namespace me = map_editor;

constexpr int kPanelKey = VK_F7;   // (hides and shows the panel: nothing else in the tree reads F7)
constexpr int kKey = VK_F8;   // (the mode's key: neither the game's controls by default, the Insert menu's keys (Insert, F1, Esc, F10),
                              // F9 (the dump key), F11 (full screen) nor RX_VK's other keys; a player can bind a control to it)
constexpr uint64_t kCameraBlock = 0x230;   // (the bytes of the scene's camera block read: vk_temporal.cpp's)

std::atomic<bool> g_on{false};

// ---- the scene's camera, from the draws ----
struct Camera {
    me::Mat4 view_proj;       // as taken: the 16 floats at 0x30 of the block, in their order
    uint64_t frame = 0;       // texture_frame_no() when taken
    uint64_t area = 0;        // of the target it came from: the largest of a frame wins
    uint32_t width = 0, height = 0;
    bool valid = false;
};
std::mutex g_camera_mu;
struct CameraAt {
    uint64_t frame = ~0ull;
    me::Mat4 view_proj;
};
CameraAt g_history[8];   // (the scene's matrix of the last frames: a depth is read a few frames after its copy, and unprojected with its own frame's camera)
Camera g_camera;
std::atomic<uint64_t> g_seen_frame{~0ull}, g_seen_area{0};   // (read without the lock: later draws of a frame skip the lock)

// ---- the picture's rectangle in the window ----
std::atomic<uint32_t> g_rect[4];

// ---- the panel's state (the presenting thread's) ----
struct Input {
    bool have = false;        // the cursor is over the window, no menu open
    int x = 0, y = 0, width = 0, height = 0;
    uint32_t held = 0, pressed = 0;
    int wheel = 0;
    std::vector<uint32_t> typed;
    bool want_text = false;   // a text field of the panel has the keyboard (ImGui's WantTextInput, last frame)
};
/// A mouse click made by a script (the `ui-click` verb): ImGui is given the position, then the button down for one frame and up for the next
struct ScriptMouse {
    bool active = false;
    float x = 0, y = 0;
    int phase = 0;
} g_script_mouse;
struct Panel {
    float marker_distance = 60.0f;
    char filter[64] = "";
    el::Calibration cal = el::default_calibration();
    el::Calibration logged;
    bool logged_cal = false;
    bool key_held = false;
    bool matrix_logged = false;
    const MkwVkMapSnapshot* snapshot = nullptr;   // held (map_acquire) while the mode is on
    int state = HOS_MAP_OFF;
    char reason[160] = "";
    Input in;
} g_panel;

bool read_enabled() { return env_on("HOS_MAP_EDITOR"); }

/// HOS_MAP_EDITOR=2: enter the mode by itself when a map's data has loaded (editor_logic::enters_by_itself)
bool g_auto_pending = env_int("HOS_MAP_EDITOR", 0) == 2;

void release_snapshot() {
    if (g_panel.snapshot && host && host->map_release) host->map_release(g_panel.snapshot);
    g_panel.snapshot = nullptr;
}

/// The host's snapshot as of now: kept while it is the same one, the old one let go when a new one comes
void refresh_snapshot() {
    if (!host || host->version < 36 || !host->map_acquire) {
        g_panel.state = HOS_MAP_OFF;
        snprintf(g_panel.reason, sizeof g_panel.reason, "the executable has no map data (host version %u)", host ? host->version : 0u);
        return;
    }
    const MkwVkMapSnapshot* now = nullptr;
    g_panel.state = host->map_acquire(&now, g_panel.reason, (int)sizeof g_panel.reason);
    if (now == g_panel.snapshot) {
        if (now) host->map_release(now);   // (the same: the hold it had stays, this one is given back)
        return;
    }
    release_snapshot();
    g_panel.snapshot = now;
}

editor_time::State g_time;   // (the pure state: the box, the last time set; kept until the editor is left for good)

/// What a time call says to the host and the log
void time_apply(const editor_time::Call& c) {
    if (!c.line.empty()) logf("vk: map editor: %s", c.line.c_str());
    if (c.make && host && host->version >= 44 && host->editor_time) host->editor_time(c.freeze, c.seconds, c.apply_now);
}

/// The editor's mode changed (entered, left): the time is held, or released
void time_sync(bool on) {
    if (on && !g_time.on) time_apply(editor_time::on_enter(&g_time));
    else if (!on && g_time.on) time_apply(editor_time::on_leave(&g_time));
}

/// The row at the top of the panel, on every tab: the Freeze time box and the time of day as a slider (hh:mm)
void draw_time_row() {
    bool freeze = g_time.freeze;
    if (ImGui::Checkbox("Freeze time", &freeze)) time_apply(editor_time::on_freeze_changed(&g_time, freeze));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", editor_time::freeze_tooltip());
    ImGui::SameLine();
    int minutes = editor_time::held_minutes(g_time);
    const std::string text = editor_time::hhmm(minutes);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderInt("##timeofday", &minutes, 0, editor_time::kDayMinutes - 1, text.c_str())) time_apply(editor_time::on_slider(&g_time, minutes));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Time of day (the game's own setter). %s", g_time.minutes < 0 ? "Not set yet: 12:00 is held." : "The last time you set is held.");
}

void toggle_key() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    const bool mine = pid == GetCurrentProcessId();
    const bool down = mine && (GetAsyncKeyState(kKey) & 0x8000) != 0;
    const bool queued = host && host->take_key_press && host->take_key_press(kKey);
    const bool press = host && host->take_key_press ? mine && queued : down && !g_panel.key_held;
    g_panel.key_held = down;
    if (!press) return;
    const bool on = !g_on.load(std::memory_order_relaxed);
    g_auto_pending = false;   // (the key was used: no entering by itself later)
    g_on.store(on, std::memory_order_relaxed);
    g_panel.matrix_logged = false;
    logf("vk: map editor: %s (F8)", on ? "on: the free camera, the free cursor and the markers" : "off");
}

/// This process's window is the one in front
bool own_window_in_front() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

/// Whether a key is held, with this process's window in front
bool key_down(int vk) { return own_window_in_front() && (GetAsyncKeyState(vk) & 0x8000) != 0; }

/// F7: hides and shows the panel (as F8 turns the mode on and off)
void panel_key() {
    static bool held = false;
    const bool down = key_down(kPanelKey);
    const bool queued = host && host->take_key_press && host->take_key_press(kPanelKey);
    const bool press = host && host->take_key_press ? queued && own_window_in_front() : down && !held;
    held = down;
    if (press) lights::toggle_windows();
}

void gather_input() {
    Input& in = g_panel.in;
    const bool menu = menu_is_open();
    MkwVkPointer p{};
    in.have = !menu && host && host->pointer && host->pointer(&p) != 0 && p.width > 0 && p.height > 0;
    if (in.have) {
        in.x = p.x, in.y = p.y, in.width = p.width, in.height = p.height;
        in.held = p.held, in.pressed |= p.pressed, in.wheel += p.wheel;
    } else {
        in.held = in.pressed = 0, in.wheel = 0;
    }
    if (in.want_text && !menu && host && host->version >= 22 && host->take_text) {
        uint32_t typed[64];
        const int n = host->take_text(HOS_TEXT_ON, typed, 64);
        in.typed.insert(in.typed.end(), typed, typed + std::clamp(n, 0, 64));
    } else {
        in.typed.clear();
    }
}

ImGuiKey key_of(uint32_t vk) {
    switch (vk) {
    case VK_LEFT: return ImGuiKey_LeftArrow;
    case VK_RIGHT: return ImGuiKey_RightArrow;
    case VK_HOME: return ImGuiKey_Home;
    case VK_END: return ImGuiKey_End;
    case VK_BACK: return ImGuiKey_Backspace;
    case VK_DELETE: return ImGuiKey_Delete;
    case VK_RETURN: return ImGuiKey_Enter;
    case VK_ESCAPE: return ImGuiKey_Escape;
    default: return ImGuiKey_None;
    }
}

/// What the tree reads, into ImGui's input queue, before the frame's widgets
void feed_imgui(ImGuiIO& io) {
    Input& in = g_panel.in;
    if (g_script_mouse.active) {
        io.AddMousePosEvent(g_script_mouse.x, g_script_mouse.y);
        if (g_script_mouse.phase == 0) io.AddMouseButtonEvent(0, true);
        else if (g_script_mouse.phase == 1) io.AddMouseButtonEvent(0, true);
        else io.AddMouseButtonEvent(0, false);
        if (++g_script_mouse.phase > 2) g_script_mouse.active = false;
        in.pressed = 0, in.wheel = 0;
        return;
    }
    if (in.have) {
        io.AddMousePosEvent((float)in.x * io.DisplaySize.x / (float)in.width, (float)in.y * io.DisplaySize.y / (float)in.height);
        static const uint32_t bits[3] = {HOS_MOUSE_LEFT, HOS_MOUSE_RIGHT, HOS_MOUSE_MIDDLE};
        for (int b = 0; b < 3; b++) {
            const bool held = (in.held & bits[b]) != 0;
            if ((in.pressed & bits[b]) && !held) io.AddMouseButtonEvent(b, true);   // (a click that began and ended between two frames)
            io.AddMouseButtonEvent(b, held);
        }
        if (in.wheel) io.AddMouseWheelEvent(0.0f, (float)in.wheel);
    } else {
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        for (int b = 0; b < 3; b++) io.AddMouseButtonEvent(b, false);
    }
    in.pressed = 0, in.wheel = 0;
    for (const uint32_t c : in.typed) {
        if (c & HOS_TEXT_KEY) {
            if (const ImGuiKey k = key_of(c & ~(uint32_t)HOS_TEXT_KEY); k != ImGuiKey_None) io.AddKeyEvent(k, true), io.AddKeyEvent(k, false);
        } else {
            io.AddInputCharacter(c);
        }
    }
    in.typed.clear();
}

const char* state_text(int state) {
    switch (state) {
    case HOS_MAP_LOADING: return "loading";
    case HOS_MAP_LOADED: return "loaded";
    case HOS_MAP_FAILED: return "failed";
    default: return "off";
    }
}

ImU32 colour_of(const MkwVkMapObject& o, int alpha) {
    return o.list == HOS_MAP_DYNAMIC ? IM_COL32(255, 168, 56, alpha) : IM_COL32(96, 224, 128, alpha);
}

// ============================ selection, tags, their file, the scripted actions ============================

bool g_click_pending = false;
float g_click_x = 0, g_click_y = 0;
std::atomic<uint32_t> g_scene_w{0}, g_scene_h{0};   // (the scene's target, from note_scene_draw)

enum Tab { kTabMap, kTabSelection, kTabLights, kTabScene, kTabCalibration };   // the panel's tabs

struct Work {
    // selection (by hash, so a new snapshot of the same map keeps it)
    bool has_sel = false;
    uint64_t sel_hash = 0;
    // the scene's data as indexed
    const MkwVkMapSnapshot* indexed = nullptr;
    std::unordered_map<uint64_t, uint32_t> index;   // hash -> place in the snapshot (the static list's first)
    std::map<std::string, std::string> record;      // the scene's lists now (placement_record)
    // the tags and their file
    el::TagFile file;
    bool dirty = false;
    std::chrono::steady_clock::time_point dirty_at;
    char kind[32] = "note";
    char label[96] = "";
    // the last frame
    lights::View lview;   // map editor: the lights module's view of it
    std::vector<el::Marker> markers;
    float picture_w = 1280, picture_h = 720;
    PresentRect rect = {0, 0, 1280, 720};
    me::Mat4 view_proj;
    me::Vec3 eye;
    bool have_eye = false;
    uint32_t tagged_drawn = 0;
    // the depth pick
    struct DepthAsk {   // a request waiting for its read (up to four at once: two picks in one frame work)
        int id = -1;
        float px = 0, py = 0;   // the window pixel asked
        PresentRect rect = {0, 0, 0, 0};
        uint32_t sw = 0, sh = 0;
        bool select = false;    // a click: the point picks the object (what one sees)
        bool hover = false;     // the hover's read: the owner of the point is outlined, nothing else is done with it
    };
    std::vector<DepthAsk> depth_asks;
    bool counters_due = false;   // the editor was on: the depth counters are told when it is left
    std::string depth_note;   // for the panel: why there is no exact point
    int tab_request = -1;   // a tab the panel is to show (an object was selected: Selection; a light: Lights)
    // the scripted actions
    std::vector<el::ScriptAction> script;
    size_t script_next = 0;
    bool script_read = false;
    uint32_t on_presents = 0;
} g_work;
editor_look::State g_look;   // the right mouse button's hold (vk_editor_look.h)
/// What the game's own data shows in the picture: all off by default (the editor shows the game and almost nothing else), switched on in the Advanced tab's View group
struct ViewSwitches {
    bool dots = false;     // a dot for each placed object near the camera
    bool labels = false;   // the actor names beside the near dots
    bool hint = true;      // the one line of help at the bottom of the picture
} g_view;
editor_fly::Flight g_flight;   // the camera's flight to a selected thing
std::chrono::steady_clock::time_point g_flight_at;

const MkwVkMapObject* object_of(uint64_t hash) {
    const MkwVkMapSnapshot* s = g_panel.snapshot;
    if (!s || s != g_work.indexed) return nullptr;
    const auto it = g_work.index.find(hash);
    return it == g_work.index.end() ? nullptr : &s->objects[it->second];
}

const me::Tag* tag_of(uint64_t hash) { return g_work.file.tags.find(hash); }

void mark_dirty() {
    g_work.dirty = true;
    g_work.dirty_at = std::chrono::steady_clock::now();
}

bool write_whole(const std::string& path, const std::string& text) { return hos_atomic_write(path.c_str(), text.data(), text.size()) != 0; }

/// The tags written whole or not at all (hos_atomic_write: the file beside it, flushed, then moved over), into the folder the host gives
/// (MkwVkHost.maps_dir); the renderer writes, as it does the language file and the options
bool save_now(const char* why) {
    Work& w = g_work;
    const el::TagFile::Saved r = w.file.save(w.record, write_whole);
    if (r == el::TagFile::Saved::kSaved) logf("vk: map editor: saved %zu tags to %s (%s)", w.file.tags.tags.size(), w.file.path.c_str(), why), w.dirty = false;
    else if (r == el::TagFile::Saved::kFailed) logf("vk: map editor: the tag file could not be written: %s", w.file.path.c_str());
    else if (r == el::TagFile::Saved::kUnchanged) w.dirty = false;
    return r == el::TagFile::Saved::kSaved || r == el::TagFile::Saved::kUnchanged;
}

static void save_before_reload() { save_now("before a map reload"); }

/// A new map's data: its index, its record, and its file read (a file that does not parse is left alone and told, with the reader's
/// position, and never written over without the user's word)
void on_new_snapshot(const MkwVkMapSnapshot* s) {
    Work& w = g_work;
    if (w.dirty) save_now("map changed");
    w.indexed = s, w.index.clear(), w.markers.clear(), w.has_sel = false, w.dirty = false;
    w.file.reset();
    if (!s) return lights::on_snapshot(nullptr, nullptr, nullptr);   // map editor
    size_t statics = 0;
    for (uint32_t i = 0; i < s->count; i++) {
        w.index.emplace(s->objects[i].hash, i);
        statics += s->objects[i].list == HOS_MAP_STATIC;
    }
    const MkwVkMapObject* o = s->objects;
    w.record = el::placement_record(s->count, statics, [o](size_t i) { return o[i].hash; });
    const char* dir = host && host->version >= 37 && host->maps_dir ? host->maps_dir() : nullptr;
    w.file.open(dir ? dir : "", s->scene, w.record);
    lights::set_save_hook(save_before_reload);
    lights::on_snapshot(host && host->version >= 38 ? s : nullptr, &w.file.edits, mark_dirty);   // map editor: the lights of the scene and the file's edits
    uint32_t missing = 0;
    for (const me::Tag& t : w.file.tags.tags) missing += t.hash && !w.index.count(t.hash);
    logf("vk: map editor: tags: %s: %s (%u missing from the scene)%s%s", w.file.path.c_str(), w.file.note.c_str(), missing,
         w.file.warning.empty() ? "" : "; the lists differ from the file's record: ", w.file.warning.c_str());
}

/// The depth pick: asks for the scene's depth at a window pixel (through the same rectangle the markers use). With RX_VK_EDITOR_DEPTH unset it does
/// nothing and says so: points are then the ray's hit on a box, told as approximate
/// The hover's read: one at a time, asked for only when the cursor has moved (lights::take_hover_pixel), and never noted in the panel
void request_hover_depth() {
    Work& w = g_work;
    if (!editor_depth::switch_on()) return;
    for (const Work::DepthAsk& a : w.depth_asks)
        if (a.hover) return;   // (one in flight)
    float x, y;
    if (!lights::take_hover_pixel(&x, &y)) return;
    const editor_depth::Texel t = editor_depth::texel_of(x, y, w.rect, g_scene_w.load(), g_scene_h.load());
    if (!t.ok) return;
    const int id = editor_depth::request(t.x, t.y);
    if (id < 0) return;
    Work::DepthAsk ask = {id, x, y, w.rect, g_scene_w.load(), g_scene_h.load(), false};
    ask.hover = true;
    w.depth_asks.push_back(ask);
}

void request_depth(float x, float y, bool select = false) {
    Work& w = g_work;
    if (!editor_depth::switch_on()) {
        w.depth_note = "depth pick off (RX_VK_EDITOR_DEPTH is not set): points are approximate, the ray's hit on a box";
        return;
    }
    const editor_depth::Texel t = editor_depth::texel_of(x, y, w.rect, g_scene_w.load(), g_scene_h.load());
    if (!t.ok) return;
    const int id = editor_depth::request(t.x, t.y);
    if (id < 0) {
        w.depth_note = editor_depth::status().empty() ? "the depth pick could not be asked for (the places are taken)" : editor_depth::status();
        return;
    }
    w.depth_asks.push_back({id, x, y, w.rect, g_scene_w.load(), g_scene_h.load(), select});
    w.depth_note = "reading the depth...";
}

void select_hash(uint64_t hash);

/// One waiting request's read arrived (or failed): its world point under the calibration's convention and the camera of the frame it was copied in
void finish_depth(const Work::DepthAsk& ask, editor_depth::Poll p, const editor_depth::Result& r, const std::string& why) {
    Work& w = g_work;
    if (ask.hover) {   // (the hover's read: the same point, the same rule as a click, and no note, no pick, no log)
        float d = 0;
        const bool ok = p != editor_depth::Poll::kFailed && editor_depth::decode_depth(editor_depth::kind_of_format(r.format), r.word, &d);
        me::Mat4 raw = g_work.view_proj;
        {
            std::lock_guard lk(g_camera_mu);
            if (p != editor_depth::Poll::kFailed && g_history[r.frame % 8].frame == r.frame) raw = g_history[r.frame % 8].view_proj;
            else if (g_camera.valid) raw = g_camera.view_proj;
        }
        const editor_depth::Point pt = ok ? editor_depth::world_point(ask.px, ask.py, ask.rect, ask.sw, ask.sh, d, g_panel.cal.conv, el::calibrated(raw, g_panel.cal)) : editor_depth::Point{};
        const float point[3] = {pt.world.x, pt.world.y, pt.world.z};
        lights::hover_depth(ok && pt.surface, point);
        return;
    }
    if (p == editor_depth::Poll::kFailed) {
        w.depth_note = why;
        return void(logf("vk: map editor: depth pick at (%.0f, %.0f): not read: %s", ask.px, ask.py, why.c_str()));
    }
    const editor_depth::Kind kind = editor_depth::kind_of_format(r.format);
    float d = 0;
    if (!editor_depth::decode_depth(kind, r.word, &d)) {
        w.depth_note = "the word read is not a depth";
        return void(logf("vk: map editor: depth pick at (%.0f, %.0f): word %#x of format %u is not a depth", ask.px, ask.py, r.word, r.format));
    }
    me::Mat4 raw = g_work.view_proj;   // (the camera of the frame the copy was made in, when it is still held)
    {
        std::lock_guard lk(g_camera_mu);
        if (g_history[r.frame % 8].frame == r.frame) raw = g_history[r.frame % 8].view_proj;
        else if (g_camera.valid) raw = g_camera.view_proj;
    }
    const editor_depth::Point pt = editor_depth::world_point(ask.px, ask.py, ask.rect, ask.sw, ask.sh, d, g_panel.cal.conv, el::calibrated(raw, g_panel.cal));
    if (!pt.surface) {
        w.depth_note = "no surface there (the sky)";
        lights::depth_arrived(ask.px, ask.py, false, nullptr);
        logf("vk: map editor: depth pick at (%.2f, %.2f): format %u, depth %.6f: no surface (the sky)", ask.px, ask.py, r.format, d);
        if (ask.select) {
            uint64_t sky_hash = 0;
            std::string sky_actor, sky_shape;
            float sky_dist = 0;
            if (lights::object_at_cursor(ask.px, ask.py, &sky_hash, &sky_actor, &sky_dist, &sky_shape)) {   // (water at the horizon writes no depth either)
                select_hash(sky_hash);
                logf("vk: map editor: pick table: clicked (%.0f, %.0f), no depth point, selected %s (%s, %.1f m)", ask.px, ask.py, sky_actor.c_str(), sky_shape.c_str(), (double)sky_dist);
            } else {
                logf("vk: map editor: pick table: clicked (%.0f, %.0f), no surface: the ray rule's choice stays (%s)", ask.px, ask.py, lights::ray_actor()[0] ? lights::ray_actor() : "nothing");
            }
        }
        return;
    }
    const float point[3] = {pt.world.x, pt.world.y, pt.world.z};
    w.depth_note = "exact: from the scene's depth";
    lights::set_pick(point, true);
    lights::depth_arrived(ask.px, ask.py, true, point);
    logf("vk: map editor: depth pick at (%.2f, %.2f): format %u, depth %.6f -> world %.3f %.3f %.3f (the frame %llu's camera)", ask.px, ask.py, r.format, d, point[0], point[1], point[2],
         (unsigned long long)r.frame);
    if (!ask.select) return;
    uint64_t hash = 0;
    std::string actor, shape;
    bool inside = false;
    float dist = 0;
    if (lights::object_at_point(point, &hash, &actor, &inside, &dist, &shape)) {
        select_hash(hash);
        logf("vk: map editor: pick table: clicked (%.0f, %.0f), point %.3f %.3f %.3f, selected %s (%s %s, %.3f m), the ray rule had %s", ask.px, ask.py, point[0], point[1], point[2],
             actor.c_str(), inside ? "inside box" : "nearest box", shape.c_str(), dist, lights::ray_actor()[0] ? lights::ray_actor() : "nothing");
    } else {
        logf("vk: map editor: pick table: clicked (%.0f, %.0f), point %.3f %.3f %.3f, no shape box near it: the ray rule's choice stays (%s)", ask.px, ask.py, point[0], point[1], point[2],
             lights::ray_actor()[0] ? lights::ray_actor() : "nothing");
    }
}

/// Every waiting request, once a tick, never waiting
void poll_depth() {
    Work& w = g_work;
    for (size_t i = 0; i < w.depth_asks.size();) {
        editor_depth::Result r;
        std::string why;
        const editor_depth::Poll p = editor_depth::poll(w.depth_asks[i].id, &r, &why);
        if (p == editor_depth::Poll::kWaiting) {
            i++;
            continue;
        }
        const Work::DepthAsk ask = w.depth_asks[i];
        w.depth_asks.erase(w.depth_asks.begin() + (std::ptrdiff_t)i);
        finish_depth(ask, p, r, why);
    }
}

void select_hash(uint64_t hash) {
    Work& w = g_work;
    if (!object_of(hash)) return;
    lights::deselect_light();   // (an object and a light are not selected together: F frames the one just chosen)
    w.has_sel = true, w.sel_hash = hash, w.tab_request = kTabSelection;
}

/// A left click at a picture pixel that the panel does not want: the nearest object's dot in the radius, else a light's marker or an object's
/// box (vk_editor_lights.h: the nearest, the same place again the next behind it), else nothing (the selection is cleared)
void click_at(float x, float y) {
    Work& w = g_work;
    const int i = el::pick_marker(w.markers, x, y, el::click_radius(w.picture_h));
    bool light_taken = true;   // (a light marker is not overruled by the depth point)
    if (i >= 0) {
        select_hash(g_panel.snapshot->objects[w.markers[(size_t)i].index].hash);
    } else if (const lights::Click c = lights::click(x, y, w.lview); c.object) {   // map editor: a light marker, or an object's body
        select_hash(c.hash);
        light_taken = false;
    } else if (!c.light) {
        w.has_sel = false;
        light_taken = false;
    }
    request_depth(x, y, !light_taken);   // (a click is when the depth is read: nothing is recorded without one)
}

void tag_selection(const char* kind, const char* label) {
    Work& w = g_work;
    const MkwVkMapObject* o = w.has_sel ? object_of(w.sel_hash) : nullptr;
    if (!o) return;
    me::Tag t;
    t.hash = w.sel_hash, t.actor = o->actor, t.kind = kind, t.label = label;
    w.file.tags.add_or_replace(t);
    mark_dirty();
    logf("vk: map editor: tag set: %s %016llx kind=%s label=%s", o->actor, (unsigned long long)w.sel_hash, kind, label);
}

/// A tag on a world point: the depth pick's, or (without the switch, or before it arrives) the ray's hit on a box, told as approximate
void tag_point(const char* kind, const char* label) {
    float p[3];
    bool exact = false;
    if (!lights::pick(p, &exact)) return void(logf("vk: map editor: point tag: no point has been clicked yet"));
    me::Tag t;
    t.has_point = true, t.point[0] = p[0], t.point[1] = p[1], t.point[2] = p[2], t.kind = kind, t.label = label;
    g_work.file.tags.add_or_replace(t);
    mark_dirty();
    logf("vk: map editor: point tag set (%s): %.2f %.2f %.2f kind=%s label=%s", exact ? "exact" : "approximate", p[0], p[1], p[2], kind, label);
}

void untag_selection() {
    Work& w = g_work;
    if (w.has_sel && w.file.tags.remove(w.sel_hash)) mark_dirty(), logf("vk: map editor: tag removed: %016llx", (unsigned long long)w.sel_hash);
}

std::string selection_report() {
    const Work& w = g_work;
    char line[900];
    const MkwVkMapObject* o = w.has_sel ? object_of(w.sel_hash) : nullptr;
    if (!o) return "selection: none";
    const me::Tag* t = tag_of(w.sel_hash);
    snprintf(line, sizeof line, "selection: actor=%s hash=%016llx list=%s model=%s/%s position=%.2f %.2f %.2f rotation=%.3f %.3f %.3f scale=%.2f %.2f %.2f distance=%.2f tag=%s%s%s",
             o->actor, (unsigned long long)o->hash, o->list == HOS_MAP_DYNAMIC ? "dynamic" : "static", o->model_project ? o->model_project : "-",
             o->model_name ? o->model_name : "-", o->position[0], o->position[1], o->position[2], o->rotation[0], o->rotation[1], o->rotation[2], o->scale[0],
             o->scale[1], o->scale[2], w.have_eye ? el::distance_between(w.eye, o->position) : -1.0f, t ? t->kind.c_str() : "none", t ? ": " : "",
             t ? t->label.c_str() : "");
    return line;
}

/// RX_VK_EDITOR_SCRIPT (el::parse_script): timed actions for a run with no mouse and no keys, in presents since the mode was entered
void run_script() {
    Work& w = g_work;
    if (!w.script_read) {
        w.script_read = true;
        editor_abort::install();
        if (const char* text = getenv("RX_VK_EDITOR_SCRIPT")) {
            std::string err;
            if (!el::parse_script(text, &w.script, &err)) logf("vk: map editor: RX_VK_EDITOR_SCRIPT is not used: %s", err.c_str()), w.script.clear();
            else logf("vk: map editor: RX_VK_EDITOR_SCRIPT: %zu actions", w.script.size());
        }
    }
    if (std::string cmds; el::take_commands(el::commands_path(), &cmds)) {   // map editor: a check's file of actions, run now
        std::vector<el::ScriptAction> more;
        std::string err;
        if (!el::parse_script(el::commands_to_script(cmds, w.on_presents), &more, &err)) logf("vk: map editor: RX_VK_EDITOR_COMMANDS: not run: %s", err.c_str());
        else w.script.insert(w.script.end(), more.begin(), more.end());
    }
    while (w.script_next < w.script.size() && w.script[w.script_next].at <= w.on_presents) {
        const el::ScriptAction& a = w.script[w.script_next++];
        const std::string& v = a.verb;
        float x = 0, y = 0;
        if (v == "click" || v == "depth") std::sscanf(a.args.c_str(), "%f,%f", &x, &y);
        if (lights::script_verb(v, a.args, w.has_sel, w.sel_hash)) {   // map editor: the light verbs
            if (const uint64_t g = lights::take_glow_choice()) select_hash(g);   // (glow next|prev)
            if (float cx, cy; lights::take_pending_click(&cx, &cy)) click_at(cx, cy);   // (click-actor)
            if (float ux, uy; lights::take_pending_ui_click(&ux, &uy)) g_script_mouse = {true, ux, uy, 0};   // (ui-click)
            if (float dx, dy; lights::take_pending_depth(&dx, &dy)) request_depth(dx, dy);   // (depth-actor)
        }
        else if (v == "click") click_at(x, y);
        else if (v == "depth") request_depth(x, y);
        else if (v == "point-tag") tag_point("note", a.args.c_str());
        else if (v == "select-hash") select_hash(std::strtoull(a.args.c_str(), nullptr, 16));
        else if (v == "select-name") {
            const MkwVkMapSnapshot* s = g_panel.snapshot;
            const MkwVkMapObject* best = nullptr;
            float best_d = FLT_MAX;
            bool best_seen = false;
            for (uint32_t i = 0; s && i < s->count; i++) {
                if (a.args != s->objects[i].actor) continue;
                const float d = w.have_eye ? el::distance_between(w.eye, s->objects[i].position) : 0.0f;
                const me::Vec3 at{s->objects[i].position[0], s->objects[i].position[1], s->objects[i].position[2]};
                const bool seen = w.have_eye && me::project(w.view_proj, at, g_panel.cal.conv, w.rect).status == me::ProjectStatus::kOk;   // (one in the picture first: the nearest may be behind the camera)
                if ((seen && !best_seen) || (seen == best_seen && d < best_d)) best_d = d, best = &s->objects[i], best_seen = seen;
            }
            if (best) select_hash(best->hash);
            else logf("vk: map editor: script: no object named %s", a.args.c_str());
        } else if (v == "time") {   // time <hh:mm>: the slider
            int h = 0, m = 0;
            if (std::sscanf(a.args.c_str(), "%d:%d", &h, &m) >= 1) time_apply(editor_time::on_slider(&g_time, h * 60 + m));
        } else if (v == "freeze") time_apply(editor_time::on_freeze_changed(&g_time, a.args.find("off") == std::string::npos));   // freeze on|off: the box
        else if (v == "clear") w.has_sel = false, lights::clear_selection();   // (as Escape does: the light and the surface too)
        else if (v == "tag") {
            const size_t sp = a.args.find_first_of(" \t");
            const std::string kind = a.args.substr(0, sp);
            std::string label = sp == std::string::npos ? "" : a.args.substr(sp + 1);
            const size_t b = label.find_first_not_of(" \t");
            label = b == std::string::npos ? "" : label.substr(b);
            tag_selection(kind.c_str(), label.c_str());
        } else if (v == "untag") untag_selection();
        else if (v == "save") save_now("script");
        else if (v == "report") {
            logf("vk: map editor: report: %s", selection_report().c_str());
            logf("vk: map editor: report: %zu tags, file %s (%s)%s%s; tagged markers drawn %u", w.file.tags.tags.size(), w.file.path.c_str(),
                 w.file.note.c_str(), w.file.warning.empty() ? "" : ", record differs: ", w.file.warning.c_str(), w.tagged_drawn);
            lights::report(w.has_sel, w.sel_hash);   // map editor
            editor_depth::log_counters("report");
            for (const me::Tag& t : w.file.tags.tags)
                logf("vk: map editor: report: tag hash=%016llx actor=%s kind=%s label=%s%s", (unsigned long long)t.hash, t.actor.c_str(), t.kind.c_str(),
                     t.label.c_str(), t.hash && !w.index.count(t.hash) ? " (missing from the scene)" : "");
        }
        logf("vk: map editor: script: %u:%s %s", a.at, v.c_str(), a.args.c_str());
    }
}

struct Frame {
    bool have_camera = false, fresh = false;
    Camera camera;
    me::Mat4 view_proj;   // calibrated
    me::Vec3 eye;
    bool have_eye = false;
    PresentRect rect = {0, 0, 0, 0};
    std::vector<el::Marker> markers;
    el::MarkerCounts counts;
};

void log_calibration_if_changed() {
    Panel& p = g_panel;
    const bool same = p.logged_cal && p.cal.transpose == p.logged.transpose && p.cal.conv.flip_y == p.logged.conv.flip_y &&
                      p.cal.conv.reversed == p.logged.conv.reversed && p.cal.conv.ndc_z_zero_to_one == p.logged.conv.ndc_z_zero_to_one;
    if (same) return;
    p.logged = p.cal, p.logged_cal = true;
    logf("vk: map editor: calibration: ndc_z_zero_to_one=%d reversed=%d flip_y=%d transpose=%d", p.cal.conv.ndc_z_zero_to_one,
         p.cal.conv.reversed, p.cal.conv.flip_y, p.cal.transpose);
}

Frame make_frame(uint32_t w, uint32_t h) {
    Frame f;
    {
        std::lock_guard lk(g_camera_mu);
        f.camera = g_camera;
    }
    const uint64_t now = texture_frame_no();
    f.have_camera = f.camera.valid;
    f.fresh = f.camera.valid && now - f.camera.frame <= 10;
    if (f.have_camera && !g_panel.matrix_logged) {
        g_panel.matrix_logged = true;
        const float* m = f.camera.view_proj.m;
        logf("vk: map editor: the scene's matrix as taken (%ux%u): %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g", f.camera.width,
             f.camera.height, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
    }
    f.rect = {g_rect[0].load(), g_rect[1].load(), g_rect[2].load(), g_rect[3].load()};
    if (!f.rect.w || !f.rect.h) f.rect = {0, 0, w, h};   // (no present rectangle yet: the whole image)
    f.view_proj = el::calibrated(f.camera.view_proj, g_panel.cal);
    f.have_eye = f.have_camera && el::camera_position(f.view_proj, &f.eye);
    const MkwVkMapSnapshot* s = g_panel.snapshot;
    if (s && f.fresh && f.have_eye) {
        const MkwVkMapObject* o = s->objects;
        f.markers = el::select_markers(
            s->count, [o](size_t i) { return o[i].position; }, [o](size_t i) { return std::string_view(o[i].actor); }, f.view_proj, f.eye,
            g_panel.marker_distance, g_panel.cal.conv, f.rect, g_panel.filter, el::kMaxMarkers, &f.counts);
        f.markers.erase(std::remove_if(f.markers.begin(), f.markers.end(), [](const el::Marker& m) { return !lights::object_index_shown((uint32_t)m.index); }), f.markers.end());   // (a filtered object has no dot)
    }
    return f;
}

constexpr ImU32 kTagColour = IM_COL32(255, 90, 220, 255);

void label_at(ImDrawList* dl, ImVec2 t, const char* text, ImU32 colour) {
    dl->AddText(ImVec2(t.x + 1, t.y + 1), IM_COL32(0, 0, 0, 230), text);
    dl->AddText(t, colour, text);
}

void draw_markers(const Frame& f, const ImGuiIO& io) {
    const MkwVkMapSnapshot* s = g_panel.snapshot;
    Work& w = g_work;
    w.tagged_drawn = 0;
    if (!s) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();   // (under the panel's windows and the menu)
    const float r = std::max(2.5f, io.DisplaySize.y * 0.0035f);
    const bool cursor = g_panel.in.have;
    const float cx = cursor ? (float)g_panel.in.x * io.DisplaySize.x / (float)g_panel.in.width : -1.0f;
    const float cy = cursor ? (float)g_panel.in.y * io.DisplaySize.y / (float)g_panel.in.height : -1.0f;
    size_t labels = 0;
    std::vector<char> drawn(s->count, 0);
    char text[200];
    const auto draw_one = [&](const MkwVkMapObject& o, ImVec2 at, bool near_label) {
        if (lights::covered(at.x, at.y)) return;   // map editor: not under the editor's own windows
        const me::Tag* t = w.file.tags.find(o.hash);
        const bool selected = w.has_sel && o.hash == w.sel_hash;
        dl->AddCircleFilled(at, r + 1.5f, IM_COL32(0, 0, 0, 200));
        dl->AddCircleFilled(at, t ? r + 1.0f : r, t ? kTagColour : colour_of(o, 255));
        if (selected) dl->AddCircle(at, r + 5.0f, IM_COL32(255, 255, 255, 255), 24, 2.0f);
        if (t) w.tagged_drawn++;
        if (t) {
            snprintf(text, sizeof text, "%s: %s", t->kind.c_str(), t->label.c_str());
            label_at(dl, ImVec2(at.x + r + 6.0f, at.y - ImGui::GetFontSize() * 1.1f), text, kTagColour);
        }
        if (selected || (near_label && labels < el::kMaxLabels)) {
            const ImVec2 where(at.x + r + 6.0f, at.y - ImGui::GetFontSize() * 0.1f);
            if (lights::claim_label(where.x, where.y, o.actor, selected)) {   // map editor: nearest first; a label that would overlap one placed is left out
                if (!selected) labels++;
                label_at(dl, where, o.actor, selected ? IM_COL32(255, 255, 120, 255) : IM_COL32(255, 255, 255, 255));
            }
        }
    };
    if (g_view.dots)
        for (const el::Marker& m : f.markers) {
            drawn[m.index] = 1;
            draw_one(s->objects[m.index], ImVec2(m.x, m.y), g_view.labels && el::wants_label(m, cx, cy));
        }
    // (the tagged and the selected object are drawn whatever the marker distance and the filter say, when they are in the picture)
    const auto extra = [&](uint64_t hash) {
        const auto it = w.index.find(hash);
        if (!g_view.dots || it == w.index.end() || drawn[it->second] || !f.have_eye) return;   // (the selected object has no dot or label unless dots are on: the card names it)
        const MkwVkMapObject& o = s->objects[it->second];
        const me::ProjectResult pr = me::project(f.view_proj, {o.position[0], o.position[1], o.position[2]}, g_panel.cal.conv, f.rect);
        if (pr.status != me::ProjectStatus::kOk) return;
        drawn[it->second] = 1;
        draw_one(o, ImVec2(pr.x, pr.y), false);
    };
    for (const me::Tag& t : w.file.tags.tags)
        if (t.hash) extra(t.hash);
    if (w.has_sel) extra(w.sel_hash);
    // (a tag on a point: a diamond)
    for (const me::Tag& t : w.file.tags.tags) {
        if (t.hash || !t.has_point || !f.have_eye) continue;
        const me::ProjectResult pr = me::project(f.view_proj, {t.point[0], t.point[1], t.point[2]}, g_panel.cal.conv, f.rect);
        if (pr.status != me::ProjectStatus::kOk) continue;
        const ImVec2 at(pr.x, pr.y);
        dl->AddQuadFilled(ImVec2(at.x, at.y - r - 2), ImVec2(at.x + r + 2, at.y), ImVec2(at.x, at.y + r + 2), ImVec2(at.x - r - 2, at.y), kTagColour);
        snprintf(text, sizeof text, "%s: %s", t.kind.c_str(), t.label.c_str());
        label_at(dl, ImVec2(at.x + r + 6.0f, at.y - ImGui::GetFontSize() * 0.5f), text, kTagColour);
        w.tagged_drawn++;
    }
}

/// The Selection tab: the selected object's details, its tag, the tags of the scene, then (vk_editor_lights.h) its materials with their emissive
/// entries, its bones and "add a light here"
void draw_selection_tab(float u) {
    Work& w = g_work;
    const MkwVkMapObject* o = w.has_sel ? object_of(w.sel_hash) : nullptr;
    ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.5f, 1.0f), "Selection (click a dot or an object)");
    if (o) {
        ImGui::TextWrapped("Actor: %s", o->actor);
        ImGui::Text("Hash: %016llx", (unsigned long long)o->hash);
        ImGui::Text("List: %s", o->list == HOS_MAP_DYNAMIC ? "dynamic" : "static");
        if (o->model_project) ImGui::TextWrapped("Model: %s / %s%s", o->model_project, o->model_name, o->has_model ? "" : " (no file)");
        else ImGui::Text("Model: none");
        ImGui::Text("Position: %.2f  %.2f  %.2f", o->position[0], o->position[1], o->position[2]);
        ImGui::Text("Rotation: %.3f  %.3f  %.3f", o->rotation[0], o->rotation[1], o->rotation[2]);
        ImGui::Text("Scale: %.2f  %.2f  %.2f", o->scale[0], o->scale[1], o->scale[2]);
        if (w.have_eye) ImGui::Text("Distance: %.2f m", el::distance_between(w.eye, o->position));
    } else {
        ImGui::TextDisabled("nothing selected");
    }
    ImGui::Separator();
    ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.9f, 1.0f), "Tag");
    size_t nkinds = 0;
    const char* const* kinds = el::tag_kinds(&nkinds);
    for (size_t i = 0; i < nkinds; i++) {
        if (i) ImGui::SameLine();
        if (ImGui::SmallButton(kinds[i])) snprintf(w.kind, sizeof w.kind, "%s", kinds[i]);
    }
    ImGui::Text("Kind");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputText("##kind", w.kind, sizeof w.kind);
    ImGui::Text("Label");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputText("##label", w.label, sizeof w.label);
    ImGui::BeginDisabled(!o);
    if (ImGui::Button("Add / update")) tag_selection(w.kind, w.label);
    ImGui::SameLine();
    ImGui::BeginDisabled(!(o && tag_of(w.sel_hash)));
    if (ImGui::Button("Remove")) untag_selection();
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    {   // the depth pick and what it is for
        ImGui::Separator();
        ImGui::TextColored(ImVec4(1.0f, 1.0f, 0.5f, 1.0f), "The clicked point");
        float p[3];
        bool exact = false;
        if (lights::pick(p, &exact)) ImGui::TextWrapped("%.2f  %.2f  %.2f (%s)", p[0], p[1], p[2], exact ? "exact: from the depth" : "approximate: the ray's hit on a box");
        else ImGui::TextDisabled("click in the picture for a point");
        if (!w.depth_note.empty()) ImGui::TextWrapped("%s", w.depth_note.c_str());
        else if (!editor_depth::switch_on()) ImGui::TextWrapped("Depth pick off (RX_VK_EDITOR_DEPTH is not set): points are approximate.");
        ImGui::BeginDisabled(!lights::pick(p, &exact));
        if (ImGui::Button("Tag the picked point")) tag_point(w.kind, w.label);
        ImGui::EndDisabled();
        lights::draw_pick_actions();   // map editor: add a light at the clicked point, move the selected light to the next click
    }
    ImGui::Text("Tags in this scene: %zu", w.file.tags.tags.size());
    const float rows = ImGui::GetTextLineHeightWithSpacing();
    if (!w.file.tags.tags.empty() &&
        ImGui::BeginTable("tags", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit, ImVec2(0.0f, std::min((float)w.file.tags.tags.size() + 1.0f, 6.0f) * rows + 4.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Kind");
        ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Object");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < w.file.tags.tags.size(); i++) {
            const me::Tag& t = w.file.tags.tags[i];
            const bool missing = t.hash && !w.index.count(t.hash);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID((int)i);
            if (ImGui::Selectable(t.kind.c_str(), w.has_sel && t.hash == w.sel_hash && t.hash, ImGuiSelectableFlags_SpanAllColumns) && t.hash && !missing) select_hash(t.hash);
            ImGui::PopID();
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(t.label.c_str());
            if (ImGui::IsItemHovered() && ImGui::CalcTextSize(t.label.c_str()).x > ImGui::GetContentRegionAvail().x) ImGui::SetTooltip("%s", t.label.c_str());
            ImGui::TableSetColumnIndex(2);
            if (missing) ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "missing: %s", t.actor.c_str());
            else if (t.hash) ImGui::TextUnformatted(t.actor.c_str());
            else ImGui::Text("point %.1f %.1f %.1f", t.point[0], t.point[1], t.point[2]);   // (a tag of an older file's: nothing sets one any more)
        }
        ImGui::EndTable();
    }
    ImGui::Separator();
    lights::draw_object_tab(u, w.has_sel, w.sel_hash);   // map editor: its materials, bones, "add a light here"
}

/// What a click or a script's action works on: this frame's markers, picture and matrix. Made in draw() for each frame shown and, for a
/// scripted run, in tick() too, so a click does not wait for a picture to be drawn (a headless run draws only the presents that write a shot)
/// The camera's flight to a selected thing (a click on a row of a list, the F key): started from the present pose, one pose a frame through the host (MkwVkHost.editor_camera) with the easing of
/// vk_editor_fly.h, ended at once when the host says the user is driving the camera
void fly_frame(const Frame& f) {
    if (!host || host->version < 41 || !host->editor_camera || !f.have_eye) return;
    lights::FrameRequest req;
    if (lights::take_frame_request(&req)) {
        editor_geom::Obb box;
        float min_distance = 1.5f, fill[1] = {0.5f}, centre[3];
        std::string name;
        if (lights::frame_target(req, &box, &min_distance, fill, centre, &name)) {
            const float* m = f.view_proj.m;
            const double len = std::sqrt((double)m[12] * m[12] + (double)m[13] * m[13] + (double)m[14] * m[14]);
            if (len > 0) {
                const editor_geom::V eye = {f.eye.x, f.eye.y, f.eye.z}, forward = {(float)(m[12] / len), (float)(m[13] / len), (float)(m[14] / len)};
                const editor_fly::Pose from = {eye, editor_geom::add(eye, editor_geom::mul(forward, 10.0f))};
                const editor_fly::Pose to = editor_fly::end_pose(box, eye, 45.0f, fill[0], min_distance);
                editor_fly::start(&g_flight, from, to);
                g_flight_at = std::chrono::steady_clock::now();
                logf("vk: map editor: camera flight to %s: from %.1f %.1f %.1f to %.1f %.1f %.1f looking at %.1f %.1f %.1f", name.c_str(), (double)eye.x, (double)eye.y, (double)eye.z,
                     (double)to.eye.x, (double)to.eye.y, (double)to.eye.z, (double)to.target.x, (double)to.target.y, (double)to.target.z);
            }
        }
    }
    if (!g_flight.active) return;
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::chrono::duration<float>(now - g_flight_at).count();
    g_flight_at = now;
    editor_fly::Pose pose;
    if (!editor_fly::step(&g_flight, std::min(dt, 0.1f), &pose)) return;
    const float eye[3] = {pose.eye.x, pose.eye.y, pose.eye.z}, target[3] = {pose.target.x, pose.target.y, pose.target.z};
    if (!host->editor_camera(eye, target)) g_flight.active = false;   // (the user took the camera back)
}

void update_work_frame(const Frame& f, uint32_t w, uint32_t h) {
    Work& wk = g_work;
    wk.markers = f.markers, wk.picture_w = (float)w, wk.picture_h = (float)h, wk.rect = f.rect, wk.view_proj = f.view_proj, wk.eye = f.eye, wk.have_eye = f.have_eye;
    wk.lview = {f.view_proj, f.eye, f.have_eye && f.fresh, f.rect, g_panel.cal.conv, g_panel.marker_distance, (float)w, (float)h, false, -1.0f, -1.0f};   // map editor
    lights::frame(wk.lview);
    fly_frame(f);
}

void draw_matrix(const me::Mat4& m) {
    for (int r = 0; r < 4; r++)
        ImGui::Text("%10.4f %10.4f %10.4f %10.4f", m.m[r * 4], m.m[r * 4 + 1], m.m[r * 4 + 2], m.m[r * 4 + 3]);
}

/// The Map tab: the data's state, the counts, the marker distance and filter, the objects near the camera
void draw_map_tab(const Frame& f) {
    Panel& p = g_panel;
    const MkwVkMapSnapshot* s = p.snapshot;
    ImGui::TextColored(ImVec4(0.5f, 1.0f, 0.6f, 1.0f), "Editor: on (F8 leaves, F7 hides this panel)");
    ImGui::TextWrapped("Camera: WASD moves, hold the right mouse button to look, Q and E down and up, Shift faster; or the sticks.");
    if (p.state == HOS_MAP_FAILED) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "Data: failed: %s", p.reason);
    else ImGui::Text("Data: %s", state_text(p.state));
    if (p.state == HOS_MAP_OFF && p.reason[0]) ImGui::TextWrapped("%s", p.reason);
    if (s) {
        uint32_t statics = 0, models = 0;
        for (uint32_t i = 0; i < s->count; i++) statics += s->objects[i].list == HOS_MAP_STATIC, models += s->objects[i].has_model;
        ImGui::TextWrapped("Map: %s (generation %u)", s->scene, s->generation);
        ImGui::TextWrapped("Objects: %u (static %u, dynamic %u, with a model %u)", s->count, statics, s->count - statics, models);
    } else {
        ImGui::TextDisabled("Map: none yet");
    }
    if (f.have_eye && f.fresh) ImGui::Text("Camera: %.1f  %.1f  %.1f", f.eye.x, f.eye.y, f.eye.z);
    else ImGui::TextDisabled("%s", f.have_camera ? "Camera: not drawn lately" : "Camera: no scene camera taken yet");
    ImGui::Separator();
    ImGui::Text("Marker distance (metres)");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::SliderFloat("##distance", &p.marker_distance, 5.0f, 500.0f, "%.0f m", ImGuiSliderFlags_Logarithmic);
    ImGui::Text("Filter by actor name");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputText("##filter", p.filter, sizeof p.filter);
    ImGui::TextWrapped("Within range %u, in front of the camera %u, inside the picture %u, dots drawn %u (at most %zu)", f.counts.in_range, f.counts.in_front, f.counts.inside,
                       f.counts.drawn, el::kMaxMarkers);
    if (!(s && f.have_eye)) return;
    const MkwVkMapObject* o = s->objects;
    std::vector<el::Listed> listed = el::list_near(
        s->count, [o](size_t i) { return o[i].position; }, [o](size_t i) { return std::string_view(o[i].actor); }, f.eye, p.marker_distance, p.filter, el::kMaxListed);
    listed.erase(std::remove_if(listed.begin(), listed.end(), [](const el::Listed& l) { return !lights::object_index_shown((uint32_t)l.index); }), listed.end());   // (a filtered object is not listed)
    ImGui::Separator();
    ImGui::Text("Near the camera (%zu, nearest first):", listed.size());
    const float rows = ImGui::GetTextLineHeightWithSpacing();
    if (ImGui::BeginTable("near", 3, ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit, ImVec2(0.0f, std::max(rows * 6.0f, ImGui::GetContentRegionAvail().y)))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Actor", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Hash");
        ImGui::TableSetupColumn("Metres");
        ImGui::TableHeadersRow();
        ImGuiListClipper clip;
        clip.Begin((int)listed.size());
        while (clip.Step())
            for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
                const MkwVkMapObject& obj = s->objects[listed[(size_t)i].index];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::PushStyleColor(ImGuiCol_Text, colour_of(obj, 255));
                ImGui::PushID(i);
                if (ImGui::Selectable(obj.actor, g_work.has_sel && g_work.sel_hash == obj.hash, ImGuiSelectableFlags_SpanAllColumns)) select_hash(obj.hash), lights::request_frame_object(obj.hash);   // (a click on a row selects it and flies the camera there)
                ImGui::PopID();
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered() && ImGui::CalcTextSize(obj.actor).x > ImGui::GetContentRegionAvail().x) ImGui::SetTooltip("%s", obj.actor);   // (cut by the column: named in full)
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%016llx", (unsigned long long)obj.hash);
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%.1f", listed[(size_t)i].distance);
            }
        ImGui::EndTable();
    }
}

/// The Calibration tab: what the scene's matrix and depth conventions are (the dots must stay on their objects while the camera moves), then
/// what the files do not say (vk_editor_lights.h)
void draw_calibration_tab(const Frame& f) {
    Panel& p = g_panel;
    ImGui::TextWrapped("The dots must stay on their objects while the camera moves. Change these until they do.");
    ImGui::Checkbox("NDC z is 0 to 1 (Vulkan), not -1 to 1", &p.cal.conv.ndc_z_zero_to_one);
    ImGui::Checkbox("Depth reversed (1 at the near plane)", &p.cal.conv.reversed);
    ImGui::Checkbox("Flip the picture vertically", &p.cal.conv.flip_y);
    ImGui::Checkbox("Transpose the matrix", &p.cal.transpose);
    ImGui::SameLine();
    if (ImGui::Button("Reset")) p.cal = el::default_calibration();
    ImGui::Text("The matrix as taken (the scene's view-projection):");
    draw_matrix(f.camera.view_proj);
    if (f.have_camera) ImGui::TextWrapped("Scene target %ux%u, picture %u,%u %ux%u", f.camera.width, f.camera.height, f.rect.x, f.rect.y, f.rect.w, f.rect.h);
    ImGui::Separator();
    lights::draw_calibration();   // map editor: the rotation order, the rectangles, the boxes
}

/// The footer, on every tab: where the file is, whether there are changes not saved, and Save
void draw_footer() {
    Work& w = g_work;
    if (ImGui::Button("Save")) save_now("button");
    ImGui::SameLine();
    if (w.dirty) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "unsaved");
    else ImGui::TextDisabled("saved");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", w.file.path.c_str(), w.file.note.c_str());
    if (w.file.parse_failed) {
        ImGui::BeginDisabled(w.file.overwrite_ok);
        if (ImGui::Button("Overwrite the unreadable file on the next save")) w.file.overwrite_ok = true;
        ImGui::EndDisabled();
    }
    if (!w.file.warning.empty()) ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "other lists");
    if (!w.file.warning.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("The file was made against other lists: %s", w.file.warning.c_str());
}

bool tab_item(const char* name, int id) {
    return ImGui::BeginTabItem(name, nullptr, g_work.tab_request == id ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None);
}

/// The Edit tab: one line of help when nothing is selected, else the card of the selection (what it is and two large actions); the object's details fold away
void draw_edit_tab(float u) {
    Work& w = g_work;
    const MkwVkMapObject* o = w.has_sel ? object_of(w.sel_hash) : nullptr;
    if (!o) return;   // (nothing selected: the tab is empty)
    lights::draw_card(u, w.sel_hash);   // (only what serves the click; the object's own details are in Advanced, "Object details")
}

/// The Advanced tab: the View switches, the map's data and objects, the calibration
void draw_advanced_tab(const Frame& f, float u) {
    if (ImGui::CollapsingHeader("View", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Checkbox("A dot for each object near the camera", &g_view.dots);
        ImGui::Checkbox("Names beside the near dots", &g_view.labels);
        lights::draw_view_switches();
        ImGui::Checkbox("The hint line at the bottom of the picture", &g_view.hint);
    }
    if (ImGui::CollapsingHeader("Filters (what the editor shows and picks)")) lights::draw_filters();
    if (ImGui::CollapsingHeader("Object details (tags, model, bound, materials, bones, shapes)")) {
        if (g_work.has_sel) draw_selection_tab(u);
        else ImGui::TextDisabled("Select an object (click a surface) to see its details here.");
    }
    if (ImGui::CollapsingHeader("Map (the data, the objects)")) draw_map_tab(f);
    if (ImGui::CollapsingHeader("Calibration")) draw_calibration_tab(f);
    (void)u;
}

/// THE PANEL: one window, docked at the left edge by default (a third of the picture's width, never over 40 percent of it, its full height),
/// resizable and movable; F7 hides and shows it. Tabs: Map, Selection, Lights, Scene, Calibration. The save line stays at its bottom on every tab.
void draw_panel(const Frame& f, float u, uint32_t w, uint32_t h) {
    Work& wk = g_work;
    if (lights::take_light_selected()) wk.tab_request = kTabLights;   // map editor: a light was selected (a marker, a row, a script)
    if (const int t = lights::take_tab_request(); t >= 0) wk.tab_request = t;   // map editor: the `tab` verb
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(std::clamp((float)w / 3.0f, 280.0f, (float)w * 0.4f), (float)h), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(240.0f * u, (float)w * 0.4f), 200.0f * u), ImVec2((float)w * 0.4f, FLT_MAX));
    ImGui::SetNextWindowBgAlpha(0.92f);
    if (!ImGui::Begin("Map editor", nullptr, ImGuiWindowFlags_NoSavedSettings)) return void(ImGui::End());
    draw_time_row();
    if (const uint64_t picked = lights::take_glow_choice()) select_hash(picked);   // (a row of the list of marks chose an object)
    const float footer = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() * 3.0f + ImGui::GetStyle().ItemSpacing.y * 3.0f;
    if (ImGui::BeginChild("##tab", ImVec2(0.0f, -footer), false)) {
        if (ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_FittingPolicyScroll)) {
            if (tab_item("Edit", kTabSelection)) draw_edit_tab(u), ImGui::EndTabItem();
            if (tab_item("Lights", kTabLights)) lights::draw_lights_tab(u), ImGui::EndTabItem();   // map editor
            if (tab_item("Scene", kTabScene)) lights::draw_scene_tab(), ImGui::EndTabItem();   // map editor
            if (tab_item("Advanced", kTabMap)) draw_advanced_tab(f, u), ImGui::EndTabItem();   // (the map's data, the View switches, the calibration)
            ImGui::EndTabBar();
        }
    }
    ImGui::EndChild();
    wk.tab_request = -1;
    ImGui::Separator();
    if (ImGui::BeginChild("##footer", ImVec2(0.0f, 0.0f), false)) draw_footer();
    ImGui::EndChild();
    ImGui::End();
}

/// One line, at most once a second and only when a number changed (the camera's place to 0.1, its direction to 0.01), for a scripted
/// check that has no picture: the calibration, the counts of the markers, the camera
void log_summary_if_changed(const Frame& f) {
    struct Last {
        el::MarkerCounts counts;
        el::Calibration cal;
        int eye[3] = {0, 0, 0}, look[3] = {0, 0, 0};
        bool any = false;
    };
    static Last last;
    static std::chrono::steady_clock::time_point at;
    const auto now = std::chrono::steady_clock::now();
    if (last.any && now - at < std::chrono::seconds(1)) return;
    const Panel& p = g_panel;
    const int eye[3] = {(int)std::lround(f.eye.x * 10), (int)std::lround(f.eye.y * 10), (int)std::lround(f.eye.z * 10)};
    // (the direction it looks in: the matrix's w row, whose first three numbers are the forward direction in the world (w = depth along it, so w grows ahead): to 0.01.
    // It was printed with the opposite sign once: a log from before that fix says the reverse of where the camera looked)
    const float* m = f.view_proj.m;
    const double len = std::sqrt((double)m[12] * m[12] + (double)m[13] * m[13] + (double)m[14] * m[14]);
    const double lk = len > 0 ? 1.0 / len : 0.0;
    const int look[3] = {(int)std::lround(m[12] * lk * 100), (int)std::lround(m[13] * lk * 100), (int)std::lround(m[14] * lk * 100)};
    const el::MarkerCounts& c = f.counts;
    const bool same = last.any && c.in_range == last.counts.in_range && c.in_front == last.counts.in_front && c.inside == last.counts.inside &&
                      c.drawn == last.counts.drawn && p.cal.transpose == last.cal.transpose && p.cal.conv.flip_y == last.cal.conv.flip_y &&
                      p.cal.conv.reversed == last.cal.conv.reversed && p.cal.conv.ndc_z_zero_to_one == last.cal.conv.ndc_z_zero_to_one &&
                      eye[0] == last.eye[0] && eye[1] == last.eye[1] && eye[2] == last.eye[2] &&
                      look[0] == last.look[0] && look[1] == last.look[1] && look[2] == last.look[2];
    if (same || !f.have_camera) return;
    last.counts = c, last.cal = p.cal, last.any = true, at = now;
    std::memcpy(last.eye, eye, sizeof eye), std::memcpy(last.look, look, sizeof look);
    logf("vk: map editor: markers: within range %u, in front of the camera %u, inside the picture %u, drawn %u; calibration: ndc_z_zero_to_one=%d "
         "reversed=%d flip_y=%d transpose=%d; camera %.1f %.1f %.1f looking %.2f %.2f %.2f; distance %.0f m", c.in_range, c.in_front, c.inside, c.drawn,
         p.cal.conv.ndc_z_zero_to_one, p.cal.conv.reversed, p.cal.conv.flip_y, p.cal.transpose, f.eye.x, f.eye.y, f.eye.z, look[0] / 100.0, look[1] / 100.0, look[2] / 100.0, p.marker_distance);
}

}  // namespace

bool enabled() {
    static const bool on = read_enabled();
    return on;
}

bool active() { return enabled() && g_on.load(std::memory_order_relaxed); }

void tick() {
    if (!enabled()) return;
    toggle_key();
    if (g_auto_pending && !g_on.load(std::memory_order_relaxed)) {
        refresh_snapshot();
        if (el::enters_by_itself(env_int("HOS_MAP_EDITOR", 0), g_auto_pending, g_panel.state == HOS_MAP_LOADED)) {
            g_auto_pending = false;
            g_on.store(true, std::memory_order_relaxed);
            g_panel.matrix_logged = false;
            logf("vk: map editor: on by itself (HOS_MAP_EDITOR=2): a map's data is loaded");
        }
    }
    time_sync(g_on.load(std::memory_order_relaxed));
    if (!g_on.load(std::memory_order_relaxed)) {
        g_look = editor_look::State{};
        editor_depth::set_editor_on(false);   // (nothing is asked for or recorded with the mode off)
        if (!g_work.depth_asks.empty()) editor_depth::abandon_all(), g_work.depth_asks.clear();
        if (g_work.counters_due) editor_depth::log_counters("the editor was left"), g_work.counters_due = false;
        release_snapshot();
        if (g_work.indexed) on_new_snapshot(nullptr);   // (a change not saved yet is written first)
        g_panel.in = Input{};
        return;
    }
    panel_key();
    editor_depth::set_editor_on(true);
    g_work.counters_due = true;
    poll_depth();
    request_hover_depth();   // (one hover read at a time, when the cursor has moved)
    refresh_snapshot();
    if (g_panel.snapshot != g_work.indexed) on_new_snapshot(g_panel.snapshot);
    g_work.on_presents++;
    if (g_work.dirty && std::chrono::steady_clock::now() - g_work.dirty_at > std::chrono::milliseconds(1500)) save_now("a moment after a change");
    if (!g_work.script_read || g_work.script_next < g_work.script.size() || !el::commands_path().empty()) {   // (a script is waiting: its click needs this present's markers, drawn or not)
        uint32_t pw = g_rect[2].load(), ph = g_rect[3].load();
        if (!pw || !ph) pw = 1280, ph = 720;   // (no picture's place told yet: the default shot's size)
        update_work_frame(make_frame(pw, ph), pw, ph);
    }
    run_script();
    gather_input();
}

bool wants_frame() { return active(); }

void note_picture(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (!active()) return;
    g_rect[0].store(x), g_rect[1].store(y), g_rect[2].store(w), g_rect[3].store(h);
}

void draw(uint32_t w, uint32_t h) {
    if (!active()) return;
    ImGuiIO& io = ImGui::GetIO();
    {   // the look: a right press over the picture (not over the panel, which ImGui reported last frame) asks the host to turn the free camera with the mouse
        editor_look::Input li;
        li.editor_on = true, li.right_pressed = (g_panel.in.pressed & HOS_MOUSE_RIGHT) != 0, li.pointer_have = g_panel.in.have, li.over_panel = io.WantCaptureMouse;
        const bool can = host && host->version >= 40 && host->editor_look;
        li.host_looking = can && host->editor_look(0) != 0;
        if (can && editor_look::step(&g_look, li) == editor_look::Action::kAsk) (void)host->editor_look(1);
    }
    if ((g_panel.in.pressed & HOS_MOUSE_LEFT) && g_panel.in.have)   // (feed_imgui clears the presses: the click's place is kept first)
        g_click_pending = true, g_click_x = (float)g_panel.in.x * (float)w / (float)g_panel.in.width, g_click_y = (float)g_panel.in.y * (float)h / (float)g_panel.in.height;
    {   // F frames the selection, Escape clears it; neither while a text field of the panel has the keyboard
        static bool f_held = false, esc_held = false;
        const bool f_down = key_down('F') && editor_fly::frame_key_allowed(io.WantTextInput), esc_down = key_down(VK_ESCAPE) && !io.WantTextInput;
        if (f_down && !f_held) lights::request_frame_selection(g_work.has_sel, g_work.sel_hash);
        if (esc_down && !esc_held) g_work.has_sel = false, lights::clear_selection();
        f_held = f_down, esc_held = esc_down;
    }
    feed_imgui(io);
    const ui::Fonts& fonts = ui::fonts();
    const float px = std::clamp((float)h * 0.0165f, 13.0f, 26.0f);
    if (fonts.body) ImGui::PushFont(fonts.body, px);
    log_calibration_if_changed();
    const Frame f = make_frame(w, h);
    update_work_frame(f, w, h);
    g_work.lview.fine = key_down(VK_CONTROL);   // map editor: the modifier of the move handle's fine mode (Shift is the camera's fast key)
    if (g_panel.in.have) g_work.lview.cursor = true, g_work.lview.cursor_x = (float)g_panel.in.x * (float)w / (float)g_panel.in.width, g_work.lview.cursor_y = (float)g_panel.in.y * (float)h / (float)g_panel.in.height;   // map editor
    lights::gizmo_update(g_work.lview, g_panel.in.have && (g_panel.in.held & HOS_MOUSE_LEFT) != 0);   // map editor: a drag of the move handle goes on
    lights::begin_labels();   // map editor
    draw_markers(f, io);
    lights::draw_markers(g_work.lview, g_work.has_sel, g_work.sel_hash);   // map editor: the lights' markers, the boxes, the hover, the move handle
    log_summary_if_changed(f);
    if (lights::windows_visible()) draw_panel(f, px / 16.0f, w, h);   // map editor: F7 and the `windows off` verb hide it
    if (g_view.hint) {   // the hint line, small, at the bottom of the picture
        const char* hint = "Hover and click a surface  |  hold the right mouse button to look  |  WASD move  |  Q E down up  |  Shift fast  |  F frame  |  Ctrl fine handle  |  F7 panel  |  F8 leave";
        ImDrawList* fg = ImGui::GetForegroundDrawList();
        const ImVec2 size = ImGui::CalcTextSize(hint);
        const float cx = (float)f.rect.x + (float)f.rect.w * 0.5f, y = (float)(f.rect.y + f.rect.h) - size.y - 10.0f;
        fg->AddRectFilled(ImVec2(cx - size.x * 0.5f - 8.0f, y - 3.0f), ImVec2(cx + size.x * 0.5f + 8.0f, y + size.y + 3.0f), IM_COL32(0, 0, 0, 150), 4.0f);
        fg->AddText(ImVec2(cx - size.x * 0.5f, y), IM_COL32(235, 235, 235, 255), hint);
    }
    lights::end_frame();   // map editor: where the panel is, for the next frame's markers
    if (g_click_pending && editor_look::picking_allowed(g_look) && !io.WantCaptureMouse && !lights::gizmo_press(g_click_x, g_click_y, g_work.lview)) click_at(g_click_x, g_click_y);   // (a left click the panel does not want: the move handle's arrow, else a pick)
    g_click_pending = false;
    if (fonts.body) ImGui::PopFont();
    g_panel.in.want_text = io.WantTextInput;
    // (the host's window takes typed text only while a field has the keyboard: told here, after menu_tick's own call this present)
    if (!menu_is_open() && host && host->version >= 22 && host->take_text) (void)host->take_text(io.WantTextInput ? HOS_TEXT_ON : HOS_TEXT_OFF, nullptr, 0);
}

void note_scene_draw(const Texture* color0, uint32_t width, uint32_t height, const Texture* depth, uint64_t camera, uint64_t camera_size) {
    if (!g_on.load(std::memory_order_relaxed) || !color0 || !depth || !camera || camera_size < kCameraBlock) return;
    const uint64_t now = texture_frame_no(), area = (uint64_t)width * height;
    if (g_seen_frame.load(std::memory_order_relaxed) == now && area <= g_seen_area.load(std::memory_order_relaxed)) return;   // (the largest of the frame wins)
    float c[kCameraBlock / 4];
    if (!memory_read_as_submitted(camera, c, sizeof c)) return;
    // (the block's own words, as vk_temporal.cpp reads them: the target's size at 0x120, the projection's w row (0, 0, -1, 0) at 0xa0)
    if (c[0x120 / 4] != (float)width || c[0x124 / 4] != (float)height || c[0xa0 / 4] != 0.0f || c[0xa4 / 4] != 0.0f || c[0xa8 / 4] != -1.0f ||
        c[0xac / 4] != 0.0f)
        return;
    std::lock_guard lk(g_camera_mu);
    if (g_camera.valid && g_camera.frame == now && area <= g_camera.area) return;
    std::memcpy(g_camera.view_proj.m, c + 0x30 / 4, sizeof g_camera.view_proj.m);
    g_camera.frame = now, g_camera.area = area, g_camera.width = width, g_camera.height = height, g_camera.valid = true;
    g_history[now % 8] = {now, g_camera.view_proj};
    g_scene_w.store(width), g_scene_h.store(height);
    editor_depth::note_scene_target(depth, width, height);   // (the depth pick copies from this texture, when a pass ends with it)
    g_seen_frame.store(now, std::memory_order_relaxed), g_seen_area.store(area, std::memory_order_relaxed);
}

}  // namespace mkwvk::editor
