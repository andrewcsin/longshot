// (longshot) Local achievements UI: themed ImGui toast notifications and the Insert menu's Achievements page.
#include "vk_achievements.h"
#include "achievements_i18n.h"
#include "vk_internal.h"
#include "vk_menu.h"
#include "../../game/game.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <deque>
#include <filesystem>
#include <string>
#include <vector>

namespace mkwvk {

namespace {

constexpr int64_t kSlideInNs = 300000000LL;
constexpr int64_t kHoldNs = 4000000000LL;
constexpr int64_t kFadeOutNs = 500000000LL;
constexpr int64_t kToastTotalNs = kSlideInNs + kHoldNs + kFadeOutNs;
constexpr size_t kToastQueueMax = 16;

struct ActiveToast {
    GameAchievementToast item{};
    int64_t started_ns = 0;
    bool active = false;
};

std::deque<GameAchievementToast> toast_queue;
ActiveToast active_toast;

int page_cat = -1;   // (-1: All, 0..GAME_ACH_CATEGORY_COUNT - 1: filtered category)
int page_sel = 0;
float page_scroll_at = 0;
float page_scroll_want = 0;
int page_scrolled_to = -1;
int page_wheel = 0;

const char* category_name(int cat) {
    static const char* const names[] = {"Story", "Dungeons", "Collectibles", "Equipment", "Mini-Games", "Challenges"};
    return cat >= 0 && cat < GAME_ACH_CATEGORY_COUNT ? names[cat] : "All";
}

std::string fit_text(ImFont* font, float px, float room, const char* s) {
    if (!s || !*s || room <= 0) return "";
    const char* localized = ach_i18n::tr(s);
    if (ui::size_of(font, px, localized).x <= room) return localized;
    std::string out = localized;
    while (out.size() > 3) {
        out.pop_back();
        while (!out.empty() && ((unsigned char)out.back() & 0xC0) == 0x80) out.pop_back();
        if (ui::size_of(font, px, (out + "...").c_str()).x <= room) return out + "...";
    }
    return "...";
}

std::vector<GameAchievementInfo> collect_filtered(const MkwVkHost* host) {
    std::vector<GameAchievementInfo> list;
    if (!host || !host->achievement_info) return list;
    GameAchievementInfo info{};
    for (int i = 0; host->achievement_info(i, &info); i++) {
        if (page_cat < 0 || info.category == page_cat) list.push_back(info);
    }
    return list;
}

std::string format_unlock_date(int64_t ts) {
    if (ts <= 0) return "";
    std::time_t t = (std::time_t)ts;
    std::tm tm_buf{};
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char buf[48];
    if (std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", &tm_buf) == 0) return "";
    return buf;
}

void trigger_achievement_screenshot(const MkwVkHost* host, const GameAchievementToast& t) {
    namespace fs = std::filesystem;
    fs::path dir = ".";
    if (host && host->options_path) {
        const char* opt_path = host->options_path();
        if (opt_path && *opt_path) {
            const fs::path parent = fs::path(opt_path).parent_path();
            if (!parent.empty()) dir = parent;
        }
    }
    const fs::path shots_dir = dir / "screenshots";
    std::error_code ec;
    fs::create_directories(shots_dir, ec);
    if (ec) return;

    const std::time_t now = std::time(nullptr);
    std::tm tm_buf{};
#ifdef _WIN32
    localtime_s(&tm_buf, &now);
#else
    localtime_r(&now, &tm_buf);
#endif
    char stamp[32] = "00000000_000000";
    std::strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", &tm_buf);
    const std::string name = std::string("achievement_") + (t.id[0] ? t.id : "unlock") + "_" + stamp + ".png";
    const std::string full = (shots_dir / name).string();
    shot_ask_next(full.c_str(), [](void*, int64_t, int) {}, nullptr);
}

} // namespace

void achievements_clear_toasts() {
    toast_queue.clear();
    active_toast = {};
    page_sel = 0;
    page_scroll_at = page_scroll_want = 0;
    page_scrolled_to = -1;
}

void achievements_tick(const MkwVkHost* host, int64_t now_ns) {
    if (host && host->achievement_poll_toast) {
        GameAchievementToast t{};
        while (host->achievement_poll_toast(&t)) {
            if (opts.achievements_screenshot) trigger_achievement_screenshot(host, t);
            if (!opts.achievements_toast) continue;
            if (toast_queue.size() >= kToastQueueMax) toast_queue.pop_front();
            toast_queue.push_back(t);
        }
    }
    if (active_toast.active && now_ns - active_toast.started_ns >= kToastTotalNs) active_toast.active = false;
    if (!active_toast.active && !toast_queue.empty()) {
        active_toast.item = toast_queue.front();
        toast_queue.pop_front();
        active_toast.started_ns = now_ns;
        active_toast.active = true;
    }
}

bool achievements_toast_active() { return active_toast.active; }

void achievements_draw_toast(ui::Ctx& c, int64_t now_ns) {
    if (!active_toast.active) return;
    const int64_t dt = std::max<int64_t>(0, now_ns - active_toast.started_ns);
    if (dt >= kToastTotalNs) return;

    float slide = 1.0f;
    if (dt < kSlideInNs) {
        const float u = (float)dt / (float)kSlideInNs;
        slide = 1.0f - (1.0f - u) * (1.0f - u) * (1.0f - u);
    }
    float vis = 1.0f;
    if (dt > kSlideInNs + kHoldNs) {
        vis = 1.0f - (float)(dt - kSlideInNs - kHoldNs) / (float)kFadeOutNs;
        vis = std::clamp(vis, 0.0f, 1.0f);
    }

    const float s = c.s;
    const float w = std::min(380 * s, c.w - 2 * c.safe);
    const float h = 84 * s;
    const int corner = std::clamp(opts.achievements_corner, 0, 3);
    const bool right = (corner == 0 || corner == 2);
    const bool bottom = (corner == 2 || corner == 3);

    const float offset = (1.0f - slide) * (w + c.safe + 24 * s);
    const float x0 = right ? c.w - c.safe - w + offset : c.safe - offset;
    const float y0 = bottom ? c.h - c.safe - h : c.safe;
    const ImVec2 a(x0, y0), b(x0 + w, y0 + h);

    ui::shadow(c, a, b, 16 * s, 0.8f * vis, 4 * s);
    c.d->AddRectFilled(a, b, ui::alpha(ui::kBox, vis), ui::kRound * 1.5f * s);
    c.d->AddRect(a, b, ui::alpha(ui::kBoxEdge, vis), ui::kRound * 1.5f * s, 0, 1.5f * s);
    c.d->AddRectFilled(a, ImVec2(a.x + 5 * s, b.y), ui::alpha(ui::kGoldHi, vis), ui::kRound * s, ImDrawFlags_RoundCornersLeft);

    const float badge_r = 16 * s;
    const ImVec2 bm(a.x + 30 * s, a.y + h * 0.5f);
    c.d->AddCircleFilled(bm, badge_r, ui::alpha(ui::kGold, vis));
    ui::diamond(c, bm, badge_r * 0.5f, ui::alpha(ui::kGoldInk, vis));

    const float tx = a.x + 58 * s;
    const float room = b.x - tx - 16 * s;
    char pts[24];
    snprintf(pts, sizeof pts, "%d pts", active_toast.item.points);
    const float pw = ui::size_of(c.f.strong, 12 * s, pts).x;
    ui::text(c, c.f.heading, 12 * s, ImVec2(tx, a.y + 12 * s), ui::alpha(ui::kGoldHi, vis), ach_i18n::tr("ACHIEVEMENT UNLOCKED"));
    ui::text(c, c.f.strong, 12 * s, ImVec2(b.x - 16 * s - pw, a.y + 12 * s), ui::alpha(ui::kAccent, vis), pts);

    const std::string title = fit_text(c.f.strong, 17 * s, room, active_toast.item.title);
    ui::text(c, c.f.strong, 17 * s, ImVec2(tx, a.y + 30 * s), ui::alpha(ui::kInkBright, vis), title.c_str());

    const std::string desc = fit_text(c.f.body, 13.5f * s, room, active_toast.item.description);
    ui::text(c, c.f.body, 13.5f * s, ImVec2(tx, a.y + 54 * s), ui::alpha(ui::kSoft, vis), desc.c_str());
}

void achievements_page_reset() {
    page_cat = -1;
    page_sel = 0;
    page_scroll_at = 0;
    page_scroll_want = 0;
    page_scrolled_to = -1;
    page_wheel = 0;
}

void achievements_draw_page(ui::Ctx& c, const MkwVkHost* host, menu_hit::Map& hits, float cx0, float cx1, float hx0, float hx1,
                            bool narrow, float hh, float ease_step) {
    const float s = c.s;
    int unlocked = 0, total = 0, pts_earned = 0, pts_total = 0, paused = 0;
    if (host && host->achievement_summary)
        host->achievement_summary(&unlocked, &total, &pts_earned, &pts_total, &paused);

    const std::vector<GameAchievementInfo> items = collect_filtered(host);
    const int count = (int)items.size();
    page_sel = count ? std::clamp(page_sel, 0, count - 1) : 0;

    const ui::Prompt prompt_list[3] = {{ui::kUpDown, "Choose"}, {ui::kLeftRight, ach_i18n::tr("Category")}, {ui::kBack, "Back"}};
    const float bar_top = ui::prompt_bar_top(c);
    float bottom = std::min(c.h - c.safe, bar_top) - 10 * s;

    // Detail box on the right (or bottom if narrow)
    const GameAchievementInfo* sel_item = count ? &items[page_sel] : nullptr;
    const bool secret_locked = sel_item && sel_item->hidden && !sel_item->unlocked;
    const char* d_title = !sel_item ? "Achievements" : secret_locked ? "Secret Achievement" : sel_item->title;
    const char* d_desc = ach_i18n::tr(!sel_item ? "No achievements registered."
                                    : secret_locked ? "Keep playing to reveal this secret achievement."
                                                    : sel_item->description);
    std::string d_meta;
    if (sel_item) {
        char buf[192];
        const char* cat_lbl = ach_i18n::tr(category_name(sel_item->category));
        if (sel_item->unlocked) {
            const std::string when = format_unlock_date(sel_item->unlocked_at);
            if (when.empty())
                snprintf(buf, sizeof buf, ach_i18n::tr("%s · %d pts · Unlocked"), cat_lbl, sel_item->points);
            else
                snprintf(buf, sizeof buf, ach_i18n::tr("%s · %d pts · Unlocked on %s"), cat_lbl, sel_item->points, when.c_str());
        } else if (sel_item->target > 1) {
            snprintf(buf, sizeof buf, ach_i18n::tr("%s · %d pts · Progress: %d / %d"), cat_lbl, sel_item->points,
                     sel_item->progress, sel_item->target);
        } else {
            snprintf(buf, sizeof buf, ach_i18n::tr("%s · %d pts · Locked"), cat_lbl, sel_item->points);
        }
        d_meta = buf;
    }

    auto draw_detail = [&](float y_min, float y_max, float y0) {
        const float w = hx1 - hx0 - 48 * s;
        const float th = ui::para(c, c.f.body, 18 * s, ImVec2(), 0, d_desc, w, false);
        const float mh = d_meta.empty() ? 0 : ui::para(c, c.f.body, 15.5f * s, ImVec2(), 0, d_meta.c_str(), w - 18 * s, false);
        const float body = std::max(72 * s, th + (mh > 0 ? 14 * s + mh : 0));
        const float fixed = 22 * s + 32 * s + 22 * s;
        float top_y = y0 < 0 ? std::max(y_min, (y_min + y_max - fixed - body) * 0.5f) : y0;
        if (top_y + fixed + body > y_max) top_y = std::max(y_min, y_max - fixed - body);
        const float y1 = std::min(top_y + fixed + body, y_max);
        ui::box(c, ImVec2(hx0, top_y), ImVec2(hx1, y1));
        c.d->PushClipRect(ImVec2(hx0, top_y), ImVec2(hx1, y1), true);
        float y = top_y + 22 * s;
        const std::string ft = fit_text(c.f.heading, 21 * s, w, d_title);
        ui::text(c, c.f.heading, 21 * s, ImVec2(hx0 + 24 * s, y), sel_item && sel_item->unlocked ? ui::kGoldHi : ui::kInk, ft.c_str());
        y += 32 * s;
        ui::para(c, c.f.body, 18 * s, ImVec2(hx0 + 24 * s, y), ui::kInk, d_desc, w);
        if (!d_meta.empty()) {
            const float hy = y + th + 14 * s;
            c.d->AddRectFilled(ImVec2(hx0 + 24 * s, hy + 2 * s), ImVec2(hx0 + 26.5f * s, hy + mh - 2 * s),
                               sel_item && sel_item->unlocked ? ui::kGoldHi : ui::kAccent, s);
            ui::para(c, c.f.body, 15.5f * s, ImVec2(hx0 + 40 * s, hy), ui::kSoft, d_meta.c_str(), w - 18 * s);
        }
        c.d->PopClipRect();
    };

    if (narrow) {
        const float help_h = (bottom - hh) * 0.34f;
        bottom = std::min(bar_top, c.h - c.safe) - help_h - 16 * s;
        draw_detail(bottom + 8 * s, bar_top - 10 * s, bottom + 8 * s);
    } else {
        draw_detail(hh + 18 * s, bar_top - 12 * s, -1);
    }

    const float rx0 = cx0 + 44 * s, rx1 = cx1 - 44 * s;
    float y_cur = hh + 18 * s;

    // Summary header + overall completion bar
    {
        char sum[160];
        const int pct = total > 0 ? (unlocked * 100) / total : 0;
        snprintf(sum, sizeof sum, ach_i18n::tr("Unlocked %d / %d (%d%%) · %d / %d pts"), unlocked, total, pct, pts_earned, pts_total);
        ui::text_mid(c, c.f.heading, 18 * s, rx0, y_cur + 12 * s, ui::kInkBright, sum);
        const float bar_y = y_cur + 28 * s;
        c.d->AddRectFilled(ImVec2(rx0, bar_y), ImVec2(rx1, bar_y + 6 * s), ui::kCellDark, 3 * s);
        if (total > 0 && unlocked > 0) {
            const float fill_w = (rx1 - rx0) * (float)unlocked / (float)total;
            c.d->AddRectFilled(ImVec2(rx0, bar_y), ImVec2(rx0 + std::max(6 * s, fill_w), bar_y + 6 * s), ui::kGoldHi, 3 * s);
        }
        y_cur += 42 * s;
    }

    // Cheat-pause warning notice
    if (paused != GAME_ACH_ACTIVE) {
        const char* msg = paused == GAME_ACH_PAUSED_CHEAT_ACTIVE
                            ? "Paused: Debug cheats active (turn off cheats to resume unlocking)"
                            : "Paused: Cheat used this session (reload a save to resume unlocking)";
        const ImU32 warn_bg = ui::rgba(140, 48, 28, 220), warn_edge = ui::rgba(230, 120, 70, 220);
        c.d->AddRectFilled(ImVec2(rx0, y_cur), ImVec2(rx1, y_cur + 28 * s), warn_bg, 4 * s);
        c.d->AddRect(ImVec2(rx0, y_cur), ImVec2(rx1, y_cur + 28 * s), warn_edge, 4 * s);
        const std::string wm = fit_text(c.f.strong, 13.5f * s, rx1 - rx0 - 20 * s, msg);
        ui::text_mid(c, c.f.strong, 13.5f * s, rx0 + 10 * s, y_cur + 14 * s, ui::kInkBright, wm.c_str());
        y_cur += 34 * s;
    }

    // Category filter strip (-1 = All, 0..5 = categories)
    {
        float cx = rx0;
        const float ch = 26 * s;
        for (int cat = -1; cat < GAME_ACH_CATEGORY_COUNT; cat++) {
            const char* lbl = ach_i18n::tr(category_name(cat));
            const float cw = ui::size_of(c.f.body, 13.5f * s, lbl).x + 16 * s;
            if (cx + cw > rx1) break;
            const bool active = cat == page_cat;
            const ImVec2 pa(cx, y_cur), pb(cx + cw, y_cur + ch);
            c.d->AddRectFilled(pa, pb, active ? ui::kGold : ui::kCellName, 4 * s);
            c.d->AddRect(pa, pb, ui::kEdge, 4 * s);
            ui::text_mid_centre(c, active ? c.f.strong : c.f.body, 13.5f * s, (pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f,
                                active ? ui::kGoldInk : ui::kSoft, lbl);
            hits.add(pa.x, pa.y, pb.x, pb.y, menu_hit::kListLine, cat + 1, 0, 0, 0, 0, 1);
            cx += cw + 6 * s;
        }
        y_cur += 34 * s;
    }

    // Scrollable achievement rows
    const float top = y_cur, rh = 46 * s, pitch = 52 * s;
    const int fit = std::max(1, (int)((bottom - top) / pitch));
    const int wheel = std::exchange(page_wheel, 0);
    if (count <= fit) page_scroll_want = 0;
    else {
        page_scroll_want -= (float)wheel;
        if (page_sel != page_scrolled_to) {
            const int margin = fit > 4 ? 1 : 0;
            if (page_sel - margin < page_scroll_want) page_scroll_want = (float)(page_sel - margin);
            if (page_sel + margin + 1 > page_scroll_want + fit) page_scroll_want = (float)(page_sel + margin + 1 - fit);
        }
        page_scroll_want = std::round(std::clamp(page_scroll_want, 0.0f, (float)(count - fit)));
    }
    page_scrolled_to = page_sel;
    page_scroll_at += (page_scroll_want - page_scroll_at) * ease_step;
    if (std::fabs(page_scroll_want - page_scroll_at) < 0.01f) page_scroll_at = page_scroll_want;

    if (count > fit) {
        const float sb_x = cx0 + 20 * s, sb_top = top, sb_bot = top + fit * pitch - (pitch - rh);
        const float span = sb_bot - sb_top;
        c.d->AddRectFilled(ImVec2(sb_x - 2 * s, sb_top), ImVec2(sb_x + 2 * s, sb_bot), ui::rgba(0, 0, 0, 140), 2 * s);
        c.d->AddRectFilled(ImVec2(sb_x - 2 * s, sb_top + span * page_scroll_at / count),
                           ImVec2(sb_x + 2 * s, sb_top + span * (page_scroll_at + fit) / count), ui::kAccent, 2 * s);
    }

    c.d->PushClipRect(ImVec2(cx0, top - 6 * s), ImVec2(cx1, bottom + 6 * s), true);
    for (int i = 0; i < count; i++) {
        const float y = top + (i - page_scroll_at) * pitch;
        if (y + rh < top - 6 * s || y > bottom + 6 * s) continue;
        const GameAchievementInfo& it = items[i];
        const bool sel = i == page_sel;
        const bool sec = it.hidden && !it.unlocked;
        const ImVec2 a(rx0, y), b(rx1, y + rh);

        c.d->AddRectFilled(a, b, sel ? ui::kCellNameSel : ui::kCellName, ui::kRound * s);
        c.d->AddRect(a, b, ui::kEdge, ui::kRound * s, 0, std::max(1.0f, s));
        if (sel) c.d->AddRectFilled(a, ImVec2(a.x + 4 * s, b.y), ui::kGoldHi, ui::kRound * s, ImDrawFlags_RoundCornersLeft);

        // Status diamond
        const ImVec2 dm(a.x + 20 * s, (a.y + b.y) * 0.5f);
        if (it.unlocked) ui::diamond(c, dm, 5.5f * s, ui::kGoldHi);
        else c.d->AddCircle(dm, 4.5f * s, ui::kDim, 0, std::max(1.2f, s));

        char right_lbl[32];
        if (it.unlocked) snprintf(right_lbl, sizeof right_lbl, "%d pts", it.points);
        else if (it.target > 1) snprintf(right_lbl, sizeof right_lbl, "%d / %d", it.progress, it.target);
        else snprintf(right_lbl, sizeof right_lbl, "%d pts", it.points);
        const float rw = ui::size_of(c.f.strong, 14 * s, right_lbl).x;
        const ImU32 rcol = it.unlocked ? ui::kGoldHi : ui::kDim;
        ui::text_mid_right(c, c.f.strong, 14 * s, b.x - 14 * s, (a.y + b.y) * 0.5f, rcol, right_lbl);

        const float title_room = b.x - a.x - 48 * s - rw - 16 * s;
        const std::string t = fit_text(sel ? c.f.strong : c.f.body, 17 * s, title_room, sec ? "Secret Achievement" : it.title);
        const ImU32 tcol = it.unlocked ? (sel ? ui::kInkBright : ui::kGoldHi) : (sel ? ui::kInkBright : ui::kSoft);
        const float ty = (it.target > 1 && !it.unlocked) ? a.y + 16 * s : (a.y + b.y) * 0.5f;
        ui::text_mid(c, sel ? c.f.strong : c.f.body, 17 * s, a.x + 36 * s, ty, tcol, t.c_str());

        if (it.target > 1 && !it.unlocked) {
            const float px0 = a.x + 36 * s, px1 = b.x - 14 * s - rw - 14 * s, py = b.y - 10 * s;
            c.d->AddRectFilled(ImVec2(px0, py), ImVec2(px1, py + 4 * s), ui::kCellDark, 2 * s);
            if (it.progress > 0) {
                const float fw = (px1 - px0) * (float)std::clamp(it.progress, 0, it.target) / (float)it.target;
                c.d->AddRectFilled(ImVec2(px0, py), ImVec2(px0 + std::max(4 * s, fw), py + 4 * s), ui::kAccent, 2 * s);
            }
        }
        hits.add(a.x, std::max(y, top - 6 * s), b.x, std::min(y + rh, bottom + 6 * s), menu_hit::kRow, i);
    }
    c.d->PopClipRect();
    ui::prompt_bar(c, prompt_list, 3);
}

bool achievements_page_input(const MkwVkHost* host, bool up, bool down, bool left, bool right, int wheel, const menu_hit::Hit& hit,
                             bool mouse_moved, bool mouse_pressed) {
    bool changed = false;
    const std::vector<GameAchievementInfo> items = collect_filtered(host);
    const int count = (int)items.size();
    if (wheel) page_wheel += wheel, changed = true;

    if (hit.part == menu_hit::kRow && (mouse_moved || mouse_pressed) && hit.index >= 0 && hit.index < count && hit.index != page_sel) {
        page_sel = hit.index;
        page_scrolled_to = page_sel;
        changed = true;
    }
    if (mouse_pressed && hit.part == menu_hit::kListLine && hit.side == 1) {
        const int next_cat = hit.index - 1;
        if (next_cat >= -1 && next_cat < GAME_ACH_CATEGORY_COUNT && next_cat != page_cat) {
            page_cat = next_cat;
            page_sel = 0;
            page_scroll_at = page_scroll_want = 0;
            page_scrolled_to = -1;
            changed = true;
        }
    }
    if (left || right) {
        const int span = GAME_ACH_CATEGORY_COUNT + 1;
        page_cat = ((page_cat + 1 + (right ? 1 : span - 1)) % span) - 1;
        page_sel = 0;
        page_scroll_at = page_scroll_want = 0;
        page_scrolled_to = -1;
        changed = true;
    }
    if (count > 0 && (up || down)) {
        page_sel = (page_sel + count + (down ? 1 : -1)) % count;
        changed = true;
    }
    return changed;
}

} // namespace mkwvk
