// (longshot) The Debug tools' Progress editor: the rows the menu's page shows, and the changes it makes, over the catalogue of the
// player's own game files (progress_catalog.h). It reads and writes the game's flags only through a FlagIO (the host's progress_read
// and progress_apply in the menu, a fake in tests/test_progress_catalog.py): a read gets the values of the flags of the list shown
// (and what its totals need) in one batch, an edit queues its changes as one batch of MkwVkProgressOp (a very large one in several,
// each sent when the last is done), so a change never lands half way: a boss's end set, or a category and the counter that
// depends on it, are written together or not at all. Nothing here draws or reads a device: progress_page.h shows the rows.
// All methods are called from one thread (the menu's); start()'s worker only reads the files and publishes the catalogue.
#pragma once

#include <atomic>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "progress_catalog.h"
#include "progress_types.h"

namespace mkwvk::progress {

/// Why the quests cannot be changed from the page (the game's quest manager keeps the live step: a step written under it is undone the
/// next time it moves; only a boss's end set raises its quest, as the game's own death flow does)
inline constexpr const char* kQuestsWhy =
    "The quests are for looking: the game's quest manager undoes a step written while it runs. Marking a boss beaten moves its quest.";

class Editor final : public Source {
public:
    explicit Editor(FlagIO* io) : io_(io) {}
    ~Editor() override {
        if (thread_.joinable()) thread_.join();
    }
    Editor(const Editor&) = delete;
    Editor& operator=(const Editor&) = delete;

    /// The bosses' end sets to use instead of progress_boss_sets.h's (before start(): the tests' game is not the real one)
    void use_boss_sets(const BossSetHashes* sets, int n) {
        sets_.assign(sets, sets + n);
        own_sets_ = true;
    }

    /// Read the game's files on a thread of its own (once); state() says when it is done
    void start(const std::string& romfs) {
        if (state_.load(std::memory_order_acquire) != State::Idle) return;
        state_.store(State::Reading, std::memory_order_release);
        thread_ = std::thread([this, romfs] { work(romfs); });
    }
    State state() const override { return state_.load(std::memory_order_acquire); }
    std::string status() const override {
        switch (state()) {
        case State::Idle: return "";
        case State::Reading: return "Reading the game's files...";
        case State::Failed: return error_;
        case State::Ready: return note_.empty() ? cat_->summary : note_ + " " + cat_->summary;
        }
        return "";
    }

    /// One read of the flags of the list shown (and of what its totals need); true when a value changed
    bool refresh(const Path& shown) override {
        if (state() != State::Ready) return false;
        busy();   // (a batch that finished is noticed here too)
        return fetch(flags_shown(shown));
    }

    std::vector<Row> rows(const Path& at, std::string* title = nullptr) override {
        if (state() != State::Ready) return {};
        const auto hit = cache_.find(at);
        if (hit != cache_.end() && hit->second.version == version_) {
            if (title) *title = hit->second.title;
            return hit->second.rows;
        }
        Cached c;
        c.version = version_;
        c.rows = build_rows(at, &c.title);
        if (title) *title = c.title;
        return (cache_[at] = std::move(c)).rows;
    }

    std::string help(const Path& at, int row) override {
        if (state() != State::Ready) return status();
        std::string title;
        const std::vector<Row> list = rows(at, &title);
        if (row < 0 || row >= (int)list.size()) return "";
        const Row& r = list[(size_t)row];
        if (!loaded_) return "Load a save to edit the progress.";
        std::string why;
        if (!r.enabled) why = disabled_reason(at, row);
        if (!why.empty()) return why;
        return enter_help(at, row, r);
    }

    Result edit(const Path& at, int row, Edit what) override;

    bool busy() override;

private:
    struct Cached {
        uint64_t version = 0;
        std::vector<Row> rows;
        std::string title;
    };
    /// The changes an edit makes: the ops in order, and the values they leave (so a count over several flags sees them all)
    struct Plan {
        std::vector<MkwVkProgressOp> ops;
        std::unordered_map<Fid, int32_t> over;
    };

    // ---- the worker ----
    void work(const std::string& romfs) {
        game_files::ZsFiles files;
        if (!files.open(romfs)) {
            error_ = "The game's files cannot be read: " + files.error() + ".";
            state_.store(State::Failed, std::memory_order_release);
            return;
        }
        ZsSource source(files);
        Catalogue c = own_sets_ ? build(source, sets_.data(), (int)sets_.size()) : build(source);
        if (!c.error.empty()) {
            error_ = "The game's files cannot be read: " + c.error + ".";
            state_.store(State::Failed, std::memory_order_release);
            return;
        }
        cat_ = std::make_unique<Catalogue>(std::move(c));
        values_.assign(cat_->flags.size(), MKWVK_FLAG_NONE);
        state_.store(State::Ready, std::memory_order_release);
    }

    // ---- values ----
    int32_t value(Fid f) const { return f == kNoFid ? MKWVK_FLAG_NONE : values_[f]; }
    static bool set_in(int32_t v) { return v != MKWVK_FLAG_NONE && v != 0; }
    /// Read these flags into values_ (a read of none says whether a save is loaded); true when something changed
    bool fetch(const std::vector<Fid>& fids) {
        std::vector<MkwVkFlag> flags;
        flags.reserve(fids.size());
        for (Fid f : fids) flags.push_back(cat_->flags[f]);
        std::vector<int32_t> got(fids.size(), MKWVK_FLAG_NONE);
        MkwVkFlag none_flag;
        memset(&none_flag, 0, sizeof none_flag);
        int32_t none_value = 0;
        const bool ok = io_->read(flags.empty() ? &none_flag : flags.data(), (int)flags.size(), got.empty() ? &none_value : got.data());
        bool changed = false;
        if (!ok) {
            if (loaded_) loaded_ = false, changed = true;
        } else {
            if (!loaded_) loaded_ = true, changed = true;
            for (size_t i = 0; i < fids.size(); i++)
                if (values_[fids[i]] != got[i]) values_[fids[i]] = got[i], changed = true;
        }
        if (changed) version_++;
        return changed;
    }
    std::vector<Fid> flags_of_area(const Area& a) const;
    std::vector<Fid> flags_of_category(const Category& c) const;
    std::vector<Fid> flags_of_boss(const Boss& b) const;
    std::vector<Fid> flags_hearts() const;
    std::vector<Fid> flags_everything() const;
    std::vector<Fid> flags_shown(const Path& shown) const;

    // ---- the lists ----
    struct Tot {
        int have = 0, of = 0;
    };
    Tot total_of(const Category& c) const;
    Tot total_of(const Area& a) const;
    int boss_state(const Boss& b) const;   // 0 not beaten, 1 beaten, 2 partly
    int hearts_now() const { return value(cat_->hearts.max_life) == MKWVK_FLAG_NONE ? 0 : value(cat_->hearts.max_life) / 4; }
    int rupee_cap() const;
    bool age_ok(const Start& s) const;
    std::vector<Row> build_rows(const Path& at, std::string* title) const;
    std::string disabled_reason(const Path& at, int row) const;
    std::string enter_help(const Path& at, int row, const Row& r) const;

    // ---- what a path names ----
    enum class Where { None, Top, Areas, Area, Category, Hearts, Bosses, Quests, StartAreas, Starts };
    struct Target {
        Where where = Where::None;
        const Area* area = nullptr;
        const Category* cat = nullptr;
        int row = -1;
    };
    Target resolve(const Path& at, int row) const;

    // ---- changes ----
    void put(Plan& p, Fid f, int32_t v) const {
        MkwVkProgressOp op;
        memset(&op, 0, sizeof op);
        op.op = MKWVK_PROGRESS_SET, op.flag = cat_->flags[f], op.value = v;
        p.ops.push_back(op);
        p.over[f] = v;
    }
    void pouch(Plan& p, const std::string& row, int n) const {
        MkwVkProgressOp op;
        memset(&op, 0, sizeof op);
        op.op = MKWVK_PROGRESS_POUCH, op.value = n;
        memcpy(op.text, row.c_str(), std::min(row.size(), sizeof op.text - 1));
        p.ops.push_back(op);
    }
    int32_t now(const Plan& p, Fid f) const {
        const auto it = p.over.find(f);
        return it != p.over.end() ? it->second : value(f);
    }
    void set_entry(Plan& p, const Entry& e, bool on) const {
        if (set_in(now(p, e.flag)) != on) put(p, e.flag, on ? 1 : 0);
    }
    void set_category(Plan& p, const Category& c, bool on) const;
    void set_keys(Plan& p, const Category& c, int held, int found) const;
    void fix_counters(Plan& p, Category::Kind kind) const;
    bool set_boss(Plan& p, const Boss& b, bool on, std::string* refuse) const;
    Result submit(Plan& p, const std::string& done);

    FlagIO* io_;
    std::atomic<State> state_{State::Idle};
    std::thread thread_;
    std::string error_, note_;
    std::vector<BossSetHashes> sets_;
    bool own_sets_ = false;
    std::unique_ptr<Catalogue> cat_;
    std::vector<int32_t> values_;
    bool loaded_ = false;
    uint64_t version_ = 1;
    std::map<Path, Cached> cache_;
    int ticket_ = 0;
    std::deque<std::vector<MkwVkProgressOp>> backlog_;
};

// ----------------------------------------------------------------------------------------------------- the flags to read
inline std::vector<Fid> Editor::flags_of_category(const Category& c) const {
    std::vector<Fid> v;
    for (const Entry& e : c.entries) v.push_back(e.flag);
    if (c.kind == Category::Kind::Keys) v.push_back(c.held), v.push_back(c.found);
    if (c.kind == Category::Kind::Boss) {
        const std::vector<Fid> b = flags_of_boss(cat_->bosses[(size_t)c.boss]);
        v.insert(v.end(), b.begin(), b.end());
    }
    return v;
}
inline std::vector<Fid> Editor::flags_of_boss(const Boss& b) const {
    std::vector<Fid> v{b.counter};
    v.insert(v.end(), b.parts.begin(), b.parts.end());
    for (const BossFlag& f : b.proof) v.push_back(f.flag);
    for (const BossFlag& f : b.members) v.push_back(f.flag);
    if (b.quest != kNoFid) v.push_back(b.quest);
    if (b.container != kNoFid) v.push_back(b.container);
    if (b.boss_key != kNoFid) v.push_back(b.boss_key);
    return v;
}
inline std::vector<Fid> Editor::flags_of_area(const Area& a) const {
    std::vector<Fid> v;
    for (const Category& c : a.categories) {
        const std::vector<Fid> f = flags_of_category(c);
        v.insert(v.end(), f.begin(), f.end());
    }
    return v;
}
inline std::vector<Fid> Editor::flags_hearts() const {
    std::vector<Fid> v{cat_->hearts.max_life, cat_->hearts.piece_counter, cat_->rupees.current};
    for (const auto& w : cat_->rupees.wallets) v.push_back(w.get);
    return v;
}
inline std::vector<Fid> Editor::flags_everything() const {
    std::vector<Fid> v;
    for (Fid i = 0; i < (Fid)cat_->flags.size(); i++) v.push_back(i);
    return v;
}
inline std::vector<Fid> Editor::flags_shown(const Path& shown) const {
    std::vector<Fid> v;
    if (shown.empty()) return flags_everything();
    switch (shown[0]) {
    case 0:
        if (shown.size() == 1) return flags_everything();
        if (shown[1] >= 0 && shown[1] < (int)cat_->areas.size()) {
            const Area& a = cat_->areas[(size_t)shown[1]];
            if (shown.size() == 2) v = flags_of_area(a);
            else if (shown[2] >= 0 && shown[2] < (int)a.categories.size()) v = flags_of_category(a.categories[(size_t)shown[2]]);
        }
        break;
    case 1: v = flags_hearts(); break;
    case 2:
        for (const Boss& b : cat_->bosses) {
            const std::vector<Fid> f = flags_of_boss(b);
            v.insert(v.end(), f.begin(), f.end());
        }
        break;
    case 3:
        for (const Quest& q : cat_->quests) v.push_back(q.flag);
        break;
    case 4: v.push_back(cat_->age_child); break;
    default: break;
    }
    // (a flag asked for twice is read once)
    std::vector<char> seen(cat_->flags.size(), 0);
    std::vector<Fid> out;
    for (Fid f : v)
        if (f != kNoFid && !seen[f]) seen[f] = 1, out.push_back(f);
    return out;
}

// ----------------------------------------------------------------------------------------------------------- the totals
inline Editor::Tot Editor::total_of(const Category& c) const {
    Tot t;
    if (c.kind == Category::Kind::Keys) {
        const int found = value(c.found) == MKWVK_FLAG_NONE ? 0 : value(c.found);
        t.have = std::min(std::max(found, 0), c.total), t.of = c.total;
        return t;
    }
    if (c.kind == Category::Kind::Boss) {
        t.of = 1, t.have = set_in(value(cat_->bosses[(size_t)c.boss].counter)) ? 1 : 0;
        return t;
    }
    for (const Entry& e : c.entries) t.have += set_in(value(e.flag)), t.of++;
    return t;
}
inline Editor::Tot Editor::total_of(const Area& a) const {
    Tot t;
    for (const Category& c : a.categories) {
        const Tot x = total_of(c);
        t.have += x.have, t.of += x.of;
    }
    return t;
}
inline int Editor::boss_state(const Boss& b) const {
    const bool counted = set_in(value(b.counter));
    if (!b.has_set || !b.editable) return counted ? 1 : 0;   // (no end set to compare: the kill counter says)
    int at_end = 0, flags = 0, moved = 0;
    for (const auto* list : {&b.proof, &b.members})
        for (const BossFlag& f : *list) {
            const bool on = value(f.flag) != MKWVK_FLAG_NONE && value(f.flag) != 0;
            flags++, at_end += on == (f.end != 0);
            moved += f.end != f.normal && on == (f.end != 0);   // (a flag the end leaves as it started shows nothing)
        }
    bool quest_done = true;
    if (b.quest != kNoFid) {
        size_t at = b.steps.size();
        for (size_t i = 0; i < b.steps.size(); i++)
            if ((int32_t)b.steps[i] == value(b.quest)) at = i;
        quest_done = at < b.steps.size() && at >= b.end_at;
        moved += quest_done;
    }
    if (counted && at_end == flags && quest_done) return 1;
    return counted || moved ? 2 : 0;
}
inline int Editor::rupee_cap() const {
    int cap = 0;
    for (const auto& w : cat_->rupees.wallets)
        if (set_in(value(w.get))) cap = std::max(cap, w.cap);
    return cap;
}
/// Whether a start's map is for the age Link is: the other age's map would put him there as the wrong one. An age the game does not
/// say (no save, no such flag), or a map for neither age, is allowed
inline bool Editor::age_ok(const Start& s) const {
    const int32_t child = value(cat_->age_child);
    return s.age == 0 || child == MKWVK_FLAG_NONE || (s.age == 1) == (child != 0);
}

// -------------------------------------------------------------------------------------------------------------- the rows
inline std::vector<Row> Editor::build_rows(const Path& at, std::string* title) const {
    std::vector<Row> out;
    auto folder = [&](const std::string& name, Tot t, bool can_set_all) {
        Row r;
        r.name = name, r.kind = RowKind::Folder, r.have = t.have, r.of = t.of, r.can_set_all = can_set_all, r.enabled = true;
        if (t.of) r.value = std::to_string(t.have) + " of " + std::to_string(t.of);
        out.push_back(std::move(r));
    };
    auto toggle = [&](const std::string& name, const std::string& detail, bool on, bool enabled, const char* yes, const char* no) {
        Row r;
        r.name = name, r.detail = detail, r.kind = RowKind::Toggle, r.on = on, r.enabled = enabled, r.value = on ? yes : no;
        r.have = on ? 1 : 0, r.of = 1;
        out.push_back(std::move(r));
    };
    const Catalogue& c = *cat_;
    if (at.empty()) {
        if (title) *title = "Progress";
        Tot areas;
        for (const Area& a : c.areas) {
            const Tot t = total_of(a);
            areas.have += t.have, areas.of += t.of;
        }
        folder("Areas", areas, false);
        Tot hearts;
        hearts.have = hearts_now(), hearts.of = c.hearts.cap;
        folder("Hearts and rupees", hearts, false);
        Tot bosses, quests;
        for (const Boss& b : c.bosses) bosses.of++, bosses.have += set_in(value(b.counter));
        for (const Quest& q : c.quests) {
            quests.of++;
            for (uint32_t d : q.done) quests.have += value(q.flag) == (int32_t)d ? 1 : 0;
        }
        folder("Bosses", bosses, false);
        folder("Quests", quests, false);
        Tot starts;
        for (const StartArea& s : c.starts) starts.of += (int)s.starts.size();
        folder("Start place", Tot{0, 0}, false);
        out.back().value = std::to_string(starts.of) + " places";
        return out;
    }
    switch (at[0]) {
    case 0:
        if (at.size() == 1) {
            if (title) *title = "Areas";
            for (const Area& a : c.areas) folder(a.name, total_of(a), true);
        } else if (at[1] >= 0 && at[1] < (int)c.areas.size()) {
            const Area& a = c.areas[(size_t)at[1]];
            if (at.size() == 2) {
                if (title) *title = a.name;
                for (const Category& k : a.categories) folder(k.name, total_of(k), true);
            } else if (at.size() == 3 && at[2] >= 0 && at[2] < (int)a.categories.size()) {
                const Category& k = a.categories[(size_t)at[2]];
                if (title) *title = a.name + ": " + k.name;
                if (k.kind == Category::Kind::Keys) {
                    Row r;
                    const int found = std::max(0, value(k.found) == MKWVK_FLAG_NONE ? 0 : value(k.found)),
                              held = std::max(0, value(k.held) == MKWVK_FLAG_NONE ? 0 : value(k.held));
                    r.name = "Small keys", r.kind = RowKind::Adjust, r.have = std::min(found, k.total), r.of = k.total,
                    r.value = std::to_string(std::min(found, k.total)) + " of " + std::to_string(k.total) + " found, " + std::to_string(held) + " in hand";
                    r.enabled = loaded_ && value(k.found) != MKWVK_FLAG_NONE && value(k.held) != MKWVK_FLAG_NONE;
                    out.push_back(std::move(r));
                } else if (k.kind == Category::Kind::Boss) {
                    const Boss& b = c.bosses[(size_t)k.boss];
                    const int st = boss_state(b);
                    toggle(b.name, b.note, st == 1, loaded_ && b.editable, st == 2 ? "Partly" : "Beaten", st == 2 ? "Partly" : "Not beaten");
                } else {
                    for (const Entry& e : k.entries)
                        toggle(e.name, e.detail, set_in(value(e.flag)), loaded_ && value(e.flag) != MKWVK_FLAG_NONE, "Had", "Missing");
                }
            }
        }
        break;
    case 1:
        if (at.size() != 1) break;
        if (title) *title = "Hearts and rupees";
        {
            const int hearts = hearts_now(), cap = c.hearts.cap;
            Row h;
            h.name = "Hearts", h.kind = RowKind::Adjust, h.have = hearts, h.of = cap, h.value = std::to_string(hearts) + " of " + std::to_string(cap) + " hearts";
            h.enabled = loaded_ && value(c.hearts.max_life) != MKWVK_FLAG_NONE && !c.hearts.container_row.empty();
            out.push_back(std::move(h));
            Row p;
            const int pieces = c.hearts.piece_counter == kNoFid || value(c.hearts.piece_counter) == MKWVK_FLAG_NONE ? 0 : value(c.hearts.piece_counter);
            p.name = "Pieces of Heart", p.kind = RowKind::Adjust, p.have = pieces, p.of = 3, p.value = std::to_string(pieces) + " of 4 for the next heart";
            p.enabled = loaded_ && c.hearts.piece_counter != kNoFid && value(c.hearts.piece_counter) != MKWVK_FLAG_NONE && !c.hearts.piece_row.empty();
            out.push_back(std::move(p));
            Row r;
            const int rupees = value(c.rupees.current) == MKWVK_FLAG_NONE ? 0 : value(c.rupees.current), wallet = rupee_cap();
            r.name = "Rupees", r.kind = RowKind::Adjust, r.have = rupees, r.of = wallet, r.can_set_all = true;
            r.value = std::to_string(rupees) + " of " + std::to_string(wallet);
            r.enabled = loaded_ && value(c.rupees.current) != MKWVK_FLAG_NONE;
            out.push_back(std::move(r));
        }
        break;
    case 2:
        if (at.size() != 1) break;
        if (title) *title = "Bosses";
        for (const Boss& b : c.bosses) {
            const int st = boss_state(b);
            toggle(b.name, b.note.empty() ? humanize(b.area) : b.note, st == 1, loaded_ && b.editable, st == 2 ? "Partly" : "Beaten", st == 2 ? "Partly" : "Not beaten");
        }
        break;
    case 3:
        if (at.size() != 1) break;
        if (title) *title = "Quests";
        for (const Quest& q : c.quests) {
            bool done = false;
            for (uint32_t d : q.done) done = done || value(q.flag) == (int32_t)d;
            std::string step;
            for (size_t i = 0; i < q.steps.size(); i++)
                if ((int32_t)q.steps[i] == value(q.flag)) step = humanize(q.step_names[i]);
            toggle(q.name, q.kind + (step.empty() ? "" : ": " + step), done, false, "Done", "Not done");   // (read-only: see kQuestsWhy)
        }
        break;
    case 4:
        if (at.size() == 1) {
            if (title) *title = "Start place";
            for (const StartArea& s : c.starts) {
                Tot t;
                t.of = (int)s.starts.size();
                folder(s.name, t, false);
                out.back().value = std::to_string(t.of) + " places";
            }
        } else if (at.size() == 2 && at[1] >= 0 && at[1] < (int)c.starts.size()) {
            const StartArea& s = c.starts[(size_t)at[1]];
            if (title) *title = "Start place: " + s.name;
            for (const Start& st : s.starts) {
                Row r;
                r.name = st.label, r.detail = humanize(st.banc), r.kind = RowKind::Action, r.enabled = loaded_ && age_ok(st);
                out.push_back(std::move(r));
            }
        }
        break;
    default: break;
    }
    return out;
}

inline std::string Editor::disabled_reason(const Path& at, int row) const {
    const Target t = resolve(at, row);
    if (t.where == Where::Quests) return kQuestsWhy;
    if (t.where == Where::Bosses || t.where == Where::Category) {
        const Boss* b = nullptr;
        if (t.where == Where::Bosses && row >= 0 && row < (int)cat_->bosses.size()) b = &cat_->bosses[(size_t)row];
        if (t.where == Where::Category && t.cat->kind == Category::Kind::Boss) b = &cat_->bosses[(size_t)t.cat->boss];
        if (b && !b->editable) return b->name + ": " + b->note + ". It can be seen, not changed.";
    }
    if (t.where == Where::Hearts && row == 0 && cat_->hearts.container_row.empty()) return "This game has no heart container to give: hearts cannot be changed.";
    if (t.where == Where::Hearts && row == 1 && cat_->hearts.piece_row.empty()) return "This game keeps no count of pieces of heart: they cannot be changed.";
    if (t.where == Where::Starts) return "This place is on the other age's map: Link would arrive as the wrong age. Use Switch age first.";
    return "The game does not have this flag in this save.";
}
inline std::string Editor::enter_help(const Path& at, int row, const Row& r) const {
    switch (r.kind) {
    case RowKind::Folder: {
        const Target t = resolve(at, row);
        if (t.where == Where::Areas || t.where == Where::Area)
            return r.name + ": " + (r.of ? std::to_string(r.have) + " of " + std::to_string(r.of) + ". " : std::string()) +
                   "Enter opens it" + (r.can_set_all ? "; Set all and Clear all change everything in it." : ".");
        return r.name + ": Enter opens the list.";
    }
    case RowKind::Toggle: return r.name + ": Enter " + (r.on ? "takes it away again" : "marks it done") + (r.detail.empty() ? "." : ". " + r.detail + ".");
    case RowKind::Adjust: return r.name + ": Left and Right change it" + (r.can_set_all ? "; Set all fills it, Clear all empties it." : ".");
    case RowKind::Action: return r.name + ": Enter takes Link there and lets the game save it.";
    }
    return "";
}

// ------------------------------------------------------------------------------------------------------------- the target
inline Editor::Target Editor::resolve(const Path& at, int row) const {
    Target t;
    t.row = row;
    const Catalogue& c = *cat_;
    if (at.empty()) {
        t.where = Where::Top;
        return t;
    }
    switch (at[0]) {
    case 0:
        if (at.size() == 1) {
            if (row >= 0 && row < (int)c.areas.size()) t.where = Where::Areas, t.area = &c.areas[(size_t)row];
        } else if (at[1] >= 0 && at[1] < (int)c.areas.size()) {
            const Area& a = c.areas[(size_t)at[1]];
            t.area = &a;
            if (at.size() == 2) {
                if (row >= 0 && row < (int)a.categories.size()) t.where = Where::Area, t.cat = &a.categories[(size_t)row];
            } else if (at.size() == 3 && at[2] >= 0 && at[2] < (int)a.categories.size()) {
                t.where = Where::Category, t.cat = &a.categories[(size_t)at[2]];
            }
        }
        break;
    case 1: if (at.size() == 1) t.where = Where::Hearts; break;
    case 2: if (at.size() == 1) t.where = Where::Bosses; break;
    case 3: if (at.size() == 1) t.where = Where::Quests; break;
    case 4:
        if (at.size() == 1) t.where = Where::StartAreas;
        else if (at.size() == 2 && at[1] >= 0 && at[1] < (int)c.starts.size()) t.where = Where::Starts;
        break;
    default: break;
    }
    return t;
}

// ------------------------------------------------------------------------------------------------------------------ edits
/// A category's flags all on or all off; its counter is fixed after (fix_counters)
inline void Editor::set_category(Plan& p, const Category& c, bool on) const {
    if (c.kind == Category::Kind::Keys) return set_keys(p, c, on ? c.total : 0, on ? c.total : 0);
    for (const Entry& e : c.entries) set_entry(p, e, on);
}
inline void Editor::set_keys(Plan& p, const Category& c, int held, int found) const {
    if (now(p, c.held) != held) put(p, c.held, held);
    if (now(p, c.found) != found) put(p, c.found, found);
}
/// The Int the game counts Gold Skulltulas (or pieces of heart) in is made equal to the flags that are set, in all the areas
inline void Editor::fix_counters(Plan& p, Category::Kind kind) const {
    Fid counter = kNoFid;
    int mod = 0, total = 0;
    for (const Area& a : cat_->areas)
        for (const Category& c : a.categories)
            if (c.kind == kind) {
                if (c.counter != kNoFid) counter = c.counter, mod = c.counter_mod;
                for (const Entry& e : c.entries) total += set_in(now(p, e.flag));
            }
    if (counter == kNoFid) return;
    const int want = mod ? total % mod : total;
    if (now(p, counter) != want) put(p, counter, want);
}
/// A boss beaten or not: its end set, its quest and its kill counters, in the one plan. false (and why) when it cannot be written
inline bool Editor::set_boss(Plan& p, const Boss& b, bool on, std::string* refuse) const {
    if (!b.editable) return *refuse = b.name + ": " + b.note + ".", false;
    for (const BossFlag& f : b.proof) {
        const int want = on ? f.end : f.normal;
        if ((value(f.flag) == MKWVK_FLAG_NONE ? -1 : value(f.flag)) != want) put(p, f.flag, want);
    }
    for (const BossFlag& f : b.members) {
        const int want = on ? f.end : f.normal;
        if ((value(f.flag) == MKWVK_FLAG_NONE ? -1 : value(f.flag)) != want) put(p, f.flag, want);
    }
    if (b.quest != kNoFid) {
        const int32_t q = value(b.quest);
        size_t at = b.steps.size();
        for (size_t i = 0; i < b.steps.size(); i++)
            if ((int32_t)b.steps[i] == q) at = i;
        if (on && at < b.end_at) put(p, b.quest, (int32_t)b.steps[b.end_at]);
        // (taken away: the quest goes back to the step the fight is at, so what came before it stays)
        if (!on && at < b.steps.size() && at >= b.end_at && b.end_at > 0) put(p, b.quest, (int32_t)b.steps[b.end_at - 1]);
    }
    auto count = [&](Fid f) {
        const int32_t cur = value(f) == MKWVK_FLAG_NONE ? 0 : value(f);
        const int want = on ? std::max(cur, 1) : 0;
        if (cur != want) put(p, f, want);
    };
    count(b.counter);
    for (Fid part : b.parts) count(part);
    // (the dungeon's heart container and boss key: taken with the boss, put back with it)
    for (Fid f : {b.container, b.boss_key})
        if (f != kNoFid && set_in(value(f)) != on) put(p, f, on ? 1 : 0);
    return true;
}

inline Result Editor::submit(Plan& p, const std::string& done) {
    Result r;
    if (p.ops.empty()) return r.ok = true, r.message = "Nothing to change: it is already so.", r;
    std::vector<std::vector<MkwVkProgressOp>> batches;
    for (size_t at = 0; at < p.ops.size(); at += MKWVK_PROGRESS_MAX_OPS)
        batches.emplace_back(p.ops.begin() + (std::ptrdiff_t)at, p.ops.begin() + (std::ptrdiff_t)std::min(p.ops.size(), at + (size_t)MKWVK_PROGRESS_MAX_OPS));
    const int ticket = io_->apply(batches[0].data(), (int)batches[0].size());
    if (ticket <= 0) return r.message = "The game did not take the change (no save is loaded, or an earlier one is still waiting).", r;
    ticket_ = ticket;
    for (size_t i = 1; i < batches.size(); i++) backlog_.push_back(std::move(batches[i]));
    note_.clear();
    version_++;
    r.ok = true, r.message = done;
    return r;
}

inline bool Editor::busy() {
    if (state() != State::Ready) return false;
    if (ticket_ > 0) {
        const int s = io_->state(ticket_);
        if (s == 0) return true;
        ticket_ = 0;
        version_++;
        if (s == 2) {
            backlog_.clear();
            note_ = "The game stopped part of the last change; what was done stays.";
            return false;
        }
    }
    if (!backlog_.empty()) {
        std::vector<MkwVkProgressOp> next = std::move(backlog_.front());
        backlog_.pop_front();
        const int t = io_->apply(next.data(), (int)next.size());
        if (t > 0) return ticket_ = t, true;
        backlog_.clear();
        note_ = "The game did not take the rest of the last change.";
    }
    return false;
}

inline Result Editor::edit(const Path& at, int row, Edit what) {
    Result r;
    if (state() == State::Reading) return r.message = "The game's files are still being read.", r;
    if (state() != State::Ready) return r.message = state() == State::Failed ? error_ : "The game's files have not been read.", r;
    if (busy()) return r.message = "A change is still being applied: wait a moment.", r;
    const Target t = resolve(at, row);
    if (t.where == Where::None || t.where == Where::Top) return r.message = "There is nothing there to change.", r;
    const Catalogue& c = *cat_;
    Plan p;

    // ---- the values the change depends on, read now (the page's last read may be a while old) ----
    std::vector<Fid> need;
    auto add = [&](const std::vector<Fid>& v) { need.insert(need.end(), v.begin(), v.end()); };
    switch (t.where) {
    case Where::Areas: add(flags_of_area(*t.area)); break;
    case Where::Area:
    case Where::Category: add(flags_of_category(*t.cat)); break;
    case Where::Hearts: add(flags_hearts()); break;
    case Where::Bosses: add(flags_shown({2})); break;
    case Where::Quests: add(flags_shown({3})); break;
    case Where::Starts: need.push_back(cat_->age_child); break;
    default: break;
    }
    if (t.where == Where::Areas || t.where == Where::Area || t.where == Where::Category) {   // (counters count the flags of every area)
        const Category::Kind kinds[2] = {Category::Kind::Skulltulas, Category::Kind::Pieces};
        for (const Area& a : c.areas)
            for (const Category& k : a.categories)
                for (Category::Kind kind : kinds)
                    if (k.kind == kind) {
                        add(flags_of_category(k));
                        if (k.counter != kNoFid) need.push_back(k.counter);
                    }
    }
    {
        std::vector<char> seen(c.flags.size(), 0);
        std::vector<Fid> uniq;
        for (Fid f : need)
            if (f != kNoFid && !seen[f]) seen[f] = 1, uniq.push_back(f);
        fetch(uniq);
        if (!loaded_) return r.message = "Load a save to edit the progress.", r;
    }

    switch (t.where) {
    // ------------------------------------------------------------------------------------------- areas and their categories
    case Where::Areas: {
        if (what != Edit::SetAll && what != Edit::ClearAll) return r.message = "Enter opens an area; Set all and Clear all change all of it.", r;
        const bool on = what == Edit::SetAll;
        for (const Category& k : t.area->categories)
            if (k.kind != Category::Kind::Boss) set_category(p, k, on);
        fix_counters(p, Category::Kind::Skulltulas);
        fix_counters(p, Category::Kind::Pieces);
        return submit(p, std::string(on ? "Set " : "Cleared ") + "everything in " + t.area->name + ".");
    }
    case Where::Area:
    case Where::Category: {
        const Category& k = *t.cat;
        if (k.kind == Category::Kind::Boss) {
            const Boss& b = c.bosses[(size_t)k.boss];
            bool on = what == Edit::SetAll;
            if (t.where == Where::Category && what == Edit::Toggle) on = !set_in(value(b.counter));
            else if (what != Edit::SetAll && what != Edit::ClearAll) return r.message = "Enter marks the boss beaten or not.", r;
            std::string why;
            if (!set_boss(p, b, on, &why)) return r.message = why, r;
            return submit(p, b.name + (on ? " marked beaten." : " marked not beaten."));
        }
        if (k.kind == Category::Kind::Keys) {
            const int held = std::max(0, value(k.held)), found = std::max(0, value(k.found));
            if (what == Edit::SetAll || what == Edit::ClearAll) {
                set_category(p, k, what == Edit::SetAll);
                return submit(p, what == Edit::SetAll ? "All the small keys are found and in hand." : "No small keys.");
            }
            if (what == Edit::More) {
                if (found >= k.total && held >= k.total) return r.message = "The game places " + std::to_string(k.total) + " small keys here: no more.", r;
                set_keys(p, k, std::min(held + 1, k.total), std::min(std::max(found, held + 1), k.total));
                return submit(p, "One more small key.");
            }
            if (what == Edit::Less) {
                if (held <= 0) return r.message = "No small key in hand to take.", r;
                set_keys(p, k, held - 1, found);
                return submit(p, "One small key fewer in hand.");
            }
            return r.message = "Left and Right change the keys.", r;
        }
        if (t.where == Where::Category && what == Edit::Toggle) {
            if (row < 0 || row >= (int)k.entries.size()) return r.message = "There is nothing there to change.", r;
            const Entry& e = k.entries[(size_t)row];
            if (value(e.flag) == MKWVK_FLAG_NONE) return r.message = "The game does not have this flag in this save.", r;
            const bool on = !set_in(value(e.flag));
            set_entry(p, e, on);
            fix_counters(p, k.kind);
            return submit(p, e.name + (on ? " marked done." : " marked missing."));
        }
        if (what != Edit::SetAll && what != Edit::ClearAll) return r.message = t.where == Where::Area ? "Enter opens the list." : "Enter changes one entry.", r;
        const bool on = what == Edit::SetAll;
        set_category(p, k, on);
        fix_counters(p, k.kind);
        return submit(p, std::string(on ? "Set all of " : "Cleared all of ") + k.name + ".");
    }
    // --------------------------------------------------------------------------------------------------- hearts and rupees
    case Where::Hearts: {
        const Hearts& h = c.hearts;
        if (row == 0) {
            if (h.container_row.empty()) return r.message = "This game has no heart container to give.", r;
            const int hearts = hearts_now();
            int delta = 0;
            if (what == Edit::More) delta = 1;
            else if (what == Edit::Less) delta = -1;
            else if (what == Edit::SetAll) delta = h.cap - hearts;
            else if (what == Edit::ClearAll) delta = h.start - hearts;
            else return r.message = "Left and Right change the hearts.", r;
            if (hearts + delta > h.cap) return r.message = "The game has " + std::to_string(h.cap) + " hearts at most.", r;
            if (hearts + delta < h.start) return r.message = "Link never has fewer than " + std::to_string(h.start) + " hearts.", r;
            if (!delta) return r.ok = true, r.message = "Nothing to change: it is already so.", r;
            pouch(p, h.container_row, delta);
            return submit(p, std::to_string(hearts + delta) + " hearts.");
        }
        if (row == 1) {
            if (h.piece_row.empty() || h.piece_counter == kNoFid) return r.message = "This game keeps no count of pieces of heart.", r;
            const int pieces = std::max(0, value(h.piece_counter));
            if (what == Edit::More) {
                if (pieces >= 3 && hearts_now() + 1 > h.cap) return r.message = "A fourth piece would make a heart: the game has " + std::to_string(h.cap) + " at most.", r;
                pouch(p, h.piece_row, 1);
                return submit(p, pieces >= 3 ? "A heart is made of four pieces." : "One more piece of heart.");
            }
            if (what == Edit::Less) {
                if (pieces <= 0) return r.message = "No piece of heart to take.", r;
                pouch(p, h.piece_row, -1);
                return submit(p, "One piece of heart fewer.");
            }
            return r.message = "Left and Right change the pieces.", r;
        }
        if (row == 2) {
            const int cap = rupee_cap(), now_rupees = std::max(0, value(c.rupees.current));
            if (cap <= 0) return r.message = "Link has no wallet yet: the rupees have nowhere to go. Give a wallet first.", r;
            int want = now_rupees;
            if (what == Edit::More) {
                if (now_rupees >= cap) return r.message = "The wallet holds " + std::to_string(cap) + " at most.", r;
                want = std::min(cap, now_rupees + 50);
            } else if (what == Edit::Less) {
                if (now_rupees <= 0) return r.message = "There are no rupees to take.", r;
                want = std::max(0, now_rupees - 50);
            } else if (what == Edit::SetAll) {
                want = cap;
            } else if (what == Edit::ClearAll) {
                want = 0;
            } else {
                return r.message = "Left and Right change the rupees.", r;
            }
            if (want == now_rupees) return r.ok = true, r.message = "Nothing to change: it is already so.", r;
            put(p, c.rupees.current, want);
            return submit(p, std::to_string(want) + " rupees.");
        }
        return r.message = "There is nothing there to change.", r;
    }
    // ------------------------------------------------------------------------------------------------------------ bosses
    case Where::Bosses: {
        if (what == Edit::SetAll || what == Edit::ClearAll) {
            const bool on = what == Edit::SetAll;
            int n = 0;
            for (const Boss& b : c.bosses) {
                std::string why;
                if (!b.editable) continue;
                n += set_boss(p, b, on, &why);
            }
            return submit(p, std::string(on ? "Marked " : "Unmarked ") + std::to_string(n) + " bosses.");
        }
        if (what != Edit::Toggle) return r.message = "Enter marks the boss beaten or not.", r;
        if (row < 0 || row >= (int)c.bosses.size()) return r.message = "There is nothing there to change.", r;
        const Boss& b = c.bosses[(size_t)row];
        const bool on = !(boss_state(b) == 1);
        std::string why;
        if (!set_boss(p, b, on, &why)) return r.message = why + " It can be seen, not changed.", r;
        return submit(p, b.name + (on ? " marked beaten." : " marked not beaten."));
    }
    // ------------------------------------------------------------------------------------------------------------ quests
    case Where::Quests: return r.message = kQuestsWhy, r;
    // ------------------------------------------------------------------------------------------------------------- starts
    case Where::Starts: {
        if (what != Edit::Do) return r.message = "Enter takes Link there.", r;
        const StartArea& s = c.starts[(size_t)at[1]];
        if (row < 0 || row >= (int)s.starts.size()) return r.message = "There is nothing there to change.", r;
        const Start& st = s.starts[(size_t)row];
        if (!age_ok(st)) return r.message = "This place is on the other age's map: use Switch age first.", r;
        MkwVkProgressOp op;
        memset(&op, 0, sizeof op);
        op.op = MKWVK_PROGRESS_TRAVEL;
        if (st.banc.size() + st.name.size() + 2 > sizeof op.text) return r.message = "The name of this place is too long to send.", r;
        memcpy(op.text, st.banc.c_str(), st.banc.size());
        memcpy(op.text + st.banc.size() + 1, st.name.c_str(), st.name.size());
        p.ops.push_back(op);
        return submit(p, "Going to " + s.name + ": " + st.label + ".");
    }
    default: break;
    }
    return r.message = "There is nothing there to change.", r;
}

}   // namespace mkwvk::progress
