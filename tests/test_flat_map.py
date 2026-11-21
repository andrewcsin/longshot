"""The replay's per-draw caches (handle_hits, picks, a thread's pipelines) answer as std::unordered_map did.

FlatMap (gpu/vk/flat_map.h) is checked against std::unordered_map on random keys shaped like the replay's, with the
values the caches hold, through growth and the whole clears the replay does. texture_view_of is cut out of the source
and built twice, once over FlatMap and once over std::unordered_map, and fed the same calls while slots are registered
anew, textures destroyed (between lookups and inside a resolution) and submissions pass: the views, the stubs called and
their order must match. It runs with RX_VK_TEX_HIT_FLAT unset, 0 and 1: the FlatMap side takes the flat table's branch
(vk_draw.cpp HitTable, on by default), then the map's with 0, against the same std::unordered_map one; with RX_VK_LOG_HITS=1
both log the 200000-binding line, and unset neither counts. Then a view refused for want of memory is not kept: made again
from the next frame on, also when another thread's present moves the frame on during its resolution.

python -I -B tests/test_flat_map.py --cxx clang++
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_tex_hit_flat import compiler

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

STUBS = r'''
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "flat_map.h"

typedef struct VkImageView_T* VkImageView;
enum VkImageViewType { VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_CUBE };
enum VkFormat { VK_FORMAT_UNDEFINED = 0, VK_FORMAT_R8G8B8A8_UNORM = 37, VK_FORMAT_R32_UINT = 98 };
#define VK_NULL_HANDLE nullptr
enum class ViewUse { Sample, Attachment, Storage };
struct Texture { int id; uint64_t view_failed_frame; };
struct nvn_tex {
    struct { int target, format; uint32_t width, height, depth, levels; } d;
    uint64_t gpu;
};
struct nvn_view { bool set_format, set_target; int format, target; uint32_t level; };

std::string trace;   // what the stubs were asked, in order
uint32_t versions[4096];
uint64_t destroy_gen = 1;
uint32_t epoch = 1;
uint64_t frame_no = 1;
bool no_memory = false;   // (texture_view: a view refused for want of memory, as cached_image_view marks it)
bool present_meanwhile = false;   // (and another thread's present moves the frame on before texture_view_of looks)
uint64_t gen_bumps = 0;   // (texture_get's moves of the destroy generation)
int* hit_lines = nullptr; // (where the logged "vk: handle hits" lines are counted: the side called)
Texture textures[4096];
void note(const char* what, uint64_t a, uint64_t b = 0) {
    char line[96];
    snprintf(line, sizeof line, "%s %llx %llx;", what, (unsigned long long)a, (unsigned long long)b);
    trace += line;
}
uint32_t texture_slot_version(int id) { return versions[id & 4095]; }
uint64_t texture_destroy_generation() { return destroy_gen; }
uint32_t texture_epoch() { return epoch; }
uint64_t texture_frame_no() { return frame_no; }
void logf(const char* f, ...) {
    if (hit_lines && !std::strncmp(f, "vk: handle hits", 15)) ++*hit_lines;
}
bool env_value_off(const char* e) { return e && (!*e || !std::strcmp(e, "0") || !std::strcmp(e, "off")); }
bool env_on(const char* n) { const char* e = std::getenv(n); return e && !env_value_off(e); }
bool env_on_or(const char* n, int d) { const char* e = std::getenv(n); return e ? !env_value_off(e) : d != 0; }
#define TLS_OBJECT(name, ...) inline __VA_ARGS__& name() { static __VA_ARGS__ v; return v; }
bool texture_touch_quick(Texture* t, bool sampling) {
    note("touch_quick", (uint64_t)t->id, sampling);
    return (t->id + epoch) % 3 != 0;
}
void texture_touch(Texture* t, bool sampling) { note("touch", (uint64_t)t->id, sampling); }
bool texture_of(int id, nvn_tex* t, nvn_view* v, bool* has_view) {
    note("texture_of", (uint64_t)id, versions[id & 4095]);
    if (id % 17 == 0) return false;
    *t = {};
    t->d.width = 64, t->gpu = (uint64_t)id << 12;
    *v = {};
    v->level = id % 4;
    *has_view = id % 2;
    return true;
}
Texture* texture_get(const nvn_tex* t, bool for_sampling) {
    note("texture_get", t->gpu, for_sampling);
    const uint64_t id = t->gpu >> 12;
    if (id % 13 == 0) return nullptr;
    if (id % 31 == 0 && ++gen_bumps % 3 == 0) destroy_gen++;   // (a texture let go to make this one: the generation moves inside)
    textures[id & 4095].id = (int)id;
    return &textures[id & 4095];
}
VkImageView texture_view(Texture* tex, const nvn_tex*, const nvn_view* v, VkImageViewType want, ViewUse use, VkFormat* last,
                         VkFormat storage_as) {
    note("texture_view", (uint64_t)tex->id, (uint64_t)want << 8 | (uint64_t)use << 4 | (v != nullptr));
    *last = storage_as;
    if (no_memory) {   // (cached_image_view: no memory for it; uncached views wait a frame)
        tex->view_failed_frame = frame_no;
        if (present_meanwhile) frame_no++;
        return VK_NULL_HANDLE;
    }
    if (tex->view_failed_frame == frame_no) return VK_NULL_HANDLE;
    if ((tex->id + (int)want) % 11 == 0) return VK_NULL_HANDLE;
    return (VkImageView)(uintptr_t)(((uint64_t)tex->id << 16 | (uint64_t)want << 8 | (uint64_t)use << 4) + destroy_gen * 0x1000000 +
                                    (uint64_t)storage_as * 0x100000000ull + versions[tex->id & 4095] * 0x10000000000ull);
}
uint32_t view_level(const nvn_view* v) { return v->level; }
uint32_t image_level(Texture*, uint32_t level) { return level + 1; }
'''

MAIN = r'''
template <class A, class B>
void same_maps(A& a, B& b, uint64_t key, int line) {
    auto x = a.find(key);
    auto y = b.find(key);
    if ((x == a.end()) != (y == b.end()) || a.size() != b.size()) {
        fprintf(stderr, "maps differ at key %llx (line %d)\n", (unsigned long long)key, line);
        exit(1);
    }
    if (x != a.end() && !(x->second == y->second)) {
        fprintf(stderr, "values differ at key %llx (line %d)\n", (unsigned long long)key, line);
        exit(1);
    }
}

struct Pick {
    const void* p = nullptr;
    std::vector<uint32_t> handles;
    bool operator==(const Pick& o) const { return p == o.p && handles == o.handles; }
};

template <class V, class Make>
void map_against_std(std::mt19937_64& r, uint64_t (*key)(std::mt19937_64&), Make make, size_t cap, int ops) {
    std::unordered_map<uint64_t, V> a;
    FlatMap<uint64_t, V> b;
    for (int i = 0; i < ops; i++) {
        const uint64_t k = key(r);
        switch (r() % 8) {
        case 0: case 1: case 2:
            same_maps(a, b, k, __LINE__);
            break;
        case 3: {   // (texture_view_of: a search, then the entry written whether it was there or not)
            const V v = make(r);
            a[k] = v, b[k] = v;
            break;
        }
        case 4: {   // (program_for: the entry made empty on a miss, then filled in through the reference)
            V& x = a[k];
            V& y = b[k];
            if (!(x == y)) { fprintf(stderr, "operator[] differs\n"); exit(1); }
            const V v = make(r);
            x = v, y = v;
            break;
        }
        default: {
            auto x = a.find(k);
            auto y = b.find(k);
            if (x != a.end() && y != b.end()) {
                const V v = make(r);
                x->second = v, y->second = v;
            }
            break;
        }
        }
        if (a.size() > cap) a.clear();
        if (b.size() > cap) (i & 1 ? b.clear() : b.reset());   // (either empties it: reset keeps the array)
        same_maps(a, b, k, __LINE__);
    }
    if (a.size() != b.size()) { fprintf(stderr, "sizes differ\n"); exit(1); }
    for (const auto& [k, v] : a) same_maps(a, b, k, __LINE__);
}

uint64_t texture_key(std::mt19937_64& r) {
    return (r() % 3000) | (r() % 8) << 20 | (r() % 3) << 28 | (uint64_t)(r() % 4 ? 0 : 37 + r() % 70) << 32;
}
uint64_t hash_key(std::mt19937_64& r) { return r() % 4 ? (r() % 900) * 0x9E3779B97F4A7C15ull ^ 0x5EED : r(); }
uint64_t slot_key(std::mt19937_64& r) { return r() % 4096; }
uint64_t dense_key(std::mt19937_64& r) { return r() % 2 ? r() % 64 : (r() % 64) << 40; }   // (the same low bits)

int main() {
    std::mt19937_64 r(2107);
    {   // (clear gives a big array back; reset, as c1_at's at every recording's start, keeps it and empties it)
        FlatMap<uintptr_t, int> m;
        for (uintptr_t i = 1; i <= 10000; i++) m[i << 8] = (int)i;
        const size_t big = m.capacity();
        m.reset();
        if (m.size() || m.capacity() != big || m.find(5 << 8)) { fprintf(stderr, "reset did not empty and keep\n"); return 1; }
        for (uintptr_t i = 1; i <= 10000; i++) m[i << 8] = (int)i + 1;
        if (m.capacity() != big || m.find(77 << 8)->second != 78) { fprintf(stderr, "refilled after reset: wrong\n"); return 1; }
        m.clear();
        if (m.size() || m.capacity() || m.find(5 << 8)) { fprintf(stderr, "clear kept a big array\n"); return 1; }
        m[3] = 4;
        m.clear();
        if (m.capacity() != 16) { fprintf(stderr, "clear gave a small array back\n"); return 1; }
    }
    map_against_std<uint64_t>(r, texture_key, [](std::mt19937_64& g) { return g(); }, 2048, 400000);
    map_against_std<uint64_t>(r, hash_key, [](std::mt19937_64& g) { return g(); }, 1 << 30, 200000);
    map_against_std<std::pair<uint32_t, uint8_t>>(r, slot_key, [](std::mt19937_64& g) {
        return std::pair<uint32_t, uint8_t>((uint32_t)g(), (uint8_t)g());
    }, 1 << 30, 200000);
    map_against_std<uint64_t>(r, dense_key, [](std::mt19937_64& g) { return g(); }, 1 << 30, 100000);
    map_against_std<Pick>(r, hash_key, [](std::mt19937_64& g) {
        Pick p;
        p.p = (const void*)(uintptr_t)(g() % 50 * 16);
        for (int i = (int)(g() % 6); i > 0; i--) p.handles.push_back((uint32_t)g());
        return p;
    }, 600, 200000);

    // the replay's own code, over each map (RX_VK_TEX_HIT_FLAT=1: the FlatMap side keeps them in the flat table)
    const bool flat = new_impl::tex_hit_flat();
    int lines_old = 0, lines_new = 0;
    for (int step = 0; step < 300000; step++) {
        const uint64_t what = r() % 1000;
        if (what < 6) {
            versions[r() % 4096]++;
        } else if (what < 8) {
            destroy_gen++;
        } else if (what < 12) {
            epoch++;
            if (flat) {   // (the same keys in both; started over together, as the map is past its bound)
                if (new_impl::flat_hits().used != old_impl::handle_hits().size()) {
                    fprintf(stderr, "the table holds %u keys against %zu\n", new_impl::flat_hits().used, old_impl::handle_hits().size());
                    return 1;
                }
                if (old_impl::handle_hits().size() > 1024) old_impl::handle_hits().clear(), new_impl::flat_hits().wipe();
            } else {
                if (old_impl::handle_hits().size() > 1024) old_impl::handle_hits().clear();
                if (new_impl::handle_hits().size() > 1024) new_impl::handle_hits().clear();
            }
        } else {
            const uint32_t handle = (uint32_t)(r() % 3000 + 1) | (uint32_t)(r() % 8) << 20;
            const VkImageViewType want = (VkImageViewType)(r() % 4);
            const ViewUse use = (ViewUse)(r() % 3);
            const VkFormat as = r() % 4 ? VK_FORMAT_UNDEFINED : VK_FORMAT_R32_UINT;
            Texture* ta = nullptr;
            Texture* tb = nullptr;
            uint32_t la = 7, lb = 7;
            const uint64_t gen0 = destroy_gen, bumps0 = gen_bumps;   // (each side from the same state)
            trace.clear();
            hit_lines = &lines_old;
            const VkImageView va = old_impl::texture_view_of(handle, want, use, as, &ta, &la);
            const std::string sa = trace;
            const uint64_t gen_a = destroy_gen, bumps_a = gen_bumps;
            destroy_gen = gen0, gen_bumps = bumps0;
            trace.clear();
            hit_lines = &lines_new;
            const VkImageView vb = new_impl::texture_view_of(handle, want, use, as, &tb, &lb);
            if (va != vb || ta != tb || la != lb || sa != trace || destroy_gen != gen_a || gen_bumps != bumps_a) {
                fprintf(stderr, "texture_view_of(%#x) differs at step %d: [%s] against [%s]\n", handle, step, sa.c_str(), trace.c_str());
                return 1;
            }
        }
    }
    const size_t held = flat ? new_impl::flat_hits().used : new_impl::handle_hits().size();
    if (old_impl::handle_hits().size() != held) {
        fprintf(stderr, "handle_hits holds %zu against %zu\n", old_impl::handle_hits().size(), held);
        return 1;
    }
    hit_lines = nullptr;
    // (a view refused for want of memory: not kept, either side; made again in that frame (the dummy still) and from the
    // next frame on (a view))
    auto refused = [](auto view_of, const char* side) {
        const uint32_t handle = 2;   // (registered, an image, a 2D view: see the stubs)
        versions[2]++, frame_no++;
        no_memory = true;
        const VkImageView v1 = view_of(handle);
        no_memory = false;
        trace.clear();
        const VkImageView v2 = view_of(handle);
        const bool again = trace.find("texture_of") != std::string::npos;
        frame_no++;
        const VkImageView v3 = view_of(handle);
        if (v1 || v2 || !again || !v3) {
            fprintf(stderr, "%s: a view refused for want of memory was kept (%p %p, resolved again: %d, next frame %p)\n", side,
                    (void*)v1, (void*)v2, (int)again, (void*)v3);
            return false;
        }
        return true;
    };
    // (the same, with the frame moved on by another thread's present between the refusal and texture_view_of's look at it:
    // still not kept, so the next call, in the new frame, resolves it again and has its view)
    auto refused_late = [](auto view_of, const char* side) {
        const uint32_t handle = 2;
        versions[2]++, frame_no++;
        no_memory = present_meanwhile = true;
        const VkImageView v1 = view_of(handle);
        no_memory = present_meanwhile = false;
        trace.clear();
        const VkImageView v2 = view_of(handle);
        const bool again = trace.find("texture_of") != std::string::npos;
        if (v1 || !again || !v2) {
            fprintf(stderr, "%s: a view refused as the frame moved on was kept (%p, resolved again: %d, then %p)\n", side,
                    (void*)v1, (int)again, (void*)v2);
            return false;
        }
        return true;
    };
    if (!refused([](uint32_t h) { return old_impl::texture_view_of(h, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample); }, "std::unordered_map") ||
        !refused([](uint32_t h) { return new_impl::texture_view_of(h, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample); }, flat ? "the table" : "FlatMap") ||
        !refused_late([](uint32_t h) { return old_impl::texture_view_of(h, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample); }, "std::unordered_map") ||
        !refused_late([](uint32_t h) { return new_impl::texture_view_of(h, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample); }, flat ? "the table" : "FlatMap"))
        return 1;
    const long long counted = new_impl::st_hit_kept.load() + new_impl::st_hit_new.load() + new_impl::st_hit_ver.load() +
                              new_impl::st_hit_gen.load() + new_impl::st_flat_stale.load() + new_impl::st_flat_touch.load() +
                              new_impl::st_flat_touch_full.load();
    printf("same %s %d %d %lld\n", flat ? "flat" : "map", lines_old, lines_new, counted);
}
'''


def cut(source, start, end):
    first = source.index(start)
    return source[first:source.index(end, first)]


def harness():
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    shader = (VK / "vk_shader.cpp").read_text(encoding="utf-8")
    hits = cut(draw, "struct HandleHit {", "\n// (longshot) RX_VK_TRACE_TEX")
    tls = re.search(r"TLS_OBJECT\(handle_hits, (.+)\)\s*$", hits, re.M)
    if not tls:
        raise SystemExit("handle_hits is no longer a TLS_OBJECT: update this check")
    # (and what follows it, the flat table of RX_VK_TEX_HIT_FLAT: compiled too, the runs below take either branch)
    hits = hits[:tls.start()] + "inline %s& handle_hits() { static %s m; return m; }\n" % (tls.group(1), tls.group(1)) + \
        hits[tls.end():]
    view_of = cut(draw, "VkImageView texture_view_of(", "/// A uniform buffer's descriptor range")
    for name, text in (("vk_draw.cpp", draw), ("vk_shader.cpp", shader)):
        if '#include "flat_map.h"' not in text:
            raise SystemExit(f"{name} does not include flat_map.h")
    for decl in ("TLS_OBJECT(handle_hits, FlatMap<", "static thread_local FlatMap<uint64_t, PipeEntry*> mine;"):
        if decl not in draw:
            raise SystemExit(f"vk_draw.cpp: {decl} is gone")
    if "thread_local FlatMap<uint64_t, Pick> picks;" not in shader:
        raise SystemExit("vk_shader.cpp: picks is no longer a FlatMap")
    if "r.c1_at.reset();" not in draw or "r.c1_at.clear();" in draw:
        raise SystemExit("vk_draw.cpp: c1_at is emptied at each recording's start with reset (its array kept), not clear")
    body = "VkFormat last_view_format = VK_FORMAT_UNDEFINED;\n" + hits + view_of
    # (the reference: std::unordered_map, the map's branch whatever RX_VK_TEX_HIT_FLAT says)
    if body.count("bool tex_hit_flat() {") != 1:
        raise SystemExit("vk_draw.cpp: tex_hit_flat() is gone: update this check")
    reference = body.replace("bool tex_hit_flat() {", "bool tex_hit_flat() { return false; }\nbool tex_hit_flat_read() {")
    old = "namespace old_impl {\ntemplate <class K, class V> using FlatMap = std::unordered_map<K, V>;\n" + reference + "}\n"
    new = "namespace new_impl {\n" + body + "}\n"
    return STUBS + old + new + MAIN


# (RX_VK_TEX_HIT_FLAT, RX_VK_LOG_HITS) -> the way the FlatMap side takes, and whether the lookups are counted and logged
RUNS = (((None, None), "flat", False), (("0", None), "map", False), (("1", None), "flat", False), (("1", "1"), "flat", True),
        (("0", "1"), "map", True))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", help="the C++ compiler (else CXX, then llvm-mingw's clang++, then clang++, g++ or c++)")
    args = parser.parse_args()
    cxx = compiler(args.cxx)
    with tempfile.TemporaryDirectory(prefix="longshot-flat-map-") as tmp:
        src = Path(tmp) / "flat_map_test.cpp"
        exe = Path(tmp) / "flat_map_test.exe"
        src.write_text(harness(), encoding="utf-8")
        build = subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wno-unused-variable", "-Wno-unused-function",
                                "-I", str(VK), str(src), "-o", str(exe)], text=True, capture_output=True)
        if build.returncode:
            raise SystemExit(build.stderr[-4000:])
        clean = {k: v for k, v in os.environ.items() if k.upper() not in ("RX_VK_TEX_HIT_FLAT", "RX_VK_LOG_HITS")}
        for (flat, log), way, logged in RUNS:
            env = dict(clean)
            if flat is not None:
                env["RX_VK_TEX_HIT_FLAT"] = flat
            if log is not None:
                env["RX_VK_LOG_HITS"] = log
            run = subprocess.run([str(exe)], text=True, capture_output=True, timeout=120, env=env)
            got = run.stdout.split()
            case = "RX_VK_TEX_HIT_FLAT=%s RX_VK_LOG_HITS=%s" % (flat, log)
            if run.returncode or len(got) != 5 or got[0] != "same":
                raise SystemExit("%s: %s" % (case, run.stderr or run.stdout or f"exit {run.returncode}"))
            lines_old, lines_new, counted = int(got[2]), int(got[3]), int(got[4])
            if got[1] != way:
                raise SystemExit("%s: texture_view_of took the %s, not the %s" % (case, got[1], way))
            if logged and not (lines_new == lines_old >= 1 and counted > 0):
                raise SystemExit("%s: the 200000-binding line logged %d times against the map's %d (counted %d)"
                                 % (case, lines_new, lines_old, counted))
            if not logged and (lines_new or lines_old or counted):
                raise SystemExit("%s: lookups counted with RX_VK_LOG_HITS off (%d lines, %d counts)" % (case, lines_new, counted))
            print("ok: %s: the %s, as the map%s" % (case, way, ", counted and logged" if logged else ", nothing counted"))
    print("PASS: FlatMap answers as std::unordered_map did, and texture_view_of does the same over either, and over the flat table")


if __name__ == "__main__":
    main()
