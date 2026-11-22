"""Texture packs, the host's side (host/texture_packs.c): which of the game's textures the packs that are on replace, read from
the player's own index (nx2/texture_index.py's, made here from synthetic BNTX files), and what the renderer is given for each.

host/texture_packs.c is built with host/png_decode.c, miniz and the POSIX stand-ins, and stand-ins for the loader (which mods
are packs and where their files are), zs.c (the files here are plain BNTX) and mods.c (no mod serves a game file). Checked:
the index made at the first start with a pack from each file's header alone, the same as nx2/texture_index.py makes, and
made again only when a RomFS folder changed; the short name and the long file/name form; a name two files have, a name the game has not and an array texture refused,
each with its reason; a later pack winning a texture; a mod without gfx.textures, or without a textures folder, being no
pack; the size, signature and full hash given for a texture being nx2/texture_index.py's for its data; a pack's PNG decoded
and a broken one refused; a second start taking the numbers from modcache/texture_hashes.txt; and with no pack, nothing read
(the index may be missing and nothing is said). An upscale recipe (host/modapi/recipes.c's, stood in for here): its job
written for the launcher's runner with the textures its patterns name in the index, each with its picture (level 0 of the
texture in the file the game is served, through a stand-in for the renderer's decoder, tests/test_texture_decode.py checking
the real one) as an RGBA PNG in in/, named by the job's "in" as the launcher's UpscaleJobs.cs reads it; the pictures of an
earlier start kept (in/sources.txt) and one whose file changed made again; a format the decoder does not take left out of
the job; no job written without a decoder; nothing replaced until the runner's done.json says that job's key, then its
images serving as the mod's, under the mod's own. No game data.

    python -I tests/test_texture_packs_host.py [--cc gcc]
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_texture_index as ti  # noqa: E402 (its synthetic BNTX files)

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import texture_index  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]
MINIZ_FLAGS = ["-DMINIZ_NO_ARCHIVE_WRITING_APIS=", "-DMINIZ_NO_ZLIB_APIS", "-DMINIZ_NO_STDIO", "-DMINIZ_NO_TIME"]   # (nx2/build.py's)

MAIN = r"""
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gpu/vk/vk_api.h"
#include "texture_packs.h"
#include "modapi/modrt.h"

void hos_log(const char *fmt, ...) { va_list a; va_start(a, fmt); printf("log: "); vprintf(fmt, a); printf("\n"); va_end(a); }
void hos_log_at(int level, const char *fmt, ...) {
    va_list a; va_start(a, fmt); printf("log%d: ", level); vprintf(fmt, a); printf("\n"); va_end(a);
}
uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit) {   /* (the tests' files are not compressed) */
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = size >= 0 && (size_t)size <= limit ? malloc((size_t)size + 1) : NULL;
    if (b && fread(b, 1, (size_t)size, f) != (size_t)size) free(b), b = NULL;
    fclose(f);
    if (b) *n = (size_t)size;
    printf("read: %s\n", path);
    return b;
}
uint8_t *hos_zs_read_prefix(const char *path, size_t want, size_t *n, uint64_t *total) {   /* (the index's reads) */
    size_t all = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    all = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    const size_t k = all < want ? all : want;
    uint8_t *b = malloc(k + 1);
    if (fread(b, 1, k, f) != k) return NULL;
    fclose(f);
    *n = k, *total = all;
    printf("prefix: %s %zu\n", path, want);
    return b;
}
int hos_romfs_resolve(const char *rel, char *out, size_t cap) { (void)rel, (void)out, (void)cap; return 0; }
const char *hos_romfs_dir;
/* the loader: argv's mods, "<id>=<folder>" for a pack (gfx.textures listed), "<id>" for one without */
static char **mod_args;
static int nmod_args;
int modrt_content_root(const char *id, const char *permission, char *out, size_t cap) {
    if (strcmp(permission, "gfx.textures")) return 0;
    for (int i = 0; i < nmod_args; i++) {
        const char *eq = strchr(mod_args[i], '=');
        if (eq && (size_t)(eq - mod_args[i]) == strlen(id) && !strncmp(mod_args[i], id, strlen(id)))
            return snprintf(out, cap, "%s", eq + 1) < (int)cap;
    }
    return 0;
}
/* recipes.c: a mod whose id starts "up/" has an upscale recipe (4x, its key abc) naming what has "Grass" in its name, and
   UI/Other.bntx.zs's textures */
static const char *const up_patterns[] = {"*Grass*", "UI/Other/*"};
int modrt_upscale_recipe(const char *id, ModRtUpscale *out) {
    if (strncmp(id, "up/", 3)) return 0;
    *out = (ModRtUpscale){"https://models.example.org/4x.onnx", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
                          "onnx", 4, 256, 16, "separate", 2, up_patterns, 0xabc};
    return 1;
}
int modrt_upscale_match(const ModRtUpscale *u, const char *file, const char *name) {
    (void)u;
    return strstr(name, "Grass") != NULL || !strncmp(file, "UI/Other.", 9);
}
/* rx_backend.c: the renderer's decoder (tests/test_texture_decode.py checks the real one). This one says what it is given and
   makes each pixel's bytes the data's, repeated; STUB_UNTAKEN=<format hex>: a format it does not take; STUB_NO_DECODER: none */
static int stub_decode(uint32_t fmt, uint32_t w, uint32_t h, uint32_t gobs, const void *data, uint64_t size, uint8_t *rgba) {
    const char *untaken = getenv("STUB_UNTAKEN");
    if (untaken && strtoul(untaken, NULL, 16) == fmt) return 0;
    printf("decode: %x %ux%u %u %llu\n", fmt, w, h, gobs, (unsigned long long)size);
    for (uint64_t i = 0; i < (uint64_t)w * h * 4; i++) rgba[i] = ((const uint8_t *)data)[i % size];
    return 1;
}
mkwvk_texture_decode_fn rx_texture_decoder(int *later) {
    *later = 0;
    return getenv("STUB_NO_DECODER") ? NULL : stub_decode;
}
int main(int argc, char **argv) {   /* <game dir/> <cache dir/> <romfs> <mod>... */
    if (argc < 4) return 2;
    hos_romfs_dir = argv[3];
    mod_args = argv + 4, nmod_args = argc - 4;
    const char *ids[16];
    char idbuf[16][64];
    for (int i = 0; i < nmod_args && i < 16; i++) {
        snprintf(idbuf[i], sizeof idbuf[i], "%.*s", (int)strcspn(mod_args[i], "="), mod_args[i]);
        ids[i] = idbuf[i];
    }
    hos_texture_packs_start(argv[1], argv[2], ids, nmod_args);
    if (!hos_texture_packs_upscale_wait(60000)) return 4;   /* (an upscale job's pictures and job.json) */
    MkwVkTextureReplacement r;
    for (int i = 0; hos_texture_replacement(i, &r); i++) {
        uint32_t w = 0, h = 0;
        void *px = hos_texture_replacement_image(i, 0, &w, &h);
        unsigned sum = 0;
        for (uint32_t k = 0; px && k < w * h * 4; k++) sum = sum * 31 + ((uint8_t *)px)[k];
        printf("replacement: %016llx %016llx %llu %s %s %ux%u %08x\n", (unsigned long long)r.hash,
               (unsigned long long)r.signature, (unsigned long long)r.size, r.name, r.mod, px ? w : 0, px ? h : 0, sum);
        hos_texture_replacement_free(px);
    }
    MkwVkTextureReplacement none;
    if (hos_texture_replacement(-1, &none) || hos_texture_replacement(1 << 20, &none)) return 3;
    return 0;
}
"""


def png(w, h, rgba):
    rows = b"".join(b"\0" + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def ktx2(w, h, vk_format, pixels, supercompression=0):
    """A KTX 2.0 file of one level (host/ktx2_decode.h): the header, the index, the level index, then the pixels"""
    head = bytes([0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A])
    head += struct.pack("<9I", vk_format, 1, w, h, 0, 0, 1, 1, supercompression)
    head += struct.pack("<4I2Q", 0, 0, 0, 0, 0, 0)
    at = len(head) + 24
    return head + struct.pack("<3Q", at, len(pixels), len(pixels)) + pixels


def png_pixels(data):
    """An 8-bit RGBA PNG's size and pixels (the upscale thread's pictures: miniz's tdefl writes filter 0 rows), checking its
    chunks' CRCs"""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        fail("a picture is not a PNG")
    at, idat, head = 8, b"", None
    while at < len(data):
        n, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + n]
        if struct.unpack(">I", data[at + 8 + n:at + 12 + n])[0] != zlib.crc32(kind + body):
            fail("a picture's %s chunk has a wrong CRC" % kind.decode())
        if kind == b"IHDR":
            head = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat += body
        at += 12 + n
    w, h, depth, colour = head[:4]
    if (depth, colour) != (8, 6):
        fail("a picture is not 8-bit RGBA: %r" % (head,))
    raw = zlib.decompress(idat)
    rows = [raw[y * (w * 4 + 1):(y + 1) * (w * 4 + 1)] for y in range(h)]
    if any(r[0] != 0 for r in rows):
        fail("a picture's rows are filtered (this test reads filter 0 only)")
    return w, h, b"".join(r[1:] for r in rows)


def put(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def fail(what, out=""):
    raise SystemExit("FAIL: %s\n%s" % (what, out))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="texture-packs-") as tmp:
        tmp = Path(tmp)
        (tmp / "main.c").write_text(MAIN, encoding="utf-8")
        exe = tmp / "packs"
        subprocess.run([a.cc, "-std=gnu11", "-O1", "-Wall", "-I", str(ROOT / "host" / "posix"), "-I", str(ROOT / "host"),
                        "-I", str(ROOT / "third_party" / "miniz"), *MINIZ_FLAGS, str(tmp / "main.c"),
                        str(ROOT / "host" / "texture_packs.c"), str(ROOT / "host" / "png_decode.c"),
                        str(ROOT / "host" / "ktx2_decode.c"),
                        str(ROOT / "third_party" / "miniz" / "miniz.c"), str(ROOT / "host" / "posix" / "win32_posix.c"),
                        "-o", str(exe), "-lpthread", "-ldl"], check=True)
        rom, game, cache = tmp / "romfs", tmp / "game", tmp / "game" / "modcache"
        game.mkdir()
        ti.romfs(rom, ti.GAME)
        red = png(2, 2, bytes([255, 0, 0, 255]) * 4)
        blue = png(4, 1, bytes([0, 0, 255, 128]) * 4)
        hd = tmp / "mods" / "hd"
        put(hd / "textures" / "Grass_A_Alb.png", red)                        # (short form)
        put(hd / "textures" / "UI" / "Other" / "Shared_Name.png", red)       # (long form)
        put(hd / "textures" / "Shared_Name.png", red)                        # (two files have it: refused)
        put(hd / "textures" / "Nothing_Like_It.png", red)                    # (no such texture: refused)
        put(hd / "textures" / "UI" / "Layout" / "Common" / "Arr.png", red)   # (an array: refused)
        put(hd / "textures" / "Rock_B_Nrm.png", red)                         # (the next pack wins it)
        put(hd / "textures" / "readme.txt", b"not an image")
        later = tmp / "mods" / "later"
        put(later / "textures" / "Tex" / "Rock_B_Nrm" / "Rock_B_Nrm.png", blue)
        # (KTX2: B8G8R8A8 1x2 wins hd's PNG; a BC7 file and a supercompressed one are refused, saying why)
        put(later / "textures" / "Grass_A_Alb.ktx2", ktx2(1, 2, 44, bytes([10, 20, 30, 40, 50, 60, 70, 80])))
        put(tmp / "mods" / "bad" / "textures" / "Grass_A_Alb.ktx2", ktx2(4, 4, 145, bytes(16)))
        put(later / "textures" / "UI" / "Layout" / "Common" / "Btn_A.png", b"\x89PNG\r\n\x1a\nbroken")
        put(tmp / "mods" / "nofolder" / "mod.json", b"{}")

        def start(*mods, env=None):
            r = subprocess.run([str(exe), str(game) + "/", str(cache) + "/", str(rom), *mods], capture_output=True, text=True,
                               timeout=90, env=dict(os.environ, **(env or {})))
            if r.returncode:
                fail("the host stopped with %d" % r.returncode, r.stdout + r.stderr)
            return r.stdout

        out = start("a/hd=%s" % hd, "b/nopermission", "c/later=%s" % later, "d/nofolder=%s" % (tmp / "mods" / "nofolder"))
        # ---- the index: made at this first start, from each file's first 16 KB, as nx2/texture_index.py makes it ----
        if "making the texture index from your game, once" not in out or \
                "the texture index made from your game: 7 textures in 5 files" not in out:
            fail("the first start with a pack makes the index", out)
        if [l for l in out.splitlines() if l.startswith("prefix: ") and not l.endswith(" 16384")]:
            fail("the index reads each file's header only", out)
        other = tmp / "python-game"
        texture_index.build(str(rom), str(other), read=lambda p, want: (ti.plain_read(p)[:want], len(ti.plain_read(p))))
        ours = (cache / "texture_index.txt").read_text(encoding="utf-8").splitlines()
        theirs = (other / "modcache" / "texture_index.txt").read_text(encoding="utf-8").splitlines()
        if ours[:1] + ours[2:] != theirs[:1] + theirs[2:]:
            fail("the host's index and nx2/texture_index.py's differ:\n%s\n--\n%s" % ("\n".join(ours), "\n".join(theirs)))
        got, sums = {}, {}
        for line in out.splitlines():
            if line.startswith("replacement: "):
                h, s, size, name, mod, dims, sums[name] = line.split()[1:]
                got[name] = (int(h, 16), int(s, 16), int(size), mod, dims)
        want = {"Tex/Grass_A_Alb.bntx.zs:Grass_A_Alb": ("c/later", "1x2"), "UI/Other.bntx.zs:Shared_Name": ("a/hd", "2x2"),
                "Tex/Rock_B_Nrm.bntx.zs:Rock_B_Nrm": ("c/later", "4x1"), "UI/Layout/Common.bntx.zs:Btn_A": ("c/later", "0x0")}
        if {k: (v[3], v[4]) for k, v in got.items()} != want:
            fail("the replacements: %r" % got, out)
        acc = 0
        for b in (30, 20, 10, 40, 70, 60, 50, 80):   # (the KTX2's B8G8R8A8 pixels as RGBA)
            acc = (acc * 31 + b) & 0xFFFFFFFF
        if sums["Tex/Grass_A_Alb.bntx.zs:Grass_A_Alb"] != "%08x" % acc:
            fail("a KTX2 image's B8G8R8A8 pixels are not handed over as RGBA", out)
        for label, (h, s, size, _, _) in got.items():
            rel, name = label.split(":")
            d = [t for t in ti.GAME[rel] if t[0] == name][0][1]
            if (h, s, size) != (texture_index.full_hash(d), texture_index.signature(len(d), d), len(d)):
                fail("%s: the numbers given are not its data's" % label, out)
        for why in ("textures/Shared_Name.png is not used: 2 of the game's files have a texture named Shared_Name",
                    "textures/Nothing_Like_It.png is not used: the game has no such texture",
                    "textures/UI/Layout/Common/Arr.png is not used: Arr is an array",
                    "c/later's Tex/Rock_B_Nrm.bntx.zs:Rock_B_Nrm takes the place of a/hd's",
                    "c/later's Tex/Grass_A_Alb.bntx.zs:Grass_A_Alb takes the place of a/hd's",
                    "d/nofolder asks for gfx.textures but has no textures folder",
                    "texture packs: c/later: ",
                    "4 textures replaced (0 known from the last start)"):
            if why not in out:
                fail("the log does not say: " + why, out)
        if "broken" not in out and "Btn_A.png" not in out:
            fail("a broken PNG is said", out)
        if "readme" in out:
            fail("a file that is not a PNG is no image of the pack", out)
        if not (cache / "texture_hashes.txt").exists():
            fail("the numbers are kept for the next start")
        out2 = start("a/hd=%s" % hd, "c/later=%s" % later)
        if "4 textures replaced (4 known from the last start)" not in out2 or "read: " in out2 or "prefix: " in out2:
            fail("a second start takes them from modcache/texture_hashes.txt, reading no game file", out2)
        os.utime(rom / "Tex" / "Grass_A_Alb.bntx.zs", ns=(5, 5 * 10 ** 9))
        out3 = start("a/hd=%s" % hd, "c/later=%s" % later)
        if "(3 known from the last start)" not in out3 or out3.count("read: ") != 1:
            fail("a changed file is read again, and only it", out3)
        if "making the texture index" in out3:
            fail("a file's own time changing does not make the index again (its folder's did not)", out3)
        os.utime(rom / "Tex", (4000000, 4000000))
        out6 = start("a/hd=%s" % hd)
        if "the game's files changed: making the texture index" not in out6:
            fail("a RomFS folder's time changed: the index is made again", out6)
        # ---- KTX2 formats not taken: refused at the decode, saying why, the game's own texture drawn ----
        out5 = start("e/bad=%s" % (tmp / "mods" / "bad"))
        if "a KTX2 format that is not taken (BC, ASTC, 16-bit or float)" not in out5:
            fail("a BC7 KTX2 image is refused with its reason", out5)
        # ---- an upscale recipe: its job first, then (the runner done) its images as the mod's, under the mod's own ----
        upmod = tmp / "mods" / "up"
        put(upmod / "recipe.json", b"{}")
        job_dir = cache / "upscale" / "up__x" / "0000000000000abc"
        out7 = start("up/x=%s" % upmod)
        if "up/x's upscale is not made on this PC yet" not in out7 or "replacement: " in out7:
            fail("an upscale not made yet: said, and nothing replaced", out7)
        job = json.loads((job_dir / "job.json").read_text(encoding="utf-8"))
        names = sorted((t["file"], t["name"], t["out"]) for t in job["textures"])
        if names != [("Tex/Grass_A_Alb.bntx.zs", "Grass_A_Alb", "textures/Tex/Grass_A_Alb/Grass_A_Alb.png"),
                     ("UI/Other.bntx.zs", "Shared_Name", "textures/UI/Other/Shared_Name.png")] or job["key"] != "0000000000000abc" \
                or job["scale"] != 4 or job["model"]["format"] != "onnx" or job["count"] != 2 or \
                job["pixels_out"] != 16 * job["pixels_in"]:
            fail("the job names the textures the patterns match, with the model, scale and sizes: %r" % job, out7)
        # ---- its textures' pictures: level 0 of each, from the file the game is served, decoded, in in/; job.json after ----
        ins = {t["name"]: t.get("in") for t in job["textures"]}
        if ins != {"Grass_A_Alb": "in/Tex/Grass_A_Alb/Grass_A_Alb.png", "Shared_Name": "in/UI/Other/Shared_Name.png"}:
            fail("each texture of the job names its picture, in/<file>/<name>.png: %r" % ins, out7)
        for t in job["textures"]:   # (as the launcher's UpscaleJobs.Parse takes them: a .png inside the folder, not under textures/)
            if t["in"].startswith("textures/") or not t["in"].endswith(".png") or ".." in t["in"].split("/") or \
                    t["in"].startswith("/") or "\\" in t["in"] or ":" in t["in"]:
                fail("a picture's path the launcher refuses: %s" % t["in"])
        rom_textures = {name: d for rel in ti.GAME for name, d, *_ in ti.GAME[rel] if rel in ("Tex/Grass_A_Alb.bntx.zs", "UI/Other.bntx.zs")}
        for t in job["textures"]:
            w, h, px = png_pixels((job_dir / t["in"]).read_bytes())
            d = rom_textures[t["name"]]
            if (w, h) != (t["width"], t["height"]) or px != (d * (w * h * 4 // len(d) + 1))[:w * h * 4]:
                fail("%s: its picture is not its texture's level 0 as the decoder made it" % t["name"], out7)
        if "decode: 2d06 64x64 0 4096" not in out7 or "decode: b01 32x16 0 2048" not in out7:
            fail("the decoder is given each texture's format, size, blocks and data", out7)
        if "up/x's upscale: its job is written for the launcher's runner" not in out7 or "2 pictures made" not in out7:
            fail("the job's pictures are said", out7)
        if not (job_dir / "in" / "sources.txt").exists() or list(job_dir.rglob("*.new")):
            fail("in/sources.txt is written, and no file is left half made")
        # (a second start before the runner's: the pictures kept, no game file read, job.json written again the same)
        out9 = start("up/x=%s" % upmod)
        if "0 pictures made" not in out9 or "2 kept from an earlier start" not in out9 or "read: " in out9 or "decode: " in out9:
            fail("the pictures of an earlier start are kept, nothing read again", out9)
        if json.loads((job_dir / "job.json").read_text(encoding="utf-8")) != job:
            fail("the job is the same at the next start")
        # (a texture's file changed: its picture made again, the other kept)
        os.utime(rom / "UI" / "Other.bntx.zs", ns=(7, 7 * 10 ** 9))
        out10 = start("up/x=%s" % upmod)
        if "1 pictures made" not in out10 or "1 kept from an earlier start" not in out10 or "decode: b01 32x16" not in out10 or \
                "decode: 2d06" in out10:
            fail("a changed file's picture is made again, and only it", out10)
        # (a picture gone: made again)
        (job_dir / "in" / "Tex" / "Grass_A_Alb" / "Grass_A_Alb.png").unlink()
        if "decode: 2d06 64x64" not in start("up/x=%s" % upmod):
            fail("a picture taken away is made again")
        # (a format the decoder does not take: that texture left out of the job, which is written with the other)
        (job_dir / "in" / "sources.txt").unlink()
        out11 = start("up/x=%s" % upmod, env={"STUB_UNTAKEN": "b01"})
        job11 = json.loads((job_dir / "job.json").read_text(encoding="utf-8"))
        if [t["name"] for t in job11["textures"]] != ["Grass_A_Alb"] or job11["count"] != 1 or \
                job11["pixels_in"] != 64 * 64 or "1 textures are left out: a format the decoder does not take" not in out11:
            fail("a texture the decoder does not take is left out of the job, said", out11)
        out11b = start("up/x=%s" % upmod)   # (and not read again from the same file: in/sources.txt says so)
        if "decode: " in out11b or "read: " in out11b or "1 textures are left out: a format the decoder does not take" not in out11b:
            fail("a texture the decoder did not take from the same file is not read again", out11b)
        # (no decoder: no job written at all, said; the next start makes it)
        (job_dir / "job.json").unlink()
        (job_dir / "in" / "sources.txt").unlink()
        out12 = start("up/x=%s" % upmod, env={"STUB_NO_DECODER": "1"})
        if (job_dir / "job.json").exists() or "the renderer's texture decoder is not there" not in out12:
            fail("with no decoder no job is written, and that is said", out12)
        start("up/x=%s" % upmod)
        if json.loads((job_dir / "job.json").read_text(encoding="utf-8")) != job:
            fail("the next start writes the job whole")
        put(job_dir / "textures" / "Tex" / "Grass_A_Alb" / "Grass_A_Alb.png", red)
        put(job_dir / "done.json", b'{"key": "0000000000000ff0"}')   # (another job's: not this one)
        if "replacement: " in start("up/x=%s" % upmod):
            fail("an upscale whose done.json is another job's is not used")
        (job_dir / "in" / "sources.txt").unlink()   # (a done job: its pictures are not made again)
        put(job_dir / "done.json", b'{"key": "0000000000000abc"}')
        put(upmod / "textures" / "UI" / "Other" / "Shared_Name.png", blue)   # (the mod's own: not the runner's)
        put(job_dir / "textures" / "UI" / "Other" / "Shared_Name.png", red)
        out8 = start("up/x=%s" % upmod)
        got8 = {l.split()[4]: l.split()[6] for l in out8.splitlines() if l.startswith("replacement: ")}
        if got8 != {"Tex/Grass_A_Alb.bntx.zs:Grass_A_Alb": "2x2", "UI/Other.bntx.zs:Shared_Name": "4x1"} or \
                "up/x's upscale (job 0000000000000abc): 2 images" not in out8:
            fail("the runner's images serve the mod, its own textures over them: %r" % got8, out8)
        if "decode: " in out8 or (job_dir / "in" / "sources.txt").exists():
            fail("a done job's pictures are not made again", out8)
        # ---- no pack: nothing read, not even the index ----
        (cache / "texture_index.txt").unlink()
        out4 = start("b/nopermission")
        if out4.strip():
            fail("with no pack nothing is done or said", out4)
        if (cache / "texture_index.txt").exists():
            fail("with no pack no index is made")
    print("texture packs (host): ok")


if __name__ == "__main__":
    main()
