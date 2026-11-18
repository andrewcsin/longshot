// (longshot) The developer console in the game: see vk_console.h. This half draws the model (console_ui.h) with Dear ImGui.
#include "vk_console.h"

#include <cfloat>
#include <string>
#include <vector>

#include "console_draw.h"
#include "console_layout.h"
#include "console_ui.h"

namespace mkwvk::console {
namespace {

namespace cu = ::mkwvk::console_ui;
namespace cl = ::mkwvk::console_layout;
namespace cd = ::mkwvk::console_draw;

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

} // namespace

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
    con.height = f.height, con.notify_setting = f.notify, con.pad_mode = f.pad, con.room = f.room;
    const cl::Params p = params_of(c, f, advance_em(font, cl::kFont * c.s));
    const cl::Metrics m = cl::metrics(p);
    ImSink sink{c.d, font};
    if (con.slide.drawn()) {
        const cl::Placed pl = cl::place(m, con.slide.p() * m.plate_h, f.pad, con.out.scrolled());
        con.set_view(m.cols, m.out_rows);
        cd::Scene sc;
        sc.now_ms = now_ms, sc.version = ascii(f.version), sc.chips = f.pad;
        if (f.room & CON_ROOM_IN) sc.badge = "ROOM: world commands off";
        cd::draw_plate(sink, con, m, pl, sc, c.s);
    } else {   // (closed: the last lines of the output, for a few seconds)
        std::vector<cu::NotifyLine> lines;
        const cl::Strip st = cl::strip(p, m);
        con.out.notify(now_ms, con.notify_life(), st.rows, lines);
        cd::draw_notify(sink, st, lines, c.s);
    }
}

} // namespace mkwvk::console
