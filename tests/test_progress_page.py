"""The Debug tools' Progress page's keys and navigation (gpu/vk/progress_page.h), on a fake editor (progress_types.h's Source):
the list's selection (wrap, pages, the ends), opening a folder and coming back to the row it was opened from, Enter on a toggle,
an action and an adjust row, Left and Right on an adjust row, Set all and Clear all asked twice (the first press arms, any other
key disarms), what a refused change shows, a change not sent while the last is still being applied, nothing but Back before the
editor is ready, and Back from the top leaving the page. No game, no GPU.

    python -I -B tests/test_progress_page.py [--cxx c++]
"""
import argparse
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "progress_page.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
using namespace mkwvk::progress;

// the fake editor: a top list of three rows (Areas: a folder of two categories; Hearts: adjust; Go: an action), the first
// folder's categories (a set-all one with four toggles, a plain one), and a log of every edit asked
struct Fake : Source {
    State st = State::Ready;
    bool is_busy = false, refuse = false;
    std::vector<std::string> log;
    State state() const override { return st; }
    std::string status() const override { return st == State::Failed ? "no files" : "reading"; }
    bool refresh(const Path&) override { return false; }
    std::vector<Row> rows(const Path& at, std::string* title) override {
        std::vector<Row> r;
        if (title) *title = "T" + std::to_string(at.size());
        auto row = [](const char* name, RowKind k) { Row x; x.name = name; x.kind = k; return x; };
        if (at.empty()) {
            r = {row("Areas", RowKind::Folder), row("Hearts", RowKind::Adjust), row("Go", RowKind::Action)};
            r[2].enabled = true;
        } else if (at == Path{0}) {
            r = {row("Chests", RowKind::Folder), row("Plain", RowKind::Folder), row("Locked", RowKind::Folder)};
            r[0].can_set_all = true, r[0].have = 1, r[0].of = 4;
            r[2].enabled = false;
        } else if (at == Path{0, 0}) {
            for (int i = 0; i < 4; i++) r.push_back(row(("c" + std::to_string(i)).c_str(), RowKind::Toggle));
        } else if (at == Path{0, 1}) {
            for (int i = 0; i < 30; i++) r.push_back(row(("p" + std::to_string(i)).c_str(), RowKind::Toggle));
        }
        return r;
    }
    std::string help(const Path&, int) override { return ""; }
    Result edit(const Path& at, int row, Edit what) override {
        std::string p;
        for (int i : at) p += std::to_string(i) + ".";
        static const char* names[] = {"Toggle", "SetAll", "ClearAll", "More", "Less", "Do"};
        log.push_back(p + std::to_string(row) + ":" + names[(int)what]);
        Result res;
        res.ok = !refuse;
        res.message = refuse ? "refused" : "done";
        return res;
    }
    bool busy() override { return is_busy; }
};

static PageKeys key(const char* k) {
    PageKeys p;
    const std::string s = k;
    p.up = s == "up", p.down = s == "down", p.left = s == "left", p.right = s == "right", p.confirm = s == "enter",
    p.back = s == "back", p.page_up = s == "pgup", p.page_down = s == "pgdn", p.home = s == "home", p.end = s == "end",
    p.tab_left = s == "tabl", p.tab_right = s == "tabr";
    return p;
}

int main() {
    Fake f;
    Page page;
    page.open();
    CHECK(page.path().empty() && page.selected() == 0 && page.armed() == 0);

    // the selection wraps and the page keys move by the rows that fit
    CHECK(page.press(f, key("up"), 8) == Page::Next::Stay && page.selected() == 2);
    CHECK(page.press(f, key("down"), 8) == Page::Next::Stay && page.selected() == 0);
    CHECK(page.press(f, key("end"), 8) == Page::Next::Stay && page.selected() == 2);
    CHECK(page.press(f, key("home"), 8) == Page::Next::Stay && page.selected() == 0);
    CHECK(page.press(f, key("pgdn"), 8) == Page::Next::Stay && page.selected() == 2);   // (a short list: the last row)
    CHECK(page.press(f, key("pgup"), 8) == Page::Next::Stay && page.selected() == 0);

    // an adjust row: Left and Right (and Enter as More); a folder ignores them; an action is done by Enter
    page.press(f, key("down"), 8);
    CHECK(page.selected() == 1);
    page.press(f, key("right"), 8);
    page.press(f, key("left"), 8);
    page.press(f, key("enter"), 8);
    CHECK((f.log == std::vector<std::string>{"1:More", "1:Less", "1:More"}));
    f.log.clear();
    page.press(f, key("down"), 8);
    page.press(f, key("enter"), 8);
    CHECK((f.log == std::vector<std::string>{"2:Do"}));
    f.log.clear();
    page.press(f, key("home"), 8);
    page.press(f, key("right"), 8);
    page.press(f, key("left"), 8);
    CHECK(f.log.empty() && page.path().empty());   // (Left and Right on a folder do nothing)

    // a folder opens; Back returns to the row it was opened from
    page.press(f, key("enter"), 8);
    CHECK(page.path() == Path{0} && page.selected() == 0);
    page.press(f, key("down"), 8);
    page.press(f, key("enter"), 8);
    CHECK(page.path() == (Path{0, 1}) && page.selected() == 0);
    page.press(f, key("end"), 8);
    CHECK(page.selected() == 29);
    page.press(f, key("pgup"), 8);
    CHECK(page.selected() == 21);
    CHECK(page.top() <= 21 && page.top() + 8 > 21);   // (the row stays in view)
    CHECK(page.press(f, key("back"), 8) == Page::Next::Stay);
    CHECK(page.path() == Path{0} && page.selected() == 1);

    // a greyed row does not open
    page.press(f, key("down"), 8);
    CHECK(page.selected() == 2);
    page.press(f, key("enter"), 8);
    CHECK(page.path() == Path{0} && f.log.empty());
    page.press(f, key("home"), 8);

    // toggles
    page.press(f, key("enter"), 8);
    CHECK(page.path() == (Path{0, 0}));
    page.press(f, key("down"), 8);
    page.press(f, key("enter"), 8);
    CHECK((f.log == std::vector<std::string>{"0.0.1:Toggle"}) && page.note() == "done" && !page.note_bad());

    // Set all and Clear all: the first press arms, the second does it; another key disarms. The list's own row has can_set_all
    f.log.clear();
    page.press(f, key("tabr"), 8);
    CHECK(page.armed() == 1 && f.log.empty());
    page.press(f, key("down"), 8);
    CHECK(page.armed() == 0);
    page.press(f, key("tabr"), 8);
    page.press(f, key("tabl"), 8);   // (the other one: arms that instead)
    CHECK(page.armed() == 2 && f.log.empty());
    page.press(f, key("tabl"), 8);
    CHECK((f.log == std::vector<std::string>{"0.0:ClearAll"}) && page.armed() == 0);
    f.log.clear();
    page.press(f, key("tabr"), 8);
    page.press(f, key("tabr"), 8);
    CHECK((f.log == std::vector<std::string>{"0.0:SetAll"}));

    // on a category row of its parent's list the selected row is the target; a list whose row has no can_set_all ignores the keys
    f.log.clear();
    page.press(f, key("back"), 8);
    CHECK(page.path() == Path{0} && page.selected() == 0);
    page.press(f, key("tabl"), 8);
    page.press(f, key("tabl"), 8);
    CHECK((f.log == std::vector<std::string>{"0.0:ClearAll"}));
    f.log.clear();
    page.press(f, key("down"), 8);   // Plain: no set-all
    page.press(f, key("tabr"), 8);
    CHECK(page.armed() == 0 && f.log.empty());

    // a refusal is shown as one
    f.refuse = true;
    page.press(f, key("home"), 8);
    page.press(f, key("enter"), 8);
    page.press(f, key("enter"), 8);
    CHECK(page.note() == "refused" && page.note_bad());
    f.refuse = false;
    page.press(f, key("back"), 8);
    page.press(f, key("back"), 8);
    CHECK(page.path().empty());

    // a change is not sent while the last is still being applied
    f.log.clear();
    f.is_busy = true;
    page.press(f, key("down"), 8);
    page.press(f, key("right"), 8);
    CHECK(f.log.empty() && page.note_bad() && !page.note().empty());
    f.is_busy = false;
    page.press(f, key("right"), 8);
    CHECK((f.log == std::vector<std::string>{"1:More"}));

    // before the editor is ready only Back works
    f.log.clear();
    f.st = State::Reading;
    page.press(f, key("enter"), 8);
    page.press(f, key("down"), 8);
    CHECK(f.log.empty() && page.path().empty());
    CHECK(page.press(f, key("back"), 8) == Page::Next::Leave);
    f.st = State::Ready;

    // Back from the top leaves
    CHECK(page.press(f, key("back"), 8) == Page::Next::Leave);

    // a click on a row selects it, and activates it when asked
    page.open();
    page.click(f, 1, false);
    CHECK(page.selected() == 1 && f.log.empty());
    page.click(f, 0, true);
    CHECK(page.path() == Path{0});
    page.click(f, 9, true);   // (past the rows: nothing)
    CHECK(page.path() == Path{0} && page.selected() == 0);

    std::puts("PASS: the Progress page's navigation, edits, set-all arming, refusals, busy and not-ready paths");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="progress-page-") as tmp:
        src, exe = Path(tmp) / "page.cpp", Path(tmp) / "page.exe"
        src.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "gpu" / "vk"), str(src), "-o", str(exe)],
                       check=True)
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
