// (longshot) The developer console's UI model: what the Quake-style drop-down is, with no drawing, no window and no game in it
// (gpu/vk/vk_console.cpp draws it and routes the keys; gpu/vk/console_draw.h turns it into draw calls; gpu/vk/console_layout.h
// says where things go). Header only, plain C++17, and the one thing it takes from the registry is gpu/vk/console_core.h (the
// command table, usage and completion), so tests/console_ui_test.cpp runs all of it with a fake clock.
//
// The pieces, each testable alone:
//   Slide      closed, opening, open, closing: the plate's position as a function of time (200 ms to any height, eased out),
//              reversible from where it is
//   LineEdit   the input line: 255 bytes of printable ASCII, a caret, sideways scrolling; ` and ~ never go in
//   History    the last 100 lines, the unsent one comes back, and the file's text in and out
//   Output     200 lines of at most 320 bytes, append only, wrapped when asked for at a width, scrolled back with a pinned view,
//              and the notify lines (the last 4, each with its own clock and a fade)
//   Console    all of them with the keys: Enter, Esc, Tab (prints the candidates), PgUp and PgDn, the pad's picker
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "console_core.h"

namespace mkwvk::console_ui {

constexpr int kSlideMs = 200;       // (the plate's way, whatever its height)
constexpr int kRingLines = 200;     // (the output's lines)
constexpr int kRingBytes = 320;     // (one line's bytes: a longer one is several lines; the registry's longest help row is about 180)
constexpr int kHistoryMax = 100;
constexpr int kNotifyLines = 4;     // (Quake's NUM_CON_TIMES)
constexpr int kFadeMs = 500;        // (a notify line's last half second)
constexpr int kLineMax = CON_MAX_LINE;
constexpr int kWrapIndent = 2;      // (a wrapped row, in cells)
constexpr int kWheelRows = 3;       // (rows a notch of the wheel moves)
constexpr int kPackedMax = 12;      // (Tab: candidates up to this many get a row each, more are packed)

// con_height, the Debug tab's Console height row: how much of the frame the open plate covers
enum Height { kThird, kHalf, kFull, kHeights };
inline int clamp_height(int v) { return std::clamp(v, 0, (int)kHeights - 1); }
inline float height_fraction(int v) { return clamp_height(v) == kThird ? 1.0f / 3.0f : clamp_height(v) == kFull ? 1.0f : 0.5f; }
/// The plate's opacity: 80 % up to Half, 90 % at Full (the text has more to be read over)
inline float plate_alpha(int v) { return clamp_height(v) == kFull ? 0.9f : 0.8f; }
/// con_notifytime, the Debug tab's Notify time row: 0 Off, 1 3 s, 2 5 s (the default), 3 8 s; in milliseconds
inline int notify_ms(int v) {
    static const int t[] = {0, 3000, 5000, 8000};
    return t[std::clamp(v, 0, 3)];
}
inline float ease_out(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    const float u = 1.0f - t;
    return 1.0f - u * u * u;
}

// ---- the slide ----

/// The plate's way down and up. t moves toward its target at a steady 1 / kSlideMs a millisecond (so the whole way, to any
/// height, takes 200 ms, and a press in mid-way turns it round from where it is); the plate's place is t eased out, which opens
/// fast and settles, and, as t runs back, closes slowly at first and then quickly. The clock is the caller's, in milliseconds.
class Slide {
public:
    enum State { kClosed, kOpening, kOpen, kClosing };
    void tick(int64_t now_ms) {
        if (last_ >= 0 && moving()) {
            const float d = (float)std::max<int64_t>(0, now_ms - last_) / (float)kSlideMs;
            t_ = want_ ? std::min(1.0f, t_ + d) : std::max(0.0f, t_ - d);
        }
        last_ = now_ms;   // (at rest too: a slide that starts after a long rest does not take that rest's time)
    }
    void set_open(bool open, int64_t now_ms) {
        tick(now_ms);
        want_ = open;
    }
    bool wants_open() const { return want_; }
    bool moving() const { return want_ ? t_ < 1.0f : t_ > 0.0f; }
    bool drawn() const { return t_ > 0.0f; }   // (nothing is drawn, and nothing costs, while it is closed and at rest)
    float t() const { return t_; }
    float p() const { return ease_out(t_); }   // (0 closed, 1 open at the height con_height says)
    State state() const { return want_ ? (t_ >= 1.0f ? kOpen : kOpening) : (t_ > 0.0f ? kClosing : kClosed); }

private:
    bool want_ = false;
    float t_ = 0;
    int64_t last_ = -1;
};

// ---- the input line ----

/// What a typed character may be: printable ASCII, and not the toggle key's own ` and ~ (SDL sends a text event after the key
/// press, and it must not land in the line)
inline bool line_char_ok(unsigned c) { return c >= 0x20 && c <= 0x7e && c != '`' && c != '~'; }

class LineEdit {
public:
    const std::string& text() const { return s_; }
    int caret() const { return caret_; }
    int size() const { return (int)s_.size(); }
    bool empty() const { return s_.empty(); }
    bool insert(unsigned c) {
        if (!line_char_ok(c) || (int)s_.size() >= kLineMax) return false;
        s_.insert(s_.begin() + caret_, (char)c);
        caret_++;
        return true;
    }
    /// The clipboard's first line, as typed
    void paste(const char* t) {
        for (; t && *t && *t != '\n' && *t != '\r'; t++) insert((unsigned char)*t);
    }
    void backspace() {
        if (caret_ > 0) s_.erase(s_.begin() + --caret_);
    }
    void del() {
        if (caret_ < (int)s_.size()) s_.erase(s_.begin() + caret_);
    }
    void left() { caret_ = std::max(0, caret_ - 1); }
    void right() { caret_ = std::min((int)s_.size(), caret_ + 1); }
    void home() { caret_ = 0; }
    void end() { caret_ = (int)s_.size(); }
    void clear() { s_.clear(), caret_ = 0; }
    /// The text set whole (only what a line may hold), the caret at its end
    void set(const std::string& t) {
        clear();
        for (char c : t) insert((unsigned char)c);
    }
    /// [from, to) replaced by t, the caret after it; what does not fit is cut
    void replace(int from, int to, const std::string& t) {
        from = std::clamp(from, 0, size()), to = std::clamp(to, from, size());
        const std::string tail = s_.substr(to);
        s_.resize(from);
        caret_ = from;
        for (char c : t) insert((unsigned char)c);
        const int keep = caret_;
        for (char c : tail)
            if (!insert((unsigned char)c)) break;
        caret_ = keep;
    }
    /// The first character of the line that is drawn, in a line of cols cells with the caret's cell (one past the end of the text
    /// at most): the line scrolls sideways when it is wider, so that the caret stays in view
    int first_col(int cols) const { return std::max(0, caret_ + 1 - std::max(cols, 1)); }

private:
    std::string s_;
    int caret_ = 0;
};

// ---- the history ----

/// Up and Down walk the last kHistoryMax lines; the line being typed comes back when Down passes the end. A line equal to the one
/// before is not stored. The file (longshot_console_history.txt) is plain text, one line each, the newest last: parse and
/// serialize are its text (the file's reading and writing: read_file, append_file)
class History {
public:
    static bool valid(const std::string& l) {
        if (l.empty() || (int)l.size() > kLineMax) return false;
        for (char c : l)
            if (!line_char_ok((unsigned char)c)) return false;
        return true;
    }
    /// A file's text as history: a line with a control character, or over 255 bytes, is left out; the last kHistoryMax kept
    static std::vector<std::string> parse(const std::string& text) {
        std::vector<std::string> out;
        size_t at = 0;
        while (at < text.size()) {
            size_t nl = text.find('\n', at);
            if (nl == std::string::npos) nl = text.size();
            std::string l = text.substr(at, nl - at);
            if (!l.empty() && l.back() == '\r') l.pop_back();
            if (valid(l) && (out.empty() || out.back() != l)) out.push_back(l);
            at = nl + 1;
        }
        if ((int)out.size() > kHistoryMax) out.erase(out.begin(), out.end() - kHistoryMax);
        return out;
    }
    static std::string serialize(const std::vector<std::string>& lines) {
        std::string t;
        for (const auto& l : lines)
            if (valid(l)) t += l + "\n";
        return t;
    }
    void load(const std::vector<std::string>& lines) {
        lines_ = lines;
        if ((int)lines_.size() > kHistoryMax) lines_.erase(lines_.begin(), lines_.end() - kHistoryMax);
        reset();
    }
    /// A line that ran: false when it is not kept (empty, or the same as the last)
    bool push(const std::string& l) {
        if (!valid(l) || (!lines_.empty() && lines_.back() == l)) return reset(), false;
        lines_.push_back(l);
        if ((int)lines_.size() > kHistoryMax) lines_.erase(lines_.begin());
        reset();
        return true;
    }
    void reset() { at_ = (int)lines_.size(), draft_.clear(); }
    bool browsing() const { return at_ < (int)lines_.size(); }
    const std::vector<std::string>& lines() const { return lines_; }
    /// Up: the line before the one shown (the unsent line is kept for Down); false with none before
    bool up(LineEdit& line) {
        if (lines_.empty() || at_ == 0) return false;
        if (at_ == (int)lines_.size()) draft_ = line.text();
        line.set(lines_[--at_]);
        return true;
    }
    bool down(LineEdit& line) {
        if (!browsing()) return false;
        if (++at_ >= (int)lines_.size()) at_ = (int)lines_.size(), line.set(draft_);
        else line.set(lines_[at_]);
        return true;
    }
    static std::vector<std::string> read_file(const char* path) {   // (a missing or unreadable file is an empty history, never an error)
        std::string text;
        if (FILE* f = path && *path ? fopen(path, "rb") : nullptr) {
            char b[4096];
            size_t n;
            while ((n = fread(b, 1, sizeof b, f)) > 0) text.append(b, n);
            fclose(f);
        }
        return parse(text);
    }
    /// The file rewritten as the last kHistoryMax lines (when the console first opens in a run); true when written
    static bool trim_file(const char* path, const std::vector<std::string>& lines) {
        FILE* f = path && *path ? fopen(path, "wb") : nullptr;
        if (!f) return false;
        const std::string t = serialize(lines);
        const bool ok = fwrite(t.data(), 1, t.size(), f) == t.size();
        return fclose(f) == 0 && ok;
    }
    static bool append_file(const char* path, const std::string& line) {
        FILE* f = path && *path && valid(line) ? fopen(path, "ab") : nullptr;
        if (!f) return false;
        const std::string t = line + "\n";
        const bool ok = fwrite(t.data(), 1, t.size(), f) == t.size();
        return fclose(f) == 0 && ok;
    }

private:
    std::vector<std::string> lines_;
    int at_ = 0;
    std::string draft_;
};

// ---- the output ----

enum class Style : uint8_t { kEcho, kInk, kDim, kWarn, kErr, kName };   // (kName: a Tab list's name, its text after split is dim)

struct OutLine {
    std::string text;
    Style style = Style::kInk;
    int split = 0;           // (kName: where the dim description starts)
    uint32_t seq = 0;
    int64_t notify_at = -1;  // (when it was printed, for the notify lines; -1: not (any more) a notify line)
};
struct Span { int start, len; };
struct NotifyLine { const OutLine* line; float alpha; };

/// A line cut into rows of at most cols cells, at a blank where it can be, else in the middle of a word; a continuation row is
/// indented kWrapIndent cells (so it has that many fewer). A blank line is one row
inline void wrap(const std::string& s, int cols, std::vector<Span>& rows) {
    rows.clear();
    cols = std::max(cols, kWrapIndent + 2);
    const int n = (int)s.size();
    int at = 0;
    bool first = true;
    for (;;) {
        const int width = first ? cols : cols - kWrapIndent;
        if (n - at <= width) {
            rows.push_back({at, n - at});
            return;
        }
        int lead = 0;
        while (at + lead < n && s[at + lead] == ' ') lead++;   // (an indented row: its leading blanks are not a place to break)
        int cut = -1;
        for (int i = at + width; i > at + lead; i--)
            if (s[i] == ' ') {
                cut = i;
                break;
            }
        if (cut < 0) {
            rows.push_back({at, width});
            at += width;
        } else {
            int end = cut;
            while (end > at && s[end - 1] == ' ') end--;
            rows.push_back({at, end - at});
            at = cut;
            while (at < n && s[at] == ' ') at++;
            if (at >= n) return;
        }
        first = false;
    }
}

class Output {
public:
    struct Row {
        const OutLine* line;
        int start, len;
        bool first;
    };
    size_t size() const { return lines_.size(); }
    const OutLine& at(size_t i) const { return lines_[i]; }
    /// Appends text (lines separated by \n; control characters are dropped, anything but printable ASCII is a ?; a line of more
    /// than kRingBytes is several). now_ms starts the line's notify clock. split: a Tab list's name ends there
    void print(const char* text, Style style, int64_t now_ms, int split = 0) {
        const char* p = text ? text : "";
        for (;;) {
            const char* nl = strchr(p, '\n');
            const size_t n = nl ? (size_t)(nl - p) : strlen(p);
            std::string l;
            for (size_t i = 0; i < n; i++) {
                const unsigned char c = (unsigned char)p[i];
                if (c == '\t') l += ' ';
                else if (c == '\r') continue;
                else if (c < 0x20 || c == 0x7f) continue;
                else l += c > 0x7e ? '?' : (char)c;
            }
            for (size_t at = 0; at < l.size() || at == 0; at += kRingBytes) {
                OutLine o;
                o.text = l.substr(at, kRingBytes);
                o.style = style;
                o.split = at == 0 ? std::min(split, (int)o.text.size()) : 0;
                if (at > 0 && style == Style::kName) o.style = Style::kDim;
                o.seq = next_seq_++;
                o.notify_at = now_ms;
                lines_.push_back(std::move(o));
                if ((int)lines_.size() > kRingLines) lines_.pop_front();
            }
            if (!nl) break;
            p = nl + 1;
        }
        if (pinned_ && !lines_.empty() && pin_seq_ < lines_.front().seq) pin_seq_ = lines_.front().seq, pin_row_ = 0;
    }
    void clear() { lines_.clear(), pinned_ = false; }

    /// All the rows at cols cells, the oldest first; line_first[i]: the index in rows of line i's first row
    void rows(int cols, std::vector<Row>& out, std::vector<int>* line_first = nullptr) const {
        out.clear();
        if (line_first) line_first->clear();
        std::vector<Span> sp;
        for (const OutLine& l : lines_) {
            if (line_first) line_first->push_back((int)out.size());
            wrap(l.text, cols, sp);
            for (size_t i = 0; i < sp.size(); i++) out.push_back({&l, sp[i].start, sp[i].len, i == 0});
        }
    }
    int total_rows(int cols) const {
        std::vector<Row> r;
        rows(cols, r);
        return (int)r.size();
    }
    /// The rows in view: nrows at most, the newest at the bottom (or, scrolled back, the pinned line's row), top to bottom
    void view(int cols, int nrows, std::vector<Row>& out) const {
        std::vector<Row> all;
        std::vector<int> first;
        rows(cols, all, &first);
        out.clear();
        if (all.empty() || nrows <= 0) return;
        // (a pinned line that left the ring leaves the view at the top: the rows above the bottom row are filled to the view's size)
        const int bottom = std::max(bottom_index(all, first), std::min(nrows - 1, (int)all.size() - 1));
        for (int i = std::max(0, bottom - nrows + 1); i <= bottom; i++) out.push_back(all[i]);
    }
    bool scrolled() const { return pinned_; }
    /// Back (rows > 0) or forward through the output by rows, in a view of view_rows rows at cols cells; the view stays on its line
    /// while output arrives; the newest line unpins it
    void scroll_by(int rows_back, int cols, int view_rows) {
        std::vector<Row> all;
        std::vector<int> first;
        rows(cols, all, &first);
        if (all.empty()) return;
        const int last = (int)all.size() - 1, lo = std::min(std::max(view_rows, 1) - 1, last);
        const int at = std::clamp(bottom_index(all, first) - rows_back, lo, last);
        if (at >= last) return scroll_newest();
        pin_at(all, at);
    }
    void scroll_oldest(int cols, int view_rows) { scroll_by(1 << 20, cols, view_rows); }
    void scroll_newest() { pinned_ = false; }
    /// The notify lines: of the last max_rows lines, those whose clock runs (printed since the console last opened or closed) for
    /// less than life_ms; alpha 1, and falling to 0 over the last kFadeMs. Oldest first
    void notify(int64_t now_ms, int life_ms, int max_rows, std::vector<NotifyLine>& out) const {
        out.clear();
        if (life_ms <= 0) return;
        const int n = (int)lines_.size(), from = std::max(0, n - std::min(max_rows, kNotifyLines));
        for (int i = from; i < n; i++) {
            const OutLine& l = lines_[i];
            const int64_t age = now_ms - l.notify_at;
            if (l.notify_at < 0 || age >= life_ms) continue;
            const float left = (float)(life_ms - age);
            out.push_back({&l, left < kFadeMs ? left / (float)kFadeMs : 1.0f});
        }
    }
    /// (opening or closing the console: what was just read does not come back as a notify line)
    void clear_notify() {
        for (OutLine& l : lines_) l.notify_at = -1;
    }
    bool notify_alive(int64_t now_ms, int life_ms) const {
        for (const OutLine& l : lines_)
            if (l.notify_at >= 0 && now_ms - l.notify_at < life_ms) return true;
        return false;
    }

private:
    int bottom_index(const std::vector<Row>& all, const std::vector<int>& first) const {
        const int last = (int)all.size() - 1;
        if (!pinned_) return last;
        for (size_t i = 0; i < lines_.size(); i++)
            if (lines_[i].seq == pin_seq_) {
                const int next = i + 1 < lines_.size() ? first[i + 1] : last + 1;
                return std::min(first[i] + pin_row_, next - 1);
            }
        return last;
    }
    void pin_at(const std::vector<Row>& all, int index) {
        const Row& r = all[index];
        int back = 0;
        while (index - back - 1 >= 0 && all[index - back - 1].line == r.line) back++;
        pinned_ = true, pin_seq_ = r.line->seq, pin_row_ = back;
    }
    std::deque<OutLine> lines_;
    uint32_t next_seq_ = 1;
    bool pinned_ = false;
    uint32_t pin_seq_ = 0;
    int pin_row_ = 0;   // (the pinned line's row at the view's bottom)
};

/// The colour class of a reply by its status: replies are ink, pending dim, refused and unavailable amber, usage and failed red
inline Style style_of(ConStatus s) {
    switch (s) {
    case CS_OK: return Style::kInk;
    case CS_PENDING: case CS_CANCELLED: return Style::kDim;
    case CS_REFUSED: case CS_UNAVAILABLE: case CS_TIMEOUT: return Style::kWarn;
    default: return Style::kErr;
    }
}

// ---- the controller's picker ----

/// With a pad there is no typing: Recent (the history, newest first) and Suggested (the commands, then what the line so far can
/// take next) are lists to choose from. A runs the chosen line, X copies it into the input line and edits it there (the D-pad
/// moves the caret and cycles the character, the shoulders add and remove one), Y clears the line, B closes
struct Picker {
    enum Tab { kRecent, kSuggested };
    struct Item {
        std::string label, line, desc;
    };
    int tab = kRecent;
    int sel[2] = {0, 0};
    bool editing = false;   // (X: the D-pad edits the input line)
    std::vector<Item> items[2];
    void move(int d) {
        const int n = (int)items[tab].size();
        sel[tab] = n ? std::clamp(sel[tab] + d, 0, n - 1) : 0;
    }
    void switch_tab(int to) { tab = std::clamp(to, 0, 1); }
    const Item* current() const { return sel[tab] < (int)items[tab].size() ? &items[tab][sel[tab]] : nullptr; }
};

enum class Key : uint8_t { kUp, kDown, kLeft, kRight, kHome, kEnd, kBackspace, kDelete, kEnter, kEscape, kTab, kPageUp, kPageDown };
struct Mods {
    bool shift = false, ctrl = false;
};
enum class PadKey : uint8_t { kUp, kDown, kLeft, kRight, kA, kB, kX, kY, kLB, kRB };

/// What a key or button asks of whoever owns the console
struct Result {
    bool submit = false;   // a line to run (the registry's door): line
    std::string line;
    bool closed = false;   // the key closed the console
};

constexpr const char* kFirstLine = "Longshot console: help lists the commands, Tab completes, the ` key closes. Debug tools is on.";
constexpr const char* kLocalCommand = "clear";   // (the one command the console has of its own: it empties the output)
constexpr const char* kLocalSummary = "empty the output (Ctrl+L)";

class Console {
public:
    Slide slide;
    LineEdit line;
    History history;
    Output out;
    Picker picker;
    int height = kHalf;
    int notify_setting = 2;
    bool pad_mode = false;      // (a controller was the last input: the picker, and at least Half high)
    unsigned room = 0;          // (CON_ROOM_*: the tags of a Tab list)
    const ConCommand* table = nullptr;
    int table_n = 0;
    ConData data = {nullptr, nullptr};   // (the names of maps, items, flags and slots: completion's data source)

    Console() { table = con_commands(&table_n); }

    /// The height now: the pad's picker needs the rows of Half at least
    int effective_height() const { return pad_mode ? std::max(height, (int)kHalf) : clamp_height(height); }
    int notify_life() const { return notify_ms(notify_setting); }

    // ---- opening ----
    bool is_open() const { return slide.wants_open(); }
    /// Opens or closes (a press): the notify clocks are cleared, the first time it opens it says what it is
    bool toggle(int64_t now_ms) { return set_open(!slide.wants_open(), now_ms); }
    bool set_open(bool open, int64_t now_ms) {
        if (open == slide.wants_open()) return open;
        slide.set_open(open, now_ms);
        out.clear_notify();
        tab_ = Tab{};
        if (open) {
            history.reset();
            if (!said_hello_) said_hello_ = true, print(kFirstLine, Style::kDim, now_ms), out.clear_notify();
            rebuild_picker();
        } else {
            line.clear();   // (closing clears the unsent line, as Quake does)
            picker.editing = false;
        }
        return open;
    }
    void tick(int64_t now_ms) { slide.tick(now_ms); }

    // ---- the view's size, set by the drawing (rows and cells of the output as last laid out) ----
    void set_view(int cols, int rows) { cols_ = std::max(cols, 8), rows_ = std::max(rows, 1); }
    int view_cols() const { return cols_; }
    int view_rows() const { return rows_; }

    // ---- output ----
    void print(const char* text, Style style, int64_t now_ms, int split = 0) { out.print(text, style, now_ms, split); }
    /// A command's answer: the lines of text in the status' colour; a refusal, failure or timeout starts with its word (as the
    /// log's line does). "pending" stays as it is printed: the result comes as a new line
    void reply(ConStatus status, const char* text, int64_t now_ms) {
        if (!text || !*text) return;
        const char* word = status == CS_REFUSED || status == CS_UNAVAILABLE || status == CS_FAILED || status == CS_TIMEOUT ||
                                   status == CS_CANCELLED || status == CS_USAGE
                               ? con_status_name(status)
                               : nullptr;
        const size_t head = strcspn(text, "\n");
        std::string first = word ? std::string(word) + ": " + std::string(text, head) : std::string(text, head);
        print(first.c_str(), style_of(status), now_ms);
        if (text[head]) print(text + head + 1, style_of(status), now_ms);
    }
    /// A line another door ran (the live file's, the bridge's): shown as it is logged
    void other_door(const char* text, int64_t now_ms) { print(text, Style::kInk, now_ms); }

    // ---- the keyboard ----
    /// A typed character (a text event): into the line. Typing brings the view back to the newest line
    void type(unsigned c) {
        if (line.insert(c)) typed();
    }
    void paste(const char* t) {
        line.paste(t);
        typed();
    }
    Result key(Key k, Mods m, int64_t now_ms) {
        Result r;
        switch (k) {
        case Key::kEnter: return submit(now_ms);
        case Key::kEscape:
            if (!line.empty()) line.clear(), typed();
            else set_open(false, now_ms), r.closed = true;
            break;
        case Key::kTab: tab(m.shift, now_ms); break;
        case Key::kUp: if (history.up(line)) tab_ = Tab{}; break;
        case Key::kDown: if (history.down(line)) tab_ = Tab{}; break;
        case Key::kLeft: line.left(), tab_ = Tab{}; break;
        case Key::kRight: line.right(), tab_ = Tab{}; break;
        case Key::kHome:
            if (m.ctrl) out.scroll_oldest(cols_, rows_);
            else line.home(), tab_ = Tab{};
            break;
        case Key::kEnd:
            if (m.ctrl) out.scroll_newest();
            else line.end(), tab_ = Tab{};
            break;
        case Key::kBackspace: line.backspace(), typed(); break;
        case Key::kDelete: line.del(), typed(); break;
        case Key::kPageUp: out.scroll_by(std::max(1, rows_ / 2), cols_, rows_); break;
        case Key::kPageDown: out.scroll_by(-std::max(1, rows_ / 2), cols_, rows_); break;
        }
        return r;
    }
    /// Ctrl+L
    void clear_output() { out.clear(); }
    /// The wheel: notches > 0 away from the player, back through the output
    void wheel(int notches) { out.scroll_by(notches * kWheelRows, cols_, rows_); }

    /// Enter: the line is echoed, kept in the history and handed to the owner to run (clear is the console's own)
    Result submit(int64_t now_ms) {
        Result r;
        std::string l = line.text();
        while (!l.empty() && l.back() == ' ') l.pop_back();
        size_t from = 0;
        while (from < l.size() && l[from] == ' ') from++;
        l = l.substr(from);
        line.clear();
        tab_ = Tab{};
        out.scroll_newest();
        history.reset();
        if (l.empty()) return r;
        history.push(l);
        rebuild_picker();
        if (con_name_eq(l.c_str(), kLocalCommand) || con_name_eq(l.c_str(), "!clear")) {
            out.clear();
            return r;
        }
        print(("]" + l).c_str(), Style::kEcho, now_ms);
        r.submit = true, r.line = l;
        return r;
    }

    // ---- Tab ----
    /// Completes the word under the caret (QuakeSpasm's way): one candidate goes into the line with a space; several are printed
    /// (the usage first, then the candidates, with the commands' summaries) and their longest common prefix goes into the line;
    /// a further Tab with nothing typed between cycles the candidates in the line (Shift+Tab backwards) and prints nothing;
    /// with nothing to complete the usage of the command is printed
    void tab(bool shift, int64_t now_ms) {
        if (tab_.active) return cycle(shift);
        ConCompletion c;
        con_complete(table, table_n, line.text().c_str(), (size_t)line.caret(), &data, &c);
        Cands cs = cands_of(c);
        if (cs.names.empty()) {
            print_usage(now_ms);
            return;
        }
        const int from = (int)c.start, to = line.caret();
        if (cs.names.size() == 1 && !cs.more) {
            line.replace(from, to, cs.names[0] + " ");
            return;
        }
        print_usage(now_ms);
        print_candidates(cs, from == 0 || only_blank(line.text().substr(0, from)), now_ms);
        if (cs.common.size() > (size_t)(to - from)) line.replace(from, to, cs.common);
        tab_ = Tab{true, cs.names, -1, from, (int)cs.common.size() > to - from ? (int)cs.common.size() : to - from};
    }
    /// A key other than Tab ends a cycle (the owner calls it for every edit it makes itself)
    void end_cycle() { tab_ = Tab{}; }
    bool cycling() const { return tab_.active; }

    // ---- the pad ----
    /// What a controller button asks: Up and Down choose (or, editing, cycle the character), Left and Right the list or the caret,
    /// A runs, X edits the chosen line, Y clears, B closes (or ends the edit)
    Result pad(PadKey k, int64_t now_ms) {
        Result r;
        if (picker.editing) {
            switch (k) {
            case PadKey::kUp: case PadKey::kDown: pad_cycle_char(k == PadKey::kUp); break;
            case PadKey::kLeft: line.left(); break;
            case PadKey::kRight: line.right(); break;
            case PadKey::kLB: line.backspace(), typed(); break;
            case PadKey::kRB: line.insert('a'), line.left(); break;
            case PadKey::kA: return submit_pad(now_ms);
            case PadKey::kY: line.clear(); break;
            case PadKey::kB: case PadKey::kX: picker.editing = false; break;
            }
            return r;
        }
        switch (k) {
        case PadKey::kUp: picker.move(-1); break;
        case PadKey::kDown: picker.move(1); break;
        case PadKey::kLB: picker.switch_tab(Picker::kRecent); break;
        case PadKey::kRB: picker.switch_tab(Picker::kSuggested); break;
        case PadKey::kLeft: out.scroll_by(std::max(1, rows_ / 2), cols_, rows_); break;
        case PadKey::kRight: out.scroll_by(-std::max(1, rows_ / 2), cols_, rows_); break;
        case PadKey::kA:
            if (const Picker::Item* it = picker.current()) line.set(it->line);
            return submit_pad(now_ms);
        case PadKey::kX:
            if (const Picker::Item* it = picker.current()) line.set(it->line);
            picker.editing = true;
            break;
        case PadKey::kY: line.clear(); break;
        case PadKey::kB: set_open(false, now_ms), r.closed = true; break;
        }
        return r;
    }
    /// The picker's lists: Recent from the history (newest first), Suggested from the table (the commands, then what the line so
    /// far can take next). Rebuilt when the console opens and a line runs
    void rebuild_picker() {
        picker.items[Picker::kRecent].clear(), picker.items[Picker::kSuggested].clear();
        const auto& h = history.lines();
        for (int i = (int)h.size() - 1; i >= 0 && (int)picker.items[Picker::kRecent].size() < 50; i--)
            picker.items[Picker::kRecent].push_back({h[i], h[i], ""});
        auto& sug = picker.items[Picker::kSuggested];
        ConCompletion c;
        con_complete(table, table_n, line.text().c_str(), (size_t)line.caret(), &data, &c);
        const bool first = c.start == 0 || only_blank(line.text().substr(0, c.start));
        if (!first)
            for (int i = 0; i < c.n; i++) sug.push_back({c.cand[i], line.text().substr(0, c.start) + c.cand[i], ""});
        for (int i = 0; i < table_n; i++) {
            const ConCommand& r = table[i];
            if (r.hidden) continue;
            bool seen = false;
            for (const Picker::Item& it : sug) seen |= it.label == r.name;
            if (!seen) sug.push_back({r.name, r.name, r.summary});
        }
        picker.sel[0] = std::min(picker.sel[0], std::max(0, (int)picker.items[0].size() - 1));
        picker.sel[1] = std::min(picker.sel[1], std::max(0, (int)sug.size() - 1));
    }

private:
    struct Tab {
        bool active = false;
        std::vector<std::string> names;
        int idx = -1, start = 0, len = 0;   // (the cycle's word: where it starts and how long it is now)
    };
    struct Cands {
        std::vector<std::string> names;
        int more = 0;
        std::string common;
    };
    Tab tab_;
    int cols_ = 80, rows_ = 16;
    bool said_hello_ = false;

    void typed() {
        tab_ = Tab{};
        out.scroll_newest();
    }
    static bool only_blank(const std::string& s) {
        for (char c : s)
            if (c != ' ' && c != '!') return false;
        return true;
    }
    Result submit_pad(int64_t now_ms) {
        picker.editing = false;
        return submit(now_ms);
    }
    void pad_cycle_char(bool up) {
        static const char chars[] = " abcdefghijklmnopqrstuvwxyz0123456789_-.:+#\"ABCDEFGHIJKLMNOPQRSTUVWXYZ";
        const int n = (int)sizeof chars - 1, caret = line.caret();
        const char c = caret < line.size() ? line.text()[caret] : 0;
        const char* at = c ? strchr(chars, c) : nullptr;
        const int next = at ? ((int)(at - chars) + (up ? 1 : n - 1)) % n : (up ? 0 : n - 1);
        if (caret < line.size()) {
            std::string t = line.text();
            t[caret] = chars[next];
            const int keep = caret;
            line.set(t);
            while (line.caret() > keep) line.left();
        } else {
            line.insert((unsigned char)chars[next]);
            line.left();
        }
    }
    /// The candidates of con_complete, and the console's own command among the names when the first word is being completed
    Cands cands_of(const ConCompletion& c) const {
        Cands cs;
        for (int i = 0; i < c.n; i++) cs.names.push_back(c.cand[i]);
        cs.more = c.more;
        const int from = (int)c.start;
        const std::string word = line.text().substr(from, std::max(0, line.caret() - from));
        if ((from == 0 || only_blank(line.text().substr(0, from))) && con_name_prefix(word.c_str(), kLocalCommand) &&
            std::find(cs.names.begin(), cs.names.end(), kLocalCommand) == cs.names.end()) {
            cs.names.push_back(kLocalCommand);
            std::stable_sort(cs.names.begin(), cs.names.end(), [](const std::string& a, const std::string& b) {
                for (size_t i = 0; i < a.size() && i < b.size(); i++)
                    if (con_lower((unsigned char)a[i]) != con_lower((unsigned char)b[i])) return con_lower((unsigned char)a[i]) < con_lower((unsigned char)b[i]);
                return a.size() < b.size();
            });
        }
        if (!cs.names.empty()) {   // (the common prefix of every match, those past the cap too: con_complete's; the console's own name folded in)
            cs.common = c.matches ? std::string(c.common) : cs.names[0];
            for (const std::string& n : cs.names) {
                size_t m = 0;
                while (m < cs.common.size() && m < n.size() && con_norm((unsigned char)cs.common[m]) == con_norm((unsigned char)n[m])) m++;
                cs.common.resize(m);
            }
        }
        return cs;
    }
    void cycle(bool shift) {
        const int n = (int)tab_.names.size();
        if (!n) return;
        tab_.idx = tab_.idx < 0 ? (shift ? n - 1 : 0) : shift ? (tab_.idx + n - 1) % n : (tab_.idx + 1) % n;
        line.replace(tab_.start, tab_.start + tab_.len, tab_.names[tab_.idx]);
        tab_.len = (int)tab_.names[tab_.idx].size();
    }
    /// The row of the table the line is (the form that fits it, else the one that got furthest): -1 none
    int hint_row() const {
        ConLine l;
        ConParsed p;
        char why[400];
        if (con_tokenize(line.text().c_str(), &l) != CT_OK) return -1;
        int best = -1, best_fit = -1;
        for (int i = 0; i < table_n; i++) {
            if (!con_row_named(&table[i], l.name)) continue;
            const int at = con_check(&table[i], &l, &p, why, sizeof why);
            if (at < 0) return i;
            if (con_fit(at, why) > best_fit) best = i, best_fit = con_fit(at, why);
        }
        return best;
    }
    std::string tag_of(const ConCommand& r) const {
        if (r.cls != CON_WORLD) return "";
        return (room & CON_ROOM_IN) ? "[world: off in a room]" : "[world]";
    }
    void print_usage(int64_t now_ms) {
        const int i = hint_row();
        if (i < 0) return;
        char u[160];
        con_usage(&table[i], u, sizeof u);
        std::string t = u;
        t += std::string("    ") + table[i].summary;
        const std::string tag = tag_of(table[i]);
        if (!tag.empty()) t += "    " + tag;
        print(t.c_str(), Style::kDim, now_ms);
    }
    const char* summary_of(const std::string& name) const {
        for (int i = 0; i < table_n; i++)
            if (!table[i].hidden && con_row_named(&table[i], name.c_str())) return table[i].summary;
        return name == kLocalCommand ? kLocalSummary : nullptr;
    }
    void print_candidates(const Cands& cs, bool command_names, int64_t now_ms) {
        size_t w = 0;
        for (const std::string& n : cs.names) w = std::max(w, n.size());
        const int count = (int)cs.names.size();
        if (count <= kPackedMax) {
            for (const std::string& n : cs.names) {
                const char* d = command_names ? summary_of(n) : nullptr;
                std::string t = "   " + n;
                const int split = (int)t.size();
                if (d) t += std::string(w - n.size() + 2, ' ') + d;
                print(t.c_str(), Style::kName, now_ms, d ? split : (int)t.size());
            }
        } else {
            const int per = std::max(1, (cols_ - 3) / (int)(w + 2));
            for (int i = 0; i < count; i += per) {
                std::string t = "   ";
                for (int j = i; j < std::min(count, i + per); j++) t += cs.names[j] + std::string(w + 2 - cs.names[j].size(), ' ');
                while (!t.empty() && t.back() == ' ') t.pop_back();
                print(t.c_str(), Style::kName, now_ms, (int)t.size());
            }
        }
        if (cs.more) {
            char m[96];
            snprintf(m, sizeof m, "... %d more: type more letters", cs.more);
            print(m, Style::kDim, now_ms);
        }
    }
};

} // namespace mkwvk::console_ui
