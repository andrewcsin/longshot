// (longshot) The developer console in the game: see vk_console.h. This file draws the model (console_ui.h) with Dear ImGui and gives it
// the keys, the text, the mouse and the controller that menu_tick reads, and the registry (console_pump.h) through MkwVkHost.
#include "vk_console.h"

#include <atomic>
#include <cfloat>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "console_draw.h"
#include "console_layout.h"
#include "console_pump.h"
#include "console_ui.h"

namespace mkwvk::console {
namespace {

namespace cu = ::mkwvk::console_ui;
namespace cl = ::mkwvk::console_layout;
namespace cd = ::mkwvk::console_draw;
namespace cp = ::mkwvk::console_pump;

/// The console's one model: the slide, the line, the history, the output (all on the presenting thread, menu_tick and menu_record)
cu::Console& model() {
    static cu::Console c;
    return c;
}

/// console_draw.h's Sink over an ImGui draw list and the monospace font
struct ImSink {
    ImDrawList* d;
    ImFont* font;
    static ImU32 col(cd::Rgba c) { return IM_COL32(c.r, c.g, c.b, c.a); }
    void fill(cl::Rect r, cd::Rgba c) { d->AddRectFilled(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), col(c)); }
    void pill(cl::Rect r, float radius, cd::Rgba fill_c, cd::Rgba edge, float edge_w) {
        d->AddRectFilled(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), col(fill_c), radius);
        d->AddRect(ImVec2(r.x0, r.y0), ImVec2(r.x1, r.y1), col(edge), radius, 0, edge_w);
    }
    void text(float x, float y, float px, cd::Rgba c, const char* b, const char* e) { d->AddText(font, px, ImVec2(x, y), col(c), b, e); }
};

/// The font's advance in em: measured, so the columns the layout counts are the ones the font draws
float advance_em(ImFont* font, float px) { return font->CalcTextSizeA(px, FLT_MAX, 0, "M").x / px; }

/// The Insert menu banner's version as ASCII: its middle dot (UTF-8) is drawn as a full stop
std::string ascii(const char* v) {
    std::string s;
    for (const char* p = v; *p; p++) {
        if ((unsigned char)p[0] == 0xC2 && (unsigned char)p[1] == 0xB7) s += '.', p++;
        else if ((unsigned char)*p < 0x80) s += *p;
    }
    return s;
}

cl::Params params_of(const ui::Ctx& c, const Frame& f, float em) {
    cl::Params p;
    p.w = c.w, p.h = c.h, p.s = c.s, p.safe = c.safe;
    p.height = f.height, p.pad = f.pad, p.advance_em = em;
    p.strip_left_min = f.fps_left_min, p.strip_right_max = f.fps_right_max;
    return p;
}

// ---- what the last drawing laid out: a click on the output finds its row there ----
struct Drawn {
    bool valid = false;
    cl::Metrics m;
    cl::Placed pl;
};
Drawn drawn;

// ---- the state of the input half (the presenting thread, menu_tick) ----
std::atomic<bool> holds{false};   // the console is open or opening: read on the host's thread (the game's input is dropped while it is)
bool want_open = false;           // the Debug tab's Console row asked
bool history_loaded = false;
std::unique_ptr<cp::Pump> pump;
const MkwVkHost* pump_host = nullptr;
int64_t slide_from_ms = -1;       // when the slide that is running began
int slide_ticks = 0;
cu::Slide::State was = cu::Slide::kClosed;
int64_t held_since[4], next_repeat[4];   // Up, Down, PgUp, PgDn: a held key repeats after 350 ms, 12 a second, 30 a second after 1.5 s

// Windows' key codes, as vk_api.h's HOS_TEXT_KEY carries them
enum { kVkBack = 0x08, kVkReturn = 0x0D, kVkEscape = 0x1B, kVkEnd = 0x23, kVkHome = 0x24, kVkLeft = 0x25, kVkRight = 0x27, kVkDelete = 0x2E };

cp::Host host_table(const MkwVkHost* h) {
    cp::Host t;
    if (h && h->version >= 35) t.run = h->console_run, t.result = h->console_result, t.name = h->console_name, t.feed = h->console_feed, t.room = h->console_room;
    return t;
}

/// A held key's repeats: the press itself, then after 350 ms 12 a second, and 30 a second from 1.5 s on
bool repeats(int k, bool press, bool held, int64_t now) {
    if (!held) return held_since[k] = 0, press;
    if (press) return held_since[k] = now, next_repeat[k] = now + 350, true;
    if (!held_since[k]) return held_since[k] = now, next_repeat[k] = now + 350, false;
    if (now < next_repeat[k]) return false;
    next_repeat[k] = now + (now - held_since[k] > 1500 ? 33 : 83);
    return true;
}

/// A result of a key or button: a line to run goes to the registry (and the history file)
void act(const cu::Result& r, const Input& in) {
    if (!r.submit) return;
    if (cu::History::valid(r.line)) cu::History::append_file(in.history_path, r.line);
    if (pump) pump->run(r.line, in.debug_tools, in.now_ms);
}

/// The row of the output at a pixel (0: the newest), or -1: a click copies that line into the input line
bool line_at(float x, float y, std::string* text) {
    if (!drawn.valid || x < drawn.m.frame.x0 || x > drawn.m.frame.x1 || y > drawn.pl.out_bottom || drawn.pl.out_bottom - y >= drawn.pl.out_rows * drawn.m.row) return false;
    std::vector<cu::Output::Row> rows;
    model().out.view(drawn.m.cols, drawn.pl.out_rows, rows);
    const int k = (int)std::floor((drawn.pl.out_bottom - y) / drawn.m.row);
    if (k < 0 || k >= (int)rows.size()) return false;
    *text = rows[rows.size() - 1 - (size_t)k].line->text;
    if (!text->empty() && (*text)[0] == ']') text->erase(0, 1);
    return true;
}

} // namespace

bool captures_input() { return holds.load(std::memory_order_relaxed); }
void request_open() { want_open = true; }

bool wants_frame(int64_t now_ms, int notify) {
    cu::Console& con = model();
    return con.slide.drawn() || con.slide.wants_open() || con.out.notify_alive(now_ms, cu::notify_ms(notify));
}

int prebake_sizes(float s, float* out, int max) {
    const float points[] = {cl::kFont, cl::kNotifyFont, cl::kFont * 14.0f / 15.0f};
    int n = 0;
    for (float p : points)
        if (n < max) out[n++] = p * s;
    return n;
}

void draw(ui::Ctx& c, const Frame& f, int64_t now_ms) {
    cu::Console& con = model();
    ImFont* font = c.f.mono;
    if (!font || !wants_frame(now_ms, f.notify)) return;
    con.height = f.height, con.notify_setting = f.notify, con.pad_mode = f.pad;
    const cl::Params p = params_of(c, f, advance_em(font, cl::kFont * c.s));
    const cl::Metrics m = cl::metrics(p);
    ImSink sink{c.d, font};
    if (con.slide.drawn()) {
        const cl::Placed pl = cl::place(m, con.slide.p() * m.plate_h, f.pad, con.out.scrolled());
        con.set_view(m.cols, m.out_rows);
        drawn = {true, m, pl};
        cd::Scene sc;
        sc.now_ms = now_ms, sc.version = ascii(f.version), sc.chips = f.pad;
        if (con.room & CON_ROOM_IN) sc.badge = "ROOM: world commands off";
        cd::draw_plate(sink, con, m, pl, sc, c.s);
    } else {   // (closed: the last lines of the output, for a few seconds)
        drawn.valid = false;
        std::vector<cu::NotifyLine> lines;
        const cl::Strip st = cl::strip(p, m);
        con.out.notify(now_ms, con.notify_life(), st.rows, lines);
        cd::draw_notify(sink, st, lines, c.s);
    }
}

Result tick(const Input& in) {
    cu::Console& con = model();
    Result res;
    const int64_t now = in.now_ms;
    if (in.host != pump_host) {   // (the registry's door: the host's console calls, once it is known)
        pump_host = in.host;
        pump = std::make_unique<cp::Pump>(con, host_table(in.host));
    }
    if (!in.debug_tools || in.menu_open) {   // (the console needs Debug tools, and gives the screen to the Insert menu)
        if (con.is_open()) con.set_open(false, now);
        if (!in.debug_tools && pump) pump->resync();
        want_open = false;
        holds.store(false, std::memory_order_relaxed);
        was = con.slide.state();
        return res;
    }
    con.pad_mode = in.pad_last;
    if (pump) pump->poll(now);
    con.tick(now);
    const bool toggle = in.press[kBacktick] || want_open;
    if (toggle && con.is_open() && want_open) {
        want_open = false;   // (the Debug tab's row while it is open already: nothing)
    } else if (toggle) {
        want_open = false;
        if (!con.is_open() && !history_loaded) {   // (the history file: read the first time the console opens in a run, kept to 100 lines)
            history_loaded = true;
            if (in.history_path && *in.history_path) {
                con.history.load(cu::History::read_file(in.history_path));
                cu::History::trim_file(in.history_path, con.history.lines());
            }
        }
        con.toggle(now);
        res.eat = true;
    }
    if (con.is_open() && !toggle) {
        res.eat = true;
        if ((in.press[kInsert] && !in.shift) || in.press[kF1] || in.press[kF10]) {   // (the Insert menu's keys close it, and do nothing else)
            con.set_open(false, now);
        }
    }
    if (con.is_open() && !toggle) {
        const cu::Mods mods{in.shift, in.ctrl};
        for (int i = 0; i < in.typed_n && con.is_open(); i++) {   // (text and the editing keys, in order)
            const uint32_t t = in.typed[i];
            if (!(t & HOS_TEXT_KEY)) {
                con.type(t);
                continue;
            }
            switch (t & ~(uint32_t)HOS_TEXT_KEY) {
            case kVkReturn: act(con.key(cu::Key::kEnter, mods, now), in); break;
            case kVkEscape: act(con.key(cu::Key::kEscape, mods, now), in); break;
            case kVkLeft: con.key(cu::Key::kLeft, mods, now); break;
            case kVkRight: con.key(cu::Key::kRight, mods, now); break;
            case kVkHome: con.key(cu::Key::kHome, mods, now); break;
            case kVkEnd: con.key(cu::Key::kEnd, mods, now); break;
            case kVkBack: con.key(cu::Key::kBackspace, mods, now); break;
            case kVkDelete: con.key(cu::Key::kDelete, mods, now); break;
            }
        }
        if (con.is_open()) {
            if (repeats(0, in.press[kUp], in.held[kUp], now)) con.key(cu::Key::kUp, mods, now);
            if (repeats(1, in.press[kDown], in.held[kDown], now)) con.key(cu::Key::kDown, mods, now);
            if (repeats(2, in.press[kPageUp], in.held[kPageUp], now)) con.key(cu::Key::kPageUp, mods, now);
            if (repeats(3, in.press[kPageDown], in.held[kPageDown], now)) con.key(cu::Key::kPageDown, mods, now);
            if (in.press[kTab]) con.key(cu::Key::kTab, mods, now);
            if (in.press[kL] && in.ctrl) con.clear_output();
            if (in.mouse) {   // (the wheel scrolls; a click on a line of the output copies it into the input line)
                if (in.wheel) con.wheel(in.wheel);
                std::string text;
                if ((in.pressed & HOS_MOUSE_LEFT) && line_at(in.x, in.y, &text)) con.line.set(text);
            }
            if (in.pad_last && in.pad_press) {   // (the controller's picker)
                const auto bit = [&](int p) { return p >= 0 && (in.pad_press >> p & 1) != 0; };
                struct { int input; cu::PadKey key; } map[] = {
                    {HOS_PAD_UP, cu::PadKey::kUp}, {HOS_PAD_DOWN, cu::PadKey::kDown}, {HOS_PAD_LEFT, cu::PadKey::kLeft}, {HOS_PAD_RIGHT, cu::PadKey::kRight},
                    {in.pad_confirm, cu::PadKey::kA}, {in.pad_back, cu::PadKey::kB}, {in.pad_x, cu::PadKey::kX}, {in.pad_y, cu::PadKey::kY},
                    {HOS_PAD_LSHOULDER, cu::PadKey::kLB}, {HOS_PAD_RSHOULDER, cu::PadKey::kRB}};
                for (const auto& m : map)
                    if (con.is_open() && bit(m.input)) act(con.pad(m.key, now), in);
            }
        }
    }
    // the slide: how long it took to finish, for the log (a picture hold counts frames against it)
    const cu::Slide::State state = con.slide.state();
    if (state != was) {
        if (state == cu::Slide::kOpening || state == cu::Slide::kClosing) slide_from_ms = now, slide_ticks = 0;
        if ((state == cu::Slide::kOpen && was == cu::Slide::kOpening) || (state == cu::Slide::kClosed && was == cu::Slide::kClosing))
            res.slide = state == cu::Slide::kOpen ? 1 : 2, res.slide_ms = (int)(now - slide_from_ms), res.slide_ticks = slide_ticks;
        was = state;
    } else if (state == cu::Slide::kOpening || state == cu::Slide::kClosing) {
        slide_ticks++;
    }
    res.holds = con.is_open();
    holds.store(res.holds, std::memory_order_relaxed);
    return res;
}

} // namespace mkwvk::console
