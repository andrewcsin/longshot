"""scripts/d3d12_bench.py, game-free: the record of a D3D12-against-Vulkan comparison and the checks around it.

- the GPU's 3D engine in use, read from Windows' GPU Engine counters' lines: summed per process over its engines,
  averaged over the samples; a process over the limit named, this run's own left out;
- the pinned options file: a player's file with the rows the Direct3D 12 back end does not apply (NEUTRAL) set to the
  value it draws as, and which of them the file had at another value;
- the equivalence check over the runs' menu rows: equal on both sides and at that value, an Upscaler of the Vulkan back end
  alone refused, a row no run reported named;
- NEUTRAL's citations: each key is a saved menu row (tests/test_menu_ini_keys.py's FROZEN), and the source lines it cites
  still say what the bench relies on (the D3D12 samplers built with min_aniso 0, the Vulkan back end's 16x default, ...);
- the record of a made-up dev.py ab folder (plan.json, results.json, each run's frames.csv and log): each run's numbers and
  back end, the frame trace's CPU columns over the measured window only, VRAM from the log, each back end's median and
  spread, the Markdown table; and never written over: a second record of the series is refused.

    python -I -B tests/test_d3d12_bench.py
"""
import importlib.util
import json
import sys
import os
import re
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("d3d12_bench", ROOT / "scripts" / "d3d12_bench.py")
bench = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bench)
sys.path.insert(0, str(ROOT / "scripts"))
from devtools import ab  # noqa: E402

# (the menu rows' texts as the control bridge reports them, at the neutral values; the rows one back end alone shows are
# left out of both sides' report by dev.py ab's --allow, as a real comparison has them)
NEUTRAL_TEXTS = {k: v[1] for k, v in bench.NEUTRAL.items() if k not in bench.ONE_SIDED}
PINNED = {k: str(v[0]) for k, v in bench.NEUTRAL.items()}


def runs_with(**over):
    """Two runs a side, every NEUTRAL row at its neutral text, then over's rows (side B's only when given as (a, b))"""
    out = []
    for side in ("A", "B"):
        for k in (1, 2):
            opts = dict(NEUTRAL_TEXTS, dlss="Intel XeSS")
            for key, v in over.items():
                opts[key] = v[0 if side == "A" else 1] if isinstance(v, tuple) else v
            out.append({"side": side, "k": k, "options": opts})
    return out


class Gpu(unittest.TestCase):
    def test_counters(self):
        text = ("#sample\n"
                "pid_100_luid_0x0_0x1_phys_0_eng_0_engtype_3D\t40,0\n"
                "pid_100_luid_0x0_0x1_phys_0_eng_5_engtype_3D\t20.0\n"
                "pid_200_luid_0x0_0x1_phys_0_eng_0_engtype_3D\t1.0\n"
                "pid_300_luid_0x0_0x1_phys_0_eng_1_engtype_Copy\t90\n"
                "#sample\n"
                "pid_100_luid_0x0_0x1_phys_0_eng_0_engtype_3D\t30\n")
        usage = bench.parse_gpu_counters(text)
        self.assertEqual(usage[100], 45.0)   # (60 and 30: the engines summed, the samples averaged)
        self.assertEqual(usage[200], 0.5)    # (absent from a sample: 0 there)
        self.assertNotIn(300, usage)         # (not the 3D engine)
        bad = bench.busy_offenders(usage, 10, {100: "SomeGame.exe"})
        self.assertEqual(bad, [(100, "SomeGame.exe", 45.0)])
        self.assertEqual(bench.busy_offenders(usage, 10, {}, own={100}), [])
        self.assertEqual(bench.parse_gpu_counters(""), {})


class Options(unittest.TestCase):
    def test_pinned(self):
        with tempfile.TemporaryDirectory() as tmp:
            src, out = os.path.join(tmp, "player.ini"), os.path.join(tmp, "pinned.ini")
            Path(src).write_text("resolution=3\nanisotropic_filtering=4\nhdr=0\nvsync=1\n", encoding="utf-8")
            self.assertEqual(bench.pinned_options(src, out), ["anisotropic_filtering"])
            lines = Path(out).read_text(encoding="utf-8").splitlines()
            self.assertIn("resolution=3", lines)
            self.assertIn("vsync=1", lines)
            for key, (value, _, _) in bench.NEUTRAL.items():
                self.assertEqual([l for l in lines if l.split("=")[0] == key], ["%s=%d" % (key, value)])
            self.assertEqual(bench.pinned_options(None, out), [])
            self.assertEqual(len(Path(out).read_text(encoding="utf-8").splitlines()), len(bench.NEUTRAL))

    def test_texts(self):
        """NEUTRAL's texts are the rows' texts at those values (the bridge's: the row's text function)"""
        self.assertEqual(bench.NEUTRAL["sharpness"][1], "0%")   # (menu_text::percent: gpu/vk/menu/upscaler.cpp)
        detail = (ROOT / "gpu" / "vk" / "menu" / "detail.cpp").read_text(encoding="utf-8")
        self.assertIn('{"Game\'s", "2x", "4x", "8x", "16x"}', detail)
        self.assertIn('{"Game\'s", "2x", "3x", "4x"}', detail)

    def test_equivalence(self):
        ok = bench.equivalence(runs_with(), PINNED)
        self.assertTrue(ok["ok"], ok["problems"])
        self.assertTrue(all(r["equal"] and r["neutral"] for r in ok["rows"].values()))
        self.assertEqual(ok["rows"]["sharpness"]["values"], {"pinned": ["0"]})   # (hidden on D3D12: from the pinned file)
        unpinned = bench.equivalence(runs_with(), dict(PINNED, sharpness="40"))
        self.assertTrue(any(p.startswith("sharpness: the pinned options file has '40'") for p in unpinned["problems"]))
        failed = runs_with()
        failed.append({"side": "B", "k": 3, "options": {}, "error": "the game exited 1"})   # (a failed run reports no rows)
        self.assertTrue(bench.equivalence(failed, PINNED)["ok"])
        same_16x = bench.equivalence(runs_with(anisotropic_filtering="16x"), PINNED)
        self.assertFalse(same_16x["ok"])
        self.assertIn("does work the Direct3D 12 side does not", same_16x["problems"][0])
        differ = bench.equivalence(runs_with(grass_distance=("Game's", "2x")), PINNED)
        self.assertTrue(any("differs between the runs" in p for p in differ["problems"]))
        self.assertFalse(differ["rows"]["grass_distance"]["equal"])
        dlss = bench.equivalence(runs_with(dlss="NVIDIA DLSS"), PINNED)
        self.assertTrue(any("Vulkan back end alone" in p for p in dlss["problems"]))
        missing = runs_with()
        del missing[0]["options"]["hdr"]
        self.assertTrue(any(p.startswith("hdr: not among") for p in bench.equivalence(missing, PINNED)["problems"]))

    def test_output_resolution(self):
        """The window is left out of dev.py ab's check (each back end reports its own swapchain: Vulkan's the window's,
        D3D12's the picture's); the output resolution the game draws at, from each run's log, must be one on both sides"""
        same = [dict(r, output="2560x1440") for r in runs_with()]
        self.assertTrue(bench.equivalence(same, PINNED)["ok"])
        differ = [dict(r, output="2560x1440" if r["side"] == "A" else "1920x1080") for r in runs_with()]
        self.assertTrue(any(p.startswith("output resolution differs") for p in bench.equivalence(differ, PINNED)["problems"]))
        unknown = [dict(r, output=None if r["k"] == 1 else "2560x1440") for r in runs_with()]
        self.assertTrue(any("no output resolution" in p for p in bench.equivalence(unknown, PINNED)["problems"]))
        with tempfile.TemporaryDirectory() as tmp:
            log = os.path.join(tmp, "log.txt")
            Path(log).write_text("x\n[hos host] oe: output resolution 2560x1440 (none chosen: the game's)\n", encoding="utf-8")
            self.assertEqual(bench.output_from_log(log), "2560x1440")
            self.assertIsNone(bench.output_from_log(os.path.join(tmp, "none.txt")))

    def test_ab_command(self):
        """What dev.py ab is given: the renderer, the window and the rows that are not comparable left out of its check"""
        cmd = bench.ab_command("RT", "PINNED", 0)
        allowed = {cmd[i + 1] for i, x in enumerate(cmd) if x == "--allow"}
        self.assertEqual(allowed, {"renderer", "window"} | set(bench.ONE_SIDED) | set(bench.AREA_ROWS))
        self.assertNotIn("--set", cmd)
        self.assertIn("RX_D3D12_GPU_TIMES=4", bench.ab_command("RT", "PINNED", 4))
        # (the per-area simulated-turf rows: "Load an area" on Vulkan until an area with turf is loaded)
        settings = (ROOT / "gpu" / "vk" / "menu" / "sim_turf_settings.h").read_text(encoding="utf-8")
        self.assertIn('if (!multiplier && !ready) return "Load an area";', settings)
        turf = (ROOT / "gpu" / "vk" / "menu" / "sim_turf.cpp").read_text(encoding="utf-8")
        for key in bench.AREA_ROWS:
            self.assertIn('.key = "%s"' % key, turf)


class Citations(unittest.TestCase):
    def test_keys_are_saved_rows(self):
        frozen = (ROOT / "tests" / "test_menu_ini_keys.py").read_text(encoding="utf-8")
        for key in list(bench.NEUTRAL) + [bench.UPSCALER_KEY]:
            self.assertIn('"%s"' % key, frozen, key)

    def test_sources_say_so(self):
        """Each NEUTRAL row's citation: the line it names still holds what the bench relies on"""
        expect = {
            "gpu/d3d12/d3d_draw.cpp:2859": r"sampler_desc\(\w+, \w+, 0, ",
            "gpu/vk/vk_menu.h:79": r"int anisotropy = 4;",
            "gpu/vk/vk_draw.cpp:4371": r"Grass distance",
            "gpu/vk/vk_framegen.cpp:699": r"opts\.crt_filter",
            "gpu/d3d12/d3d_menu.cpp:277": r"window_filters_shown\(\) \{ return false; \}",
            "gpu/d3d12/d3d_options.cpp:79": r"HOS_OPT_HDR_NATIVE: return 0;",
            "gpu/d3d12/d3d_menu.cpp:322": r"drawn on Vulkan only",
        }
        cited = {c for _, _, why in bench.NEUTRAL.values() for c in re.findall(r"gpu/[\w/]+\.\w+:\d+", why)}
        self.assertEqual(cited, set(expect))
        for where, pattern in expect.items():
            path, line = where.rsplit(":", 1)
            text = (ROOT / path).read_text(encoding="utf-8", errors="replace").splitlines()[int(line) - 1]
            self.assertRegex(text, pattern, where)
        d3d12 = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in (ROOT / "gpu" / "d3d12").glob("*.cpp"))
        self.assertNotIn("grass_distance", d3d12)   # (no reader there: the Grass distance row is the Vulkan back end's)
        self.assertNotIn("crt_filter", d3d12)


class Record(unittest.TestCase):
    def fake_ab(self, tmp):
        folder = os.path.join(tmp, "20261129-2300-RX_D3D12-1")
        start = 10_000_000_000
        runs = []
        for side, k, fps, renderer in (("A", 1, 60.0, "Arc B580 (Vulkan, native)"), ("B", 1, 40.0, "Arc B580 (Direct3D 12)"),
                                       ("A", 2, 62.0, "Arc B580 (Vulkan, native)"), ("B", 2, 41.0, "Arc B580 (Direct3D 12)"),
                                       ("A", 3, 61.0, "Arc B580 (Vulkan, native)"), ("B", 3, 39.0, "Arc B580 (Direct3D 12)")):
            d = os.path.join(folder, "%s%d" % (side, k))
            os.makedirs(d)
            rows = ["frame,ms,game_ms,render_ms,wait_gpu_ms,replay_ms,at_ns"]
            rows.append("1,99,99,99,99,99,%d" % (start - 1))           # (before the window: left out)
            for i in range(10):
                rows.append("%d,%.1f,%d,%d,%d,%d,%d" % (i + 2, 1000 / fps, 4 + i % 3, 6, 2, 9, start + (i + 1) * 10**8))
            rows.append("99,500,500,500,500,500,%d" % (start + 3 * 10**9))   # (after it)
            Path(d, "frames.csv").write_text("\n".join(rows) + "\n", encoding="utf-8")
            log = os.path.join(d, "log.txt")
            Path(log).write_text("oe: output resolution 2560x1440 (none chosen: the game's)\n" + (
                                 "x\nvk: VRAM: 5000 MB used of 11349 MB allowed (Direct3D 12: the process's, as DXGI says)\n"
                                 "vk: VRAM: 5321 MB used of 11349 MB allowed (Direct3D 12: the process's, as DXGI says)\n"
                                 if side == "B" else "vk: nothing about memory\n"), encoding="utf-8")
            runs.append({"side": side, "k": k, "folder": d, "seconds": 1, "warm": True, "cold": 0, "noisy": [],
                         "log": log, "window_ns": [start, start + 10**9],
                         "ran": {"renderer": renderer, "window": [1920, 1080], "options": dict(NEUTRAL_TEXTS, dlss="Off"),
                                 "switches": {"RX_VK_FRAME_TRACE": "1"}},
                         "stats": {"fps": fps, "median_ms": 1000 / fps, "p99_ms": 1200 / fps, "low1_fps": fps / 1.2,
                                   "frames": 10}})
        plan = {"what": "switch", "how": "separate", "scene": {"name": "market", "about": "Market, child (crowded)"},
                "seconds": 60, "warmup": 10, "runs": 3, "order": json.loads(json.dumps(ab.order(3, "separate"))),
                "allow": ["intel_xell", "renderer", "sharpness", "upscaling"],
                "sides": {"A": {"label": "RX_D3D12 unset", "env": {}, "runtime": "/x/rt-d3d12", "commit": "abc"},
                          "B": {"label": "RX_D3D12=1", "env": {"RX_D3D12": "1"}, "runtime": "/x/rt-d3d12", "commit": "abc"}}}
        res = {"runs": runs, "system": "Windows 11", "gpu": "Intel(R) Arc(TM) B580 Graphics, driver 101.9175",
               "ran": runs[0]["ran"], "problems": [], "verdict": ["loss", "-34 % fps"]}
        Path(folder, "plan.json").write_text(json.dumps(plan), encoding="utf-8")
        Path(folder, "results.json").write_text(json.dumps(res), encoding="utf-8")
        return folder

    def test_record(self):
        with tempfile.TemporaryDirectory() as tmp:
            rec = bench.build_record(self.fake_ab(tmp), "20261129-2300-abc", "market",
                                     {"commit": "abc123", "written_utc": "2026-11-29T22:00:00Z"}, PINNED)
            self.assertEqual(rec["backends"], {"A": "vulkan", "B": "d3d12"})
            self.assertEqual([r["backend"] for r in rec["runs"]], ["vulkan", "d3d12"] * 3)
            self.assertEqual(rec["sides"]["vulkan"]["fps"], {"median": 61.0, "min": 60.0, "max": 62.0, "spread_pct": 3.28})
            self.assertEqual(rec["sides"]["d3d12"]["runs"], 3)
            run = rec["runs"][1]
            self.assertEqual(run["cpu"]["game_ms"], 5.0)            # (4, 5, 6 ...: the window's rows alone, not the 99 or 500)
            self.assertEqual(run["cpu"]["wait_gpu_ms"], 2.0)
            self.assertEqual(run["d3d12"]["replay_ms"], 9.0)
            self.assertNotIn("d3d12", rec["runs"][0])
            self.assertEqual(run["vram"], {"used_mb": 5321, "of_mb": 11349})   # (the last such line)
            self.assertIsNone(rec["runs"][0]["vram"])
            self.assertTrue(rec["equivalence"]["ok"], rec["equivalence"]["problems"])
            self.assertEqual(rec["commit"], "abc123")
            self.assertEqual((rec["scene"], rec["seconds"], rec["warmup_s"], rec["runs_per_side"]), ("market", 60, 10, 3))
            self.assertIn("A1 B1 A2 B2 A3 B3", rec["method"])   # (plan.json's order: ab.order's pairs, as JSON lists)
            self.assertEqual(rec["allowed_rows"], ["intel_xell", "renderer", "sharpness", "upscaling"])
            self.assertEqual(rec["pinned_options"]["anisotropic_filtering"], "0")

            out = os.path.join(tmp, "benchmarks")
            paths = bench.write_record(rec, out)
            self.assertEqual([os.path.basename(p) for p in paths], ["20261129-2300-abc-market.json", "20261129-2300-abc-market.md"])
            self.assertEqual(json.loads(Path(paths[0]).read_text(encoding="utf-8"))["sides"]["d3d12"]["fps"]["median"], 40.0)
            md = Path(paths[1]).read_text(encoding="utf-8")
            self.assertIn("| d3d12 | 3 | 40.0 (39.0-41.0) |", md)
            self.assertIn("equal and neutral on both sides: yes", md)
            before = Path(paths[0]).read_bytes()
            with self.assertRaises(FileExistsError):
                bench.write_record(dict(rec, verdict="changed"), out)
            self.assertEqual(Path(paths[0]).read_bytes(), before)   # (never written over)
            os.remove(paths[1])
            with self.assertRaises(FileExistsError):                # (either file of the pair refuses it)
                bench.write_record(rec, out)
            # (a second file that cannot be written takes the first with it: no lone .json to block the series)
            other = dict(rec, series="20261129-2301-abc")
            bad = bench.record_paths(other["series"], other["scene"], out)
            os.makedirs(bad[1])   # (a folder where the .md would go: its open fails)
            with self.assertRaises(OSError):
                bench.write_record(other, out)
            self.assertFalse(os.path.exists(bad[0]))
            self.assertEqual(bench.record_paths("a b", "c/d", out)[0], os.path.join(out, "a-b-c-d.json"))


class Vram(unittest.TestCase):
    """VRAM from the log's lines as each back end writes them: the Vulkan back end's budget line (not its driver's or
    unaccounted figure, not the status line's GB), the Direct3D 12 back end's VRAM line (not system memory)"""
    def check(self, text, want):
        with tempfile.TemporaryDirectory() as tmp:
            log = os.path.join(tmp, "log.txt")
            Path(log).write_text(text, encoding="utf-8")
            self.assertEqual(bench.vram_from_log(log), want)

    def test_vulkan(self):
        self.check("[hos host] vk: budget: VRAM 7396 of 11421 MB (8289 MB by the driver, 893 MB unaccounted): textures 5320, "
                   "staging 32; RAM 2176 MB\n[hos host] vk: status: 600 frames, the slowest 12.5 ms; VRAM 8.1 of 11.2 GB\n",
                   {"used_mb": 7396, "of_mb": 11421})

    def test_d3d12(self):
        self.check("d3d12: video memory at present 13800: 9357 MB of a budget of 11334 MB in VRAM, 5930 MB of 48068 MB in "
                   "system memory; textures: 2305 held\nvk: VRAM: 9357 MB used of 11334 MB allowed (Direct3D 12: the "
                   "process's, as DXGI says)\nd3d12: video memory at present 14000: 9400 MB of a budget of 11334 MB in "
                   "VRAM, 6000 MB of 48068 MB in system memory\n", {"used_mb": 9357, "of_mb": 11334})


class Profiles(unittest.TestCase):
    """run's profiles: the full series' defaults (3 or more runs a side), and --quick: one scene, 2 runs a side of 30 s, no
    warm-up comparison, 1 or 2 runs allowed, "quick" in the record"""
    def test_full(self):
        a = bench.parse(["run"])
        self.assertEqual((a.profile, a.scenes, a.runs, a.seconds, a.no_warm_run),
                         ("full", bench.DEFAULT_SCENES, 3, 60, False))
        with self.assertRaises(SystemExit):
            bench.parse(["run", "--runs", "2"])

    def test_quick(self):
        a = bench.parse(["run", "--quick"])
        self.assertEqual((a.profile, a.scenes, a.runs, a.seconds, a.no_warm_run), ("quick", ["market"], 2, 30, True))
        a = bench.parse(["run", "--quick", "--scenes", "deku-tree", "--runs", "1", "--warm-run"])
        self.assertEqual((a.scenes, a.runs, a.seconds, a.no_warm_run), (["deku-tree"], 1, 30, False))
        for bad in (["--scenes", "market,deku-tree"], ["--runs", "3"], ["--runs", "0"]):
            with self.assertRaises(SystemExit):
                bench.parse(["run", "--quick"] + bad)

    def test_record_says_profile(self):
        md = bench.markdown({"series": "s", "scene": "market", "profile": "quick", "equivalence": {"ok": True}})
        self.assertIn("- Profile: quick", md)


if __name__ == "__main__":
    unittest.main()
