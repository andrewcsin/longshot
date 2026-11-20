"""The resolved texture handles' flat table answers as the map it stands in for (gpu/vk/vk_draw.cpp HitTable, texture_view_of).

texture_view_of keeps what each texture handle resolved to (a view, its texture, the level), by the handle's slot, view type,
use and storage format. It was a node hash map with each entry's own destroy generation; RX_VK_TEX_HIT_FLAT (on by default)
keeps them in one flat table, the generation once for the table as an era. A wrong hit is a wrong picture, so:

  - HitSlot and HitTable are cut out of the source and run against a model, a std::unordered_map with the map's rules (an
    entry is good when its version is the slot's and its destroy generation is the one now), over random keys, slots
    registered anew, generations that move (between lookups, and inside a resolution, as texture_get can raise it), epochs,
    tables that start over at their bound and an era that wraps. At every lookup both must say the same: kept or not, why
    not, what was resolved, and whether the texture is touched for its submission;
  - the source is read for how texture_view_of uses it: the generation is told before the search, the era taken then is the
    one the resolution is kept under, one search and one put a lookup, the map's branch as it was, the switch read by the
    switches' rule, its row in gpu/vk/switches.def, and the frame log's line wired.

python -I -B tests/test_tex_hit_flat.py [--cxx g++]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r"""
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s (run %d, step %llu)\n", __LINE__, #x, run_no, (unsigned long long)step_no); std::exit(1); } } while (0)

typedef struct VkImageView_T* VkImageView;
struct Texture { int unused; };

@SLOT@;
@TABLE@;

static int run_no;
static uint64_t step_no;

// (the map's entry and rule, as texture_view_of's map branch has them)
struct Model {
    uint64_t view, tex;
    uint32_t level, version;
    uint64_t destroy_gen, tex_epoch;
};
static uint64_t rng_state;
static uint64_t rnd() {
    rng_state ^= rng_state << 13, rng_state ^= rng_state >> 7, rng_state ^= rng_state << 17;
    return rng_state * 0x2545F4914F6CDD1Dull;
}

// keys: how many slots the handles name; most: the table's bound; steps: lookups; gen_every / epoch_every: one move in so many
// lookups (0: never); wrap_at: the step the era is set two moves from its wrap (0: never). How many times it started over
static uint64_t run(uint64_t seed, uint32_t keys, uint32_t most, uint64_t steps, uint32_t gen_every, uint32_t epoch_every, uint64_t wrap_at) {
    run_no++;
    rng_state = seed * 0x9E3779B97F4A7C15ull + 1;
    HitTable table;
    table.most = most;
    std::unordered_map<uint64_t, Model> model;
    std::vector<uint32_t> versions(keys, 1);
    uint64_t dgen = 1, epoch = 1, next = 1, wipes = 0;
    uint64_t hits = 0, misses = 0, moves = 0, touched = 0;
    for (step_no = 0; step_no < steps; step_no++) {
        if (gen_every && rnd() % gen_every == 0) dgen++;                        // (a texture went, between two lookups)
        if (epoch_every && rnd() % epoch_every == 0) epoch++;                   // (a new submission)
        if (rnd() % 97 == 0) versions[rnd() % keys]++;                          // (a slot registered anew)
        if (wrap_at && step_no == wrap_at) {
            // (two moves from the wrap, and every place taken so far as if of era 1, where the wrap comes out again: stale
            // from here, the generation moving with it, and what the era after the wrap must not take for its own)
            for (HitSlot& s : table.slots)
                if (s.era) s.era = 1;
            table.era = 0xFFFFFFFEu;
            dgen++;
        }
        const uint32_t slot = (uint32_t)(rnd() % keys);
        const uint32_t want = (uint32_t)(rnd() % 3), use = (uint32_t)(rnd() % 3 == 0 ? 2 : 0);
        const uint64_t storage = use == 2 ? 9 + rnd() % 2 : 0;
        const uint64_t key = (uint64_t)slot | (uint64_t)want << 20 | (uint64_t)use << 28 | storage << 32;
        const uint32_t version = versions[slot];
        // ---- the lookup, as texture_view_of makes it ----
        const uint64_t dgen_seen = dgen;
        const uint32_t used_before = table.used;
        if (table.sync(dgen_seen)) moves++;
        if (table.wipes != wipes) wipes = table.wipes, model.clear();           // (the era wrapped: every place gone, all stale in the map)
        else if (used_before == 0) CHECK(model.empty());
        const uint32_t era = table.era;
        CHECK(era != 0 && table.gen == dgen_seen);
        HitSlot* const h = table.find(key);
        const auto it = model.find(key);
        CHECK((h != nullptr) == (it != model.end()));                           // (met before or not)
        const bool kept = h && h->version == version && h->era == era;
        const bool kept_model = it != model.end() && it->second.version == version && it->second.destroy_gen == dgen_seen;
        CHECK(kept == kept_model);
        if (h && h->version == version) CHECK((h->era == era) == (it->second.destroy_gen == dgen_seen));   // (why not: the same)
        if (h) CHECK(h->version == it->second.version);
        if (kept) {
            hits++;
            CHECK((uint64_t)(uintptr_t)h->view == it->second.view && (uint64_t)(uintptr_t)h->tex == it->second.tex && h->level == it->second.level);
            const bool touch = h->tex && h->epoch != (uint32_t)epoch;
            CHECK(touch == (it->second.tex && it->second.tex_epoch != epoch));
            if (touch) touched++, h->epoch = (uint32_t)epoch, it->second.tex_epoch = epoch;
            continue;
        }
        // ---- the resolution: something new each time, now and then nothing (the dummy), now and then raising the generation ----
        misses++;
        const bool none = rnd() % 11 == 0, viewless = !none && rnd() % 13 == 0;   // (the dummy; a texture with no view of it)
        const uint64_t tex = none ? 0 : next++ * 16, view = (none || viewless) ? 0 : next++ * 16;
        const uint32_t level = (uint32_t)(rnd() % 12);
        if (gen_every && rnd() % (gen_every * 4) == 0) dgen++;                  // (texture_get raised it: kept under the old one, stale at once)
        HitSlot& p = table.put(key);
        if (table.wipes != wipes) wipes = table.wipes, model.clear();           // (the bound: started over, then this key)
        CHECK(p.key == key && p.era != 0);   // (its own place, taken: stale still if it had one; what is kept is written next)
        p.view = (VkImageView)(uintptr_t)view, p.tex = (Texture*)(uintptr_t)tex, p.version = version, p.epoch = (uint32_t)epoch, p.era = era, p.level = level;
        model[key] = Model{view, tex, level, version, dgen_seen, epoch};
        // ---- what the table must always be ----
        CHECK(table.used == model.size() && table.used <= most);
        CHECK(!table.slots.empty() && (table.slots.size() & (table.slots.size() - 1)) == 0 && (size_t)table.used * 2 <= table.slots.size());
        if (step_no % 4096 == 0) {
            size_t taken = 0;
            for (const HitSlot& s : table.slots) taken += s.era != 0;
            CHECK(taken == table.used);
            for (const auto& kv : model) {
                HitSlot* const q = table.find(kv.first);
                CHECK(q && q->key == kv.first && q->version == kv.second.version);
            }
        }
    }
    CHECK(hits && misses);
    if (gen_every) CHECK(moves);
    if (epoch_every) CHECK(touched);
    std::printf("run %d: %llu lookups, %llu kept, %llu resolved, %llu moves, %llu started over, %zu places\n", run_no,
                (unsigned long long)steps, (unsigned long long)hits, (unsigned long long)misses, (unsigned long long)moves,
                (unsigned long long)wipes, table.slots.size());
    return wipes;
}

int main() {
    CHECK(sizeof(HitSlot) <= 40);
    HitTable empty;
    CHECK(empty.most == 65536 && empty.find(0) == nullptr && empty.find(~0ull) == nullptr && !empty.sync(0));
    CHECK(run(1, 40, 1u << 16, 200000, 0, 0, 0) == 0);               // (nothing ever moves: a key is resolved once for each version)
    CHECK(run(2, 600, 1u << 16, 400000, 5000, 300, 0) == 0);         // (play: a few hundred handles, a generation move now and then)
    CHECK(run(3, 5000, 1u << 16, 600000, 50, 40, 0) == 0);           // (the generation moving all the time)
    CHECK(run(4, 300, 37, 300000, 400, 100, 0) > 100);               // (a tiny bound: it starts over again and again, in its first 256 places)
    CHECK(run(5, 3000, 1000, 400000, 2000, 500, 0) > 10);            // (a bound past the first size: it grows, then starts over)
    CHECK(run(6, 60000, 1u << 16, 1500000, 20000, 5000, 0) > 0);     // (the real bound: 60000 slots in up to nine keys each)
    CHECK(run(7, 200, 1u << 16, 100000, 50, 20, 30000) == 1);        // (the era wraps, once: the one time it starts over)
    std::printf("PASS: the flat table says what the map says\n");
    return 0;
}
"""


def need(ok, why):
    if not ok:
        raise SystemExit("the resolved handles' table: " + why)


# (the switch: its reader cut from the source and run in fresh processes, each case twice, the variable set as the case says
# (unset: taken out of the child's environment); then set to the other answer after the first read: read once, the first
# answer stands, logged once)
SWITCH_FIXTURE = r"""#include "longshot_env.h"
#include <cstdio>
#include <cstdlib>
namespace t {
int logs = 0;
void logf(const char*, ...) { logs++; }
@READER@
}  // namespace t
int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const bool first = t::@FN@();
#ifdef _WIN32
    _putenv_s("@NAME@", argv[1]);
#else
    setenv("@NAME@", argv[1], 1);
#endif
    const bool again = t::@FN@();
    std::printf("%d %d %d\n", first, again, t::logs);
    return 0;
}
"""


def check_switch(cxx, source, fn, name, default, logs_off, tmp):
    """Unset gives default; 0, off and false give off; 1, on and a value no rule names give on; logged once (logs_off: also
    when off)"""
    c, exe = Path(tmp) / "switch.cpp", Path(tmp) / ("switch.exe" if os.name == "nt" else "switch")
    c.write_text(SWITCH_FIXTURE.replace("@READER@", block(source, "bool %s() {" % fn)).replace("@FN@", fn).replace("@NAME@", name),
                 encoding="utf-8")
    subprocess.run([cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu" / "vk" / "compat"), str(c),
                    "-o", str(exe)], check=True, timeout=120)
    clean = {k: v for k, v in os.environ.items() if k.upper() != name}
    for value, want in ((None, default), ("0", 0), ("off", 0), ("false", 0), ("1", 1), ("on", 1), ("sometimes", 1)):
        env = clean if value is None else dict(clean, **{name: value})
        for _ in range(2):
            got = subprocess.run([str(exe), "0" if want else "1"], env=env, capture_output=True, text=True, check=True,
                                 timeout=30).stdout.split()
            logged = 1 if want or logs_off else 0
            if got != [str(want), str(want), str(logged)]:
                raise SystemExit("FAIL: %s %s: read %s, after a flip %s, logged %s; wanted %d, %d, %d"
                                 % (name, "unset" if value is None else "=" + value, *got, want, want, logged))
    print("ok: %s unset is %s; 0, off and false are off; 1, on and any other value on; read once"
          % (name, "on" if default else "off"))


def compiler(given):
    """The C++ compiler: --cxx, else CXX, else the configured llvm-mingw's clang++ (LONGSHOT_MINGW), else clang++, g++ or c++
    from the path"""
    for c in (given, os.environ.get("CXX")):
        if c:
            return shutil.which(c) or c
    mingw = os.path.join(os.environ.get("LONGSHOT_MINGW", ""), "bin", "clang++.exe")
    if os.environ.get("LONGSHOT_MINGW") and os.path.isfile(mingw):
        return mingw
    for name in ("clang++", "g++", "c++"):
        if shutil.which(name):
            return shutil.which(name)
    sys.exit("no C++ compiler: give --cxx or set CXX")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", help="the C++ compiler (else CXX, then llvm-mingw's clang++, then clang++, g++ or c++)")
    a = p.parse_args()
    a.cxx = compiler(a.cxx)
    src = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")

    # ---- how texture_view_of uses it ----
    start = src.index("VkImageView texture_view_of(")
    body = src[start:src.index("struct BankCache", start)]
    need("(uint64_t)(handle & 0xFFFFF) | (uint64_t)want << 20 | (uint64_t)use << 28 | (uint64_t)storage_as << 32" in body,
         "the key is no longer the slot, the view type, the use and the storage format")
    need(body.count("static const bool flat = tex_hit_flat();") == 1, "the switch is not read once")
    flat = block(body, "if (flat) {", unique=False)
    for term in ("if (hits.sync(dgen)) st_bump(st_flat_moves);", "era = hits.era;", "hits.find(key)",
                 "if (h && h->version == version && h->era == era) {", "if (h->tex && h->epoch != texture_epoch()) {",
                 "const bool sampling = use == ViewUse::Sample || use == ViewUse::Storage;", "texture_touch_quick(h->tex, sampling)",
                 "texture_touch(h->tex, sampling);", "h->epoch = texture_epoch();", "if (tex_out) *tex_out = h->tex;",
                 "if (level_out) *level_out = h->level;", "return h->view;"):
        need(term in flat, "the table's branch of texture_view_of lacks: " + term)
    need(flat.index("hits.sync(dgen)") < flat.index("era = hits.era;") < flat.index("hits.find(key)"),
         "the generation is not told before the era is taken and the key searched")
    need(body.count("hits.find(key)") == 1 and body.count("flat_hits().put(key)") == 1, "a lookup searches or puts more than once")
    need(body.index("const uint64_t dgen = texture_destroy_generation();") < body.index("if (flat) {"),
         "the generation is read after the search")
    put = body.index("flat_hits().put(key)")
    need(body.index("texture_get(") < put and body.index("texture_view(tex") < put, "the place is taken before the resolution is made")
    need("h.view = view, h.tex = tex, h.version = version, h.epoch = texture_epoch(), h.era = era, h.level = level;" in body[put:put + 300],
         "what was resolved is not kept whole, under the era taken before the resolution")
    # (RX_VK_TEX_HIT_FLAT=0: the map (main's FlatMap, #231), searched once, with its own generation in each entry)
    need(body.count("handle_hits().find(key)") == 1 and
         "it->second.version == version && it->second.destroy_gen == dgen" in body and
         "handle_hits()[key] = {view, tex, dgen, level, version, texture_epoch(), use == ViewUse::Sample || use == ViewUse::Storage};" in body,
         "the map's branch is not as it was")
    after = body[body.index("if (flat) {") + len(flat):]
    need(after.lstrip().startswith("else {") and "handle_hits().find(key)" in block(after, "else {", unique=False) and
         "handle_hits().find(key)" not in flat, "the map is searched with the table on")

    # ---- the table, the switch, the log ----
    table = block(src, "struct HitTable {")
    need("uint32_t most = 65536;" in table, "the bound is not the map's 65536 keys")
    need("if (used >= most) wipe();" in block(table, "HitSlot& put("), "the table does not start over at its bound")
    need("if (++era == 0) wipe(), era = 1;" in block(table, "bool sync("), "an era that wraps meets the places of 2^32 moves ago")
    need("static_assert(sizeof(HitSlot) <= 40" in src, "a place is no longer 40 bytes")
    need("TLS_OBJECT(flat_hits, HitTable)" in src, "the table is not each recording thread's own")
    need("tex_hits_report(frames)" in block(src, "void draw_skip_report("), "the frame log has no line for it")
    need("if (handle_hits().size() > 65536) handle_hits().clear();" in block(src, "void draw_begin_recording("),
         "the map's bound is gone (RX_VK_TEX_HIT_FLAT=0)")
    switches = (ROOT / "gpu" / "vk" / "switches.def").read_text(encoding="utf-8")
    need("SW(RX_VK_TEX_HIT_FLAT, kill, bool," in switches, "gpu/vk/switches.def has no kill row for the switch")

    fixture = FIXTURE.replace("@SLOT@", block(src, "struct HitSlot {")).replace("@TABLE@", table)
    with tempfile.TemporaryDirectory(prefix="tex-hit-flat-") as tmp:
        c = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        c.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", str(c), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=120)
        check_switch(a.cxx, src, "tex_hit_flat", "RX_VK_TEX_HIT_FLAT", 1, True, tmp)
    print("ok: the resolved handles' flat table, against the map")


if __name__ == "__main__":
    main()
