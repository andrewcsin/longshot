# The -O2 budget for lifted chunks (task-2, opt-budget)

Question: with the hot-giant split making a hot-list build cost the same as a no-list build, what does it cost to
compile **more** of the lift at -O2, and is any of it worth recommending?

All builds from scratch on this PC (Ryzen ZNVER5, 32 threads, 62 GB), one at a time through
`scripts/job_queue.py` (mode `build`), stores off (`LONGSHOT_OBJ_STORE=0 LONGSHOT_LIFT_STORE=0`), no shader
preparation, `rm -rf build-linux` before each, `dev_build.py build --out $PWD/build-linux/out-game`.
Base: main `71b1edd8` in worktree `dsh-opt`, branch `perf/build-opt-budget`. The two list builds also carried
task-1's hot-piece split as a local one-liner (their PR was still in flight):

```diff
--- a/nx2/build.py
+++ b/nx2/build.py   (task-1's line, applied locally for the list builds, not part of this proposal)
@@ -1565
-    hot_fl = [("-" + os.environ.get("RX_HOT_OPT", "O2")) if f == "-" + OPT else f for f in fl]
+    hot_fl = [("-" + os.environ.get("RX_HOT_OPT", "O2")) if f == "-" + OPT else f for f in fl] + split_giants_flags()
```

Hot list: the 47-function `list_branch.txt` (copy in `.opt-budget/`). Profile: the Market sample
(`ab/sample_market/all.txt`, 5,218 innermost lifted-function samples), counted exactly as `scripts/hotlist.py`
counts (innermost `f_` frame per game-thread sample).

## The table

| variant | wall | compile (wall) | chunk CPU sum | exe (longshot) | lifted C at -O2 | objects compiled |
|---|---|---|---|---|---|---|
| baseline: hot list + split, chunks at -O1 (62 light / 26 every-pass), 8 code_hot pieces at -O2 | **3:29** (209.4 s) | 139.5 s | 3,489 s (code_* 3,194 s) | 546,891,360 B (521.7 MB) | 24.3 MB of 1,492 MB (1.6%) — the code_hot pieces | 412 |
| all chunks at -O2, light flags off (`LONGSHOT_CHUNK_OPT=all`) | **23:25** (1,405.0 s) | 1,345.2 s | 30,851 s (code_* 30,544 s) | **527,756,744 B (503.1 MB, -19.1 MB / -3.5%)** | 1,492 MB (100%): 88 numbered chunks + 8 pieces | 411 |
| *(first all-O2 attempt — ARTIFACT, see below)* | *(3:24)* | *(140.6 s)* | *(3,031 s)* | *(546,891,360 B — byte-identical to baseline)* | *(none — the flag never reached the chunks)* | *(415)* |
| *projected: hottest-3 chunks at -O2 (code_000.c, code_001.c, code_004.c)* | *~12:50 (+~9:30)* | *~710 s* | *+1,917 s CPU* | *n/a* | *+76 MB* | *—* |
| *projected: efficient-3 chunks at -O2 (code_002_1.c, code_002.c, code_014_1.c)* | *~3:40-4:00 (+~20-35 s)* | *~165 s* | *+201 s CPU* | *n/a* | *+51 MB* | *—* |

Projections sum **measured** per-chunk times from the two builds above (build_times.json per-object seconds); they
are not separate builds.

The lift itself is constant (~47-58 s) and the finish ~11 s; everything that moves is the compile phase.

## The first all-O2 attempt was an artifact — keep this in the story

The first `all` run printed the same "62 lifted chunks without -O1's module passes" line as baseline and produced a
**byte-identical exe** (546,891,360 B): its wall/compile numbers ("all-O2 costs nothing") were the -O1 numbers
re-measured. Cause: a Python scoping bug in my patch — `CHUNK_OPT_O2 = chunk_opt_o2(gen)` inside `main()` created
a **local**, while `lifted_flags()` read the module **global** (still `None`); the override never fired. The rerun
with one `global CHUNK_OPT_O2` line shows the flag really arriving:

- baseline: `build: 62 lifted chunks without -O1's module passes ...`; rerun: `build: 0 lifted chunks without -O1's module passes` —
  that line is computed from the jobs' actual flag lists, so zero means no chunk carried `LIGHT_FLAGS`;
- per-chunk seconds explode (build_times.json): code_000.c 45.4 -> 692.8 s, code_022.c 69.7 -> 427.1 s (the Lead's
  idle hand-compile of code_022.c at -O2 took 223.6 s; in a 31-wide build it runs ~1.9x slower), code_008.c 24.6 ->
  924.9 s;
- the exe changes (527,756,744 B) — and **shrinks** 19.1 MB: -O2's full pass pipeline (ipsccp, globalopt,
  globaldce, ... — the passes LONGSHOT_LIGHT_PASSES disables) strips more dead lifted code than inlining adds.

## Flag notes (what "-O2 for a chunk" means here)

- Chunks are -O1 by default (`OPT = "O1"`); 62 of 88 numbered chunks compile **light** (`LIGHT_FLAGS` = `-mllvm
  -opt-disable=...` over the module passes); 26 numbered chunks hold a function of >= 1,024 KB of C
  (`LONGSHOT_LIGHT_PASSES_KB`) and already run -O1 with **every** pass; the 8 code_hot pieces run -O2 (`RX_HOT_OPT`).
- A chunk "at -O2" in this patch = its flags with `-O1` -> `-O2` and **no** `LIGHT_FLAGS` (full -O2 pass pipeline),
  split flag kept. The object key names the flags, so a -O2 chunk can never be taken for its -O1 object.

## The budget: what the split's ~240 s buys

The split freed ~240 s of a hot-list build's wall (7:13 -> 3:17). Per-chunk -O2 costs (measured, in-build):

| chunk | innermost samples | -O1 s | -O2 s | delta s (CPU) |
|---|---|---|---|---|
| code_000.c | 927 (17.8% of all) | 45.4 | 692.8 | **+647.4** |
| code_001.c | 200 | 48.5 | 706.6 | +658.1 |
| code_004.c | 194 | 44.1 | 655.4 | +611.3 |
| code_003.c | 169 | 40.3 | 784.7 | +744.4 |
| code_002_1.c | 164 | 26.9 | 62.4 | **+35.5** |
| code_022.c | 145 | 69.7 | 427.1 | +357.4 |
| code_002.c | 105 | 22.5 | 104.0 | +81.5 |
| code_014_1.c | 88 | 20.8 | 104.8 | +84.0 |

(code_hot pieces moved -1.9..+4.0 s between runs — they were already -O2; that is the noise floor.)

**The hottest chunks are the worst deal.** The sample mass outside the hot list sits in the 25 MB giants
(code_000.c alone holds 927 samples, 17.8% of the whole profile): each costs +610..745 s CPU at -O2 and, as the
longest jobs, sets the compile tail — the hottest-3 together project **+~9:30 wall**, i.e. ~2.4x everything the
split freed, to cover 25.3% more samples. Whole-chunk -O2 is the wrong size for this budget: a chunk is ~1,000
functions, and -O2 pays for all of them to reach the few hundred hot ones inside.

**The cheap upgrades are real but small:** code_002_1.c + code_002.c + code_014_1.c cost +201 s CPU and project to
+~20-35 s wall (their -O2 jobs, 62-105 s, fit under the current ~70 s tail) for 357 more samples covered (6.8%).

**The efficient direction is the team's own mechanism, not chunk flags.** The hot pieces cover 30.5% of innermost
samples (47 functions, 24.3 MB) for ~4-25 s each. The split is exactly what made pieces cheap (before task-1, one
giant piece cost 346 s). Extending the list is sample coverage at piece prices: the next 25 hottest functions
outside code_hot hold +977 samples (+18.7% of the profile), the next 50 hold +1,427 (+27.3%); at today's piece
costs that projects to ~+10-40 s wall (a giant among them is bounded by task-1's split). Regenerate with a higher
share, e.g. `RX_MAPS=<rt binary> python -I scripts/hotlist.py <samples> <out> 0.9 1500 --fp-calls <work>/sa/gen`.

## Recommendation

1. **Ship nothing by default.** The current config (hot list + split) is the right default; the split's ~240 s is
   the win, and whole-chunk -O2 does not fit the budget it freed. The honest answer to "is more -O2 worth it" for
   the 25 MB chunks is **no**: the hottest-3 cost ~2.4x the freed budget, and all-O2 costs 23:25 (9.6x chunk CPU)
   while the exe *shrinks* — there is no size trade to bank either.
2. **The one A/B worth running** (Lead runs it): the efficient-3 selection —
   `printf 'code_002_1.c\ncode_002.c\ncode_014_1.c\n' > /tmp/chunk_opt3.txt` and a from-scratch list build with
   `LONGSHOT_CHUNK_OPT=/tmp/chunk_opt3.txt` (patch below). Expected build ~3:40-4:00. It lifts 6.8% more innermost
   samples to -O2 (35.8% -> 37.3% with the hot pieces' 30.5%). If fps moves, extend the file by the
   samples-per-delta ranking above (code_002_1.c is 4.6 samples/s, code_002.c 1.3, code_014_1.c 1.0 vs code_000.c 1.4).
3. **If the goal is coverage per build-second, extend the hot list, not the chunk flags** (+25 functions ≈ +18.7%
   profile coverage ≈ +10-40 s wall) — that is where the split's freed budget converts to -O2 coverage at the
   best rate. Chunk-level -O2 stays what it is today: the escape hatch for experiments (`LONGSHOT_CHUNK_OPT`).

## The patch (what would ship, as an env switch next to OPT in nx2/build.py)

Default (env unset) is today's behaviour exactly; `LONGSHOT_CHUNK_OPT=all` or `LONGSHOT_CHUNK_OPT=<file>`
(`code_*.c` names a line, or `f_` names a line for the chunks defining them) sends those chunks to -O2 with the
light flags off. Verified in the rerun by the 62 -> 0 light-chunk line, per-chunk times and the exe change.
`nx2/build.py` is **not** changed in this branch (task-1 is landing lines there); the exact diff:

```diff
--- a/nx2/build.py
+++ b/nx2/build.py
@@ -1063,9 +1063,47 @@
     return largest


+# LONGSHOT_CHUNK_OPT ("", the default: the levels as they are): "all" compiles every lifted chunk at -O2 with the light
+# flags off, or a file of lifted function names (one f_ a line) compiles every chunk that defines one of them so. A chunk's
+# object key names its flags, so a -O2 chunk is never taken for its -O1 object. The hot pieces keep their RX_HOT_OPT either way
+CHUNK_OPT_O2 = None
+
+
+def chunk_opt_o2(gen):
+    """The lifted chunks LONGSHOT_CHUNK_OPT sends to -O2 (the light flags off with it): every one ("all"), or the ones a file
+    names — a code_*.c a line, or f_ names one a line for the chunks defining them (a definition is the lift's own head line,
+    lifted_c.HEAD_BYTES, so the calls of other chunks never count); None: the levels as they are. The scan reads each chunk once,
+    as the build reads them anyway for its memory estimate"""
+    raw = os.environ.get("LONGSHOT_CHUNK_OPT", "").strip()
+    if not raw or raw.lower() in ("0", "false", "off", "no"):
+        return None
+    if raw.lower() == "all":
+        return "*"
+    want, chunks = set(), set()
+    with open(raw, encoding="utf-8", errors="replace") as f:
+        for line in f:
+            n = line.strip()
+            if n.startswith("code_"):
+                chunks.add(n)
+            elif n:
+                want.add(n.encode())
+    if want:
+        for name in sorted(x for x in os.listdir(gen) if x.startswith("code_") and x.endswith(".c")):
+            if name in chunks:
+                continue
+            with open(os.path.join(gen, name), "rb") as f:
+                text = f.read()
+            if any(m.group(1) in want for m in lifted_c.HEAD_BYTES.finditer(text)):
+                chunks.add(name)
+    return chunks
+
+
 def lifted_flags(src, fl, deps, bar_kb):
     """A lifted chunk's flags: fl, or fl + LIGHT_FLAGS (light_passes_kb). A kept file that is not on disk gets the flags whose
-    part its list recorded (so the kept objects still fit)"""
+    part its list recorded (so the kept objects still fit). LONGSHOT_CHUNK_OPT lifts whole chunks to -O2, the light flags off"""
+    o2 = CHUNK_OPT_O2
+    if o2 is not None and (o2 == "*" or os.path.basename(src) in o2):
+        return [("-O2" if f == "-" + OPT else f) for f in fl]
     if bar_kb is None:
         return fl
     light = fl + LIGHT_FLAGS
@@ -1538,6 +1576,12 @@
             print("the list of the kept translation is empty or from another translation: translating the game again", flush=True)
             return KEPT_STALE
         chunks = sorted(os.path.basename(s) for s in KEPT)
+    global CHUNK_OPT_O2
+    CHUNK_OPT_O2 = chunk_opt_o2(gen)
+    if CHUNK_OPT_O2 == "*":
+        print("build: LONGSHOT_CHUNK_OPT=all: every lifted chunk (%d) at -O2" % len(chunks), flush=True)
+    elif CHUNK_OPT_O2:
+        print("build: LONGSHOT_CHUNK_OPT: %d lifted chunks at -O2: %s" % (len(CHUNK_OPT_O2), " ".join(sorted(CHUNK_OPT_O2))), flush=True)
     srcs = [os.path.join(gen, c) for c in chunks]
     host_srcs = []
     srcs += [os.path.join(gen, f) for f in ("a64_table.c", "a64_hooks.c", "a64_suyu.c")] + \
```

## Reproduction

```bash
export LONGSHOT_DEV_PYTHON=/mnt/sdd1/games/Longshot/build-linux/deps/python/bin/python3
export LONGSHOT_DEV_ROMFS=/mnt/sdd1/games/Longshot/work/dump/romfs
export LONGSHOT_DEV_EXEFS=/mnt/sdd1/games/Longshot/work/dump/exefs
export LONGSHOT_OBJ_STORE=0 LONGSHOT_LIFT_STORE=0
export A64_HOT_FUNCS=$PWD/.opt-budget/list_branch.txt          # list builds
export LONGSHOT_CHUNK_OPT=all                                   # or a file of code_*.c / f_ names
cd <worktree> && rm -rf build-linux
python3 -I scripts/dev_build.py build --out $PWD/build-linux/out-game
```

Raw data in `.opt-budget/`: per-variant `build_times.json`, logs, gen listings, per-chunk sample/cost tables
(`*_agg.txt`), the innermost-sample counts (`self_samples.txt`), and this patch's source (`chunk_opt.patch`,
`b_head_hotfl.py` is HEAD + task-1's line, the diff's left side).
