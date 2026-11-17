// Link's colours: see link_look.h (the menu's side), link_look_upload.h (the renderer's) and link_look_recipes.h (the table). The recolour itself is
// coop_look_paint.cpp: GPL-3.0-or-later, from daurosk's oot-remake-multiplayer (https://github.com/daurosk/oot-remake-multiplayer, commit 39b98de2, taken as it is).
// The idea of laying a recoloured copy over the guest's bytes for one upload, and of taking the CPU route for such a texture, is the one of his patch 0020
// (hookshot/patches/0020 of that project), rewritten here for a table made from the player's own files.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "astc_reuse.h"
#include "coop_look_paint.h"
#include "link_look.h"
#include "link_look_recipes.h"
#include "link_look_upload.h"

namespace mkwvk {
void logf(const char* fmt, ...);   // (vk_main.cpp)
}

namespace mkwvk::link_look {
namespace {

// The choice and the count of its changes in one word, so that a reader sees a colour and the generation it belongs to together:
// the generation above bit 32, below it the colour or kNone.
constexpr uint32_t kNone = 0x1000000;
std::atomic<uint64_t> choice{(1ull << 32) | kNone};

/// What a recipe's recoloured image was last made for (a scene entered again makes the textures again at other addresses)
struct Painted {
    int colour = -1;
    std::vector<uint8_t> bytes;   // (the recipe's size)
};

struct Loaded {
    std::vector<Recipe> recipes;
    std::mutex mu;
    std::vector<Painted> painted;   // (one for each recipe; mu)
    std::vector<std::atomic<int>> logged;   // (the hits said in the log, for each recipe)
    explicit Loaded(std::vector<Recipe> r) : recipes(std::move(r)), painted(recipes.size()), logged(recipes.size()) {}
};

std::mutex table_mu;
std::string recipes_path;
bool attempted = true;   // (nothing to read until a path is set)
std::shared_ptr<Loaded> loaded;

std::atomic<uint64_t> n_hashed{0}, n_hits{0}, n_painted{0}, n_cache{0}, ns_hash{0}, ns_paint{0};

thread_local std::vector<uint8_t> tl_copy;
thread_local uint64_t tl_base = 0, tl_n = 0;

int64_t now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

/// The table, read once for a path (null: none, or it names nothing)
std::shared_ptr<Loaded> table() {
    std::lock_guard lk(table_mu);
    if (attempted) return loaded;
    attempted = true;
    std::ifstream f(recipes_path, std::ios::binary);
    if (!f) {
        logf("vk: Link's colours: no recipe table (%s): the game's own colours", recipes_path.c_str());
        return loaded;
    }
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (text.size() > (1u << 20)) {
        logf("vk: Link's colours: %s is over 1 MB: not a recipe table, the game's own colours", recipes_path.c_str());
        return loaded;
    }
    Table t = parse_recipes(text);
    for (const std::string& p : t.problems) logf("vk: Link's colours: %s: %s", recipes_path.c_str(), p.c_str());
    if (t.recipes.empty()) {
        logf("vk: Link's colours: %s names no texture: the game's own colours", recipes_path.c_str());
        return loaded;
    }
    const size_t n = t.recipes.size();
    loaded = std::make_shared<Loaded>(std::move(t.recipes));
    const int c = (int)(choice.load(std::memory_order_relaxed) & 0x1FFFFFF);
    logf("vk: Link's colours: %zu recipes from %s; the tunic is %s", n, recipes_path.c_str(), c == (int)kNone ? "the game's own" : "chosen");
    return loaded;
}

}  // namespace

int tunic() {
    const uint32_t c = (uint32_t)(choice.load(std::memory_order_relaxed) & 0x1FFFFFF);
    return c >= kNone ? kGameColour : (int)c;
}

void set_tunic(int rgb) {
    const uint32_t want = rgb < 0 || rgb > 0xFFFFFF ? kNone : (uint32_t)rgb;
    uint64_t was = choice.load(std::memory_order_relaxed);
    while ((uint32_t)(was & 0x1FFFFFF) != want) {
        if (choice.compare_exchange_weak(was, (((was >> 32) + 1) << 32) | want, std::memory_order_release, std::memory_order_relaxed)) return;
    }
}

bool available() { return table() != nullptr; }

uint32_t generation() { return (uint32_t)(choice.load(std::memory_order_relaxed) >> 32); }

void set_recipes_path(const std::string& path) {
    std::lock_guard lk(table_mu);
    recipes_path = path;
    loaded.reset();
    attempted = false;
}

bool wanted(uint64_t total, uint32_t w, uint32_t h) {
    const std::shared_ptr<Loaded> t = table();
    if (!t) return false;
    for (const Recipe& r : t->recipes)
        if (could_match(r, w, h, total)) return true;
    return false;
}

Hit begin(const Upload& up, const uint8_t* raw) {
    tl_n = tl_base = 0;
    const std::shared_ptr<Loaded> t = table();
    if (!t) return {};
    const uint64_t now = choice.load(std::memory_order_acquire);
    const uint32_t c = (uint32_t)(now & 0x1FFFFFF);
    for (size_t i = 0; i < t->recipes.size(); i++) {
        const Recipe& r = t->recipes[i];
        if (!could_match(r, up.width, up.height, up.total)) continue;
        const int64_t t0 = now_ns();
        const uint64_t h = astc_reuse::xxh64(raw, r.size, 0);
        ns_hash += (uint64_t)(now_ns() - t0), n_hashed++;
        if (h != r.hash) {
            // (a texture of a recipe's shape and size that is another image: a copy of the tile a model has of its own, or any other; the first few are said)
            static std::atomic<int> said{0};
            if (said++ < 12)
                logf("vk: Link's colours: a texture of %s's shape and size at %#llx is another image (hash %016llx): left as it is", r.name.c_str(), (unsigned long long)up.gpu,
                     (unsigned long long)h);
            continue;
        }
        n_hits++;
        Hit hit;
        hit.hit = true, hit.generation = (uint32_t)(now >> 32);
        size_t blocks = 0;
        double paint_ms = 0;
        bool cached = false;
        if (c < kNone) {
            tl_copy.assign(raw, raw + up.total);
            {
                std::lock_guard lk(t->mu);
                Painted& p = t->painted[i];
                if (p.colour == (int)c && p.bytes.size() == r.size) {
                    std::memcpy(tl_copy.data(), p.bytes.data(), r.size);
                    cached = true;
                }
            }
            if (cached) {
                n_cache++;
            } else {
                const int64_t p0 = now_ns();
                const std::vector<CoopLookPaint::Rule> rules = {{r.tones, c}};
                blocks = CoopLookPaint::Recolour(r.format, std::span<const uint8_t>(raw, r.size), std::span<uint8_t>(tl_copy.data(), r.size), rules);
                const int64_t d = now_ns() - p0;
                ns_paint += (uint64_t)d, paint_ms = (double)d / 1e6, n_painted++;
                std::lock_guard lk(t->mu);
                Painted& p = t->painted[i];
                p.colour = (int)c, p.bytes.assign(tl_copy.begin(), tl_copy.begin() + (long)r.size);
            }
            tl_base = up.gpu, tl_n = up.total;
            hit.overlay = true;
        }
        if (t->logged[i]++ < 3) {
            if (hit.overlay)
                logf("vk: Link's colours: %s at %#llx (%s upload; NVN %#x, ASTC %d, kept as BC %d, image VkFormat %d): #%06x, %s", r.name.c_str(),
                     (unsigned long long)up.gpu, up.partial ? "partial" : "whole", up.nvn_format, (int)up.astc, (int)up.bc, up.vk_format, c,
                     cached ? "the copy made before" : "recoloured");
            else
                logf("vk: Link's colours: %s at %#llx (%s upload; NVN %#x, ASTC %d, kept as BC %d, image VkFormat %d): found, the game's own colour", r.name.c_str(),
                     (unsigned long long)up.gpu, up.partial ? "partial" : "whole", up.nvn_format, (int)up.astc, (int)up.bc, up.vk_format);
            if (blocks) logf("vk: Link's colours:   %zu blocks changed in %.1f ms", blocks, paint_ms);
            // (what the lookups cost so far: the textures hashed, and the images recoloured, in milliseconds of CPU)
            logf("vk: Link's colours:   so far %llu textures hashed in %.1f ms, %llu images recoloured in %.1f ms", (unsigned long long)n_hashed.load(), (double)ns_hash.load() / 1e6,
                 (unsigned long long)n_painted.load(), (double)ns_paint.load() / 1e6);
        }
        return hit;
    }
    return {};
}

bool overlaps(uint64_t gpu, uint64_t n) { return tl_n && gpu < tl_base + tl_n && tl_base < gpu + n; }

void overlay(uint64_t gpu, uint8_t* data, uint64_t n) {
    if (!overlaps(gpu, n)) return;
    const uint64_t lo = std::max(gpu, tl_base), hi = std::min(gpu + n, tl_base + tl_n);
    std::memcpy(data + (lo - gpu), tl_copy.data() + (lo - tl_base), (size_t)(hi - lo));
}

void end() {
    tl_n = tl_base = 0;
    if (tl_copy.capacity() > (4u << 20)) std::vector<uint8_t>().swap(tl_copy);
}

bool stale(uint32_t made_under) { return made_under != 0 && made_under != generation(); }

Stats stats() {
    Stats s;
    s.hashed = n_hashed, s.hits = n_hits, s.painted = n_painted, s.from_cache = n_cache;
    s.hash_ms = (double)ns_hash.load() / 1e6, s.paint_ms = (double)ns_paint.load() / 1e6;
    return s;
}

}  // namespace mkwvk::link_look
