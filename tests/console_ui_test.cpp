// tests/test_console_ui.py: gpu/vk/console_ui.h (the console's model) and gpu/vk/console_layout.h (where its parts go), with a fake clock.
// argv[1]: a folder to make the history file in.
#include "../gpu/vk/console_layout.h"
#include "../gpu/vk/console_ui.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace mkwvk::console_ui;
namespace lay = mkwvk::console_layout;
static bool usage_before(const Console& c, const char* usage, const char* first_candidate) {
    size_t u = 0, k = 0;
    for (size_t i = 0; i < c.out.size(); i++) {
        if (c.out.at(i).text.rfind(usage, 0) == 0) u = i;
        if (c.out.at(i).text == first_candidate) k = i;
    }
    return u > 0 && k > u;
}

static int failures = 0;
#define CHECK(name, cond)                                                                \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s (line %d)\n", name, __LINE__);                 \
            failures++;                                                                  \
        }                                                                                \
    } while (0)
static bool near(float a, float b, float e = 1e-4f) { return std::fabs(a - b) <= e; }
static std::string last_line(const Console& c) { return c.out.size() ? c.out.at(c.out.size() - 1).text : std::string("<none>"); }
static bool has_line(const Console& c, const std::string& text) {
    for (size_t i = 0; i < c.out.size(); i++)
        if (c.out.at(i).text == text) return true;
    return false;
}
static void type_text(Console& c, const char* t) {
    for (; *t; t++) c.type((unsigned char)*t);
}

// ---- the slide ----
static void test_slide() {
    Slide s;
    CHECK("closed at rest", s.state() == Slide::kClosed && s.p() == 0 && !s.drawn() && !s.wants_open());
    s.tick(500);
    s.set_open(true, 1000);
    CHECK("the press: opening, input goes to the console at once", s.state() == Slide::kOpening && s.wants_open() && !s.drawn());
    s.tick(1100);
    CHECK("half way in time", near(s.t(), 0.5f) && s.state() == Slide::kOpening && s.drawn());
    CHECK("eased out: more than half the way at half the time", near(s.p(), 0.875f));
    s.tick(1199);
    CHECK("not open at 199 ms", s.state() == Slide::kOpening && s.t() < 1.0f);
    s.tick(1200);
    CHECK("open at 200 ms exactly", s.state() == Slide::kOpen && s.p() == 1.0f);
    s.tick(5000);
    CHECK("stays open", s.state() == Slide::kOpen && s.p() == 1.0f);
    s.set_open(false, 6000);
    CHECK("the closing press: input back to the game at once, still drawn", !s.wants_open() && s.state() == Slide::kClosing && s.drawn());
    s.tick(6100);
    CHECK("closing is slow at first and quick at the end: 150 ms to go is 0.5 -> p 0.875 at t 0.5", near(s.t(), 0.5f) && near(s.p(), 0.875f));
    s.tick(6050);
    CHECK("a clock that went back moves nothing", near(s.t(), 0.5f));
    s.tick(6200);
    CHECK("closed at 200 ms", s.state() == Slide::kClosed && s.p() == 0 && !s.drawn());

    // a press in mid-slide turns it round from where it is
    Slide r;
    r.set_open(true, 0);
    r.tick(100);
    r.set_open(false, 100);
    CHECK("reversal keeps t", near(r.t(), 0.5f) && r.state() == Slide::kClosing);
    r.tick(150);
    CHECK("closing from half", near(r.t(), 0.25f));
    r.set_open(true, 150);
    r.tick(200);
    CHECK("and opening again from there", near(r.t(), 0.5f) && r.state() == Slide::kOpening);
    r.tick(300);
    CHECK("open after 100 ms more", r.state() == Slide::kOpen);

    // a long rest does not count as slide time; a hitch of seconds ends the slide, never overshoots
    Slide q;
    q.tick(0);
    q.set_open(true, 60000);
    CHECK("opening after a minute at rest: not open yet", q.state() == Slide::kOpening && q.t() == 0);
    q.tick(60016);
    CHECK("16 ms in", near(q.t(), 0.08f));
    q.tick(70000);
    CHECK("a hitch ends it at open", q.t() == 1.0f);

    // the ease: monotonic, 0 to 1, clamped
    CHECK("ease ends", ease_out(0) == 0 && ease_out(1) == 1 && ease_out(2) == 1 && ease_out(-1) == 0);
    float prev = -1;
    bool mono = true;
    for (int i = 0; i <= 100; i++) mono &= ease_out(i / 100.0f) >= prev, prev = ease_out(i / 100.0f);
    CHECK("ease monotonic", mono);

    // the settings' numbers
    CHECK("heights", near(height_fraction(kThird), 1.0f / 3) && height_fraction(kHalf) == 0.5f && height_fraction(kFull) == 1.0f);
    CHECK("a bad height is Half or the ends", height_fraction(7) == 1.0f && height_fraction(-3) == 1.0f / 3);
    CHECK("opacity: 80 % up to Half, 90 % at Full", plate_alpha(kThird) == 0.8f && plate_alpha(kHalf) == 0.8f && plate_alpha(kFull) == 0.9f);
    CHECK("notify times", notify_ms(0) == 0 && notify_ms(1) == 3000 && notify_ms(2) == 5000 && notify_ms(3) == 8000 && notify_ms(9) == 8000);
}

// ---- the input line ----
static void test_line() {
    LineEdit l;
    for (char c : std::string("pos 1 2")) l.insert(c);
    CHECK("typed", l.text() == "pos 1 2" && l.caret() == 7);
    l.left(), l.left();
    l.insert('X');
    CHECK("insert at the caret", l.text() == "pos 1X 2" && l.caret() == 6);
    l.home();
    CHECK("home", l.caret() == 0);
    l.backspace();
    CHECK("backspace at the start does nothing", l.text() == "pos 1X 2");
    l.del();
    CHECK("delete", l.text() == "os 1X 2" && l.caret() == 0);
    l.end();
    l.backspace();
    CHECK("backspace at the end", l.text() == "os 1X " && l.caret() == 6);
    l.del();
    CHECK("delete at the end does nothing", l.text() == "os 1X ");
    l.right();
    CHECK("right at the end", l.caret() == 6);
    l.clear();
    CHECK("clear", l.empty() && l.caret() == 0);

    CHECK("backtick is never typed", !l.insert('`') && l.empty());
    CHECK("nor tilde", !l.insert('~') && l.empty());
    CHECK("nor a control character", !l.insert('\t') && !l.insert(0x1b) && !l.insert(0x7f) && l.empty());
    CHECK("nor anything past ASCII", !l.insert(0xe9) && !l.insert(0x20ac) && l.empty());
    CHECK("space and the ends of printable ASCII", l.insert(' ') && l.insert('!') && l.insert('}') && l.text() == " !}");

    l.clear();
    for (int i = 0; i < 300; i++) l.insert('a');
    CHECK("255 bytes at most", l.size() == 255 && l.caret() == 255);
    l.home();
    CHECK("full: an insert is refused", !l.insert('b') && l.size() == 255);

    l.clear();
    l.paste("take this\nnot this");
    CHECK("paste takes the first line", l.text() == "take this");
    l.clear();
    l.paste("a`b~c\x01" "d");
    CHECK("paste leaves out what a line may not hold", l.text() == "abcd");

    l.set("give Item_Bomb 5");
    l.replace(5, 14, "Item_Bottle");
    CHECK("replace a word", l.text() == "give Item_Bottle 5" && l.caret() == 16);
    l.set(std::string(250, 'x'));
    l.replace(0, 0, std::string(20, 'y'));
    CHECK("replace cuts what does not fit", l.size() == 255);

    // the line scrolls sideways so the caret's cell is in view
    LineEdit w;
    CHECK("short line: from the start", w.first_col(10) == 0);
    w.set("0123456789");
    CHECK("caret at the end of 10 in 10 cells: one cell scrolled", w.first_col(10) == 1);
    w.home();
    CHECK("caret at the start: from the start", w.first_col(10) == 0);
    w.set("01234567");
    CHECK("fits with the caret's cell", w.first_col(10) == 0);
    w.set(std::string(100, 'a'));
    CHECK("long line follows the caret", w.first_col(20) == 100 + 1 - 20);
}

// ---- the history ----
static void test_history(const std::string& dir) {
    History h;
    LineEdit l;
    CHECK("empty history: up does nothing", !h.up(l) && !h.down(l));
    CHECK("push", h.push("pos") && h.push("teleport 3") && h.push("age adult"));
    CHECK("a repeat of the last line is not stored", !h.push("age adult") && h.lines().size() == 3);
    CHECK("empty is not stored", !h.push("") && h.lines().size() == 3);
    CHECK("an older repeat is stored", h.push("pos") && h.lines().size() == 4);
    l.set("half typed");
    CHECK("up: the last line, the unsent one kept", h.up(l) && l.text() == "pos" && h.browsing());
    CHECK("up", h.up(l) && l.text() == "age adult");
    CHECK("up", h.up(l) && l.text() == "teleport 3");
    CHECK("up to the first", h.up(l) && l.text() == "pos");
    CHECK("no line before the first", !h.up(l) && l.text() == "pos");
    CHECK("down", h.down(l) && l.text() == "teleport 3");
    h.down(l), h.down(l);
    CHECK("down to the last", l.text() == "pos");
    CHECK("down past the end brings the unsent line back", h.down(l) && l.text() == "half typed" && !h.browsing());
    CHECK("nothing further down", !h.down(l));
    h.up(l);
    h.reset();
    CHECK("reset leaves browsing", !h.browsing());

    History b;
    for (int i = 0; i < 130; i++) b.push("line " + std::to_string(i));
    CHECK("bounded at 100, the newest kept", b.lines().size() == 100 && b.lines().front() == "line 30" && b.lines().back() == "line 129");

    // the file's text
    const std::string text = "pos\r\nteleport 3\n\nbad\x01line\n" + std::string(256, 'x') + "\ngood `tick\nage adult\nage adult\nlast";
    const auto p = History::parse(text);
    CHECK("parse: valid lines, CRLF, blanks, control characters, 256 bytes, a backtick, a repeat dropped",
          p == std::vector<std::string>({"pos", "teleport 3", "age adult", "last"}));
    CHECK("parse: 255 bytes is fine", History::parse(std::string(255, 'x') + "\n").size() == 1);
    std::string many;
    for (int i = 0; i < 150; i++) many += "l" + std::to_string(i) + "\n";
    const auto pm = History::parse(many);
    CHECK("parse keeps the last 100", pm.size() == 100 && pm.front() == "l50" && pm.back() == "l149");
    CHECK("serialize", History::serialize({"a", "b c"}) == "a\nb c\n");
    CHECK("serialize leaves out what could not be read back", History::serialize({"a", "", "b\tc", "d"}) == "a\nd\n");

    // the file
    const std::string path = dir + "/console_history_test.txt";
    std::remove(path.c_str());
    CHECK("a missing file is an empty history", History::read_file(path.c_str()).empty());
    CHECK("a null or empty path too", History::read_file(nullptr).empty() && History::read_file("").empty());
    CHECK("append", History::append_file(path.c_str(), "pos") && History::append_file(path.c_str(), "teleport 3"));
    CHECK("an invalid line is not appended", !History::append_file(path.c_str(), "bad\tline") && !History::append_file(path.c_str(), ""));
    CHECK("round trip", History::read_file(path.c_str()) == std::vector<std::string>({"pos", "teleport 3"}));
    CHECK("trim rewrites the last 100", History::trim_file(path.c_str(), pm) && History::read_file(path.c_str()) == pm);
    CHECK("an unwritable path is false, not an error", !History::append_file((dir + "/no/such/folder/x.txt").c_str(), "pos") &&
                                                           !History::trim_file((dir + "/no/such/folder/x.txt").c_str(), pm));
    History f;
    f.load(pm);
    CHECK("load", f.lines().size() == 100 && !f.browsing());
    std::remove(path.c_str());
}

// ---- wrapping ----
static std::vector<std::string> rows_of(const std::string& s, int cols) {
    std::vector<Span> sp;
    wrap(s, cols, sp);
    std::vector<std::string> v;
    for (const Span& x : sp) v.push_back(s.substr(x.start, x.len));
    return v;
}
static void test_wrap() {
    CHECK("a short line is one row", rows_of("hello", 20) == std::vector<std::string>({"hello"}));
    CHECK("a blank line is one row", rows_of("", 20).size() == 1 && rows_of("", 20)[0].empty());
    CHECK("exactly the width is one row", rows_of(std::string(20, 'a'), 20).size() == 1);
    CHECK("one more is two", rows_of(std::string(21, 'a'), 20).size() == 2);
    CHECK("wraps at a blank", rows_of("aaa bbb ccc ddd", 9) == std::vector<std::string>({"aaa bbb", "ccc ddd"}));
    CHECK("several blanks at a cut do not stay on the row", rows_of("abc   def", 6) == std::vector<std::string>({"abc", "def"}));
    // the continuation rows are 2 cells narrower (they are drawn indented by two)
    CHECK("continuation is narrower by the indent", rows_of("aaaa bbbb cccc dddd", 9) == std::vector<std::string>({"aaaa bbbb", "cccc", "dddd"}));
    CHECK("a word wider than the row is cut in it", rows_of(std::string(25, 'a'), 10) == std::vector<std::string>({std::string(10, 'a'), std::string(8, 'a'), std::string(7, 'a')}));
    CHECK("trailing blanks do not make a row", rows_of("abc   ", 3).size() == 1);
    CHECK("indented text keeps its indent", rows_of("   Item_Bomb      Bombs (pouch)", 20)[0].substr(0, 3) == "   ");
    CHECK("leading blanks are not a place to cut", rows_of("   " + std::string(30, 'z'), 10)[0].size() == 10);
    // nothing lost: every non-blank character comes back in order
    bool ok = true;
    for (int cols = 4; cols < 40 && ok; cols++)
        for (const char* s : {"the quick brown fox jumps over the lazy dog and keeps running", "  indented text with   gaps   inside it  ", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "x"}) {
            std::string joined;
            for (const auto& r : rows_of(s, cols)) {
                ok &= (int)r.size() <= cols;
                for (char c : r)
                    if (c != ' ') joined += c;
            }
            std::string want;
            for (const char* q = s; *q; q++)
                if (*q != ' ') want += *q;
            ok &= joined == want;
        }
    CHECK("wrap loses nothing and never exceeds the width", ok);
}

// ---- the output ----
static void test_output() {
    Output o;
    o.print("one\ntwo\n\nfour", Style::kInk, 100);
    CHECK("lines split at \\n, a blank one kept", o.size() == 4 && o.at(2).text.empty() && o.at(3).text == "four");
    o.print("tab\there\r\nctl\x01\x7f" "x\xc3\xa9", Style::kInk, 100);
    CHECK("tabs are blanks, control characters dropped, other bytes ?", o.at(4).text == "tab here" && o.at(5).text == "ctlx??");
    Output l;
    l.print(std::string(700, 'a').c_str(), Style::kInk, 0);
    CHECK("a line of 700 bytes is 320 + 320 + 60", l.size() == 3 && l.at(0).text.size() == 320 && l.at(1).text.size() == 320 && l.at(2).text.size() == 60);
    // the registry's longest help row (a name column and a description of about 150 bytes) is one line, wrapped at a space
    const std::string help_row = "  give ITEM [N]              add N (1 to 63, 1 if left out) of an Inventory page item by its pouch name or label; equipment and songs are unlocked; a world command  [world]";
    Output hr;
    hr.print(help_row.c_str(), Style::kName, 0, 29);
    std::vector<Span> sp;
    wrap(help_row, 131, sp);
    CHECK("a help row of 175 bytes is one line of the output, its name split kept", help_row.size() > 160 && hr.size() == 1 && hr.at(0).text == help_row && hr.at(0).split == 29);
    CHECK("and wraps into two rows, cut at a blank, nothing lost", sp.size() == 2 && sp[1].start > 0 && help_row[(size_t)sp[1].start - 1] == ' ' && sp[1].start + sp[1].len == (int)help_row.size());
    Output nm;
    nm.print(("   " + std::string(400, 'n')).c_str(), Style::kName, 0, 3);
    CHECK("a Tab list's split is kept in the first piece only", nm.at(0).split == 3 && nm.at(1).split == 0 && nm.at(1).style == Style::kDim);
    Output r;
    for (int i = 0; i < 250; i++) r.print(("line " + std::to_string(i)).c_str(), Style::kInk, 0);
    CHECK("the ring holds 200 lines, the newest", r.size() == 200 && r.at(0).text == "line 50" && r.at(199).text == "line 249");
    CHECK("the sequence numbers only go up", r.at(1).seq == r.at(0).seq + 1);
    r.clear();
    CHECK("clear", r.size() == 0 && !r.scrolled());

    // the view: the newest at the bottom, bottom-aligned when short
    Output v;
    for (int i = 0; i < 30; i++) v.print(("row " + std::to_string(i)).c_str(), Style::kInk, 0);
    std::vector<Output::Row> rows;
    v.view(40, 10, rows);
    CHECK("the last 10 rows, oldest first", rows.size() == 10 && rows.front().line->text == "row 20" && rows.back().line->text == "row 29");
    Output few;
    few.print("a\nb", Style::kInk, 0);
    few.view(40, 10, rows);
    CHECK("a short output is as many rows as it has", rows.size() == 2);

    // scrolling back: the rows move, the view is pinned to its line while output arrives
    CHECK("not scrolled", !v.scrolled());
    v.scroll_by(5, 40, 10);
    v.view(40, 10, rows);
    CHECK("scrolled back 5 rows", v.scrolled() && rows.back().line->text == "row 24" && rows.front().line->text == "row 15");
    v.print("new output", Style::kInk, 0);
    v.print("more output", Style::kInk, 0);
    v.view(40, 10, rows);
    CHECK("pinned to its line while output arrives", rows.back().line->text == "row 24");
    v.scroll_by(-2, 40, 10);
    v.view(40, 10, rows);
    CHECK("forward 2 rows", rows.back().line->text == "row 26");
    v.scroll_by(-100, 40, 10);
    CHECK("forward to the end: back to the newest", !v.scrolled());
    v.view(40, 10, rows);
    CHECK("newest rows again", rows.back().line->text == "more output");
    v.scroll_by(1000, 40, 10);
    v.view(40, 10, rows);
    CHECK("back to the oldest: the view's top is the first row", v.scrolled() && rows.size() == 10 && rows.front().line->text == "row 0");
    v.scroll_newest();
    CHECK("scroll_newest", !v.scrolled());
    Output sh;
    sh.print("a\nb\nc", Style::kInk, 0);
    sh.scroll_by(5, 40, 10);
    CHECK("an output shorter than the view cannot be scrolled", !sh.scrolled());

    // wrapped rows: scrolling is by rows, and a new width keeps the pinned line
    Output w;
    w.print("short", Style::kInk, 0);
    w.print("alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu", Style::kInk, 0);
    w.print("tail one", Style::kInk, 0);
    w.print("tail two", Style::kInk, 0);
    CHECK("wide: 4 rows", w.total_rows(80) == 4);
    CHECK("narrow: the long line is several rows", w.total_rows(20) > 5);
    w.scroll_by(1, 20, 4);   // (one row back from the end: "tail one" is the bottom row)
    w.view(20, 4, rows);
    CHECK("pinned on a line", rows.back().line->text == "tail one");
    w.view(80, 3, rows);   // (4 rows in all at this width: a view of 3 can sit on the second to last)
    CHECK("the same line after a resize", rows.back().line->text == "tail one");
    // pinned on a row inside a wrapped line: new output leaves it on that row
    Output mid;
    mid.print("short", Style::kInk, 0);
    mid.print("alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu", Style::kInk, 0);
    mid.print("tail", Style::kInk, 0);
    mid.scroll_by(1, 20, 3);   // (the long line's last row is the bottom row)
    mid.view(20, 3, rows);
    const std::string pinned_row = rows.back().line->text.substr(rows.back().start, rows.back().len);
    CHECK("pinned on the long line's last row", !rows.back().first && rows.back().line->text.find("alpha") == 0 && rows.back().start + rows.back().len == (int)rows.back().line->text.size());
    mid.print("new one", Style::kInk, 0);
    mid.view(20, 3, rows);
    CHECK("the same row of the same line after new output", !rows.back().first && rows.back().line->text.substr(rows.back().start, rows.back().len) == pinned_row);
    Output ring;   // (the pinned line leaves the ring: the view stays on the oldest)
    for (int i = 0; i < 30; i++) ring.print(("r" + std::to_string(i)).c_str(), Style::kInk, 0);
    ring.scroll_by(1000, 40, 5);
    for (int i = 0; i < 300; i++) ring.print("x", Style::kInk, 0);
    ring.view(40, 5, rows);
    CHECK("a pinned line that left the ring: the oldest line", rows.size() == 5 && ring.scrolled());
}

// ---- the notify lines ----
static void test_notify() {
    Output o;
    std::vector<NotifyLine> n;
    for (int i = 0; i < 6; i++) o.print(("n" + std::to_string(i)).c_str(), Style::kInk, 1000 + i * 100);
    o.notify(1600, 5000, 4, n);
    CHECK("the last four lines, oldest first", n.size() == 4 && n[0].line->text == "n2" && n[3].line->text == "n5" && n[0].alpha == 1.0f);
    o.notify(1600, 5000, 3, n);
    CHECK("as many as the strip has rows", n.size() == 3 && n[0].line->text == "n3");
    o.notify(1600, 5000, 9, n);
    CHECK("never more than four", n.size() == 4);
    o.notify(6100, 5000, 4, n);
    CHECK("each line has its own clock: n2 (1200) is over at 6200, n5 (1500) at 6500", n.size() == 4);
    o.notify(6201, 5000, 4, n);
    CHECK("n2 expired", n.size() == 3 && n[0].line->text == "n3");
    // the fade: the last 500 ms
    o.notify(6300 - 250, 5000, 4, n);   // (n3 printed at 1300 has 250 ms left at 6050)
    bool faded = false;
    for (const auto& x : n)
        if (x.line->text == "n3") faded = near(x.alpha, 0.5f);
    CHECK("half way through the fade: alpha 0.5", faded);
    o.notify(6000, 5000, 4, n);
    bool full = true;
    for (const auto& x : n)
        if (x.line->text == "n3") full = x.alpha == 1.0f;   // (300 ms of 500 ms... n3: age 4700, 300 left: faded)
    CHECK("the fade starts 500 ms before the end", !full);
    o.notify(1600, 0, 4, n);
    CHECK("Off: none", n.empty());
    o.notify(100000, 5000, 4, n);
    CHECK("long after: none, and not alive", n.empty() && !o.notify_alive(100000, 5000));
    CHECK("alive while a clock runs", o.notify_alive(1700, 5000));
    o.clear_notify();
    o.notify(1600, 5000, 4, n);
    CHECK("clear_notify: none", n.empty() && !o.notify_alive(1700, 5000));
    o.print("later", Style::kInk, 9000);
    o.notify(9100, 5000, 4, n);
    CHECK("a line printed after the clear has its clock", n.size() == 1 && n[0].line->text == "later");
    // the edges: alive for its whole time, gone at the end, and the fade ends at nothing
    Output b;
    b.print("edge", Style::kInk, 9000);
    b.notify(13999, 5000, 4, n);
    CHECK("alive until the last millisecond, nearly gone", n.size() == 1 && n[0].alpha > 0 && n[0].alpha < 0.01f);
    b.notify(14000, 5000, 4, n);
    CHECK("gone at its time", n.empty());
    b.notify(9000 + 5000 - 500, 5000, 4, n);
    CHECK("the fade starts at 500 ms from the end: still 1 there, less a millisecond later", n.size() == 1 && n[0].alpha == 1.0f);
    b.notify(9000 + 5000 - 499, 5000, 4, n);
    CHECK("less a millisecond later", n.size() == 1 && n[0].alpha < 1.0f);
    b.notify(9000, 3000, 4, n);
    CHECK("3 s: alive at the start", n.size() == 1 && n[0].alpha == 1.0f);
}

// ---- the console ----
static const ConArg give_args[] = {{"ITEM", CA_ITEM, 0, 0, nullptr, 0, 0}, {"COUNT", CA_INT, 1, 0, nullptr, -99, 99}};
static const ConArg time_args[] = {{"H", CA_WORD, 1, 0, nullptr, 0, 0}};
static const ConCommand test_table[] = {
    {"secret", "secret", "time", "hidden", nullptr, 0, CON_LOCAL, 0, nullptr, 0, 1, nullptr},   // (hidden first, with an alias that is another command's name)
    {"give", "give", nullptr, "add an item to the pouch (a negative COUNT takes items away)", give_args, 2, CON_WORLD, CON_NEEDS_SAVE, CON_WHY_SAVE, 0, 0, nullptr},
    {"time", "time", nullptr, "the clock", time_args, 1, CON_READ, 0, nullptr, 0, 0, nullptr},
    {"teleport", "teleport", "tp", "go to a map", nullptr, 0, CON_LOCAL, 0, nullptr, 0, 0, nullptr},
};
#define TEST_N ((int)(sizeof test_table / sizeof test_table[0]))
static const char* const kItems[] = {"Item_Bomb", "Item_BombBag_Small", "Item_Boomerang", "Item_Bottle"};
static int names_fn(void*, int kind, int index, char* out, size_t cap) {
    if (kind != CA_ITEM || index >= 4) return 0;
    snprintf(out, cap, "%s", kItems[index]);
    return 1;
}
static std::vector<std::string> g_many;
static int many_fn(void*, int kind, int index, char* out, size_t cap) {
    if (kind != CA_ITEM || index >= (int)g_many.size()) return 0;
    snprintf(out, cap, "%s", g_many[index].c_str());
    return 1;
}

static void test_console_basics() {
    Console c;
    CHECK("the console starts with the registry's table", c.table && c.table_n >= 6);
    CHECK("closed", !c.is_open() && c.slide.state() == Slide::kClosed);
    c.set_view(100, 16);
    CHECK("toggle opens", c.toggle(1000) && c.is_open());
    CHECK("the first open says what it is, dim", c.out.size() == 1 && c.out.at(0).text == kFirstLine && c.out.at(0).style == Style::kDim);
    CHECK("and it is not a notify line", !c.out.notify_alive(1001, 5000));
    CHECK("toggle closes", !c.toggle(2000) && !c.is_open());
    c.toggle(3000);
    CHECK("the line says it once", c.out.size() == 1);
    // closing clears the unsent line
    type_text(c, "pos 1 2");
    c.toggle(4000);
    CHECK("closing clears the unsent line", c.line.empty());
    c.toggle(5000);
    // notify clocks are cleared by the toggle: a line printed before the press does not come back
    c.print("seen in the console", Style::kInk, 5100);
    c.toggle(5200);
    CHECK("closing clears the clocks of what was read", !c.out.notify_alive(5300, 5000));
    c.print("arrived: Market", Style::kInk, 5400);
    CHECK("a result after the close has its clock", c.out.notify_alive(5500, 5000));
    c.toggle(5600);
    CHECK("opening clears them too", !c.out.notify_alive(5700, 5000));

    // Esc: clears a non-empty line, then closes
    Console e;
    e.toggle(0);
    type_text(e, "give Item");
    Result r = e.key(Key::kEscape, {}, 10);
    CHECK("Esc with text clears it and stays open", e.line.empty() && e.is_open() && !r.closed);
    r = e.key(Key::kEscape, {}, 20);
    CHECK("Esc on an empty line closes", !e.is_open() && r.closed);

    // Enter
    Console s;
    s.toggle(0);
    s.set_view(100, 16);
    type_text(s, "  pos 1 2 3  ");
    r = s.key(Key::kEnter, {}, 100);
    CHECK("Enter hands the trimmed line over", r.submit && r.line == "pos 1 2 3" && s.line.empty());
    CHECK("echoed with its ] in the echo colour", last_line(s) == "]pos 1 2 3" && s.out.at(s.out.size() - 1).style == Style::kEcho);
    CHECK("kept in the history", s.history.lines().size() == 1 && s.history.lines()[0] == "pos 1 2 3");
    r = s.key(Key::kEnter, {}, 110);
    CHECK("an empty line runs nothing and echoes nothing", !r.submit && last_line(s) == "]pos 1 2 3");
    type_text(s, "pos 1 2 3");
    s.key(Key::kEnter, {}, 120);
    CHECK("a repeat is echoed again, kept once", s.history.lines().size() == 1 && s.out.size() == 3);
    type_text(s, "clear");
    r = s.key(Key::kEnter, {}, 130);
    CHECK("clear is the console's own: nothing is sent, the output is empty", !r.submit && s.out.size() == 0);
    type_text(s, "set con_height full");
    r = s.key(Key::kEnter, {}, 140);
    CHECK("anything else goes to the registry", r.submit && r.line == "set con_height full");
    s.clear_output();
    CHECK("Ctrl+L", s.out.size() == 0);

    // history keys
    Console h;
    h.toggle(0);
    for (const char* l : {"pos", "age adult", "teleport 3"}) type_text(h, l), h.key(Key::kEnter, {}, 1);
    type_text(h, "draft");
    h.key(Key::kUp, {}, 2);
    CHECK("Up: the last line", h.line.text() == "teleport 3");
    h.key(Key::kUp, {}, 2);
    h.key(Key::kDown, {}, 2);
    CHECK("Up Up Down", h.line.text() == "teleport 3");
    h.key(Key::kDown, {}, 2);
    CHECK("Down past the end: the unsent line", h.line.text() == "draft");
    // editing keys
    h.line.clear();
    type_text(h, "abc");
    h.key(Key::kLeft, {}, 3), h.key(Key::kLeft, {}, 3);
    h.type('X');
    CHECK("Left Left X", h.line.text() == "aXbc");
    h.key(Key::kHome, {}, 3);
    h.key(Key::kDelete, {}, 3);
    CHECK("Home Delete", h.line.text() == "Xbc");
    h.key(Key::kEnd, {}, 3);
    h.key(Key::kBackspace, {}, 3);
    CHECK("End Backspace", h.line.text() == "Xb");
    h.key(Key::kRight, {}, 3);
    CHECK("Right at the end", h.line.caret() == 2);
    h.type('`');
    h.type('~');
    CHECK("the toggle key's own character never lands in the line", h.line.text() == "Xb");
    h.paste("c d\nignored");
    CHECK("paste", h.line.text() == "Xbc d");
}

static void test_console_scroll() {
    Console c;
    c.toggle(0);
    c.set_view(60, 10);
    for (int i = 0; i < 60; i++) c.print(("o" + std::to_string(i)).c_str(), Style::kInk, 0);
    std::vector<Output::Row> rows;
    c.out.view(60, 10, rows);
    CHECK("at the newest", rows.back().line->text == "o59" && !c.out.scrolled());
    c.key(Key::kPageUp, {}, 1);
    c.out.view(60, 10, rows);
    CHECK("PgUp: half a page (5 rows)", c.out.scrolled() && rows.back().line->text == "o54");
    c.key(Key::kPageUp, {}, 1);
    c.out.view(60, 10, rows);
    CHECK("PgUp again", rows.back().line->text == "o49");
    c.key(Key::kPageDown, {}, 1);
    c.out.view(60, 10, rows);
    CHECK("PgDn", rows.back().line->text == "o54");
    c.wheel(1);
    c.out.view(60, 10, rows);
    CHECK("the wheel: 3 rows a notch, away from the player is back", rows.back().line->text == "o51");
    c.wheel(-2);
    c.out.view(60, 10, rows);
    CHECK("wheel the other way", rows.back().line->text == "o57");
    c.key(Key::kHome, {false, true}, 1);
    c.out.view(60, 10, rows);
    CHECK("Ctrl+Home: the oldest line", rows.front().line->text.size() > 0 && rows.front().line->text == c.out.at(0).text);
    c.key(Key::kEnd, {false, true}, 1);
    CHECK("Ctrl+End: the newest", !c.out.scrolled());
    // plain Home and End are the caret's
    type_text(c, "abc");
    c.key(Key::kHome, {}, 1);
    CHECK("Home moves the caret", c.line.caret() == 0 && !c.out.scrolled());
    // typing, Enter and reaching the end bring the view back
    c.key(Key::kPageUp, {}, 1);
    CHECK("scrolled back", c.out.scrolled());
    c.type('x');
    CHECK("typing brings the view back to the newest line", !c.out.scrolled());
    c.key(Key::kPageUp, {}, 1);
    c.key(Key::kEnter, {}, 2);
    CHECK("running a command does", !c.out.scrolled());
    c.key(Key::kPageUp, {}, 1);
    c.key(Key::kPageDown, {}, 1);
    c.key(Key::kPageDown, {}, 1);
    c.key(Key::kPageDown, {}, 1);
    CHECK("PgDn to the end", !c.out.scrolled());
    // a one-row view still moves
    c.set_view(60, 1);
    c.key(Key::kPageUp, {}, 1);
    CHECK("a view of one row scrolls by one", c.out.scrolled());
}

static void test_console_tab() {
    Console c;
    c.table = test_table, c.table_n = (int)(sizeof test_table / sizeof test_table[0]);
    c.data = {nullptr, names_fn};
    c.toggle(0);
    c.set_view(100, 16);
    // one candidate: into the line with a space
    type_text(c, "ti");
    c.key(Key::kTab, {}, 1);
    CHECK("one candidate goes in with a space", c.line.text() == "time " && c.line.caret() == 5);
    CHECK("and prints nothing", c.out.size() == 1);   // (the first line only)
    // the console's own command
    c.line.clear();
    type_text(c, "cle");
    c.key(Key::kTab, {}, 1);
    CHECK("clear is offered", c.line.text() == "clear ");
    // several: the usage, the candidates with their summaries, the common prefix
    c.line.clear();
    c.end_cycle();
    c.key(Key::kTab, {}, 2);
    CHECK("an empty line: every command, hidden ones not", has_line(c, "   give      add an item to the pouch (a negative COUNT takes items away)") && has_line(c, "   time      the clock") && has_line(c, "   tp        go to a map") &&
                                                           !has_line(c, "   secret    hidden"));
    CHECK("the console's own command is in the list, with its summary", has_line(c, std::string("   clear     ") + kLocalSummary));
    CHECK("the names are in the Tab list's colour, the summary after the split", c.out.at(c.out.size() - 1).style == Style::kName && c.out.at(c.out.size() - 1).split == 5 && c.out.at(c.out.size() - 3).split == 11);
    CHECK("nothing in common: the line stays", c.line.empty() && c.cycling());
    // the same Tab again cycles and prints nothing
    const size_t before = c.out.size();
    c.key(Key::kTab, {}, 3);
    CHECK("cycling: the first candidate", c.line.text() == "clear" && c.out.size() == before);
    c.key(Key::kTab, {}, 3);
    CHECK("the next", c.line.text() == "give");
    c.key(Key::kTab, {true, false}, 3);
    CHECK("Shift+Tab goes back", c.line.text() == "clear");
    c.key(Key::kTab, {true, false}, 3);
    CHECK("Shift+Tab from the first wraps to the last", c.line.text() == "tp");
    c.key(Key::kTab, {}, 3);
    CHECK("and Tab wraps to the first", c.line.text() == "clear");
    c.type('x');
    CHECK("typing ends the cycle", !c.cycling());

    // t: teleport and tp, the common prefix is the typed letter; the usage of no command
    Console t;
    t.table = test_table, t.table_n = TEST_N;
    t.toggle(0);
    t.set_view(100, 16);
    type_text(t, "t");
    t.key(Key::kTab, {}, 1);
    CHECK("t: the two candidates, the common prefix", t.line.text() == "t" && has_line(t, "   teleport  go to a map") && has_line(t, "   tp        go to a map"));
    type_text(t, "e");
    t.key(Key::kTab, {}, 1);
    CHECK("te: one candidate", t.line.text() == "teleport ");

    // arguments: the data source, the usage line first with its tag, the common prefix put in the line
    Console g;
    g.table = test_table, g.table_n = TEST_N;
    g.data = {nullptr, names_fn};
    g.toggle(0);
    g.set_view(100, 16);
    type_text(g, "give Item_B");
    g.key(Key::kTab, {}, 1);
    CHECK("the usage with the class tag, then the four names", has_line(g, "give ITEM [COUNT]    add an item to the pouch (a negative COUNT takes items away)    [world]"));
    CHECK("the candidates", has_line(g, "   Item_Bomb") && has_line(g, "   Item_BombBag_Small") && has_line(g, "   Item_Boomerang") && has_line(g, "   Item_Bottle"));
    CHECK("the longest common prefix is put in the line", g.line.text() == "give Item_Bo" && g.line.caret() == 12);
    CHECK("the usage comes before the candidates", usage_before(g, "give ITEM", "   Item_Bomb"));
    g.key(Key::kTab, {}, 2);
    CHECK("cycling inside the word", g.line.text() == "give Item_Bomb");
    g.key(Key::kTab, {}, 2);
    CHECK("next", g.line.text() == "give Item_BombBag_Small");
    // in a room the tag says so
    Console rm;
    rm.table = test_table, rm.table_n = TEST_N;
    rm.room = CON_ROOM_IN;
    rm.toggle(0);
    type_text(rm, "give ");
    rm.key(Key::kTab, {}, 1);
    CHECK("in a room a world command's tag says it is off", has_line(rm, "give ITEM [COUNT]    add an item to the pouch (a negative COUNT takes items away)    [world: off in a room]"));
    // nothing to complete: the usage alone
    Console n;
    n.table = test_table, n.table_n = TEST_N;
    n.toggle(0);
    type_text(n, "time 12 ");
    const size_t b = n.out.size();
    n.key(Key::kTab, {}, 1);
    CHECK("past the last argument: the usage alone", n.out.size() == b + 1 && last_line(n) == "time [H]    the clock" && n.line.text() == "time 12 ");
    n.line.clear();
    type_text(n, "nosuch ");
    const size_t b2 = n.out.size();
    n.key(Key::kTab, {}, 1);
    CHECK("an unknown command: nothing", n.out.size() == b2);
    // more than 12: packed several to a row, names only
    g_many.clear();
    for (int i = 0; i < 30; i++) g_many.push_back("Item_" + std::string(1, (char)('A' + i % 26)) + std::to_string(i));
    Console p;
    p.table = test_table, p.table_n = TEST_N;
    p.data = {nullptr, many_fn};
    p.toggle(0);
    p.set_view(60, 16);
    type_text(p, "give ");
    const size_t b3 = p.out.size();
    p.key(Key::kTab, {}, 1);
    const size_t rowsn = p.out.size() - b3;
    CHECK("30 candidates are packed: fewer rows than names, the usage first", rowsn > 2 && rowsn < 15);
    bool within = true;
    for (size_t i = b3 + 1; i < p.out.size(); i++) within &= (int)p.out.at(i).text.size() <= 60 && p.out.at(i).text.rfind("   Item_", 0) == 0;
    CHECK("each packed row is within the width and starts at the indent", within);
    // 64 or more: the cap and "N more"
    g_many.clear();
    for (int i = 0; i < 100; i++) g_many.push_back("Map_" + std::to_string(1000 + i));
    Console q;
    q.table = test_table, q.table_n = TEST_N;
    q.data = {nullptr, many_fn};
    q.toggle(0);
    q.set_view(100, 16);
    type_text(q, "give Map");
    q.key(Key::kTab, {}, 1);
    CHECK("more than the cap: how many are left out", has_line(q, "... 36 more: type more letters"));
    CHECK("the common prefix covers them all", q.line.text() == "give Map_10");
    // matches past the cap still shorten the common prefix: 64 names of one kind, then 36 of another
    g_many.clear();
    for (int i = 0; i < 64; i++) g_many.push_back("Map_A" + std::to_string(10 + i));
    for (int i = 0; i < 36; i++) g_many.push_back("Map_B" + std::to_string(10 + i));
    Console z;
    z.table = test_table, z.table_n = TEST_N;
    z.data = {nullptr, many_fn};
    z.toggle(0);
    z.set_view(100, 16);
    type_text(z, "give Map");
    z.key(Key::kTab, {}, 1);
    CHECK("a past-the-cap match shortens the common prefix", z.line.text() == "give Map_" && has_line(z, "... 36 more: type more letters"));
    // the first Shift+Tab after a list goes to the last candidate
    Console sh;
    sh.table = test_table, sh.table_n = TEST_N;
    sh.toggle(0);
    sh.set_view(100, 16);
    sh.key(Key::kTab, {}, 1);
    sh.key(Key::kTab, {true, false}, 1);
    CHECK("the first Shift+Tab after the list: the last candidate", sh.line.text() == "tp");
    // a hidden form's alias does not describe the command it shares a name with
    CHECK("a hidden form's summary is not the command's", !has_line(c, "   time      hidden") && has_line(c, "   time      the clock"));
}

static void test_console_reply() {
    Console c;
    c.reply(CS_OK, "pos 1.00 2.00 3.00   # Map child", 1);
    CHECK("ok: ink, as is", last_line(c) == "pos 1.00 2.00 3.00   # Map child" && c.out.at(c.out.size() - 1).style == Style::kInk);
    c.reply(CS_PENDING, "queued: waiting for Link", 2);
    CHECK("pending: dim", last_line(c) == "queued: waiting for Link" && c.out.at(c.out.size() - 1).style == Style::kDim);
    c.reply(CS_REFUSED, "this sets the clock of the whole room", 3);
    CHECK("refused: amber, with its word", last_line(c) == "refused: this sets the clock of the whole room" && c.out.at(c.out.size() - 1).style == Style::kWarn);
    c.reply(CS_UNAVAILABLE, "no save is loaded", 4);
    CHECK("unavailable: amber", last_line(c) == "unavailable: no save is loaded" && c.out.at(c.out.size() - 1).style == Style::kWarn);
    c.reply(CS_TIMEOUT, "Link was not updated for 10 s", 5);
    CHECK("timeout: amber", c.out.at(c.out.size() - 1).style == Style::kWarn && last_line(c).rfind("timeout: ", 0) == 0);
    c.reply(CS_FAILED, "no bag", 6);
    CHECK("failed: red", last_line(c) == "failed: no bag" && c.out.at(c.out.size() - 1).style == Style::kErr);
    c.reply(CS_USAGE, "missing argument Z\nusage: pos X Y Z", 7);
    CHECK("usage: red, the log's words, the rest as is", has_line(c, "usage: missing argument Z") && last_line(c) == "usage: pos X Y Z" && c.out.at(c.out.size() - 1).style == Style::kErr);
    c.reply(CS_UNKNOWN, "no command foo: help lists them", 8);
    CHECK("unknown: red, no prefix", last_line(c) == "no command foo: help lists them" && c.out.at(c.out.size() - 1).style == Style::kErr);
    c.reply(CS_CANCELLED, "replaced", 9);
    CHECK("cancelled: dim", c.out.at(c.out.size() - 1).style == Style::kDim);
    const size_t n = c.out.size();
    c.reply(CS_OK, "", 10);
    c.reply(CS_OK, nullptr, 10);
    CHECK("an empty answer prints nothing", c.out.size() == n);
    c.reply(CS_OK, "a\nb\nc", 11);
    CHECK("a longer answer is a line each", c.out.size() == n + 3 && last_line(c) == "c");
    c.other_door("live: pos 1 2 3 -> ok: returned", 12);
    CHECK("another door's line", last_line(c) == "live: pos 1 2 3 -> ok: returned");
}

static void test_console_pad() {
    Console c;
    c.set_view(100, 16);
    c.pad_mode = true;
    c.height = kThird;
    CHECK("a pad: at least Half", c.effective_height() == kHalf);
    c.height = kFull;
    CHECK("Full stays Full", c.effective_height() == kFull);
    c.pad_mode = false;
    c.height = kThird;
    CHECK("no pad: as set", c.effective_height() == kThird);
    c.pad_mode = true;
    c.toggle(0);
    for (const char* l : {"teleport 3", "pos", "age adult"}) type_text(c, l), c.key(Key::kEnter, {}, 1);
    CHECK("Recent: the history, newest first", c.picker.items[Picker::kRecent].size() == 3 && c.picker.items[Picker::kRecent][0].line == "age adult" && c.picker.items[Picker::kRecent][2].line == "teleport 3");
    const auto& sug = c.picker.items[Picker::kSuggested];
    CHECK("Suggested: the commands of the table, hidden ones not, once each", !sug.empty() && sug[0].line == "help" && !sug[0].desc.empty());
    bool hidden = false, dup = false;
    for (size_t i = 0; i < sug.size(); i++) {
        hidden |= sug[i].line == "cheat";
        for (size_t j = i + 1; j < sug.size(); j++) dup |= sug[i].line == sug[j].line;
    }
    CHECK("no hidden command, no repeat", !hidden && !dup);
    // D-pad chooses, A runs
    CHECK("the picker starts on Recent", c.picker.tab == Picker::kRecent && c.picker.sel[0] == 0);
    c.pad(PadKey::kDown, 2);
    CHECK("Down", c.picker.sel[0] == 1);
    c.pad(PadKey::kDown, 2), c.pad(PadKey::kDown, 2), c.pad(PadKey::kDown, 2);
    CHECK("Down stops at the last", c.picker.sel[0] == 2);
    c.pad(PadKey::kUp, 2);
    CHECK("Up", c.picker.sel[0] == 1);
    c.pad(PadKey::kRB, 2);
    CHECK("RB: Suggested", c.picker.tab == Picker::kSuggested);
    c.pad(PadKey::kLB, 2);
    CHECK("LB: Recent", c.picker.tab == Picker::kRecent);
    Result r = c.pad(PadKey::kA, 3);
    CHECK("A runs the chosen line", r.submit && r.line == "pos" && last_line(c) == "]pos");
    // X copies and edits
    c.pad(PadKey::kX, 4);
    CHECK("X copies it into the line and edits", c.picker.editing && c.line.text() == "age adult" && !c.line.empty());
    c.pad(PadKey::kLeft, 4), c.pad(PadKey::kLeft, 4);
    c.pad(PadKey::kUp, 4);
    CHECK("editing: Up cycles the character at the caret", c.line.text() == "age adumt" || c.line.text() == "age aduls" || c.line.text() != "age adult");
    c.pad(PadKey::kDown, 4);
    CHECK("and Down cycles it back", c.line.text() == "age adult");
    c.pad(PadKey::kLB, 4);
    CHECK("LB removes a character", c.line.text() == "age adlt");
    c.pad(PadKey::kRB, 4);
    CHECK("RB adds one", c.line.size() == 9);
    c.pad(PadKey::kY, 4);
    CHECK("Y clears the line", c.line.empty());
    c.pad(PadKey::kB, 4);
    CHECK("B ends the edit", !c.picker.editing && c.is_open());
    r = c.pad(PadKey::kB, 5);
    CHECK("B closes", r.closed && !c.is_open());
    // the picker's Suggested offers the arguments when the line has a command
    Console a;
    a.pad_mode = true;
    a.toggle(0);
    a.line.set("age ");
    a.rebuild_picker();
    CHECK("Suggested: the arguments the schema can offer come first", a.picker.items[Picker::kSuggested].size() > 3 && a.picker.items[Picker::kSuggested][0].line == "age adult" && a.picker.items[Picker::kSuggested][2].line == "age toggle");
}

// ---- the layout ----
struct Shape {
    float w, h;
    int size;   // (1 Small, 2 Medium, 3 Large: ui::unit)
};
static lay::Params params_for(Shape sh, int height, bool pad, float strip_right = 1e9f) {
    lay::Params p;
    p.w = sh.w, p.h = sh.h;
    const float k = sh.size == 1 ? 0.85f : sh.size == 3 ? 1.3f : 1.0f;   // (vk_ui.h unit)
    p.s = sh.h / 720.0f * k;
    p.safe = sh.h * (sh.size == 3 ? 0.05f : 0.025f);
    p.height = height, p.pad = pad, p.strip_right_max = strip_right;
    return p;
}
static bool inside(const lay::Rect& a, const lay::Rect& b) { return a.x0 >= b.x0 - 0.01f && a.x1 <= b.x1 + 0.01f && a.y0 >= b.y0 - 0.01f && a.y1 <= b.y1 + 0.01f; }
static bool apart(const lay::Rect& a, const lay::Rect& b) { return a.y1 <= b.y0 + 0.01f || b.y1 <= a.y0 + 0.01f || a.x1 <= b.x0 + 0.01f || b.x1 <= a.x0 + 0.01f; }

static void test_layout() {
    // rows and columns per height at the usual sizes: the same at every 16:9 size, as everything scales with the unit
    const Shape sizes[] = {{1280, 720, 2}, {1920, 1080, 2}, {2560, 1440, 2}, {3840, 2160, 2}};
    for (const Shape& sh : sizes) {
        const lay::Metrics third = lay::metrics(params_for(sh, kThird, false)), half = lay::metrics(params_for(sh, kHalf, false)), full = lay::metrics(params_for(sh, kFull, false));
        char what[96];
        snprintf(what, sizeof what, "%gx%g: Third 10 rows, Half 16, Full 35", sh.w, sh.h);
        CHECK(what, third.out_rows == 10 && half.out_rows == 16 && full.out_rows == 35);
        snprintf(what, sizeof what, "%gx%g: 131 columns", sh.w, sh.h);
        CHECK(what, half.cols == 131 && third.cols == 131 && full.cols == 131);
        snprintf(what, sizeof what, "%gx%g: the plate's heights are a third, a half and the whole", sh.w, sh.h);
        CHECK(what, near(third.plate_h, std::floor(sh.h / 3)) && near(half.plate_h, sh.h / 2) && near(full.plate_h, sh.h));
        CHECK("the font is 15 points and a row 19", near(half.font, 15 * sh.h / 720) && near(half.row, 19 * sh.h / 720));
        CHECK("the advance is 0.64 em", near(half.advance, half.font * 0.64f, 1e-3f));
        CHECK("the frame is the whole window at 16:9", half.frame.x0 == 0 && near(half.frame.x1, sh.w));
    }
    // the font's advance: more columns for a narrower face
    lay::Params narrow = params_for(sizes[0], kHalf, false);
    narrow.advance_em = 0.6f;
    CHECK("0.6 em (Liberation Mono): 140 columns", lay::metrics(narrow).cols == 140);
    // ultrawide: the plate is the 16:9 frame in the middle
    const lay::Params uw = params_for({5120, 1440, 2}, kHalf, false);
    const lay::Metrics mu = lay::metrics(uw);
    CHECK("ultrawide: the frame is 2560 wide in the middle", near(mu.frame.w(), 2560) && near(mu.frame.x0, 1280) && mu.cols == 131);
    const lay::Metrics m43 = lay::metrics(params_for({1024, 768, 2}, kHalf, false));
    CHECK("narrower than 16:9: the whole width", m43.frame.x0 == 0 && near(m43.frame.w(), 1024));
    // Menu size
    const lay::Metrics ml = lay::metrics(params_for({1280, 720, 3}, kHalf, false)), ms = lay::metrics(params_for({1280, 720, 1}, kHalf, false));
    CHECK("Large: fewer rows and columns, the TV margin", ml.out_rows == 11 && ml.cols < 131 && near(ml.margin, 36));
    CHECK("Small: more", ms.out_rows == 19 && ms.cols > 131);
    CHECK("Medium: a margin of 9 points", near(lay::metrics(params_for({1280, 720, 2}, kHalf, false)).margin, 9));
    // a pad: at least Half, the picker takes rows
    const lay::Metrics pad = lay::metrics(params_for({1280, 720, 2}, kThird, true));
    CHECK("a pad at Third is Half high", near(pad.plate_h, 360) && pad.effective_height == kHalf);
    CHECK("the picker takes its rows from the output", pad.out_rows < 16 && pad.out_rows >= 5 && pad.picker_h > 0);
    CHECK("Medium: the picker has the two lines for the chosen one's whole text", pad.picker_rows == lay::kPickerRows && pad.detail_rows == lay::kPickerDetail && near(pad.picker_h, 9 * pad.row + 16));
    const lay::Metrics padl = lay::metrics(params_for({1280, 720, 3}, kHalf, true));
    CHECK("Large at Half: no room for them, the choices only, three output rows left", padl.detail_rows == 0 && padl.picker_rows == 1 + lay::kPickerItems && padl.out_rows >= lay::kPickerMinOut);
    CHECK("no pad: no picker rows", lay::metrics(params_for({1280, 720, 2}, kHalf, false)).picker_rows == 1 + lay::kPickerItems && lay::metrics(params_for({1280, 720, 2}, kHalf, false)).detail_rows == 0 && lay::metrics(params_for({1280, 720, 2}, kHalf, false)).picker_h == 0);
    CHECK("Full with a pad: room for them", lay::metrics(params_for({1280, 720, 3}, kFull, true)).detail_rows == lay::kPickerDetail);
    lay::Params q = params_for({1280, 720, 2}, kHalf, true);
    q.s = 1.15f;
    CHECK("a scale with three rows to spare: the lines are given", lay::metrics(q).detail_rows == lay::kPickerDetail && lay::metrics(q).out_rows >= lay::kPickerMinOut);
    q.s = 1.25f;
    CHECK("a scale with two and a bit rows to spare: no lines, and the output keeps its three rows", lay::metrics(q).detail_rows == 0 && lay::metrics(q).out_rows >= lay::kPickerMinOut);

    // the parts from the bottom up never overlap and stay in the plate (a sweep of windows, heights, sizes, pad and scroll)
    int checked = 0;
    for (float w : {640.0f, 1280.0f, 1366.0f, 1920.0f, 2560.0f, 3440.0f, 3840.0f, 5120.0f})
        for (float h : {360.0f, 720.0f, 768.0f, 1080.0f, 1440.0f, 2160.0f}) {
            if (w == 640 && h > 480) continue;
            for (int size = 1; size <= 3; size++)
                for (int height = 0; height < 3; height++)
                    for (int pd = 0; pd < 2; pd++)
                        for (int scrolled = 0; scrolled < 2; scrolled++) {
                            const lay::Params p = params_for({w, h, size}, height, pd != 0);
                            const lay::Metrics m = lay::metrics(p);
                            const lay::Placed pl = lay::place(m, m.plate_h, pd != 0, scrolled != 0);
                            const lay::Rect plate = pl.plate;
                            bool ok = plate.y1 == m.plate_h && inside(pl.gold, plate) && inside(pl.bottom_row, plate) && inside(pl.input_row, plate);
                            ok &= apart(pl.gold, pl.bottom_row) && apart(pl.bottom_row, pl.input_row);
                            if (pd) ok &= inside(pl.picker, plate) && apart(pl.picker, pl.input_row) && apart(pl.picker, pl.bottom_row);
                            if (scrolled) ok &= inside(pl.scroll_row, plate) && apart(pl.scroll_row, pl.input_row) && (!pd || apart(pl.scroll_row, pl.picker));
                            // the output's rows: from out_bottom up, inside the plate (the top row at or below its top edge)
                            ok &= pl.out_rows >= 1 && pl.out_bottom - pl.out_rows * m.row >= -0.01f;
                            ok &= pl.out_bottom <= (pd ? pl.picker.y0 : pl.input_row.y0) + 0.01f;
                            ok &= m.cols >= 8 && m.out_rows >= 1 && m.margin > 0 && m.advance > 0;
                            // the picker's two lines for the whole text: given when the output keeps three rows with them, else not
                            ok &= pd ? (m.detail_rows == lay::kPickerDetail ? m.out_rows >= lay::kPickerMinOut : m.detail_rows == 0 && m.out_rows - lay::kPickerDetail < lay::kPickerMinOut) : m.detail_rows == 0;
                            ok &= m.frame.x0 >= 0 && m.frame.x1 <= w + 0.01f && near(m.frame.w() * 9, std::min(w, h * 16.0f / 9.0f) * 9, 1);
                            // the text never leaves the frame
                            ok &= m.margin + m.cols * m.advance <= m.frame.w() - m.margin + 0.01f;
                            // (a short window: Large at 360 high has few rows but never none)
                            if (!ok) {
                                std::fprintf(stderr, "layout %gx%g size %d height %d pad %d scrolled %d\n", w, h, size, height, pd, scrolled);
                                CHECK("layout sweep", false);
                            }
                            checked++;
                        }
        }
    CHECK("sweep ran", checked > 1000);
    // the slide moves the plate's bottom edge; the parts move with it
    const lay::Metrics m = lay::metrics(params_for({1280, 720, 2}, kHalf, false));
    const lay::Placed open = lay::place(m, 360, false, false), mid = lay::place(m, 180, false, false);
    CHECK("the parts travel with the edge", near(open.input_row.y0 - mid.input_row.y0, 180) && near(open.gold.y1 - mid.gold.y1, 180) && near(open.out_bottom - mid.out_bottom, 180));
    CHECK("the gold line is the plate's bottom 2 points, the hair under it", near(open.gold.h(), 2) && near(open.gold.y1, 360) && near(open.hair.y0, 360) && near(open.hair.h(), 1));
    CHECK("the 720p picture: the input row near y 314..333, the bottom row 336..358", near(open.input_row.y0, 314) && near(open.input_row.y1, 333) && near(open.bottom_row.y0, 336) && near(open.bottom_row.y1, 358));
    // the rows at the minimum size are never zero
    CHECK("a tiny window still has a row", lay::metrics(params_for({320, 180, 3}, kThird, false)).out_rows >= 1);
}

static void test_strip() {
    const lay::Metrics m = lay::metrics(params_for({1280, 720, 2}, kHalf, false));
    const lay::Strip st = lay::strip(params_for({1280, 720, 2}, kHalf, false), m);
    CHECK("the strip: from 27 % to 78 % of the width", near(st.box.x0, 345.6f) && near(st.box.x1, 998.4f));
    CHECK("from 3.5 % of the height, four rows, ends at 13.5 %", near(st.box.y0, 25.2f) && st.rows == 4 && near(st.box.y1, 25.2f + 4 * 18) && st.box.y1 <= 0.15f * 720);
    CHECK("13 points of monospace", near(st.font, 12.75f) && near(st.advance, 12.75f * 0.64f, 1e-3f));
    CHECK("columns: the strip's width less its backing", st.cols == (int)std::floor((652.8f - 8) / (12.75f * 0.64f)));
    // Large shows 3 rows
    const lay::Params pl = params_for({1280, 720, 3}, kHalf, false);
    CHECK("Menu size Large shows 3 rows", lay::strip(pl, lay::metrics(pl)).rows == 3);
    // clear of the FPS counter at the top right
    int checked = 0;
    for (float w : {1280.0f, 1920.0f, 2560.0f, 3840.0f, 5120.0f})
        for (float h : {720.0f, 1080.0f, 1440.0f})
            for (int size = 1; size <= 3; size++)
                for (int corner = 0; corner < 4; corner++)
                    for (int lanes = 0; lanes < 2; lanes++) {
                        lay::Params p = params_for({w, h, size}, kHalf, false);
                        const float gw = (lanes ? 280.0f : 208.0f) * p.s;
                        // (the counter's column at the corner: its edge at the window's safe margin)
                        const bool left = corner & 1, bottom = corner >= 2;
                        const float x0 = left ? p.safe : w - p.safe - gw, x1 = left ? p.safe + gw : w - p.safe;
                        if (!left && !bottom) p.strip_right_max = x0;
                        if (left && !bottom) p.strip_left_min = x1;
                        const lay::Metrics mm = lay::metrics(p);
                        const lay::Strip s2 = lay::strip(p, mm);
                        bool ok = s2.box.y1 <= 0.15f * h + 0.01f && s2.box.x1 >= s2.box.x0 && (s2.rows == 0 || s2.cols >= lay::Strip::kMinCols);
                        if (!left && !bottom) ok &= s2.box.x1 <= x0 + 0.01f;
                        if (left && !bottom) ok &= s2.box.x0 >= x1 - 0.01f;
                        ok &= s2.box.x0 >= mm.frame.x0 + 0.27f * mm.frame.w() - 0.01f && s2.box.x1 <= mm.frame.x0 + 0.78f * mm.frame.w() + 0.01f;
                        if (!ok) std::fprintf(stderr, "strip %gx%g size %d corner %d lanes %d\n", w, h, size, corner, lanes);
                        CHECK("the notify strip stays in its band and clear of the FPS counter", ok);
                        checked++;
                    }
    CHECK("strip sweep ran", checked == 5 * 3 * 3 * 4 * 2);
    CHECK("fit: short text as is", lay::fit("abc", 10) == "abc");
    CHECK("fit: cut with ...", lay::fit("abcdefghij", 8) == "abcde..." && lay::fit("abcdefghij", 10) == "abcdefghij");
    CHECK("fit: tiny", lay::fit("abcdef", 2) == ".." && lay::fit("abcdef", 0).empty());
    // two_lines: the chosen picker entry's whole text on up to two lines
    std::string a, b;
    lay::two_lines("abc", 10, a, b);
    CHECK("two_lines: a text that fits is the first line", a == "abc" && b.empty());
    lay::two_lines("abcdefghij", 10, a, b);
    CHECK("two_lines: exactly the width fits", a == "abcdefghij" && b.empty());
    lay::two_lines("aaaa bbbb cccc", 9, a, b);
    CHECK("two_lines: cut at the last space that fits, the rest below", a == "aaaa bbbb" && b == "cccc");
    lay::two_lines("aaaa bbbb cccc", 10, a, b);
    CHECK("two_lines: a space right after the width is the cut", a == "aaaa bbbb" && b == "cccc");
    lay::two_lines("aaaa  bbbb", 5, a, b);
    CHECK("two_lines: the spaces between the lines are dropped", a == "aaaa" && b == "bbbb");
    lay::two_lines("abcdefghijklmnop", 8, a, b);
    CHECK("two_lines: a word longer than the line is cut at the width", a == "abcdefgh" && b == "ijklmnop");
    lay::two_lines("aaaa bbbb cccc dddd eeee", 9, a, b);
    CHECK("two_lines: a second line that is still too long ends with ...", a == "aaaa bbbb" && b == "cccc d..." && (int)b.size() == 9);
    lay::two_lines("abcdefghijklmnopqrstuvwxyz", 8, a, b);
    CHECK("two_lines: a long word runs on to the second line, cut with ...", a == "abcdefgh" && b == "ijklm...");
    lay::two_lines("aaaa bbbb", 9, a, b);
    CHECK("two_lines: a text of exactly the width with a space in it is one line", a == "aaaa bbbb" && b.empty());
    lay::two_lines("aaaa bbbb cccc", 8, a, b);
    CHECK("two_lines: the first line is never longer than the width", a == "aaaa" && b == "bbbb ...");
    lay::two_lines("abc", 0, a, b);
    CHECK("two_lines: no room, nothing", a.empty() && b.empty());
    lay::two_lines(" leading", 4, a, b);
    CHECK("two_lines: a space at the start is not a cut", a == " lea" && b == "ding");
    CHECK("picker: title, six choices, two lines of the chosen one's text", lay::kPickerItems == 6 && lay::kPickerDetail == 2 && lay::kPickerRows == 9);
}

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : ".";
    test_slide();
    test_line();
    test_history(dir);
    test_wrap();
    test_output();
    test_notify();
    test_console_basics();
    test_console_scroll();
    test_console_tab();
    test_console_reply();
    test_console_pad();
    test_layout();
    test_strip();
    if (failures) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::puts("console_ui: all checks passed");
    return 0;
}
