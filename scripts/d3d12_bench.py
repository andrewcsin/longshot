"""The Direct3D 12 back end against the Vulkan back end in the game: one series of `dev.py ab` comparisons on one runtime,
and an append-only record of it in docs/engineering/benchmarks/ (docs/engineering/benchmarks/README.md; the skill:
.claude/skills/d3d12-bench/SKILL.md). Python's standard library only.

    python -I scripts/d3d12_bench.py run [--scenes market,hyrule-field,deku-tree,kokiri-forest] [--runs 3] [--seconds 60]
                                         [--warmup 10] [--runtime DIR] [--options FILE] [--gpu-busy-max 10] [--no-warm-run]
                                         [--dry-run]
    python -I scripts/d3d12_bench.py run --quick [--scenes market] [--runs 2] [--warm-run]   a short check by day
    python -I scripts/d3d12_bench.py record <dev.py ab folder> [--series ID]   the record of a comparison already run
    python -I scripts/d3d12_bench.py gpu-busy [--max 10]                       who uses the GPU's 3D engine now (Windows)

run, for each scene, in order:
  - refuses to start while another process uses the GPU's 3D engine above --gpu-busy-max per cent (Windows' GPU Engine
    counters, three one-second samples): it names the process and leaves it alone;
  - one warm-up comparison (--runs 1 --seconds 10, not recorded) unless --no-warm-run, so neither side's first measured
    run makes the pipelines the other side's runs then find made;
  - `dev.py ab --env RX_D3D12=1 --allow renderer --allow window --allow <each ONE_SIDED and AREA_ROWS row> --runtime <rt>
    --scene <scene> --options <pinned>`: side A unset (Vulkan), side B RX_D3D12=1 (Direct3D 12), on the same runtime,
    interleaved A, B, A, B, each run a job of the PC's queue in timing mode, warmed up until no frame waits for a pipeline,
    measured from the frame trace (RX_VK_FRAME_TRACE, both back ends write it), refused when the sides differ in anything
    but the renderer, the swapchain's size (the output resolution is checked from the logs instead), the rows one back end
    alone shows (ONE_SIDED) and the rows that follow the load state (AREA_ROWS); --gpu-times N adds RX_D3D12_GPU_TIMES=N,
    which costs the D3D12 side alone;
  - the record of that comparison (record below).
The pinned options file is --options (or no file: every row at its default) with the rows the Direct3D 12 back end does
not apply (NEUTRAL) set to the value it draws as: the Vulkan back end would otherwise do work the other side never does
(Anisotropic filtering is 16x by default, gpu/vk/vk_menu.h).

--quick: one scene (market), 2 runs a side (1 or 2 allowed), 30 s each, no warm-up comparison unless --warm-run (dev.py
ab still warms each run up until no frame waits for a pipeline); the record says profile "quick", a full series "full".
Its numbers are a check that the bench and both back ends work, not a baseline.

record: <series>-<scene>.json and .md beside it in docs/engineering/benchmarks/, never over an existing file (a series
that exists is refused): the commit, the back ends, the build, GPU, driver, window, every menu row as it ran, the switches,
the scene, the method, each run's numbers (fps, median and p99 frame time, 1 % low, cold frames, and the medians of the
frame trace's CPU columns over the measured window), each back end's median and spread, VRAM where the log says it, and
the equivalence check of NEUTRAL's rows (equal on both sides, and at the value the Direct3D 12 back end draws as).
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import statistics
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BENCH_DIR = os.path.join(ROOT, "docs", "engineering", "benchmarks")
SCHEMA = 1
# (dev.py ab's scenes at the places of PR #2040's route of teleports: the market, Hyrule Field, inside the Deku Tree, Kokiri
# Forest; scripts/devtools/ab.py SCENES)
DEFAULT_SCENES = ["market", "hyrule-field", "deku-tree", "kokiri-forest"]
# The menu rows the Direct3D 12 back end does not apply: options-file key -> (the value it draws as, that value's text in
# the menu, where the source says so). Pinned for both sides; the record checks they ran so.
NEUTRAL = {
    "anisotropic_filtering": (0, "Game's", "gpu/d3d12/d3d_draw.cpp:2859 builds its samplers with min_aniso 0: the game's own "
                                           "anisotropy, never the row's (the Vulkan back end's default is 16x, gpu/vk/vk_menu.h:79)"),
    "grass_distance": (0, "Game's", "no reader in gpu/d3d12 (the Vulkan back end's: gpu/vk/vk_draw.cpp:4371)"),
    "crt_filter": (0, "Off", "the Vulkan back end's pass over the finished picture (gpu/vk/vk_framegen.cpp:699); none in gpu/d3d12"),
    "sharpness": (0, "0%", "gpu/d3d12/d3d_menu.cpp:277: the scaling pass has no sharpening"),
    "hdr": (0, "Off", "gpu/d3d12/d3d_options.cpp:79: the picture is SDR"),
    "reshade_preset": (0, "Off", "gpu/d3d12/d3d_menu.cpp:322: ReShade presets are drawn on Vulkan only"),
}
# The rows one back end shows and the other does not (the control bridge reports shown rows only: gpu/vk/vk_menu.cpp
# bridge_row), so dev.py ab would refuse every comparison over them: given to it as --allow, which leaves them out of what
# both sides report. Sharpness and the Window scaling filter: the D3D12 scaling pass has neither (window_filters_shown,
# gpu/d3d12/d3d_menu.cpp:277); Intel XeLL: D3D12's alone (gpu/vk/vk_framegen.cpp:1209). Seen so in the game on 2026-11-29,
# where these three were the only rows the two back ends did not both show. Sharpness is NEUTRAL too: its value is checked
# from the pinned options file instead (it ran at 40 % by default on Vulkan)
ONE_SIDED = {"sharpness": "vulkan", "upscaling": "vulkan", "intel_xell": "d3d12"}
# (the Vulkan back end's per-area simulated-turf rows: "Load an area" until an area with turf is loaded
# (gpu/vk/menu/sim_turf_settings.h decimal), so their text follows the load state, not a setting; gpu/d3d12 has no
# simulated-turf code and its stand-ins show numbers. Not comparable: given to dev.py ab as --allow. Where an area has
# turf, the Vulkan side applies its installed per-area preset, which the D3D12 side never does)
AREA_ROWS = ("sim_turf_density", "sim_turf_fade_start", "sim_turf_far_power", "sim_turf_minimum_blades")
# (the output resolution the game draws at, host/oe's line: one on both sides. The window is left out of dev.py ab's
# check: each back end reports its swapchain (gpu/vk/vk_api.h frame_info), the window's on Vulkan, the picture's on
# D3D12, whose buffers take the picture's size (gpu/d3d12/d3d_present.cpp swap_resize) in the same window)
OUTPUT_RE = re.compile(r"\boe: output resolution (\d+x\d+)")
# (the Upscaler row (key dlss) may name only an engine both back ends run: DLSS and FSR are the Vulkan back end's alone)
UPSCALER_KEY, VULKAN_ONLY_UPSCALERS = "dlss", ("DLSS", "DLAA", "FSR")
# (the frame trace's columns both back ends write (gpu/vk/vk_replay.cpp, gpu/d3d12/d3d_present.cpp): the game's and the
# renderer's CPU time, the main thread's, and the waits for the GPU and for pacing)
CPU_COLS = ["game_ms", "render_ms", "main_cpu_ms", "main_blocked_ms", "wait_gpu_ms", "gpu_wait_ms", "pace_ms"]
D3D12_COLS = ["replay_ms", "replay_cpu_ms", "present_ms", "send_ms"]
# (VRAM used and its budget, as each back end logs them: Vulkan's "vk: budget: VRAM 7396 of 11421 MB (...)", Direct3D 12's
# "vk: VRAM: 9357 MB used of 11334 MB allowed"; not the driver's or system memory's figures on those lines)
VRAM_RE = re.compile(r"(?i)\bVRAM:?\s+(\d+)\s*(?:MB\s+)?(?:used\s+)?of\s+(\d+)\s*MB")


def say(line):
    print("d3d12_bench: " + line, flush=True)


def die(line, code=1):
    print("d3d12_bench: " + line, file=sys.stderr, flush=True)
    sys.exit(code)


# ---- the GPU in use ----

def parse_gpu_counters(text):
    """{pid: per cent} from lines "<GPU Engine instance name>\\t<per cent>" (pid_<n>_..._engtype_3D), summed per process
    and averaged over the samples the text holds (a line "#sample" between samples)"""
    samples, cur = [], {}
    for line in text.splitlines():
        if line.strip() == "#sample":
            if cur:
                samples.append(cur)
            cur = {}
            continue
        name, _, value = line.partition("\t")
        m = re.search(r"pid_(\d+)_", name)
        if not m or "engtype_3d" not in name.lower():
            continue
        try:
            cur[int(m.group(1))] = cur.get(int(m.group(1)), 0.0) + float(value.replace(",", "."))
        except ValueError:
            continue
    if cur:
        samples.append(cur)
    pids = {p for s in samples for p in s}
    return {p: sum(s.get(p, 0.0) for s in samples) / len(samples) for p in pids} if samples else {}


def busy_offenders(usage, limit, names, own=()):
    """[(pid, name, per cent)] over limit, the busiest first, leaving out own (this run's own processes)"""
    return sorted(((p, names.get(p, "?"), round(v, 1)) for p, v in usage.items() if v > limit and p not in own),
                  key=lambda x: -x[2])


def gpu_usage():
    """{pid: per cent} of the GPU's 3D engine over three one-second samples, and {pid: name}; ({}, {}) off Windows"""
    if os.name != "nt":
        return {}, {}
    ps = ("$s = Get-Counter '\\GPU Engine(*engtype_3D)\\Utilization Percentage' -SampleInterval 1 -MaxSamples 3 "
          "-ErrorAction SilentlyContinue; foreach ($x in $s) { '#sample'; foreach ($c in $x.CounterSamples) "
          "{ \"{0}`t{1}\" -f $c.InstanceName, $c.CookedValue } }")
    r = subprocess.run(["powershell", "-NoProfile", "-NonInteractive", "-Command", ps], capture_output=True, text=True,
                       timeout=60)
    usage = parse_gpu_counters(r.stdout)
    names = {}
    for pid in usage:
        t = subprocess.run(["tasklist", "/FI", "PID eq %d" % pid, "/FO", "CSV", "/NH"], capture_output=True, text=True)
        m = re.match(r'"([^"]+)"', t.stdout.strip())
        names[pid] = m.group(1) if m else "?"
    return usage, names


def check_gpu(limit):
    usage, names = gpu_usage()
    bad = busy_offenders(usage, limit, names, own={os.getpid()})
    if bad:
        die("the GPU's 3D engine is busy: %s over %s %%. Measure with it closed (it is left running)" % (
            ", ".join("%s (pid %d) %.0f %%" % (n, p, v) for p, n, v in bad), limit), 4)
    say("the GPU's 3D engine is free (no process over %s %%)" % limit)


# ---- the pinned options file and the equivalence check ----

def pinned_options(src, path):
    """src's lines (none: every row at its default) with NEUTRAL's rows set to the value the Direct3D 12 back end draws as;
    [key] of the rows src had at another value"""
    lines, changed = [], []
    if src:
        with open(src, encoding="utf-8", errors="replace") as f:
            for line in f.read().splitlines():
                key, eq, value = line.partition("=")
                if eq and key.strip() in NEUTRAL:
                    if value.strip() != str(NEUTRAL[key.strip()][0]):
                        changed.append(key.strip())
                    continue
                lines.append(line)
    lines += ["%s=%d" % (k, v[0]) for k, v in NEUTRAL.items()]
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    return changed


def read_pinned(path):
    """{key: value text} of an options file's lines"""
    out = {}
    if path and os.path.isfile(path):
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                key, eq, value = line.strip().partition("=")
                if eq:
                    out[key.strip()] = value.strip()
    return out


def equivalence(runs, pinned=None):
    """The check of the rows the Direct3D 12 back end does not apply, from the menu rows the runs that did not fail ran
    with ({"side", "options", "error"}); a row ONE_SIDED leaves out of every run, from the pinned options file ({key:
    value}) instead: {"ok", "rows": {key: {"values": {side: text}, "equal", "neutral", "why", "from"}}, "problems": [text]}"""
    rows, problems = {}, []
    runs = [r for r in runs if not r.get("error")]
    pinned = pinned or {}
    for key, (value, text, why) in sorted(NEUTRAL.items()):
        values = {}
        for r in runs:
            v = (r.get("options") or {}).get(key)
            values.setdefault(r["side"], set()).add(v)
        seen = {v for vs in values.values() for v in vs}
        if key in ONE_SIDED and seen <= {None}:
            p = pinned.get(key)
            rows[key] = {"values": {"pinned": [str(p)]}, "equal": True, "neutral": p == str(value), "why": why,
                         "from": "the pinned options file (one back end shows the row: left out of dev.py ab's comparison)"}
            if p != str(value):
                problems.append("%s: the pinned options file has %r, not %d" % (key, p, value))
            continue
        equal = len(seen) == 1
        neutral = seen == {text}
        rows[key] = {"values": {s: sorted(str(v) for v in vs) for s, vs in sorted(values.items())}, "equal": equal,
                     "neutral": neutral, "why": why, "from": "the runs' menu rows"}
        if None in seen:
            problems.append("%s: not among the menu rows a run reported" % key)
        elif not equal:
            problems.append("%s differs between the runs: %s" % (key, rows[key]["values"]))
        elif not neutral:
            problems.append("%s ran at %r on both sides, not %r: the Vulkan side does work the Direct3D 12 side does not"
                            % (key, next(iter(seen)), text))
    outputs = {}
    for r in runs:
        if "output" in r:
            outputs.setdefault(r["side"], set()).add(r["output"])
    seen = {o for os_ in outputs.values() for o in os_}
    if None in seen:
        problems.append("no output resolution in a run's log (oe: output resolution)")
    elif len(seen) > 1:
        problems.append("output resolution differs between the runs: %s" % {s: sorted(v) for s, v in sorted(outputs.items())})
    ups = {(r.get("options") or {}).get(UPSCALER_KEY) for r in runs} - {None}
    for u in sorted(ups):
        if any(w in str(u) for w in VULKAN_ONLY_UPSCALERS):
            problems.append("the Upscaler ran %r, an engine of the Vulkan back end alone" % u)
    return {"ok": not problems, "rows": rows, "upscaler": sorted(str(u) for u in ups), "problems": problems}


# ---- the record ----

def median(xs):
    xs = [x for x in xs if isinstance(x, (int, float))]
    return statistics.median(xs) if xs else None


def read_csv(path):
    import csv
    with open(path, encoding="utf-8", errors="replace", newline="") as f:
        return list(csv.DictReader(f))


def column_medians(rows, window_ns, cols):
    """{column: median} over the rows inside window_ns ([start, end] on at_ns), for the columns the trace has"""
    def num(r, k):
        try:
            return float(r.get(k) or "nan")
        except ValueError:
            return float("nan")
    if window_ns:
        rows = [r for r in rows if window_ns[0] < num(r, "at_ns") <= window_ns[1]]
    out = {}
    for c in cols:
        vals = [num(r, c) for r in rows if c in r]
        vals = [v for v in vals if v == v]
        if vals:
            out[c] = round(statistics.median(vals), 3)
    return out


def output_from_log(path):
    """The output resolution the game drew at ("2560x1440"), from the log's first such line, else None"""
    if not path or not os.path.isfile(path):
        return None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = OUTPUT_RE.search(line)
            if m:
                return m.group(1)
    return None


def vram_from_log(path):
    """(used MB, of MB) from the log's last line naming VRAM or video memory with two MB figures, else None"""
    if not path or not os.path.isfile(path):
        return None
    last = None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = VRAM_RE.search(line)
            if m:
                last = (int(m.group(1)), int(m.group(2)))
    return {"used_mb": last[0], "of_mb": last[1]} if last else None


def backend_of(run, plan):
    renderer = str((run.get("ran") or {}).get("renderer") or "")
    if "Direct3D 12" in renderer:
        return "d3d12"
    if "Vulkan" in renderer:
        return "vulkan"
    env = ((plan.get("sides") or {}).get(run.get("side")) or {}).get("env") or {}
    return "d3d12" if env.get("RX_D3D12") == "1" else "vulkan"


def spread(xs):
    xs = [x for x in xs if isinstance(x, (int, float))]
    if not xs:
        return None
    m = statistics.median(xs)
    return {"median": round(m, 2), "min": round(min(xs), 2), "max": round(max(xs), 2),
            "spread_pct": round(100 * (max(xs) - min(xs)) / m, 2) if m else None}


def file_digest(path):
    if not path or not os.path.isfile(path):
        return None
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return {"bytes": os.path.getsize(path), "sha256": h.hexdigest()[:16]}


def order_text(order):
    """dev.py ab's order ([["A", 1], ["B", 1], ...] in plan.json: ab.order's tuples) as "A1 B1 ..." """
    if isinstance(order, str) or not order:
        return str(order or "")
    return " ".join("%s%s" % (o[0], o[1]) if isinstance(o, (list, tuple)) and len(o) >= 2 else str(o) for o in order)


def build_record(folder, series, scene=None, meta=None, pinned=None):
    """The record of the dev.py ab comparison in folder (its plan.json and results.json): a dict, JSON as written"""
    with open(os.path.join(folder, "plan.json"), encoding="utf-8") as f:
        plan = json.load(f)
    with open(os.path.join(folder, "results.json"), encoding="utf-8") as f:
        res = json.load(f)
    meta = dict(meta or {})
    runs = []
    for r in res.get("runs", []):
        s = r.get("stats") or {}
        e = {"side": r.get("side"), "k": r.get("k"), "backend": backend_of(r, plan), "error": r.get("error"),
             "fps": s.get("fps"), "median_ms": s.get("median_ms"), "p99_ms": s.get("p99_ms"), "low1_fps": s.get("low1_fps"),
             "frames": s.get("frames"), "cold_frames": r.get("cold"), "warm": r.get("warm"), "noisy": r.get("noisy") or [],
             "options": (r.get("ran") or {}).get("options") or {}}
        trace = os.path.join(r.get("folder") or "", "frames.csv")
        if r.get("folder") and os.path.isfile(trace):
            rows = read_csv(trace)
            e["cpu"] = column_medians(rows, r.get("window_ns"), CPU_COLS)
            if e["backend"] == "d3d12":
                e["d3d12"] = column_medians(rows, r.get("window_ns"), D3D12_COLS)
        e["vram"] = vram_from_log(r.get("log"))
        e["output"] = output_from_log(r.get("log"))
        e["swapchain"] = (r.get("ran") or {}).get("window")
        runs.append(e)
    ok = [x for x in runs if not x["error"]]
    sides = {}
    for b in ("vulkan", "d3d12"):
        mine = [x for x in ok if x["backend"] == b]
        if not mine:
            continue
        cpu_cols = sorted({c for x in mine for c in (x.get("cpu") or {})})
        sides[b] = {"runs": len(mine), "fps": spread([x["fps"] for x in mine]),
                    "median_ms": spread([x["median_ms"] for x in mine]), "p99_ms": spread([x["p99_ms"] for x in mine]),
                    "low1_fps": spread([x["low1_fps"] for x in mine]),
                    "cpu": {c: median([(x.get("cpu") or {}).get(c) for x in mine]) for c in cpu_cols}}
    ran = res.get("ran") or {}
    record = {
        "schema": SCHEMA, "series": series,
        "written_utc": meta.pop("written_utc", None) or datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "commit": meta.pop("commit", None) or {s: v.get("commit") for s, v in (plan.get("sides") or {}).items()},
        "backends": {s: ("d3d12" if (v.get("env") or {}).get("RX_D3D12") == "1" else "vulkan")
                     for s, v in (plan.get("sides") or {}).items()},
        "build": meta.pop("build", None) or {"runtimes": {s: os.path.basename(str(v.get("runtime") or ""))
                                                          for s, v in (plan.get("sides") or {}).items()}},
        "gpu": res.get("gpu"), "system": res.get("system"), "window": ran.get("window"),
        "settings": ran.get("options"), "switches": ran.get("switches"),
        "scene": scene or (plan.get("scene") or {}).get("name"), "scene_about": (plan.get("scene") or {}).get("about"),
        "seconds": plan.get("seconds"), "warmup_s": plan.get("warmup"), "runs_per_side": plan.get("runs"),
        "method": "dev.py ab, %s: %s; timing mode, interleaved %s; measured from the frame trace (RX_VK_FRAME_TRACE)" % (
            plan.get("how"), " against ".join((plan.get("sides") or {}).get(s, {}).get("label", "?") for s in ("A", "B")),
            order_text(plan.get("order"))),
        "runs": runs, "sides": sides, "verdict": res.get("verdict"), "problems": res.get("problems") or [],
        "equivalence": equivalence(runs, pinned), "pinned_options": pinned or {}, "allowed_rows": plan.get("allow") or [],
        "ab_folder": os.path.basename(folder.rstrip("\\/")),
    }
    record.update(meta)
    return record


def markdown(rec):
    v = rec.get("verdict")
    lines = ["# %s: %s" % (rec["series"], rec.get("scene")), "",
             "- Commit: %s" % rec.get("commit"), "- GPU: %s" % rec.get("gpu"), "- Window: %s" % rec.get("window"),
             "- Profile: %s" % (rec.get("profile") or "full"), "- Method: %s" % rec.get("method"), "- Measured: %s s a run after at least %s s of warm-up, %s runs a side" % (
                 rec.get("seconds"), rec.get("warmup_s"), rec.get("runs_per_side")),
             "- Verdict: %s" % (v if v is None or isinstance(v, str) else " ".join(str(x) for x in v)),
             "- Settings D3D12 ignores, equal and neutral on both sides: %s" % (
                 "yes" if rec["equivalence"]["ok"] else "**no**: " + "; ".join(rec["equivalence"]["problems"])), "",
             "| Back end | Runs | fps (median, min-max) | Median frame | p99 frame | 1 % low | game CPU | render CPU | wait GPU |",
             "|---|---|---|---|---|---|---|---|---|"]
    for b, s in sorted(rec.get("sides", {}).items()):
        f = s.get("fps") or {}
        lines.append("| %s | %d | %s (%s-%s) | %s ms | %s ms | %s | %s | %s | %s |" % (
            b, s["runs"], f.get("median"), f.get("min"), f.get("max"), (s.get("median_ms") or {}).get("median"),
            (s.get("p99_ms") or {}).get("median"), (s.get("low1_fps") or {}).get("median"),
            s["cpu"].get("game_ms"), s["cpu"].get("render_ms"), s["cpu"].get("wait_gpu_ms")))
    if rec.get("problems"):
        lines += ["", "Problems: " + "; ".join(rec["problems"])]
    return "\n".join(lines) + "\n"


def record_paths(series, scene, out_dir=BENCH_DIR):
    """[the .json, the .md] of a series' record of a scene"""
    stem = re.sub(r"[^A-Za-z0-9._-]+", "-", "%s-%s" % (series, scene or "scene"))
    return [os.path.join(out_dir, stem + ext) for ext in (".json", ".md")]


def write_record(rec, out_dir=BENCH_DIR):
    """<series>-<scene>.json and .md in out_dir; refuses (FileExistsError) when either is there: records are never
    overwritten. Both are written or neither (a failed second file takes the first with it)"""
    os.makedirs(out_dir, exist_ok=True)
    paths = record_paths(rec["series"], rec.get("scene"), out_dir)
    for p in paths:
        if os.path.exists(p):
            raise FileExistsError(p)
    texts = [json.dumps(rec, indent=1, sort_keys=True) + "\n", markdown(rec)]
    made = []
    try:
        for p, t in zip(paths, texts):
            with open(p, "x", encoding="utf-8", newline="\n") as f:
                made.append(p)
                f.write(t)
    except BaseException:
        for p in made:
            os.remove(p)
        raise
    return paths


# ---- running a series ----

def git(*args):
    return subprocess.run(["git", "-C", ROOT] + list(args), capture_output=True, text=True).stdout.strip()


def ab_folders():
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    from devtools import common
    base = common.dev_path("runs/ab")
    return base, (set(os.listdir(base)) if os.path.isdir(base) else set())


def ab_command(rt, pinned, gpu_times=0):
    """dev.py ab's command line without the scene and run counts: D3D12 against Vulkan on one runtime, the renderer, the
    window (OUTPUT_RE: the output resolution checked instead), ONE_SIDED's and AREA_ROWS' rows left out of its check"""
    cmd = [sys.executable, "-I", os.path.join(ROOT, "scripts", "dev.py"), "ab", "--env", "RX_D3D12=1", "--allow", "renderer",
           "--allow", "window", "--runtime", rt, "--options", pinned]
    for key in sorted(ONE_SIDED) + list(AREA_ROWS):
        cmd += ["--allow", key]
    if gpu_times:   # (D3D12's timers cost the D3D12 side alone, about 2 %: docs/d3d12-tools.md)
        cmd += ["--set", "RX_D3D12_GPU_TIMES=%d" % gpu_times]
    return cmd


def cmd_run(a):
    if not a.dry_run:
        check_gpu(a.gpu_busy_max)
    head = git("rev-parse", "HEAD")
    if git("status", "--porcelain", "--untracked-files=no"):
        die("uncommitted changes: commit first, so the record's commit names what ran")
    series = a.series or "%s-%s" % (datetime.datetime.now().strftime("%Y%m%d-%H%M"), head[:9])
    for scene in a.scenes:
        for p in record_paths(series, scene):
            if os.path.exists(p):
                die("%s is there already: a record is never overwritten (another --series)" % p)
    work = os.path.join(ROOT, "build-windows" if os.name == "nt" else "build-linux", "d3d12-bench", series)
    os.makedirs(work, exist_ok=True)
    pinned = os.path.join(work, "options.ini")
    changed = pinned_options(a.options, pinned)
    if changed:
        say("pinned to the value the Direct3D 12 back end draws as: " + ", ".join(changed))
    rt = a.runtime or os.path.join(ROOT, "build-windows" if os.name == "nt" else "build-linux",
                                   "rt-" + os.path.basename(ROOT))
    dll = os.path.join(rt, "longshot_d3d12.dll")
    if not os.path.isfile(dll):
        die("no %s: dev.py d3d12 --copy-to %s first (docs/d3d12.md, section 10.1)" % (dll, rt))
    build = {"runtime": os.path.basename(rt), "d3d12_dll": file_digest(dll),
             "vk_dll": file_digest(os.path.join(rt, "longshot_vk.dll"))}
    base = ab_command(rt, pinned, a.gpu_times)
    for scene in a.scenes:
        if not a.dry_run and not a.no_warm_run:
            say("%s: the warm-up comparison (not recorded)" % scene)
            subprocess.run(base + ["--scene", scene, "--runs", "1", "--seconds", "10", "--warmup", str(a.warmup)], cwd=ROOT)
            check_gpu(a.gpu_busy_max)
        cmd = base + ["--scene", scene, "--runs", str(a.runs), "--seconds", str(a.seconds), "--warmup", str(a.warmup)]
        if a.dry_run:
            subprocess.run(cmd + ["--dry-run"], cwd=ROOT)
            continue
        where, before = ab_folders()
        say("%s: %d runs a side, %d s each" % (scene, a.runs, a.seconds))
        code = subprocess.run(cmd, cwd=ROOT).returncode
        _, after = ab_folders()
        new = sorted(after - before)
        if not new:
            die("%s: dev.py ab made no folder (exit %d)" % (scene, code))
        rec = build_record(os.path.join(where, new[-1]), series, scene,
                           {"commit": head, "build": build, "ab_exit": code, "gpu_times": a.gpu_times or None,
                            "profile": a.profile},
                           read_pinned(pinned))
        for p in write_record(rec):
            say("record: " + os.path.relpath(p, ROOT))
    return 0


def cmd_record(a):
    rec = build_record(a.folder, a.series or os.path.basename(a.folder.rstrip("\\/")), pinned=read_pinned(a.options))
    for p in write_record(rec):
        say("record: " + os.path.relpath(p, ROOT))
    return 0


def cmd_gpu_busy(a):
    usage, names = gpu_usage()
    for p, v in sorted(usage.items(), key=lambda x: -x[1]):
        if v >= 0.5:
            print("%6.1f %%  pid %d  %s" % (v, p, names.get(p, "?")))
    return 4 if busy_offenders(usage, a.max, names, own={os.getpid()}) else 0


def parse(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run", help="a series: D3D12 against Vulkan in each scene, recorded")
    r.add_argument("--quick", action="store_true", help="one scene, 2 runs a side of 30 s, no warm-up comparison")
    r.add_argument("--scenes", type=lambda s: [x for x in s.split(",") if x])
    r.add_argument("--runs", type=int)
    r.add_argument("--seconds", type=int)
    r.add_argument("--warmup", type=int, default=10)
    r.add_argument("--runtime")
    r.add_argument("--options", help="a player's longshot_options.ini to pin (default: every row at its default)")
    r.add_argument("--gpu-busy-max", type=float, default=10.0)
    r.add_argument("--series", help="the record's name (default <date>-<time>-<commit>)")
    r.add_argument("--no-warm-run", action="store_true")
    r.add_argument("--warm-run", action="store_true", help="--quick: the warm-up comparison all the same")
    r.add_argument("--gpu-times", type=int, default=0, metavar="N",
                   help="RX_D3D12_GPU_TIMES=N on both sides: costs the D3D12 side alone (default off)")
    r.add_argument("--dry-run", action="store_true")
    c = sub.add_parser("record", help="the record of a dev.py ab folder")
    c.add_argument("folder")
    c.add_argument("--series")
    c.add_argument("--options", help="the options file the comparison pinned (for the rows one back end shows)")
    g = sub.add_parser("gpu-busy", help="who uses the GPU's 3D engine now")
    g.add_argument("--max", type=float, default=10.0)
    a = p.parse_args(argv)
    if a.cmd == "run":
        a.profile = "quick" if a.quick else "full"
        if a.quick:
            a.scenes, a.runs, a.seconds = a.scenes or ["market"], 2 if a.runs is None else a.runs, a.seconds or 30
            a.no_warm_run = not a.warm_run
            if len(a.scenes) != 1:
                die("--quick: one scene")
            if not 1 <= a.runs <= 2:
                die("--quick: 1 or 2 runs a side (a series has 3 or more)")
        else:
            a.scenes, a.runs, a.seconds = a.scenes or DEFAULT_SCENES, 3 if a.runs is None else a.runs, a.seconds or 60
            if a.runs < 3:
                die("--runs: 3 or more a side (a spread needs them; --quick for a short check)")
    return a


def main(argv=None):
    a = parse(argv)
    return {"run": cmd_run, "record": cmd_record, "gpu-busy": cmd_gpu_busy}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
