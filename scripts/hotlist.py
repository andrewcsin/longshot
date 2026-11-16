"""Hot lifted functions from an all-thread sample (HOS_SAMPLE_ALL, scripts/crit.py): for each sample of a game thread
running in longshot.exe (on Linux longshot), the innermost lifted function (f_...) is charged. Writes the functions that make up the
first <share> of those samples, hottest first, one a line, for the lift's A64_HOT_FUNCS (their FP ops call the
helpers' inline fast paths; with A64_HOT_CHUNK=1 they are compiled together in code_hot.c).

    python -I scripts/hotlist.py work/runs/<run>_all.txt <out> [share 0.85] [max 1500]
    python -I scripts/hotlist.py work/runs/<run>_all.txt <out> 0.85 1500 --fp-calls work/sa/gen

--fp-calls <gen>: rank by the FP work instead of the time alone, <share> of it. A listed function's scalar a64_fpx_*
calls are the ones the hot flags inline, so its worth is how often it runs times how many of those calls it holds
(samples x calls), not its share of the samples: the game's vector code spreads its FP over functions that are rarely the
innermost frame but hold thousands of calls, which a time-only ranking leaves in the cold -O1 chunks. Measured on a 12 s Market profile (Linux, RX 9070 XT, RADV, main c167ec67): the time-only cut at 0.85
took 441 functions, 80 MB of hot chunk, and reached 98% of that work; 25 by samples x calls reached 79% of it in 25 MB.
The list this wrote (47 functions with the Zstd decoder) measured +2.95% fps (median, 9 interleaved runs a side,
permutation p = 0.027) and -2.91% CPU (p = 0.003) against the same build with no list, at +0.83% exe size.
"""
import bisect, collections, os, re, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import prof  # noqa: E402

args = sys.argv[1:]
fp_dir = None
if "--fp-calls" in args:   # (the lift's gen folder: work/sa/gen, or <work>/gen)
    i = args.index("--fp-calls")
    fp_dir = args[i + 1]
    del args[i:i + 2]
maps = prof.load_symbols()
game = next((m for m in prof.GAME_MODS if m in maps), None)
if not game:
    sys.exit("no longshot.map (Windows) or longshot binary (Linux) in %s: set RX_MAPS" % os.environ.get("RX_MAPS", prof.BUILD))
addrs, names = maps[game]
share = float(args[2]) if len(args) > 2 else 0.85
cap = int(args[3]) if len(args) > 3 else 1500
c = collections.Counter()
total = 0
for line in open(args[0], encoding="utf-8", errors="replace"):
    head, _, st = line.rstrip("\n").partition("|")
    if not st or head.split(" ", 1)[-1].startswith("mkw_vk"):
        continue
    frames = st.split(";")
    if not frames[0].startswith(game + "+"):
        continue
    for f in frames:
        mod, _, off = f.rpartition("+")
        if mod != game:
            continue
        i = bisect.bisect_right(addrs, int(off, 16)) - 1
        n = names[i] if i >= 0 else ""
        if n.startswith("f_"):
            c[n] += 1
            total += 1
            break
out, acc = [], 0
if fp_dir:
    # (a function's worth: the samples it is the innermost frame of, times its scalar FP helper calls, which are what the
    # hot flags inline. The lift writes one function per definition, its body ending where the next one starts)
    defined = re.compile(r"^void (f_[0-9a-f]+)\(Ctx \*__restrict A64_NOESC c\) \{", re.M)
    fp = collections.Counter()
    for fn in sorted(os.listdir(fp_dir)):
        if not (fn.startswith("code_") and fn.endswith(".c")):
            continue   # (not the hot pieces of an earlier lift, nor the split_giants pieces)
        text = open(os.path.join(fp_dir, fn), encoding="utf-8", errors="replace").read()
        starts = [(m.start(), m.group(1)) for m in defined.finditer(text)]
        for k, (pos, name) in enumerate(starts):
            end = starts[k + 1][0] if k + 1 < len(starts) else len(text)
            fp[name] += text.count("a64_fpx_", pos, end)
    worth = {n: k * fp[n] for n, k in c.items() if fp.get(n)}
    wtotal = sum(worth.values())
    for n in sorted(worth, key=lambda n: -worth[n]):
        if acc >= share * wtotal or len(out) >= cap:
            break
        out.append(n)
        acc += worth[n]
else:
    for n, k in c.most_common():
        if acc >= share * total or len(out) >= cap:
            break
        out.append(n)
        acc += k
# (the game's Zstd decoder: the job loop's f_80115bf0 -> f_80115c80 tree. It runs while areas load and stream, which a play
# profile seldom samples, so it fell to the cold -O1 chunks. At the hot flags a whole decode takes 16% less time and the
# code is no bigger; the functions match Unicorn on every register and written page either way. Listed whatever the profile says)
ZSTD_DECODER = ("f_80115c80 f_80109790 f_80113880 f_80116490 f_801099a0 f_8010b160 f_8010ffc0 f_801102e0 f_80110860 "
                "f_801117a0 f_80112880 f_80113080 f_801156e0 f_80115880 f_8010ad60 f_834ab610 f_834abda0 f_834ab4a0 "
                "f_834ac0b0 f_834ac110 f_834ac2a0 f_8572f040").split()
out += [n for n in ZSTD_DECODER if n not in out]
open(args[1], "w").write("".join(n + "\n" for n in out))
if fp_dir:
    print("%d samples in %d functions, %d with FP calls; %d functions cover %.0f%% of the samples x calls"
          % (total, len(c), len(worth), len(out), 100.0 * acc / max(1, wtotal)))
else:
    print("%d samples in %d functions; %d functions cover %.0f%%" % (total, len(c), len(out), 100.0 * acc / max(1, total)))
