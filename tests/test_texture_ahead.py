"""Textures prepared ahead of their first draw (RX_VK_TEX_AHEAD; no game/GPU required).

The renderer makes and uploads a texture at the first draw that samples it, so the textures of the area a save is in all
come in the first frames after its loading screen (700 to 1200 of them, two frames of about a second each on a Steam
Deck). The host announces each texture when the game makes it, 5 to 60 seconds before: with the switch on, the ones a
draw has sampled before (kept in the game folder's cache/ between runs) are made and uploaded during the loading screen
instead, a few milliseconds a light frame.

This compiles and runs the rules (gpu/vk/texture_ahead.h: the signature, the place, the allowance, the room, the queue,
the list and its file) and checks that the renderer uses them where it should.

python -I -B tests/test_texture_ahead.py [--cxx g++]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu/vk"


def check_source():
    fail = []
    tex = (VK / "vk_texture.cpp").read_text(encoding="utf-8")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    header = (VK / "vk_texture.h").read_text(encoding="utf-8")
    if '#include "texture_ahead.h"' not in tex:
        fail.append("vk_texture.cpp does not include texture_ahead.h")
    for needle in ("void texture_ahead_made(const nvn_tex* t);", "void texture_ahead_gone(const nvn_tex* t);",
                   "void texture_ahead_frame(int64_t draws);", "void texture_ahead_run();"):
        if needle not in header:
            fail.append("vk_texture.h does not declare: " + needle)
    # the host's announcements reach the queue, and a texture released leaves it
    if "texture_ahead_made(t);" not in block(replay, "void texture_created_of(const nvn_tex* t)"):
        fail.append("vk_replay.cpp: texture_created_of does not hand the texture to texture_ahead_made")
    if "texture_ahead_gone(t);" not in block(replay, "void texture_released_of(const nvn_tex* t)"):
        fail.append("vk_replay.cpp: texture_released_of does not take the texture out (texture_ahead_gone)")
    # prepared in a submission's recording, once its uploads have a command buffer, before its commands are replayed
    submit = block(replay, "bool run_submit(const uint64_t* handles, int n, uint64_t value, uint64_t queue, bool memory_work, int cb = 0,")
    if "texture_ahead_run();" not in submit:
        fail.append("vk_replay.cpp: run_submit does not call texture_ahead_run")
    elif not submit.index("begin_recording(tag);") < submit.index("texture_ahead_run();") < submit.index("replay_handle(cmd,"):
        fail.append("vk_replay.cpp: texture_ahead_run is not between the recording's start and its commands")
    # the allowance comes from the draws of the frame before, once a game frame: the same on a slow PC and a fast one
    tick = block(replay, "void status_tick()")
    if "texture_ahead_frame(" not in tick:
        fail.append("vk_replay.cpp: status_tick does not call texture_ahead_frame")
    elif "draw_stats(" not in tick[:tick.index("texture_ahead_frame(")]:
        fail.append("vk_replay.cpp: status_tick does not give texture_ahead_frame the frame's draws (draw_stats)")
    # off unless asked for, block formats in the game's own memory only, and through the same path as a draw's first use
    mode = block(tex, "int ahead_mode()")
    if 'texture_ahead::mode(getenv("RX_VK_TEX_AHEAD"))' not in mode:
        fail.append("ahead_mode: RX_VK_TEX_AHEAD no longer read through texture_ahead::mode")
    if "return ahead_mode() != 0;" not in block(tex, "bool ahead_on()"):
        fail.append("ahead_on: RX_VK_TEX_AHEAD no longer turns it on, or it is no longer off without it")
    wanted = block(tex, "bool ahead_wanted(const nvn_texdesc& d, uint64_t gpu, uint64_t size)")
    for needle in ("nvn_block_size(", "1ull << 39", "bw > 1 || bh > 1"):
        if needle not in wanted:
            fail.append("ahead_wanted no longer has: " + needle)
    # (the list holds a texture where the game put it: what one area drew is not prepared in another)
    if "texture_ahead::place(texture_ahead::signature(" not in block(tex, "uint64_t ahead_signature(const nvn_texdesc& d, const nvn_texlayout& L, uint64_t gpu)"):
        fail.append("ahead_signature no longer ties a texture's signature to where its storage starts (texture_ahead::place)")
    made = block(tex, "void texture_ahead_made(const nvn_tex* t)")
    for needle in ("ahead_on()", "ahead_wanted(t->d, t->gpu, t->L.size)", "ahead_queue.made("):
        if needle not in made:
            fail.append("texture_ahead_made no longer has: " + needle)
    learn = block(tex, "void ahead_learn(const Texture& tex) {")
    # (only a texture first drawn soon after the game made it: a load's, not one met minutes later in play; and the
    # list bounded)
    for needle in ("ahead_on()", "ahead_wanted(tex.d, tex.gpu, tex.L.size)", "texture_ahead::remember(&ahead_drawn, ",
                   "ahead_queue.made_at(tex.gpu, &made)", "texture_ahead::learnable(made, "):
        if needle not in learn:
            fail.append("ahead_learn no longer has: " + needle)
    run = block(tex, "void texture_ahead_run()")
    for needle in ("ahead_on()", "texture_ahead::room(", "ahead_drawn.count(", "texture_get(&t, true)", "ahead_allow_ns"):
        if needle not in run:
            fail.append("texture_ahead_run no longer has: " + needle)
    # (the list read only by a mode that uses it, and only once a texture is to be looked up in it: with =2, or with no
    # room, it was read for nothing)
    load = block(tex, "void ahead_load()")
    if "texture_ahead::load_list(ahead_mode(), " not in load or "load_drawn(" in load:
        fail.append("ahead_load: the list's file is read whatever the mode (texture_ahead::load_list)")
    if "if (!ahead_all()) ahead_load();" not in run:
        fail.append("texture_ahead_run: the list is asked for with RX_VK_TEX_AHEAD=2")
    elif not run.index("ahead_queue.take(now, &t)") < run.index("if (!ahead_all()) ahead_load();"):
        fail.append("texture_ahead_run: the list is read before a texture is taken to look it up")
    if run.count("ahead_load()") != 1:
        fail.append("texture_ahead_run: ahead_load is called somewhere besides the lookup")
    # (room for the texture taken as well as the cache now: the cache is charged when its image is made)
    if "texture_ahead::room(total_bytes, ahead_budget_bytes, ahead_cost(t))" not in run:
        fail.append("texture_ahead_run: the room checked leaves out the cost of the texture about to be made (ahead_cost)")
    elif not run.index("ahead_cost(t)") < run.index("texture_get(&t, true)"):
        fail.append("texture_ahead_run: the texture's cost is checked after it is made")
    # (the cost is of the image create() will make, not of the texture as the game described it: check_against_create
    # runs these beside create()'s own lines)
    cost = block(tex, "uint64_t ahead_cost(const nvn_tex& t)")
    for needle in ("texture_ahead::made_cost(", "nvn_block_size(", "vk_format(t.d.format)", "ahead_shape(t.d)",
                   "ahead_trim_limits()", "ahead_bc_rule()", "ahead_sparse(", "bc_ready"):
        if needle not in cost:
            fail.append("ahead_cost no longer has: " + needle)
    # (RX_VK_TEX_AHEAD=2: every block-compressed texture the game makes, the list neither asked nor grown; the same room
    # and allowance)
    if "return ahead_mode() == 2;" not in block(tex, "bool ahead_all()"):
        fail.append("ahead_all: RX_VK_TEX_AHEAD=2 no longer chooses every texture, or another value does")
    if "if (!ahead_on() || ahead_all() || !ahead_wanted(tex.d, tex.gpu, tex.L.size)) return;" not in learn:
        fail.append("ahead_learn: with RX_VK_TEX_AHEAD=2 the list of textures drawn still grows")
    if "known = ahead_all() || ahead_drawn.count(" not in run:
        fail.append("texture_ahead_run: RX_VK_TEX_AHEAD=2 does not prepare a texture no earlier load drew")
    frame = block(tex, "void texture_ahead_frame(int64_t draws)")
    for needle in ("texture_ahead::allowance_ns(draws, ", "ahead_queue.trim(", "texture_ahead::save_drawn("):
        if needle not in frame:
            fail.append("texture_ahead_frame no longer has: " + needle)
    # what a draw samples for the first time is remembered; what was prepared is not learnt from itself
    up = block(tex, "bool upload(Texture& tex, const Ranges* dirty)")
    if "ahead_learn(tex);" not in up or "!ahead_running" not in up:
        fail.append("upload() does not remember a draw's first upload (ahead_learn, outside the preparing)")
    # the switches are documented by their rows in gpu/vk/switches.def
    rows = {name: next((l for l in (ROOT / "gpu/vk/switches.def").read_text(encoding="utf-8").splitlines()
                        if l.startswith("SW(%s," % name)), "") for name in ("RX_VK_TEX_AHEAD", "RX_VK_TEX_AHEAD_MS")}
    for name, needle in (("RX_VK_TEX_AHEAD", "=1 makes and uploads"), ("RX_VK_TEX_AHEAD", "longshot_textures_drawn.bin"),
                         ("RX_VK_TEX_AHEAD", "=2 every block-compressed texture"), ("RX_VK_TEX_AHEAD_MS", "<n>")):
        if needle not in rows[name]:
            fail.append("gpu/vk/switches.def: %s's row does not document: %s" % (name, needle))
    if fail:
        raise SystemExit("\n".join(fail))


# create()'s own lines and the room check's, compiled into one program and run on the same textures. The room check counts
# what create() will make of a texture (its top levels left out, decoded ASTC kept as BC blocks, a sparse array), by rules
# written again in texture_ahead.h so that create() itself is not touched: this is what keeps the two from drifting apart.
AGAINST_CREATE = r'''
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vulkan/vulkan.h>
#define _Static_assert static_assert
#include "gpu/render/rx_nvn.h"
#include "gpu/vk/compat/longshot_env.h"
#include "gpu/vk/astc_bc_policy.h"
#include "gpu/vk/texture_ahead.h"
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace mkwvk {
struct Texture {
    uint32_t width = 1, height = 1, depth = 1, levels = 1, layers = 1, skip = 0;
    bool sparse = false, bc = false, bc_resized = false;
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageType type = VK_IMAGE_TYPE_2D;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    uint64_t bytes = 0;
};
struct VkFormatInfo {
    VkFormat format;
    bool astc;
    int block_w, block_h;
};
// (this run's device and settings, and the format of the texture looked at, as vk_format and nvn_block_size give it)
struct { bool sparse_images = false; VkPhysicalDevice physical{}; VkPhysicalDeviceProperties props{}; } dev;
bool small_mips, bc_is_ready, sparse_formats;
uint64_t vram_allowed;
VkFormatInfo format_now;
int bpb_now, bc_asked;
struct SparseAsk { VkFormat format; VkImageUsageFlags usage; int n; } sparse_ask;

bool low_vram_texture_mips() { return small_mips; }
bool bc_ready() { return bc_asked++, bc_is_ready; }
bool bc7_enabled() { return false; }
bool vram_usage(uint64_t* used, uint64_t* budget, uint64_t* = nullptr) { *used = 0, *budget = vram_allowed; return true; }
bool texture_size_ok(VkImageType, uint32_t, uint32_t, uint32_t, uint32_t, int) { return true; }
bool is_depth_format(VkFormat) { return false; }   // (no block format is one)
void logf(const char*, ...) {}
VkFormatInfo vk_format(int) { return format_now; }
int nvn_block_size(int, int* bw, int* bh) { return *bw = format_now.block_w, *bh = format_now.block_h, bpb_now; }
VkFormat image_format_of(VkFormat vf, bool astc_decoded) { return astc_decoded ? VK_FORMAT_R8G8B8A8_UNORM : vf; }
@HELPERS@
@KBCDIM@
}  // namespace mkwvk
extern "C" VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceSparseImageFormatProperties(
        VkPhysicalDevice, VkFormat format, VkImageType, VkSampleCountFlagBits, VkImageUsageFlags usage, VkImageTiling,
        uint32_t* n, VkSparseImageFormatProperties*) {
    mkwvk::sparse_ask = {format, usage, mkwvk::sparse_ask.n + 1};
    *n = mkwvk::sparse_formats ? 1 : 0;
}
namespace mkwvk {
// (create()'s lines that end in the image's bytes, and those bytes for an image that is not sparse)
uint64_t bytes_by_create(Texture& x, bool astc, int bw, int bh, int bpb, int from) {
@COST@
    return x.bytes;
}
// (create(), from its first look at the texture's size to the image's bytes: what it makes, without making it)
const Texture* made_by_create(Texture& x, const nvn_tex* t, VkFormat vf, bool astc, int bw, int bh, int bpb) {
@PROLOGUE@
    const nvn_texdesc& d = t->d;
@FRONT@
    bytes_by_create(x, astc, bw, bh, bpb, from);
    return &x;
}
@OURS@
}  // namespace mkwvk

using namespace mkwvk;
struct Format { VkFormat vk; bool astc; int bw, bh, bpb; };
static const Format formats[] = {
    {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, false, 4, 4, 8},    {VK_FORMAT_BC3_UNORM_BLOCK, false, 4, 4, 16},
    {VK_FORMAT_BC7_SRGB_BLOCK, false, 4, 4, 16},         {VK_FORMAT_ASTC_4x4_UNORM_BLOCK, false, 4, 4, 16},
    {VK_FORMAT_ASTC_8x8_SRGB_BLOCK, false, 8, 8, 16},    // (the two above: a GPU that samples ASTC itself)
    {VK_FORMAT_R8G8B8A8_UNORM, true, 4, 4, 16},          {VK_FORMAT_R8G8B8A8_UNORM, true, 5, 5, 16},
    {VK_FORMAT_R8G8B8A8_SRGB, true, 6, 6, 16},           {VK_FORMAT_R8G8B8A8_UNORM, true, 8, 8, 16},
    {VK_FORMAT_R8G8B8A8_UNORM, true, 12, 12, 16},        // (the five above: ASTC decoded)
};
enum Mode { EXACT, CARD_DECIDES, UNEVEN };
static long checked, exact, strips, sparse_made, bc_made, trimmed;

// One texture through both: what create() makes of it against what the room check counts for it
static const Texture look(const nvn_tex& t, const Format& f, Mode mode) {
    format_now = {f.vk, f.astc, f.bw, f.bh}, bpb_now = f.bpb;
    Texture x;
    sparse_ask = {}, bc_asked = 0;
    CHECK(made_by_create(x, &t, f.vk, f.astc, f.bw, f.bh, f.bpb));
    const SparseAsk create_asked = sparse_ask;
    const int create_bc_asked = bc_asked;
    sparse_ask = {}, bc_asked = 0;
    const uint64_t cost = ahead_cost(t);
    // (the driver is asked about sparse images for the same textures, of the same format and uses)
    CHECK(sparse_ask.n == create_asked.n && sparse_ask.format == create_asked.format && sparse_ask.usage == create_asked.usage);
    // (and BC only for an image create() asks it for)
    CHECK(bc_asked <= create_bc_asked);
    checked++, sparse_made += x.sparse, bc_made += x.bc, trimmed += x.skip != 0;
    if (x.sparse) {   // (a sparse image gets memory in chunks of whole tiles as it is written: not prepared ahead)
        CHECK(cost == texture_ahead::kNotAhead);
        return x;
    }
    CHECK(cost >= x.bytes);   // (never less than the image made: the reserve holds)
    if (cost == x.bytes) {
        exact++;
        return x;
    }
    // (more only where texture_ahead.h says so. RX_VK_UNEVEN_BC=0: an image resized to even blocks, or given fewer levels,
    // is counted as the RGBA8 it was)
    CHECK(f.astc);
    if (mode == UNEVEN && x.bc) return x;
    // (and finer ASTC blocks between the two sizes they are kept as BC from, where the card's allowance decides: the larger
    // of the two, by create()'s own count of each)
    Texture as = x;
    as.bc = false, as.format = VK_FORMAT_R8G8B8A8_UNORM;
    const uint64_t rgba8 = bytes_by_create(as, true, f.bw, f.bh, f.bpb, 0);
    as.bc = true, as.format = VK_FORMAT_BC3_UNORM_BLOCK;
    const uint64_t bc = bytes_by_create(as, true, f.bw, f.bh, f.bpb, 0);
    CHECK(f.bw * f.bh < 36 && cost == std::max(rgba8, bc));
    // (a run whose card keeps them RGBA8: more than the image only by the whole blocks of one a texel or two high)
    if (mode == EXACT) {
        CHECK(!x.bc && x.bytes == rgba8 && bc > rgba8);
        strips++;
    }
    return x;
}

int main(int argc, char** argv) {
    CHECK(argc == 7);
    const Mode mode = (Mode)std::atoi(argv[1]);
    small_mips = std::atoi(argv[2]), bc_is_ready = std::atoi(argv[3]);
    dev.sparse_images = std::atoi(argv[4]), sparse_formats = std::atoi(argv[5]);
    vram_allowed = std::strtoull(argv[6], nullptr, 10) << 20;
    const bool defaults = mode == EXACT && !small_mips && bc_is_ready && !dev.sparse_images && !getenv("RX_VK_TEX_MAX_DIM");
    if (defaults) {
        // (the textures tests/test_texture_ahead.cpp works out by hand, through create()'s own lines: the same numbers)
        nvn_tex t{};
        t.d.target = NVN_TEXTURE_TARGET_2D, t.d.width = t.d.height = 6144, t.d.depth = 1, t.d.levels = 13;
        Texture x = look(t, formats[8], mode);   // (Ocarina's map: one top level out, one layer, so RGBA8)
        CHECK(x.skip == 1 && !x.bc && x.width == 3072 && x.levels == 12 && x.bytes == 50331640);
        t.d.target = NVN_TEXTURE_TARGET_2D_ARRAY, t.d.width = t.d.height = 1365, t.d.depth = 90, t.d.levels = 11;
        x = look(t, formats[8], mode);           // (its terrain arrays: whole, as BC blocks)
        CHECK(x.skip == 0 && x.bc && x.layers == 90 && x.bytes == 224792640);
        t.d.width = t.d.height = 8192, t.d.depth = 68, t.d.levels = 14;
        x = look(t, formats[8], mode);           // (create()'s example: two top levels out, as BC blocks)
        CHECK(x.skip == 2 && x.bc && x.width == 2048 && x.levels == 12 && x.bytes == 380285376);
        t.d.width = t.d.height = 4096, t.d.depth = 200, t.d.levels = 13;
        x = look(t, formats[1], mode);           // (BC3 the GPU samples: one top level out, over RX_VK_TEX_MAX_MB)
        CHECK(x.skip == 1 && !x.sparse && x.bytes == 1118486400);
    }
    // (every target, sizes at and around each limit, odd sizes whose blocks do not halve evenly, more levels than a size has)
    static const int targets[] = {NVN_TEXTURE_TARGET_2D, NVN_TEXTURE_TARGET_2D, NVN_TEXTURE_TARGET_2D_ARRAY,
                                  NVN_TEXTURE_TARGET_2D_ARRAY, NVN_TEXTURE_TARGET_CUBEMAP, NVN_TEXTURE_TARGET_CUBEMAP_ARRAY,
                                  NVN_TEXTURE_TARGET_3D, NVN_TEXTURE_TARGET_1D, NVN_TEXTURE_TARGET_1D_ARRAY,
                                  NVN_TEXTURE_TARGET_2D_MULTISAMPLE_ARRAY, NVN_TEXTURE_TARGET_RECTANGLE};
    static const uint32_t sizes[] = {0, 1, 3, 4, 5, 16, 85, 256, 341, 512, 682, 768, 1024, 1025, 1365, 1536,
                                     2047, 2048, 2049, 3072, 4096, 6144, 8192, 16384};
    static const uint32_t depths[] = {0, 1, 1, 2, 6, 7, 12, 68, 90, 200};
    static const uint32_t levels[] = {0, 1, 2, 5, 9, 11, 12, 13, 14, 15, 40};
    static const int samples[] = {0, 1, 1, 1, 1, 4};
    uint64_t seed = 0x9E3779B97F4A7C15ull;
    const auto pick = [&seed](size_t n) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return (size_t)((seed >> 33) % n);
    };
    for (int i = 0; i < 400000; i++) {
        nvn_tex t{};
        t.d.target = targets[pick(std::size(targets))];
        t.d.width = sizes[pick(std::size(sizes))], t.d.height = sizes[pick(std::size(sizes))];
        t.d.depth = depths[pick(std::size(depths))], t.d.levels = levels[pick(std::size(levels))];
        t.d.samples = samples[pick(std::size(samples))];
        if (pick(50) == 0) t.d.flags = 0x10;   // (linear: one level)
        look(t, formats[pick(std::size(formats))], mode);
    }
    // (the run looked at what it is for: images trimmed, kept as BC, sparse, and, outside what is not known, every one exact)
    CHECK(trimmed > 1000);
    CHECK(bc_made > 1000 || !bc_is_ready);
    CHECK((sparse_made > 100) == (dev.sparse_images && sparse_formats));
    CHECK(mode != EXACT || (exact + sparse_made + strips == checked && strips * 100 < checked));
    std::printf("PASS: %ld textures as create() makes them (%ld trimmed, %ld as BC, %ld sparse, %ld counted exactly)\n", checked,
                trimmed, bc_made, sparse_made, exact);
    return 0;
}
'''

# (what a run of the program above is: its name, the mode (0: every count exact; 1: the card's allowance decides for some,
# counted as the larger of RGBA8 and BC; 2: RX_VK_UNEVEN_BC=0, counted as RGBA8), Minimum's small levels, BC allowed, sparse
# images, sparse formats, the VRAM allowed in MB, and the switches set)
AGAINST_CREATE_RUNS = [
    ("defaults", 0, 0, 1, 0, 0, 11229, {}),
    ("sparse images", 0, 0, 1, 1, 1, 11229, {}),
    ("sparse images, no format with sparse residency", 0, 0, 1, 1, 0, 11229, {}),
    ("Minimum on a card of small video memory", 0, 1, 1, 0, 0, 11229, {}),
    ("ASTC as RGBA8 (no BC)", 0, 0, 0, 0, 0, 11229, {}),
    ("the limits set by switch", 0, 0, 1, 1, 1, 11229,
     {"RX_VK_TEX_MAX_DIM": "512", "RX_VK_TEX_SKIP_MB": "2", "RX_VK_TEX_MAX_MB": "64", "RX_VK_ASTC_BC_MB": "4"}),
    ("RX_VK_ASTC_BC_ALL=0 on a small card", 0, 0, 1, 0, 0, 3674, {"RX_VK_ASTC_BC_ALL": "0"}),
    ("a card of 4 GB", 1, 1, 1, 0, 0, 3674, {}),
    ("RX_VK_ASTC_BC_ALL=1", 1, 0, 1, 0, 0, 11229, {"RX_VK_ASTC_BC_ALL": "1"}),
    ("a card of 4 GB, RX_VK_ASTC_BC_MB=0", 1, 0, 1, 0, 0, 3674, {"RX_VK_ASTC_BC_MB": "0"}),
    ("RX_VK_ASTC_BC_MB=100", 1, 0, 1, 0, 0, 11229, {"RX_VK_ASTC_BC_MB": "100"}),
    ("RX_VK_UNEVEN_BC=0", 2, 0, 1, 0, 0, 11229, {"RX_VK_UNEVEN_BC": "0"}),
    ("RX_VK_UNEVEN_BC=0, RX_VK_UNEVEN_RGBA8=1", 2, 0, 1, 0, 0, 11229, {"RX_VK_UNEVEN_BC": "0", "RX_VK_UNEVEN_RGBA8": "1"}),
    ("RX_VK_UNEVEN_BC=0, RX_VK_ASTC_BC_MB=0 on a card of 4 GB", 2, 0, 1, 0, 0, 3674,
     {"RX_VK_UNEVEN_BC": "0", "RX_VK_ASTC_BC_MB": "0"}),
]
AGAINST_CREATE_SWITCHES = ("RX_VK_TEX_MAX_DIM", "RX_VK_TEX_SKIP_MB", "RX_VK_TEX_MAX_MB", "RX_VK_ASTC_BC_MB", "RX_VK_ASTC_BC_ALL",
                           "RX_VK_UNEVEN_BC", "RX_VK_UNEVEN_RGBA8", "RX_VK_LOW_VRAM_MIPS")


def check_against_create(cxx, headers, tmp):
    source = (VK / "vk_texture.cpp").read_text(encoding="utf-8-sig")
    create = block(source, "Texture* create(const Key& key,")
    prologue = between(create, "    int from = 0;", "    x.aspect =")
    front = between(create, "    x.width = std::max(1u, d.width);", "    const VkFormatProperties fp = format_props(x.format);")
    # (what create() does between the BC choice and the image's bytes is not compiled here: it must not change what the
    # bytes are counted from, or the comparison would no longer cover create())
    skipped = between(create, "    const VkFormatProperties fp = format_props(x.format);", "    // what it costs:")
    sizing = re.findall(r"\bx\.(width|height|depth|levels|layers|format|bc|skip|sparse|samples|type)\s*(?:[-+*/|&]?=)(?!=)", skipped)
    if sizing:
        raise SystemExit("vk_texture.cpp: create() sets x.%s after its BC choice, where check_against_create does not look: "
                         "move it before, or cut that part into the check" % ", x.".join(sorted(set(sizing))))
    at = create.index("    // what it costs:")
    cost = create[at:create.index("\n", create.index("    x.bytes = ", at)) + 1]
    helpers = "\n".join(block(source, marker) for marker in (
        "bool is_bc(VkFormat f)", "bool is_astc(VkFormat f)", "uint64_t texture_level_units(",
        "VkFormat widened(VkFormat f, int* from_bpb)"))
    bc_dim = [line for line in source.splitlines() if line.startswith("constexpr uint32_t kBcDim = ")]
    if len(bc_dim) != 1:
        raise SystemExit("vk_texture.cpp: kBcDim, the BC encoder's scratch size, is no longer one line the check can take")
    ours = "\n".join(block(source, marker) for marker in (
        "texture_ahead::Shape ahead_shape(const nvn_texdesc& d)", "texture_ahead::TrimLimits ahead_trim_limits()",
        "texture_ahead::BcRule ahead_bc_rule()",
        "bool ahead_sparse(const texture_ahead::Shape& s, VkFormat image, bool decoded, uint64_t whole_bytes, uint64_t max_bytes)",
        "uint64_t ahead_cost(const nvn_tex& t)"))
    cpp = Path(tmp) / "against_create.cpp"
    exe = Path(tmp) / ("against-create.exe" if os.name == "nt" else "against-create")
    cpp.write_text(AGAINST_CREATE.replace("@HELPERS@", helpers).replace("@KBCDIM@", bc_dim[0]).replace("@COST@", cost)
                   .replace("@PROLOGUE@", prologue).replace("@FRONT@", front).replace("@OURS@", ours), encoding="utf-8")
    cmd = [cxx, "-std=c++20", "-O2", "-I", str(ROOT)] + (["-I", headers] if headers else [])
    subprocess.run(cmd + [str(cpp), "-o", str(exe)], check=True)
    failed = []
    for name, mode, small, bc, sparse, sparse_formats, vram_mb, switches in AGAINST_CREATE_RUNS:
        env = {k: v for k, v in os.environ.items() if k not in AGAINST_CREATE_SWITCHES}
        env.update(switches)
        if subprocess.run([str(exe), *map(str, (mode, small, bc, sparse, sparse_formats, vram_mb))], env=env).returncode:
            failed.append(name)
    if failed:
        raise SystemExit("the room check's cost and create() differ: " + ", ".join(failed))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--headers", default=os.environ.get("LONGSHOT_VULKAN_HEADERS"),
                        help="the Vulkan headers' include folder (create()'s lines use Vulkan's types)")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="texture-ahead-") as tmp:
        exe = Path(tmp) / "texture-ahead"
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/test_texture_ahead.cpp"), "-o",
                        str(exe)], check=True)
        subprocess.run([str(exe), tmp], check=True)
        check_against_create(args.cxx, args.headers, tmp)
    check_source()


if __name__ == "__main__":
    main()
