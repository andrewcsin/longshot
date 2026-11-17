"""The ocarina's note icons follow the Ocarina controls row: host/prompts.c texture_runs, compiled, reads a textures.bin written
by nx2/prompt_assets.py write_textures and picks the Switch 2 notes (TEX_SWITCH_NOTE) on Switch 2 and the N64 / GameCube ones
(TEX_N64_NOTE: the low D as the A button's icon, the other four arrows) on N64 / GameCube; other textures either way. The arrows
are drawn pointing their way. current_binds tells the row's change apart, so the icons change while the game runs."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
sys.path.insert(0, str(ROOT / "tests"))
import prompt_assets   # noqa: E402
from srccut import block   # noqa: E402


def need(ok, why):
    if not ok:
        print("FAIL: " + why)
        sys.exit(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    src = (ROOT / "host/prompts.c").read_text(encoding="utf-8")
    need("bind[BIND_OCARINA] = rx_option(HOS_OPT_OCARINA_STICK, 0) != 0;" in block(src, "static void current_binds("),
         "current_binds does not follow the Ocarina controls row")
    need("textures_differ(part_bind[PART_TEXTURES], bind)" in src, "the textures are not redone when the row changes")
    sw_a, sw_l, east, south = 0, 6, 1, 0
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        entries = [(sw_l, south, prompt_assets.TEX_SWITCH_NOTE, [(100, b"S")]),   # (L's note on the pad's south)
                   (0xFF, 0, 0, [(200, b"P")]),                                     # (another texture, always)
                   (sw_a, east, prompt_assets.TEX_N64_NOTE, [(300, b"E")]),         # (the low D: A on east)
                   (sw_a, south, prompt_assets.TEX_N64_NOTE, [(301, b"W")]),        # (the low D: A on south)
                   (0xFF, 0, prompt_assets.TEX_N64_NOTE, [(400, b"R")])]            # (an arrow)
        prompt_assets.write_textures(tmp / "textures.bin", entries)
        blob = (tmp / "textures.bin").read_bytes()
        c = "\n".join([
            "#include <stdint.h>", "#include <stdio.h>", "#include <stdlib.h>", "#include <string.h>",
            "enum { HOS_SW_N = 16 };",
            "typedef struct { uint32_t off, len, idx; const uint8_t *data; } Run;",
            "static uint32_t rd32le(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }",
            block(src, "static void add_run("),
            block(src, "static Run *texture_runs("),
            "static const uint8_t blob[] = {" + ",".join(str(b) for b in blob) + "};",
            "static void show(int n64) {",
            "    int bind[HOS_SW_N]; for (int i = 0; i < HOS_SW_N; i++) bind[i] = -1;",
            "    bind[0] = 1; bind[6] = 0;   /* (A on east, L on south) */",
            "    size_t n; Run *r = texture_runs(blob, (long)sizeof blob, bind, n64, &n);",
            "    for (size_t i = 0; i < n; i++) printf(\"%u \", r[i].off);",
            "    printf(\"\\n\"); free(r);",
            "}",
            "int main(void) { show(0); show(1); return 0; }"])
        (tmp / "runs.c").write_text(c, encoding="utf-8")
        exe = tmp / "runs.exe"
        r = subprocess.run([args.cc, "-std=c11", "-Wall", "-Werror", str(tmp / "runs.c"), "-o", str(exe)],
                           capture_output=True, text=True)
        need(r.returncode == 0, "texture_runs does not compile:\n" + r.stdout + r.stderr)
        out = subprocess.run([str(exe)], capture_output=True, text=True).stdout.split("\n")
        need(out[0].split() == ["100", "200"], "Switch 2 picks %s, not the Switch note and the other texture" % out[0])
        need(out[1].split() == ["200", "300", "400"], "N64 / GameCube picks %s, not the other texture, the A button's low D "
             "and the arrow" % out[1])
    # the arrows point their way: the cut-out is narrow at its tip's end and wide at the other
    for way in ("up", "down", "left", "right"):
        shape, holes = prompt_assets.arrow_note(64, way)
        need(shape.getbbox() is not None and holes.getbbox() is not None, "the %s arrow is empty" % way)
        im = holes if way in ("up", "down") else holes.transpose(0).rotate(90, expand=True)   # (rows along the arrow)
        x0, y0, x1, y1 = im.getbbox()
        px = im.load()
        def width(y):
            return sum(1 for x in range(im.width) if px[x, y] > 127)
        first, last = width(y0 + (y1 - y0) // 6), width(y1 - 1 - (y1 - y0) // 6)
        if way in ("up", "down"):
            need((first < last) == (way == "up"), "the %s arrow points elsewhere (widths %d, %d)" % (way, first, last))
        else:
            need(first != last, "the %s arrow has no tip (widths %d, %d)" % (way, first, last))
    left, right = (prompt_assets.arrow_note(64, w)[1] for w in ("left", "right"))
    need(left.transpose(0).tobytes() == right.tobytes(), "left is not right mirrored")
    need(sorted(prompt_assets.N64_ARROWS.values()) == ["down", "left", "right", "up"], "the arrows are not the four ways")
    print("PASS: Switch 2 shows the Switch notes, N64 / GameCube the A button's low D and four arrows pointing their way; "
          "the row's change redoes the textures")


if __name__ == "__main__":
    main()
