// Down but not out's HUD, drawn in the existing ImGui pass (gpu/vk/vk_menu.cpp calls it beside the Co-op overlay): "You are down 0:41" and the ring of the friend who helps him up,
// "Watching <name>", "Hold A to revive <name>" and the ring of that help. The three situations follow daurosk/oot-remake-multiplayer's coop_dbno_draw (docs/coop.md, "Credits for ported
// work"); the drawing is Longshot's own. Names are literal data (never a format, never translated); the words are English, like the Co-op tab's status words.
#include "vk_coop_downed_hud.h"
#include "vk_menu.h"
#include "vk_ui.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace mkwvk {
bool coop_downed_hud_read(MkwVkCoopDownedHud& out) {
    out = MkwVkCoopDownedHud{};
    if (!host || !host->coop_downed_hud || !host->coop_downed_hud(&out)) {
        out = MkwVkCoopDownedHud{};
        return false;
    }
    out.name[sizeof out.name - 1] = 0;
    return out.kind >= HOS_COOP_HUD_DOWN && out.kind <= HOS_COOP_HUD_REVIVE;
}
void coop_downed_hud_draw(ui::Ctx& c, const MkwVkCoopDownedHud& hud) {
    char name[sizeof hud.name];
    std::memcpy(name, hud.name, sizeof name);
    name[sizeof name - 1] = 0;
    char line[2][96] = {"", ""};
    float progress = -1.0f;   // the ring of a friend's help, 0 to 1; below 0 no ring
    if (hud.kind == HOS_COOP_HUD_DOWN) {
        std::snprintf(line[0], sizeof line[0], "You are down %u:%02u", (unsigned)hud.left_s / 60, (unsigned)hud.left_s % 60);
        if (hud.helped) {
            std::snprintf(line[1], sizeof line[1], "%s is helping you up", name);
            progress = hud.progress / 255.0f;
        }
    } else if (hud.kind == HOS_COOP_HUD_WATCH) {
        if (name[0]) std::snprintf(line[0], sizeof line[0], "Watching %s", name);
        else std::snprintf(line[0], sizeof line[0], "Watching");
    } else if (hud.kind == HOS_COOP_HUD_REVIVE) {
        std::snprintf(line[0], sizeof line[0], "Hold A to revive %s", name);
        progress = hud.progress / 255.0f;
    } else {
        return;
    }
    const float base[2] = {22 * c.s, 17 * c.s}, pad = 10 * c.s, gap = 6 * c.s, radius = 20 * c.s, thick = std::max(2.0f, 3 * c.s);
    const float room = std::max(1.0f, c.w - 2 * pad);
    float size[2] = {base[0], base[1]}, width[2] = {0, 0};
    for (int i = 0; i < 2; i++) {
        if (!line[i][0]) continue;
        width[i] = ui::size_of(c.f.body, size[i], line[i]).x;
        if (width[i] > room) {   // a long name: the line shrinks to the screen, to a floor of 8 points
            size[i] = std::max(size[i] * room / width[i], 8 * c.s);
            width[i] = ui::size_of(c.f.body, size[i], line[i]).x;
        }
    }
    const bool ring = progress >= 0.0f, second = line[1][0] != 0;
    const float inner = std::max(width[0], width[1]);   // the ring (40 points) is narrower than the shortest caption, so the text sets the box's width
    const float bw = inner + 2 * pad, bh = 2 * pad + (ring ? 2 * radius + gap : 0.0f) + size[0] + (second ? gap + size[1] : 0.0f);
    const float cx = c.w * 0.5f, x0 = std::max(0.0f, cx - bw * 0.5f), y1 = c.h * 0.80f, y0 = std::max(0.0f, y1 - bh);
    c.d->AddRectFilled(ImVec2(x0, y0), ImVec2(std::min(c.w, x0 + bw), y0 + bh), ui::kBox, 6 * c.s);
    float y = y0 + pad;
    if (ring) {
        const ImVec2 centre(cx, y + radius);
        c.d->AddCircle(centre, radius, ui::alpha(ui::kInkBright, 0.30f), 40, thick);
        if (progress > 0.0f) {
            const float a0 = -1.5707963f, a1 = a0 + 6.2831853f * progress;   // from the top, clockwise
            c.d->PathArcTo(centre, radius, a0, a1, 40);
            c.d->PathStroke(ui::kGoldHi, 0, thick);
        }
        y += 2 * radius + gap;
    }
    c.d->AddText(c.f.body, size[0], ImVec2(cx - width[0] * 0.5f, y), ui::kInkBright, line[0]);
    if (second) c.d->AddText(c.f.body, size[1], ImVec2(cx - width[1] * 0.5f, y + size[0] + gap), ui::kSoft, line[1]);
}
}
