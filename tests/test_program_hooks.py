"""The mods' program hooks (gfx.programs; MkwVkHost version 72): the renderer's matching and patch logic
(gpu/vk/program_hooks.h) run game-free by tests/program_hooks_test.cpp, and the ABI wired in order: game/game.h's list, the
two MkwVkHost members last (after version 66's), host/rx_backend.c's table filling them, and the draw path asking the table.

    python -I -B tests/test_program_hooks.py
"""
from pathlib import Path
import argparse
import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from vk_host_members import api_version, host_members, host_table, in_order  # noqa: E402

VK = ROOT / "gpu" / "vk"
RUN_ALL_ARGS = ["--cxx", "{cxx}"]
CXX = os.environ.get("CXX", "g++")


def read(p):
    return Path(p).read_text(encoding="utf-8")


class ProgramHooks(unittest.TestCase):
    def test_matching_and_patch(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "program_hooks_test"
            subprocess.run([CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "program_hooks_test.cpp"),
                            "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_abi_in_order(self):
        api = read(VK / "vk_api.h")
        self.assertGreaterEqual(api_version(api), 72)
        members = host_members(api)
        self.assertTrue(in_order(members, ["clipboard_put", "game_program_hooks", "game_programs_seen"]))
        self.assertTrue(in_order(host_table(read(ROOT / "host" / "rx_backend.c")),
                                 ["host_clipboard_put", "game_program_hooks", "game_programs_seen"]))
        game = read(ROOT / "game" / "game.h")
        for name in ("GAME_HOOK_WATCH = 1", "GAME_HOOK_PIPELINE = 2", "GAME_HOOK_FRAGMENT = 3", "GAME_HOOK_CONSTANT = 4",
                     "GAME_PASS_AFTER_DRAW = 4", "const GameProgramHookList *game_program_hooks(void);"):
            self.assertIn(name, game)
        # (GamePass.program last: the passes' layout grows at its end)
        gp = re.search(r"typedef struct \{(.*?)\} GamePass;", game, re.S).group(1)
        self.assertGreater(gp.index("uint64_t program;"), gp.index("const GameOutStep *out;"))

    def test_draw_path_asks_the_table(self):
        draw = read(VK / "vk_draw.cpp")
        self.assertIn("hooks->patch(ub_prog_key, index, cur->mapped + at, n,", draw)
        self.assertIn("hooks->bias(p.key,", draw)
        self.assertEqual(draw.count("program_hooks_drawn("), 2, "a draw's and a dispatch's")
        self.assertIn("fx_run_after(cmd, key, tex)", draw)
        self.assertIn("program_hooks_poll();", read(VK / "vk_replay.cpp"))
        self.assertIn("case GAME_PASS_AFTER_DRAW: return MKWVK_FX_AFTER_DRAW;", read(VK / "fx_list.h"))

    def test_renderer_knows_no_program(self):
        # (game-free: no program key written into the hooks' own code)
        for f in ("program_hooks.h", "vk_program_hooks.cpp", "vk_program_hooks.h"):
            self.assertIsNone(re.search(r"0x[0-9a-fA-F]{16}", read(VK / f)), f)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default=CXX)
    args, rest = parser.parse_known_args()
    CXX = args.cxx
    unittest.main(argv=[__file__, *rest])
