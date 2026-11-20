"""The Insert menu's Co-op tab: making, joining, accepting and leaving a co-op room from the menu (host/coop.h's session).

The menu's side is cut out of gpu/vk/vk_menu.cpp by its text and driven as menu_tick drives it: which rows the tab shows in
each state of the room (Make a room and Join a room outside one; the room's secret and Leave in one; Accept while the room
is offered), what the relay's and the secret's fields take, what each press asks of the host (Make at once; Accept and Leave
at the second press only; the secret shown and hidden without asking anything), the fields' Enter (Join emptied once taken,
or why not; a relay the host refuses not saved), and the selection staying on its row while rows come and go. The host's
side, host/coop_menu.c, is compiled as C with the wire format's real secrets (host/coop_proto.c, Monocypher) and the session
stubbed: the view as the tab gets it (you, the maker), the commands turned into coop_configure and coop_command (a name or a
relay set at the start never restarts a running session; a secret that is not one never switches co-op on), and
HOS_COOP_DEMO=1's made-up room walked through on a made-up clock. The Room rules page (what a room this game makes shares)
is checked against the engine itself: a C program with host/coop_state.h's categories, modes and defaults and the rows'
keys, ranges, steps and defaults as the source has them. Then the wiring is checked in the source: the interface's
two new members last and its version bumped, the host's table, the tab in the strip, the page, the options file's
coop_name= and coop_server=. The actual status/help expressions and footer construction are also exercised: membership-only,
rules-only, combined and opaque offer changes cancel safely; PvP help is setup-only; only editable rules advertise Change.
The Direct connections row (the host's coop_direct: Off, Try direct (probe), Direct (on)) is checked as the source has it: where it
stands, that it is not shown while co-op is off, its words and the options file's (off, probe, on), the one-line warning only when it
is not Off, the arrows' own wrap and call to the host (cut from set_row) giving each mode to HOS_COOP_CMD_DIRECT, and the word beside
each member (relay, direct, checking) following the view, not for yourself, not for a member that is not accepted, not while the row
is Off; host/coop_menu.c maps every state of the path layer to those words and turns the command into coop_set_direct_mode.
No GPU, game, window or network.

    python -I -B tests/test_menu_coop_tab.py [--cxx g++] [--cc gcc] [--source-root OLD_CHECKOUT]
    Add --menu-case members|identity|rules|combined|other|rejected|help|footer|presence|direct|texts|advanced|refused for one isolated menu regression.
    admission|removal|pools|charter-rules|admission-rules|admission-pools use the real signed engine and host view.
"""
import argparse
import os
import re
import subprocess
import tempfile
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from menu_model_fixture import menu_model_prelude  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker):
    """The text from marker to the end of the brace block that follows it (a function, or a struct with its ;)"""
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end] + (";" if text[end:end + 1] == ";" else "")


def between(text, first, last):
    start = text.index(first)
    return text[start:text.index(last, start)]


def need(text, pattern, what):
    if not re.search(pattern, text, re.S):
        raise SystemExit("FAIL: " + what)


MENU_FIXTURE = r'''#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>
#include <vector>
#include "host/coop_chat_text.h"
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
enum { VK_BACK = 8, VK_RETURN = 0x0d, VK_ESCAPE = 0x1b, VK_END = 0x23, VK_HOME = 0x24, VK_LEFT = 0x25,
       VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28, VK_INSERT = 0x2d, VK_DELETE = 0x2e };
@@API@@
#ifdef COOP_MENU_REAL_ENGINE
extern "C" void coop_test_charter_views(MkwVkCoopView* before, MkwVkCoopView* after, const char* kind);
#endif
static_assert(HOS_COOP_CMD_RULES_CHANGED == 9 && HOS_COOP_CMD_TEMP_SAVE == 10);
static_assert(HOS_COOP_CMD_GO_FRIEND == 11 && HOS_COOP_CMD_DUEL_READY == 12 &&
              HOS_COOP_CMD_PRESENCE_ACCEPT == 13 && HOS_COOP_CMD_KIT_ACCEPT == 14);
static_assert(HOS_OPT_CHAT_FOCUS == 62 && HOS_KEY_WALK == 29 && HOS_KEY_CHAT == 30);   /* (Walk keeps its place after the note rows; Chat follows it) */
@@MODEL@@
@@TABS@@
@@ROW@@
@@TEXT@@
static struct { int coop_progress = 1, compact_menu_key = 0, coop_labels = 1, coop_notices = 2, coop_direct = 0, coop_preset = 0; } opts;
@@RULES@@
Row rows[] = {
    {TAB_GAMEPLAY, "Restart", nullptr, 0, 0, 0, nullptr, nullptr},
@@ROWS@@
};
constexpr int kRows = sizeof rows / sizeof rows[0];
/* (#1633: tab_row_count and tab_row_to_global go by the model's order; here a tab's rows are the table's, in its order) */
const std::vector<int>& row_order(int t) {
    static std::vector<int> order[16];
    if (order[t].empty()) for (int i = 0; i < kRows; i++) if (rows[i].tab == (MenuTab)t) order[t].push_back(i);
    return order[t];
}
const Row* pending = nullptr;
int tab_selected[TAB_RULES + 1] = {};
int cur_tab = TAB_COOP;
static bool tab_shown(int) { return true; }   /* (the Mods tab's own: every tab is shown here) */
static int saves = 0;
void save() { saves++; }
static bool open_now = true;
static int restarts, pipeline_saves;
static int window_token = 1;
static int app_window() { return window_token; }
enum { WM_APP = 100 };
static void PostMessageA(int, int msg, int, int) { CHECK(msg == WM_APP + 9); restarts++; }
@@PIPELINE_CACHE_API@@
static_assert(std::is_same_v<decltype(&pipeline_cache_save), void (*)(bool)>);
void pipeline_cache_save(bool force) { CHECK(force); pipeline_saves++; }
struct Asked { int cmd; char text[65]; uint32_t number; } asked[32];
static int n_asked = 0, answer = 1;
static MkwVkCoopView room;
static void host_view(MkwVkCoopView* out) { *out = room; }
static int host_command(int cmd, const char* text, uint32_t number) {
    CHECK(n_asked < 32);
    asked[n_asked].cmd = cmd, asked[n_asked].number = number;
    std::snprintf(asked[n_asked].text, sizeof asked[n_asked].text, "%s", text ? text : "(null)");
    n_asked++;
    return answer;
}
static int host_feature(int index, MkwVkCoopFeature* out) {
    if (index) return 0;
    *out = MkwVkCoopFeature{80, -1, 1, 0, "coop_room_mode", "Mode", "Signed room mode"};
    return 1;
}
struct { void (*coop_view)(MkwVkCoopView*); int (*coop_command)(int, const char*, uint32_t);
         int (*coop_feature)(int, MkwVkCoopFeature*); int (*coop_chat)(int, const char*, uint32_t); } the_host{host_view, host_command, host_feature, host_command},
    *host = &the_host;
static TextField chat_field;
static TextField* editing;
static void chat_open() {}
static const MkwVkCoopMember* chat_member() { return nullptr; }
@@PREVIEW@@
@@COOP@@
bool row_shown(int i) { return rows[i].tab != TAB_COOP || coop_row_shown(rows[i], coop_now); }   // (vk_menu.cpp's Co-op clause)
@@ROWMAP@@
@@APPLY@@
@@PRESS@@
// Cut from the actual drawing functions, so an old source still compiles and fails on what it would display.
static const char* status_line() {
    const MkwVkCoopView& v = coop_now;
@@STATUS@@
}
static const char* accept_help(const Row& selr, bool narrow) {
    return narrow ? @@HELP_NARROW@@ : @@HELP_WIDE@@;
}
namespace ui {
enum { kUpDown, kPaste, kConfirm, kBack, kLeftRight, kCompact, kTabs, kAddChar, kRemoveChar };
struct Prompt { int action; const char* text; const char* key = nullptr; };
}
struct FieldRow { TextField* field; };
static bool cheat_chooses(int) { return false; }
static bool age_shown(int) { return false; }
static const char* cheat_confirm(int) { return nullptr; }
static bool has_prompt(const Row& selr, int action, const char* text) {
    const FieldRow* field = nullptr;
    const TextField* editing = nullptr;
    const struct { bool pad; } c{false};
@@PROMPTS@@
    for (int i = 0; i < prompts_n; i++)
        if (prompt_list[i].action == action && !std::strcmp(prompt_list[i].text, text)) return true;
    return false;
}
static void tick_pending(const Row& r, bool mine = false) {
    bool changed = false;
@@PENDING@@
    (void)changed;
}
static void back_from_rules() {
    bool press[8] = {};
    bool changed = false;
    press[5] = true;
@@RULES_BACK@@
    CHECK(cur_tab == TAB_COOP && !press[5] && changed);
}
static void tab_away_from_rules() {
    const bool tab_left = true, tab_right = false;
    bool changed = false;
@@TAB_AWAY@@
    CHECK(cur_tab != TAB_RULES && cur_tab != TAB_COOP && changed);
}
static void tick_closed() {
    const bool now_open = false;
    bool tune_mode = true, mouse_read = true;
    int drag_row = -1, hover_tab = 2;
    const auto edit_end = [](bool done) { CHECK(!done); };
@@CLOSED@@
    CHECK(!pending && !tune_mode && !mouse_read && drag_row == -1 && hover_tab == -1);
}
/// The Co-op tab's rows as shown, by kind, ending with -1
static void shown(int* out) {
    int n = 0;
    for (int i = 0; i < kRows; i++)
        if (rows[i].tab == TAB_COOP && row_shown(i) && coop_kind(rows[i]) >= 0) out[n++] = coop_kind(rows[i]);
    out[n] = -1;
}
static bool shows(std::initializer_list<int> want) {
    int got[16];
    shown(got);
    int i = 0;
    for (int k : want) if (got[i++] != k) return false;
    return got[i] == -1;
}
static const Row& row(int kind) {
    for (const Row& r : rows) if (coop_kind(r) == kind) return r;
    std::fprintf(stderr, "FAIL: no row of kind %d\n", kind);
    std::exit(1);
}
static int selected_kind() { return coop_kind(rows[tab_row_to_global(TAB_COOP, tab_selected[TAB_COOP])]); }
static void set_room(int state, const char* code, uint32_t offer, int accepted) {
    room = MkwVkCoopView{};
    room.state = state, room.offer = offer, room.accepted = accepted, room.terms = accepted ? 5 : 0, room.version = (uint32_t)(state * 10 + offer + accepted);   // (an acceptance of the whole offer is always with the terms, as the host's view has it)
    std::snprintf(room.code, sizeof room.code, "%s", code);
    bool changed = false;
    coop_refresh(&changed);
    CHECK(changed);
}
static unsigned edit_prompts(TextField& f, bool pad) {
    const struct { TextField* field; } row{&f};
    const auto* field = &row;
    const TextField* editing = &f;
    const struct { bool pad; } c{pad};
    ui::Prompt prompt_list[7]{};
    int prompts_n = 0;
    @@EDIT_PROMPTS@@
    unsigned mask = 0;
    for (int i = 0; i < prompts_n; i++) mask |= 1u << prompt_list[i].action;
    return mask;
}
static void prepare_offer() {
    pending = nullptr, n_asked = 0, answer = 1, cur_tab = TAB_COOP;
    room = MkwVkCoopView{};
    room.state = HOS_COOP_STATE_JOINED, room.offer = 101, room.rules_epoch = 7, room.n = 2;
    std::snprintf(room.code, sizeof room.code, "K7XG2M-RTB9DH-W4PZ5N");
    std::snprintf(room.status, sizeof room.status, "Room is ready");
    std::snprintf(room.maker_key, sizeof room.maker_key, "1234-5678-9abc-def0");
    room.member[0].id = 1, room.member[0].self = 1;
    room.member[1].id = 2, room.member[1].maker = 1;
    std::snprintf(room.member[1].name, sizeof room.member[1].name, "Maker");
    std::snprintf(room.member[1].key, sizeof room.member[1].key, "%s", room.maker_key);
    room.category[0] = 1;
    room.feature_count = 1, room.feature_id[0] = 80, room.feature_value[0] = 0;
    if (!coop_feature_count) coop_feature_init();
    bool changed = false;
    coop_refresh(&changed);
}
static void check_disarm(const char* kind) {
    const bool member = !std::strcmp(kind, "members"), identity = !std::strcmp(kind, "identity");
    const bool rules = !std::strcmp(kind, "rules"), combined = !std::strcmp(kind, "combined");
    const bool rejected = !std::strcmp(kind, "rejected");
    for (int refresh = 0; refresh < (rejected ? 1 : 2); refresh++) {
        for (int variant = 0; variant < 3; variant++) {
            prepare_offer();
            coop_press(row(kCoopAccept));
            CHECK(pending && !std::strcmp(status_line(), "Room is ready") && !n_asked);
            // Presentation-only changes must not cancel an unchanged offer.
            room.member[1].away = 1, room.ping_ms = 17, room.version++;
            bool changed = false;
            coop_refresh(&changed);
            CHECK(pending && !n_asked);
            if (member || combined) {
                room.n = 3, room.member[2].id = 3;
                std::snprintf(room.member[2].name, sizeof room.member[2].name, "New player");
                std::snprintf(room.member[2].key, sizeof room.member[2].key, "ffff-1111-2222-3333");
            }
            if (identity) {
                if (!variant) std::snprintf(room.member[1].name, sizeof room.member[1].name, "Renamed");
                else if (variant == 1) std::snprintf(room.member[1].key, sizeof room.member[1].key, "ffff-1111-2222-3333");
                else std::snprintf(room.maker_key, sizeof room.maker_key, "ffff-1111-2222-3333");
            }
            if (rules || combined) {
                if (!variant) room.category[0] = 0;
                else if (variant == 1) room.feature_value[0] = 1;
                else room.feature_count = 2, room.feature_id[1] = 249, room.feature_value[1] = 17;
            }
            if (rejected) answer = 0;
            else {
                if (variant != 1) room.offer++;
                if (variant != 0) room.rules_epoch++;   // a membership-only charter advance is not a rule edit
            }
            if (refresh) coop_refresh(&changed);
            else coop_press(row(kCoopAccept));   // stale second press before the next menu refresh
            CHECK(!pending && n_asked == (rejected ? 1 : 0));
            const char* expected = combined ? "Room members and rules changed. Review both before accepting." :
                                   member || identity ? "Room members changed. Review the players before accepting." :
                                   rules ? "Room rules changed. Read the new Room rules before accepting." :
                                   "The room changed. Review its members and Room rules before accepting.";
            CHECK(status_line() && !std::strcmp(status_line(), expected));
            answer = 1;
            coop_press(row(kCoopAccept));   // a fresh first press clears the notice, never silently confirms
            CHECK(pending && n_asked == (rejected ? 1 : 0) && !std::strcmp(status_line(), "Room is ready"));
            coop_press(row(kCoopAccept));
            CHECK(!pending && n_asked == (rejected ? 2 : 1) && asked[n_asked - 1].number == room.offer);
        }
    }
}
static void check_accept_help() {
    for (int mode : {0, 1}) {
        prepare_offer();
        room.feature_value[0] = (int16_t)mode;
        bool changed = false;
        coop_refresh(&changed);
        for (bool narrow : {false, true}) {
            const char* text = accept_help(row(kCoopAccept), narrow);
            if (mode) {
                CHECK(std::strstr(text, "PvP setup") && std::strstr(text, "No progress is shared") &&
                      std::strstr(text, "no fight can start") && !std::strstr(text, "Shares your progress"));
            } else CHECK(!std::strcmp(text, row(kCoopAccept).help) && std::strstr(text, "Shares your progress") &&
                         std::strstr(text, "Your save is copied first"));
            CHECK(std::strstr(text, "fingerprints aloud") && std::strstr(text, "Press twice"));
            CHECK(!std::strcmp(accept_help(row(kCoopLeave), narrow), row(kCoopLeave).help));
        }
    }
}
static void check_presence_accept() {
    for (int mode : {0, 1}) {
        prepare_offer();
        room.temporary_save = 1;
        room.feature_value[0] = (int16_t)mode;
        bool changed = false;
        coop_refresh(&changed);
        CHECK(!std::strcmp(coop_row_label(row(kCoopAccept)), "Accept to see and talk"));
        for (bool narrow : {false, true}) {
            const char* text = accept_help(row(kCoopAccept), narrow);
            CHECK(std::strstr(text, "temporary copy") && std::strstr(text, "named players") &&
                  std::strstr(text, "No progress, items, pools or saves are shared") &&
                  std::strstr(text, "fingerprints aloud") && std::strstr(text, "Press twice") &&
                  !std::strstr(text, "Shares your progress"));
        }
        coop_press(row(kCoopAccept));
        CHECK(!n_asked && pending && cur_tab == TAB_RULES);
        tick_pending(coop_feature_rows[0].row);
        back_from_rules();
        coop_press(row(kCoopAccept));
        CHECK(n_asked == 1 && asked[0].cmd == HOS_COOP_CMD_PRESENCE_ACCEPT && asked[0].number == room.offer);
        for (int change = 0; change < 4; change++) for (int refresh = 0; refresh < 2; refresh++) {
            prepare_offer(); room.temporary_save = 1; coop_refresh(&changed);
            coop_press(row(kCoopAccept)); back_from_rules();
            if (change == 0) room.temporary_save = 0;
            if (change == 1) room.state = HOS_COOP_STATE_LEFT;
            if (change == 2) room.offer++;
            if (change == 3) room.rules_epoch++;
            if (refresh) { coop_refresh(&changed); CHECK(!pending && !n_asked); }
            else { coop_press(row(kCoopAccept)); CHECK(!pending && !n_asked); }
        }
    }
    prepare_offer();
    CHECK(!std::strcmp(coop_row_label(row(kCoopAccept)), "Accept the room"));
}
static void check_rules_footer() {
    prepare_offer();
    cur_tab = TAB_RULES;
    CHECK(coop_rules_readonly && coop_terms_count);
    for (int i = 0; i < coop_terms_count; i++) {
        const Row& r = coop_terms[i].row;
        CHECK(!has_prompt(r, ui::kLeftRight, "Change"));
        CHECK(has_prompt(r, ui::kUpDown, "Choose") && has_prompt(r, ui::kBack, "Back"));
    }
    room.accepted = 1, room.terms = 5, room.remedies = 1;   // the maker's editable draft still advertises its control
    bool changed = false;
    coop_refresh(&changed);
    CHECK(!coop_rules_readonly && has_prompt(coop_feature_rows[0].row, ui::kLeftRight, "Change"));
    CHECK(has_prompt(coop_feature_rows[0].row, ui::kBack, "Back"));
    coop_rules_readonly = true, cur_tab = TAB_GAMEPLAY;
    CHECK(has_prompt(coop_feature_rows[0].row, ui::kLeftRight, "Change"));   // no unrelated footer changes
    // A newcomer waits (the offer is not accepted as a whole, the terms are): the maker's own page is its draft, not the signed preview; a joiner's is
    // the preview whatever it accepted, and the maker's before it accepted the terms
    prepare_offer(); cur_tab = TAB_RULES;
    room.remedies = 1, room.accepted = 0, room.terms = 5, room.version++;
    coop_refresh(&changed);
    CHECK(!coop_rules_readonly && !coop_terms_count && room.offer && !room.accepted && has_prompt(coop_feature_rows[0].row, ui::kLeftRight, "Change"));
    CHECK(coop_row_shown(row(kCoopAccept), coop_now) && coop_row_shown(row(kCoopRules), coop_now));
    CHECK(coop_row_shown(row(kCoopChat), coop_now) && coop_row_shown(row(kCoopMute), coop_now));   // chat follows the terms (as the chat key does): the rows show while a newcomer waits
    room.terms = 0, room.version++; coop_refresh(&changed);
    CHECK(coop_rules_readonly && coop_terms_count && !has_prompt(coop_terms[0].row, ui::kLeftRight, "Change"));   // the maker has not accepted the terms: the preview
    CHECK(!coop_row_shown(row(kCoopChat), coop_now) && !coop_row_shown(row(kCoopMute), coop_now));   // and no chat rows before the terms are accepted
    room.terms = 5, room.remedies = 0, room.version++; coop_refresh(&changed);
    CHECK(coop_rules_readonly && coop_terms_count);   // not the maker's game: the signed preview, with the terms accepted or not
    room.remedies = 1, room.accepted = 1, room.terms = 5, room.version++; coop_refresh(&changed);
    CHECK(!coop_rules_readonly);
    room.terms = 0, room.version++; coop_refresh(&changed);
    CHECK(coop_rules_readonly);   // (a whole offer without terms is no acceptance: the host never says so, and the page does not take it for one)
}
// ---- the rows' words say what is true (the first-visit review of the tab) ----
static void check_texts() {
    // Your name: the four characters of "Player-%04x" are hexadecimal, letters and digits
    CHECK(std::strstr(row(kCoopName).help, "Player- and four random letters or digits") && !std::strstr(row(kCoopName).help, "four random digits"));
    // Leave the room: a room hosted on this PC ends for everyone (docs/coop.md, "Hosting a room on your own PC"), the row also stops
    // a connection that is still trying, and it takes a second press
    const char* leave = row(kCoopLeave).help;
    CHECK(std::strstr(leave, "A room hosted on this PC ends for everyone") && std::strstr(leave, "made elsewhere the others play on in it") &&
          std::strstr(leave, "While connecting, it stops trying") && std::strstr(leave, "Press twice"));
    // Relay: with no relay the status says what to do (host/coop.c); the help names the other way, a game that hosts the relay itself
    CHECK(std::strstr(row(kCoopRelay).help, "coop_host=1") && std::strstr(row(kCoopRelay).help, "longshot_options.ini") &&
          std::strstr(row(kCoopRelay).help, "scripts/coop_relay.py"));
}
// ---- Direct connections: the row (the host's coop_direct: off, probe, on), its warning and the members' path tags ----
static Row& direct_row() {
    Row* found = nullptr;
    for (Row& r : rows)
        if (r.value == &opts.coop_direct) { CHECK(!found); found = &r; }
    CHECK(found);
    return *found;
}
static void in_state(int state, const char* code) {   // (a room view in that state: the tab's rows follow it)
    room = MkwVkCoopView{};
    static uint32_t epoch = 700;
    room.state = state, room.version = ++epoch;   // (a new version each time: the same state again is still a view that changed)
    std::snprintf(room.code, sizeof room.code, "%s", code);
    bool changed = false;
    coop_refresh(&changed);
    CHECK(changed);
}
static void step_direct(int dir) {   // (an arrow on the row: set_row's own wrap and its own call to the host, cut from the source)
    Row& r = direct_row();
    int v = *r.value + dir * r.step;
@@WRAP@@
@@HOOK@@
}
static MkwVkCoopMember friend_path(int path, int accepted, int self) {
    MkwVkCoopMember m{};
    m.id = 2, m.accepted = (uint8_t)accepted, m.self = (uint8_t)self, m.path = (uint8_t)path;
    return m;
}
static void check_direct() {
    Row& r = direct_row();
    CHECK(r.tab == TAB_COOP && !std::strcmp(r.name, "Direct connections") && r.lo == 0 && r.hi == 2 && r.step == 1);
    CHECK(!r.restart && r.preset_exempt && coop_kind(r) == -1 && r.help && std::strlen(r.help) > 20);   // (a choice that applies at once, as Friend labels)
    const int at = (int)(&r - rows);
    CHECK(at == kRows - 1 && rows[at - 1].heading && !std::strcmp(rows[at - 1].name, "Advanced"));   // (the tab's last row, under its heading: check_advanced)
    // The row mirrors the setting: Off by default, and its words are the ones the options file and host/coop.c use
    CHECK(opts.coop_direct == 0);
    CHECK(!std::strcmp(r.text(0), "Off") && !std::strcmp(r.text(1), "Try direct (probe)") && !std::strcmp(r.text(2), "Direct (on)"));
    CHECK(!std::strcmp(coop_direct_word(0), "off") && !std::strcmp(coop_direct_word(1), "probe") && !std::strcmp(coop_direct_word(2), "on"));
    for (int v = 0; v <= 2; v++) CHECK(coop_direct_value(coop_direct_word(v)) == v);
    CHECK(coop_direct_value("on\n") == 2 && coop_direct_value("probe\r\n") == 1 && coop_direct_value("") == 0 && coop_direct_value("0") == 0);
    for (const char* other : {"maybe", "1", "2", "ON", "On", "probe ", " on", "onn", "pro", "true"}) CHECK(coop_direct_value(other) == 0);   // (host/coop.c: not off, probe or on: off)
    // Not shown without co-op: while it is off the tab has no session to follow the row; on, in no room or in one, it is
    for (int state : {HOS_COOP_STATE_OFF, HOS_COOP_STATE_LEFT, HOS_COOP_STATE_CONNECTING, HOS_COOP_STATE_JOINED, HOS_COOP_STATE_RECONNECTING}) {
        in_state(state, state >= HOS_COOP_STATE_CONNECTING ? "K7XG2M-RTB9DH-W4PZ5N" : "");
        const bool want = state != HOS_COOP_STATE_OFF;
        CHECK(coop_row_shown(r, coop_now) == want && row_shown(at) == want);
    }
    // The warning: one line about the value, shown when the choice is not Off
    const char* warning = "Accepted friends see this PC's addresses (LAN, VPN and the public one) while direct connections are on.";
    CHECK(!r.hint(0, -1) && r.hint(1, -1) && r.hint(2, -1) && !std::strcmp(r.hint(1, -1), warning) && !std::strcmp(r.hint(2, -1), warning));
    for (int v = 0; v <= 2; v++) {   // (the menu measures every hint a value can have, variant by variant until none: one for On and Probe, none for Off)
        int k = 0;
        while (r.hint(v, k)) CHECK(++k < 3);
        CHECK(k == (v ? 1 : 0));
    }
    // Cycling: each press of an arrow is a step of the row, and the host is told the mode it came to, with nothing else
    in_state(HOS_COOP_STATE_JOINED, "K7XG2M-RTB9DH-W4PZ5N");
    n_asked = 0, answer = 1, opts.coop_direct = 0;
    const int dirs[] = {1, 1, 1, -1, -1, -1}, modes[] = {1, 2, 0, 2, 1, 0};
    for (int i = 0; i < 6; i++) {
        step_direct(dirs[i]);
        CHECK(opts.coop_direct == modes[i] && n_asked == i + 1);
        CHECK(asked[i].cmd == HOS_COOP_CMD_DIRECT && asked[i].number == (uint32_t)modes[i] && !std::strcmp(asked[i].text, "(null)"));
    }
    n_asked = 0;
    opts.coop_direct = 2;
    coop_direct_apply();   // (the same call, for any way a value is set)
    CHECK(n_asked == 1 && asked[0].cmd == HOS_COOP_CMD_DIRECT && asked[0].number == 2);
    // The tag of a member in the list: relay, direct or checking, from the host's view of the path; only while the row is not Off
    // and only for a friend this player accepted
    static const char* const words[] = {nullptr, "relay", "direct", "checking"};
    for (int setting = 0; setting <= 2; setting++)
        for (int path = 0; path < 4; path++) {
            opts.coop_direct = setting;
            const char* want = setting ? words[path] : nullptr;
            const char* got = coop_path_tag(friend_path(path, 1, 0));
            CHECK(want ? got && !std::strcmp(got, want) : !got);
            CHECK(!coop_path_tag(friend_path(path, 0, 0)));   // (not accepted)
            CHECK(!coop_path_tag(friend_path(path, 1, 1)));   // (yourself)
        }
    opts.coop_direct = 1;
    CHECK(!coop_path_tag(friend_path(4, 1, 0)) && !coop_path_tag(friend_path(255, 1, 0)));   // (a value this menu does not know)
    // ... as the view has it: four players, then each path changing, a friend no longer accepted, the row Off
    in_state(HOS_COOP_STATE_JOINED, "K7XG2M-RTB9DH-W4PZ5N");
    room.n = 4, room.accepted = 1, room.offer = 5;
    const int first[] = {0, HOS_COOP_PATH_RELAY, HOS_COOP_PATH_DIRECT, HOS_COOP_PATH_CHECKING};
    for (int i = 0; i < 4; i++) {
        room.member[i].id = i + 1, room.member[i].self = i == 0, room.member[i].accepted = i > 0, room.member[i].path = (uint8_t)first[i];
        std::snprintf(room.member[i].name, sizeof room.member[i].name, "Player %d", i + 1);
    }
    room.version++;
    bool changed = false;
    coop_refresh(&changed);
    CHECK(changed);
    const auto tags = [&](const char* a, const char* b, const char* c, const char* d) {
        const char* want[] = {a, b, c, d};
        for (int i = 0; i < 4; i++) {
            const char* got = coop_path_tag(coop_now.member[i]);
            CHECK(want[i] ? got && !std::strcmp(got, want[i]) : !got);
        }
    };
    tags(nullptr, "relay", "direct", "checking");
    room.member[1].path = HOS_COOP_PATH_CHECKING, room.member[2].path = HOS_COOP_PATH_RELAY, room.member[3].path = HOS_COOP_PATH_DIRECT, room.version++;
    coop_refresh(&changed);
    tags(nullptr, "checking", "relay", "direct");
    room.member[2].path = HOS_COOP_PATH_NONE, room.version++;   // (the host has nothing to say of this one: no tag)
    coop_refresh(&changed);
    tags(nullptr, "checking", nullptr, "direct");
    room.member[2].path = HOS_COOP_PATH_DIRECT, room.member[3].accepted = 0, room.version++;   // (not accepted: no tag, whatever the path says)
    coop_refresh(&changed);
    tags(nullptr, "checking", "direct", nullptr);
    opts.coop_direct = 0;   // (the row Off: the list is as it was before the row)
    tags(nullptr, nullptr, nullptr, nullptr);
    opts.coop_direct = 2;
    tags(nullptr, "checking", "direct", nullptr);
    // The downed word (down but not out): from the host's view, for a friend and for yourself; down shows the seconds as m:ss, watching and out their words; up and a state this menu does not know show nothing
    const auto down_tag = [&](int i) { return coop_downed_tag(coop_now.member[i]); };
    room.member[0].downed = HOS_COOP_DOWNED_DOWN, room.member[0].downed_left_s = 125;
    room.member[1].downed = HOS_COOP_DOWNED_DOWN, room.member[1].downed_left_s = 41;
    room.member[2].downed = HOS_COOP_DOWNED_WATCHING, room.member[3].downed = HOS_COOP_DOWNED_OUT, room.version++;
    coop_refresh(&changed);
    CHECK(down_tag(0) == "down 2:05" && down_tag(1) == "down 0:41" && down_tag(2) == "watching" && down_tag(3) == "out");
    room.member[1].downed = HOS_COOP_DOWNED_UP, room.member[1].downed_left_s = 9, room.member[2].downed = 4, room.version++;
    coop_refresh(&changed);
    CHECK(down_tag(1).empty() && down_tag(2).empty());
    room.member[1].downed = HOS_COOP_DOWNED_DOWN, room.member[1].downed_left_s = 0, room.version++;
    coop_refresh(&changed);
    CHECK(down_tag(1) == "down 0:00");
}
// ---- Direct connections is the tab's last row, under an Advanced heading ----
static void check_advanced() {
    int head = -1, direct = -1, last = -1;
    for (int i = 0; i < kRows; i++) {
        if (rows[i].tab != TAB_COOP) continue;
        last = i;
        if (rows[i].heading) { CHECK(head < 0); head = i; }
        if (rows[i].value == &opts.coop_direct) direct = i;
    }
    CHECK(head > 0 && !std::strcmp(rows[head].name, "Advanced") && !rows[head].value && coop_kind(rows[head]) == -1);
    CHECK(direct == head + 1 && direct == last);   // (the heading right above the row, which is the tab's last: all that is under it is advanced)
    for (int state : {HOS_COOP_STATE_OFF, HOS_COOP_STATE_LEFT, HOS_COOP_STATE_CONNECTING, HOS_COOP_STATE_JOINED, HOS_COOP_STATE_RECONNECTING}) {
        in_state(state, state >= HOS_COOP_STATE_CONNECTING ? "K7XG2M-RTB9DH-W4PZ5N" : "");
        CHECK(row_shown(head) == (state != HOS_COOP_STATE_OFF) && row_shown(direct) == row_shown(head));   // (together: no title over nothing)
    }
    int shown_rows[32], n = 0;   // (the rows the tab lists, in its order: the heading and the row come last, so the keys step over the heading to the row)
    for (int i = 0; i < kRows; i++)
        if (rows[i].tab == TAB_COOP && row_shown(i)) shown_rows[n++] = i;
    CHECK(n >= 2 && shown_rows[n - 2] == head && shown_rows[n - 1] == direct);
}
// ---- a refused attempt: the selection is back on the row that made it, and the secret typed is still there ----
static void select_kind(int kind) {
    int at = 0;
    for (int i = 0; i < kRows; i++) {
        if (rows[i].tab != TAB_COOP || !row_shown(i)) continue;
        if (coop_kind(rows[i]) == kind) { tab_selected[TAB_COOP] = at; return; }
        at++;
    }
    std::fprintf(stderr, "FAIL: the row of kind %d is not shown\n", kind);
    std::exit(1);
}
static void check_refused() {
    static uint32_t epoch = 5000;
    const auto view = [&](int state, const char* code, const char* status) {
        room = MkwVkCoopView{};
        room.state = state, room.version = ++epoch;
        std::snprintf(room.code, sizeof room.code, "%s", code);
        std::snprintf(room.status, sizeof room.status, "%s", status);
        bool changed = false;
        coop_refresh(&changed);
        CHECK(changed);
    };
    const char* secret = "k7xg2m-rtb9dh w4pz5n";
    cur_tab = TAB_COOP, answer = 1, pending = nullptr;
    for (int attempt = 0; attempt < 4; attempt++) {   // Join; Make; Join with the selection moved while it is tried; Join that succeeds
        const int kind = attempt == 1 ? kCoopMake : kCoopJoin;
        view(HOS_COOP_STATE_LEFT, "", "");
        select_kind(kind);
        text_set(coop_join_field, secret);
        n_asked = 0;
        if (kind == kCoopJoin) {
            CHECK(coop_join_apply() == nullptr && n_asked == 1 && asked[0].cmd == HOS_COOP_CMD_JOIN);
        } else {
            coop_press(row(kCoopMake));
            CHECK(n_asked == 1 && asked[0].cmd == HOS_COOP_CMD_MAKE);
        }
        CHECK(!std::strcmp(coop_join_field.text, secret));   // (asked, not in the room yet: kept)
        view(HOS_COOP_STATE_CONNECTING, "K7XG2M-RTB9DH-W4PZ5N", "joining the room");
        CHECK(selected_kind() != kCoopJoin && selected_kind() != kCoopMake);   // (both rows are gone while the room is tried for)
        CHECK(!std::strcmp(coop_join_field.text, secret));
        if (attempt == 2) select_kind(kCoopName);   // (the player moves on: that is where the selection stays)
        if (attempt == 3) {
            view(HOS_COOP_STATE_JOINED, "K7XG2M-RTB9DH-W4PZ5N", "");
            CHECK(coop_join_field.len == 0);   // (in the room: its secret is on its own row)
            view(HOS_COOP_STATE_LEFT, "", "the room's maker removed this player: ask the maker");
            CHECK(selected_kind() != kCoopJoin);   // (a room that was joined and ended is no refusal: no jump back to Join)
            continue;
        }
        view(HOS_COOP_STATE_LEFT, "", "no such room: check the secret with its maker");
        CHECK(selected_kind() == (attempt == 2 ? kCoopName : kind));   // (refused: back on the row that made the attempt)
        CHECK(!std::strcmp(coop_join_field.text, secret));             // (and the secret kept, to read, correct and send again)
    }
}
#ifdef COOP_MENU_REAL_ENGINE
static void check_charter_notice(const char* name) {
    MkwVkCoopView before{}, after{};
    coop_test_charter_views(&before, &after, name);
    CHECK(before.offer && after.offer && !before.accepted && !after.accepted);
    CHECK(before.rules_epoch != after.rules_epoch);
    CHECK(before.n == after.n && !std::memcmp(before.member, after.member, sizeof before.member));
    CHECK(!std::strcmp(before.maker_key, after.maker_key));
    CHECK(!std::memcmp(before.category, after.category, sizeof before.category));
    const bool changed_rules = !std::strcmp(name, "charter-rules") || !std::strcmp(name, "admission-rules");
    if (!changed_rules) {
        CHECK(before.feature_count == after.feature_count);
        CHECK(!std::memcmp(before.feature_id, after.feature_id, sizeof before.feature_id));
        CHECK(!std::memcmp(before.feature_value, after.feature_value, sizeof before.feature_value));
    }
    if (!std::strcmp(name, "admission") || !std::strcmp(name, "pools") || !std::strcmp(name, "admission-pools"))
        CHECK(before.offer == after.offer);   // epoch-only disarm: the acceptance token and visible roster did not change
    const bool combined = !std::strcmp(name, "admission-rules") || !std::strcmp(name, "admission-pools");
    const bool rules_only = !std::strcmp(name, "pools") || !std::strcmp(name, "charter-rules");
    const char* expected = combined ? "Room members and rules changed. Review both before accepting." :
                           rules_only ? "Room rules changed. Read the new Room rules before accepting." :
                           "Room members changed. Review the players before accepting.";
    for (int refresh = 0; refresh < 2; refresh++) {
        pending = nullptr, n_asked = 0, answer = 1, cur_tab = TAB_COOP;
        room = before;
        bool changed = false;
        coop_refresh(&changed);
        coop_press(row(kCoopAccept));
        CHECK(pending == &row(kCoopAccept) && !n_asked);
        tick_pending(coop_terms[0].row);
        room = after;
        if (refresh) coop_refresh(&changed);
        else coop_press(row(kCoopAccept));
        CHECK(!pending && !n_asked);
        CHECK(status_line() && !std::strcmp(status_line(), expected));
    }
}
#endif
static void check_menu_case(const char* name) {
    if (!std::strcmp(name, "help")) check_accept_help();
    else if (!std::strcmp(name, "presence")) check_presence_accept();
    else if (!std::strcmp(name, "footer")) check_rules_footer();
    else if (!std::strcmp(name, "direct")) check_direct();
    else if (!std::strcmp(name, "texts")) check_texts();
    else if (!std::strcmp(name, "advanced")) check_advanced();
    else if (!std::strcmp(name, "refused")) check_refused();
#ifdef COOP_MENU_REAL_ENGINE
    else if (!std::strcmp(name, "admission") || !std::strcmp(name, "removal") || !std::strcmp(name, "pools") ||
             !std::strcmp(name, "charter-rules") || !std::strcmp(name, "admission-rules") || !std::strcmp(name, "admission-pools"))
        check_charter_notice(name);
#endif
    else check_disarm(name);
    std::printf("PASS: Co-op menu %s\n", name);
}
int main(int argc, char** argv) {
    if (argc == 2) { check_menu_case(argv[1]); return 0; }
    const unsigned text_prompts = (1u << ui::kLeftRight) | (1u << ui::kPaste) | (1u << ui::kConfirm) | (1u << ui::kBack);
    CHECK(edit_prompts(coop_name_field, false) == text_prompts);
    CHECK(edit_prompts(coop_name_field, true) == (text_prompts | (1u << ui::kRemoveChar)));
    CHECK(edit_prompts(coop_relay_field, true) == (text_prompts | (1u << ui::kRemoveChar)));
    CHECK(edit_prompts(coop_join_field, true) == (text_prompts | (1u << ui::kRemoveChar)));
    TextField digits;
    digits.pad_chars = [](const TextField&) { return "0123456789"; };
    CHECK(edit_prompts(digits, true) == (text_prompts | (1u << ui::kRemoveChar) | (1u << ui::kUpDown) | (1u << ui::kAddChar)));
    // ---- the rows by the room's state ----
    CHECK(kRows == 5 + kCoopRows);   // Restart, actions, labels, the Advanced heading, Direct connections and notices
    for (const Row& r : rows) {
        if (r.tab != TAB_COOP) continue;
        if (r.heading) { CHECK(!r.value && !r.help && coop_kind(r) == -1 && !coop_row_shown(r, coop_now)); continue; }   // (Advanced: check_advanced; not while co-op is off)
        CHECK(r.help && std::strlen(r.help) > 20);
        if (r.value == &opts.coop_direct) {   // (its own checks: check_direct; not shown while co-op is off)
            CHECK(r.lo == 0 && r.hi == 2 && !r.restart && !coop_row_shown(r, coop_now));
        } else if (r.value) {
            CHECK((r.value == &opts.coop_labels || r.value == &opts.coop_notices) && r.lo == 0 && r.hi == 2 && !r.restart);
            CHECK(*r.value == (r.value == &opts.coop_labels ? 1 : 2) && coop_row_shown(r, coop_now));
        } else CHECK(coop_kind(r) >= 0);
    }
    CHECK(coop_kind(rows[0]) == -1);
    CHECK(shows({kCoopName, kCoopRelay, kCoopMake, kCoopJoin, kCoopRules, kCoopTemp}));   // (off)
    set_room(HOS_COOP_STATE_LEFT, "", 0, 0);
    CHECK(shows({kCoopName, kCoopRelay, kCoopMake, kCoopJoin, kCoopRules, kCoopTemp}));
    tab_selected[TAB_COOP] = 2;   // (on Make a room)
    set_room(HOS_COOP_STATE_CONNECTING, "K7XG2M-RTB9DH-W4PZ5N", 0, 0);
    CHECK(shows({kCoopName, kCoopRelay, kCoopSecret, kCoopLeave}) && selected_kind() == kCoopSecret);   // (its row gone: the first after the fields)
    set_room(HOS_COOP_STATE_JOINED, "K7XG2M-RTB9DH-W4PZ5N", 0, 0);
    CHECK(shows({kCoopName, kCoopRelay, kCoopSecret, kCoopLeave}));
    tab_selected[TAB_COOP] = 3;   // (on Leave)
    set_room(HOS_COOP_STATE_JOINED, "K7XG2M-RTB9DH-W4PZ5N", 77, 0);   // (offered)
    CHECK(shows({kCoopName, kCoopRelay, kCoopSecret, kCoopAccept, kCoopLeave}) && selected_kind() == kCoopLeave);   // (kept on its row)
    set_room(HOS_COOP_STATE_JOINED, "K7XG2M-RTB9DH-W4PZ5N", 77, 1);   // (accepted)
    CHECK(shows({kCoopName, kCoopRelay, kCoopSecret, kCoopLeave, kCoopChat, kCoopMute}) && selected_kind() == kCoopLeave);
    set_room(HOS_COOP_STATE_RECONNECTING, "K7XG2M-RTB9DH-W4PZ5N", 77, 0);   // (not offered while reconnecting)
    CHECK(shows({kCoopName, kCoopRelay, kCoopSecret, kCoopLeave}));
    {   // (the same view again: nothing changed, nothing to draw)
        bool changed = false;
        coop_refresh(&changed);
        CHECK(!changed);
    }

    // ---- what each press asks of the host ----
    set_room(HOS_COOP_STATE_JOINED, "K7XG2M-RTB9DH-W4PZ5N", 77, 0);
    n_asked = 0;
    coop_press(row(kCoopSecret));
    CHECK(coop_secret_shown && n_asked == 0);
    coop_press(row(kCoopSecret));
    CHECK(!coop_secret_shown && n_asked == 0);
    coop_press(row(kCoopAccept));   // (armed: nothing asked yet)
    CHECK(pending == &row(kCoopAccept) && n_asked == 0);
    coop_press(row(kCoopAccept));
    CHECK(!pending && n_asked == 1 && asked[0].cmd == HOS_COOP_CMD_ACCEPT && asked[0].number == 77);
    coop_press(row(kCoopLeave));
    CHECK(pending == &row(kCoopLeave) && n_asked == 1);
    coop_press(row(kCoopAccept));   // (another row: arms that one, the first disarmed)
    CHECK(pending == &row(kCoopAccept) && n_asked == 1);
    pending = &row(kCoopAccept);
    set_room(HOS_COOP_STATE_JOINED, "K7XG2M-RTB9DH-W4PZ5N", 77, 1);   // (accepted elsewhere: the armed Accept goes with its row)
    CHECK(!pending);
    coop_press(row(kCoopLeave)), coop_press(row(kCoopLeave));
    CHECK(n_asked == 2 && asked[1].cmd == HOS_COOP_CMD_LEAVE);
    set_room(HOS_COOP_STATE_LEFT, "", 0, 0);
    coop_press(row(kCoopMake));   // (at once)
    CHECK(n_asked == 3 && asked[2].cmd == HOS_COOP_CMD_MAKE && !pending);
    // (the maker's remedies: only to the game holding the maker's key; Remove a player among the others with a key)
    room = MkwVkCoopView{};
    room.state = HOS_COOP_STATE_JOINED, room.remedies = 1, room.n = 3, room.version = 99, room.member[0].self = 1;
    for (int i = 0; i < room.n; i++) room.member[i].id = i + 1;   // host views always carry distinct member IDs
    std::snprintf(room.code, sizeof room.code, "K7XG2M-RTB9DH-W4PZ5N");
    std::snprintf(room.member[1].name, sizeof room.member[1].name, "Saria"), std::snprintf(room.member[1].key, sizeof room.member[1].key, "7c1d-e842-3b90-a5f6");
    std::snprintf(room.member[2].name, sizeof room.member[2].name, "Darunia"), std::snprintf(room.member[2].key, sizeof room.member[2].key, "d03a-5f17-c2e9-8b44");
    {
        bool changed = false;
        coop_refresh(&changed);
        CHECK(changed && shows({kCoopName, kCoopRelay, kCoopSecret, kCoopRemove, kCoopReset, kCoopLeave, kCoopRules}));
    }
    n_asked = 0, coop_remove_at = 0;
    coop_press(row(kCoopRemove));
    CHECK(pending == &row(kCoopRemove) && n_asked == 0);
    coop_press(row(kCoopRemove));
    CHECK(n_asked == 1 && asked[0].cmd == HOS_COOP_CMD_REMOVE && !std::strcmp(asked[0].text, "7c1d-e842-3b90-a5f6"));
    coop_remove_at = -1;   // (Left from the first: the last)
    coop_press(row(kCoopRemove)), coop_press(row(kCoopRemove));
    CHECK(n_asked == 2 && !std::strcmp(asked[1].text, "d03a-5f17-c2e9-8b44"));
    coop_press(row(kCoopReset)), coop_press(row(kCoopReset));
    CHECK(n_asked == 3 && asked[2].cmd == HOS_COOP_CMD_RESET_POOLS);
    room.member[2].key[0] = 0, room.member[1].key[0] = 0, room.version++;   // (no other with a key: nobody to remove)
    {
        bool changed = false;
        coop_refresh(&changed);
        CHECK(shows({kCoopName, kCoopRelay, kCoopSecret, kCoopReset, kCoopLeave, kCoopRules}));
    }
    tab_selected[TAB_COOP] = 3;   // (on Reset the pools)
    room.offer = 78, room.accepted = 0, room.version++;   // (a new offer, a player came: the remedies and Room rules stand back
    {                                                      // until it is accepted, so that the members' keys have the room)
        bool changed = false;
        coop_refresh(&changed);
        CHECK(shows({kCoopName, kCoopRelay, kCoopSecret, kCoopAccept, kCoopLeave}) && selected_kind() == kCoopSecret);
    }
    room.accepted = 1, room.terms = 5, room.version++;
    {
        bool changed = false;
        coop_refresh(&changed);
        CHECK(shows({kCoopName, kCoopRelay, kCoopSecret, kCoopReset, kCoopLeave, kCoopRules, kCoopChat, kCoopMute}));
    }
    room.remedies = 0, room.version++;   // (not the maker's game: no remedies)
    {
        bool changed = false;
        coop_refresh(&changed);
        CHECK(shows({kCoopName, kCoopRelay, kCoopSecret, kCoopLeave, kCoopChat, kCoopMute}));
    }
    // The real received preview keeps local defaults separate and displays every signed category/feature.
    coop_feature_init();
    room.rules_epoch = 3, room.offer = 91, room.accepted = 0;
    room.category[0] = 0, room.feature_count = 1, room.feature_id[0] = 80, room.feature_value[0] = 1;
    std::snprintf(room.room_title, sizeof room.room_title, "PvP room setup");
    std::snprintf(room.maker_key, sizeof room.maker_key, "1234-5678-9abc-def0");
    bool changed = false;
    coop_refresh(&changed);
    CHECK(coop_rules_readonly && coop_terms_count == HOS_COOP_RULE_CATEGORIES + 1);
    CHECK(coop_terms[0].value == 0 && opts.coop_progress == 1 && coop_feature_rows[0].value == 0);
    CHECK(coop_term_fixed(coop_terms[0].row.value) && coop_terms[0].row.lo == coop_terms[0].row.hi);
    CHECK(!std::strcmp(menu_row(tab_row_to_global(TAB_RULES, 0)).name, "Mode"));
    CHECK(!std::strcmp(coop_terms[7].row.text(1), "PvP setup (no fighting)"));
    CHECK(std::strstr(coop_terms[7].help, "Ready is unavailable") && std::strstr(coop_terms[7].help, room.maker_key));
    const int requests_before = n_asked;
    coop_press(row(kCoopAccept));
    CHECK(pending && cur_tab == TAB_RULES && n_asked == requests_before);
    // Real intervening menu ticks must retain Accept while reading any signed term.
    tick_pending(coop_terms[0].row);
    tick_pending(coop_terms[7].row);
    CHECK(pending == &row(kCoopAccept) && n_asked == requests_before);
    back_from_rules();
    tick_pending(row(kCoopAccept));
    CHECK(pending == &row(kCoopAccept));
    coop_press(row(kCoopAccept));
    CHECK(!pending && n_asked == requests_before + 1 && asked[n_asked - 1].number == room.offer);
    n_asked = requests_before;
    coop_press(row(kCoopAccept));
    // Leaving the terms/Accept route still disarms, as does losing focus for a local action.
    cur_tab = TAB_COOP;
    tick_pending(row(kCoopLeave));
    CHECK(!pending);
    pending = &rows[0];
    tick_pending(rows[0], true);
    CHECK(pending == &rows[0]);
    tick_pending(rows[0]);
    CHECK(!pending);
    coop_press(row(kCoopAccept));
    tab_away_from_rules();
    tick_pending(rows[0]);
    CHECK(!pending && n_asked == requests_before);
    cur_tab = TAB_COOP;
    coop_press(row(kCoopAccept));
    CHECK(pending == &row(kCoopAccept) && n_asked == requests_before);   // returning needs a new first press
    tick_closed();
    cur_tab = TAB_COOP;
    coop_press(row(kCoopAccept));
    CHECK(pending == &row(kCoopAccept) && n_asked == requests_before);   // reopening cannot finish the cancelled press
    tick_closed();
    coop_press(row(kCoopAccept));
    tick_pending(coop_terms[0].row);
    CHECK(pending == &row(kCoopAccept));
    room.offer++, room.rules_epoch++;   // changes between presses, before the next menu refresh
    coop_press(row(kCoopAccept));
    CHECK(!pending && status_line() && !std::strcmp(status_line(), "The room changed. Review its members and Room rules before accepting.") &&
          n_asked == requests_before && coop_now.offer == room.offer);
    CHECK(opts.coop_progress == 1 && coop_feature_rows[0].value == 0);   // no join-view/default write
    coop_press(row(kCoopAccept));
    room.offer++;   // refresh also disarms, rather than silently confirming a new offer
    coop_refresh(&changed);
    CHECK(!pending && status_line() && !std::strcmp(status_line(), "The room changed. Review its members and Room rules before accepting.") &&
          n_asked == requests_before);
    // ---- the Room rules page's values and what is said under them ----
    CHECK(!std::strcmp(tx_rule_shared(1), "Shared") && !std::strcmp(tx_rule_shared(0), "Per player"));
    CHECK(!std::strcmp(tx_rule_pool(2), "One pool") && !std::strcmp(tx_rule_pool(0), "Per player"));
    opts.coop_progress = 1;   // (a shared world: items, songs and quest items cannot be per player)
    CHECK(hn_rule_follows(0, -1) && !hn_rule_follows(1, -1) && !hn_rule_keys(2, -1) && !hn_rule_keys(0, -1));
    opts.coop_progress = 0;   // (each their own world: small keys cannot be a pool)
    CHECK(!hn_rule_follows(0, -1) && !hn_rule_follows(1, -1) && hn_rule_keys(2, -1) && !hn_rule_keys(0, -1));
    CHECK(hn_rule_follows(1, 0) && !hn_rule_follows(1, 1) && hn_rule_keys(0, 0) && !hn_rule_keys(0, 1));   // (the help box's height)

    // ---- the fields: what they take, and their Enter ----
    text_set(coop_relay_field, "");
    for (const char* s = "relay.example.org:24680 /@[::1]_x"; *s; s++) text_edit(coop_relay_field, (unsigned char)*s);
    CHECK(!std::strcmp(coop_relay_field.text, "relay.example.org:24680[::1]_x"));
    text_set(coop_join_field, "");
    for (const char* s = "k7xg2m-rtb9dh w4pz5n./!"; *s; s++) text_edit(coop_join_field, (unsigned char)*s);
    CHECK(!std::strcmp(coop_join_field.text, "k7xg2m-rtb9dh w4pz5n"));
    CHECK(coop_name_field.max == 24 && coop_relay_field.max == 63 && coop_join_field.max <= (int)sizeof coop_join_field.text - 1);
    n_asked = 0, saves = 0;
    answer = 0;   // (the host says it is not a secret)
    CHECK(coop_join_apply() && std::strstr(coop_join_apply(), "Not a room's secret") && n_asked == 2);
    CHECK(asked[0].cmd == HOS_COOP_CMD_JOIN && !std::strcmp(asked[0].text, "k7xg2m-rtb9dh w4pz5n") && coop_join_field.len == 20);
    answer = 1;
    CHECK(coop_join_apply() == nullptr && n_asked == 3 && coop_join_field.len == 20);   // (taken: the secret stays until the room is joined: check_refused)
    n_asked = 0;
    text_set(coop_join_field, "");
    CHECK(coop_join_apply() && std::strstr(coop_join_apply(), "Type the room's secret") && n_asked == 0);   // (empty: nothing asked)
    answer = 0;
    CHECK(coop_relay_apply() && std::strstr(coop_relay_apply(), "host or host:port") && saves == 0);   // (refused: not saved)
    CHECK(asked[0].cmd == HOS_COOP_CMD_SERVER && asked[0].number == 1);
    answer = 1, n_asked = 0, coop_relay_whole = false;
    CHECK(coop_relay_apply() == nullptr && saves == 1 && coop_relay_whole);
    text_set(coop_name_field, "Malon");
    CHECK(coop_name_apply() == nullptr && saves == 2 && asked[1].cmd == HOS_COOP_CMD_NAME && !std::strcmp(asked[1].text, "Malon") &&
          asked[1].number == 1);
    n_asked = 0;
    window_token = 0;   // the same copy/return action must work without an OS window
    cur_tab = TAB_COOP;
    coop_press(row(kCoopTemp));
    CHECK(pending == &row(kCoopTemp) && !restarts);
    tick_pending(row(kCoopTemp));
    CHECK(pending == &row(kCoopTemp) && !restarts);
    tick_pending(row(kCoopLeave));
    CHECK(!pending && !restarts);
    coop_press(row(kCoopTemp));
    tick_pending(row(kCoopTemp));
    answer = 0;
    coop_press(row(kCoopTemp));
    CHECK(!restarts && open_now);   // failed copy never restarts
    answer = 1;
    coop_press(row(kCoopTemp));
    tick_pending(row(kCoopTemp));
    CHECK(pending == &row(kCoopTemp) && !restarts);
    coop_press(row(kCoopTemp));
    CHECK(restarts == 1 && pipeline_saves == 1 && !open_now && asked[1].cmd == HOS_COOP_CMD_TEMP_SAVE);
    // Go to friend uses only accepted rows and binds both presses to the same identity and signed offer.
    room = MkwVkCoopView{};
    room.state = HOS_COOP_STATE_JOINED, room.accepted = 1, room.terms = 77, room.offer = 44, room.rules_epoch = 3, room.n = 3;
    room.member[0].self = 1;
    room.member[1].id = 2, room.member[1].accepted = 1;
    std::snprintf(room.member[1].name, sizeof room.member[1].name, "Friend");
    std::snprintf(room.member[1].key, sizeof room.member[1].key, "1111-2222-3333-4444");
    room.member[2].id = 3;
    std::snprintf(room.member[2].key, sizeof room.member[2].key, "5555-6666-7777-8888");
    coop_refresh(&changed);
    const MkwVkCoopMember* friend_row = nullptr;
    CHECK(coop_friends(coop_now, &friend_row) == 1 && friend_row->id == 2);
    CHECK(coop_row_shown(row(kCoopWarp), coop_now));
    n_asked = 0;
    coop_press(row(kCoopWarp)); CHECK(pending && !n_asked);
    tick_pending(row(kCoopWarp)); CHECK(pending && !n_asked);
    coop_press(row(kCoopWarp));
    CHECK(!pending && n_asked == 1 && asked[0].cmd == HOS_COOP_CMD_GO_FRIEND && asked[0].number == 2 &&
          !std::strcmp(asked[0].text, "1111-2222-3333-4444"));
    coop_press(row(kCoopWarp)); room.terms++; coop_press(row(kCoopWarp)); CHECK(!pending && n_asked == 1);   // the rules, a permission, the key or the save changed
    coop_refresh(&changed);
    // A newcomer (a new offer, the charter's epoch of an admission) between the presses, or the offer not accepted as a whole: the friend and the terms are the
    // same, so is the journey
    coop_press(row(kCoopWarp)); CHECK(pending && n_asked == 1);
    room.offer++, room.rules_epoch++, room.accepted = 0, room.n = 4, room.member[3].id = 4, room.version++;
    std::snprintf(room.member[3].key, sizeof room.member[3].key, "9999-aaaa-bbbb-cccc");
    coop_refresh(&changed);
    CHECK(pending == &row(kCoopWarp) && coop_row_shown(row(kCoopWarp), coop_now) && coop_friends(coop_now, &friend_row) == 1 && friend_row->id == 2);
    coop_press(row(kCoopWarp));
    CHECK(!pending && n_asked == 2 && asked[1].cmd == HOS_COOP_CMD_GO_FRIEND && asked[1].number == 2 && !std::strcmp(asked[1].text, "1111-2222-3333-4444"));
    coop_press(row(kCoopWarp)); room.terms = 0; coop_refresh(&changed);   // no terms accepted: no row, and the arming is gone
    CHECK(!pending && !coop_row_shown(row(kCoopWarp), coop_now) && n_asked == 2);
    room.terms = 77, room.accepted = 1, room.n = 3, room.version++; n_asked = 1; coop_refresh(&changed);
    coop_refresh(&changed);
    coop_press(row(kCoopWarp)); room.member[1].accepted = 0; coop_refresh(&changed);
    CHECK(!pending && !coop_row_shown(row(kCoopWarp), coop_now) && n_asked == 1);
    room.member[1].accepted = 1; coop_refresh(&changed);
    coop_press(row(kCoopWarp)); tick_closed(); CHECK(!pending);
    coop_press(row(kCoopWarp)); tick_pending(row(kCoopLeave)); CHECK(!pending && n_asked == 1);
    room.duel_diagnostic = 1;
    room.state = HOS_COOP_STATE_JOINED;
    room.rules_epoch = 99;
    std::snprintf(room.duel_digest, sizeof room.duel_digest, "%064d", 1);
    coop_refresh(&changed);
    CHECK(coop_row_shown(row(kCoopDuel), coop_now));
    n_asked = 0;
    coop_press(row(kCoopDuel));
    CHECK(pending == &row(kCoopDuel) && !n_asked);
    room.duel_digest[0] = 'f';   // no old second press after changed terms
    coop_refresh(&changed);
    CHECK(!pending && !n_asked);
    coop_press(row(kCoopDuel));
    coop_press(row(kCoopDuel));
    CHECK(n_asked == 1 && asked[0].cmd == HOS_COOP_CMD_DUEL_READY && asked[0].number == 99);
    CHECK(!std::strcmp(asked[0].text, room.duel_digest));
    room.duel_diagnostic = 0;
    CHECK(!coop_row_shown(row(kCoopDuel), room));
    room.duel_diagnostic = 0, room.temporary_save = 0;
    std::snprintf(room.kit_token, sizeof room.kit_token, "0000002c:00000063:0000000000000065:0000000000000001");
    CHECK(!coop_row_shown(row(kCoopKit), room));
    room.temporary_save = 1, room.accepted = 0;
    CHECK(!coop_row_shown(row(kCoopKit), room));   // presence is required before a separate kit action
    room.accepted = 1; coop_refresh(&changed); n_asked = 0;
    CHECK(coop_row_shown(row(kCoopKit), room));
    CHECK(std::strstr(row(kCoopKit).help, "only this copy") && std::strstr(row(kCoopKit).help, "never your normal save"));
    coop_press(row(kCoopKit)); CHECK(pending && !n_asked);
    room.kit_token[50] = '2'; coop_press(row(kCoopKit)); CHECK(!pending && !n_asked);
    coop_refresh(&changed); coop_press(row(kCoopKit)); tick_pending(row(kCoopKit)); CHECK(pending);
    coop_press(row(kCoopKit)); CHECK(!pending && n_asked == 1 && asked[0].cmd == HOS_COOP_CMD_KIT_ACCEPT &&
                                    asked[0].number == room.offer && !std::strcmp(asked[0].text, room.kit_token));
    coop_press(row(kCoopKit)); room.kit_token[50] = '3'; coop_refresh(&changed); CHECK(!pending);
    room.temporary_save = 0; CHECK(!coop_row_shown(row(kCoopKit), room));
    std::puts("PASS: the Co-op tab's rows by the room's state, its presses, its fields and its selection; the rules' words");
    for (const char* name : {"members", "identity", "rules", "combined", "other", "rejected", "help", "footer", "presence", "direct", "texts", "advanced", "refused"}) check_menu_case(name);
#ifdef COOP_MENU_REAL_ENGINE
    for (const char* name : {"admission", "removal", "pools", "charter-rules", "admission-rules", "admission-pools"}) check_menu_case(name);
#endif
}
'''

HOST_FIXTURE = r'''#define _POSIX_C_SOURCE 200809L   /* (setenv) */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "coop.h"
#include "coop_state.h"
#include "../gpu/vk/vk_api.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static void set_env(const char *name, const char *value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}
void hos_coop_menu_view(MkwVkCoopView *out);
int hos_coop_menu_command(int cmd, const char *text, uint32_t number);
#ifdef COOP_MENU_REAL_ENGINE
static CoopSync *view_engine;
#endif
int hos_oot_coop_players_snapshot(int id, CoopPos *out, uint64_t *age) { (void)id; (void)out; (void)age; return 0; }
int hos_oot_coop_downed_member(int id, uint8_t *state, uint32_t *left_s) { (void)id; *state = 0, *left_s = 0; return 0; }
int hos_oot_destination(int index, const char **child, const char **adult) { (void)index; (void)child; (void)adult; return 0; }
static int incompatible_member;
int hos_oot_coop_players_mismatch(int member, uint64_t session_id) { (void)session_id; return member == incompatible_member; }
static int64_t clock_ms;
int64_t hos_now_ns(void) { return clock_ms * 1000000; }
void hos_log(const char *fmt, ...) { (void)fmt; }
static const char *ini_server = "";
int hos_ini_text(const char *key, char *out, size_t size) {
    if (strcmp(key, "coop_server") || !*ini_server) return 0;
    snprintf(out, size, "%s", ini_server);
    return 1;
}
/* (the session, stubbed: what the tab asks of it) */
static CoopView session;
static int configures, commands, last_cmd, last_on;
static int temporary, profile_asks, profile_ok = 1;
int coop_profile_active(void) { return temporary; }
const char *coop_profile_note(void) { return temporary ? "Temporary copy" : ""; }
int hos_save_profile_ask(int returning) { CHECK(returning == temporary); profile_asks++; return profile_ok; }
void coop_shutdown(void) { session.state = COOP_OFF; }
static char last_name[64], last_server[64], last_secret[64];
void coop_view_get(CoopView *out) { *out = session; }
int coop_configure(int on, const char *name, const char *server) {
    configures++, last_on = on;
    snprintf(last_name, sizeof last_name, "%s", name), snprintf(last_server, sizeof last_server, "%s", server);
    if (session.state == COOP_OFF) session.state = COOP_LEFT;
    return 1;
}
int coop_command(CoopCmd cmd, const char *secret) {
    commands++, last_cmd = (int)cmd;
    snprintf(last_secret, sizeof last_secret, "%s", secret ? secret : "(null)");
    return session.state != COOP_OFF;
}
int coop_server_parse(const char *text, char *host, size_t cap, uint16_t *port) {   /* (host[:port], nothing else) */
    (void)cap;
    if (!*text || strpbrk(text, " /@")) return 0;
    host[0] = 0, *port = 24680;
    return 1;
}
/* (the path layer's view of each pair, and the Direct connections row's setter, stubbed: what the tab gets and asks) */
static CoopPathInfo path_state[COOP_MAX_MEMBERS + 1];
static int path_valid, direct_sets, direct_last = -1, direct_ok = 1;
int coop_path_info(int member, CoopPathInfo *out) {
    if (!path_valid || member < 1 || member > COOP_MAX_MEMBERS) return 0;
    *out = path_state[member];
    return 1;
}
int coop_set_direct_mode(int mode) {
    direct_sets++, direct_last = mode;
    return direct_ok && mode >= COOP_DIRECT_OFF && mode <= COOP_DIRECT_ON;
}
/* (progress sync, stubbed: its offer, acceptance, remedies and the pools' list, as host/oot_coop.c gives them) */
static CoopOffer sync_offer;
static int sync_has, sync_maker, resets;
static uint32_t accepted_token;
static char removed_key[32];
int hos_oot_coop_offer(CoopOffer *out) {
#ifdef COOP_MENU_REAL_ENGINE
    if (view_engine) return coop_sync_offer(view_engine, out, (uint64_t)clock_ms);
#endif
    *out = sync_offer;
    return sync_has;
}
int hos_oot_coop_presentation(CoopRules *rules, uint32_t *members) {
    CoopOffer offer;
    const int has = hos_oot_coop_offer(&offer);
    const int ok = has && (temporary ? offer.presence_accepted : offer.accepted);
    if (rules) *rules = ok ? offer.rules : (CoopRules){0};
    if (members) {
        *members = 0;
        for (int i = 0; ok && i < session.n; i++) *members |= 1u << session.member[i].id;
    }
    return ok;
}
int hos_oot_coop_presentation_wait(CoopRules *rules, uint32_t *members, uint32_t wait_ms) { (void)wait_ms; return hos_oot_coop_presentation(rules, members); }   /* (the fixture's lock is never busy) */
int hos_oot_coop_kit_token(char *out, size_t cap) {
    const int ok = temporary && sync_has && sync_offer.presence_accepted;
    snprintf(out, cap, "%s", ok ? "fixture-kit" : "");
    return ok;
}
int hos_oot_coop_kit_accept(const char *stamp, uint32_t token) {
    return temporary && sync_has && sync_offer.presence_accepted && stamp &&
           !strcmp(stamp, "fixture-kit") && token == sync_offer.token;
}
int hos_oot_coop_kit_check(uint32_t token, uint32_t epoch, uint32_t wait_ms, char *why, size_t cap) { (void)token; (void)epoch; (void)wait_ms; if (why && cap) why[0] = 0; return 0; }
int hos_oot_coop_pvp_enabled(void) { return 0; }
int hos_oot_coop_pvp_request(void) { return 0; }
void hos_oot_coop_pvp_cancel(void) {}
int hos_oot_coop_pvp_hud(char *out, size_t cap) { (void)out; (void)cap; return 0; }
int rx_option(int id, int otherwise) { (void)id; return otherwise; }
int hos_oot_coop_accept(uint32_t token) { accepted_token = token; return !temporary && sync_has && token == sync_offer.token; }
int hos_oot_coop_presence_accept(uint32_t token) {
    accepted_token = token; return temporary && sync_has && token == sync_offer.token;
}
int hos_oot_coop_is_maker(void) {
#ifdef COOP_MENU_REAL_ENGINE
    if (view_engine) return coop_sync_is_maker(view_engine);
#endif
    return sync_maker;
}
int hos_oot_coop_reset_pools(void) { resets++; return sync_maker; }
int hos_oot_coop_remove_key(const char *key) { snprintf(removed_key, sizeof removed_key, "%s", key); return sync_maker; }
int hos_oot_coop_rules_changed(void) { return sync_maker; }
static int travel_asks, travel_member;
static char travel_key[24];
int hos_oot_coop_warp_ask(int member, const char *key) {
    travel_asks++, travel_member = member;
    snprintf(travel_key, sizeof travel_key, "%s", key ? key : "");
    return member == 2 && key && *key;
}
void hos_oot_coop_warp_note(char *out, size_t cap) { snprintf(out, cap, "Travel refused"); }
int hos_oot_coop_contributors(CoopContributor *out, int max) {
#ifdef COOP_MENU_REAL_ENGINE
    if (view_engine) return coop_sync_contributors(view_engine, out, max);
#endif
    if (max < 1) return 0;
    memset(out, 0, sizeof *out);
    out->self = 1, out->member = 2;
    snprintf(out->key, sizeof out->key, "4be1-07d2-9a3f-c615");
    return 1;
}
#ifdef COOP_MENU_REAL_ENGINE
typedef struct { CoopSync *peer[3]; int sender, count; } CharterLink;
static int charter_send(int to, uint8_t kind, const uint8_t *bytes, size_t n, void *user) {
    CharterLink *link = user;
    for (int i = 0; i < link->count; i++)
        if (i != link->sender && (!to || to == i + 1))
            coop_sync_receive(link->peer[i], link->sender + 1, kind, bytes, n, (uint64_t)clock_ms);
    return 1;
}
static void charter_pump(CharterLink *link) {
    for (int tick = 0; tick < 60; tick++) {
        clock_ms += 100;
        for (link->sender = 0; link->sender < link->count; link->sender++)
            coop_sync_tick(link->peer[link->sender], (uint64_t)clock_ms, charter_send, link);
    }
}
static void maker_accept(CoopSync *maker) {
    CoopOffer offer;
    CHECK(coop_sync_offer(maker, &offer, (uint64_t)clock_ms) && coop_sync_accept(maker, offer.token));
}
/* Real signed traffic, real offers, real host view. The reader is admitted first, so its own displayed key is stable
   while the maker later admits an already-visible third player. No view fields or charter bytes are synthesized. */
void coop_test_charter_views(MkwVkCoopView *before, MkwVkCoopView *after, const char *kind) {
    const int ids[] = {1, 2, 3};
    const uint64_t sessions[] = {101, 202, 303};
    const char *names[] = {"Maker", "Reader", "New player"};
    CharterLink link = {{NULL, NULL, NULL}, 0, 2};
    CoopRules rules;
    coop_rules_default(&rules);
    clock_ms = 1000;
    for (int i = 0; i < 3; i++) {
        link.peer[i] = coop_sync_new((uint64_t)i + 1, 77);
        CHECK(link.peer[i]);
        uint8_t seed[32] = {0};
        seed[0] = (uint8_t)(i + 1);
        coop_sync_seed(link.peer[i], seed);
        coop_sync_name(link.peer[i], names[i]);
        coop_sync_settings(link.peer[i], &rules, i == 0);
        if (i < 2) coop_sync_room(link.peer[i], "CONSENT", i + 1, ids, sessions, 2, 1, (uint64_t)clock_ms);
    }
    charter_pump(&link);
    maker_accept(link.peer[0]);
    charter_pump(&link);   /* the reader's identity is already admitted before the third player arrives */
    link.count = 3;
    for (int i = 0; i < 3; i++)
        coop_sync_room(link.peer[i], "CONSENT", i + 1, ids, sessions, 3, 1, (uint64_t)clock_ms);
    charter_pump(&link);   /* everyone sees all three identities, but the third is not yet admitted */
    const int later = !strcmp(kind, "removal") || !strcmp(kind, "pools") || !strcmp(kind, "charter-rules");
    if (later) {
        maker_accept(link.peer[0]);
        charter_pump(&link);
    }
    session = (CoopView){.state = COOP_JOINED, .self = 2, .maker = 1, .n = 3};
    snprintf(session.code, sizeof session.code, "CONSENT");
    for (int i = 0; i < 3; i++) {
        session.member[i].id = ids[i], session.member[i].session = sessions[i];
        snprintf(session.member[i].name, sizeof session.member[i].name, "%s", names[i]);
    }
    view_engine = link.peer[1];
    hos_coop_menu_view(before);
    CHECK(before->member[1].self && before->member[1].key[0]);
    if (!later) maker_accept(link.peer[0]);
    if (!strcmp(kind, "admission-rules") || !strcmp(kind, "charter-rules")) {
        CHECK(coop_feature_set(&rules, 249, 17));
        coop_sync_settings(link.peer[0], &rules, 1);
    }
    if (!strcmp(kind, "pools") || !strcmp(kind, "admission-pools")) CHECK(coop_sync_reset_pools(link.peer[0]));
    if (!strcmp(kind, "removal")) CHECK(coop_sync_remove(link.peer[0], 3));
    charter_pump(&link);
    hos_coop_menu_view(after);
    CHECK(before->n == after->n && !memcmp(before->member, after->member, sizeof before->member));
    CHECK(!strcmp(before->maker_key, after->maker_key));
    CHECK(!memcmp(before->category, after->category, sizeof before->category));
    printf("signed %s: epoch %u -> %u; token %s; roster/names/keys/maker/categories unchanged\n",
           kind, before->rules_epoch, after->rules_epoch, before->offer == after->offer ? "unchanged" : "changed");
    view_engine = NULL;
    for (int i = 0; i < 3; i++) coop_sync_free(link.peer[i]);
}
#endif
static void real(void) {
    MkwVkCoopView v;
    hos_coop_menu_view(&v);
    CHECK(v.state == HOS_COOP_STATE_OFF && v.n == 0 && v.offer == 0);
    /* (the saved name and relay at the start: kept, nothing switched on) */
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_NAME, "Malon", 0) && hos_coop_menu_command(HOS_COOP_CMD_SERVER, "", 0) && configures == 0);
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_SERVER, "relay host", 1) && configures == 0);   /* (not an address: refused) */
    /* (a field emptied: the options file's, as coop_init takes it) */
    ini_server = "relay.example.org";
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_JOIN, "not a secret", 0) && configures == 0 && commands == 0);
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_JOIN, "k7xg2m rtb9dh-w4pz5n", 0));
    CHECK(configures == 1 && last_on == 1 && !strcmp(last_name, "Malon") && !strcmp(last_server, "relay.example.org"));
    CHECK(commands == 1 && last_cmd == COOP_CMD_JOIN && !strcmp(last_secret, "K7XG2MRTB9DHW4PZ5N"));
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_SERVER, "10.0.0.2:24680", 1) && configures == 2 && !strcmp(last_server, "10.0.0.2:24680"));
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_NAME, "Talon", 0) && configures == 2);   /* (0: kept, a running session left alone) */
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_MAKE, NULL, 0) && configures == 3 && !strcmp(last_name, "Talon") && last_cmd == COOP_CMD_CREATE &&
          !strcmp(last_secret, "(null)"));
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_LEAVE, NULL, 0) && last_cmd == COOP_CMD_LEAVE && configures == 3);
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_ACCEPT, NULL, 5));   /* (progress sync has no offer) */
    /* (the room as the tab gets it) */
    session.state = COOP_JOINED, session.self = 2, session.maker = 1, session.n = 2, session.ping_ms = 31, session.version = 9;
    snprintf(session.code, sizeof session.code, "K7XG2M-RTB9DH-W4PZ5N");
    snprintf(session.status, sizeof session.status, "in the room");
    session.member[0].id = 1, snprintf(session.member[0].name, sizeof session.member[0].name, "Malon");
    session.member[1].id = 2, session.member[1].away = 1, snprintf(session.member[1].name, sizeof session.member[1].name, "Talon");
    hos_coop_menu_view(&v);
    CHECK(v.state == HOS_COOP_STATE_JOINED && v.n == 2 && v.ping_ms == 31 && v.version == 9 && !strcmp(v.code, "K7XG2M-RTB9DH-W4PZ5N"));
    CHECK(v.member[0].maker && !v.member[0].self && v.member[1].self && !v.member[1].maker && v.member[1].away);
    CHECK(!strcmp(v.member[0].name, "Malon") && !v.member[0].key[0] && !v.offer && !strcmp(v.status, "in the room"));
    CHECK(!strcmp(v.member[1].key, "4be1-07d2-9a3f-c615") && !v.remedies);   /* (its own key, from the pools' list) */
    /* (progress sync's offer: the others' keys, the token to accept, accepted, the maker's remedies) */
    sync_has = 1, sync_offer.token = 77, sync_offer.n = 1, sync_offer.member[0].id = 1;
    snprintf(sync_offer.member[0].key, sizeof sync_offer.member[0].key, "a9e0-31c7-6d58-f2b4");
    hos_coop_menu_view(&v);
    CHECK(v.offer == 77 && !v.accepted && !v.terms && !strcmp(v.member[0].key, "a9e0-31c7-6d58-f2b4") && !v.member[0].accepted);
    /* (the path layer's word for a member: not for one this player has not accepted, even when the layer has a state for it) */
    path_valid = 1, path_state[1].state = COOP_PATH_DIRECT, path_state[2].state = COOP_PATH_DIRECT;
    hos_coop_menu_view(&v);
    CHECK(!v.member[0].accepted && v.member[0].path == HOS_COOP_PATH_NONE && v.member[1].path == HOS_COOP_PATH_NONE);
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_ACCEPT, NULL, 78) && hos_coop_menu_command(HOS_COOP_CMD_ACCEPT, NULL, 77) && accepted_token == 77);
    sync_offer.accepted = 1, sync_offer.terms = 4242, sync_maker = 1;
    hos_coop_menu_view(&v);
    CHECK(v.accepted && v.terms == 4242 && v.member[0].accepted && !v.member[1].accepted && v.remedies);
    {   /* (a newcomer waits: the offer is not accepted as a whole, the friend this player accepted still shows accepted, the newcomer does not) */
        const CoopOffer whole = sync_offer;
        session.n = 3, session.member[2].id = 3, snprintf(session.member[2].name, sizeof session.member[2].name, "Zelda");
        sync_offer.accepted = 0, sync_offer.n = 2, sync_offer.member[0].accepted = 1, sync_offer.member[1].id = 3, sync_offer.member[1].heard = 1;
        snprintf(sync_offer.member[1].key, sizeof sync_offer.member[1].key, "7c1d-e842-3b90-a5f6");
        hos_coop_menu_view(&v);
        CHECK(v.n == 3 && !v.accepted && v.terms == 4242 && v.offer == 77 && v.member[0].accepted && !v.member[2].accepted && !strcmp(v.member[2].key, "7c1d-e842-3b90-a5f6"));
        sync_has = 0, sync_offer.token = 0;   /* (a member in its first seconds: no offer to show, the terms are the same) */
        hos_coop_menu_view(&v);
        CHECK(!v.offer && !v.accepted && v.terms == 4242 && v.member[0].accepted);
        sync_has = 1, sync_offer.token = 77;
        sync_offer.terms = 0;   /* (the terms not accepted: none, whatever the members say) */
        hos_coop_menu_view(&v);
        CHECK(!v.terms);
        sync_offer.terms = 4242;
        sync_offer.member[0].accepted = 0;   /* (and a friend that was not accepted individually is not, whatever the others are) */
        hos_coop_menu_view(&v);
        CHECK(!v.member[0].accepted && !v.member[2].accepted);
        session.n = 2, sync_offer = whole;
        hos_coop_menu_view(&v);
        CHECK(v.accepted && v.member[0].accepted);
    }
    {   /* (accepted: the state of the pair, by words: found or not found, being looked for or tried, waiting is the relay's) */
        static const struct { int state, tag; } map[] = {
            {COOP_PATH_RELAY, HOS_COOP_PATH_RELAY},     {COOP_PATH_GATHER, HOS_COOP_PATH_CHECKING}, {COOP_PATH_CHECK, HOS_COOP_PATH_CHECKING},
            {COOP_PATH_DIRECT, HOS_COOP_PATH_DIRECT},   {COOP_PATH_WAIT, HOS_COOP_PATH_RELAY},      {COOP_PATH_SUSPECT, HOS_COOP_PATH_CHECKING},
            {COOP_PATH_SUSPECT + 1, HOS_COOP_PATH_NONE}, {-1, HOS_COOP_PATH_NONE}};
        for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) {
            path_state[1].state = map[i].state, path_state[2].state = COOP_PATH_DIRECT;
            hos_coop_menu_view(&v);
            CHECK(v.member[0].accepted && v.member[0].path == map[i].tag);
            CHECK(v.member[1].self && v.member[1].path == HOS_COOP_PATH_NONE);   /* (yourself: no pair) */
        }
        path_state[1].state = COOP_PATH_DIRECT, path_valid = 0;   /* (no path layer, or none in this room: coop_direct is off, no backend is linked) */
        hos_coop_menu_view(&v);
        CHECK(v.member[0].accepted && v.member[0].path == HOS_COOP_PATH_NONE);
        path_valid = 1;
        hos_coop_menu_view(&v);
        CHECK(v.member[0].path == HOS_COOP_PATH_DIRECT);
        path_valid = 0;
    }
    incompatible_member = 1; hos_coop_menu_view(&v); CHECK(v.member[0].pos_incompatible && !v.member[1].pos_incompatible);
    incompatible_member = 0;
    {   /* (a member whose co-op version is not this game's: the tab says who and what to do, in two lines) */
        session.member[0].compat = COOP_COMPAT_OLDER, session.member[0].build_version = 1;
        snprintf(session.member[0].build, sizeof session.member[0].build, "r18");
        hos_coop_menu_view(&v);
        CHECK(!strcmp(v.status, "Malon uses an older co-op version (r18).") && !strcmp(v.save_note, "Both players need the same Longshot test build; ask them to update."));
        CHECK(strlen(v.status) <= 72 && strlen(v.save_note) <= 72);
        session.member[0].compat = COOP_COMPAT_NEWER;
        snprintf(session.member[0].build, sizeof session.member[0].build, "r19");
        hos_coop_menu_view(&v);
        CHECK(!strcmp(v.status, "Malon uses a newer co-op version (r19).") && !strcmp(v.save_note, "Both players need the same Longshot test build; update your game."));
        session.member[0].compat = COOP_COMPAT_NONE, session.member[0].build[0] = 0;
        hos_coop_menu_view(&v);
        CHECK(!strcmp(v.status, "Malon uses an older co-op version (r17 or earlier).") && !strcmp(v.save_note, "Both players need the same Longshot test build; ask them to update."));
        /* (the note line is a temporary copy's own when it has one: the status still says who) */
        temporary = 1;
        hos_coop_menu_view(&v);
        CHECK(!strcmp(v.status, "Malon uses an older co-op version (r17 or earlier).") && !strcmp(v.save_note, "Temporary copy"));
        temporary = 0;
        /* (a member that plays with other mods than this game: the session's words say who has which, in the same two lines) */
        session.member[0].compat = COOP_COMPAT_MODS;
        snprintf(session.member[0].mods_line1, sizeof session.member[0].mods_line1, "Malon has \"Clawshot-seed-17\"; you have \"Clawshot-seed-16\".");
        snprintf(session.member[0].mods_line2, sizeof session.member[0].mods_line2, "Both players need exactly the same mods, files included.");
        hos_coop_menu_view(&v);
        CHECK(!strcmp(v.status, "Malon has \"Clawshot-seed-17\"; you have \"Clawshot-seed-16\".") && !strcmp(v.save_note, "Both players need exactly the same mods, files included."));
        CHECK(strlen(v.status) <= 72 && strlen(v.save_note) <= 72);
        temporary = 1;
        hos_coop_menu_view(&v);
        CHECK(!strcmp(v.status, "Malon has \"Clawshot-seed-17\"; you have \"Clawshot-seed-16\".") && !strcmp(v.save_note, "Temporary copy"));
        temporary = 0;
        session.member[0].mods_line1[0] = session.member[0].mods_line2[0] = 0;   /* (a refusal with no words made: the plain ones, never an empty line) */
        hos_coop_menu_view(&v);
        CHECK(v.status[0] && v.save_note[0]);
        /* (one that matches, or has no verdict yet: the session's own words) */
        session.member[0].compat = COOP_COMPAT_SAME;
        hos_coop_menu_view(&v);
        CHECK(!strcmp(v.status, "in the room") && !v.save_note[0]);
        session.member[0].compat = COOP_COMPAT_PENDING;
        hos_coop_menu_view(&v);
        CHECK(!strcmp(v.status, "in the room") && !v.save_note[0]);
        session.member[0].compat = COOP_COMPAT_SAME;
    }
    temporary = 1;
    hos_coop_menu_view(&v);
    CHECK(v.temporary_save && !v.accepted && !v.member[0].accepted);
    sync_offer.presence_accepted = 1;
    hos_coop_menu_view(&v);
    CHECK(v.accepted && v.member[0].accepted);
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_PRESENCE_ACCEPT, NULL, 77) && accepted_token == 77);
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_ACCEPT, NULL, 77));
    CHECK(!strcmp(v.kit_token, "fixture-kit") && hos_coop_menu_command(HOS_COOP_CMD_KIT_ACCEPT, v.kit_token, 77));
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_KIT_ACCEPT, "stale-copy", 77));
    temporary = 0; sync_offer.presence_accepted = 0;
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_REMOVE, "a9e0-31c7-6d58-f2b4", 0) && !strcmp(removed_key, "a9e0-31c7-6d58-f2b4"));
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_REMOVE, "", 0) && hos_coop_menu_command(HOS_COOP_CMD_RESET_POOLS, NULL, 0) && resets == 1);
    session.state = COOP_LEFT, session.n = 0;   /* (out of the room: progress sync is not asked) */
    hos_coop_menu_view(&v);
    CHECK(!v.offer && !v.remedies && v.n == 0);
    /* (Make with HOS_COOP_ROOM in the environment: that room, as a test session's second game knows it) */
    set_env("HOS_COOP_ROOM", "k7xg2m rtb9dh w4pz5n");
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_MAKE, NULL, 0) && last_cmd == COOP_CMD_CREATE && !strcmp(last_secret, "K7XG2MRTB9DHW4PZ5N"));
    set_env("HOS_COOP_ROOM", NULL);
    session.state = COOP_JOINED;
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_TEMP_SAVE, NULL, 0) && !profile_asks);
    temporary = 1;
    hos_coop_menu_view(&v);
    CHECK(v.temporary_save && !strcmp(v.save_note, "Temporary copy"));
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_DUEL_READY, "old terms", 3));
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_TEMP_SAVE, NULL, 0) && profile_asks == 1 && session.state == COOP_OFF);
    temporary = 0;
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_GO_FRIEND, "1111-2222-3333-4444", 2));
    CHECK(travel_asks == 1 && travel_member == 2 && !strcmp(travel_key, "1111-2222-3333-4444"));
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_GO_FRIEND, "x", 0) &&
          !hos_coop_menu_command(HOS_COOP_CMD_GO_FRIEND, "x", 9) && travel_asks == 1);
    /* (the Direct connections row: the session follows at once, with the mode the row came to; a number that is no mode never reaches it) */
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_DIRECT, NULL, COOP_DIRECT_PROBE) && direct_sets == 1 && direct_last == COOP_DIRECT_PROBE);
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_DIRECT, NULL, COOP_DIRECT_ON) && direct_sets == 2 && direct_last == COOP_DIRECT_ON);
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_DIRECT, NULL, COOP_DIRECT_OFF) && direct_sets == 3 && direct_last == COOP_DIRECT_OFF);
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_DIRECT, NULL, 3) && !hos_coop_menu_command(HOS_COOP_CMD_DIRECT, NULL, 0xffffffffu) && direct_sets == 3);
    direct_ok = 0;   /* (HOS_COOP_DIRECT in the environment holds the setting for the run: the session says no) */
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_DIRECT, NULL, COOP_DIRECT_ON) && direct_sets == 4);
    direct_ok = 1;
    hos_coop_menu_view(&v); CHECK(!strcmp(v.travel_note, "Travel refused"));
    puts("PASS: the tab's commands reach the session and progress sync; its view of the room");
}
static void demo(void) {
    MkwVkCoopView v;
    clock_ms = 1000;
    hos_coop_menu_view(&v);
    CHECK(v.state == HOS_COOP_STATE_OFF && strstr(v.status, "made-up"));
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_LEAVE, NULL, 0) && !hos_coop_menu_command(HOS_COOP_CMD_JOIN, "nope", 0));
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_NAME, "Link", 1) && hos_coop_menu_command(HOS_COOP_CMD_MAKE, NULL, 0));
    hos_coop_menu_view(&v);
    CHECK(v.state == HOS_COOP_STATE_CONNECTING && strlen(v.code) == 20 && v.code[6] == '-' && v.n == 0);
    const uint32_t was = v.version;
    clock_ms += 1300;   /* (in the room: the maker, alone) */
    hos_coop_menu_view(&v);
    CHECK(v.state == HOS_COOP_STATE_JOINED && v.version != was && v.n == 1 && v.member[0].self && v.member[0].maker && v.member[0].key[0]);
    CHECK(!strcmp(v.name, "Link") && !strcmp(v.member[0].name, "Link") && !v.offer);
    clock_ms += 2000;   /* (Saria, not identified yet: no offer) */
    hos_coop_menu_view(&v);
    CHECK(v.n == 2 && !v.member[1].key[0] && v.unidentified && !v.offer);
    clock_ms += 3000;   /* (her key, Darunia's; the room offered) */
    hos_coop_menu_view(&v);
    CHECK(v.n == 3 && v.member[1].key[0] && v.member[2].key[0] && !v.unidentified && v.offer && !v.accepted && !v.member[2].away);
    clock_ms += 3500;
    hos_coop_menu_view(&v);
    CHECK(v.member[2].away);
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_ACCEPT, NULL, v.offer + 1));   /* (another offer's number) */
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_ACCEPT, NULL, v.offer));
    hos_coop_menu_view(&v);
    CHECK(v.accepted && v.member[1].accepted && v.member[2].accepted && !v.member[0].accepted);
    CHECK(v.remedies && hos_coop_menu_command(HOS_COOP_CMD_REMOVE, v.member[2].key, 0) && !hos_coop_menu_command(HOS_COOP_CMD_REMOVE, "nope", 0));
    hos_coop_menu_view(&v);
    CHECK(v.n == 2 && strcmp(v.member[1].name, "Darunia") && hos_coop_menu_command(HOS_COOP_CMD_RESET_POOLS, NULL, 0));
    CHECK(!hos_coop_menu_command(HOS_COOP_CMD_ACCEPT, NULL, v.offer) && !hos_coop_menu_command(HOS_COOP_CMD_MAKE, NULL, 0));
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_LEAVE, NULL, 0));
    hos_coop_menu_view(&v);
    CHECK(v.state == HOS_COOP_STATE_LEFT && v.n == 0 && !v.code[0] && !v.offer);
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_JOIN, "k7xg2m-rtb9dh-w4pz5n", 0));   /* (third in Malon's room, offered at once) */
    clock_ms += 1300;
    hos_coop_menu_view(&v);
    CHECK(v.state == HOS_COOP_STATE_JOINED && v.n == 3 && v.member[0].maker && !v.member[0].self && v.member[2].self && v.offer);
    CHECK(!strcmp(v.code, "K7XG2M-RTB9DH-W4PZ5N"));
    CHECK(configures == 0 && commands == 0);   /* (the session never asked) */
    CHECK(hos_coop_menu_command(HOS_COOP_CMD_DIRECT, NULL, COOP_DIRECT_PROBE) && direct_sets == 0);   /* (taken, and the session is no part of it) */
    puts("PASS: HOS_COOP_DEMO=1's made-up room through its states, the session never started");
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "demo")) demo();
    else real();
    return 0;
}
'''

RULES_FIXTURE = r'''#include <stdio.h>
#include <string.h>
#include "coop_proto.h"
#include "coop_state.h"
/* (a Room rules row as the source has it: the options file's key, its range and step, its default) */
static const struct { const char *key; int lo, hi, step, def; } row[] = {
@@TABLE@@
};
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s (category %d)\n", __LINE__, #x, c); return 1; } } while (0)
int main(void) {
    CoopRules d;
    coop_rules_default(&d);
    int c = -1;
    CHECK(sizeof row / sizeof *row == COOP_CAT_N);
    for (c = 0; c < COOP_CAT_N; c++) {
        char key[32];
        snprintf(key, sizeof key, "coop_%s", coop_cat_name(c));
        CHECK(!strcmp(row[c].key, key));                                   /* (what host/oot_coop.c read_rules asks the file for) */
        CHECK(row[c].lo == COOP_MODE_OWN);
        CHECK(row[c].hi == (coop_cat_is_pool(c) ? COOP_MODE_POOL : COOP_MODE_SHARED));
        CHECK(row[c].step == row[c].hi - row[c].lo);                       /* (the two modes the category has, nothing between) */
        CHECK(row[c].def == d.mode[c]);                                    /* (a menu that saves leaves a room's rules the defaults) */
    }
    puts("PASS: the Room rules page's rows are the engine's categories, modes and defaults");
    return 0;
}
'''


def run(cmd, env=None):
    subprocess.run(cmd, check=True, env=env)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    p.add_argument("--cc", default="gcc")
    p.add_argument("--source-root", type=Path, default=ROOT,
                   help="production checkout; the fixture always comes from this test driver")
    charter_cases = ("admission", "removal", "pools", "charter-rules", "admission-rules", "admission-pools")
    p.add_argument("--menu-case", choices=("all", "members", "identity", "rules", "combined", "other", "rejected", "help", "footer", "presence", "direct", "texts", "advanced", "refused") + charter_cases,
                   default="all", help="run one menu regression; charter cases include the actual signed engine and host view")
    a = p.parse_args()
    root = a.source_root.resolve()
    menu = (root / "gpu/vk/vk_menu.cpp").read_text(encoding="utf-8")
    api = (root / "gpu/vk/vk_api.h").read_text(encoding="utf-8")
    backend = (root / "host/rx_backend.c").read_text(encoding="utf-8")
    draw = (root / "gpu/vk/vk_draw.h").read_text(encoding="utf-8")
    cache_api = re.search(r"^void pipeline_cache_save\([^;\n]*\);", draw, re.M)
    if not cache_api:
        raise SystemExit("FAIL: vk_draw.h: missing pipeline-cache save declaration")
    if "HOS_COOP_STATE_OFF" not in api:
        raise SystemExit("FAIL: vk_api.h: no Co-op tab's view (MkwVkCoopView)")
    api_cut = between(api, "enum { HOS_TEXT_KEY", "\n") + "\n" + between(api, "enum { HOS_COOP_STATE_OFF", "/* what the executable gives")
    api_cut += "\n" + "\n".join(re.search(r"enum \{\s*" + first + r".*?\};", api, re.S).group(0)
                                for first in ("HOS_SW_A", "HOS_KEY_MOVE_UP", "HOS_OPT_CHAT_FOCUS"))
    draw = block(menu, "void draw_options(ui::Ctx& c) {")
    coop_draw = block(menu, "void draw_coop_rows(")
    status = re.search(r"if \(const char\* line = (.*?)\)\n", coop_draw, re.S).group(1)
    help_text = re.findall(r"help_box\(c,.*?selr\.name, (.*?), hint,", draw, re.S)
    if len(help_text) != 2:
        raise SystemExit("FAIL: expected the narrow and wide help boxes in draw_options")
    # (Direct connections: the arrows' own wrap and the call that tells the host, as set_row has them: the fixture runs those lines)
    set_row = block(menu, "void set_row(")
    wraps = re.findall(r"^[ \t]*\*r\.value = v > r\.hi \? r\.lo : v < r\.lo \? r\.hi : v;.*$", set_row, re.M)
    hooks = re.findall(r"^[ \t]*if \(r\.value == &opts\.coop_direct\) coop_direct_apply\(\);.*$", set_row, re.M)
    if not wraps or len(hooks) != 1:
        raise SystemExit("FAIL: set_row: the arrows' wrap, and one call that tells the host the Direct connections row's new mode (coop_direct_apply)")
    if set_row.index("if (keep) save();") > set_row.index(hooks[0]):
        raise SystemExit("FAIL: set_row: the host is told before the file has the choice (a first start reads the file)")
    wrap, hook = wraps[-1], hooks[0]
    cut = {
        "@@API@@": api_cut,
        "@@PIPELINE_CACHE_API@@": cache_api.group(0),
        "@@MODEL@@": menu_model_prelude(),   # (Row.setting: a module's row, and what the prompts ask of it: #1633)
        "@@TABS@@": re.search(r"enum MenuTab \{.*?\};", menu, re.S).group(0),
        "@@ROW@@": block(menu, "struct Row {"),
        "@@TEXT@@": "\n".join([block(menu, "struct TextField {"), between(menu, "enum { kTextGoOn", "\n") + "\n",
                               block(menu, "int text_edit("), block(menu, "void text_set(")]),
        "@@RULES@@": between(menu, "const char* tx_rule_shared(int v)", "const char* tx_onoff(int v)"),
        "@@ROWS@@": between(menu, "    // (longshot) Co-op (host/coop_menu.c)", "};\n} // namespace core"),   # (the table's end: the Bug report row is a module's now, #1633)
        "@@PREVIEW@@": block(menu, "const char* tx_onoff(") + "\n" +
                       between(menu, "struct CoopTermRow {", "\nint cur_tab ="),
        "@@COOP@@": between(menu, "MkwVkCoopView coop_now{};", "// ---- the rows that take a restart"),
        "@@ROWMAP@@": block(menu, "int tab_row_to_global("),
        "@@APPLY@@": between(menu, "/// (longshot) Enter on the Co-op tab's Your name", "/// Custom output size: the Output"),
        "@@PRESS@@": between(menu, "/// (longshot) Enter (or a click) on a Co-op row", "// ---- (longshot) the Controls page"),
        "@@EDIT_PROMPTS@@": block(menu, "if (field && editing == field->field) {"),
        "@@PENDING@@": between(menu, "        // (Restart and Quit armed only", "        if (press[7] && confirm_selected)"),
        "@@RULES_BACK@@": re.search(r"^        if \(press\[5\] && cur_tab == TAB_RULES\).*$", menu, re.M).group(0),
        "@@TAB_AWAY@@": between(menu, "        // (the tabs: LB and RB", "        if (!tab_shown(cur_tab)) cur_tab = TAB_GRAPHICS;"),
        "@@CLOSED@@": block(block(menu, "void menu_tick() {"), "if (!now_open) {"),
        "@@STATUS@@": block(coop_draw, "static const char* const meaning[]") + "\n" +
                      re.search(r"const bool known = [^;]+;", coop_draw).group(0) + "\nreturn " + status + ";",
        "@@HELP_NARROW@@": help_text[0],
        "@@HELP_WIDE@@": help_text[1],
        "@@PROMPTS@@": between(draw, "    const bool confirms =", "    const float bar_top ="),
        "@@WRAP@@": wrap,
        "@@HOOK@@": hook,
    }
    source = MENU_FIXTURE
    for k, v in cut.items():
        source = source.replace(k, v)
    with tempfile.TemporaryDirectory(prefix="menu-coop-") as tmp:
        tmp = Path(tmp)
        (tmp / "menu.cpp").write_text(source, encoding="utf-8")
        mono = root / "third_party" / "monocypher"
        real_engine = a.menu_case == "all" or a.menu_case in charter_cases
        objects = []
        if real_engine:
            (tmp / "host").mkdir()
            (tmp / "host" / "fixture.c").write_text(HOST_FIXTURE, encoding="utf-8")
            run([a.cc, "-std=c99", "-O1", "-w", "-c", str(mono / "monocypher.c"), "-o", str(tmp / "monocypher.o")])
            cflags = [a.cc, "-std=c11", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Werror",
                      "-I" + str(root / "host"), "-I" + str(mono)]
            sources = [(tmp / "host" / "fixture.c", ["-DCOOP_MENU_REAL_ENGINE=1", "-Dmain=coop_host_fixture_main"])]
            sources += [(root / "host" / name, []) for name in
                        ("coop_menu.c", "coop_state.c", "coop_proto.c", "coop_arena.c", "coop_duel.c", "coop_duel_menu.c")]
            for index, (path, defines) in enumerate(sources):
                obj = tmp / ("charter-%d.o" % index)
                run(cflags + defines + ["-c", str(path), "-o", str(obj)])
                objects.append(str(obj))
            objects.append(str(tmp / "monocypher.o"))
        run([a.cxx, "-std=c++20", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Werror",
             "-Wno-missing-field-initializers", "-I" + str(ROOT)] + (["-DCOOP_MENU_REAL_ENGINE=1"] if real_engine else []) +
            [str(tmp / "menu.cpp")] + objects + ["-o", str(tmp / "menu")] + ([] if os.name == "nt" else ["-lm"]))
        env = {k: v for k, v in os.environ.items() if not k.startswith("HOS_COOP")}
        run([str(tmp / "menu")] + ([a.menu_case] if a.menu_case != "all" else []), env=env)
        if a.menu_case != "all":
            return
        run([a.cc, "-std=c11", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Werror",
             "-I" + str(root / "host"), "-I" + str(mono), str(tmp / "host" / "fixture.c"),
             str(root / "host" / "coop_menu.c"), str(root / "host" / "coop_proto.c"),
             str(root / "host" / "coop_state.c"), str(root / "host" / "coop_arena.c"),
             str(root / "host" / "coop_duel.c"), str(root / "host" / "coop_duel_menu.c"),
             str(tmp / "monocypher.o"), "-o", str(tmp / "host_test")] + ([] if os.name == "nt" else ["-lm"]))
        run([str(tmp / "host_test")], env=env)
        run([str(tmp / "host_test"), "demo"], env=dict(env, HOS_COOP_DEMO="1"))
        # ---- the Room rules page against the engine: the rows as the source has them ----
        header = (root / "gpu/vk/vk_menu.h").read_text(encoding="utf-8")
        order = re.findall(r'\{&opts\.(\w+), "(\w+)"\}', between(menu, "} coop_options[] = {", "};"))
        for name in ("coop_labels", "coop_notices", "coop_direct", "coop_preset"):
            assert (name, name) in order
            order.remove((name, name))  # local display choices are not signed progress categories (the Preset is what the rows add up to: coop_presets.h)
        if len(order) != 8 or order[0] != ("coop", "coop"):
            raise SystemExit("FAIL: vk_menu.cpp: coop_options is not co-op at the start and the seven rules")
        table = []
        for field, key in order[1:]:
            r = re.search(r'\{TAB_RULES, "[^"]+", &opts\.%s, (\d+), (\d+), (\d+), tx_rule_(?:shared|pool),' % field, menu)
            default = re.search(r"\b%s = (\d+)[,;]" % field, header)
            if not (r and default):
                raise SystemExit("FAIL: the Room rules page has no row or default for " + field)
            table.append('    {"%s", %s, %s, %s, %s},' % (key, *r.groups(), default.group(1)))
        (tmp / "rules.c").write_text(RULES_FIXTURE.replace("@@TABLE@@", "\n".join(table)), encoding="utf-8")
        run([a.cc, "-std=c11", "-D_CRT_SECURE_NO_WARNINGS", "-Wall", "-Wextra", "-Werror",
             "-I" + str(root / "host"), "-I" + str(mono), str(tmp / "rules.c"), str(root / "host" / "coop_state.c"),
             str(root / "host" / "coop_proto.c"), str(tmp / "monocypher.o"), "-o", str(tmp / "rules")])
        run([str(tmp / "rules")])

    # ---- the wiring ----
    version = int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1))
    host_struct = between(api, "typedef struct MkwVkHost {", "} MkwVkHost;")
    members = [l.strip() for l in host_struct.splitlines() if l.strip().endswith(");") and "(*" in l]
    # (the settings path, main's four playback callbacks (interface 24, appended after it), main's microphone test (interface 25), main's performance summary (26), frame trace (27),
    # out-of-memory (28), fullscreen monitor (29) and opt-in performance sample callbacks (30: the performance summary's pose, perf_tracking), main's later callbacks (31..34:
    # the Rumble test, the NFC tags and their scan, the A/B's frame side), main's Mods tab (35), then the combined co-op callbacks and, last, down but not out's HUD)
    if members[-34:] != ["const char *(*options_path)(void);", "int (*audio_output_count)(void);",
                         "int (*audio_output_info)(int index, char *id, int id_capacity, char *name, int name_capacity);",
                         "void (*audio_output_select)(const char *id);", "int (*audio_output_state)(void);",
                         "int (*mic_test)(int enabled, int gain, int *levels);",
                         "const char *(*perf_info)(char *map, int cap, int64_t movie[5], float pose[5], int *has_pose);",
                         "int (*main_thread_times)(int64_t out[3]);",
                         "void (*out_of_memory)(const char *what);",
                         "int (*monitor_count)(void);",
                         "int (*monitor_info)(int index, struct MkwVkMonitor *out);",
                         "void (*monitor_select)(const char *id);",
                         "void (*perf_tracking)(int enabled);",
                         "void (*rumble_test)(void);",
                         "int (*nfc_count)(void);",
                         "const char *(*nfc_name)(int index);",
                         "int (*nfc_tap)(int index);",
                         "int (*nfc_state)(void);",
                         "const char *(*nfc_dir)(void);",
                         "int (*nfc_scan)(int start);",
                         "const char *(*nfc_scan_name)(void);",
                         "int (*ab_frame)(int64_t from_ns, int64_t to_ns);",
                         "int (*mod_info)(int i, const char **name, const char **detail, const char **note, int *enabled);",
                         "void (*mod_edit)(int i, int op);",
                         "uint64_t (*mods_changed)(void);",
                         "int (*cheat_info)(int i, const char **name, const char **mod, const char **note, int *kind, int *on);",
                         "void (*cheat_set)(int i, int on);",
                         "void (*coop_view)(MkwVkCoopView *out);",
                         "int (*coop_command)(int cmd, const char *text, uint32_t number);",
                         "int (*coop_feature)(int index, MkwVkCoopFeature *out);",
                         "int (*coop_overlay)(MkwVkCoopOverlay *out, int labels);",
                         "int (*coop_feed)(MkwVkCoopFeed *out);",
                         "int (*coop_chat)(int command, const char *text, uint32_t number);",
                         "int (*coop_downed_hud)(MkwVkCoopDownedHud *out);"]:
        raise SystemExit("FAIL: vk_api.h: combined co-op callbacks must follow the playback callbacks, the microphone test and main's performance, out-of-memory, monitor, opt-in performance sample, Rumble test, NFC and A/B callbacks, which follow options_path, in host initializer order")
    if version != 40:
        raise SystemExit("FAIL: vk_api.h: the co-op members (the tab's view and commands, the members' path tag and HOS_COOP_CMD_DIRECT, the version gate's notice kind, "
                         "the view's terms number, the mark's cutscene label HOS_COOP_MARK_EVENT) are one interface number, API 40")
    need(backend, r"host_take_text, hos_options_file,\s*hos_audio_output_count, hos_audio_output_info, hos_audio_output_select, hos_audio_output_state,\s*hos_mic_test, hos_perf_info, host_main_thread_times, host_out_of_memory,\s*hos_monitor_count, hos_monitor_info, hos_monitor_select, hos_perf_tracking,\s*hos_sdl_rumble_test,\s*hos_nfc_count, hos_nfc_name, hos_nfc_tap, hos_nfc_state, hos_nfc_dir, hos_nfc_scan, hos_nfc_scan_name,\s*hos_ab_frame,[^\n]*\n\s*hos_mod_info, hos_mod_edit, hos_mods_changed, hos_cheat_info, hos_cheat_set,\s*hos_coop_menu_view, hos_coop_menu_command, hos_coop_menu_feature,\s*hos_coop_overlay_snapshot,\s*hos_coop_feed, hos_coop_chat_command,\s*hos_coop_downed_hud,\s*\};",
         "rx_backend.c: vk_host does not end with the Mods tab's functions, the combined co-op callbacks and then down but not out's HUD")
    need(menu, r"TAB_NFC = 4,[^\n]*\n\s*TAB_MODS = 5,[^\n]*\n\s*TAB_DEBUG = 6,[^\n]*\n\s*TAB_COOP = 7,[^\n]*\n\s*TAB_COUNT = 8,", "vk_menu.cpp: the Co-op tab is not the strip's last")
    need(menu, r'tab_titles\[TAB_COUNT\] = \{"Graphics", "Audio", "Gameplay", "Controls", "NFC", "Mods", "Debug", "Co-op"\}', "vk_menu.cpp: no Co-op title")
    slots = re.search(r"int scrolled_to\[TAB_RULES \+ 1\] = \{([^}]*)\}", menu).group(1)
    if slots.count("-1") != 12:
        raise SystemExit("FAIL: vk_menu.cpp: scrolled_to does not start every slot at -1 (TAB_RULES + 1 = 12 of them)")
    need(menu, r"TAB_FPS_DEV = TAB_MOTION \+ 1,[^\n]*\n\s*TAB_PAGE = TAB_FPS_DEV \+ 1,[^\n]*\n\s*TAB_RULES = TAB_PAGE \+ 1\b", "vk_menu.cpp: the Room rules page has no slot of its own")
    for call in ("key == row_key(r, ini_key(r))", 'fprintf(f, "%s=%d\\n", row_key(r, ini_key(r)), saved_value(r.value))'):
        if call not in block(menu, "void save() {"):
            raise SystemExit("FAIL: save: a Room rules row is not written under the key host/oot_coop.c reads")
    need(block(menu, "void menu_init() {"), r"if \(coop_option_line\(line, eq \+ 1\)\) continue;[^\n]*\n\s*for \(Row& r : rows\) \{",
         "menu_init: a Room rules row is not read by its key")
    need(block(menu, "bool coop_option_line("), r'if \(!strcmp\(key, row_key\(r, ""\)\)\) \*r\.value = std::min\(std::max\(atoi\(text\), r\.lo\), r\.hi\);',
         "coop_option_line: a Room rules row's value is not taken from its key's line")
    # (the control bridge, docs/dev/reference/control-bridge.md, finds and names a setting by its key in the options file: a Room rules row's too)
    if 'snprintf(out->key, sizeof out->key, "%s", row_key(r, ini_key(r)));' not in block(menu, "void bridge_fill(") or \
            "!strcmp(row_key(menu_row(i), ini_key(menu_row(i))), key)" not in block(menu, "int menu_setting_set("):
        raise SystemExit("FAIL: the control bridge does not name and find a Room rules row by its key (coop_keys, ...)")
    need(block(menu, "void bridge_fill("), r"static_assert\(sizeof tabs / sizeof tabs\[0\] == TAB_RULES \+ 1",
         "bridge_fill: the control bridge has no tab name for the Co-op tab and the Room rules page")
    need(menu, r'\{TAB_RULES, "Co-op at start", &opts\.coop, 0, 1, 1, tx_onoff,', "vk_menu.cpp: no Co-op at start row")
    need(block(menu, "bool row_shown(int i) {"), r"\(rows\[i\]\.tab != TAB_COOP \|\| coop_row_shown\(rows\[i\], coop_now\)\)",
         "row_shown: the Co-op tab's rows do not follow the room")
    need(menu, r'\{"Your name", &coop_name_field, coop_name_apply\},\s*\{"Relay", &coop_relay_field, coop_relay_apply\},\s*'
               r'\{"Join a room", &coop_join_field, coop_join_apply\}\};', "vk_menu.cpp: the Co-op tab's fields are not text fields")
    tick = block(menu, "void menu_tick() {")
    need(tick, r"if \(open_now\.load\(\)\) coop_refresh\(&changed\);", "menu_tick: the room is not read while the menu is open")
    need(tick, r'!strcmp\(key, "ROW"\) && next\[n\] == \':\'.*?if \(want == menu_row\(tab_row_to_global\(cur_tab, k\)\)\.name\) tab_selected\[cur_tab\] = k',
         "menu_tick: RX_VK_MENU_SCRIPT has no ROW:<name> (a scripted session must choose Accept by name, not by counting rows)")
    if tick.index("else if (press[7] && coop_kind(r) >= 0) coop_press(r)") > tick.index("else if (press[7] && !r.value && can_bind())"):
        raise SystemExit("FAIL: menu_tick: the Co-op tab's rows would open the Controls page")
    need(tick, r"const bool reading_terms = pending && coop_kind\(\*pending\) == kCoopAccept && cur_tab == TAB_RULES;\s*"
               r"if \(pending && \(\(pending != &r && !reading_terms\) \|\| \(!mine && coop_kind\(\*pending\) < 0\)\)\)",
         "menu_tick: Accept must survive reading its terms, and Co-op confirmations must work without focus")
    need(tick, r"else if \(press\[7\] && coop_kind\(r\) == kCoopRules\) cur_tab = TAB_RULES, tab_selected\[TAB_RULES\] = 0, press\[7\] = false",
         "menu_tick: Room rules does not open its page on confirm")
    if tick.index("coop_kind(r) == kCoopRules) cur_tab = TAB_RULES") > tick.index("else if (press[7] && coop_kind(r) >= 0) coop_press(r)"):
        raise SystemExit("FAIL: menu_tick: Room rules would be pressed as a room action")
    need(tick, r"if \(press\[5\] && cur_tab == TAB_RULES\) cur_tab = TAB_COOP, press\[5\] = false", "menu_tick: back does not leave the Room rules page")
    need(tick, r"if \(\(tab_left \|\| tab_right\) && cur_tab == TAB_RULES\) cur_tab = TAB_COOP;", "menu_tick: the tabs' keys from the Room rules page index past the strip")
    need(block(menu, "void menu_init() {"), r"if \(opts\.coop_keys == 1\) opts\.coop_keys = 2;\s*if \(opts\.coop_rupees == 1\) opts\.coop_rupees = 0;\s*"
         r"if \(opts\.coop_ammo == 1\) opts\.coop_ammo = 0;", "menu_init: a mode a pool row does not have is shown and saved as it is")
    need(block(menu, "void save() {"), r'key == "coop_name" \|\|\s*\(key == "coop_server" && coop_relay_whole\).*'
         r'fprintf\(f, "coop_name=%s\\n", coop_name_field\.text\).*fprintf\(f, "coop_server=%s\\n", coop_relay_field\.text\)',
         "save: longshot_options.ini's coop_name= and coop_server= (host/coop.c reads them at the start) are not the tab's")
    need(block(menu, "void menu_init() {"), r'!strcmp\(line, "coop_name"\) \|\| !strcmp\(line, "coop_server"\).*'
         r'host->coop_command\(HOS_COOP_CMD_NAME, coop_name_field\.text, 0\)', "menu_init: the saved name and relay are not read")
    need(block(menu, "void draw_options(ui::Ctx& c) {"), r"if \(cur_tab == TAB_COOP\) \{.*?draw_coop_rows\(", "draw_options: no Co-op layout")
    # ---- the Direct connections row and the members' path tags ----
    member_type = between(api, "typedef struct MkwVkCoopMember {", "} MkwVkCoopMember;")
    need(member_type, r"uint8_t pos_incompatible;[^\n]*\n\s*uint8_t path;", "vk_api.h: MkwVkCoopMember's path tag does not come last, after pos_incompatible")
    need(api, r"enum \{ HOS_COOP_PATH_NONE, HOS_COOP_PATH_RELAY, HOS_COOP_PATH_DIRECT, HOS_COOP_PATH_CHECKING \};", "vk_api.h: no HOS_COOP_PATH_* words for the tag")
    need(api, r"HOS_COOP_CMD_KIT_ACCEPT = 14,\s*(?:/\*(?:(?!\*/).)*\*/\s*)?HOS_COOP_CMD_DIRECT = 15 \};", "vk_api.h: HOS_COOP_CMD_DIRECT is not the command after the kit's")
    need(block(menu, "bool row_fixed("), r'value == &opts\.coop_direct && getenv\("HOS_COOP_DIRECT"\)',
         "row_fixed: HOS_COOP_DIRECT in the environment does not hold the Direct connections row (host/coop.c reads it over the file's)")
    need(block(menu, "void menu_init() {"), r'if \(const char\* e = getenv\("HOS_COOP_DIRECT"\)\) env_override\(&opts\.coop_direct, coop_direct_value\(e\)\);',
         "menu_init: the environment's HOS_COOP_DIRECT is not the row for this run (env_override: the file keeps the player's)")
    need(block(menu, "void save() {"), r'else if \(r\.value == &opts\.coop_direct\) \{[^}]*fprintf\(f, "coop_direct=%s\\n", coop_direct_word\(saved_value\(r\.value\)\)\);',
         "save: the Direct connections row is not written as coop_direct=off|probe|on, the player's value")
    need(block(menu, "bool coop_option_line("), r'!strcmp\(key, "coop_direct"\)\) return opts\.coop_direct = coop_direct_value\(text\), true;',
         "coop_option_line: coop_direct= is not read as off, probe or on")
    need(menu, r'\{&opts\.coop_direct, "coop_direct"\}', "vk_menu.cpp: coop_options does not name the row's key")
    need(coop_draw, r"row_fixed\(r\.value\)", "draw_coop_rows: a row held by the environment is shown with arrows")
    need(coop_draw, r"if \(const char\* path = coop_path_tag\(p\)\)", "draw_coop_rows: the member list does not show the path tag")
    need(coop_draw, r"if \(const std::string down = coop_downed_tag\(p\); !down\.empty\(\)\) tags \+=", "draw_coop_rows: the member list does not show the downed word")
    need(member_type, r"uint8_t path;[^\n]*\n\s*uint8_t downed;[^\n]*\n\s*uint16_t downed_left_s;", "vk_api.h: MkwVkCoopMember's downed state does not come last, after path")
    # ---- the version gate's notice: a feed line that carries its own words, after the others' kinds ----
    need(api, r"HOS_COOP_FEED_LOST, HOS_COOP_FEED_BACK, HOS_COOP_FEED_ITEM, HOS_COOP_FEED_VERSION \};", "vk_api.h: no HOS_COOP_FEED_VERSION after the others' kinds")
    need(block(menu, "void draw_chat(ui::Ctx& c) {"), r'line\.kind == HOS_COOP_FEED_VERSION\) snprintf\(text, sizeof text, "%s", line\.text\)',
         "draw_chat: the version gate's notice is not drawn as its own words")
    # ---- the cutscene label: a mark flag, and its words from the menu's own translations (the label is the only localized text of the overlay) ----
    need(api, r"enum \{ HOS_COOP_MARK_NAME = 1, HOS_COOP_MARK_ARROW = 2, HOS_COOP_MARK_EVENT = 4 \};", "vk_api.h: no HOS_COOP_MARK_EVENT after the mark's name and arrow flags")
    need(menu, r'const char\* coop_cutscene_label\(\) \{ return i18n::tr\("in a cutscene"\); \}', "vk_menu.cpp: the cutscene label is not the menu's translation of \"in a cutscene\"")
    need((root / "gpu/vk/vk_menu.h").read_text(encoding="utf-8"), r"const char\* coop_cutscene_label\(\);", "vk_menu.h: coop_cutscene_label is not declared for the overlay")
    need(coop_draw, r"if \(r\.heading\) \{[^}]*section_title\(c, left, right, y, rh, r\.name\);[^}]*continue;",
         "draw_coop_rows: the Advanced heading is not drawn as a title (the selection steps over it)")
    need(coop_draw, r'section_title\(c, left, right, y, rh, "In the room"\);', "draw_coop_rows: the players have no title")
    need(coop_draw, r"scroll_rows\(TAB_COOP, list_rows, sel, [^;]*&shown, sel == count - 1 \? list_rows - 1 : -1\);",
         "draw_coop_rows: with the last row selected the keys do not scroll to the foot of the list, where the players are")
    need(block(menu, "void draw_options(ui::Ctx& c) {"),
         r"if \(cur_tab == TAB_RULES\) section_title\(c, rx0, rx1, top, rh, coop_rules_title\(\)\);\s*"
         r"const float list_top = cur_tab == TAB_RULES \? top \+ pitch : top;",
         "draw_options: the Room rules page has no title above its rows")
    need(menu, r'const char\* coop_rules_title\(\) \{ return coop_rules_readonly \? "Room rules, signed by the maker" : "Room rules for rooms you make"; \}',
         "vk_menu.cpp: the Room rules page's title does not say whose rules these are (the room's signed ones, or those of the rooms this game makes)")
    print("PASS: the Co-op tab's wiring: the interface's coop_view and coop_command, the host's table, the strip, the Room "
          "rules page, the options file")


if __name__ == "__main__":
    main()
