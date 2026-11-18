// tests/test_console_ui.py: gpu/vk/console_draw.h's calls, recorded by a fake sink: their order, places, colours and texts
#include "../gpu/vk/console_draw.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace mkwvk::console_ui;
namespace lay = mkwvk::console_layout;
namespace dr = mkwvk::console_draw;

static int failures = 0;
#define CHECK(name, cond)                                                                \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s (line %d)\n", name, __LINE__);                 \
            failures++;                                                                  \
        }                                                                                \
    } while (0)
static bool near(float a, float b, float e = 0.01f) { return std::fabs(a - b) <= e; }

struct Call {
    enum Kind { kFill, kPill, kText } kind;
    lay::Rect r;           // fill, pill
    float x = 0, y = 0, px = 0;   // text
    dr::Rgba c{0, 0, 0, 0};
    std::string text;
    float radius = 0;
};
struct Rec {
    std::vector<Call> calls;
    void fill(lay::Rect r, dr::Rgba c) { calls.push_back({Call::kFill, r, 0, 0, 0, c, "", 0}); }
    void pill(lay::Rect r, float radius, dr::Rgba fill, dr::Rgba, float) { calls.push_back({Call::kPill, r, 0, 0, 0, fill, "", radius}); }
    void text(float x, float y, float px, dr::Rgba c, const char* b, const char* e) { calls.push_back({Call::kText, {}, x, y, px, c, std::string(b, e), 0}); }
};
static bool same(dr::Rgba a, dr::Rgba b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }
static int find_text(const Rec& r, const std::string& t, int from = 0) {
    for (size_t i = from; i < r.calls.size(); i++)
        if (r.calls[i].kind == Call::kText && r.calls[i].text == t) return (int)i;
    return -1;
}
static int find_text_prefix(const Rec& r, const std::string& t, int from = 0) {
    for (size_t i = from; i < r.calls.size(); i++)
        if (r.calls[i].kind == Call::kText && r.calls[i].text.rfind(t, 0) == 0) return (int)i;
    return -1;
}

struct Rig {
    lay::Params p;
    lay::Metrics m;
    Console con;
    dr::Scene sc;
    Rig(int height = kHalf, bool pad = false) {
        p.w = 1280, p.h = 720, p.s = 1, p.safe = 18, p.height = height, p.pad = pad;
        con.height = height, con.pad_mode = pad;
        m = lay::metrics(p);
        sc.now_ms = 0, sc.version = "Longshot v3.0.0-rc.1";
        con.toggle(0);
        con.set_view(m.cols, m.out_rows);
    }
    lay::Placed placed(float bottom) {
        const lay::Placed pl = lay::place(m, bottom, con.pad_mode, con.out.scrolled());
        con.set_view(m.cols, pl.out_rows);
        return pl;
    }
    Rec draw(float bottom) {
        Rec r;
        dr::draw_plate(r, con, m, placed(bottom), sc, p.s);
        return r;
    }
};

static void test_plate() {
    Rig g;
    g.con.out.clear();
    g.con.print("]teleport 3", Style::kEcho, 0);
    g.con.print("queued: waiting for Link", Style::kDim, 0);
    g.con.print("arrived: Market_Child", Style::kInk, 0);
    g.con.print("refused: nope", Style::kWarn, 0);
    g.con.print("usage: pos X Y Z", Style::kErr, 0);
    g.con.print("   Item_Bomb      Bombs", Style::kName, 0, 12);
    for (char c : std::string("give Item_Bo")) g.con.type(c);

    // closed and at rest: no call
    {
        Rec none;
        dr::draw_plate(none, g.con, g.m, lay::place(g.m, 0, false, false), g.sc, 1);
        CHECK("closed: nothing is drawn", none.calls.empty());
    }
    const Rec open = g.draw(360);
    const auto& c = open.calls;
    CHECK("the plate's fill is the first call, the frame's width from the top edge to the bottom edge", !c.empty() && c[0].kind == Call::kFill && near(c[0].r.x0, 0) && near(c[0].r.y0, 0) && near(c[0].r.x1, 1280) && near(c[0].r.y1, 360));
    CHECK("80 % opaque at Half, near-black brown", same(c[0].c, dr::rgba(13, 9, 5, 204)));
    CHECK("the gold line is the last but one: 2 points at the plate's bottom edge", c.size() > 2 && c[c.size() - 2].kind == Call::kFill && same(c[c.size() - 2].c, dr::kGold) && near(c[c.size() - 2].r.y0, 358) && near(c[c.size() - 2].r.y1, 360) && near(c[c.size() - 2].r.w(), 1280));
    CHECK("a dark hair under it is the last", c.back().kind == Call::kFill && near(c.back().r.y0, 360) && near(c.back().r.y1, 361) && c.back().c.a > 0 && c.back().c.r == 0);

    // the output: oldest first, bottom up from the input row, one row apart
    const int t0 = find_text(open, "]teleport 3"), t1 = find_text(open, "queued: waiting for Link"), t2 = find_text(open, "arrived: Market_Child");
    CHECK("the output's rows are drawn oldest first", t0 > 0 && t1 > t0 && t2 > t1);
    CHECK("a row apart", near(c[t1].y - c[t0].y, 19) && near(c[t2].y - c[t1].y, 19));
    CHECK("starting at the margin", near(c[t0].x, 9));
    CHECK("the font is 15 points", near(c[t0].px, 15));
    CHECK("echo, dim, ink, warn, error colours", same(c[t0].c, dr::kEcho) && same(c[t1].c, dr::kDim) && same(c[t2].c, dr::kInk));
    const int tw = find_text(open, "refused: nope"), te = find_text(open, "usage: pos X Y Z");
    CHECK("amber and red", same(c[tw].c, dr::kWarn) && same(c[te].c, dr::kErr));
    // a Tab list's name bright and its text dim, side by side
    const int tn = find_text(open, "   Item_Bomb");
    CHECK("a Tab list's name bright", tn > 0 && same(c[tn].c, dr::kBright) && c[tn + 1].kind == Call::kText && c[tn + 1].text == "      Bombs" && same(c[tn + 1].c, dr::kDim));
    CHECK("the text after the name starts where the name ends", near(c[tn + 1].x, c[tn].x + 12 * g.m.advance));
    CHECK("the newest row is just above the input row, centred in its row (314 less a row, plus 2)", near(c[tn].y, 314 - 19 + 2));

    // the "]" line: the prompt, the caret (a block, first), the text
    const int pr = find_text(open, "]");
    CHECK("the prompt in the echo colour at the margin", pr > 0 && same(c[pr].c, dr::kEcho) && near(c[pr].x, 9));
    const int line = find_text(open, "give Item_Bo");
    CHECK("the typed text one cell after the prompt", line > pr && near(c[line].x, 9 + g.m.advance) && same(c[line].c, dr::kInk));
    CHECK("the prompt and the text on one row", near(c[line].y, c[pr].y) && c[pr].y > 300 && c[pr].y < 335);
    int block = -1;
    for (size_t i = 0; i < c.size(); i++)
        if (c[i].kind == Call::kFill && same(c[i].c, dr::kGold) && c[i].r.h() < 25 && c[i].r.h() > 10) block = (int)i;
    CHECK("the caret is a gold block one cell wide, one cell after the text", block > 0 && near(c[block].r.w(), g.m.advance) && near(c[block].r.x0, 9 + g.m.advance * 13));
    CHECK("drawn before the text", block < line);

    // the bottom row: the version at the right, the margin from the edge
    const int ver = find_text(open, "Longshot v3.0.0-rc.1");
    CHECK("the version at the bottom right", ver > 0 && same(c[ver].c, dr::kVersion));
    const float spx = lay::kNotifyFont;
    CHECK("its end at the right margin", near(c[ver].x + 20 * spx * (g.m.advance / g.m.font), 1280 - 9, 0.05f));
    CHECK("below the input line", c[ver].y > c[line].y + 10);

    // the order of the parts
    int order[6] = {0, t0, line, ver, (int)c.size() - 2, (int)c.size() - 1};
    bool ordered = true;
    for (int i = 1; i < 6; i++) ordered &= order[i] > order[i - 1];
    CHECK("plate, output, line, bottom row, gold line, hair", ordered);
    int pills = 0;
    for (const Call& k : c) pills += k.kind == Call::kPill;
    CHECK("no badge, no chips, no picker: no pills", pills == 0);

    // the same plate half way down: every call moves with the edge (the text travels with it), none with the top
    const Rec mid = g.draw(180);
    CHECK("the same calls", mid.calls.size() == c.size());
    bool travels = mid.calls.size() == c.size();
    for (size_t i = 1; travels && i < c.size(); i++) {
        const Call &a = c[i], &b = mid.calls[i];
        travels &= a.kind == b.kind && a.text == b.text;
        if (a.kind == Call::kText) travels &= near(a.y - b.y, 180) && near(a.x, b.x);
        else travels &= near(a.r.y0 - b.r.y0, 180) && near(a.r.y1 - b.r.y1, 180);
    }
    CHECK("every row, the line, the gold line move with the bottom edge", travels);
    CHECK("the fill grows from the top edge: y0 stays 0", near(mid.calls[0].r.y0, 0) && near(mid.calls[0].r.y1, 180));

    // Full: 90 %
    Rig f(kFull);
    const Rec full = f.draw(720);
    CHECK("90 % at Full", same(full.calls[0].c, dr::rgba(13, 9, 5, 230)) && near(full.calls[0].r.y1, 720));
    Rig th(kThird);
    CHECK("80 % at Third", same(th.draw(240).calls[0].c, dr::rgba(13, 9, 5, 204)));
}

static void test_wrap_and_scroll() {
    Rig g;
    g.con.out.clear();
    std::string long_line;
    for (int i = 0; i < 30; i++) long_line += "word" + std::to_string(i) + " ";
    g.con.print("first", Style::kInk, 0);
    g.con.print(long_line.c_str(), Style::kInk, 0);
    const Rec r = g.draw(360);
    int rows = 0;
    float xs[8] = {};
    for (const Call& k : r.calls)
        if (k.kind == Call::kText && k.text.find("word") != std::string::npos) xs[rows < 8 ? rows : 7] = k.x, rows++;
    CHECK("a long line is several rows", rows >= 2);
    CHECK("the first at the margin, the continuation indented by two cells", near(xs[0], 9) && near(xs[1], 9 + 2 * g.m.advance));

    // scrolled back: the ^ row between the output and the line, at every fourth cell, in gold
    Rig s;
    s.con.out.clear();
    for (int i = 0; i < 80; i++) s.con.print(("line " + std::to_string(i)).c_str(), Style::kInk, 0);
    s.con.key(Key::kPageUp, {}, 1);
    const Rec up = s.draw(360);
    const int mk = find_text_prefix(up, "^   ^   ");
    CHECK("the ^ row is drawn while scrolled back", mk > 0 && up.calls[mk].text.size() == (size_t)s.m.cols && up.calls[mk].text.find('^', 1) == 4);
    CHECK("gold, at the margin", near(up.calls[mk].x, 9) && up.calls[mk].c.r == dr::kGold.r && up.calls[mk].c.a < 255);
    const int ln = find_text(up, "]");
    CHECK("between the output and the input line", ln > mk && up.calls[mk].y < up.calls[ln].y - 10);
    int out_rows = 0;
    for (const Call& k : up.calls)
        if (k.kind == Call::kText && k.text.rfind("line ", 0) == 0) out_rows++;
    CHECK("one output row fewer", out_rows == s.m.out_rows - 1);
    Rig nu;
    for (int i = 0; i < 80; i++) nu.con.print(("line " + std::to_string(i)).c_str(), Style::kInk, 0);
    const Rec flat = nu.draw(360);
    CHECK("at the newest line no ^ row", find_text_prefix(flat, "^") < 0);
    int rows2 = 0;
    for (const Call& k : flat.calls)
        if (k.kind == Call::kText && k.text.rfind("line ", 0) == 0) rows2++;
    CHECK("and the full 16 rows", rows2 == 16 && nu.m.out_rows == 16);
    // the oldest row of a full view is under the top edge of the plate
    float top = 1e9f;
    for (const Call& k : flat.calls)
        if (k.kind == Call::kText && k.text.rfind("line ", 0) == 0) top = std::min(top, k.y);
    CHECK("the top row is inside the plate", top >= 0);
}

static void test_caret_and_scroll_line() {
    Rig g;
    for (char c : std::string("abcdef")) g.con.type(c);
    g.con.line.left(), g.con.line.left();
    g.sc.now_ms = 0;
    const Rec on = g.draw(360);
    int blocks = 0, under = -1;
    for (size_t i = 0; i < on.calls.size(); i++) {
        if (on.calls[i].kind == Call::kFill && same(on.calls[i].c, dr::kGold) && on.calls[i].r.h() < 25 && on.calls[i].r.h() > 10) blocks++;
        if (on.calls[i].kind == Call::kText && same(on.calls[i].c, dr::kGoldInk)) under = (int)i;
    }
    CHECK("blink on: the block", blocks == 1);
    CHECK("the character under a mid-line caret is drawn dark on the block", under > 0 && on.calls[under].text == "e" && near(on.calls[under].x, 9 + g.m.advance * 5));
    g.sc.now_ms = 249;
    CHECK("still on at 249 ms", g.draw(360).calls.size() == on.calls.size());
    g.sc.now_ms = 250;
    const Rec off = g.draw(360);
    CHECK("changes every 250 ms: off at 250", off.calls.size() == on.calls.size() - 2);
    g.sc.now_ms = 500;
    CHECK("on again at 500", g.draw(360).calls.size() == on.calls.size());
    // a line wider than the plate scrolls sideways: the caret's cell is on the plate
    Rig w;
    for (int i = 0; i < 200; i++) w.con.type('a' + i % 26);
    const Rec wide = w.draw(360);
    const int tl = find_text_prefix(wide, "tuvwxyz");   // (200 typed, 130 cells: the first cell shown is 71, 71 % 26 = 19, a "t")
    float right_edge = 0;
    for (const Call& k : wide.calls)
        if (k.kind == Call::kText && k.text.size() > 50) right_edge = std::max(right_edge, k.x + k.text.size() * w.m.advance);
    CHECK("a long line starts at the first cell that shows, to the caret", tl > 0 && wide.calls[tl].text.size() == 129);
    CHECK("and its end, with the caret, is inside the plate", right_edge > 0 && right_edge + w.m.advance <= 1280 - 9 + 0.1f);
}

static void test_bottom_row() {
    Rig g;
    g.sc.badge = "ROOM Ruby-Otter (3 players): world commands off";
    const Rec r = g.draw(360);
    int badge = -1;
    for (size_t i = 0; i < r.calls.size(); i++)
        if (r.calls[i].kind == Call::kPill && same(r.calls[i].c, dr::kBadge)) badge = (int)i;
    CHECK("the room badge is a pill at the bottom left", badge > 0 && near(r.calls[badge].r.x0, 9) && r.calls[badge].r.y0 > 330);
    const int bt = find_text(r, g.sc.badge);
    CHECK("its text inside it", bt > badge && r.calls[bt].x > r.calls[badge].r.x0 && r.calls[bt].x + g.sc.badge.size() * g.m.advance * 0.85f <= r.calls[badge].r.x1 + 0.5f);
    const int ver = find_text(r, g.sc.version);
    CHECK("the version stays at the right", ver > bt && r.calls[ver].x > r.calls[badge].r.x1);
    // a pad: chips, then the picker's two boxes
    Rig p(kHalf, true);
    p.con.print("x", Style::kInk, 0);
    p.sc.chips = true;
    for (const char* l : {"teleport 3", "pos"}) {
        for (const char* q = l; *q; q++) p.con.type(*q);
        p.con.key(Key::kEnter, {}, 1);
    }
    const Rec pr = p.draw(360);
    int chips = 0, boxes = 0;
    for (const Call& k : pr.calls) {
        chips += k.kind == Call::kPill && same(k.c, dr::kChip);
        boxes += k.kind == Call::kPill && same(k.c, dr::kBox);
    }
    CHECK("six button chips", chips == 6);
    CHECK("two boxes", boxes == 2);
    CHECK("the chips' words", find_text(pr, "choose") > 0 && find_text(pr, "run") > 0 && find_text(pr, "edit") > 0 && find_text(pr, "clear") > 0 && find_text(pr, "list") > 0 && find_text(pr, "close") > 0);
    CHECK("the titles", find_text(pr, "Recent  (LB)") > 0 && find_text(pr, "Suggested  (RB)") > 0);
    CHECK("Recent lists the history, the newest first", find_text(pr, "pos") > 0 && find_text(pr, "teleport 3") > find_text(pr, "pos"));
    int sel = 0;
    for (const Call& k : pr.calls) sel += k.kind == Call::kPill && same(k.c, dr::kSelect);
    CHECK("one selected row", sel == 1);
    const int pos = find_text(pr, "pos");
    CHECK("the selected one is bright", same(pr.calls[pos].c, dr::kBright));
    CHECK("Suggested has the summaries in dim", find_text_prefix(pr, "list the commands") > 0 && same(pr.calls[find_text_prefix(pr, "list the commands")].c, dr::kDim));
    // the picker is between the output and the input line
    const int title = find_text(pr, "Recent  (LB)"), prompt = find_text(pr, "]");
    CHECK("the picker is above the input line", title > 0 && prompt > title && pr.calls[title].y < pr.calls[prompt].y - 40);
    const float sy = pr.calls[title].y;
    CHECK("and covers the lower part of the output", sy > 100);
}

// the picker's text: a choice is one line, cut with ... at the box's edge; the chosen one's whole text below the choices
static int thin_fills_in(const Rec& r, const lay::Rect& b) {
    int n = 0;
    for (const Call& k : r.calls)
        n += k.kind == Call::kFill && k.r.h() <= 1.5f && k.r.x0 >= b.x0 && k.r.x1 <= b.x1 && k.r.y0 >= b.y0 && k.r.y1 <= b.y1;
    return n;
}
static void test_picker_text() {
    Rig p(kHalf, true);
    p.sc.chips = true;
    const std::string longd = "go to a destination of the Debug tab's Teleport, by index or map name (the map of Link's age)";
    const std::string shortd = "remember where Link stands";
    std::string huge;
    for (int i = 0; i < 40; i++) huge += "word" + std::to_string(i) + " ";
    std::string recent;
    for (int i = 0; i < 9; i++) recent += "give Item_Bomb " + std::to_string(i * 7 + 3) + (i < 8 ? " " : "");   // (nothing repeats: no piece equals another)
    auto& sg = p.con.picker.items[Picker::kSuggested];
    sg = {{"teleport", "teleport", longd}, {"mark", "mark", shortd}, {"Item_BombBag_Small", "give Item_BombBag_Small", "Bomb bag, small"}, {"words", "words", huge},
          {"alpha", "alpha", ""}, {"beta", "beta", ""}, {"gamma", "gamma", ""}, {"delta", "delta", ""}};
    p.con.picker.items[Picker::kRecent] = {{recent, recent, ""}, {"pos", "pos", ""}};
    p.con.picker.tab = Picker::kSuggested;
    p.con.picker.sel[Picker::kSuggested] = 1, p.con.picker.sel[Picker::kRecent] = 0;   // (the short one chosen; a long one waits in the other box)
    const float adv = p.m.advance * 14.0f / 15.0f, row = p.m.row;
    auto boxes = [](const Rec& r, lay::Rect out[2]) {
        int k = 0;
        for (const Call& c : r.calls)
            if (c.kind == Call::kPill && same(c.c, dr::kBox) && k < 2) out[k++] = c.r;
        return k == 2;
    };
    Rec r = p.draw(360);
    lay::Rect box[2];
    CHECK("two boxes", boxes(r, box));
    const lay::Rect& bs = box[1];
    const int cells = (int)std::floor((bs.x1 - 8 - (bs.x0 + 8 + 4)) / adv);
    CHECK("a box is wide: dozens of cells", cells > 40 && cells < 120);
    const int d0 = find_text_prefix(r, "go to a destination");
    CHECK("a description longer than the line is cut to the line with ...", d0 > 0 && r.calls[d0].text == lay::fit(longd, cells - 11) && (int)r.calls[d0].text.size() == cells - 11 && r.calls[d0].text.substr(r.calls[d0].text.size() - 3) == "...");
    CHECK("and drawn dim at the description's column", same(r.calls[d0].c, dr::kDim) && near(r.calls[d0].x, bs.x0 + 8 + 4 + 11 * adv));
    const int d1 = find_text(r, shortd);
    CHECK("one that fits is whole", d1 > 0 && same(r.calls[d1].c, dr::kDim));
    CHECK("a label longer than its column is cut to 10 cells with ...", find_text(r, "Item_Bo...") > 0 && find_text(r, "Item_BombBag_Small") < 0);
    CHECK("the long text is nowhere whole while another choice is chosen", find_text(r, longd) < 0 && find_text_prefix(r, "(the map") < 0);
    CHECK("the chosen one fits: no line under the choices, in either box", thin_fills_in(r, bs) == 0 && thin_fills_in(r, box[0]) == 0);
    CHECK("six choices at most in a box: the seventh waits", find_text(r, "beta") > 0 && find_text(r, "gamma") < 0 && find_text(r, "delta") < 0);
    p.con.picker.sel[Picker::kSuggested] = 7;
    const Rec rs = p.draw(360);
    CHECK("the window of six follows the chosen one to the last: the first two are gone", find_text(rs, "delta") > 0 && find_text(rs, "gamma") > 0 && find_text_prefix(rs, "go to a destination") < 0 && find_text(rs, "mark") < 0 && find_text(rs, "Item_Bo...") > 0);
    p.con.picker.sel[Picker::kSuggested] = 1;

    // the chosen one cut: its whole text on two lines under the choices, after a thin line
    p.con.picker.sel[Picker::kSuggested] = 0;
    r = p.draw(360);
    CHECK("the chosen long description is still cut in its row", find_text(r, lay::fit(longd, cells - 11)) > 0);
    std::string a, c;
    lay::two_lines(longd, cells, a, c);
    const int ta = find_text(r, a), tc = find_text(r, c);
    CHECK("its whole text: a line, then the rest", ta > 0 && tc > ta && !c.empty() && a + " " + c == longd);
    CHECK("at the choices' left edge", near(r.calls[ta].x, bs.x0 + 8 + 4) && near(r.calls[tc].x, bs.x0 + 8 + 4));
    CHECK("a row apart", near(r.calls[tc].y - r.calls[ta].y, row));
    CHECK("below the last choice row", r.calls[ta].y > bs.y0 + 8 + row * (lay::kPickerItems) && r.calls[tc].y + row <= bs.y1);
    CHECK("one thin line over them, the box's width less its padding", thin_fills_in(r, bs) == 1 && thin_fills_in(r, box[0]) == 0);
    int thin = -1;
    for (size_t i = 0; i < r.calls.size(); i++)
        if (r.calls[i].kind == Call::kFill && r.calls[i].r.h() <= 1.5f && r.calls[i].r.x0 >= bs.x0) thin = (int)i;
    CHECK("the thin line is before the text and above it", thin > 0 && thin < ta && r.calls[thin].r.y0 < r.calls[ta].y && near(r.calls[thin].r.w(), bs.w() - 16));
    CHECK("the chosen row's description is bright-row, dim text, as before", same(r.calls[find_text(r, "teleport")].c, dr::kBright));

    // a text of more than two lines ends with ... on the second
    p.con.picker.sel[Picker::kSuggested] = 3;
    r = p.draw(360);
    lay::two_lines(huge, cells, a, c);
    const int ha = find_text(r, a), hc = find_text(r, c);
    CHECK("more than two lines: the second ends with ... and is the width", ha > 0 && hc > ha && (int)c.size() == cells && c.substr(c.size() - 3) == "...");

    // a long line of history (Recent): its row cut, its whole text under the choices of that box only
    p.con.picker.tab = Picker::kRecent;
    p.con.picker.sel[Picker::kRecent] = 0;
    r = p.draw(360);
    const lay::Rect& br = box[0];
    const int cr = (int)std::floor((br.x1 - 8 - (br.x0 + 8 + 4)) / adv);
    CHECK("a long history line is cut to the box's width with ...", find_text(r, lay::fit(recent, cr)) > 0 && lay::fit(recent, cr).size() == (size_t)cr);
    lay::two_lines(recent, cr, a, c);
    CHECK("and in full under the choices of its box", find_text(r, a) > 0 && find_text(r, c) > 0 && thin_fills_in(r, br) == 1 && thin_fills_in(r, bs) == 0);
    p.con.picker.sel[Picker::kRecent] = 1;   // (the short one)
    r = p.draw(360);
    CHECK("a short history line chosen: no whole text", thin_fills_in(r, br) == 0 && find_text(r, "pos") > 0);

    // Large (a TV): the Half plate has no room for the whole text: the rows are cut and stay cut
    Rig big(kHalf, true);
    big.p.s = 1.3f, big.p.safe = 36;
    big.m = lay::metrics(big.p);
    big.con.set_view(big.m.cols, big.m.out_rows);
    big.con.picker.items[Picker::kSuggested] = {{"teleport", "teleport", longd}};
    big.con.picker.tab = Picker::kSuggested;
    big.con.picker.sel[Picker::kSuggested] = 0;
    const Rec rb = big.draw(360);
    lay::Rect lb[2];
    CHECK("Large: two boxes", boxes(rb, lb));
    const int dl = find_text_prefix(rb, "go to a destination");
    CHECK("Large: the chosen long description is cut with ... and nothing more is drawn", dl > 0 && rb.calls[dl].text.size() >= 3 && rb.calls[dl].text.substr(rb.calls[dl].text.size() - 3) == "..." && thin_fills_in(rb, lb[1]) == 0 && find_text(rb, longd) < 0);
}

static void test_notify() {
    lay::Params p;
    p.w = 1280, p.h = 720, p.s = 1;
    const lay::Metrics m = lay::metrics(p);
    const lay::Strip st = lay::strip(p, m);
    Output o;
    o.print("arrived: Market_Child, Link is in control", Style::kInk, 1000);
    o.print("live: pos -12.40 0.00 60 -> ok: returned", Style::kInk, 1100);
    o.print("refused: no", Style::kWarn, 1200);
    o.print(std::string(100, 'x').c_str(), Style::kInk, 1300);
    std::vector<NotifyLine> lines;
    o.notify(1400, 5000, st.rows, lines);
    Rec r;
    dr::draw_notify(r, st, lines, 1);
    CHECK("a backing and a line each", r.calls.size() == 1 + lines.size() && r.calls[0].kind == Call::kFill);
    CHECK("the backing: 55 % dark, from the strip's left edge, over the lines' rows", r.calls[0].c.a == 140 && near(r.calls[0].r.x0, st.box.x0) && r.calls[0].r.y0 < st.box.y0 && r.calls[0].r.y1 > st.box.y0 + 3 * st.row);
    CHECK("each line 13 points, a row apart, oldest at the top", near(r.calls[1].px, 12.75f) && near(r.calls[2].y - r.calls[1].y, 18) && near(r.calls[1].x, st.box.x0 + 4));
    CHECK("the strip: 27 to 78 % of the width, from 3.5 % of the height", near(st.box.x0, 345.6f) && near(st.box.y0, 25.2f));
    CHECK("a long line is cut with ... at the strip's width", r.calls[4].text.size() == (size_t)st.cols && r.calls[4].text.substr(r.calls[4].text.size() - 3) == "...");
    CHECK("the backing is as wide as the widest line, no wider than the strip", near(r.calls[0].r.w(), st.cols * st.advance + 8, 0.5f) && r.calls[0].r.x1 <= st.box.x1 + 0.5f);
    CHECK("warn amber", r.calls[3].c.r == dr::kWarn.r && r.calls[3].c.g == dr::kWarn.g);
    // fading: the oldest is half way through its last half second
    o.notify(1000 + 5000 - 250, 5000, st.rows, lines);
    Rec f;
    dr::draw_notify(f, st, lines, 1);
    CHECK("a fading line is half as opaque: 128 of 255 for the oldest, the newest not faded", f.calls.size() > 4 && f.calls[1].c.a == 128 && f.calls[4].c.a == 255);
    // every line fading: the backing fades with the strongest
    o.notify(1300 + 5000 - 50, 5000, st.rows, lines);
    Rec last;
    dr::draw_notify(last, st, lines, 1);
    CHECK("one line, a tenth of its time left: the backing and the text at a tenth", last.calls.size() == 2 && last.calls[0].c.a == 14 && last.calls[1].c.a == 26);
    // nothing: no calls
    Rec none;
    dr::draw_notify(none, st, {}, 1);
    CHECK("no notify lines: no calls", none.calls.empty());
    Rec off;
    lay::Strip no = st;
    no.rows = 0;
    dr::draw_notify(off, no, lines, 1);
    CHECK("a strip with no room: no calls", off.calls.empty());
    // Large: three rows
    lay::Params big = p;
    big.s = 1.3f, big.safe = 36;
    const lay::Strip sl = lay::strip(big, lay::metrics(big));
    CHECK("Large: three rows", sl.rows == 3);
}

int main() {
    test_plate();
    test_wrap_and_scroll();
    test_caret_and_scroll_line();
    test_bottom_row();
    test_picker_text();
    test_notify();
    if (failures) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::puts("console_draw: all checks passed");
    return 0;
}
