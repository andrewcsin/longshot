// (longshot) The Debug tools' Progress page: its keys and navigation, apart from the drawing (vk_menu.cpp draw_progress) and from the
// editor that makes the lists (progress_editor.h): a selection in the list shown, the lists opened from the top as a path, Enter on
// a row, Left and Right on an adjust row, Set all and Clear all asked twice, and what the last change said. Plain C++ over
// progress_types.h's Source, so tests/test_progress_page.py runs it on a fake.
#pragma once

#include <algorithm>
#include <string>
#include <vector>

#include "progress_types.h"

namespace mkwvk::progress {

/// The keys of one menu tick, as the page takes them (vk_menu.cpp builds it from the menu's own presses)
struct PageKeys {
    bool up = false, down = false, left = false, right = false, confirm = false, back = false;
    bool page_up = false, page_down = false, home = false, end = false;
    bool tab_left = false, tab_right = false;   // (Q and E, LB and RB: Clear all and Set all)
};

class Page {
public:
    enum class Next { Stay, Leave };

    /// The page opened: the top list, its first row
    void open() {
        path_.clear();
        sel_.assign(1, 0);
        top_.assign(1, 0);
        armed_ = 0;
        note_.clear();
        bad_ = false;
    }

    /// One tick's keys on the list shown; `visible` is how many rows fit. Back from the top leaves the page; before the editor
    /// has read the game's files (or when it could not) Back is the only key.
    Next press(Source& src, const PageKeys& k, int visible) {
        visible = std::max(visible, 1);
        if (src.state() != State::Ready) {
            armed_ = 0;
            return k.back ? Next::Leave : Next::Stay;
        }
        if (k.back) {
            armed_ = 0;
            if (path_.empty()) return Next::Leave;
            path_.pop_back();
            sel_.pop_back();
            top_.pop_back();
            note_.clear();
            bad_ = false;
            return Next::Stay;
        }
        const std::vector<Row> rows = src.rows(path_, nullptr);
        const int n = (int)rows.size();
        if (k.tab_left || k.tab_right) {
            set_all(src, rows, k.tab_right ? 1 : 2);
            return Next::Stay;
        }
        if (k.up || k.down || k.left || k.right || k.confirm || k.page_up || k.page_down || k.home || k.end) armed_ = 0;
        int& sel = sel_.back();
        sel = std::clamp(sel, 0, std::max(n - 1, 0));
        if (n == 0) return Next::Stay;
        if (k.up) sel = (sel + n - 1) % n;
        if (k.down) sel = (sel + 1) % n;
        if (k.page_up) sel = std::max(sel - visible, 0);
        if (k.page_down) sel = std::min(sel + visible, n - 1);
        if (k.home) sel = 0;
        if (k.end) sel = n - 1;
        if (k.confirm) confirm(src, rows);
        else if ((k.left || k.right) && rows[(size_t)sel].kind == RowKind::Adjust && rows[(size_t)sel].enabled)
            change(src, path_, sel, k.right ? Edit::More : Edit::Less);
        show(n, visible);
        return Next::Stay;
    }

    /// A click on row `row` of the list shown: it is chosen, and done as Enter does when `activate`
    void click(Source& src, int row, bool activate) {
        if (src.state() != State::Ready) return;
        const std::vector<Row> rows = src.rows(path_, nullptr);
        if (row < 0 || row >= (int)rows.size()) return;
        armed_ = 0;
        sel_.back() = row;
        if (activate) confirm(src, rows);
    }

    /// The wheel: the list scrolls by `rows` (positive: down), the selection stays where it is
    void scroll(int rows, int count, int visible) { top_.back() = std::clamp(top_.back() + rows, 0, std::max(count - visible, 0)); }

    /// The drawing's say after the list changed under it: the selection and the first row shown kept inside `count` rows
    void show(int count, int visible) {
        visible = std::max(visible, 1);
        int& sel = sel_.back();
        int& top = top_.back();
        sel = std::clamp(sel, 0, std::max(count - 1, 0));
        if (sel < top) top = sel;
        if (sel >= top + visible) top = sel - visible + 1;
        top = std::clamp(top, 0, std::max(count - visible, 0));
    }

    const Path& path() const { return path_; }
    int selected() const { return sel_.back(); }
    int top() const { return top_.back(); }
    /// 0 nothing waits, 1 Set all was asked once, 2 Clear all was: the same key again does it
    int armed() const { return armed_; }
    /// what the last change said, and whether it was a refusal
    const std::string& note() const { return note_; }
    bool note_bad() const { return bad_; }

private:
    Path path_;
    std::vector<int> sel_{0}, top_{0};   // (the selection and the first row shown, one for each list from the top)
    int armed_ = 0;
    std::string note_;
    bool bad_ = false;

    void change(Source& src, const Path& at, int row, Edit what) {
        if (src.busy()) {
            note_ = "The game is still taking the last change.";
            bad_ = true;
            return;
        }
        const Result r = src.edit(at, row, what);
        note_ = r.message;
        bad_ = !r.ok;
    }

    void confirm(Source& src, const std::vector<Row>& rows) {
        const int sel = sel_.back();
        const Row& r = rows[(size_t)sel];
        if (!r.enabled) return;
        switch (r.kind) {
        case RowKind::Folder:
            path_.push_back(sel);
            sel_.push_back(0);
            top_.push_back(0);
            note_.clear();
            bad_ = false;
            break;
        case RowKind::Toggle: change(src, path_, sel, Edit::Toggle); break;
        case RowKind::Adjust: change(src, path_, sel, Edit::More); break;
        case RowKind::Action: change(src, path_, sel, Edit::Do); break;
        }
    }

    // Set all (which 1) or Clear all (2) on the selected category, or on the category whose list this is. The first press arms
    // it and the same key again does it (a mass change is not one press); the other key arms the other.
    void set_all(Source& src, const std::vector<Row>& rows, int which) {
        Path at;
        int row = -1;
        const int sel = sel_.back();
        if (sel >= 0 && sel < (int)rows.size() && rows[(size_t)sel].can_set_all) {
            at = path_, row = sel;
        } else if (!path_.empty()) {
            const Path parent(path_.begin(), path_.end() - 1);
            const std::vector<Row> up = src.rows(parent, nullptr);
            if (path_.back() < (int)up.size() && up[(size_t)path_.back()].can_set_all) at = parent, row = path_.back();
        }
        if (row < 0) {
            armed_ = 0;
            return;
        }
        if (armed_ != which) {
            armed_ = which;
            note_.clear();
            bad_ = false;
            return;
        }
        armed_ = 0;
        change(src, at, row, which == 1 ? Edit::SetAll : Edit::ClearAll);
    }
};

}   // namespace mkwvk::progress
