// (longshot) Script mods' UI: the layout (modui_layout.h). Plain arithmetic over a snapshot, no ImGui and no Vulkan: the text's
// sizes come from TextMeasure.
#include "modui_layout.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mkwvk::modui {

namespace {
constexpr float kInf = 1e30f;
bool unlimited(float v) { return !(v >= 0) || v >= kInf; }

bool leaf(int t) {
    switch (t) {
    case MKWVK_UI_TEXT: case MKWVK_UI_IMAGE: case MKWVK_UI_ICON: case MKWVK_UI_PROGRESS: case MKWVK_UI_BUTTON_PROMPT:
    case MKWVK_UI_CANVAS: case MKWVK_UI_SPACER: case MKWVK_UI_DIVIDER: case MKWVK_UI_TOGGLE: case MKWVK_UI_CHOICE:
    case MKWVK_UI_SLIDER: case MKWVK_UI_TEXT_INPUT: case MKWVK_UI_KEYBIND:
        return true;
    default:
        return false;
    }
}
int align_of(const MkwVkUiNode& n) {
    if (n.type == MKWVK_UI_BUTTON || n.type == MKWVK_UI_BADGE) return MKWVK_UI_ALIGN_CENTER;
    if (n.align != MKWVK_UI_ALIGN_DEFAULT) return n.align;
    // (a World root's children centred over its point, as a label is)
    return n.type == MKWVK_UI_ROW || n.type == MKWVK_UI_WORLD ? MKWVK_UI_ALIGN_CENTER : MKWVK_UI_ALIGN_STRETCH;
}
int justify_of(const MkwVkUiNode& n) {
    return n.type == MKWVK_UI_BUTTON || n.type == MKWVK_UI_BADGE ? (int)MKWVK_UI_JUSTIFY_CENTER : (int)n.justify;
}
/// An input that takes the room it is given (kInputW with none): the first to give it up in a row too wide
bool fills(const MkwVkUiNode& n) {
    return n.type == MKWVK_UI_TOGGLE || n.type == MKWVK_UI_CHOICE || n.type == MKWVK_UI_SLIDER || n.type == MKWVK_UI_TEXT_INPUT ||
           n.type == MKWVK_UI_KEYBIND;
}
int count_children(const MkwVkUiSnapshot& s, int node) {
    int k = 0;
    for (int c = s.nodes[node].first; c >= 0; c = s.nodes[c].next) k++;
    return k;
}
int child_at(const MkwVkUiSnapshot& s, int node, int index) {
    int k = 0;
    for (int c = s.nodes[node].first; c >= 0; c = s.nodes[c].next, k++)
        if (k == index) return c;
    return -1;
}
}  // namespace

float text_px(const MkwVkUiSnapshot& s, int node) {
    const MkwVkUiNode& n = s.nodes[node];
    if (n.size > 0) return n.size;
    if (n.parent >= 0 && s.nodes[n.parent].type == MKWVK_UI_BADGE) return kTextSmall;
    return kTextBody;
}

bool text_wraps(const MkwVkUiSnapshot& s, int node) {
    const MkwVkUiNode& n = s.nodes[node];
    if (n.flags & MKWVK_UI_FLAG_HAS_WRAP) return (n.flags & MKWVK_UI_FLAG_WRAP) != 0;
    return !(n.parent >= 0 && (s.nodes[n.parent].type == MKWVK_UI_BUTTON || s.nodes[n.parent].type == MKWVK_UI_BADGE));
}

bool horizontal(int t) { return t == MKWVK_UI_ROW || t == MKWVK_UI_BUTTON || t == MKWVK_UI_BADGE; }

void padding_of(const MkwVkUiNode& n, float out[4]) {
    if (n.flags & MKWVK_UI_FLAG_HAS_PADDING) {
        memcpy(out, n.padding, sizeof n.padding);
        return;
    }
    float y = 0, x = 0;
    if (n.type == MKWVK_UI_WINDOW || n.type == MKWVK_UI_DEBUG_PAGE) y = x = kWindowPad;   // (a debug page: a window's body)
    else if (n.type == MKWVK_UI_BUTTON) y = kButtonPadY, x = kButtonPadX;
    else if (n.type == MKWVK_UI_BADGE) y = kBadgePadY, x = kBadgePadX;
    out[0] = out[2] = y, out[1] = out[3] = x;
}

float gap_of(const MkwVkUiNode& n) {
    if (n.flags & MKWVK_UI_FLAG_HAS_GAP) return n.gap;
    switch (n.type) {
    case MKWVK_UI_LIST: return kListGap;
    case MKWVK_UI_BUTTON: case MKWVK_UI_BADGE: return 8;
    case MKWVK_UI_STACK: return 0;
    default: return kGap;
    }
}

Layout::Layout(const MkwVkUiSnapshot& s, const TextMeasure& m, const Inputs& in, MeasureMemo* memo)
    : memo_(memo ? memo : &own_), s_(s), m_(m), in_(in) {
    out.assign(s.nnodes, Laid{});
    if (!memo_->valid || memo_->by_node.size() != s.nnodes) memo_->reset(s.nnodes, memo_->key);
}

static void measure_text(const TextMeasure& m, const char* t, size_t n, float px, bool bold, float wrap, float* w, float* h) {
    *w = 0, *h = 0;
    if (!t || !m.size) return;
    m.size(m.user, t, n, px, bold, wrap, w, h);
}

void Layout::text_size(int node, float max_w, float* w, float* h) {
    const MkwVkUiNode& n = s_.nodes[node];
    const bool wrap = text_wraps(s_, node);
    measure_text(m_, n.text ? n.text : "", n.text_len, text_px(s_, node), (n.flags & MKWVK_UI_FLAG_BOLD) != 0,
                 wrap && !unlimited(max_w) ? max_w : 0, w, h);
}

void Layout::flex(int node, float iw, float ih, bool definite, std::vector<Item>& items, std::vector<int>& line_end,
                  std::vector<float>& line_cross) {
    const MkwVkUiNode& n = s_.nodes[node];
    const bool horiz = horizontal(n.type);
    const float gap = gap_of(n), main_room = horiz ? iw : ih;
    const bool wrap = (n.type == MKWVK_UI_ROW || n.type == MKWVK_UI_COLUMN) && (n.flags & MKWVK_UI_FLAG_WRAP);
    items.clear(), line_end.clear(), line_cross.clear();
    for (int c = n.first; c >= 0; c = s_.nodes[c].next) {
        const MkwVkUiNode& cn = s_.nodes[c];
        float cw = 0, ch = 0;
        measure(c, iw, horiz ? ih : kInf, &cw, &ch);
        float grow = cn.grow, main = horiz ? cw : ch, cross = horiz ? ch : cw;
        if (cn.type == MKWVK_UI_SPACER) {
            if (cn.size <= 0 && grow <= 0) grow = 1;
            main = cn.size, cross = 0;
        } else if (cn.type == MKWVK_UI_DIVIDER) {
            main = kDividerT + 2 * kDividerMargin, cross = 0;
        }
        items.push_back(Item{c, main, cross, grow, (cn.flags & (horiz ? MKWVK_UI_FLAG_HAS_HEIGHT : MKWVK_UI_FLAG_HAS_WIDTH)) != 0});
    }
    size_t i = 0;
    while (i < items.size()) {
        size_t j = i + 1;
        float used = items[i].main;
        while (j < items.size() && (!wrap || unlimited(main_room) || used + gap + items[j].main <= main_room))
            used += gap + items[j++].main;
        if (!unlimited(main_room)) {
            const float free = main_room - used;
            float grow = 0;
            for (size_t k = i; k < j; k++) grow += items[k].grow;
            if (free > 0 && definite && grow > 0) {
                for (size_t k = i; k < j; k++) items[k].main += free * items[k].grow / grow;
            } else if (free < 0 && horiz) {
                // (a row too wide: first the inputs that take whatever room they are given (a Toggle, Choice, Slider,
                // TextInput or Keybind, kInputW with none) give up what they have past kInputMinW, so a Button or a Text
                // beside one keeps its own width (a slider's Tune button whole, not "T..."); then, still too wide, what
                // has no width of its own gives up its share)
                const auto own_width = [&](const MkwVkUiNode& cn) {
                    return (cn.flags & MKWVK_UI_FLAG_HAS_WIDTH) || cn.type == MKWVK_UI_SPACER || cn.type == MKWVK_UI_DIVIDER;
                };
                std::vector<bool> changed(j - i, false);
                float spare = 0;
                for (size_t k = i; k < j; k++)
                    if (fills(s_.nodes[items[k].node]) && !own_width(s_.nodes[items[k].node]))
                        spare += std::max(0.0f, items[k].main - kInputMinW);
                const float take = std::min(spare, -free);
                for (size_t k = i; k < j && take > 0; k++) {
                    if (!fills(s_.nodes[items[k].node]) || own_width(s_.nodes[items[k].node])) continue;
                    items[k].main -= take * std::max(0.0f, items[k].main - kInputMinW) / spare;
                    changed[k - i] = true;
                }
                const float left = free + take;   // (what is still too wide: negative, or 0)
                float shrinkable = 0;
                for (size_t k = i; k < j && left < 0; k++)
                    if (!own_width(s_.nodes[items[k].node])) shrinkable += items[k].main;
                const float keep = shrinkable > 0 && left < 0 ? std::max(0.0f, (shrinkable + left) / shrinkable) : 1.0f;
                for (size_t k = i; k < j; k++) {
                    if (keep < 1.0f && !own_width(s_.nodes[items[k].node])) items[k].main *= keep, changed[k - i] = true;
                    if (!changed[k - i]) continue;
                    float cw = 0, ch = 0;
                    measure(items[k].node, items[k].main, ih, &cw, &ch);   // (narrower: its text wraps, taller)
                    items[k].cross = ch;
                }
            } else if (free < 0 && definite) {   // (a column too tall: its Scroll and List children give up room)
                float give = 0;
                for (size_t k = i; k < j; k++) {
                    const int t = s_.nodes[items[k].node].type;
                    if ((t == MKWVK_UI_SCROLL || t == MKWVK_UI_LIST) && !(s_.nodes[items[k].node].flags & MKWVK_UI_FLAG_HAS_HEIGHT))
                        give += std::max(0.0f, items[k].main - kScrollMinH);
                }
                const float take = std::min(give, -free);
                for (size_t k = i; k < j && give > 0; k++) {
                    const int t = s_.nodes[items[k].node].type;
                    if ((t == MKWVK_UI_SCROLL || t == MKWVK_UI_LIST) && !(s_.nodes[items[k].node].flags & MKWVK_UI_FLAG_HAS_HEIGHT))
                        items[k].main -= take * std::max(0.0f, items[k].main - kScrollMinH) / give;
                }
            }
        }
        float cross = 0;
        for (size_t k = i; k < j; k++) cross = std::max(cross, items[k].cross);
        line_end.push_back((int)j);
        line_cross.push_back(cross);
        i = j;
    }
}

void Layout::measure(int node, float max_w, float max_h, float* w, float* h) {
    if (unlimited(max_w)) max_w = kInf;   // (one key for every "no limit")
    if (unlimited(max_h)) max_h = kInf;
    std::vector<MeasureMemo::Entry>& seen = memo_->by_node[(size_t)node];
    for (const MeasureMemo::Entry& e : seen)
        if (e.max_w == max_w && e.max_h == max_h) {
            *w = e.w, *h = e.h;
            return;
        }
    memo_->calls++;
    measure_node(node, max_w, max_h, w, h);
    const MeasureMemo::Entry e{max_w, max_h, *w, *h};
    std::vector<MeasureMemo::Entry>& again = memo_->by_node[(size_t)node];   // (measure_node's children only touch theirs)
    if (again.size() < MeasureMemo::kPerNode) {
        again.push_back(e);
    } else {
        uint8_t& at = memo_->next[(size_t)node];
        again[at] = e;
        at = (uint8_t)((at + 1) % MeasureMemo::kPerNode);
    }
}

void Layout::measure_node(int node, float max_w, float max_h, float* w, float* h) {
    const MkwVkUiNode& n = s_.nodes[node];
    const bool fw = (n.flags & MKWVK_UI_FLAG_HAS_WIDTH) != 0, fh = (n.flags & MKWVK_UI_FLAG_HAS_HEIGHT) != 0;
    if (fw) max_w = n.width;
    if (fh) max_h = n.height;
    float pad[4];
    padding_of(n, pad);
    const float iw = unlimited(max_w) ? kInf : std::max(0.0f, max_w - pad[1] - pad[3]);
    const float ih = unlimited(max_h) ? kInf : std::max(0.0f, max_h - pad[0] - pad[2]);
    const float gap = gap_of(n);
    float cw = 0, ch = 0;
    switch (n.type) {
    case MKWVK_UI_TEXT: text_size(node, iw, &cw, &ch); break;
    case MKWVK_UI_IMAGE: {   // (its picture's own size, a virtual px a pixel; one side given: the other kept in proportion)
        float pw = kImagePlace, ph = kImagePlace;
        if (n.image >= 0 && (uint32_t)n.image < s_.nimages && s_.images[n.image].state == MKWVK_UI_IMAGE_READY &&
            s_.images[n.image].w && s_.images[n.image].h)
            pw = (float)s_.images[n.image].w, ph = (float)s_.images[n.image].h;
        if (fw && !fh) cw = n.width, ch = n.width * ph / pw;
        else if (fh && !fw) ch = n.height, cw = n.height * pw / ph;
        else cw = pw, ch = ph;
        if (!fw && !fh && !unlimited(iw) && cw > iw) ch = ch * iw / cw, cw = iw;   // (no wider than its room, in proportion)
        break;
    }
    case MKWVK_UI_ICON: cw = ch = text_px(s_, node); break;
    case MKWVK_UI_CANVAS: break;
    case MKWVK_UI_PROGRESS: cw = unlimited(iw) ? kProgressW : std::min(kProgressW, iw), ch = kProgressH; break;
    case MKWVK_UI_BUTTON_PROMPT:
        if (n.prompt == MKWVK_UI_PROMPT_KEY) {
            measure_text(m_, n.key ? n.key : "", n.key ? strlen(n.key) : 0, kTextSmall, true, 0, &cw, &ch);
            cw = std::max(kPromptH, cw + 20);
        } else {
            cw = n.prompt == MKWVK_UI_PROMPT_TABS || (n.prompt == MKWVK_UI_PROMPT_UPDOWN || n.prompt == MKWVK_UI_PROMPT_LEFTRIGHT)
                     ? 2 * kPromptH + 4 : kPromptH;
        }
        ch = kPromptH;
        break;
    case MKWVK_UI_SPACER: cw = ch = n.size; break;
    case MKWVK_UI_DIVIDER: cw = ch = kDividerT + 2 * kDividerMargin; break;
    case MKWVK_UI_TOGGLE: case MKWVK_UI_CHOICE: case MKWVK_UI_SLIDER: case MKWVK_UI_TEXT_INPUT: case MKWVK_UI_KEYBIND:
        cw = unlimited(iw) ? kInputW : iw, ch = kRowH;
        if (n.type == MKWVK_UI_TEXT_INPUT && (n.flags & MKWVK_UI_FLAG_MULTILINE)) {   // (12: as tall as its lines, wrapped)
            float tw = 0, th = 0;
            measure_text(m_, n.text ? n.text : "", n.text_len, kTextBody, false, std::max(1.0f, cw * 0.55f), &tw, &th);
            ch = std::max(kRowH, th + 16);
        }
        break;
    case MKWVK_UI_STACK: case MKWVK_UI_COMPARE:
        for (int c = n.first; c >= 0; c = s_.nodes[c].next) {
            float a = 0, b = 0;
            measure(c, iw, ih, &a, &b);
            cw = std::max(cw, a), ch = std::max(ch, b);
        }
        break;
    case MKWVK_UI_GRID: {
        const int cols = std::max(1, n.columns > 0 ? n.columns : 2);
        float cell = 0;
        if (unlimited(iw)) {
            for (int c = n.first; c >= 0; c = s_.nodes[c].next) {
                float a = 0, b = 0;
                measure(c, kInf, kInf, &a, &b);
                cell = std::max(cell, a);
            }
        } else {
            cell = std::max(0.0f, (iw - gap * (float)(cols - 1)) / (float)cols);
        }
        int k = 0, rows = 0;
        float row_h = 0;
        for (int c = n.first; c >= 0; c = s_.nodes[c].next, k++) {
            float a = 0, b = 0;
            measure(c, cell, kInf, &a, &b);
            row_h = std::max(row_h, b);
            if (k % cols == cols - 1 || s_.nodes[c].next < 0) ch += row_h + (rows++ ? gap : 0), row_h = 0;
        }
        cw = cell * (float)cols + gap * (float)(cols - 1);
        break;
    }
    case MKWVK_UI_TABS: {
        for (int c = node == in_.strip_away ? -1 : n.first; c >= 0; c = s_.nodes[c].next) {   // (its strip's titles)
            float a = 0, b = 0;
            const char* t = s_.nodes[c].title ? s_.nodes[c].title : "";
            measure_text(m_, t, strlen(t), kTextBody, true, 0, &a, &b);
            cw += a + 48;
        }
        const int count = count_children(s_, node);   // (the tab place() shows: the same clamp)
        int sel = (n.flags & MKWVK_UI_FLAG_HAS_SELECTED) ? n.selected : in_.tab ? in_.tab[node] : 0;
        sel = count ? std::clamp(sel, 0, count - 1) : 0;
        const int shown = child_at(s_, node, sel);
        float a = 0, b = 0;
        const float strip = node == in_.strip_away ? 0 : kTabStrip + gap;   // (its strip drawn elsewhere: no room for it)
        if (shown >= 0) measure(shown, iw, unlimited(ih) ? kInf : ih - strip, &a, &b);
        cw = std::max(cw, a), ch = strip + b;
        break;
    }
    default: {   // (the flex containers: Row, Column, Scroll, List, Section, Tab, Button, Badge and the surfaces)
        float top = 0;
        if (n.type == MKWVK_UI_SECTION && n.title) {
            float a = 0, b = 0;
            measure_text(m_, n.title, strlen(n.title), kTextTitle, true, unlimited(iw) ? 0 : iw, &a, &b);
            top = b + kSectionGap, cw = a;
        }
        std::vector<Item> items;
        std::vector<int> ends;
        std::vector<float> crosses;
        const bool scrolls = n.type == MKWVK_UI_SCROLL || n.type == MKWVK_UI_LIST;
        flex(node, iw, scrolls || unlimited(ih) ? kInf : ih - top, false, items, ends, crosses);
        const bool horiz = horizontal(n.type);
        float main = 0, cross = 0;
        size_t i = 0;
        for (size_t l = 0; l < ends.size(); l++) {
            float used = 0;
            for (size_t k = i; k < (size_t)ends[l]; k++) used += (k > i ? gap : 0) + items[k].main;
            main = std::max(main, used);
            cross += (l ? gap : 0) + crosses[l];
            i = (size_t)ends[l];
        }
        cw = std::max(cw, horiz ? main : cross), ch = top + (horiz ? cross : main);
        break;
    }
    }
    *w = fw ? n.width : std::min(cw + pad[1] + pad[3], unlimited(max_w) ? kInf : max_w);
    *h = fh ? n.height : ch + pad[0] + pad[2];
    if (!fh && (n.type == MKWVK_UI_SCROLL || n.type == MKWVK_UI_LIST) && !unlimited(max_h)) *h = std::min(*h, max_h);
    if (n.type == MKWVK_UI_BUTTON) {
        if (!fh) *h = std::max(*h, kButtonMinH);
        if (!fw) *w = std::max(*w, std::min(kButtonMinW, unlimited(max_w) ? kInf : max_w));
    }
    if (n.type == MKWVK_UI_BADGE && !fh) *h = std::max(*h, kBadgeMinH);
}

void Layout::place(int node, Rect r, Rect clip) {
    const MkwVkUiNode& n = s_.nodes[node];
    Laid& o = out[node];
    o.box = r, o.clip = clip, o.hidden = false;
    if (leaf(n.type)) return;
    float pad[4];
    padding_of(n, pad);
    Rect in{r.x + pad[3], r.y + pad[0], std::max(0.0f, r.w - pad[1] - pad[3]), std::max(0.0f, r.h - pad[0] - pad[2])};
    const float gap = gap_of(n);
    switch (n.type) {
    case MKWVK_UI_COMPARE:   // (12) both children over the whole box: each drawn on its side of the divider
        for (int c = n.first; c >= 0; c = s_.nodes[c].next) place(c, in, clip);
        return;
    case MKWVK_UI_STACK: {
        const int al = n.align == MKWVK_UI_ALIGN_DEFAULT ? (int)MKWVK_UI_ALIGN_START : (int)n.align;
        for (int c = n.first; c >= 0; c = s_.nodes[c].next) {
            float w = 0, h = 0;
            measure(c, in.w, in.h, &w, &h);
            if (al == MKWVK_UI_ALIGN_STRETCH && !(s_.nodes[c].flags & MKWVK_UI_FLAG_HAS_WIDTH)) w = in.w;
            const float x = al == MKWVK_UI_ALIGN_CENTER ? (in.w - w) * 0.5f : al == MKWVK_UI_ALIGN_END ? in.w - w : 0;
            const float y = n.justify == MKWVK_UI_JUSTIFY_CENTER ? (in.h - h) * 0.5f : n.justify == MKWVK_UI_JUSTIFY_END ? in.h - h : 0;
            place(c, Rect{in.x + x, in.y + y, w, h}, clip);
        }
        return;
    }
    case MKWVK_UI_GRID: {
        const int cols = std::max(1, n.columns > 0 ? n.columns : 2);
        const float cell = std::max(0.0f, (in.w - gap * (float)(cols - 1)) / (float)cols);
        float y = in.y;
        for (int row = n.first; row >= 0;) {
            float row_h = 0;
            int c = row;
            for (int k = 0; k < cols && c >= 0; k++, c = s_.nodes[c].next) {
                float a = 0, b = 0;
                measure(c, cell, kInf, &a, &b);
                row_h = std::max(row_h, b);
            }
            c = row;
            for (int k = 0; k < cols && c >= 0; k++, c = s_.nodes[c].next)
                place(c, Rect{in.x + (cell + gap) * (float)k, y, cell, row_h}, clip);
            y += row_h + gap;
            row = c;
        }
        return;
    }
    case MKWVK_UI_TABS: {
        const int count = count_children(s_, node);
        int sel = (n.flags & MKWVK_UI_FLAG_HAS_SELECTED) ? n.selected : in_.tab ? in_.tab[node] : 0;
        sel = count ? std::clamp(sel, 0, count - 1) : 0;
        o.tab = sel;
        const int shown = child_at(s_, node, sel);
        const float strip = node == in_.strip_away ? 0 : kTabStrip + gap;
        if (shown >= 0) place(shown, Rect{in.x, in.y + strip, in.w, std::max(0.0f, in.h - strip)}, clip);
        return;
    }
    default: break;
    }
    // the flex containers
    if (n.type == MKWVK_UI_SECTION && n.title) {
        float a = 0, b = 0;
        measure_text(m_, n.title, strlen(n.title), kTextTitle, true, in.w, &a, &b);
        in.y += b + kSectionGap, in.h = std::max(0.0f, in.h - b - kSectionGap);
    }
    const bool scrolls = n.type == MKWVK_UI_SCROLL || n.type == MKWVK_UI_LIST;
    const bool horiz = horizontal(n.type);
    std::vector<Item> items;
    std::vector<int> ends;
    std::vector<float> crosses;
    flex(node, in.w, scrolls ? kInf : in.h, !scrolls, items, ends, crosses);
    Rect inner_clip = clip;
    float offset = 0;
    if (scrolls) {
        float content = 0;
        size_t i = 0;
        for (size_t l = 0; l < ends.size(); l++) {
            for (size_t k = i; k < (size_t)ends[l]; k++) content += (k > i ? gap : 0) + items[k].main;
            i = (size_t)ends[l];
        }
        o.content_h = content;
        o.view = in;
        offset = std::clamp(in_.scroll ? in_.scroll[node] : 0.0f, 0.0f, std::max(0.0f, content - in.h));
        o.offset = offset;
        inner_clip = intersect(clip, in);
    }
    const float main_room = horiz ? in.w : in.h, cross_room = horiz ? in.h : in.w;
    const int al = align_of(n), js = justify_of(n);
    float cross_at = 0;
    size_t i = 0;
    for (size_t l = 0; l < ends.size(); l++) {
        const size_t j = (size_t)ends[l];
        float used = 0;
        for (size_t k = i; k < j; k++) used += (k > i ? gap : 0) + items[k].main;
        const float free = scrolls ? 0 : main_room - used;
        float lead = 0, between = gap;
        const int count = (int)(j - i);
        if (free > 0) {
            if (js == MKWVK_UI_JUSTIFY_CENTER) lead = free * 0.5f;
            else if (js == MKWVK_UI_JUSTIFY_END) lead = free;
            else if (js == MKWVK_UI_JUSTIFY_BETWEEN && count > 1) between += free / (float)(count - 1);
            else if (js == MKWVK_UI_JUSTIFY_AROUND) lead = free / (float)(2 * count), between += free / (float)count;
        }
        const float line = ends.size() == 1 ? cross_room : crosses[l];
        float at = lead - offset;
        for (size_t k = i; k < j; k++) {
            const Item& it = items[k];
            const int t = s_.nodes[it.node].type;
            const bool stretch = t == MKWVK_UI_SPACER || t == MKWVK_UI_DIVIDER || (al == MKWVK_UI_ALIGN_STRETCH && !it.fixed_cross);
            const float size = stretch ? line : it.cross;
            const float c0 = cross_at + (stretch || al == MKWVK_UI_ALIGN_START ? 0
                                         : al == MKWVK_UI_ALIGN_CENTER ? (line - size) * 0.5f : line - size);
            const Rect cr = horiz ? Rect{in.x + at, in.y + c0, it.main, size} : Rect{in.x + c0, in.y + at, size, it.main};
            place(it.node, cr, inner_clip);
            at += it.main + between;
        }
        cross_at += line + gap;
        i = j;
    }
}

Screen screen_for(float w, float h, bool middle) {
    Screen s;
    s.scale = std::max(1e-3f, std::min(w / 1920.0f, h / 1080.0f));
    if (middle) {
        s.v = Rect{0, 0, 1920, 1080};
        s.ox = std::floor((w - 1920 * s.scale) * 0.5f), s.oy = std::floor((h - 1080 * s.scale) * 0.5f);
    } else {
        s.v = Rect{0, 0, w / s.scale, h / s.scale};
    }
    return s;
}

Rect picture_rect(float w, float h, float aspect) {
    if (!(aspect > 0) || !(aspect < 1e3f)) aspect = 16.0f / 9.0f;
    if (!(w > 0) || !(h > 0)) return Rect{0, 0, w, h};
    if (w / h > aspect) {
        const float pw = std::floor(h * aspect + 0.5f);
        return Rect{std::floor((w - pw) * 0.5f), 0, pw, h};
    }
    const float ph = std::floor(w / aspect + 0.5f);
    return Rect{0, std::floor((h - ph) * 0.5f), w, ph};
}

Rect world_place(const Screen& scr, const Rect& pic, float fx, float fy, float w, float h) {
    const float px = pic.x + fx * pic.w, py = pic.y + fy * pic.h;   // (pixels)
    const float vx = (px - scr.ox) / scr.scale, vy = (py - scr.oy) / scr.scale;
    return Rect{vx - w * 0.5f, vy - h, w, h};
}

float world_scale(float metres_px, float h) {
    if (!(metres_px > 0) || !(h > 0)) return 1.0f;
    if (metres_px < 2.0f) return 0.0f;
    return std::clamp(metres_px / h, kWorldScaleMin, kWorldScaleMax);
}

Rect hud_cell(int region, Rect v, float margin) {
    region = std::clamp(region, 0, MKWVK_UI_REGION_COUNT - 1);
    const Rect safe{v.x + margin, v.y + margin, std::max(0.0f, v.w - 2 * margin), std::max(0.0f, v.h - 2 * margin)};
    const float cw = safe.w / 3, ch = safe.h / 3;
    return Rect{safe.x + cw * (float)(region % 3), safe.y + ch * (float)(region / 3), cw, ch};
}

std::vector<Rect> hud_stack(int region, Rect cell, const std::vector<Rect>& sizes, const std::vector<int>& anchors, float gap) {
    std::vector<Rect> out;
    float total = 0;
    for (size_t i = 0; i < sizes.size(); i++) total += (i ? gap : 0) + sizes[i].h;
    const int row = region / 3, col = region % 3;
    float y = row == 0 ? cell.y : row == 1 ? cell.y + (cell.h - total) * 0.5f : cell.y + cell.h - total;
    for (size_t i = 0; i < sizes.size(); i++) {
        const float w = std::min(sizes[i].w, cell.w);
        int a = i < anchors.size() ? anchors[i] : MKWVK_UI_ALIGN_DEFAULT;
        if (a == MKWVK_UI_ALIGN_DEFAULT || a == MKWVK_UI_ALIGN_STRETCH)
            a = col == 0 ? MKWVK_UI_ALIGN_START : col == 1 ? MKWVK_UI_ALIGN_CENTER : MKWVK_UI_ALIGN_END;
        const float x = a == MKWVK_UI_ALIGN_START ? cell.x : a == MKWVK_UI_ALIGN_CENTER ? cell.x + (cell.w - w) * 0.5f
                                                                                          : cell.x + cell.w - w;
        out.push_back(Rect{x, y, w, sizes[i].h});
        y += sizes[i].h + gap;
    }
    return out;
}

WindowFrame window_frame(const Rect& v, float w, float body_h, int slot) {
    const float off = 40.0f * (float)std::clamp(slot, 0, kCascadeSlots - 1);
    const float x = v.x + (v.w - w) * 0.5f + off, y = v.y + (v.h - body_h - kTitleBar) * 0.5f + off;
    WindowFrame f;
    f.frame = Rect{x, y, w, kTitleBar + body_h};
    f.title = Rect{x, y, w, kTitleBar};
    f.close = Rect{x + w - std::min(w, kTitleBar), y, std::min(w, kTitleBar), kTitleBar};
    f.body = Rect{x, y + kTitleBar, w, body_h};
    return f;
}

WindowFrame window_frame_at(const Rect& v, float x, float y, float w, float body_h, bool resizable) {
    const float h = kTitleBar + body_h;
    x = std::max(v.x, std::min(x, v.x + v.w - w));   // (its right edge in, then its left: a frame wider than v at v's left)
    y = std::max(v.y, std::min(y, v.y + v.h - h));
    WindowFrame f;
    f.frame = Rect{x, y, w, h};
    f.title = Rect{x, y, w, kTitleBar};
    f.close = Rect{x + w - std::min(w, kTitleBar), y, std::min(w, kTitleBar), kTitleBar};
    f.body = Rect{x, y + kTitleBar, w, body_h};
    if (resizable) f.grip = Rect{x + w - kGrip, y + h - kGrip, kGrip, kGrip};
    return f;
}

WindowFrame window_frame_full(const Rect& v, float status_h) {
    status_h = std::clamp(status_h, 0.0f, std::max(0.0f, v.h - kTitleBar));
    WindowFrame f = window_frame_at(v, v.x, v.y, v.w, std::max(0.0f, v.h - kTitleBar - status_h), false);
    f.frame.h = v.h;   // (the frame is the whole screen; the status bar its bottom, under the body)
    f.status = Rect{v.x, f.body.y + f.body.h, v.w, status_h};
    return f;
}

void window_size_clamp(const Rect& v, float* w, float* body_h) {
    *w = std::max(kWindowMinW, std::min(*w, v.w - 80));
    *body_h = std::max(kWindowMinBody, std::min(*body_h, v.h - 80 - kTitleBar));
}

static bool inside(const Rect& r, float x, float y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

int window_at(const std::vector<WindowFrame>& frames, float x, float y, int* part) {
    for (int i = (int)frames.size() - 1; i >= 0; i--) {   // (the front one first: the last drawn)
        const WindowFrame& f = frames[(size_t)i];
        if (!inside(f.frame, x, y)) continue;
        if (part) *part = inside(f.close, x, y) ? kClose : inside(f.title, x, y) ? kTitle
                        : f.grip.w > 0 && inside(f.grip, x, y) ? kResize : kBody;
        return i;
    }
    if (part) *part = kOutside;
    return -1;
}

WindowFrame scaled(const WindowFrame& f, float scale, float ox, float oy) {
    const auto s = [&](const Rect& r) { return Rect{ox + r.x * scale, oy + r.y * scale, r.w * scale, r.h * scale}; };
    return WindowFrame{s(f.frame), s(f.title), s(f.close), s(f.body), f.grip.w > 0 ? s(f.grip) : Rect{},
                       f.status.h > 0 ? s(f.status) : Rect{}};
}

int nav(const std::vector<Rect>& rects, int cur, int dir) {
    if (rects.empty()) return -1;
    if (cur < 0 || cur >= (int)rects.size()) return 0;
    const Rect& a = rects[(size_t)cur];
    const float acx = a.x + a.w * 0.5f, acy = a.y + a.h * 0.5f;
    int best = -1;
    float best_score = kInf;
    for (int i = 0; i < (int)rects.size(); i++) {
        if (i == cur) continue;
        const Rect& b = rects[(size_t)i];
        const float bcx = b.x + b.w * 0.5f, bcy = b.y + b.h * 0.5f;
        float along, across, off;
        if (dir <= 1) {   // (up, down: along y, across x)
            if (dir == 0 ? bcy >= acy - 0.5f : bcy <= acy + 0.5f) continue;
            along = dir == 0 ? a.y - (b.y + b.h) : b.y - (a.y + a.h);
            across = std::max(0.0f, std::max(a.x, b.x) - std::min(a.x + a.w, b.x + b.w));
            off = std::fabs(bcx - acx);
        } else {          // (left, right: along x, across y)
            if (dir == 2 ? bcx >= acx - 0.5f : bcx <= acx + 0.5f) continue;
            along = dir == 2 ? a.x - (b.x + b.w) : b.x - (a.x + a.w);
            across = std::max(0.0f, std::max(a.y, b.y) - std::min(a.y + a.h, b.y + b.h));
            off = std::fabs(bcy - acy);
        }
        const float score = std::max(0.0f, along) + 2 * across + 0.01f * off;
        if (score < best_score) best_score = score, best = i;
    }
    return best;
}

int nav_focus(const std::vector<NavItem>& items, int cur, int dir) {
    if (items.empty()) return -1;
    if (cur >= 0 && cur < (int)items.size() && items[(size_t)cur].list && dir <= 1) {   // (a List's row: its neighbour)
        const NavItem& c = items[(size_t)cur];
        const int want = c.item + (dir == 1 ? 1 : -1);
        for (int i = 0; i < (int)items.size(); i++)
            if (items[(size_t)i].list == c.list && items[(size_t)i].item == want) return i;
    }
    std::vector<Rect> rects;   // (the controls that show, and cur: by their places)
    std::vector<int> index;
    int at = -1;
    for (int i = 0; i < (int)items.size(); i++)
        if (items[(size_t)i].shown || i == cur) {
            if (i == cur) at = (int)rects.size();
            rects.push_back(items[(size_t)i].r), index.push_back(i);
        }
    if (rects.empty()) return -1;
    const int to = nav(rects, at, dir);
    return to < 0 ? -1 : index[(size_t)to];
}

WindowStep window_step(bool editing, bool listening, bool back, bool own_key) {
    if (editing) return back ? kStepEndEdit : kStepNone;
    if (listening) return back ? kStepStopListening : kStepNone;
    return back || own_key ? kStepClose : kStepNone;
}

bool mod_key_closes(int vk) {
    switch (vk) {
    case 0x25: case 0x26: case 0x27: case 0x28:   // (the arrows)
    case 0x0D: case 0x1B: case 0x09:              // (Enter, Esc, Tab)
    case 0x21: case 0x22:                         // (PageUp, PageDown: the tabs)
    case 0x70: case 0x2D:                         // (F1, Insert: the menu's)
        return false;
    default:
        return vk > 0 && vk < 256;
    }
}

}  // namespace mkwvk::modui
